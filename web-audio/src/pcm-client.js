const FRAME_BYTES = 8 + 512 * 2 * 4;
const MAX_IN_FLIGHT = 16;
const UINT64_LIMIT = 2n ** 64n;

export function decodePcm(buffer) {
  if (!(buffer instanceof ArrayBuffer) || buffer.byteLength !== FRAME_BYTES) throw new Error("Invalid PCM frame size");
  const view = new DataView(buffer);
  const start = view.getBigUint64(0, true);
  if (start + 512n > UINT64_LIMIT) throw new Error("PCM position overflow");
  const samples = new Float32Array(1024);
  for (let i = 0; i < samples.length; i++) {
    const sample = view.getFloat32(8 + i * 4, true);
    if (!Number.isFinite(sample)) throw new Error("Invalid PCM sample");
    samples[i] = sample;
  }
  return { start, samples };
}

// Each start owns a new socket, context and position baseline.
export class PcmClient {
  constructor({ url = "ws://127.0.0.1:8765", capacityFrames = 8192, onState = () => {} } = {}) {
    if (!Number.isSafeInteger(capacityFrames) || capacityFrames < 512) throw new RangeError("Invalid capacity");
    this.url = url;
    this.capacityFrames = capacityFrames;
    this.onState = onState;
    this.session = null;
    this.sequence = 0;
  }

  async start() {
    const sequence = ++this.sequence;
    if (this.session) await this.closeSession(this.session);
    if (sequence !== this.sequence) return;
    const session = { closed: false, pending: 0, lastEnd: null, subscribed: false };
    this.session = session;
    try {
      const context = new AudioContext({ sampleRate: 48000 });
      session.context = context;
      if (context.sampleRate !== 48000) throw new Error("AudioContext must support 48000 Hz");
      await context.audioWorklet.addModule(new URL("./pcm-worklet.js", import.meta.url));
      if (session.closed) return;
      const node = new AudioWorkletNode(context, "humming-pcm", {
        numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2],
        processorOptions: { capacityFrames: this.capacityFrames }
      });
      session.node = node;
      node.connect(context.destination);
      node.port.onmessage = ({ data }) => {
        if (session.closed) return;
        if (data.type === "accepted") session.pending--;
        else if (data.type === "error") this.fail(session, data.message);
      };
      node.onprocessorerror = () => this.fail(session, "AudioWorklet processor error");
      await context.resume();
      if (session.closed) return;
      if (context.state !== "running") throw new Error("AudioContext could not be started");
      const socket = new WebSocket(this.url);
      session.socket = socket;
      socket.binaryType = "arraybuffer";
      socket.onopen = () => socket.send(JSON.stringify({ type: "subscribePcm" }));
      socket.onmessage = ({ data }) => {
        if (session.closed) return;
        try {
          if (typeof data === "string") {
            const message = JSON.parse(data);
            if (message.type === "pcmSubscription") {
              if (session.subscribed || message.ok !== true) throw new Error("PCM subscription rejected");
              session.subscribed = true;
              this.onState({ state: "playing" });
            }
            return;
          }
          if (!session.subscribed) throw new Error("PCM received before subscription");
          const { start, samples } = decodePcm(data);
          if (session.lastEnd !== null && start < session.lastEnd) throw new Error("Overlapping PCM block");
          if (session.pending >= MAX_IN_FLIGHT) throw new Error("PCM delivery capacity exceeded");
          session.lastEnd = start + 512n;
          session.pending++;
          node.port.postMessage({ start, samples: samples.buffer }, [samples.buffer]);
        } catch (error) {
          this.fail(session, error.message);
        }
      };
      socket.onerror = () => this.fail(session, "PCM WebSocket error");
      socket.onclose = () => this.fail(session, "PCM WebSocket closed");
      this.onState({ state: "connecting" });
    } catch (error) {
      if (session.closed) return;
      this.fail(session, error.message);
      throw error;
    }
  }

  fail(session, message) {
    if (session.closed) return;
    void this.closeSession(session).catch(() => {});
    this.onState({ state: "error", message });
  }

  async closeSession(session) {
    session.closed = true;
    if (this.session === session) this.session = null;
    if (session.socket) {
      session.socket.onopen = session.socket.onmessage = session.socket.onerror = session.socket.onclose = null;
      session.socket.close();
    }
    if (session.node) {
      session.node.port.onmessage = null;
      session.node.disconnect();
      session.node.port.close();
    }
    if (session.context && session.context.state !== "closed") await session.context.close();
  }

  async stop() {
    ++this.sequence;
    const session = this.session;
    if (!session) return;
    await this.closeSession(session);
    this.onState({ state: "stopped" });
  }
}
