import test from "node:test";
import assert from "node:assert/strict";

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
