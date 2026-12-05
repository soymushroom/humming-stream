import { PcmRing } from "./pcm-ring.js";

const UNDERRUN_FRAMES = 2048;

class PcmProcessor extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.ring = new PcmRing(options.processorOptions.capacityFrames, options.processorOptions.minimumPosition ?? null);
    this.failed = false;
    this.ready = false;
    this.prebufferFrames = options.processorOptions.prebufferFrames ?? 0;
    this.bufferingFrames = 0;
    this.started = false;
    this.port.onmessage = ({ data }) => {
      if (this.failed) return;
      try {
        this.ring.push(data.start, new Float32Array(data.samples));
        this.port.postMessage({ type: "accepted" });
      } catch (error) {
        this.failed = true;
        this.port.postMessage({ type: "error", message: error.message });
      }
    };
  }

  process(_inputs, outputs) {
    if (!this.ready) {
      this.ready = true;
      this.port.postMessage({ type: "ready" });
    }
    const output = outputs[0];
    const bufferedFrames = this.ring.position === null || this.ring.lastEnd === null
      ? 0n : this.ring.lastEnd - this.ring.position;
    if (!this.started && bufferedFrames < BigInt(this.prebufferFrames)) {
      for (const channel of output ?? []) channel.fill(0);
      if (this.ring.position !== null) {
        this.bufferingFrames += output?.[0]?.length ?? 0;
        if (this.bufferingFrames >= this.prebufferFrames + UNDERRUN_FRAMES) {
          this.failed = true;
          this.port.postMessage({ type: "underrun", position: this.ring.position });
        }
      }
      return !this.failed;
    }
    this.started = true;
    if (!this.failed && output?.length >= 2 && this.ring.render(output[0], output[1], UNDERRUN_FRAMES)) {
      this.failed = true;
      this.port.postMessage({ type: "underrun", position: this.ring.position });
    }
    return !this.failed;
  }
}

registerProcessor("humming-pcm", PcmProcessor);
