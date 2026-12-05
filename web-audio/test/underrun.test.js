import test from "node:test";
import assert from "node:assert/strict";
import { PcmClient } from "../src/pcm-client.js";

test("a continuous stream with one block of delivery jitter does not exhaust recovery", async () => {
  const saved = [globalThis.AudioWorkletProcessor, globalThis.registerProcessor,
    globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket];
  let Processor, node;
  const states = [];
  globalThis.AudioWorkletProcessor = class {
    constructor() { this.port = {}; }
  };
  globalThis.registerProcessor = (_name, value) => { Processor = value; };
  globalThis.AudioContext = class {
    constructor() {
      this.sampleRate = 48000;
      this.state = "running";
      this.audioWorklet = { addModule: async () => {} };
    }
    async resume() {}
    async close() { this.state = "closed"; }
  };
  globalThis.AudioWorkletNode = class {
    constructor(_context, _name, options) {
      node = this;
      this.processor = new Processor(options);
      this.port = {
        postMessage: (data) => this.processor.port.onmessage({ data }),
        close() {}
      };
      this.processor.port.postMessage = (data) => this.port.onmessage?.({ data });
    }
    connect() { queueMicrotask(() => this.render()); }
    disconnect() {}
    render() {
      const output = [new Float32Array(128), new Float32Array(128)];
      this.processor.process([], [output]);
      return output[0];
    }
  };
  globalThis.WebSocket = class {
    constructor() {
      queueMicrotask(() => {
        this.onopen?.();
        this.onmessage?.({ data: '{"type":"pcmSubscription","ok":true}' });
      });
    }
    send() {}
    close() {}
  };
  const client = new PcmClient({ onState: (state) => states.push(state) });
  try {
    await import(`../src/pcm-worklet.js?jitter`);
    await client.start();
    let start = 0n;
    let renderedSignal = false;
    for (let session = 0; session < 4; session++) {
      const current = node;
      const socket = client.session.socket;
      const push = () => {
        const data = new ArrayBuffer(4104);
        const view = new DataView(data);
        view.setBigUint64(0, start, true);
        for (let sample = 0; sample < 1024; sample++) view.setFloat32(8 + sample * 4, 0.25, true);
        start += 512n;
        socket.onmessage?.({ data });
      };
      push();
      // One 512-frame scheduling delay, then a continuous 512-frame source cadence.
      for (let quantum = 0; quantum < 80 && !current.processor.failed; quantum++) {
        if (quantum >= 8 && (quantum - 8) % 4 === 0) push();
        if (current.render().some((sample) => sample === 0.25)) renderedSignal = true;
      }
      if (!current.processor.failed) break;
      const deadline = Date.now() + 2000;
      while (node === current && states.at(-1)?.state !== "error") {
        assert.ok(Date.now() < deadline, "recovery completes within its deadline");
        await new Promise((resolve) => setTimeout(resolve, 5));
      }
      if (states.at(-1)?.state === "error") break;
    }
    assert.ok(!states.some((state) => state.state === "error"),
      JSON.stringify(states));
    assert.equal(states.at(-1).state, "receiving");
    assert.ok(renderedSignal, "the worklet plays samples after buffering");
    assert.ok(!states.some((state) => state.state === "recovering"), "bounded jitter needs no reconnect");

    const stalled = new Processor({
      processorOptions: { capacityFrames: 8192, prebufferFrames: 2048 }
    });
    const messages = [];
    stalled.port.postMessage = (data) => messages.push(data);
    stalled.port.onmessage({ data: { start: 100n, samples: new Float32Array(1024).fill(0.5).buffer } });
    for (let quantum = 0; quantum < 32; quantum++) {
      const output = [new Float32Array(128), new Float32Array(128)];
      stalled.process([], [output]);
      assert.ok(output[0].every((sample) => sample === 0), "buffering emits silence");
    }
    assert.ok(stalled.failed, "a stream stopping during prebuffering still requests bounded recovery");
    assert.equal(messages.find((message) => message.type === "underrun").position, 100n,
      "buffering never consumes source positions");

    const sparse = new Processor({
      processorOptions: { capacityFrames: 8192, prebufferFrames: 2048 }
    });
    const sparseMessages = [];
    sparse.port.postMessage = (data) => sparseMessages.push(data);
    for (const start of [0n, 100000n]) {
      sparse.port.onmessage({ data: { start, samples: new Float32Array(1024).fill(0.5).buffer } });
    }
    const first = [new Float32Array(512), new Float32Array(512)];
    sparse.process([], [first]);
    assert.ok(first[0].every((sample) => sample === 0.5), "known future silence provides buffering lead");
    const gap = [new Float32Array(4096), new Float32Array(4096)];
    sparse.process([], [gap]);
    assert.ok(gap[0].every((sample) => sample === 0));
    assert.ok(!sparseMessages.some((message) => message.type === "underrun"),
      "a known gap remains timed silence even during initial buffering");
  } finally {
    await client.stop();
    [globalThis.AudioWorkletProcessor, globalThis.registerProcessor,
      globalThis.AudioContext, globalThis.AudioWorkletNode, globalThis.WebSocket] = saved;
  }
});

test("same-rate delayed stream triggers bounded recovery instead of permanent silence", async () => {
  const previousProcessor = globalThis.AudioWorkletProcessor;
  const previousRegister = globalThis.registerProcessor;
  let Processor;
  globalThis.AudioWorkletProcessor = class {
    constructor() {
      this.messages = [];
      this.port = { postMessage: (message) => this.messages.push(message) };
    }
  };
  globalThis.registerProcessor = (_name, processor) => { Processor = processor; };
  try {
    await import("../src/pcm-worklet.js");
    const processor = new Processor({ processorOptions: { capacityFrames: 8192 } });
    const push = (start) => {
      const samples = new Float32Array(1024).fill(0.25);
      processor.port.onmessage({ data: { start: BigInt(start), samples: samples.buffer } });
    };
    const render = () => {
      const output = [new Float32Array(512), new Float32Array(512)];
      processor.process([], [output]);
      return output[0];
    };
    push(0);
    assert.equal(render()[0], 0.25);
    assert.equal(render()[0], 0);
    for (let block = 1; block <= 6; block++) {
      push(block * 512);
      render();
    }
    assert.ok(processor.messages.some((message) => message.type === "underrun"),
      "a stream permanently one block late must request recovery");
    const floor = processor.messages.find((message) => message.type === "underrun").position;
    assert.equal(floor, 2560n);
    const replacement = new Processor({ processorOptions: { capacityFrames: 8192, minimumPosition: floor } });
    const send = (start, value) => {
      const samples = new Float32Array(1024).fill(value);
      replacement.port.onmessage({ data: { start, samples: samples.buffer } });
    };
    send(floor - 512n, 0.75);
    send(floor, 0.5);
    const output = [new Float32Array(512), new Float32Array(512)];
    replacement.process([], [output]);
    assert.ok(output[0].every((sample) => sample === 0.5), "resume at the floor without replaying older samples");
    for (let block = 1; block <= 6; block++) {
      send(floor + BigInt(block * 512), 0.5);
      replacement.process([], [output]);
      assert.ok(output[0].every((sample) => sample === 0.5), "same-rate input continues after recovery");
    }

    const gap = new Processor({ processorOptions: { capacityFrames: 8192 } });
    const first = new Float32Array(2).fill(1);
    const future = new Float32Array(2).fill(2);
    gap.port.onmessage({ data: { start: 10n, samples: first.buffer } });
    gap.port.onmessage({ data: { start: 3011n, samples: future.buffer } });
    const gapOutput = [new Float32Array(3002), new Float32Array(3002)];
    gap.process([], [gapOutput]);
    assert.equal(gapOutput[0][0], 1);
    assert.equal(gapOutput[0][3000], 0);
    assert.equal(gapOutput[0][3001], 2);
    assert.ok(!gap.messages.some((message) => message.type === "underrun"), "known gap is not a recovery");
  } finally {
    globalThis.AudioWorkletProcessor = previousProcessor;
    globalThis.registerProcessor = previousRegister;
  }
});
