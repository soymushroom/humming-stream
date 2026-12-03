import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import { mkdir, readFile, rm, stat, symlink, writeFile } from "node:fs/promises";
import path from "node:path";
import { randomUUID } from "node:crypto";
import { fileURLToPath } from "node:url";
import test from "node:test";
import { parseServeArgs, resolveServePaths, runServeCli, startServe } from "./serve.mjs";

const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");

async function syntheticRoot() {
  const root = path.join(repo, "build-vp", `.serve-test-${process.pid}-${randomUUID()}`);
  await mkdir(root);
  await mkdir(path.join(root, "build-vp", "Release"), { recursive: true });
  await mkdir(path.join(root, "node_modules", "vite", "bin"), { recursive: true });
  await mkdir(path.join(root, "vst-host-server", "instruments"), { recursive: true });
  await writeFile(path.join(root, "build-vp", "Release", "humming_vst_host.exe"), "synthetic host");
  await writeFile(path.join(root, "node_modules", "vite", "bin", "vite.js"), "synthetic UI");
  await writeFile(path.join(root, "vst-host-server", "instruments", "hummingbird.yaml"), "synthetic profile");
  await mkdir(path.join(root, "plugins", "synthetic.vst3"), { recursive: true });
  return root;
}

async function removeSyntheticRoot(root) {
  await rm(root, { recursive: true, force: true });
}

class FakeChild extends EventEmitter {
  constructor({ host, ready, exitCode, respondToStop = true, stopDelayMs = 0, writeError = null }) {
    super();
    this.stdout = new EventEmitter();
    this.stdin = new EventEmitter();
    this.stdin.destroyed = false;
    this.stdin.writes = [];
    this.stdin.write = (text, callback) => {
      this.stdin.writes.push(text);
      if (host && writeError) {
        setImmediate(() => {
          this.stdin.emit("error", writeError);
          callback?.(writeError);
        });
      } else {
        if (host && respondToStop && text === "stop\n")
          setTimeout(() => this.exitWith(exitCode), stopDelayMs);
        setImmediate(() => callback?.());
      }
        return true;
    };
    this.killCalls = [];
    if (ready) setImmediate(() => this.stdout.emit("data", Buffer.from("HUMMING_HOST_READY\n")));
  }

  kill(signal) {
    this.killCalls.push(signal);
    setImmediate(() => this.exitWith(null, signal));
    return true;
  }

  exitWith(code = 0, signal = null) {
    if (this.exitCode !== undefined) return;
    this.exitCode = code;
    this.signalCode = signal;
    this.emit("exit", code, signal);
  }
}

function fakeDependencies({
  hostReady = true,
  hostExitCode = 0,
  hostRespondsToStop = true,
  hostStopDelayMs = 0,
  hostWriteError = null,
  hostExitBeforeReady = true,
  portOccupied = false,
} = {}) {
  const children = [];
  let uiSpawned = false;
  const dependencies = {
    repositoryRoot: null,
    platform: "win32",
    spawnProcess: (_executable, args, options) => {
      const host = options.stdio[0] === "pipe";
      if (!host) uiSpawned = true;
      const child = new FakeChild({
        host,
        ready: host && hostReady,
        exitCode: hostExitCode,
        respondToStop: hostRespondsToStop,
        stopDelayMs: hostStopDelayMs,
        writeError: hostWriteError,
      });
      children.push({ child, args, options, host });
      if (host && !hostReady && hostExitBeforeReady) setImmediate(() => child.exitWith(hostExitCode));
      return child;
    },
    probeUi: async () => portOccupied || uiSpawned,
    writeHostOutput: () => {},
    uiStartTimeoutMs: 100,
    hostStartTimeoutMs: 100,
    startupHostStopTimeoutMs: 10,
    hostStopTimeoutMs: 30,
    uiStopTimeoutMs: 30,
    killWaitMs: 30,
  };
  return { children, dependencies };
}

test("parses serve paths and rejects duplicate or unknown options", () => {
  assert.deepEqual(parseServeArgs(["--project", "projects/demo", "--plugin", "C:\\Plugins\\test.vst3"]), {
    project: "projects/demo",
    plugin: "C:\\Plugins\\test.vst3",
    profile: null,
    help: false,
  });
  assert.equal(parseServeArgs(["--", "--profile", "profile.yaml"]).profile, "profile.yaml");
  assert.throws(() => parseServeArgs(["--project", "one", "--project", "two"]), /only be specified once/);
  assert.throws(() => parseServeArgs(["--unsafe"]), /Unknown option/);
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
      resolveServePaths({ project: "vst-host-server" }, { repositoryRoot: root, platform: "win32" }),
      /ignored projects/,
    );
    await assert.rejects(stat(path.join(root, "vst-host-server", "score_stream.db")));
    const alias = path.join(root, "external-link");
    await symlink(path.join(root, "vst-host-server"), alias, "junction");
    await assert.rejects(
      resolveServePaths({ project: path.join("external-link", "not-a-project") }, {
        repositoryRoot: root,
        platform: "win32",
      }),
      /ignored projects/,
    );
    await assert.rejects(stat(path.join(root, "vst-host-server", "not-a-project")));
  } finally {
    await removeSyntheticRoot(root);
  }
});

test("starts UI before the headless host and keeps both when shutdown is declined", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies();
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({
      project: null,
      plugin: path.join("plugins", "synthetic.vst3"),
      profile: null,
    }, dependencies);
    assert.equal(controller.state, "running");
    assert.equal(children.length, 2);
    assert.equal(children[0].host, false);
    assert.equal(children[1].host, true);
    assert.equal(children[0].options.detached, true);
    assert.equal(children[1].options.cwd, path.join(root, "projects", "default"));
    assert.deepEqual(children[1].args.slice(0, 2), ["--serve", "--controlled-shutdown"]);
    assert.equal(children[1].args.includes(path.join(root, "plugins", "synthetic.vst3")), true);

    assert.deepEqual(await controller.requestStop(false), { code: 0, keptRunning: true });
    assert.equal(controller.state, "running");
    assert.deepEqual(children.map(({ child }) => child.killCalls), [[], []]);

    const result = await controller.requestStop(true);
    assert.deepEqual(result, { code: 0, errors: [] });
    assert.equal(controller.state, "stopped");
    assert.deepEqual(children[1].child.stdin.writes, ["stop\n"]);
    assert.equal(children[0].child.killCalls.length, 1);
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
  const isReady = new Promise((resolve) => { ready = resolve; });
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
    assert.deepEqual(children.map(({ child }) => child.killCalls), [[], []]);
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

test("a host timeout never force-terminates a process that may still be capturing state", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies({ hostRespondsToStop: false });
  dependencies.repositoryRoot = root;
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /left running to protect in-flight state capture/);
    assert.equal(controller.state, "failed");
    assert.deepEqual(children[1].child.killCalls, []);
    assert.equal(children[0].child.killCalls.length, 1);
    assert.equal(children[1].child.exitCode, undefined);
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
  try {
    const controller = await startServe({}, dependencies);
    const result = await controller.requestStop(true);
    assert.equal(result.code, 1);
    assert.match(result.errors.join(" "), /EPIPE|broken pipe/i);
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
    assert.equal(children[1].child.stdin.writes[0], "stop\n");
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

test("an unexpected child exit aborts an open shutdown confirmation", async () => {
  const root = await syntheticRoot();
  const { children, dependencies } = fakeDependencies();
  const signals = new EventEmitter();
  let ready;
  const isReady = new Promise((resolve) => { ready = resolve; });
  let promptStarted;
  const started = new Promise((resolve) => { promptStarted = resolve; });
  let promptAborted = false;
  dependencies.repositoryRoot = root;
  dependencies.signalEmitter = signals;
  dependencies.writeOutput = (text) => {
    if (text.includes("are ready")) ready();
  };
  dependencies.writeError = () => {};
  dependencies.askToStop = (signal) => new Promise((resolve) => {
    promptStarted();
    signal.addEventListener("abort", () => {
      promptAborted = true;
      resolve(false);
    }, { once: true });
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
