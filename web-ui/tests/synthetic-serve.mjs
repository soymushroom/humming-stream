import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { accessSync, constants } from "node:fs";
import { mkdir, rm, writeFile } from "node:fs/promises";
import { createServer } from "node:net";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { randomUUID } from "node:crypto";
import { chromium } from "playwright";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StreamableHTTPClientTransport } from "@modelcontextprotocol/sdk/client/streamableHttp.js";
import WebSocket from "ws";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
const project = path.join(root, "projects", `synthetic-ui-${randomUUID()}`);
const profile = path.join(project, "synthetic.yaml");
const marker = path.join(project, "request-stop");
const plugin = path.join(
  root,
  "build-vp",
  "humming_synthetic_vst_artefacts",
  "Release",
  "VST3",
  "Humming Synthetic.vst3",
);
const chromePath = [
  process.env.CHROME_PATH,
  "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
  "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
]
  .filter(Boolean)
  .find((candidate) => {
    try {
      accessSync(candidate, constants.X_OK);
      return true;
    } catch {
      return false;
    }
  });
assert.ok(chromePath, "Chrome or Edge is required");

const listener = createServer();
await new Promise((resolve) => listener.listen(0, "127.0.0.1", resolve));
const mcpPort = listener.address().port;
await new Promise((resolve) => listener.close(resolve));
await mkdir(path.dirname(project), { recursive: true });
await mkdir(project, { recursive: false });
await writeFile(
  profile,
  `schemaVersion: 2
instrumentId: hummingbird
midi:
  channel: 5
  velocity: 96
  stageGapMs: 100
  singleNoteMappings: {E2: 40}
  chordShapeKeys: {}
  strumKeys: {}
  controllers: {autoSustain: 54}
  controllerValues: {autoSustainOff: 127}
notationMappings:
  chords: {}
logicalActions:
  singleNote:
    instrumentSelection: {method: instrumentSelectKey, midiNote: 17}
articulations:
  normal: {trigger: normalKey}
`,
);
const child = spawn(
  "vp",
  [
    "run",
    "serve",
    "--",
    "--project",
    project,
    "--plugin",
    plugin,
    "--profile",
    profile,
    "--mcp-port",
    String(mcpPort),
  ],
  {
    cwd: root,
    env: {
      ...process.env,
      HUMMING_SYNTHETIC_SILENT: "1",
      HUMMING_TEST_STOP_MARKER: marker,
      NODE_OPTIONS: `${process.env.NODE_OPTIONS ?? ""} --import=${pathToFileURL(path.join(root, "web-ui", "tests", "serve-terminal.mjs")).href}`,
    },
    stdio: ["pipe", "pipe", "pipe"],
  },
);
let output = "",
  exited;
child.stdout.on("data", (chunk) => {
  output += chunk;
});
child.stderr.on("data", (chunk) => {
  output += chunk;
});
const exit = new Promise((resolve) => {
  child.once("error", (error) => {
    exited = { error };
    resolve(exited);
  });
  child.once("exit", (code, signal) => {
    exited = { code, signal };
    resolve(exited);
  });
});
async function waitFor(predicate, message, timeout = 120000) {
  const deadline = Date.now() + timeout;
  while (Date.now() < deadline) {
    if (await predicate()) return;
    if (exited) throw new Error(`${message}: serve exited ${JSON.stringify(exited)}\n${output}`);
    await new Promise((resolve) => setTimeout(resolve, 50));
  }
  throw new Error(`${message}: timeout\n${output}`);
}

let client,
  browser,
  page,
  closeError,
  safelyStopped = false;
try {
  await waitFor(
    () => output.includes("UI, headless VST host, and HTTP MCP are ready"),
    "serve readiness",
  );
  client = new Client({ name: "synthetic-ui-test", version: "1.0.0" });
  await client.connect(
    new StreamableHTTPClientTransport(new URL(`http://127.0.0.1:${mcpPort}/mcp`)),
  );
  async function call(name, args = {}) {
    const result = await client.callTool({ name, arguments: args });
    assert.notEqual(result.isError, true, `${name}: ${JSON.stringify(result)}`);
    return JSON.parse(result.content[0].text);
  }
  const note = {
    beatOffset: "0/1",
    duration: "4/1",
    kind: "singleNote",
    notation: "E2",
    articulation: "normal",
  };
  await call("applyScoreBatch", {
    expectedRevision: 0,
    operations: [
      {
        op: "appendMeasures",
        measures: Array.from({ length: 12 }, () => ({ timeSignature: "4/4", notes: [note] })),
      },
    ],
  });
  await call("stopPlayback");
  await waitFor(async () => (await call("getPlaybackStatus")).state === "Stopped", "initial stop");
  const measures = await call("listMeasures", { limit: 20 });
  const first = measures.measures[0].id;

  browser = await chromium.launchPersistentContext(path.join(project, "browser-profile"), {
    executablePath: chromePath,
    headless: true,
    args: ["--mute-audio", "--no-first-run", "--no-default-browser-check"],
  });
  page = await browser.newPage();
  page.on("pageerror", (error) => console.error("Browser error:", error));
  await page.addInitScript(() => {
    const original = AudioWorkletNode.prototype.connect;
    window.__pcmPeak = 0;
    window.__pcmLastNonzero = performance.now();
    window.__pcmPackets = 0;
    const NativeWebSocket = window.WebSocket;
    window.WebSocket = class extends NativeWebSocket {
      constructor(...args) {
        super(...args);
        this.addEventListener("message", (event) => {
          if (typeof event.data !== "string") window.__pcmPackets++;
        });
      }
    };
    AudioWorkletNode.prototype.connect = function (destination) {
      const splitter = this.context.createChannelSplitter(2);
      const analyser = this.context.createAnalyser();
      const mute = this.context.createGain();
      mute.gain.value = 0;
      window.__pcmAnalyser = analyser;
      analyser.fftSize = 2048;
      original.call(this, destination);
      original.call(this, splitter);
      splitter.connect(analyser, 0);
      analyser.connect(mute);
      mute.connect(destination);
      const data = new Float32Array(analyser.fftSize);
      setInterval(() => {
        if (window.__pcmAnalyser !== analyser) return;
        analyser.getFloatTimeDomainData(data);
        window.__pcmCurrent = Math.max(...data.map(Math.abs));
        if (window.__pcmCurrent > 0.01) window.__pcmLastNonzero = performance.now();
        window.__pcmPeak = Math.max(window.__pcmPeak, window.__pcmCurrent);
      }, 20);
      return destination;
    };
  });
  await page.goto("http://127.0.0.1:5173/");
  await page.locator(".measure[data-measure-id]").nth(11).waitFor();
  await page.getByRole("button", { name: "音声を有効化" }).click();
  await page.getByRole("button", { name: "音声を切断" }).waitFor();
  await page.waitForFunction(() => window.__pcmPackets > 0);
  const second = new WebSocket("ws://127.0.0.1:8765");
  await new Promise((resolve, reject) => {
    second.once("error", reject);
    second.once("open", resolve);
  });
  const rejected = new Promise((resolve, reject) => {
    second.once("error", reject);
    second.once("message", (data) => resolve(JSON.parse(data.toString())));
  });
  second.send(JSON.stringify({ type: "subscribePcm" }));
  assert.deepEqual(await rejected, { type: "pcmSubscription", ok: false });
  second.close();
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await page.waitForFunction(() => window.__pcmPeak >= 0.24, null, { timeout: 15000 });
  await page.getByRole("button", { name: "音声を切断" }).click();
  await page.getByRole("button", { name: "音声を有効化" }).waitFor();
  assert.equal((await call("getPlaybackStatus")).state, "Playing");
  const packetsBeforeRestart = await page.evaluate(() => window.__pcmPackets);
  await page.getByRole("button", { name: "音声を有効化" }).click();
  await page.getByRole("button", { name: "音声を切断" }).waitFor();
  await page.waitForFunction((previous) => window.__pcmPackets > previous, packetsBeforeRestart);
  await page.getByRole("button", { name: "停止", exact: true }).click();
  await waitFor(async () => (await call("getPlaybackStatus")).state === "Stopped", "stopped");
  await page.getByRole("button", { name: "音声を切断" }).waitFor();
  await page.waitForFunction(
    () => window.__pcmCurrent === 0 && performance.now() - window.__pcmLastNonzero > 600,
    null,
    { timeout: 10000 },
  );
  await page.evaluate(() => {
    window.__pcmPeak = 0;
  });
  await call("startPlayback", { position: { measureId: first, beatOffset: "0/1" } });
  await page.waitForFunction(() => window.__pcmPeak >= 0.24, null, { timeout: 15000 });
  await call("stopPlayback");
  await waitFor(async () => (await call("getPlaybackStatus")).state === "Stopped", "final stop");
  safelyStopped = true;
} catch (error) {
  console.error("Synthetic integration failed:", error);
  if (page) {
    console.error(
      "Audio status:",
      await page
        .locator('button[aria-label^="音声を"]')
        .getAttribute("aria-label")
        .catch(() => "unavailable"),
    );
    console.error(
      "Audio probe:",
      await page
        .evaluate(() => ({ peak: window.__pcmPeak, current: window.__pcmCurrent }))
        .catch(() => null),
    );
  }
  throw error;
} finally {
  if (client && !safelyStopped) {
    try {
      await client.callTool({ name: "stopPlayback", arguments: {} });
    } catch {}
  }
  if (!exited) await new Promise((resolve) => setTimeout(resolve, 3000));
  try {
    await browser?.close();
  } catch (error) {
    closeError = error;
  }
  try {
    await client?.close();
  } catch (error) {
    closeError ??= error;
  }
  if (!exited) await writeFile(marker, "stop");
  const result = await exit;
  if (result.code !== 0) {
    console.error(`Serve did not confirm safe shutdown; retained ${project}\n${output}`);
  } else {
    await rm(project, { recursive: true });
  }
  assert.equal(result.code, 0, "serve must confirm safe shutdown");
}
if (closeError) throw closeError;
console.log("Synthetic serve, HTTP MCP, UI and AudioWorklet output passed.");
