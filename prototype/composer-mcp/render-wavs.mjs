// PROTOTYPE (throwaway): render each memo-delimited piece of the scratch score to a blind-numbered WAV.
// Talks to the prototype host (18765) only. Output: <outDir>/piece-N.wav and key.json (model names, keep hidden).
import { WebSocket } from "ws";
import { mkdirSync, writeFileSync } from "node:fs";
import path from "node:path";
import { connect } from "./host.mjs";

const outDir = process.argv[2];
mkdirSync(outDir, { recursive: true });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const host = connect();
await host.ready;
const measures = (await host.call({ type: "listMeasures", limit: 1000, summaryOnly: true })).measures;
const pieces = [];
measures.forEach((m, i) => {
  if (m.memo) {
    pieces.push({
      startId: m.id,
      model: /## Model\n([^\n]+)/.exec(m.memo)?.[1] ?? "?",
      request: /## Request\n([^\n]+)/.exec(m.memo)?.[1] ?? "?",
      nextId: null,
      index: i,
    });
  }
});
pieces.forEach((p, i) => (p.nextId = pieces[i + 1]?.startId ?? null));
console.log(pieces.map((p) => `${p.index + 1}: ${p.model} / ${p.request}`).join("\n"));

let chunks = [];
async function subscribe() {
  const pcm = new WebSocket("ws://127.0.0.1:18765");
  await new Promise((r) => pcm.once("open", r));
  pcm.on("message", (data, isBinary) => {
    if (isBinary) chunks.push(Buffer.from(data));
    else console.log("pcm text:", data.toString().slice(0, 120));
  });
  pcm.on("close", (code) => console.log("pcm closed", code));
  pcm.send(JSON.stringify({ type: "subscribePcm" }));
  await sleep(500);
  return pcm;
}

function wav(blocks) {
  const frames = blocks.map((b) => b.subarray(8));
  const f32 = Buffer.concat(frames);
  const n = f32.length / 4;
  const pcm16 = Buffer.alloc(n * 2);
  for (let i = 0; i < n; i++) {
    const v = Math.max(-1, Math.min(1, f32.readFloatLE(i * 4)));
    pcm16.writeInt16LE(Math.round(v * 32767), i * 2);
  }
  const h = Buffer.alloc(44);
  h.write("RIFF", 0);
  h.writeUInt32LE(36 + pcm16.length, 4);
  h.write("WAVEfmt ", 8);
  h.writeUInt32LE(16, 16);
  h.writeUInt16LE(1, 20);
  h.writeUInt16LE(2, 22);
  h.writeUInt32LE(48000, 24);
  h.writeUInt32LE(48000 * 4, 28);
  h.writeUInt16LE(4, 32);
  h.writeUInt16LE(16, 34);
  h.write("data", 36);
  h.writeUInt32LE(pcm16.length, 40);
  let peak = 0;
  for (let i = 0; i < n; i++) peak = Math.max(peak, Math.abs(f32.readFloatLE(i * 4)));
  return { buf: Buffer.concat([h, pcm16]), peak };
}

const order = pieces.map((_, i) => i).sort(() => Math.random() - 0.5);
const key = {};
for (let k = 0; k < order.length; k++) {
  const p = pieces[order[k]];
  await host.call({ type: "stopPlayback" });
  await sleep(1000);
  chunks = [];
  const pcm = await subscribe();
  const started = await host.call({ type: "startPlayback", position: { measureId: p.startId, beatOffset: "0/1" } });
  const t0 = Date.now();
  let status;
  for (;;) {
    await sleep(150);
    status = await host.call({ type: "getPlaybackStatus" });
    const elapsed = Date.now() - t0;
    if (elapsed > 3000 && p.nextId && status.position?.measureId === p.nextId) break;
    if (elapsed > 3000 && status.state !== "Playing") break;
    if (elapsed > 180000) break;
  }
  await host.call({ type: "stopPlayback" });
  await sleep(2500);
  pcm.close();
  const { buf, peak } = wav(chunks);
  const file = `piece-${k + 1}.wav`;
  writeFileSync(path.join(outDir, file), buf);
  key[file] = { model: p.model, request: p.request, startOrdinal: p.index + 1, seconds: Math.round(buf.length / 192000), startedOk: JSON.stringify(started).slice(0, 80) };
  console.log(file, key[file].seconds + "s", "peak", peak.toFixed(3), status.state, status.lastError ?? "");
}
writeFileSync(path.join(outDir, "key.json"), JSON.stringify(key, null, 2));
host.close();
