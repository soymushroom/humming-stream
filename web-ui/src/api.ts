import { normalizeMeasure, type Measure, type PlaybackStatus } from "./model";

type ApiErrorPayload = {
  error?: {
    code?: string;
    message?: string;
  };
};

export class ScoreApiError extends Error {
  constructor(
    message: string,
    readonly code = "ApiError",
  ) {
    super(message);
    this.name = "ScoreApiError";
  }
}

type Pending = {
  resolve: (value: Record<string, unknown>) => void;
  reject: (reason: unknown) => void;
  timer: number;
};

export class ScoreApi {
  private socket: WebSocket | null = null;
  private pending: Pending | null = null;
  private queue: Array<{
    command: Record<string, unknown>;
    resolve: Pending["resolve"];
    reject: Pending["reject"];
  }> = [];
  private listeners = new Set<(connected: boolean) => void>();
  private reconnectTimer: number | null = null;
  private stopped = false;
  private connected = false;

  constructor(private readonly url: string) {}

  start(): void {
    this.stopped = false;
    this.connect();
  }

  close(): void {
    this.stopped = true;
    if (this.reconnectTimer !== null) window.clearTimeout(this.reconnectTimer);
    this.socket?.close();
    this.socket = null;
    this.setConnected(false);
    this.failPending(new ScoreApiError("Connection closed", "ConnectionClosed"));
  }

  subscribe(listener: (connected: boolean) => void): () => void {
    this.listeners.add(listener);
    listener(this.connected);
    return () => this.listeners.delete(listener);
  }

  send(
    type: string,
    args: Record<string, unknown> = {},
  ): Promise<Record<string, unknown>> {
    return new Promise((resolve, reject) => {
      this.queue.push({ command: { type, ...args }, resolve, reject });
      this.flush();
    });
  }

  async listMeasures(): Promise<Measure[]> {
    const measures: Measure[] = [];
    let afterOrderKey: string | undefined;
    do {
      const page = await this.send("listMeasures", {
        limit: 1000,
        ...(afterOrderKey ? { afterOrderKey } : {}),
      });
      if (!Array.isArray(page.measures)) throw new ScoreApiError("Invalid listMeasures response");
      const listed = page.measures.map(normalizeMeasure);
      for (let offset = 0; offset < listed.length; offset += 8) {
        const batch = listed.slice(offset, offset + 8);
        const detailed = await Promise.all(batch.map(async (measure) => {
          const response = await this.send("getMeasure", { measureId: measure.id });
          const detail = normalizeMeasure(response.measure);
          if (detail.id !== measure.id || detail.orderKey !== measure.orderKey) {
            throw new ScoreApiError("Measure changed while loading the score", "RevisionConflict");
          }
          return detail;
        }));
        measures.push(...detailed);
      }
      afterOrderKey = typeof page.nextCursor === "string" ? page.nextCursor : undefined;
      if (listed.length === 0 && afterOrderKey) {
        throw new ScoreApiError("listMeasures returned an empty page with a cursor");
      }
    } while (afterOrderKey);
    return measures;
  }

  private connect(): void {
    if (this.stopped || this.socket) return;
    try {
      const socket = new WebSocket(this.url);
      this.socket = socket;
      socket.addEventListener("open", () => {
        if (this.socket !== socket) return;
        this.setConnected(true);
        this.flush();
      });
      socket.addEventListener("message", (event) => {
        if (this.socket !== socket || !this.pending) return;
        const pending = this.pending;
        this.pending = null;
        window.clearTimeout(pending.timer);
        try {
          const value = JSON.parse(String(event.data)) as Record<string, unknown>;
          const error = (value as ApiErrorPayload).error;
          if (error) {
            pending.reject(new ScoreApiError(error.message ?? error.code ?? "API error", error.code));
          } else {
            pending.resolve(value);
          }
        } catch (error) {
          pending.reject(error);
        }
        this.flush();
      });
      socket.addEventListener("close", () => this.disconnected(socket));
      socket.addEventListener("error", () => {
        if (this.socket === socket) this.setConnected(false);
      });
    } catch {
      this.scheduleReconnect();
    }
  }

  private disconnected(socket: WebSocket): void {
    if (this.socket !== socket) return;
    this.socket = null;
    this.setConnected(false);
    this.failPending(new ScoreApiError("WebSocket disconnected", "ConnectionClosed"));
    this.scheduleReconnect();
  }

  private scheduleReconnect(): void {
    if (this.stopped || this.reconnectTimer !== null) return;
    this.reconnectTimer = window.setTimeout(() => {
      this.reconnectTimer = null;
      this.connect();
    }, 1000);
  }

  private flush(): void {
    if (!this.connected || !this.socket || this.pending || this.queue.length === 0) return;
    const next = this.queue.shift()!;
    const timer = window.setTimeout(() => {
      if (this.pending?.reject !== next.reject) return;
      this.pending = null;
      next.reject(new ScoreApiError("API request timed out", "Timeout"));
      this.flush();
    }, 10000);
    this.pending = { ...next, timer };
    try {
      this.socket.send(JSON.stringify(next.command));
    } catch {
      window.clearTimeout(timer);
      this.pending = null;
      next.reject(new ScoreApiError("Could not send API command", "ConnectionClosed"));
      this.flush();
    }
  }

  private failPending(error: ScoreApiError): void {
    if (this.pending) {
      window.clearTimeout(this.pending.timer);
      this.pending.reject(error);
      this.pending = null;
    }
    for (const item of this.queue.splice(0)) item.reject(error);
  }

  private setConnected(value: boolean): void {
    if (this.connected === value) return;
    this.connected = value;
    for (const listener of this.listeners) listener(value);
  }
}

export function isPlaybackStatus(value: Record<string, unknown>): value is PlaybackStatus {
  const position = value.position;
  const validPosition = position === null || (
    typeof position === "object" &&
    typeof (position as Record<string, unknown>).measureId === "string" &&
    typeof (position as Record<string, unknown>).beatOffset === "string"
  );
  return (
    ["Playing", "Paused", "Stopped", "WaitingForData"].includes(String(value.state)) &&
    validPosition &&
    Number.isInteger(value.revision)
  );
}
