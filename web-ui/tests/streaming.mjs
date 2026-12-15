import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdir, readFile, rm, writeFile } from "node:fs/promises";
import { createServer as createListener } from "node:net";
import { randomUUID } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { chromium } from "playwright";
import { createServer } from "vite";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StreamableHTTPClientTransport } from "@modelcontextprotocol/sdk/client/streamableHttp.js";
import { startHttpMcpServer } from "../../scripts/http-mcp.mjs";

const root = fileURLToPath(new URL("../..", import.meta.url));
const buildPath = process.env.HUMMING_TEST_BUILD_PATH ?? path.join(root, "build-vp");
const configuration = process.env.HUMMING_TEST_BUILD_CONFIG ?? "Release";
const project = path.join(root, "projects", `humming-streaming-${randomUUID()}`);
await mkdir(project, { recursive: true });
const profile = path.join(project, "synthetic.yaml");
const bundledProfile = await readFile(
  path.join(root, "vst-host-server", "instruments", "hummingbird.yaml"),
  "utf8",
);
const stageGap = bundledProfile.match(/stageGapMs:\s+(\d+)/)?.[1];
assert.ok(stageGap, "bundled selection timing is available to the synthetic regression");
await writeFile(
  profile,
  `schemaVersion: 2
instrumentId: hummingbird
midi:
  channel: 5
  velocity: 96
  stageGapMs: ${stageGap}
  singleNoteMappings: {E3: 40}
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
const listener = createListener();
await new Promise((resolve) => listener.listen(0, "127.0.0.1", resolve));
const port = listener.address().port;
await new Promise((resolve) => listener.close(resolve));
const host = spawn(
  path.join(buildPath, configuration, "humming_vst_host.exe"),
  [
    "--serve",
    "--controlled-shutdown",
    "--port",
    String(port),
    "--plugin",
    path.join(
      buildPath,
      "humming_synthetic_vst_artefacts",
      configuration,
      "VST3",
      "Humming Synthetic.vst3",
    ),
    "--profile",
    profile,
  ],
  { cwd: project, env: { ...process.env, HUMMING_SYNTHETIC_SILENT: "1" } },
);
let output = "";
host.stdout.on("data", (chunk) => (output += chunk));
host.stderr.on("data", (chunk) => (output += chunk));
const exited = new Promise((resolve, reject) => {
  host.once("exit", resolve);
  host.once("error", reject);
});
const vite = await createServer({
  server: { host: "127.0.0.1", port: 0 },
  logLevel: "error",
});
let browser, client, mcp;
async function call(name, args = {}) {
  const result = await client.callTool({ name, arguments: args });
  assert.notEqual(result.isError, true, `${name}: ${JSON.stringify(result)}`);
  return JSON.parse(result.content[0].text);
}
async function waitForState(state, timeout = 10000) {
  const deadline = Date.now() + timeout;
  while (Date.now() < deadline) {
    if ((await call("getPlaybackStatus")).state === state) return;
    await new Promise((resolve) => setTimeout(resolve, 50));
  }
  throw new Error(`Playback did not reach ${state}`);
}
try {
  const deadline = Date.now() + 15000;
  while (!output.includes("HUMMING_HOST_READY")) {
    assert.ok(Date.now() < deadline && host.exitCode === null, output || "host readiness timeout");
    await new Promise((resolve) => setTimeout(resolve, 20));
  }
  mcp = await startHttpMcpServer({ port: 0, hostPort: port });
  client = new Client({ name: "streaming-regression", version: "1.0.0" });
  await client.connect(new StreamableHTTPClientTransport(new URL(mcp.url)));
  await call("stopPlayback");
  while ((await call("getPlaybackStatus")).state !== "Stopped")
    await new Promise((resolve) => setTimeout(resolve, 20));
  await vite.listen();
  browser = await chromium.launch({
    executablePath:
      process.env.CHROME_PATH ?? "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
    headless: true,
    args: ["--mute-audio", "--no-first-run", "--no-default-browser-check"],
  });
  const page = await browser.newPage();
  await page.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
    window.__pcmPeak = 0;
    window.__pcmLastNonzero = 0;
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
    const connect = AudioWorkletNode.prototype.connect;
    AudioWorkletNode.prototype.connect = function (destination) {
      const analyser = this.context.createAnalyser();
      const splitter = this.context.createChannelSplitter(2);
      const mute = this.context.createGain();
      mute.gain.value = 0;
      connect.call(this, splitter);
      splitter.connect(analyser, 0);
      analyser.connect(mute);
      mute.connect(destination);
      const samples = new Float32Array(analyser.fftSize);
      setInterval(() => {
        analyser.getFloatTimeDomainData(samples);
        const peak = Math.max(...samples.map(Math.abs));
        window.__pcmPeak = Math.max(window.__pcmPeak, peak);
        if (peak >= 0.24) window.__pcmLastNonzero = performance.now();
      }, 20);
      return connect.call(this, destination);
    };
  }, `ws://127.0.0.1:${port}`);
  await page.goto(`http://127.0.0.1:${vite.httpServer.address().port}`);
  await page.getByRole("button", { name: "音声を有効化" }).click();
  await page.getByRole("button", { name: "音声を切断" }).waitFor();
  await page.waitForFunction(() => window.__pcmPackets > 0);
  const measure = {
    timeSignature: "4/4",
    notes: [
      {
        beatOffset: "0/1",
        duration: "4/1",
        kind: "singleNote",
        notation: "E3",
        articulation: "normal",
      },
    ],
  };
  await call("applyScoreBatch", {
    expectedRevision: 0,
    operations: [{ op: "appendMeasures", measures: [measure] }],
  });
  await page.locator(".measure[data-measure-id]").waitFor({ timeout: 5000 });
  const batch = await call("applyScoreBatch", {
    expectedRevision: 1,
    operations: [{ op: "appendMeasures", measures: Array.from({ length: 8 }, () => measure) }],
  });
  await page.waitForFunction(
    () => document.querySelectorAll(".measure[data-measure-id]").length > 1,
    null,
    { timeout: 5000 },
  );
  await call("startPlayback", {
    position: { measureId: batch.inserted[0].id, beatOffset: "0/1" },
  });
  for (let second = 0; second < 12; second++) {
    await page.waitForTimeout(1000);
    assert.equal(await page.getByRole("button", { name: "音声を切断" }).count(), 1);
    assert.equal((await call("getPlaybackStatus")).lastError, null);
    assert.ok(
      await page.evaluate(() => performance.now() - window.__pcmLastNonzero < 500),
      "worklet continues rendering signal, not just receiving packets",
    );
  }
  assert.ok((await page.evaluate(() => window.__pcmPeak)) >= 0.24, "worklet renders signal");
  assert.equal((await call("getPlaybackStatus")).lastError, null);
  await waitForState("WaitingForData");
  assert.ok((await page.locator(".measure[data-measure-id]").count()) <= 9);
  assert.equal(await page.getByText("楽譜を読み込んでいます…", { exact: true }).count(), 0);
  assert.equal(await page.getByRole("button", { name: "音声を切断" }).count(), 1);
  assert.equal((await call("getPlaybackStatus")).lastError, null);
  await call("stopPlayback");
  await page.waitForTimeout(100);
  const denseMeasure = {
    timeSignature: "1/4",
    notes: Array.from({ length: 4 }, (_, index) => ({
      beatOffset: `${index}/4`,
      duration: "1/4",
      kind: "singleNote",
      notation: "E3",
      articulation: "normal",
    })),
  };
  const stored = await call("listMeasures", { limit: 16 });
  await call("applyScoreBatch", {
    expectedRevision: (await call("getPlaybackStatus")).revision,
    operations: [
      {
        op: "replaceMeasureRange",
        firstMeasureId: stored.measures[0].id,
        measureCount: 9,
        replacementMeasures: Array.from({ length: 9 }, () => denseMeasure),
      },
    ],
  });
  await page.waitForFunction(() => document.querySelectorAll(".note").length >= 12);
  const applyTempo = async (bpm) => {
    await call("setPlaybackTempo", {
      bpm,
      expectedRevision: (await call("getPlaybackStatus")).revision,
    });
  };
  for (const bpm of [140, 180]) {
    if ((await call("getPlaybackStatus")).state !== "Stopped")
      await page.getByRole("button", { name: "停止", exact: true }).click();
    await waitForState("Stopped");
    await applyTempo(bpm);
    await page.getByRole("button", { name: "再生", exact: true }).click();
    await waitForState("Playing");
    await waitForState("WaitingForData");
    assert.equal((await call("getPlaybackStatus")).lastError, null);
  }
  await page.getByRole("button", { name: "停止", exact: true }).click();
  await waitForState("Stopped");
  await applyTempo(140);
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await waitForState("Playing");
  await applyTempo(180);
  await waitForState("WaitingForData");
  assert.equal((await call("getPlaybackStatus")).lastError, null);
  console.log(
    "Isolated HTTP MCP: external append, score display, sustained PCM, stopped/live tempo and dense score completion passed.",
  );
} catch (error) {
  console.error("Streaming failure:", error);
  if (client) console.error("Playback status:", JSON.stringify(await call("getPlaybackStatus")));
  console.error("Host output:", output);
  throw error;
} finally {
  if (client) await call("stopPlayback");
  await browser?.close();
  await client?.close();
  await mcp?.close();
  await vite.close();
  await new Promise((resolve) => setTimeout(resolve, 1500));
  if (host.exitCode === null) host.stdin.end("stop\n");
  const code = await exited;
  assert.equal(code, 0, `safe host shutdown failed; retained ${project}\n${output}`);
  await rm(project, { recursive: true, force: true });
}
