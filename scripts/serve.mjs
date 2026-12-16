import { spawn as spawnProcess } from "node:child_process";
import { createServer as createNetServer } from "node:net";
import { mkdir, realpath, stat } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { setTimeout as delay } from "node:timers/promises";
import { createInterface } from "node:readline";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const hostReadyMarker = "HUMMING_HOST_READY";
const hostStoppedMarker = "\x1eHUMMING_HOST_STOPPED\x1f";
const hostRolledBackMarker = "\x1eHUMMING_HOST_ROLLED_BACK\x1f";
const uiUrl = "http://127.0.0.1:5173/";
const httpMcpReadyMarker = "HUMMING_HTTP_MCP_READY";
const hostStartTimeoutMs = 120_000;
const uiStartTimeoutMs = 30_000;
const httpMcpStartTimeoutMs = 15_000;
const hostStopTimeoutMs = 120_000;
const uiStopTimeoutMs = 5_000;

// Keep these listeners for the process lifetime, including queued write errors
// after CLI completion. A logging failure must never end an active capture.
const outputFailures = new WeakMap();
for (const stream of [process.stdout, process.stderr]) {
  stream.on("error", (error) => {
    outputFailures.set(stream, error);
  });
}

function writeOutputSafely(stream, text) {
  if (outputFailures.has(stream) || stream.destroyed) return;
  try {
    stream.write(text);
  } catch (error) {
    outputFailures.set(stream, error);
  }
}

export function parseServeArgs(argv) {
  const args = argv[0] === "--" ? argv.slice(1) : argv;
  const options = { project: null, plugin: null, profile: null, mcpPort: 8766, help: false };
  const seen = new Set();
  for (let i = 0; i < args.length; i += 1) {
    const option = args[i];
    if (option === "--help" || option === "-h") {
      options.help = true;
      continue;
    }
    if (!["--project", "--plugin", "--profile", "--mcp-port"].includes(option)) {
      throw new Error(`Unknown option: ${option}`);
    }
    if (seen.has(option)) throw new Error(`Option may only be specified once: ${option}`);
    const value = args[++i];
    if (!value || value.startsWith("--")) throw new Error(`Expected a value after ${option}`);
    if (
      option === "--mcp-port" &&
      (!/^[0-9]+$/.test(value) || Number(value) < 1 || Number(value) > 65535)
    )
      throw new Error(`Invalid port after ${option}`);
    seen.add(option);
    if (option === "--mcp-port") options.mcpPort = Number(value);
    else options[option.slice(2)] = value;
  }
  return options;
}

function isWithin(parent, candidate) {
  const relative = path.relative(parent, candidate);
  return (
    relative === "" ||
    (relative !== ".." && !relative.startsWith(`..${path.sep}`) && !path.isAbsolute(relative))
  );
}

async function realpathWithMissingTail(target, fs) {
  let current = target;
  const tail = [];
  while (true) {
    try {
      return path.resolve(await fs.realpath(current), ...tail);
    } catch (error) {
      if (error.code !== "ENOENT" && error.code !== "ENOTDIR") throw error;
      const parent = path.dirname(current);
      if (parent === current) throw error;
      tail.unshift(path.basename(current));
      current = parent;
    }
  }
}

async function requirePath(fs, target, label, directory = false) {
  let info;
  try {
    info = await stat(target);
  } catch {
    throw new Error(`${label} not found: ${target}`);
  }
  if (directory ? !info.isDirectory() : !info.isFile()) {
    throw new Error(`${label} is not a ${directory ? "directory" : "file"}: ${target}`);
  }
}

export async function resolveServePaths(
  options,
  { repositoryRoot = root, platform = process.platform, fs = { mkdir, realpath, stat } } = {},
) {
  if (platform !== "win32") throw new Error("vp run serve is supported on Windows only.");

  const repo = await fs.realpath(repositoryRoot);
  const host = path.join(repositoryRoot, "build-vp", "Release", "humming_vst_host.exe");
  const httpMcpScript = path.join(repositoryRoot, "scripts", "http-mcp.mjs");
  const vite = path.join(repositoryRoot, "web-ui", "node_modules", "vite-plus", "bin", "vp");
  const defaultProfile = path.join(
    repositoryRoot,
    "vst-host-server",
    "instruments",
    "hummingbird.yaml",
  );
  const profile = path.resolve(repositoryRoot, options.profile ?? defaultProfile);
  const plugin = options.plugin == null ? null : path.resolve(repositoryRoot, options.plugin);
  const project = path.resolve(repositoryRoot, options.project ?? path.join("projects", "default"));
  const ignoredProjects = path.join(repo, "projects");

  await requirePath(
    fs,
    host,
    "Release VST host (run `vp run build` explicitly; serve never builds)",
  );
  await requirePath(fs, httpMcpScript, "HTTP MCP server script");
  await requirePath(fs, vite, "Vite dependencies (run `vp install --frozen-lockfile`)");
  await requirePath(fs, profile, "Hummingbird profile");
  if (plugin) await requirePath(fs, plugin, "VST3 plugin", true);

  if (isWithin(project, repo)) {
    throw new Error("The project directory cannot be the repository root or one of its parents.");
  }
  if (isWithin(repo, project) && !isWithin(ignoredProjects, project)) {
    throw new Error(
      "Projects inside the repository must be under the ignored projects\\ directory.",
    );
  }
  const canonicalProject = await realpathWithMissingTail(project, fs);
  if (isWithin(canonicalProject, repo)) {
    throw new Error("The project directory cannot be the repository root or one of its parents.");
  }
  if (isWithin(repo, canonicalProject) && !isWithin(ignoredProjects, canonicalProject)) {
    throw new Error(
      "Projects inside the repository must be under the ignored projects\\ directory.",
    );
  }
  await fs.mkdir(project, { recursive: true });
  const realProject = await fs.realpath(project);
  await requirePath(fs, realProject, "Project", true);
  if (isWithin(repo, realProject) && !isWithin(ignoredProjects, realProject)) {
    throw new Error(
      "Projects inside the repository must be under the ignored projects\\ directory.",
    );
  }
  if (isWithin(realProject, repo)) {
    throw new Error("The project directory cannot be the repository root or one of its parents.");
  }

  return { repositoryRoot, host, httpMcpScript, vite, profile, plugin, project: realProject };
}

function makeChild(executable, args, options, dependencies, readyMarker = null) {
  const child = dependencies.spawnProcess(executable, args, options);
  let resolveExit;
  let resolveReady;
  let resolveCompletion;
  const life = {
    child,
    outcome: null,
    completionAcknowledged: false,
    rollbackAcknowledged: false,
    outputEnded: false,
    onExit: null,
    controlError: null,
    unexpectedDuringStop: null,
    stopRequested: false,
    outputReleased: false,
    exitPromise: new Promise((resolve) => {
      resolveExit = resolve;
    }),
    completionPromise: new Promise((resolve) => {
      resolveCompletion = resolve;
    }),
    readyPromise: readyMarker
      ? new Promise((resolve) => {
          resolveReady = resolve;
        })
      : Promise.resolve(),
  };
  const markOutputEnd = () => {
    life.outputEnded = true;
    resolveCompletion(false);
  };
  child.stdout?.once?.("end", markOutputEnd);
  child.stdout?.once?.("close", markOutputEnd);
  const finish = (outcome) => {
    if (life.outcome) return;
    life.outcome = outcome;
    resolveExit(outcome);
    life.onExit?.(outcome);
  };
  child.once("error", (error) => finish({ error }));
  child.once("exit", (code, signal) => finish({ code, signal }));
  child.stdin?.on?.("error", (error) => {
    life.controlError ??= error;
  });

  if (readyMarker) {
    let output = "";
    const handleLine = (line) => {
      if (line.includes(readyMarker)) resolveReady();
      if (line) dependencies.writeHostOutput(`${line}\n`);
    };
    const handleOutput = (text = "", flush = false) => {
      output += text;
      let frameAt;
      let frame;
      while (true) {
        const stoppedAt = output.indexOf(hostStoppedMarker);
        const rolledBackAt = output.indexOf(hostRolledBackMarker);
        if (stoppedAt === -1 && rolledBackAt === -1) break;
        if (stoppedAt !== -1 && (rolledBackAt === -1 || stoppedAt < rolledBackAt)) {
          frameAt = stoppedAt;
          frame = hostStoppedMarker;
        } else {
          frameAt = rolledBackAt;
          frame = hostRolledBackMarker;
        }
        const preceding = output.slice(0, frameAt);
        const lines = preceding.split(/\r?\n/);
        const partial = lines.pop() ?? "";
        for (const line of lines) handleLine(line);
        if (partial) handleLine(partial);
        life.completionAcknowledged = true;
        life.rollbackAcknowledged ||= frame === hostRolledBackMarker;
        resolveCompletion(true);
        output = output.slice(frameAt + frame.length);
      }
      const lines = output.split(/\r?\n/);
      output = lines.pop() ?? "";
      for (const line of lines) handleLine(line);
      if (flush && output) {
        handleLine(output);
        output = "";
      }
    };
    child.stdout.on("data", (chunk) => handleOutput(chunk.toString()));
    child.stdout.on("end", () => handleOutput("", true));
  }
  return life;
}

function describeOutcome(outcome) {
  if (outcome.error) return outcome.error.message;
  if (outcome.signal) return `signal ${outcome.signal}`;
  return `exit code ${outcome.code}`;
}

function failedOutcome(outcome, allowSignal = false) {
  return (
    outcome?.error ||
    (!allowSignal && outcome?.signal != null) ||
    (outcome?.code !== undefined && outcome.code !== null && outcome.code !== 0)
  );
}

function missingHostCompletion(outcome, life, startupCleanup = false) {
  return (
    outcome?.code === 0 &&
    (startupCleanup
      ? !life.rollbackAcknowledged
      : !life.completionAcknowledged || life.rollbackAcknowledged)
  );
}

async function waitForUi(life, { signal, probeUi, timeoutMs, stableMs }) {
  const deadline = Date.now() + timeoutMs;
  let healthySince = null;
  while (Date.now() < deadline) {
    if (signal?.aborted) throw new Error("Startup interrupted.");
    if (life.outcome)
      throw new Error(`Web UI exited before it was ready (${describeOutcome(life.outcome)}).`);
    if (await probeUi()) {
      healthySince ??= Date.now();
      if (Date.now() - healthySince >= stableMs) return;
    } else {
      healthySince = null;
    }
    await delay(150, undefined, { signal }).catch(() => {
      if (signal?.aborted) throw new Error("Startup interrupted.");
    });
  }
  throw new Error(`Web UI did not become ready at ${uiUrl} within ${timeoutMs / 1000} seconds.`);
}

async function waitForHost(life, { signal, timeoutMs, uiLife }) {
  let timer;
  let onAbort;
  const timeout = new Promise((_, reject) => {
    timer = setTimeout(
      () => reject(new Error(`VST host did not become ready within ${timeoutMs / 1000} seconds.`)),
      timeoutMs,
    );
  });
  const exited = life.exitPromise.then((outcome) => {
    throw new Error(`VST host exited before it was ready (${describeOutcome(outcome)}).`);
  });
  const uiExited = uiLife.exitPromise.then((outcome) => {
    throw new Error(`Web UI exited before VST host was ready (${describeOutcome(outcome)}).`);
  });
  const aborted = signal
    ? new Promise((_, reject) => {
        onAbort = () => reject(new Error("Startup interrupted."));
        if (signal.aborted) onAbort();
        else signal.addEventListener("abort", onAbort, { once: true });
      })
    : new Promise(() => {});
  try {
    await Promise.race([life.readyPromise, exited, uiExited, timeout, aborted]);
    if (life.outcome)
      throw new Error(`VST host exited before it was ready (${describeOutcome(life.outcome)}).`);
  } finally {
    clearTimeout(timer);
    if (onAbort) signal.removeEventListener("abort", onAbort);
  }
}

async function waitForProcessReady(life, { signal, timeoutMs, displayName, otherLives = [] }) {
  let timer;
  let onAbort;
  const timeout = new Promise((_, reject) => {
    timer = setTimeout(
      () =>
        reject(
          new Error(`${displayName} did not become ready within ${timeoutMs / 1000} seconds.`),
        ),
      timeoutMs,
    );
  });
  const exited = life.exitPromise.then((outcome) => {
    throw new Error(`${displayName} exited before it was ready (${describeOutcome(outcome)}).`);
  });
  const otherExited = otherLives.map(({ life: otherLife, displayName: otherName }) =>
    otherLife.exitPromise.then((outcome) => {
      throw new Error(
        `${otherName} exited before ${displayName} was ready (${describeOutcome(outcome)}).`,
      );
    }),
  );
  const aborted = signal
    ? new Promise((_, reject) => {
        onAbort = () => reject(new Error("Startup interrupted."));
        if (signal.aborted) onAbort();
        else signal.addEventListener("abort", onAbort, { once: true });
      })
    : new Promise(() => {});
  try {
    await Promise.race([life.readyPromise, exited, ...otherExited, timeout, aborted]);
    if (life.outcome)
      throw new Error(
        `${displayName} exited before it was ready (${describeOutcome(life.outcome)}).`,
      );
    for (const { life: otherLife, displayName: otherName } of otherLives) {
      if (otherLife.outcome)
        throw new Error(
          `${otherName} exited before ${displayName} was ready (${describeOutcome(otherLife.outcome)}).`,
        );
    }
  } finally {
    clearTimeout(timer);
    if (onAbort) signal.removeEventListener("abort", onAbort);
  }
}

async function waitForExit(life, timeoutMs) {
  if (!life || life.outcome) return life?.outcome ?? null;
  let timer;
  try {
    return await Promise.race([
      life.exitPromise,
      new Promise((resolve) => {
        timer = setTimeout(() => resolve(null), timeoutMs);
      }),
    ]);
  } finally {
    clearTimeout(timer);
  }
}

async function waitForHostCompletion(life, timeoutMs) {
  if (life.completionAcknowledged || life.outputEnded) return;
  let timer;
  try {
    await Promise.race([
      life.completionPromise,
      new Promise((resolve) => {
        timer = setTimeout(resolve, timeoutMs);
      }),
    ]);
  } finally {
    clearTimeout(timer);
  }
}

function releaseHostOutput(life) {
  if (!life || life.outputReleased) return;
  life.outputReleased = true;
  life.child.stdout?.unref?.();
}

async function stopUi(life, dependencies) {
  if (!life || life.outcome) return { outcome: life?.outcome ?? null, forced: false };
  life.stopRequested = true;
  life.child.kill("SIGTERM");
  let outcome = await waitForExit(life, dependencies.uiStopTimeoutMs);
  let forced = false;
  if (!outcome) {
    forced = true;
    life.child.kill("SIGKILL");
    outcome = await waitForExit(life, dependencies.killWaitMs);
    if (!outcome) {
      life.child.unref?.();
      life.child.stdin?.unref?.();
      life.child.stdout?.unref?.();
      life.child.stderr?.unref?.();
    }
  }
  return { outcome, forced };
}

async function stopHttpMcp(life) {
  if (!life || life.outcome) return { outcome: life?.outcome ?? null };
  life.stopRequested = true;
  life.child.kill("SIGTERM");
  return { outcome: await life.exitPromise };
}

async function stopHost(life, dependencies, startupCleanup = false) {
  if (!life) return { outcome: null, error: null };
  if (life.outcome?.code === 0 && !life.completionAcknowledged)
    await waitForHostCompletion(life, dependencies.hostAckDrainTimeoutMs);
  if (life.outcome) {
    releaseHostOutput(life);
    const missingCompletion = missingHostCompletion(life.outcome, life, startupCleanup);
    return {
      outcome: life.outcome,
      error: missingCompletion
        ? startupCleanup
          ? "VST host exited without confirming startup rollback and close."
          : "VST host exited without confirming successful state save and close."
        : null,
    };
  }
  let error = null;
  let writeTimer;
  if (life.child.stdin.destroyed) {
    error = "host control channel is closed";
  } else {
    try {
      const writeResult = await Promise.race([
        new Promise((resolve) => {
          life.child.stdin.write(startupCleanup ? "rollback\n" : "stop\n", (cause) =>
            resolve(cause ?? null),
          );
        }),
        new Promise((resolve) => {
          writeTimer = setTimeout(
            () => resolve(new Error("host control pipe write timed out")),
            dependencies.hostControlWriteTimeoutMs,
          );
        }),
      ]);
      if (writeResult) life.controlError ??= writeResult;
    } catch (cause) {
      life.controlError ??= cause;
    } finally {
      clearTimeout(writeTimer);
    }
  }
  if (life.controlError) error = `host control channel failed: ${life.controlError.message}`;
  const stopTimeoutMs = startupCleanup
    ? dependencies.startupHostStopTimeoutMs
    : dependencies.hostStopTimeoutMs;
  let outcome = await waitForExit(life, stopTimeoutMs);
  if (life.controlError && !error?.includes("host control channel failed"))
    error = `host control channel failed: ${life.controlError.message}`;
  if (outcome?.code === 0 && !life.completionAcknowledged)
    await waitForHostCompletion(life, dependencies.hostAckDrainTimeoutMs);
  if (!outcome) {
    const timeoutError = `VST host did not exit within ${stopTimeoutMs / 1000}s; keeping vp run serve active until the host exits to protect in-flight state capture.`;
    error = [error, timeoutError].filter(Boolean).join(" ");
    try {
      dependencies.onHostStopTimeout?.(timeoutError);
    } catch {
      // A closed output pipe must not let the parent CLI tear down the host.
    }
    // vp may terminate detached descendants when its script exits.
    outcome = await life.exitPromise;
  }
  if (outcome?.code === 0 && !life.completionAcknowledged)
    await waitForHostCompletion(life, dependencies.hostAckDrainTimeoutMs);
  if (outcome) releaseHostOutput(life);
  if (missingHostCompletion(outcome, life, startupCleanup))
    error = [
      error,
      startupCleanup
        ? "VST host exited without confirming startup rollback and close."
        : "VST host exited without confirming successful state save and close.",
    ]
      .filter(Boolean)
      .join(" ");
  return { outcome, error };
}

async function cleanupOwned(ui, host, httpMcp, dependencies, startupCleanup = false) {
  const errors = [];
  const uiStopping = stopUi(ui, dependencies).catch((error) => ({ error }));
  const mcpStopping = stopHttpMcp(httpMcp).catch((error) => ({ error }));
  const mcpStopped = await mcpStopping;
  if (mcpStopped.error)
    errors.push(`HTTP MCP server shutdown failed (${mcpStopped.error.message}).`);
  if (!mcpStopped.outcome && httpMcp)
    errors.push("HTTP MCP server process could not be confirmed stopped.");
  if (failedOutcome(mcpStopped.outcome, httpMcp?.stopRequested))
    errors.push(`HTTP MCP server shutdown failed (${describeOutcome(mcpStopped.outcome)}).`);
  if (host) {
    const stopped = await stopHost(host, dependencies, startupCleanup);
    if (stopped.error) errors.push(stopped.error);
    if (failedOutcome(stopped.outcome)) {
      errors.push(`VST host shutdown failed (${describeOutcome(stopped.outcome)}).`);
    }
    if (!stopped.outcome) errors.push("VST host process could not be confirmed stopped.");
  }
  if (ui) {
    const stopped = await uiStopping;
    if (stopped.error) errors.push(`Web UI shutdown failed (${stopped.error.message}).`);
    if (stopped.forced) errors.push("Web UI required forced termination.");
    if (!stopped.outcome) errors.push("Web UI process could not be confirmed stopped.");
    if (failedOutcome(stopped.outcome, ui.stopRequested)) {
      errors.push(`Web UI shutdown failed (${describeOutcome(stopped.outcome)}).`);
    }
  }
  return errors;
}

const defaultDependencies = {
  spawnProcess,
  writeHostOutput: (text) => writeOutputSafely(process.stdout, text),
  writeUiOutput: (text) => writeOutputSafely(process.stdout, text),
  writeUiError: (text) => writeOutputSafely(process.stderr, text),
  probeUi: async () => {
    try {
      const response = await fetch(uiUrl, { signal: AbortSignal.timeout(750) });
      return response.ok;
    } catch {
      return false;
    }
  },
  probeMcpPort: (port) =>
    new Promise((resolve) => {
      const probe = createNetServer();
      probe.once("error", () => resolve(false));
      probe.listen(port, "127.0.0.1", () => probe.close(() => resolve(true)));
    }),
  uiStartTimeoutMs,
  uiReadyStabilityMs: 750,
  hostStartTimeoutMs,
  httpMcpStartTimeoutMs,
  hostStopTimeoutMs,
  startupHostStopTimeoutMs: 2_500,
  hostControlWriteTimeoutMs: 1_000,
  hostAckDrainTimeoutMs: 1_000,
  uiStopTimeoutMs,
  killWaitMs: 1_000,
};

export async function startServe(options, dependencies = {}) {
  const deps = { ...defaultDependencies, ...dependencies };
  const serveOptions = { ...options, mcpPort: options.mcpPort ?? 8766 };
  const signal = dependencies.signal;
  let state = "starting-ui";
  let paths;
  let ui;
  let host;
  let httpMcp;
  try {
    if (!(await deps.probeMcpPort(serveOptions.mcpPort)))
      throw new Error(
        `http://127.0.0.1:${serveOptions.mcpPort}/mcp is already in use; no processes were started.`,
      );
    paths = await resolveServePaths(serveOptions, {
      repositoryRoot: dependencies.repositoryRoot ?? root,
      platform: dependencies.platform ?? process.platform,
      fs: dependencies.fs,
    });
    if (await deps.probeUi())
      throw new Error(`${uiUrl} is already in use; no processes were started.`);
    ui = makeChild(
      process.execPath,
      [paths.vite, "dev", "--host", "127.0.0.1", "--strictPort"],
      {
        cwd: path.join(paths.repositoryRoot, "web-ui"),
        stdio: ["ignore", "pipe", "pipe"],
        windowsHide: true,
        detached: true,
      },
      deps,
    );
    ui.child.stdout?.on("data", (chunk) => deps.writeUiOutput(chunk));
    ui.child.stderr?.on("data", (chunk) => deps.writeUiError(chunk));
    await waitForUi(ui, {
      signal,
      probeUi: deps.probeUi,
      timeoutMs: deps.uiStartTimeoutMs,
      stableMs: deps.uiReadyStabilityMs,
    });

    state = "starting-host";
    host = makeChild(
      paths.host,
      [
        "--serve",
        "--controlled-shutdown",
        "--profile",
        paths.profile,
        ...(paths.plugin ? ["--plugin", paths.plugin] : []),
      ],
      { cwd: paths.project, stdio: ["pipe", "pipe", "inherit"], windowsHide: true, detached: true },
      deps,
      hostReadyMarker,
    );
    await waitForHost(host, { signal, timeoutMs: deps.hostStartTimeoutMs, uiLife: ui });
    if (signal?.aborted) throw new Error("Startup interrupted.");
    httpMcp = makeChild(
      process.execPath,
      [paths.httpMcpScript, "--port", String(serveOptions.mcpPort)],
      {
        cwd: paths.repositoryRoot,
        stdio: ["ignore", "pipe", "inherit"],
        windowsHide: true,
        detached: true,
      },
      deps,
      httpMcpReadyMarker,
    );
    await waitForProcessReady(httpMcp, {
      signal,
      timeoutMs: deps.httpMcpStartTimeoutMs,
      displayName: "HTTP MCP server",
      otherLives: [
        { life: ui, displayName: "Web UI" },
        { life: host, displayName: "VST host" },
      ],
    });
    if (signal?.aborted) throw new Error("Startup interrupted.");
    state = "running";
  } catch (cause) {
    state = "cleaning";
    const cleanupErrors = await cleanupOwned(ui, host, httpMcp, deps, true);
    const details = cleanupErrors.length ? ` Cleanup issues: ${cleanupErrors.join(" ")}` : "";
    throw new Error(`${cause.message}${details}`, { cause });
  }

  let resolveDone;
  const done = new Promise((resolve) => {
    resolveDone = resolve;
  });
  let stopPromise = null;
  const controller = {
    get state() {
      return state;
    },
    project: paths.project,
    httpMcpUrl: `http://127.0.0.1:${serveOptions.mcpPort}/mcp`,
    done,
    requestStop(confirmed) {
      if (!confirmed) {
        if (state === "confirming-stop") state = "running";
        return Promise.resolve({ code: 0, keptRunning: true });
      }
      if (stopPromise) return stopPromise;
      if (state !== "running" && state !== "confirming-stop") return done;
      state = "stopping";
      stopPromise = (async () => {
        const errors = [];
        const mcpStopped = await stopHttpMcp(httpMcp);
        if (!mcpStopped.outcome)
          errors.push("HTTP MCP server process could not be confirmed stopped.");
        if (failedOutcome(mcpStopped.outcome, httpMcp.stopRequested)) {
          errors.push(`HTTP MCP server shutdown failed (${describeOutcome(mcpStopped.outcome)}).`);
        }
        if (httpMcp.unexpectedDuringStop)
          errors.push(
            `HTTP MCP server exited unexpectedly during shutdown (${describeOutcome(httpMcp.unexpectedDuringStop)}).`,
          );
        const stopped = await stopHost(host, deps);
        if (stopped.error) errors.push(stopped.error);
        if (failedOutcome(stopped.outcome)) {
          errors.push(`VST host shutdown failed (${describeOutcome(stopped.outcome)}).`);
        }
        if (!stopped.outcome) errors.push("VST host process could not be confirmed stopped.");
        if (ui.unexpectedDuringStop)
          errors.push(
            `Web UI exited unexpectedly during host shutdown (${describeOutcome(ui.unexpectedDuringStop)}).`,
          );
        const uiStopped = await stopUi(ui, deps);
        if (uiStopped.forced) errors.push("Web UI required forced termination.");
        if (!uiStopped.outcome) errors.push("Web UI process could not be confirmed stopped.");
        if (failedOutcome(uiStopped.outcome, ui.stopRequested)) {
          errors.push(`Web UI shutdown failed (${describeOutcome(uiStopped.outcome)}).`);
        }
        state = errors.length ? "failed" : "stopped";
        const result = { code: errors.length ? 1 : 0, errors };
        resolveDone(result);
        return result;
      })();
      return stopPromise;
    },
    beginConfirmation() {
      if (state === "running") state = "confirming-stop";
    },
    cancelConfirmation() {
      if (state !== "confirming-stop") return false;
      state = "running";
      return true;
    },
  };

  const onUnexpectedExit = (name) => (outcome) => {
    if (state === "stopping") {
      if (name === "Web UI" && !ui.stopRequested) ui.unexpectedDuringStop = outcome;
      if (name === "HTTP MCP server" && !httpMcp.stopRequested)
        httpMcp.unexpectedDuringStop = outcome;
      return;
    }
    if (state !== "running" && state !== "confirming-stop") return;
    deps.onLifecycleFailure?.();
    state = "cleaning";
    void (async () => {
      const cleanupErrors = await cleanupOwned(ui, host, httpMcp, deps);
      const result = {
        code: 1,
        errors: [`${name} exited unexpectedly (${describeOutcome(outcome)}).`, ...cleanupErrors],
      };
      state = "failed";
      resolveDone(result);
    })();
  };
  ui.onExit = onUnexpectedExit("Web UI");
  host.onExit = onUnexpectedExit("VST host");
  httpMcp.onExit = onUnexpectedExit("HTTP MCP server");
  if (ui.outcome) ui.onExit(ui.outcome);
  if (host.outcome) host.onExit(host.outcome);
  if (httpMcp.outcome) httpMcp.onExit(httpMcp.outcome);
  return controller;
}

function askToStop(signal) {
  if (!process.stdin.isTTY) {
    writeOutputSafely(
      process.stderr,
      "Cannot confirm shutdown without an interactive terminal; all services are still running.\n",
    );
    return Promise.resolve(false);
  }
  const terminal = createInterface({ input: process.stdin, output: process.stdout });
  return new Promise((resolve) => {
    let answered = false;
    const finish = (confirmed) => {
      if (answered) return;
      answered = true;
      signal?.removeEventListener("abort", onAbort);
      terminal.close();
      resolve(confirmed);
    };
    const onAbort = () => finish(false);
    if (signal?.aborted) {
      finish(false);
      return;
    }
    signal?.addEventListener("abort", onAbort, { once: true });
    terminal.question(
      "Stop HTTP MCP and UI, then request host save/exit? The host will stop playback, confirm Stopped, then save plugin state. [y/N] ",
      (answer) => finish(/^(y|yes)$/i.test(answer.trim())),
    );
    terminal.once("close", () => finish(false));
  });
}

function printHelp() {
  writeOutputSafely(
    process.stdout,
    [
      "Usage: vp run serve [-- --project <path> --plugin <VST3 path> --profile <path> --mcp-port <port>]",
      "Paths are resolved from the repository root; the default project is projects/default.",
      "The HTTP MCP server listens at http://127.0.0.1:8766/mcp by default; --mcp-port changes its port.",
      "The Release host must already exist at build-vp/Release/humming_vst_host.exe.",
      "The command never builds, deletes project data, or starts Kontakt's GUI.",
      "",
    ].join("\n"),
  );
}

export async function runServeCli(argv, dependencies = {}) {
  const options = parseServeArgs(argv);
  if (options.help) {
    printHelp();
    return 0;
  }
  if ((dependencies.platform ?? process.platform) !== "win32") {
    throw new Error("vp run serve is supported on Windows only.");
  }
  const abort = new AbortController();
  const signalEmitter = dependencies.signalEmitter ?? process;
  const writeOutput =
    dependencies.writeOutput ?? ((text) => writeOutputSafely(process.stdout, text));
  const writeError = dependencies.writeError ?? ((text) => writeOutputSafely(process.stderr, text));
  let controller = null;
  let prompting = false;
  let confirmationAbort = null;
  const onSignal = async () => {
    if (!controller) {
      abort.abort();
      return;
    }
    if (controller.state !== "running" || prompting) return;
    prompting = true;
    controller.beginConfirmation();
    try {
      confirmationAbort = new AbortController();
      const activeAbort = confirmationAbort;
      const confirmed = await (dependencies.askToStop ?? askToStop)(activeAbort.signal);
      if (confirmed) await controller.requestStop(true);
      else if (controller.cancelConfirmation())
        writeError("Shutdown cancelled; both services are still running.\n");
    } catch (error) {
      const stillRunning = controller.cancelConfirmation();
      if (stillRunning) writeError(`Shutdown confirmation failed: ${error.message}\n`);
    } finally {
      confirmationAbort?.abort();
      confirmationAbort = null;
      prompting = false;
    }
  };
  signalEmitter.on("SIGINT", onSignal);
  signalEmitter.on("SIGTERM", onSignal);
  try {
    controller = await startServe(options, {
      ...dependencies,
      signal: abort.signal,
      onLifecycleFailure: () => confirmationAbort?.abort(),
      onHostStopTimeout:
        dependencies.onHostStopTimeout ?? ((message) => writeError(`${message}\n`)),
    });
    writeOutput(
      `UI, headless VST host, and HTTP MCP are ready at ${uiUrl} and ${controller.httpMcpUrl} (project: ${controller.project}). Press Ctrl+C to request shutdown.\n`,
    );
    const result = await controller.done;
    if (result.code !== 0) {
      writeError(`${result.errors.join("\n")}\n`);
      return 1;
    }
    return result.code;
  } finally {
    signalEmitter.off("SIGINT", onSignal);
    signalEmitter.off("SIGTERM", onSignal);
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  runServeCli(process.argv.slice(2))
    .then((code) => {
      process.exitCode = code;
    })
    .catch((error) => {
      writeOutputSafely(process.stderr, `${error.message}\n`);
      process.exitCode = 1;
    });
}
