// PCM underrun probe: copy of a project -> real host + Kontakt -> PCM WebSocket, timed like the browser receiver.
// Usage: node scripts/pcm-underrun-probe.mjs <host.exe> <project dir to copy> <output dir> [seconds=20]
// Exit 0: no block arrived after its playback deadline. Exit 1: at least one late/missing block.
import { spawn } from "node:child_process";
import { copyFileSync, createWriteStream, existsSync, mkdirSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const WebSocket = createRequire(path.join(root, "web-ui", "package.json"))("ws");
const [hostExe, source, outDir] = process.argv.slice(2, 5).map((p) => path.resolve(p));
const seconds = Number(process.argv[5] ?? 20);
const port = 19150;
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const rate = 48000;
const block = 512;
const prebufferFrames = 4096;
const recoveryFrames = 2048;

const project = path.join(outDir, "project");
mkdirSync(project, { recursive: true });
for (const name of ["hummingbird_state.bin", "score_stream.db"])
  if (existsSync(path.join(source, name)))
    copyFileSync(path.join(source, name), path.join(project, name));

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
  { cwd: project, stdio: ["pipe", "pipe", "pipe"] },
);
let stdout = "";
host.stdout.on("data", (d) => (stdout += d));
host.stderr.pipe(createWriteStream(path.join(outDir, "host.stderr.log")));
const exited = new Promise((resolve) => host.on("exit", resolve));

const arrivals = [];
let socket;
let summary;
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
  socket.on("message", (data, binary) => {
    if (binary)
      arrivals.push({
        t: process.hrtime.bigint(),
        position: Number(data.readBigUInt64LE()),
        samples: Buffer.from(data.subarray(8)),
      });
  });
  const request = (command) =>
    new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(Error("API timeout " + command.type)), 8000);
      const receive = (data, binary) => {
        if (binary) return;
        const reply = JSON.parse(data.toString());
        if (reply.type === "pcmSubscription" && command.type !== "subscribePcm") return;
        clearTimeout(timer);
        socket.off("message", receive);
        resolve(reply);
      };
      socket.on("message", receive);
      socket.send(JSON.stringify(command));
    });

  await request({ type: "stopPlayback" });
  const listed = await request({ type: "listMeasures", limit: 1, summaryOnly: true });
  let first = listed.measures?.[0];
  const lastMeasures = Number(process.env.PROBE_LAST_MEASURES ?? 0);
  if (first && lastMeasures > 0) {
    const fromOrdinal = Math.max(1, listed.totalCount - lastMeasures + 1);
    const tail = await request({ type: "listMeasures", fromOrdinal, limit: 1, summaryOnly: true });
    first = tail.measures?.[0] ?? first;
    console.log(
      JSON.stringify({
        totalCount: listed.totalCount,
        startOrdinal: first.ordinal,
        memo: first.memo,
      }),
    );
  }
  if (!first) throw Error("project has no measures: " + JSON.stringify(listed).slice(0, 300));
  const subscription = await request({ type: "subscribePcm" });
  if (!subscription.ok) throw Error("subscribePcm rejected");
  await sleep(500);
  const started = process.hrtime.bigint();
  const start = process.env.PROBE_NO_PLAY
    ? "not started"
    : await request({
        type: "startPlayback",
        position: { measureId: first.id, beatOffset: "0/1" },
      });
  const states = [];
  const end = Date.now() + seconds * 1000;
  while (Date.now() < end) {
    await sleep(1000);
    const status = await request({ type: "getPlaybackStatus" });
    states.push(status.state);
    if (status.lastError) states.push("lastError:" + JSON.stringify(status.lastError));
  }
  const pcmStats = await request({ type: "pcmStats" });
  const status = await request({ type: "getPlaybackStatus" });
  await request({ type: "stopPlayback" });

  // Model the browser receiver: output starts once 4096 frames are buffered and then runs on the wall clock.
  const gaps = [];
  let missingBlocks = 0;
  for (let i = 1; i < arrivals.length; i++) {
    const step = arrivals[i].position - arrivals[i - 1].position;
    if (step !== block) missingBlocks += Math.round(step / block) - 1;
  }
  const first4 = arrivals[Math.ceil(prebufferFrames / block) - 1];
  const play0 = first4.t;
  const base = arrivals[0].position;
  const lateMs = [];
  for (const a of arrivals) {
    const due = play0 + BigInt(Math.round(((a.position - base) / rate) * 1e9));
    lateMs.push(Number(a.t - due) / 1e6);
  }
  for (let i = 1; i < arrivals.length; i++)
    gaps.push(Number(arrivals[i].t - arrivals[i - 1].t) / 1e6);
  const sorted = [...gaps].sort((x, y) => x - y);
  const pct = (q) => sorted[Math.min(sorted.length - 1, Math.floor(q * sorted.length))];
  const wallS = Number(arrivals.at(-1).t - arrivals[0].t) / 1e9;
  const lateBlocks = lateMs.filter((v) => v > 0);
  summary = {
    seconds,
    blocks: arrivals.length,
    blocksPerSecond: (arrivals.length - 1) / wallS,
    expectedBlocksPerSecond: rate / block,
    missingBlocks,
    gapMs: { p50: pct(0.5), p99: pct(0.99), max: sorted.at(-1) },
    lateBlocks: lateBlocks.length,
    maxLateMs: Math.max(0, ...lateMs),
    lateOverRecoveryThreshold: lateMs.filter((v) => v > (recoveryFrames / rate) * 1000).length,
    pcmStats,
    playbackStates: [...new Set(states)],
    finalState: status.state,
    startOk: start,
  };
  writeFileSync(
    path.join(outDir, "arrivals.csv"),
    "position,arrivalMs,lateMs\n" +
      arrivals
        .map((a, i) => `${a.position},${Number(a.t - started) / 1e6},${lateMs[i]}`)
        .join("\n"),
  );

  // clean.wav is what the host produced; heard.wav is what the receiver would play:
  // frames that arrive after their playback time are lost and replaced by silence.
  const total = arrivals.at(-1).position - base + block;
  const clean = new Float32Array(total * 2);
  const heard = new Float32Array(total * 2);
  const glitches = [];
  arrivals.forEach((a, i) => {
    const samples = new Float32Array(a.samples.buffer, a.samples.byteOffset, block * 2);
    const offset = (a.position - base) * 2;
    clean.set(samples, offset);
    const lost = Math.min(block, Math.max(0, Math.ceil((lateMs[i] / 1000) * rate)));
    if (lost > 0)
      glitches.push({ atSeconds: (a.position - base) / rate, lostMs: (lost / rate) * 1000 });
    heard.set(samples.subarray(lost * 2), offset + lost * 2);
  });
  const wav = (file, data) => {
    const pcm = Buffer.alloc(data.length * 2);
    data.forEach((v, i) =>
      pcm.writeInt16LE(Math.round(Math.max(-1, Math.min(1, v)) * 32767), i * 2),
    );
    const head = Buffer.alloc(44);
    head.write("RIFF", 0);
    head.writeUInt32LE(36 + pcm.length, 4);
    head.write("WAVEfmt ", 8);
    head.writeUInt32LE(16, 16);
    head.writeUInt16LE(1, 20);
    head.writeUInt16LE(2, 22);
    head.writeUInt32LE(rate, 24);
    head.writeUInt32LE(rate * 4, 28);
    head.writeUInt16LE(4, 32);
    head.writeUInt16LE(16, 34);
    head.write("data", 36);
    head.writeUInt32LE(pcm.length, 40);
    writeFileSync(path.join(outDir, file), Buffer.concat([head, pcm]));
  };
  wav("clean.wav", clean);
  wav("heard.wav", heard);
  summary.glitches = glitches;
} finally {
  if (socket) socket.close();
  host.stdin.write("rollback\n");
  const code = await Promise.race([exited, sleep(60000).then(() => "timeout")]);
  if (code === "timeout") host.kill();
}
writeFileSync(path.join(outDir, "summary.json"), JSON.stringify(summary, null, 2));
console.log(JSON.stringify(summary, null, 2));
process.exit(summary.lateBlocks || summary.missingBlocks || summary.pcmStats.droppedBlocks ? 1 : 0);
