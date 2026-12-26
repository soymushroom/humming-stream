import { createServer } from "node:http";
import { createHash, randomUUID } from "node:crypto";
import { spawn } from "node:child_process";
import { readFile, rm } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import path from "node:path";

const root = path.resolve(fileURLToPath(new URL("..", import.meta.url)));
const profile = path.join(root, `.browser-test-${randomUUID()}`);
const chrome = process.env.CHROME_PATH || "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe";
let finish;
const result = new Promise((resolve) => { finish = resolve; });
const upgradedSockets = new Set();
function frame(opcode, payload) {
  const body = Buffer.from(payload);
  const header = body.length < 126 ? Buffer.from([0x80 | opcode, body.length])
    : Buffer.from([0x80 | opcode, 126, body.length >> 8, body.length & 255]);
  return Buffer.concat([header, body]);
}
function pcm(start, value) {
  const buffer = Buffer.alloc(4104);
  buffer.writeBigUInt64LE(start);
  for (let i = 0; i < 512; i++) {
    buffer.writeFloatLE(value, 8 + i * 8);
    buffer.writeFloatLE(-value, 12 + i * 8);
  }
  return buffer;
}
const server = createServer(async (req, res) => {
  if (req.url === "/result" && req.method === "POST") {
    let body = "";
    for await (const part of req) body += part;
    res.end("received");
    finish(body);
    return;
  }
  const files = {
    "/": ["browser-test/index.html", "text/html"],
    "/src/pcm-client.js": ["src/pcm-client.js", "text/javascript"],
    "/src/pcm-worklet.js": ["src/pcm-worklet.js", "text/javascript"],
    "/src/pcm-ring.js": ["src/pcm-ring.js", "text/javascript"]
  };
  const entry = files[req.url];
  if (!entry) { res.writeHead(404).end(); return; }
  res.writeHead(200, { "Content-Type": entry[1] }).end(await readFile(path.join(root, entry[0])));
});
server.on("upgrade", (req, socket) => {
  upgradedSockets.add(socket);
  socket.once("close", () => upgradedSockets.delete(socket));
  const accept = createHash("sha1").update(req.headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
  socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
  socket.once("data", (data) => {
    const len = data[1] & 127;
    const mask = data.subarray(2, 6);
    const payload = Buffer.from(data.subarray(6, 6 + len));
    for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i % 4];
    if (payload.toString() !== '{"type":"subscribePcm"}') { finish("Unexpected subscription"); socket.destroy(); return; }
    socket.write(Buffer.concat([
      frame(1, '{"type":"pcmSubscription","ok":true}'),
      frame(2, pcm(100n, 0.25)), frame(2, pcm(1124n, -0.5))
    ]));
  });
  socket.on("error", () => {});
});
await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
const browser = spawn(chrome, [
  "--headless", "--disable-gpu", "--mute-audio", "--no-first-run",
  "--no-default-browser-check", "--disable-background-networking",
  `--user-data-dir=${profile}`, `http://127.0.0.1:${server.address().port}/`
], { stdio: "ignore" });
browser.on("error", (error) => finish(error.message));
browser.on("exit", (code) => finish(`Browser exited: ${code}`));
const timeout = setTimeout(() => finish("Browser test timed out"), 30000);
try {
  const value = await result;
  if (value !== "ok") throw new Error(value);
  console.log("Browser WebSocket + OfflineAudioContext AudioWorklet: passed");
} finally {
  clearTimeout(timeout);
  if (browser.exitCode === null) {
    browser.kill();
    await new Promise((resolve) => browser.once("exit", resolve));
  }
  for (const socket of upgradedSockets) socket.destroy();
  server.closeAllConnections();
  await new Promise((resolve) => server.close(resolve));
  await rm(profile, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
}
