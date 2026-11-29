import { PcmRing } from "./pcm-ring.js";

class PcmProcessor extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.ring = new PcmRing(options.processorOptions.capacityFrames);
    this.failed = false;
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
    const output = outputs[0];
    if (!this.failed && output?.length >= 2) this.ring.render(output[0], output[1]);
    return !this.failed;
  }
}

registerProcessor("humming-pcm", PcmProcessor);
