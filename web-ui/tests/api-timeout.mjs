import assert from "node:assert/strict";
import { setTimeout as sleep } from "node:timers/promises";
import { createServer } from "vite";
import { WebSocketServer } from "ws";

// Shorten only the production 10-second request timeout, not the reconnect timer.
globalThis.window = {
  setTimeout: (callback, delay) => setTimeout(callback, delay === 10000 ? 100 : delay),
  clearTimeout,
};

const server = new WebSocketServer({ host: "127.0.0.1", port: 0 });
await new Promise((resolve) => server.once("listening", resolve));
const commands = [];
let connection = 0;
let lateResponseAttempted = false;
server.on("connection", (socket) => {
  const connectionId = ++connection;
  socket.on("message", (data) => {
    const command = JSON.parse(data.toString());
    commands.push({ connectionId, ...command });
    if (command.type === "skipPlayback" && command.measureCount === 1) {
      setTimeout(() => {
        lateResponseAttempted = true;
        if (socket.readyState === socket.OPEN) socket.send(JSON.stringify({ oldReply: true }));
      }, 180);
    } else if (command.type === "skipPlayback") {
      setTimeout(() => {
        if (socket.readyState === socket.OPEN) socket.send(JSON.stringify({ newReply: true }));
      }, 400);
    } else {
      socket.send(JSON.stringify({ state: "Stopped", position: null, revision: 3 }));
    }
  });
});

const vite = await createServer({ server: { middlewareMode: true }, logLevel: "error" });
let api;
try {
  const { ScoreApi, isPlaybackStatus } = await vite.ssrLoadModule("/src/api.ts");
  const playback = { state: "Stopped", position: null, revision: 3 };
  assert.equal(isPlaybackStatus(playback), false, "missing lastError is not a successful status");
  assert.equal(isPlaybackStatus({ ...playback, lastError: null }), true);
  assert.equal(isPlaybackStatus({ ...playback, lastError: { code: "Bad" } }), false);
  const { noteSegments, ratio, fraction, measureProgress } =
    await vite.ssrLoadModule("/src/model.ts");
  assert.ok(
    ratio(fraction("1/100000000000000000")) > 0,
    "small finite beat values must not be truncated to zero",
  );
  const longScore = Array.from({ length: 300 }, (_, i) => ({
    id: `m${i}`,
    orderKey: String(i),
    timeSignature: "4/4",
    notes: [
      {
        beatOffset: "1/1",
        duration: "1/1",
        kind: "singleNote",
        notation: "C4",
        articulation: "normal",
      },
    ],
  }));
  const geometry = noteSegments(longScore, null);
  assert.ok(
    geometry.every((segments) =>
      segments.every((segment) => Number.isFinite(segment.left) && Number.isFinite(segment.width)),
    ),
    "long scores must retain finite note geometry",
  );
  const denominator = `1${"0".repeat(400)}`;
  assert.equal(
    measureProgress(`1/${denominator}`, `1/${denominator}`),
    0.25,
    "following computes relative position before converting very small beat values",
  );
  const tinyMeasure = {
    ...longScore[0],
    timeSignature: `1/${denominator}`,
    notes: [{ ...longScore[0].notes[0], beatOffset: "0/1", duration: `1/${denominator}` }],
  };
  assert.equal(
    noteSegments([tinyMeasure], null)[0][0].width,
    25,
    "large rational components preserve the relative note width",
  );
  api = new ScoreApi(`ws://127.0.0.1:${server.address().port}`);
  const connections = [];
  api.subscribe((connected) => connections.push(connected));
  api.start();
  while (!connections.includes(true)) await sleep(10);

  const first = api.send("skipPlayback", { direction: "next", measureCount: 1 });
  const second = api.send("skipPlayback", { direction: "next", measureCount: 4 });
  const [firstResult, secondResult] = await Promise.allSettled([first, second]);
  assert.equal(firstResult.status, "rejected", "timed-out operation cannot report success");
  assert.equal(firstResult.reason.code, "Timeout");
  assert.match(firstResult.reason.message, /結果は不明/);
  assert.equal(
    secondResult.status,
    "rejected",
    "late first response must never satisfy queued operation",
  );
  assert.match(secondResult.reason.message, /未送信/);
  assert.equal(
    commands.filter((command) => command.measureCount === 4).length,
    0,
    "queued non-idempotent operation is failed rather than transmitted or retried",
  );
  assert.equal(connections.at(-1), false, "timed-out socket is disconnected");
  await assert.rejects(api.send("stopPlayback"), { code: "ConnectionClosed" });

  while (connections.filter(Boolean).length < 2) await sleep(10);
  const status = await api.send("getPlaybackStatus");
  assert.equal(status.revision, 3);
  await sleep(250);
  assert.equal(lateResponseAttempted, true, "the old server attempted the delayed response");
  assert.equal(
    commands.filter((command) => command.measureCount === 1).length,
    1,
    "uncertain operation is not replayed after reconnect",
  );
  assert.equal(commands.at(-1).connectionId, 2, "fresh status uses a new WebSocket");
  console.log("WebSocket timeout correlation regression passed.");
} finally {
  api?.close();
  await vite.close();
  for (const socket of server.clients) socket.terminate();
  await new Promise((resolve) => server.close(resolve));
}
