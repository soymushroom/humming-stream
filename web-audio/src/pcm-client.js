const FRAME_BYTES = 8 + 512 * 2 * 4;
const MAX_IN_FLIGHT = 16;
const UINT64_LIMIT = 2n ** 64n;
const MAX_RECOVERIES = 3;
const RECOVERY_DELAY_MS = 100;
const AUDIO_START_TIMEOUT_MS = 5000;
const FIRST_BLOCK_TIMEOUT_MS = 5000;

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
  constructor({ url = "ws://127.0.0.1:8765", capacityFrames = 8192, onState = () => {}, workletUrl = new URL("./pcm-worklet.js", import.meta.url) } = {}) {
    if (!Number.isSafeInteger(capacityFrames) || capacityFrames < 512) throw new RangeError("Invalid capacity");
    this.url = url;
    this.capacityFrames = capacityFrames;
    this.onState = onState;
    this.workletUrl = workletUrl;
    this.session = null;
    this.sequence = 0;
    this.recovering = false;
  }

  async start() {
    const sequence = ++this.sequence;
    this.recovering = false;
    if (this.session) await this.closeSession(this.session);
    if (sequence !== this.sequence) return;
    await this.connect(sequence, { attempts: 0, minimumPosition: null });
  }

  async connect(sequence, recovery) {
    if (sequence !== this.sequence) return;
    const session = { closed: false, pending: 0, lastEnd: null, subscribed: false, recovery };
    this.session = session;
    this.onState({ state: "connecting" });
    if (session.closed || sequence !== this.sequence) return;
    try {
      const context = new AudioContext({ sampleRate: 48000 });
      session.context = context;
      if (context.sampleRate !== 48000) throw new Error("AudioContext must support 48000 Hz");
      if (!context.audioWorklet || typeof AudioWorkletNode === "undefined") throw new Error("AudioWorklet is not supported");
      const deadline = new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
          session.finishStartup = null;
          reject(new Error("Audio startup timed out"));
        }, AUDIO_START_TIMEOUT_MS);
        session.finishStartup = () => { clearTimeout(timer); session.finishStartup = null; resolve(); };
      });
      const resumed = context.resume();
      const loaded = Promise.resolve().then(() => {
        if (!session.closed) return context.audioWorklet.addModule(this.workletUrl);
      });
      await Promise.race([Promise.all([resumed, loaded]), deadline]);
      if (session.closed) return;
      const node = new AudioWorkletNode(context, "humming-pcm", {
        numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2],
        processorOptions: {
          capacityFrames: this.capacityFrames,
          minimumPosition: recovery.minimumPosition,
          prebufferFrames: Math.min(2048, this.capacityFrames)
        }
      });
      session.node = node;
      const ready = new Promise((resolve) => {
        session.finishReady = () => { session.finishReady = null; resolve(); };
      });
      node.port.onmessage = ({ data }) => {
        if (session.closed) return;
        if (data.type === "ready") session.finishReady?.();
        else if (data.type === "accepted") session.pending--;
        else if (data.type === "error") this.fail(session, data.message);
        else if (data.type === "underrun") this.recover(session, sequence, data.position);
      };
      node.onprocessorerror = () => this.fail(session, "AudioWorklet processor error");
      node.connect(context.destination);
      if (context.state !== "running") throw new Error("AudioContext could not be started");
      await Promise.race([ready, deadline]);
      if (session.closed) return;
      session.finishStartup?.();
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
              session.firstBlockTimer = setTimeout(() => {
                session.firstBlockTimer = null;
                this.recover(session, sequence, recovery.minimumPosition ?? 0n);
              }, FIRST_BLOCK_TIMEOUT_MS);
              this.onState({ state: "subscribed" });
            }
            return;
          }
          if (!session.subscribed) throw new Error("PCM received before subscription");
          const { start, samples } = decodePcm(data);
          if (session.lastEnd !== null && start < session.lastEnd) throw new Error("Overlapping PCM block");
          if (session.pending >= MAX_IN_FLIGHT) throw new Error("PCM delivery capacity exceeded");
          clearTimeout(session.firstBlockTimer);
          session.firstBlockTimer = null;
          session.lastEnd = start + 512n;
          session.pending++;
          node.port.postMessage({ start, samples: samples.buffer }, [samples.buffer]);
          if (!session.received) {
            session.received = true;
            this.onState({ state: "receiving" });
          }
        } catch (error) {
          this.fail(session, error.message);
        }
      };
      socket.onerror = () => this.fail(session, "PCM WebSocket error");
      socket.onclose = () => this.fail(session, "PCM WebSocket closed");
    } catch (error) {
      if (session.closed) return;
      this.fail(session, error.message);
      throw error;
    }
  }

  recover(session, sequence, position) {
    if (session.closed || sequence !== this.sequence) return;
    const recovery = session.recovery;
    if (typeof position !== "bigint" || position < 0n) {
      this.fail(session, "Invalid underrun position");
      return;
    }
    if (recovery.attempts >= MAX_RECOVERIES) {
      this.fail(session, "PCM underrun recovery limit exceeded");
      return;
    }
    recovery.attempts++;
    if (recovery.minimumPosition === null || position > recovery.minimumPosition) recovery.minimumPosition = position;
    this.recovering = true;
    void this.closeSession(session).then(async () => {
      if (sequence !== this.sequence) return;
      this.onState({ state: "recovering", attempt: recovery.attempts, maxAttempts: MAX_RECOVERIES, position: recovery.minimumPosition.toString() });
      await new Promise((resolve) => setTimeout(resolve, RECOVERY_DELAY_MS));
      if (sequence === this.sequence) {
        this.recovering = false;
        try { await this.connect(sequence, recovery); } catch { /* connect reports its own error */ }
      }
    }).catch((error) => {
      if (sequence === this.sequence) {
        this.recovering = false;
        this.onState({ state: "error", message: error.message });
      }
    });
  }

  fail(session, message) {
    if (session.closed) return;
    void this.closeSession(session).catch(() => {});
    this.onState({ state: "error", message });
  }

  async closeSession(session) {
    session.closed = true;
    clearTimeout(session.firstBlockTimer);
    session.firstBlockTimer = null;
    session.finishStartup?.();
    session.finishReady?.();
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
    const sequence = ++this.sequence;
    const session = this.session;
    const recovering = this.recovering;
    this.recovering = false;
    if (!session && !recovering) return;
    if (session) await this.closeSession(session);
    if (sequence !== this.sequence) return;
    this.onState({ state: "stopped" });
  }
}
