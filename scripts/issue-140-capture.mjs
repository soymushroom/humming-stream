// Issue #140 production-path capture: product score -> WebSocket API -> real Kontakt host -> PCM.
// Usage: node scripts/issue-140-capture.mjs <host.exe> <state.bin copy source> <output dir>
// The state file is copied into an isolated project directory; the source is never opened for writing.
import { spawn } from "node:child_process";
import { copyFileSync, createWriteStream, mkdirSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const WebSocket = createRequire(path.join(root, "web-ui", "package.json"))("ws");
const [hostExe, stateSource, outDir] = process.argv.slice(2).map((p) => path.resolve(p));
const port = 19140;
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const sampleRate = 48000;
const beatSeconds = 0.5;

const note = (beatOffset, duration, notation, articulation) => ({
  beatOffset,
  duration,
  kind: "singleNote",
  notation,
  articulation,
});
const measures = [
  {
    timeSignature: "4/4",
    notes: [
      note("0/1", "1/1", "E3", "normal"),
      note("2/1", "3/2", "E3", "normal"),
      note("3/1", "1/1", "G3", "legatoSlide"),
    ],
  },
  {
    timeSignature: "4/4",
    notes: [
      note("0/1", "3/2", "E3", "normal"),
      note("1/1", "1/1", "G3", "hammerOn"),
      note("2/1", "3/2", "G3", "normal"),
      note("3/1", "1/1", "E3", "pullOff"),
    ],
  },
  { timeSignature: "4/4", notes: [note("3/1", "2/1", "E3", "normal")] },
  { timeSignature: "4/4", notes: [note("0/1", "1/1", "G3", "legatoSlide")] },
];
// Absolute beats of every note onset, for windowed measurement (bar = 4 beats).
const onsets = [
  { name: "normal E3", beat: 0 },
  { name: "slide start E3", beat: 2 },
  { name: "slide target G3", beat: 3 },
  { name: "hammer start E3", beat: 4 },
  { name: "hammer target G3", beat: 5 },
  { name: "pull start G3", beat: 6 },
  { name: "pull target E3", beat: 7 },
  { name: "cross-bar start E3", beat: 11 },
  { name: "cross-bar target G3 (slide)", beat: 12 },
];

mkdirSync(path.join(outDir, "project"), { recursive: true });
copyFileSync(stateSource, path.join(outDir, "project", "hummingbird_state.bin"));
const host = spawn(
  hostExe,
  [
    "--serve",
    "--controlled-shutdown",
    "--port",
    String(port),
    "--plugin",
    "C:\\Program Files\\Common Files\\VST3\\Kontakt 8.vst3",
    "--profile",
    path.join(root, "vst-host-server", "instruments", "hummingbird.yaml"),
  ],
  { cwd: path.join(outDir, "project"), stdio: ["pipe", "pipe", "pipe"] },
);
let stdout = "";
host.stdout.on("data", (d) => {
  stdout += d;
});
host.stderr.pipe(createWriteStream(path.join(outDir, "host.stderr.log")));
const exited = new Promise((resolve) => host.on("exit", resolve));

const chunks = [];
let socket;
const api = [];
try {
  const deadline = Date.now() + 120000;
  while (!stdout.includes("HUMMING_HOST_READY")) {
    if (Date.now() > deadline || host.exitCode !== null) throw Error("host not ready: " + stdout);
    await sleep(100);
  }
  socket = new WebSocket(`ws://127.0.0.1:${port}`, { perMessageDeflate: false });
  await new Promise((resolve, reject) => {
    socket.once("open", resolve);
    socket.once("error", reject);
  });
  let end = null;
  let missing = 0;
  socket.on("message", (data, binary) => {
    if (!binary) return;
    const position = Number(data.readBigUInt64LE());
    if (end !== null && position > end) missing += position - end;
    end = position + 512;
    chunks.push(Buffer.from(data.subarray(8)));
  });
  const request = async (command) => {
    const reply = new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(Error("API timeout " + command.type)), 8000);
      const receive = (data, binary) => {
        if (binary) return;
        clearTimeout(timer);
        socket.off("message", receive);
        resolve(JSON.parse(data.toString()));
      };
      socket.on("message", receive);
    });
    socket.send(JSON.stringify(command));
    const response = await reply;
    api.push({ command, response });
    return response;
  };
  await request({ type: "stopPlayback" });
  const capabilities = await request({ type: "getNotationCapabilities" });
  const applied = await request({
    type: "applyScoreTempoBatch",
    expectedRevision: 0,
    operations: [{ op: "appendMeasures", measures }],
    tempo: { defaultBpm: 120, upsertPoints: [], deletePoints: [] },
  });
  if (!applied.inserted) throw Error("score rejected: " + JSON.stringify(applied));
  await request({ type: "subscribePcm" });
  await sleep(500);
  await request({
    type: "startPlayback",
    position: { measureId: applied.inserted[0].id, beatOffset: "0/1" },
  });
  let status;
  const finishBy = Date.now() + 30000;
  do {
    await sleep(250);
    status = await request({ type: "getPlaybackStatus" });
  } while (status.state !== "WaitingForData" && !status.lastError && Date.now() < finishBy);
  await sleep(1000);
  const readback = await request({ type: "listMeasures", limit: 10 });
  await request({ type: "stopPlayback" });
  await sleep(300);
  writeFileSync(
    path.join(outDir, "api.json"),
    JSON.stringify(
      {
        capabilities: {
          articulations: capabilities.articulations,
          singleNoteArticulationRanges: capabilities.singleNoteArticulationRanges,
        },
        applied,
        readback,
        status,
        missing,
        api,
      },
      null,
      2,
    ),
  );
  if (status.lastError || status.state !== "WaitingForData")
    throw Error("playback failed: " + JSON.stringify(status));
  if (missing) throw Error("PCM gap");
} finally {
  if (socket) socket.close();
  host.stdin.write("rollback\n");
  const code = await Promise.race([exited, sleep(60000).then(() => "timeout")]);
  writeFileSync(path.join(outDir, "host-exit.txt"), String(code));
  if (code === "timeout") host.kill();
}

const pcm = Buffer.concat(chunks);
writeFileSync(path.join(outDir, "capture.f32"), pcm);
const samples = new Float32Array(pcm.buffer, pcm.byteOffset, Math.floor(pcm.length / 4));
const frames = samples.length / 2;
const rms = (from, to) => {
  const a = Math.max(0, Math.floor(from)),
    b = Math.min(frames, Math.floor(to));
  let sum = 0;
  for (let i = a; i < b; i++) sum += samples[2 * i] ** 2 + samples[2 * i + 1] ** 2;
  return b > a ? Math.sqrt(sum / (2 * (b - a))) : 0;
};
let t0 = 0;
for (let i = 0; i < frames; i++)
  if (Math.abs(samples[2 * i]) > 1e-4 || Math.abs(samples[2 * i + 1]) > 1e-4) {
    t0 = i;
    break;
  }
const at = (beat, ms) => t0 + beat * beatSeconds * sampleRate + (ms / 1000) * sampleRate;
const results = onsets.map((o) => ({
  name: o.name,
  beat: o.beat,
  preRms125ms: rms(at(o.beat, -125), at(o.beat, 0)),
  rms0to125ms: rms(at(o.beat, 0), at(o.beat, 125)),
  rms125to375ms: rms(at(o.beat, 125), at(o.beat, 375)),
}));
const summary = {
  bpm: 120,
  sampleRate,
  frames,
  firstNonSilentFrame: t0,
  peak: samples.reduce((m, v) => Math.max(m, Math.abs(v)), 0),
  results,
};
writeFileSync(path.join(outDir, "summary.json"), JSON.stringify(summary, null, 2));
console.log(JSON.stringify(summary, null, 2));
