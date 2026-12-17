import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import { spawn, spawnSync } from "node:child_process";
import { mkdir, readFile, rm, stat, symlink, writeFile } from "node:fs/promises";
import path from "node:path";
import { randomUUID } from "node:crypto";
import { createServer } from "node:net";
import { fileURLToPath, pathToFileURL } from "node:url";
import test from "node:test";
import { parseServeArgs, resolveServePaths, runServeCli, startServe } from "./serve.mjs";

const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const hostReadyFrame = "HUMMING_HOST_READY\n";
const hostStoppedFrame = "\x1eHUMMING_HOST_STOPPED\x1f";
const hostRolledBackFrame = "\x1eHUMMING_HOST_ROLLED_BACK\x1f";

async function syntheticRoot() {
  const root = path.join(repo, "build-vp", `.serve-test-${process.pid}-${randomUUID()}`);
  await mkdir(root);
  await mkdir(path.join(root, "build-vp", "Release"), { recursive: true });
  await mkdir(path.join(root, "web-ui", "node_modules", "vite-plus", "bin"), { recursive: true });
  await mkdir(path.join(root, "web-ui"), { recursive: true });
  await mkdir(path.join(root, "scripts"), { recursive: true });
  await mkdir(path.join(root, "vst-host-server", "instruments"), { recursive: true });
  await writeFile(path.join(root, "build-vp", "Release", "humming_vst_host.exe"), "synthetic host");
  await writeFile(
    path.join(root, "web-ui", "node_modules", "vite-plus", "bin", "vp"),
    "synthetic UI",
  );
  await writeFile(
    path.join(root, "vst-host-server", "instruments", "hummingbird.yaml"),
    "synthetic profile",
  );
  await writeFile(path.join(root, "scripts", "http-mcp.mjs"), "synthetic HTTP MCP");
  await mkdir(path.join(root, "plugins", "synthetic.vst3"), { recursive: true });
  return root;
}

async function removeSyntheticRoot(root) {
  await rm(root, { recursive: true, force: true });
}

async function waitForFile(file, timeoutMs) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      return await readFile(file, "utf8");
    } catch {
      await new Promise((resolve) => setTimeout(resolve, 50));
    }
  }
  return null;
}

async function waitForProbe(probe, expected, timeoutMs) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    if ((await probe()) === expected) return true;
    await new Promise((resolve) => setTimeout(resolve, 50));
  }
  return false;
}

class FakeChild extends EventEmitter {
  constructor({
    host,
    readyMarker,
    exitCode,
    respondToStop = true,
    stopDelayMs = 0,
    writeError = null,
    acknowledgeStop = true,
    acknowledgeAfterExit = false,
    acknowledgementChunks = null,
    hostStopSignal = null,
    acknowledgeWithSignal = false,
    killReturn = true,
    killDelayMs = 0,
    killExitCode = null,
    killSignal = null,
    readyDelayMs = 0,
  }) {
    super();
    this.stdout = new EventEmitter();
    this.stderr = new EventEmitter();
    this.stdin = new EventEmitter();
    this.stdin.destroyed = false;
    this.stdin.writes = [];
    this.stateSaveRequests = 0;
    this.stdin.write = (text, callback) => {
      this.stdin.writes.push(text);
      if (host && writeError) {
        setImmediate(() => {
          this.stdin.emit("error", writeError);
          callback?.(writeError);
        });
      } else {
        if (host && text === "stop\n") this.stateSaveRequests += 1;
        if (host && respondToStop && (text === "stop\n" || text === "rollback\n"))
          setTimeout(() => {
            const acknowledge =
              acknowledgeStop && ((exitCode === 0 && !hostStopSignal) || acknowledgeWithSignal);
            if (acknowledge && !this.acknowledgeAfterExit) {
              const chunks = this.acknowledgementChunks ?? [
                text === "rollback\n" ? hostRolledBackFrame : hostStoppedFrame,
              ];
              for (const chunk of chunks) this.stdout.emit("data", Buffer.from(chunk));
            }
            this.exitWith(exitCode, hostStopSignal);
            if (acknowledge && this.acknowledgeAfterExit)
              setTimeout(() => this.stdout.emit("data", Buffer.from(hostStoppedFrame)), 1);
          }, stopDelayMs);
        setImmediate(() => callback?.());
      }
      return true;
    };
    this.killCalls = [];
    this.killReturn = killReturn;
    this.killDelayMs = killDelayMs;
    this.killExitCode = killExitCode;
    this.killSignal = killSignal;
    this.acknowledgeAfterExit = acknowledgeAfterExit;
    this.acknowledgementChunks = acknowledgementChunks;
    if (readyMarker)
      setTimeout(() => this.stdout.emit("data", Buffer.from(readyMarker)), readyDelayMs);
  }

  kill(signal) {
    this.killCalls.push(signal);
    const exitSignal = this.killSignal ?? (this.killExitCode == null ? signal : null);
    setTimeout(() => this.exitWith(this.killExitCode, exitSignal), this.killDelayMs);
    return this.killReturn;
  }

  exitWith(code = 0, signal = null) {
    if (this.exitCode !== undefined) return;
    this.exitCode = code;
    this.signalCode = signal;
    this.emit("exit", code, signal);
    setTimeout(() => this.stdout.emit("end"), this.acknowledgeAfterExit ? 5 : 0);
  }
}

function fakeDependencies({
  hostReady = true,
  mcpReady = true,
  mcpReadyDelayMs = 0,
  hostExitDuringMcpReadiness = false,
  mcpExitCode = 1,
  hostExitCode = 0,
  hostRespondsToStop = true,
  hostStopDelayMs = 0,
  hostWriteError = null,
  hostExitBeforeReady = true,
  mcpExitBeforeReady = true,
  hostAcknowledgesStop = true,
  uiExitBeforeReady = false,
  uiExitCode = 1,
  hostAcknowledgesAfterExit = false,
  hostAcknowledgementChunks = null,
  hostStopSignal = null,
  hostAcknowledgesWithSignal = false,
  uiKillReturn = true,
  uiKillDelayMs = 0,
  uiKillExitCode = null,
  uiKillSignal = null,
  portOccupied = false,
} = {}) {
  const children = [];
  const mcpChildren = [];
  let uiSpawned = false;
  const dependencies = {
    repositoryRoot: null,
    platform: "win32",
    spawnProcess: (_executable, args, options) => {
      const host = options.stdio[0] === "pipe";
      const mcp = args.some((arg) => String(arg).endsWith("http-mcp.mjs"));
      const ui = args.some((arg) =>
        String(arg).endsWith(`${path.sep}vite-plus${path.sep}bin${path.sep}vp`),
      );
      if (ui) uiSpawned = true;
      const child = new FakeChild({
        host,
        readyMarker:
          host && hostReady
            ? hostReadyFrame
            : mcp && mcpReady
              ? "HUMMING_HTTP_MCP_READY http://127.0.0.1:8766/mcp\n"
              : null,
        readyDelayMs: mcp ? mcpReadyDelayMs : 0,
        exitCode: host ? hostExitCode : mcp ? mcpExitCode : 0,
        respondToStop: hostRespondsToStop,
        stopDelayMs: hostStopDelayMs,
        writeError: hostWriteError,
        acknowledgeStop: hostAcknowledgesStop,
        acknowledgeAfterExit: hostAcknowledgesAfterExit,
        acknowledgementChunks: hostAcknowledgementChunks,
        hostStopSignal,
        acknowledgeWithSignal: hostAcknowledgesWithSignal,
        killReturn: uiKillReturn,
        killDelayMs: uiKillDelayMs,
        killExitCode: uiKillExitCode,
        killSignal: uiKillSignal,
      });
      const entry = { child, args, options, host, mcp, ui };
      if (mcp) mcpChildren.push(entry);
      else children.push(entry);
      if (mcp && hostExitDuringMcpReadiness) {
        const hostChild = children.find((candidate) => candidate.host)?.child;
        setTimeout(() => hostChild?.exitWith(2), 5);
      }
      if (mcp && !mcpReady && mcpExitBeforeReady) setImmediate(() => child.exitWith(mcpExitCode));
      if (host && !hostReady && hostExitBeforeReady)
        setImmediate(() => child.exitWith(hostExitCode));
      if (ui && uiExitBeforeReady) setImmediate(() => child.exitWith(uiExitCode));
      return child;
    },
    probeUi: async () => portOccupied || uiSpawned,
    writeHostOutput: () => {},
    uiStartTimeoutMs: 1000,
    uiReadyStabilityMs: 150,
    hostStartTimeoutMs: 100,
    startupHostStopTimeoutMs: 10,
    hostStopTimeoutMs: 30,
    uiStopTimeoutMs: 30,
    killWaitMs: 30,
    probeMcpPort: async () => true,
  };
  return { children, mcpChildren, dependencies };
}

test("pipes detached UI output and forwards its stdout and stderr", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  let stdout = "";
  let stderr = "";
  dependencies.writeUiOutput = (text) => {
    stdout += text;
  };
  dependencies.writeUiError = (text) => {
    stderr += text;
  };
  let controller;
  try {
    controller = await startServe({}, dependencies);
    const ui = children.find((entry) => entry.ui);
    assert.ok(ui);
    assert.deepEqual(ui.options.stdio, ["ignore", "pipe", "pipe"]);
    ui.child.stdout.emit("data", Buffer.from("Vite startup output\n"));
    ui.child.stderr.emit("data", Buffer.from("Vite startup diagnostic\n"));
    assert.equal(stdout, "Vite startup output\n");
    assert.equal(stderr, "Vite startup diagnostic\n");
    assert.equal((await controller.requestStop(true)).code, 0);
  } finally {
    if (controller?.state === "running") await controller.requestStop(true);
    await removeSyntheticRoot(root);
  }
});

test("forwards output from a real detached UI child through captured streams", async () => {
  const root = await syntheticRoot();
  const { dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  let uiSpawned = false;
  dependencies.probeUi = async () => uiSpawned;
  let stdout = "";
  let stderr = "";
  dependencies.writeUiOutput = (text) => {
    stdout += text.toString();
  };
  dependencies.writeUiError = (text) => {
    stderr += text.toString();
  };
  const fakeSpawnProcess = dependencies.spawnProcess;
  dependencies.spawnProcess = (executable, args, options) => {
    const ui = args.some((arg) =>
      String(arg).endsWith(`${path.sep}vite-plus${path.sep}bin${path.sep}vp`),
    );
    if (ui) {
      uiSpawned = true;
      const source = `
        process.stdout.write("real UI stdout\\n");
        process.stderr.write("real UI stderr\\n");
        setInterval(() => {}, 1000);
      `;
      return spawn(process.execPath, ["-e", source], options);
    }
    return fakeSpawnProcess(executable, args, options);
  };
  let controller;
  try {
    controller = await startServe({}, dependencies);
    assert.ok(
      await waitForProbe(
        async () => stdout.includes("real UI stdout") && stderr.includes("real UI stderr"),
        true,
        1000,
      ),
    );
    assert.equal((await controller.requestStop(true)).code, 0);
  } finally {
    if (controller?.state === "running") await controller.requestStop(true);
    await removeSyntheticRoot(root);
  }
});

test("parses serve paths and rejects duplicate or unknown options", () => {
  assert.deepEqual(
    parseServeArgs(["--project", "projects/demo", "--plugin", "C:\\Plugins\\test.vst3"]),
    {
      project: "projects/demo",
      plugin: "C:\\Plugins\\test.vst3",
      profile: null,
      mcpPort: 8766,
      help: false,
    },
  );
  assert.equal(parseServeArgs(["--", "--profile", "profile.yaml"]).profile, "profile.yaml");
  assert.equal(parseServeArgs(["--mcp-port", "9876"]).mcpPort, 9876);
  assert.throws(() => parseServeArgs(["--mcp-port", "65536"]), /Invalid port/);
  assert.throws(
    () => parseServeArgs(["--mcp-port", "8080", "--mcp-port", "8081"]),
    /only be specified once/,
  );
  assert.throws(
    () => parseServeArgs(["--project", "one", "--project", "two"]),
    /only be specified once/,
  );
  assert.throws(() => parseServeArgs(["--unsafe"]), /Unknown option/);
});

test("a host completion acknowledgement delivered after exit is consumed before shutdown is judged", async () => {
  const root = await syntheticRoot();
  const { dependencies } = fakeDependencies({ hostAcknowledgesAfterExit: true });
  dependencies.repositoryRoot = root;
  dependencies.hostAckDrainTimeoutMs = 50;
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 0);
    assert.deepEqual(result.errors, []);
    assert.equal(controller.state, "stopped");
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("UI readiness waits for stable responses after a transient startup response", async () => {
  const root = await syntheticRoot();
  const { dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  dependencies.uiStartTimeoutMs = 1000;
  const probeResponses = [false, true, false, true, true];
  dependencies.probeUi = async () => probeResponses.shift() ?? true;
  let controller;
  try {
    controller = await startServe({}, dependencies);
    assert.equal(probeResponses.length, 0);
    assert.equal((await controller.requestStop(true)).code, 0);
  } finally {
    if (controller?.state === "running") await controller.requestStop(true);
    await removeSyntheticRoot(root);
  }
});

test("a UI child exit code 1 before readiness fails startup", async () => {
  const root = await syntheticRoot();
  const { children, mcpChildren, dependencies } = fakeDependencies({
    uiExitBeforeReady: true,
    uiExitCode: 1,
  });
  dependencies.repositoryRoot = root;
  try {
    await assert.rejects(
      startServe({}, dependencies),
      /Web UI exited before it was ready \(exit code 1\)/,
    );
    assert.equal(children.length, 1);
    assert.equal(children[0].child.exitCode, 1);
    assert.equal(mcpChildren.length, 0);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("Score UI CI includes launcher scripts in its change filter", async () => {
  const workflow = await readFile(path.join(repo, ".github", "workflows", "score-ui.yml"), "utf8");
  assert.ok(workflow.includes("'^(scripts/|web-ui/|vst-host-server/"));
});

test("requires built dependencies before creating the default project", async () => {
  const root = await syntheticRoot();
  try {
    await rm(path.join(root, "build-vp", "Release", "humming_vst_host.exe"));
    await assert.rejects(
      resolveServePaths({}, { repositoryRoot: root, platform: "win32" }),
      /run `vp run build` explicitly/,
    );
    await assert.rejects(stat(path.join(root, "projects", "default")));
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("the launcher accepts a real pnpm-installed Vite+ UI toolchain", async () => {
  const root = await syntheticRoot();
  try {
    await rm(path.join(root, "web-ui", "node_modules", "vite-plus"), { recursive: true });
    await symlink(
      path.join(repo, "web-ui", "node_modules", "vite-plus"),
      path.join(root, "web-ui", "node_modules", "vite-plus"),
      "junction",
    );
    const paths = await resolveServePaths(parseServeArgs([]), {
      repositoryRoot: root,
      platform: "win32",
    });
    assert.ok((await stat(paths.vite)).isFile());
    const result = spawnSync(process.execPath, [paths.vite, "dev", "--help"], {
      cwd: path.join(repo, "web-ui"),
      encoding: "utf8",
      timeout: 30000,
    });

    assert.ifError(result.error);
    assert.equal(result.status, 0, result.stderr);
    assert.match(result.stdout, /Run the development server/);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("the launcher starts and stops the real Vite+ UI with a synthetic host", async () => {
  const root = await syntheticRoot();
  const socket = createServer();
  let controller;
  let uiChild;
  try {
    await rm(path.join(root, "web-ui", "node_modules", "vite-plus"), { recursive: true });
    await symlink(
      path.join(repo, "web-ui", "node_modules", "vite-plus"),
      path.join(root, "web-ui", "node_modules", "vite-plus"),
      "junction",
    );
    await new Promise((resolve, reject) => {
      socket.once("error", reject);
      socket.listen(0, "127.0.0.1", resolve);
    });
    const port = socket.address().port;
    await new Promise((resolve) => socket.close(resolve));
    const url = `http://127.0.0.1:${port}/`;
    const probeUi = async () => {
      try {
        return (await fetch(url, { signal: AbortSignal.timeout(750) })).ok;
      } catch {
        return false;
      }
    };
    const hostSource = `
      process.stdout.write("HUMMING_HOST_READY\\n");
      process.stdin.on("data", () => {
        process.stdout.write("\\x1eHUMMING_HOST_STOPPED\\x1f", () => process.exit(0));
      });
    `;
    controller = await startServe(parseServeArgs([]), {
      repositoryRoot: root,
      platform: "win32",
      probeUi,
      writeHostOutput: () => {},
      spawnProcess: (executable, args, options) => {
        if (options.stdio[0] === "pipe")
          return spawn(process.execPath, ["-e", hostSource], options);
        const mcp = args.some((arg) => String(arg).endsWith("http-mcp.mjs"));
        if (mcp) {
          const mcpSource = `
            process.stdout.write("HUMMING_HTTP_MCP_READY http://127.0.0.1:8766/mcp\\n");
            setInterval(() => {}, 1000);
            process.on("SIGTERM", () => process.exit(0));
          `;
          return spawn(process.execPath, ["-e", mcpSource], options);
        }
        uiChild = spawn(executable, [...args, "--port", String(port)], {
          ...options,
          cwd: path.join(repo, "web-ui"),
          stdio: "ignore",
        });
        return uiChild;
      },
    });
    assert.equal(
      await waitForProbe(probeUi, true, 5000),
      true,
      `UI did not remain reachable (exit code ${uiChild?.exitCode}, signal ${uiChild?.signalCode})`,
    );
    assert.equal(uiChild.exitCode, null, "UI child exited after startup readiness");
    assert.equal((await controller.requestStop(true)).code, 0);
    assert.equal(await waitForProbe(probeUi, false, 5000), true);
  } finally {
    if (controller?.state === "running") await controller.requestStop(true);
    if (socket.listening) await new Promise((resolve) => socket.close(resolve));
    await removeSyntheticRoot(root);
  }
});

test("reuses explicit project data and refuses writable source directories", async () => {
  const root = await syntheticRoot();
  try {
    const project = path.join(root, "projects", "reused");
    await mkdir(project, { recursive: true });
    await writeFile(path.join(project, "keep.txt"), "preserve");
    const paths = await resolveServePaths(
      { project: path.relative(root, project), plugin: path.join("plugins", "synthetic.vst3") },
      { repositoryRoot: root, platform: "win32" },
    );
    assert.equal(paths.project, project);
    assert.equal(await readFile(path.join(project, "keep.txt"), "utf8"), "preserve");
    await assert.rejects(
      resolveServePaths({ project: "." }, { repositoryRoot: root, platform: "win32" }),
      /repository root/,
    );
    await assert.rejects(
      resolveServePaths(
        { project: "vst-host-server" },
        { repositoryRoot: root, platform: "win32" },
      ),
      /ignored projects/,
    );
    await assert.rejects(stat(path.join(root, "vst-host-server", "score_stream.db")));
    const alias = path.join(root, "external-link");
    await symlink(path.join(root, "vst-host-server"), alias, "junction");
    await assert.rejects(
      resolveServePaths(
        { project: path.join("external-link", "not-a-project") },
        {
          repositoryRoot: root,
          platform: "win32",
        },
      ),
      /ignored projects/,
    );
    await assert.rejects(stat(path.join(root, "vst-host-server", "not-a-project")));
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("starts UI, headless host and HTTP MCP before ready and keeps all when shutdown is declined", async () => {
  const root = await syntheticRoot();
  const { children, mcpChildren, dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe(
      {
        project: null,
        plugin: path.join("plugins", "synthetic.vst3"),
        profile: null,
      },
      dependencies,
    );
    assert.equal(controller.state, "running");
    assert.equal(children.length, 2);
    assert.equal(mcpChildren.length, 1);
    assert.equal(children[0].host, false);
    assert.equal(children[1].host, true);
    assert.equal(children[0].options.detached, true);
    assert.equal(children[1].options.detached, true);
    assert.equal(children[1].options.cwd, path.join(root, "projects", "default"));
    assert.deepEqual(children[1].args.slice(0, 2), ["--serve", "--controlled-shutdown"]);
    assert.equal(children[1].args.includes(path.join(root, "plugins", "synthetic.vst3")), true);
    assert.deepEqual(mcpChildren[0].args.slice(-2), ["--port", "8766"]);
    assert.equal(controller.httpMcpUrl, "http://127.0.0.1:8766/mcp");

    assert.deepEqual(await controller.requestStop(false), { code: 0, keptRunning: true });
    assert.equal(controller.state, "running");
    assert.deepEqual(
      children.map(({ child }) => child.killCalls),
      [[], []],
    );
    assert.deepEqual(mcpChildren[0].child.killCalls, []);

    const result = await controller.requestStop(true);
    assert.deepEqual(result, { code: 0, errors: [] });
    assert.equal(controller.state, "stopped");
    assert.deepEqual(children[1].child.stdin.writes, ["stop\n"]);
    assert.equal(children[0].child.killCalls.length, 1);
    assert.deepEqual(mcpChildren[0].child.killCalls, ["SIGTERM"]);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a host exit during HTTP MCP readiness aborts startup", async () => {
  const root = await syntheticRoot();
  const { dependencies } = fakeDependencies({
    mcpReadyDelayMs: 25,
    hostExitDuringMcpReadiness: true,
  });
  dependencies.repositoryRoot = root;
  const output = [];
  try {
    await assert.rejects(
      runServeCli([], {
        ...dependencies,
        signalEmitter: new EventEmitter(),
        writeOutput: (text) => output.push(text),
      }),
      /VST host exited before HTTP MCP server was ready/,
    );
    assert.doesNotMatch(output.join(""), /are ready at/);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("Ctrl+C confirmation keeps services on decline and stops them on approval", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies();
  const signals = new EventEmitter();
  dependencies.repositoryRoot = root;
  dependencies.signalEmitter = signals;
  dependencies.writeOutput = () => {};
  dependencies.writeError = () => {};
  let ready;
  const isReady = new Promise((resolve) => {
    ready = resolve;
  });
  dependencies.writeOutput = (text) => {
    if (text.includes("are ready")) ready();
  };
  let confirmations = 0;
  dependencies.askToStop = async () => ++confirmations > 1;
  try {
    const command = runServeCli([], dependencies);
    await isReady;
    signals.emit("SIGINT");
    while (confirmations === 0) await new Promise((resolve) => setImmediate(resolve));
    await new Promise((resolve) => setImmediate(resolve));
    assert.deepEqual(
      children.map(({ child }) => child.killCalls),
      [[], []],
    );
    assert.deepEqual(children[1].child.stdin.writes, []);

    signals.emit("SIGINT");
    assert.equal(await command, 0);
    assert.deepEqual(children[1].child.stdin.writes, ["stop\n"]);
    assert.equal(signals.listenerCount("SIGINT"), 0);
    assert.equal(signals.listenerCount("SIGTERM"), 0);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a host startup failure cleans up only the UI process it started", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({ hostReady: false, hostExitCode: 1 });
  dependencies.repositoryRoot = root;
  try {
    await assert.rejects(startServe({}, dependencies), /VST host exited before it was ready/);
    assert.equal(children.length, 2);
    assert.equal(children[0].child.killCalls.length, 1);
    assert.equal(children[1].child.killCalls.length, 0);
    assert.deepEqual(children[1].child.stdin.writes, []);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("an HTTP MCP startup failure rolls back the owned processes without saving plugin state", async () => {
  const root = await syntheticRoot();
  const { children, mcpChildren, dependencies } = fakeDependencies({
    mcpReady: false,
    mcpExitCode: 1,
  });
  dependencies.repositoryRoot = root;
  try {
    await assert.rejects(
      startServe({}, dependencies),
      /HTTP MCP server exited before it was ready/,
    );
    assert.equal(children.length, 2);
    assert.equal(mcpChildren.length, 1);
    assert.deepEqual(children[1].child.stdin.writes, ["rollback\n"]);
    assert.equal(children[1].child.stateSaveRequests, 0);
    assert.equal(children[0].child.killCalls.length, 1);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("an unexpected HTTP MCP exit fails serve and performs safe host shutdown", async () => {
  const root = await syntheticRoot();
  const { children, mcpChildren, dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    mcpChildren[0].child.exitWith(1);
    const result = await controller.done;
    assert.equal(result.code, 1);
    assert.match(result.errors[0], /HTTP MCP server exited unexpectedly/);
    assert.deepEqual(children[1].child.stdin.writes, ["stop\n"]);
    assert.equal(children[0].child.killCalls.length, 1);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("an occupied HTTP MCP port is rejected without touching its owner or creating the project", async () => {
  const root = await syntheticRoot();
  const { children, mcpChildren, dependencies } = fakeDependencies();
  const occupied = createServer();
  await new Promise((resolve) => occupied.listen(0, "127.0.0.1", resolve));
  const port = occupied.address().port;
  dependencies.repositoryRoot = root;
  delete dependencies.probeMcpPort;
  try {
    await assert.rejects(
      startServe(parseServeArgs(["--mcp-port", String(port)]), dependencies),
      new RegExp(`${port}/mcp is already in use`),
    );
    assert.equal(children.length, 0);
    assert.equal(mcpChildren.length, 0);
    assert.equal(occupied.listening, true);
    await assert.rejects(stat(path.join(root, "projects", "default")));
  } finally {
    await new Promise((resolve) => occupied.close(resolve));
    await removeSyntheticRoot(root);
  }
});

test("a pre-existing UI port is not mistaken for this command's service", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({ portOccupied: true });
  dependencies.repositoryRoot = root;
  try {
    await assert.rejects(startServe({}, dependencies), /already in use/);
    assert.equal(children.length, 0);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a failed host save is reported and the owned UI process is stopped", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({ hostExitCode: 1 });
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /VST host shutdown failed \(exit code 1\)/);
    assert.equal(controller.state, "failed");
    assert.equal(children[0].child.killCalls.length, 1);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a zero host exit without save-close acknowledgement is a shutdown failure", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({ hostAcknowledgesStop: false });
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /without confirming successful state save and close/);
    assert.equal(controller.state, "failed");
    assert.equal(children[1].child.exitCode, 0);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("recognizes fragmented shutdown framing after an unterminated diagnostic", async () => {
  const root = await syntheticRoot();
  let forwardedOutput = "";
  const { dependencies } = fakeDependencies({
    hostAcknowledgementChunks: [
      "synthetic diagnostic without newline ",
      "\x1eHUMMING_HOST_",
      "STOPPED\x1f",
    ],
  });
  dependencies.repositoryRoot = root;
  dependencies.writeHostOutput = (text) => {
    forwardedOutput += text;
  };
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 0);
    assert.equal(controller.state, "stopped");
    assert.match(forwardedOutput, /synthetic diagnostic without newline/);
    assert.doesNotMatch(forwardedOutput, /HUMMING_HOST_STOPPED/);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a host terminated by a signal is reported as a lifecycle failure", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    children[1].child.exitWith(null, "SIGTERM");
    const result = await controller.done;
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /VST host exited unexpectedly \(signal SIGTERM\)/);
    assert.equal(controller.state, "failed");
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a host signal after the shutdown acknowledgement remains a failure", async () => {
  const root = await syntheticRoot();
  const { dependencies } = fakeDependencies({
    hostStopSignal: "SIGTERM",
    hostAcknowledgesWithSignal: true,
  });
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /VST host shutdown failed \(signal SIGTERM\)/);
    assert.equal(controller.state, "failed");
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("an intentional UI termination signal is accepted after host save-close", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({ uiKillSignal: "SIGTERM" });
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 0);
    assert.deepEqual(result.errors, []);
    assert.equal(controller.state, "stopped");
    assert.deepEqual(children[0].child.killCalls, ["SIGTERM"]);
    assert.deepEqual(children[1].child.stdin.writes, ["stop\n"]);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a host timeout keeps the launcher alive until the host exits", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({ hostRespondsToStop: false });
  dependencies.repositoryRoot = root;
  dependencies.hostStopTimeoutMs = 25;
  try {
    const controller = await startServe({}, dependencies);
    const stopping = controller.requestStop(true);
    await new Promise((resolve) => setTimeout(resolve, 50));
    assert.deepEqual(children[1].child.killCalls, []);
    assert.equal(children[1].child.exitCode, undefined);
    let settled = false;
    stopping.finally(() => {
      settled = true;
    });
    await new Promise((resolve) => setImmediate(resolve));
    assert.equal(settled, false);
    children[1].child.exitWith(7);
    const result = await stopping;
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /VST host did not exit within 0.025s/);
    assert.match(result.errors.join(" "), /exit code 7/);
    assert.equal(controller.state, "failed");
    assert.deepEqual(children[1].child.killCalls, []);
    assert.equal(children[0].child.killCalls.length, 1);
    assert.equal(children[1].child.exitCode, 7);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("an asynchronous host control-pipe EPIPE is reported without an unhandled stream error", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({
    hostRespondsToStop: false,
    hostWriteError: Object.assign(new Error("broken pipe"), { code: "EPIPE" }),
  });
  dependencies.repositoryRoot = root;
  dependencies.hostStopTimeoutMs = 25;
  try {
    const controller = await startServe({}, dependencies);
    const stopping = controller.requestStop(true);
    setTimeout(() => children[1].child.exitWith(7), 50);
    const result = await stopping;
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /EPIPE|broken pipe/i);
    assert.match(result.errors.join(" "), /VST host did not exit within 0.025s/);
    assert.deepEqual(children[1].child.killCalls, []);
    assert.equal(children[0].child.killCalls.length, 1);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a UI exit while the host is starting aborts startup and cleans up owned children", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({
    hostReady: false,
    hostExitBeforeReady: false,
  });
  dependencies.repositoryRoot = root;
  try {
    const starting = startServe({}, dependencies);
    while (children.length < 2) await new Promise((resolve) => setImmediate(resolve));
    children[0].child.exitWith(2);
    await assert.rejects(starting, /Web UI exited before VST host was ready/);
    assert.equal(children[1].child.stdin.writes[0], "rollback\n");
    assert.equal(children[1].child.stateSaveRequests, 0);
    assert.equal(children[0].child.killCalls.length, 0);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a UI exit during host shutdown makes the shutdown fail", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({ hostStopDelayMs: 25 });
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    const stopping = controller.requestStop(true);
    children[0].child.exitWith(1);
    const result = await stopping;
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /Web UI exited unexpectedly during host shutdown/);
    assert.equal(children[1].child.exitCode, 0);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("a delayed nonzero UI exit after a rejected kill makes shutdown fail", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({
    uiKillReturn: false,
    uiKillDelayMs: 20,
    uiKillExitCode: 7,
  });
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /Web UI shutdown failed \(exit code 7\)/);
    assert.equal(children[0].child.killCalls.length, 1);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("unexpected host exit fails the command and cleans up its owned UI", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    children[1].child.exitWith(2);
    const result = await controller.done;
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /VST host exited unexpectedly \(exit code 2\)/);
    assert.equal(controller.state, "failed");
    assert.equal(children[0].child.killCalls.length, 1);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("an already-exited host is not sent a state-save command during lifecycle cleanup", async () => {
  const root = await syntheticRoot();
  const { children, mcpChildren, dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    children[1].child.exitWith(2);
    const result = await controller.done;
    assert.equal(result.code, 1);
    assert.match(result.errors[0], /VST host exited unexpectedly \(exit code 2\)/);
    assert.equal(controller.state, "failed");
    assert.deepEqual(children[1].child.stdin.writes, []);
    assert.equal(children[1].child.stateSaveRequests, 0);
    assert.deepEqual(children[0].child.killCalls, ["SIGTERM"]);
    assert.deepEqual(mcpChildren[0].child.killCalls, ["SIGTERM"]);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("an unexpected UI exit after readiness fails serve and shuts down the remaining children", async () => {
  const root = await syntheticRoot();
  const { children, mcpChildren, dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    children[0].child.exitWith(1);
    const result = await controller.done;
    assert.equal(result.code, 1);
    assert.match(result.errors[0], /Web UI exited unexpectedly \(exit code 1\)/);
    assert.equal(controller.state, "failed");
    assert.deepEqual(children[1].child.stdin.writes, ["stop\n"]);
    assert.equal(children[1].child.exitCode, 0);
    assert.deepEqual(mcpChildren[0].child.killCalls, ["SIGTERM"]);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("an unexpected child exit aborts an open shutdown confirmation", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies();
  const signals = new EventEmitter();
  let ready;
  const isReady = new Promise((resolve) => {
    ready = resolve;
  });
  let promptStarted;
  const started = new Promise((resolve) => {
    promptStarted = resolve;
  });
  let promptAborted = false;
  dependencies.repositoryRoot = root;
  dependencies.signalEmitter = signals;
  dependencies.writeOutput = (text) => {
    if (text.includes("are ready")) ready();
  };
  dependencies.writeError = () => {};
  dependencies.askToStop = (signal) =>
    new Promise((resolve) => {
      promptStarted();
      signal.addEventListener(
        "abort",
        () => {
          promptAborted = true;
          resolve(false);
        },
        { once: true },
      );
    });

  try {
    const command = runServeCli([], dependencies);
    await isReady;
    signals.emit("SIGINT");
    await started;
    children[0].child.exitWith(2);
    assert.equal(await command, 1);
    assert.equal(promptAborted, true);
    assert.equal(signals.listenerCount("SIGINT"), 0);
  } finally {
    await removeSyntheticRoot(root);
  }
});

test(
  "vp run serve keeps a startup-cleanup host alive until capture completes",
  { skip: process.platform !== "win32" },
  async () => {
    const root = await syntheticRoot();
    const marker = path.join(root, "synthetic-host");
    await mkdir(path.join(root, "scripts"), { recursive: true });
    await writeFile(
      path.join(root, "package.json"),
      JSON.stringify({
        name: "synthetic-vp-serve-test",
        private: true,
        scripts: { serve: "node scripts/serve-test-runner.mjs" },
      }),
    );
    const runnerSource = `
    import { EventEmitter } from "node:events";
    import { spawn } from "node:child_process";
    import { runServeCli } from ${JSON.stringify(pathToFileURL(path.join(repo, "scripts", "serve.mjs")).href)};
    const root = ${JSON.stringify(root)};
    let uiStarted = false;
    const hostSource = ${JSON.stringify(`
      const { writeFileSync } = require("node:fs");
      writeFileSync(process.env.SERVE_TEST_MARKER + ".alive", "yes");
      writeFileSync(process.env.SERVE_TEST_MARKER + ".capture-start", "yes");
      process.stdin.on("data", () => {});
      setTimeout(() => {
        writeFileSync(process.env.SERVE_TEST_MARKER + ".capture-complete", "yes");
        process.exit(7);
      }, 1200);
    `)};
    const dependencies = {
      repositoryRoot: root,
      platform: "win32",
      probeUi: async () => uiStarted,
      spawnProcess: (_executable, args, options) => {
        const host = Array.isArray(options.stdio) && options.stdio[0] === "pipe";
        const mcp = args.some((arg) => String(arg).endsWith("http-mcp.mjs"));
        if (host) console.error("host spawn", JSON.stringify({
          stdio: options.stdio,
          windowsHide: options.windowsHide,
          detached: options.detached,
        }));
        const child = spawn(process.execPath, ["-e", host ? hostSource : "setTimeout(() => process.exit(23), 1000)"], {
          ...options,
        });
        if (!host && !mcp) uiStarted = true;
        return child;
      },
      hostStopTimeoutMs: 100,
      startupHostStopTimeoutMs: 100,
      hostControlWriteTimeoutMs: 50,
      uiStopTimeoutMs: 100,
      killWaitMs: 100,
      askToStop: async () => true,
      writeOutput: () => {},
      writeHostOutput: () => {},
      writeError: (text) => process.stderr.write(text),
    };
    runServeCli([], dependencies).then(
      (code) => { process.exitCode = code; },
      (error) => { dependencies.writeError(error.message + "\\n"); process.exitCode = 1; },
    );
  `;
    const runnerScript = path.join(root, "scripts", "serve-test-runner.mjs");
    await writeFile(runnerScript, runnerSource);
    const runner = spawn("vp", ["run", "serve"], {
      cwd: root,
      env: { ...process.env, SERVE_TEST_MARKER: marker },
      stdio: ["ignore", "ignore", "pipe"],
    });
    let stderr = "";
    runner.stderr.setEncoding("utf8");
    runner.stderr.on("data", (chunk) => {
      stderr += chunk;
    });
    try {
      const start = Date.now();
      const result = await new Promise((resolve) => {
        const timer = setTimeout(() => resolve(null), 4_000);
        runner.once("exit", (code, signal) => {
          clearTimeout(timer);
          resolve({ code, signal, elapsedMs: Date.now() - start });
        });
      });
      const aliveMarker = await waitForFile(`${marker}.alive`, 500);
      const captureStarted = await waitForFile(`${marker}.capture-start`, 500);
      const captureCompleted = await waitForFile(`${marker}.capture-complete`, 100);
      assert.ok(
        result,
        `vp run serve did not exit after startup cleanup; host alive=${aliveMarker}; capture started=${captureStarted}; capture completed=${captureCompleted}; stderr: ${stderr}`,
      );
      assert.equal(result.code, 1);
      assert.equal(
        captureCompleted,
        "yes",
        `vp run serve exited before synthetic capture completed (${result.elapsedMs}ms); stderr: ${stderr}`,
      );
      assert.ok(
        result.elapsedMs >= 900,
        `vp run serve exited before synthetic capture completed (${result.elapsedMs}ms); stderr: ${stderr}`,
      );
      assert.equal(aliveMarker, "yes", stderr);
      assert.equal(captureStarted, "yes");
      assert.match(stderr, /Web UI exited before VST host was ready/);
      assert.match(stderr, /keeping vp run serve active until the host exits/);
      const hostSpawn = JSON.parse(stderr.match(/host spawn (.+)/)?.[1] ?? "null");
      assert.deepEqual(hostSpawn, {
        stdio: ["pipe", "pipe", "inherit"],
        windowsHide: true,
        detached: true,
      });
      assert.equal(captureCompleted, "yes");
    } finally {
      if (runner.exitCode === null) runner.kill("SIGKILL");
      if (await waitForFile(`${marker}.alive`, 100))
        await waitForFile(`${marker}.capture-complete`, 2_000);
      await removeSyntheticRoot(root);
    }
  },
);

for (const scenario of ["stdout", "stderr", "startup-ui-cleanup"]) {
  test(
    `vp capture remains safe with ${scenario}`,
    { skip: process.platform !== "win32" },
    async () => {
      const root = await syntheticRoot();
      const marker = path.join(root, "probe");
      await writeFile(
        path.join(root, "package.json"),
        JSON.stringify({
          private: true,
          scripts: { serve: "node scripts/probe.mjs" },
        }),
      );
      const hostSource = `
      const fs = require("node:fs");
      const marker = process.env.SERVE_TEST_MARKER;
      process.stdin.on("data", () => {
        fs.writeFileSync(marker + ".capturing", "yes");
        const timer = setInterval(() => {
          process.stdout.write("capture diagnostic\\n");
          if (fs.existsSync(marker + ".release")) {
            clearInterval(timer);
            fs.writeFileSync(marker + ".saved", "yes");
            process.exit(7);
          }
        }, 30);
      });
      setTimeout(() => process.exit(9), 8000);
    `;
      await writeFile(
        path.join(root, "scripts", "probe.mjs"),
        `
      import { spawn } from "node:child_process";
      import fs from "node:fs";
      import { runServeCli } from ${JSON.stringify(pathToFileURL(path.join(repo, "scripts", "serve.mjs")).href)};
      const marker = process.env.SERVE_TEST_MARKER;
      process.on("uncaughtExceptionMonitor", error => fs.writeFileSync(marker + ".crashed", error.stack));
      let uiStarted = false;
      let diagnostics;
      const deps = {
        repositoryRoot: ${JSON.stringify(root)},
        probeUi: async () => uiStarted,
        probeMcpPort: async () => true,
        spawnProcess: (_exe, args, options) => {
          const host = options.stdio[0] === "pipe";
          const mcp = args.some((arg) => String(arg).endsWith("http-mcp.mjs"));
          const source = host
            ? ${JSON.stringify(hostSource)}
            : mcp
              ? "process.stdout.write('HUMMING_HTTP_MCP_READY\\\\n');process.on('SIGTERM',()=>process.exit(0));"
              : "setInterval(() => {}, 1000)";
          const child = spawn(process.execPath, ["-e", source], options);
          if (!host && !mcp) {
            uiStarted = true;
            child.once("exit", () => fs.writeFileSync(marker + ".ui-stopped", "yes"));
          }
          return child;
        },
        hostStartTimeoutMs: 150,
        startupHostStopTimeoutMs: 100,
        uiStopTimeoutMs: 100,
        killWaitMs: 100,
        onHostStopTimeout: message => {
          fs.writeFileSync(marker + ".timeout", "yes");
          ${scenario === "stderr" ? 'diagnostics = setInterval(() => process.stderr.write(message + "\\n"), 30);' : ""}
        },
      };
      runServeCli([], deps).catch(() => 1).then(code => {
        clearInterval(diagnostics);
        fs.writeFileSync(marker + ".launcher-done", "yes");
        process.exitCode = code;
      });
    `,
      );
      const runner = spawn("vp", ["run", "serve"], {
        cwd: root,
        env: { ...process.env, SERVE_TEST_MARKER: marker },
        stdio: ["ignore", "pipe", "pipe"],
      });
      const exited = new Promise((resolve) => runner.once("exit", resolve));
      runner.stdout.resume();
      runner.stderr.resume();
      try {
        assert.equal(await waitForFile(`${marker}.capturing`, 4000), "yes");
        assert.equal(await waitForFile(`${marker}.timeout`, 1000), "yes");
        if (scenario !== "startup-ui-cleanup") runner[scenario].destroy();
        await new Promise((resolve) => setTimeout(resolve, 250));
        assert.equal(
          await waitForFile(`${marker}.crashed`, 50),
          null,
          "launcher crashed while host captured",
        );
        assert.equal(await waitForFile(`${marker}.launcher-done`, 50), null);
        if (scenario === "startup-ui-cleanup")
          assert.equal(
            await waitForFile(`${marker}.ui-stopped`, 100),
            "yes",
            "owned UI remained running while capture was blocked",
          );
        await writeFile(`${marker}.release`, "yes");
        assert.equal(await waitForFile(`${marker}.saved`, 2000), "yes");
        assert.equal(await exited, 1);
      } finally {
        await writeFile(`${marker}.release`, "yes");
        let cleanupTimer;
        try {
          await Promise.race([
            exited,
            new Promise((resolve) => {
              cleanupTimer = setTimeout(resolve, 8500);
            }),
          ]);
        } finally {
          clearTimeout(cleanupTimer);
        }
        if (runner.exitCode === null) runner.kill("SIGKILL");
        await removeSyntheticRoot(root);
      }
    },
  );
}

test("a completed host frame is parsed before stdout closes and does not pin the launcher", async () => {
  const root = await syntheticRoot();
  const marker = path.join(root, "synthetic-host");
  const runnerSource = `
    import { EventEmitter } from "node:events";
    import { spawn } from "node:child_process";
    import { runServeCli } from ${JSON.stringify(pathToFileURL(path.join(repo, "scripts", "serve.mjs")).href)};
    const root = ${JSON.stringify(root)};
    const signals = new EventEmitter();
    let uiStarted = false;
    const uiSource = "setInterval(() => {}, 1000);";
    const hostSource = ${JSON.stringify(`
      const { spawn } = require("node:child_process");
      const fs = require("node:fs");
      const marker = process.env.SERVE_TEST_MARKER;
      process.stdout.write("HUMMING_HOST_READY\\n");
      process.stdin.on("data", () => {
        fs.writeFileSync(marker + ".stop-requested", "yes");
        process.stdout.write(String.fromCharCode(30) + "HUMMING_HOST_STOPPED" + String.fromCharCode(31), () => {
          const workerSource = "const fs=require('node:fs');const marker=process.env.SERVE_TEST_MARKER;fs.writeFileSync(marker+'.worker-started','yes');setTimeout(()=>fs.writeFileSync(marker+'.worker-exited','yes'),2500);";
          spawn(process.execPath, ["-e", workerSource], {
            stdio: ["ignore", 1, 2],
            cwd: process.env.SystemRoot,
            windowsHide: true,
            env: process.env,
          });
          const startup = setInterval(() => {
            if (fs.existsSync(marker + ".worker-started")) {
              clearInterval(startup);
              process.exit(0);
            }
          }, 10);
        });
      });
    `)};
    const dependencies = {
      repositoryRoot: root,
      platform: "win32",
      signalEmitter: signals,
      probeUi: async () => uiStarted,
      probeMcpPort: async () => true,
      spawnProcess: (_executable, args, options) => {
        const host = options.stdio[0] === "pipe";
        const mcp = args.some((arg) => String(arg).endsWith("http-mcp.mjs"));
        const mcpSource = "setInterval(()=>{},1000);process.stdout.write('HUMMING_HTTP_MCP_READY\\\\n');process.on('SIGTERM',()=>process.exit(0));";
        const child = spawn(process.execPath, ["-e", host ? hostSource : mcp ? mcpSource : uiSource], {
          ...options,
        });
        if (mcp) child.stdout.once("data", () => setTimeout(() => signals.emit("SIGINT"), 1000));
        if (!host && !mcp) uiStarted = true;
        return child;
      },
      hostStopTimeoutMs: 5000,
      hostControlWriteTimeoutMs: 1000,
      hostAckDrainTimeoutMs: 2000,
      uiStopTimeoutMs: 100,
      killWaitMs: 100,
      askToStop: async () => true,
      writeOutput: () => {},
      writeHostOutput: () => {},
      writeError: (text) => process.stderr.write(text),
    };
    runServeCli([], dependencies).then((code) => { process.exitCode = code; });
  `;
  const runner = spawn(process.execPath, ["--input-type=module", "-e", runnerSource], {
    env: { ...process.env, SERVE_TEST_MARKER: marker },
    stdio: ["ignore", "ignore", "pipe"],
  });
  let runnerStderr = "";
  runner.stderr.setEncoding("utf8");
  runner.stderr.on("data", (chunk) => {
    runnerStderr += chunk;
  });
  try {
    const stopRequested = await waitForFile(`${marker}.stop-requested`, 4_000);
    assert.equal(stopRequested, "yes");
    const result = await new Promise((resolve) => {
      const timer = setTimeout(() => resolve(null), 5_000);
      runner.once("exit", (code, signal) => {
        clearTimeout(timer);
        resolve({ code, signal });
      });
    });
    assert.ok(result, "launcher did not exit after its synthetic host exited");
    assert.equal(result.code, 0, runnerStderr);
    assert.equal(await waitForFile(`${marker}.worker-started`, 500), "yes");
    assert.equal(await waitForFile(`${marker}.worker-exited`, 50), null);
  } finally {
    if (runner.exitCode === null) runner.kill("SIGKILL");
    await waitForFile(`${marker}.worker-exited`, 3_000);
    await new Promise((resolve) => setTimeout(resolve, 250));
    for (let attempt = 0; ; attempt += 1) {
      try {
        await removeSyntheticRoot(root);
        break;
      } catch (cause) {
        // A cleanup failure must fail the test, even when the test body also failed.
        // oxlint-disable-next-line no-unsafe-finally
        if (cause.code !== "EBUSY" || attempt === 9) throw cause;
        await new Promise((resolve) => setTimeout(resolve, 100));
      }
    }
  }
});
