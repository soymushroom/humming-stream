import test from "node:test";
import assert from "node:assert/strict";
import { PcmRing } from "../src/pcm-ring.js";
import { decodePcm, PcmClient } from "../src/pcm-client.js";

function block(start, left = 0.25, right = -0.5) {
  const buffer = new ArrayBuffer(4104);
  const view = new DataView(buffer);
  view.setBigUint64(0, start, true);
  for (let i = 0; i < 512; i++) {
    view.setFloat32(8 + i * 8, left, true);
    view.setFloat32(12 + i * 8, right, true);
  }
  return buffer;
}

function render(ring, count) {
  const l = new Float32Array(count), r = new Float32Array(count);
  ring.render(l, r);
  return [Array.from(l), Array.from(r)];
}

test("contract decoding is little-endian, stereo and strictly sized", () => {
  const start = 2n ** 53n + 123n;
  const decoded = decodePcm(block(start));
  assert.equal(decoded.start, start);
  assert.deepEqual(Array.from(decoded.samples.slice(0, 4)), [0.25, -0.5, 0.25, -0.5]);
  assert.throws(() => decodePcm(new ArrayBuffer(4103)));
  assert.throws(() => decodePcm(block(2n ** 64n - 511n)), /overflow/);
  const invalid = block(0n);
  new DataView(invalid).setFloat32(8, NaN, true);
  assert.throws(() => decodePcm(invalid), /sample/);
});

test("continuous and sparse blocks preserve stereo and timeline, including long gaps", () => {
  const ring = new PcmRing(6);
  const start = 2n ** 53n + 17n;
  ring.push(start, new Float32Array([1, 2, 3, 4]));
  ring.push(start + 2n, new Float32Array([5, 6]));
  ring.push(start + 5n, new Float32Array([7, 8]));
  assert.deepEqual(render(ring, 6), [[1, 3, 5, 0, 0, 7], [2, 4, 6, 0, 0, 8]]);
  ring.push(start + 2n ** 54n, new Float32Array([9, 10]));
  assert.deepEqual(render(ring, 3), [[0, 0, 0], [0, 0, 0]]);
  assert.equal(ring.position, start + 9n);
  assert.equal(ring.length, 1);
});

test("underrun advances only on rendering; late blocks are trimmed, future position preserved", () => {
  const ring = new PcmRing(4);
  assert.deepEqual(render(ring, 3)[0], [0, 0, 0]);
  assert.equal(ring.position, null);
  ring.push(10n, new Float32Array([1, 1]));
  assert.deepEqual(render(ring, 3)[0], [1, 0, 0]);
  ring.push(11n, new Float32Array([2, 2, 3, 3, 4, 4]));
  assert.deepEqual(render(ring, 2)[0], [4, 0]);
});

test("overlap and capacity overflow fail without corrupting queued data", () => {
  const ring = new PcmRing(2);
  ring.push(1n, new Float32Array([1, 1, 2, 2]));
  assert.throws(() => ring.push(2n, new Float32Array([3, 3])), /overlapping/);
  assert.throws(() => ring.push(3n, new Float32Array([3, 3])), /capacity/);
  assert.deepEqual(render(ring, 2)[0], [1, 2]);
  ring.push(3n, new Float32Array([3, 3]));
  assert.deepEqual(render(ring, 1)[0], [3]);
});

test("subscription, bounded delivery, disconnect and fresh reconnect", async () => {
  const sockets = [], contexts = [], nodes = [], states = [];
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  globalThis.AudioContext = class {
    constructor() { this.sampleRate = 48000; this.state = "suspended"; this.destination = {}; this.audioWorklet = { addModule: async () => {} }; contexts.push(this); }
    async resume() { this.state = "running"; }
    async close() { this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class {
    constructor() { this.port = { postMessage: (data) => this.messages.push(data), close() {} }; this.messages = []; nodes.push(this); }
    connect() { queueMicrotask(() => this.port.onmessage?.({ data: { type: "ready" } })); }
    disconnect() {}
  };
  globalThis.WebSocket = class {
    constructor() { sockets.push(this); }
    send(data) { this.sent = data; }
    close() { this.closed = true; }
  };
  try {
    const client = new PcmClient({ onState: (s) => states.push(s) });
    await client.start();
    sockets[0].onopen();
    assert.equal(sockets[0].sent, '{"type":"subscribePcm"}');
    sockets[0].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    sockets[0].onmessage({ data: block(1000n) });
    assert.equal(nodes[0].messages[0].start, 1000n);
    sockets[0].onmessage({ data: block(1000n) });
    assert.match(states.at(-1).message, /Overlapping/);
    assert.equal(sockets[0].closed, true);
    assert.equal(contexts[0].state, "closed");
    await client.start();
    sockets[1].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    for (let i = 0; i < 17; i++) sockets[1].onmessage?.({ data: block(BigInt(i * 512)) });
    assert.match(states.at(-1).message, /capacity/);
    await client.start();
    sockets[2].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    sockets[2].onmessage({ data: block(0n) });
    nodes[2].port.onmessage({ data: { type: "accepted" } });
    sockets[2].onclose();
    assert.match(states.at(-1).message, /closed/);
    await client.start();
    sockets[3].onmessage({ data: '{"type":"pcmSubscription","ok":false}' });
    assert.match(states.at(-1).message, /rejected/);
    await client.start();
    sockets[4].onmessage({ data: block(0n) });
    assert.match(states.at(-1).message, /before subscription/);
    await client.start();
    sockets[5].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    nodes[5].port.onmessage({ data: { type: "error", message: "PCM ring capacity exceeded" } });
    assert.match(states.at(-1).message, /ring capacity/);
    await client.start();
    await client.stop();
    assert.equal(states.at(-1).state, "stopped");
  } finally {
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("a subscribed stream that never sends its first block has bounded recovery", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  const sockets = [], states = [];
  globalThis.AudioContext = class {
    constructor() {
      this.sampleRate = 48000; this.state = "running"; this.destination = {};
      this.audioWorklet = { addModule: async () => {} };
    }
    async resume() {}
    async close() { this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class {
    constructor() { this.port = { postMessage() {}, close() {} }; }
    connect() { queueMicrotask(() => this.port.onmessage?.({ data: { type: "ready" } })); }
    disconnect() {}
  };
  globalThis.WebSocket = class {
    constructor() { sockets.push(this); }
    send() {}
    close() { this.closed = true; }
  };
  const client = new PcmClient({ onState: (state) => states.push(state) });
  const flush = async () => { for (let i = 0; i < 10; i++) await Promise.resolve(); };
  try {
    await client.start();
    for (let attempt = 0; attempt < 4; attempt++) {
      sockets[attempt].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
      t.mock.timers.tick(5000);
      await flush();
      if (attempt < 3) {
        assert.equal(states.at(-1).state, "recovering");
        t.mock.timers.tick(100);
        await flush();
      }
    }
    assert.equal(states.at(-1).state, "error");
    assert.match(states.at(-1).message, /PCM underrun recovery limit exceeded/);
    assert.equal(sockets.length, 4);
    assert.ok(sockets.every((socket) => socket.closed));
  } finally {
    await client.stop();
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("the first-block deadline is cancelled by data or stop", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  const sockets = [], states = [];
  globalThis.AudioContext = class {
    constructor() {
      this.sampleRate = 48000; this.state = "running"; this.destination = {};
      this.audioWorklet = { addModule: async () => {} };
    }
    async resume() {}
    async close() { this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class {
    constructor() { this.port = { postMessage() {}, close() {} }; }
    connect() { queueMicrotask(() => this.port.onmessage?.({ data: { type: "ready" } })); }
    disconnect() {}
  };
  globalThis.WebSocket = class {
    constructor() { sockets.push(this); }
    send() {}
    close() {}
  };
  const client = new PcmClient({ onState: (state) => states.push(state) });
  try {
    await client.start();
    sockets[0].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    sockets[0].onmessage({ data: block(1000n) });
    t.mock.timers.tick(5000);
    await Promise.resolve();
    assert.equal(states.at(-1).state, "receiving");
    await client.stop();
    await client.start();
    sockets[1].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    await client.stop();
    t.mock.timers.tick(5000);
    await Promise.resolve();
    assert.equal(states.at(-1).state, "stopped");
    assert.equal(sockets.length, 2);
  } finally {
    await client.stop();
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("a delayed stop cannot overwrite a restarted session's subscribed state", async () => {
  const sockets = [], contexts = [], states = [];
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  let finishClose;
  const closing = new Promise((resolve) => { finishClose = resolve; });
  globalThis.AudioContext = class {
    constructor() { this.sampleRate = 48000; this.state = "suspended"; this.destination = {}; this.audioWorklet = { addModule: async () => {} }; contexts.push(this); }
    async resume() { this.state = "running"; }
    async close() {
      if (this === contexts[0]) await closing;
      this.state = "closed";
    }
  };
  globalThis.AudioWorkletNode = class {
    constructor() { this.port = { postMessage() {}, close() {} }; }
    connect() { queueMicrotask(() => this.port.onmessage?.({ data: { type: "ready" } })); }
    disconnect() {}
  };
  globalThis.WebSocket = class {
    constructor() { sockets.push(this); }
    send() {}
    close() { this.closed = true; }
  };
  const client = new PcmClient({ onState: ({ state }) => states.push(state) });
  try {
    await client.start();
    sockets[0].onopen();
    sockets[0].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });

    const stopping = client.stop();
    await client.start();
    sockets[1].onopen();
    sockets[1].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    assert.equal(contexts[0].state, "running");
    assert.equal(states.at(-1), "subscribed");

    finishClose();
    await stopping;
    assert.equal(contexts[0].state, "closed");
    assert.equal(contexts[1].state, "running");
    assert.notEqual(sockets[1].closed, true);
    assert.deepEqual(states, ["connecting", "subscribed", "connecting", "subscribed"]);

    await client.stop();
    assert.equal(states.at(-1), "stopped");
  } finally {
    finishClose();
    await client.stop();
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("rejects a browser output rate other than 48 kHz", async () => {
  const previous = globalThis.AudioContext;
  let context;
  globalThis.AudioContext = class {
    constructor() { context = this; this.sampleRate = 44100; this.state = "suspended"; }
    async close() { this.state = "closed"; }
  };
  try {
    await assert.rejects(new PcmClient().start(), /48000/);
    assert.equal(context.state, "closed");
  } finally { globalThis.AudioContext = previous; }
});

test("stop during worklet loading prevents a late socket connection", async () => {
  const previous = globalThis.AudioContext, previousNode = globalThis.AudioWorkletNode;
  globalThis.AudioWorkletNode = class {};
  let release, context;
  globalThis.AudioContext = class {
    constructor() {
      context = this;
      this.sampleRate = 48000;
      this.state = "suspended";
      this.audioWorklet = { addModule: () => new Promise((resolve) => { release = resolve; }) };
    }
    async resume() { this.state = "running"; }
    async close() { this.state = "closed"; }
  };
  try {
    const client = new PcmClient();
    const starting = client.start();
    await Promise.resolve();
    await client.stop();
    release();
    await starting;
    assert.equal(context.state, "closed");
    assert.equal(client.session, null);
  } finally { globalThis.AudioContext = previous; globalThis.AudioWorkletNode = previousNode; }
});

test("a hung AudioContext resume times out and can be retried", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  const contexts = [], nodes = [], sockets = [], states = [];
  let settleResume;
  const pending = new Promise((resolve) => { settleResume = resolve; });
  globalThis.AudioContext = class {
    constructor() {
      this.sampleRate = 48000; this.state = "suspended"; this.destination = {};
      this.audioWorklet = { addModule: async () => {} };
      contexts.push(this);
    }
    resume() {
      if (this === contexts[0]) return pending;
      this.state = "running";
      return Promise.resolve();
    }
    async close() { this.closeCount = (this.closeCount ?? 0) + 1; this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class {
    constructor() { this.port = { postMessage() {}, close() {} }; nodes.push(this); }
    connect() { queueMicrotask(() => this.port.onmessage?.({ data: { type: "ready" } })); }
    disconnect() {}
  };
  globalThis.WebSocket = class {
    constructor() { sockets.push(this); }
    close() { this.closed = true; }
  };
  const client = new PcmClient({ onState: (state) => states.push(state) });
  try {
    const outcome = client.start().then(() => "resolved", (error) => error.message);
    t.mock.timers.tick(5000);
    await new Promise((resolve) => setImmediate(resolve));
    assert.match(states.at(-1).message ?? "", /timed out/i);
    assert.match(await outcome, /timed out/i);
    assert.equal(contexts[0].closeCount, 1);
    assert.equal(nodes.length, 0);
    assert.equal(sockets.length, 0);

    await client.start();
    sockets[0].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    settleResume();
    await new Promise((resolve) => setImmediate(resolve));
    assert.equal(states.at(-1).state, "subscribed");
    assert.equal(contexts[1].state, "running");
    assert.equal(nodes.length, 1);
    assert.equal(sockets.length, 1);
    assert.notEqual(sockets[0].closed, true);
    await client.stop();
  } finally {
    settleResume();
    await client.stop();
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("a hung worklet module load times out and late failure cannot affect a retry", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  const contexts = [], nodes = [], sockets = [], states = [];
  let rejectLoad, finishClose;
  const pending = new Promise((_resolve, reject) => { rejectLoad = reject; });
  const closing = new Promise((resolve) => { finishClose = resolve; });
  globalThis.AudioContext = class {
    constructor() {
      this.sampleRate = 48000; this.state = "suspended"; this.destination = {};
      this.audioWorklet = { addModule: () => this === contexts[0] ? pending : Promise.resolve() };
      contexts.push(this);
    }
    async resume() { this.state = "running"; }
    async close() {
      this.closeCount = (this.closeCount ?? 0) + 1;
      if (this === contexts[0]) await closing;
      this.state = "closed";
    }
  };
  globalThis.AudioWorkletNode = class {
    constructor() { this.port = { postMessage() {}, close() {} }; nodes.push(this); }
    connect() { queueMicrotask(() => this.port.onmessage?.({ data: { type: "ready" } })); }
    disconnect() {}
  };
  globalThis.WebSocket = class {
    constructor() { sockets.push(this); }
    close() { this.closed = true; }
  };
  const client = new PcmClient({ onState: (state) => states.push(state) });
  try {
    const outcome = client.start().then(() => "resolved", (error) => error.message);
    await Promise.resolve();
    t.mock.timers.tick(5000);
    await new Promise((resolve) => setImmediate(resolve));
    assert.match(states.at(-1).message ?? "", /timed out/i);
    assert.match(await outcome, /timed out/i);
    assert.equal(contexts[0].closeCount, 1);
    assert.equal(nodes.length, 0);
    assert.equal(sockets.length, 0);

    await client.start();
    sockets[0].onmessage({ data: '{"type":"pcmSubscription","ok":true}' });
    sockets[0].onmessage({ data: block(0n) });
    rejectLoad(new Error("late module failure"));
    finishClose();
    await new Promise((resolve) => setImmediate(resolve));
    t.mock.timers.tick(10000);
    await new Promise((resolve) => setImmediate(resolve));
    assert.equal(states.at(-1).state, "receiving");
    assert.equal(contexts[0].state, "closed");
    assert.equal(contexts[1].state, "running");
    assert.equal(nodes.length, 1);
    assert.equal(sockets.length, 1);
    assert.notEqual(sockets[0].closed, true);
    await client.stop();
  } finally {
    rejectLoad(new Error("late module failure"));
    finishClose();
    await client.stop();
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("stopping a hung startup completes immediately and ignores late rejection", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  const states = [], contexts = [];
  let rejectResume, nodes = 0, sockets = 0;
  const pending = new Promise((_resolve, reject) => { rejectResume = reject; });
  globalThis.AudioContext = class {
    constructor() {
      this.sampleRate = 48000; this.state = "suspended";
      this.audioWorklet = { addModule: async () => {} };
      contexts.push(this);
    }
    resume() { return pending; }
    async close() { this.closeCount = (this.closeCount ?? 0) + 1; this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class { constructor() { nodes++; } };
  globalThis.WebSocket = class { constructor() { sockets++; } };
  const client = new PcmClient({ onState: (state) => states.push(state) });
  try {
    const starting = client.start();
    await client.stop();
    await starting;
    assert.equal(contexts[0].closeCount, 1);
    assert.equal(states.at(-1).state, "stopped");
    rejectResume(new Error("late resume failure"));
    await new Promise((resolve) => setImmediate(resolve));
    t.mock.timers.tick(10000);
    await new Promise((resolve) => setImmediate(resolve));
    assert.equal(states.at(-1).state, "stopped");
    assert.equal(nodes, 0);
    assert.equal(sockets, 0);
  } finally {
    rejectResume(new Error("late resume failure"));
    await client.stop();
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("stopping from the connecting notification does not create an audio context", async () => {
  const previous = globalThis.AudioContext;
  const states = [];
  let contexts = 0, stopping;
  globalThis.AudioContext = class { constructor() { contexts++; } };
  const client = new PcmClient({ onState: ({ state }) => {
    states.push(state);
    if (state === "connecting") stopping = client.stop();
  } });
  try {
    await client.start();
    await stopping;
    assert.equal(contexts, 0);
    assert.equal(states.at(-1), "stopped");
  } finally {
    await client.stop();
    globalThis.AudioContext = previous;
  }
});

test("one startup deadline covers loading and worklet readiness", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  const states = [], contexts = [], nodes = [];
  let finishLoad, sockets = 0;
  const pending = new Promise((resolve) => { finishLoad = resolve; });
  globalThis.AudioContext = class {
    constructor() {
      this.sampleRate = 48000; this.state = "suspended"; this.destination = {};
      this.audioWorklet = { addModule: () => pending };
      contexts.push(this);
    }
    async resume() { this.state = "running"; }
    async close() { this.closeCount = (this.closeCount ?? 0) + 1; this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class {
    constructor() {
      this.port = { postMessage() {}, close: () => { this.portClosed = true; } };
      nodes.push(this);
    }
    connect() {}
    disconnect() { this.disconnected = true; }
  };
  globalThis.WebSocket = class { constructor() { sockets++; } };
  const client = new PcmClient({ onState: (state) => states.push(state) });
  try {
    const outcome = client.start().then(() => "resolved", (error) => error.message);
    await Promise.resolve();
    t.mock.timers.tick(4000);
    finishLoad();
    await new Promise((resolve) => setImmediate(resolve));
    assert.equal(nodes.length, 1);
    const lateReady = nodes[0].port.onmessage;
    t.mock.timers.tick(999);
    assert.equal(states.at(-1).state, "connecting");
    t.mock.timers.tick(1);
    await new Promise((resolve) => setImmediate(resolve));
    assert.match(await outcome, /timed out/i);
    assert.match(states.at(-1).message, /timed out/i);
    assert.equal(contexts[0].closeCount, 1);
    assert.equal(nodes[0].disconnected, true);
    assert.equal(nodes[0].portClosed, true);
    assert.equal(sockets, 0);
    lateReady({ data: { type: "ready" } });
    t.mock.timers.tick(10000);
    await new Promise((resolve) => setImmediate(resolve));
    assert.equal(states.at(-1).state, "error");
    assert.equal(sockets, 0);
  } finally {
    finishLoad();
    await client.stop();
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("PCM subscription waits for worklet rendering and stopping cancels the wait", async () => {
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  const sockets = [], nodes = [];
  globalThis.AudioContext = class {
    constructor() { this.sampleRate = 48000; this.state = "suspended"; this.destination = {}; this.audioWorklet = { addModule: async () => {} }; }
    async resume() { this.state = "running"; }
    async close() { this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class {
    constructor() { this.port = { postMessage() {}, close() {} }; nodes.push(this); }
    connect() {}
    disconnect() {}
  };
  globalThis.WebSocket = class {
    constructor() { sockets.push(this); }
    close() {}
  };
  try {
    const client = new PcmClient();
    const starting = client.start();
    await new Promise((resolve) => setTimeout(resolve, 10));
    assert.equal(sockets.length, 0);
    nodes[0].port.onmessage({ data: { type: "ready" } });
    await starting;
    assert.equal(sockets.length, 1);
    await client.stop();
    const restarting = client.start();
    await new Promise((resolve) => setTimeout(resolve, 10));
    await client.stop();
    await restarting;
    assert.equal(sockets.length, 1);
  } finally {
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});

test("recovery reconnects with a monotonic floor, stops after three attempts and can be cancelled", async () => {
  const old = [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  const nodes = [], sockets = [], states = [];
  globalThis.AudioContext = class {
    constructor() { this.sampleRate = 48000; this.state = "suspended"; this.destination = {}; this.audioWorklet = { addModule: async () => {} }; }
    async resume() { this.state = "running"; }
    async close() { this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class {
    constructor(_context, _name, options) { this.options = options; this.port = { postMessage() {}, close() {} }; nodes.push(this); }
    connect() { queueMicrotask(() => this.port.onmessage?.({ data: { type: "ready" } })); }
    disconnect() {}
  };
  globalThis.WebSocket = class {
    constructor() { sockets.push(this); }
    close() { this.closed = true; }
  };
  const waitFor = async (condition) => {
    const deadline = Date.now() + 2000;
    while (!condition()) {
      if (Date.now() > deadline) throw new Error("Timed out waiting for recovery");
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
  };
  try {
    const client = new PcmClient({ onState: (state) => states.push(state) });
    await client.start();
    for (let attempt = 1; attempt <= 3; attempt++) {
      nodes[attempt - 1].port.onmessage({ data: { type: "underrun", position: BigInt(attempt * 2048) } });
      await waitFor(() => sockets.length === attempt + 1);
      assert.equal(sockets[attempt - 1].closed, true);
      assert.equal(nodes[attempt].options.processorOptions.minimumPosition, BigInt(attempt * 2048));
      assert.ok(states.some((s) => s.state === "recovering" && s.attempt === attempt && s.maxAttempts === 3));
    }
    nodes[3].port.onmessage({ data: { type: "underrun", position: 8192n } });
    assert.match(states.at(-1).message, /limit exceeded/);
    await client.start();
    nodes[4].port.onmessage({ data: { type: "underrun", position: 100n } });
    await client.stop();
    await new Promise((resolve) => setTimeout(resolve, 150));
    assert.equal(sockets.length, 5);
    assert.equal(states.at(-1).state, "stopped");
  } finally {
    [globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = old;
  }
});
