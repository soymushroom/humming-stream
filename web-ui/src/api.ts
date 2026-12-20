import {
  normalizeMeasure,
  type Measure,
  type MeasureNote,
  type MeasureSummary,
  type PlaybackStatus,
} from "./model";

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

export type MeasureRange = {
  measures: Measure[];
  revision: number;
  totalCount: number;
};

export type MemoWindowAnchor =
  | { fromIndex: number }
  | { aroundMeasureId: string }
  | { dayStart: string; dayEnd: string };

export type MemoWindow = {
  measures: MeasureSummary[];
  totalCount: number;
  startIndex: number;
  anchorIndex: number | null;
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

  constructor(
    private readonly url: string,
    private readonly onConnectionError?: () => void,
  ) {}

  start(): void {
    this.stopped = false;
    this.connect();
  }

  close(): void {
    this.stopped = true;
    if (this.reconnectTimer !== null) window.clearTimeout(this.reconnectTimer);
    this.reconnectTimer = null;
    this.socket?.close();
    this.socket = null;
    this.setConnected(false);
    this.failPending(new ScoreApiError("Connection closed", "ConnectionClosed"));
  }

  reconnect(): void {
    if (this.stopped) return;
    if (this.socket) {
      this.abandon(
        this.socket,
        new ScoreApiError("状態を再取得するため接続を更新しました", "ConnectionClosed"),
      );
    } else {
      this.scheduleReconnect();
    }
  }

  subscribe(listener: (connected: boolean) => void): () => void {
    this.listeners.add(listener);
    listener(this.connected);
    return () => this.listeners.delete(listener);
  }

  send(type: string, args: Record<string, unknown> = {}): Promise<Record<string, unknown>> {
    return new Promise((resolve, reject) => {
      if (!this.connected || !this.socket) {
        reject(new ScoreApiError("未接続のため操作は送信されませんでした", "ConnectionClosed"));
        return;
      }
      this.queue.push({ command: { type, ...args }, resolve, reject });
      this.flush();
    });
  }

  async listMeasureRange(
    start: { fromOrdinal: number } | { afterOrderKey: string } | { beforeOrderKey: string },
    limit: number,
  ): Promise<MeasureRange> {
    const page = await this.send("listMeasures", { ...start, limit });
    if (
      !Array.isArray(page.measures) ||
      !Number.isSafeInteger(page.revision) ||
      !Number.isSafeInteger(page.totalCount) ||
      Number(page.totalCount) < 0
    )
      throw new ScoreApiError("Invalid listMeasures response");
    const measures = page.measures.map(normalizeMeasure);
    if (
      measures.some(
        (measure, index) =>
          measure.ordinal === undefined ||
          measure.ordinal > Number(page.totalCount) ||
          (index > 0 && measure.ordinal !== measures[index - 1].ordinal! + 1),
      )
    )
      throw new ScoreApiError("Invalid measure ordinals");
    return { measures, revision: page.revision as number, totalCount: page.totalCount as number };
  }

  async getMeasure(measureId: string): Promise<Measure> {
    const response = await this.send("getMeasure", { measureId });
    const measure = normalizeMeasure(response.measure);
    if (measure.id !== measureId) throw new ScoreApiError("Invalid getMeasure response");
    return measure;
  }

  async getScoreContinuations(measure: Measure, revision: number): Promise<MeasureNote[]> {
    const response = await this.send("getScoreContinuations", { measureId: measure.id });
    if (response.revision !== revision)
      throw new ScoreApiError("Score changed", "RevisionConflict");
    return normalizeMeasure({ ...measure, notes: response.notes }).notes;
  }

  async listMemoWindow(
    anchor: MemoWindowAnchor,
    limit: number,
    revision: number,
  ): Promise<MemoWindow> {
    const page = await this.send("listMemoWindow", { ...anchor, limit });
    if (page.revision !== revision) throw new ScoreApiError("Score changed", "RevisionConflict");
    if (
      !Array.isArray(page.measures) ||
      !Number.isSafeInteger(page.totalCount) ||
      Number(page.totalCount) < 0 ||
      !Number.isSafeInteger(page.startIndex) ||
      Number(page.startIndex) < 1 ||
      (page.anchorIndex !== null &&
        (!Number.isSafeInteger(page.anchorIndex) ||
          Number(page.anchorIndex) < 1 ||
          Number(page.anchorIndex) > Number(page.totalCount))) ||
      page.measures.length > limit ||
      (page.measures.length > 0 &&
        Number(page.startIndex) + page.measures.length - 1 > Number(page.totalCount))
    )
      throw new ScoreApiError("Invalid memo window");
    const memos: MeasureSummary[] = [];
    for (const raw of page.measures) {
      if (!raw || typeof raw !== "object") throw new ScoreApiError("Invalid score summary");
      const item = raw as Record<string, unknown>;
      if (
        typeof item.id !== "string" ||
        typeof item.orderKey !== "string" ||
        typeof item.createdAt !== "string" ||
        typeof item.updatedAt !== "string" ||
        !Number.isSafeInteger(item.ordinal) ||
        Number(item.ordinal) < 1 ||
        typeof item.memo !== "string" ||
        !item.memo ||
        !Number.isFinite(Date.parse(item.updatedAt)) ||
        !Number.isFinite(Date.parse(item.createdAt))
      )
        throw new ScoreApiError("Invalid score summary");
      const previous = memos.at(-1);
      if (
        previous &&
        (previous.updatedAt > item.updatedAt ||
          (previous.updatedAt === item.updatedAt && previous.ordinal >= Number(item.ordinal)))
      )
        throw new ScoreApiError("Invalid memo ordering");
      memos.push(item as MeasureSummary);
    }
    return {
      measures: memos,
      totalCount: page.totalCount as number,
      startIndex: page.startIndex as number,
      anchorIndex: page.anchorIndex as number | null,
    };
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
            pending.reject(
              new ScoreApiError(error.message ?? error.code ?? "API error", error.code),
            );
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
        if (this.socket === socket) {
          this.setConnected(false);
          this.onConnectionError?.();
        }
      });
    } catch {
      this.onConnectionError?.();
      this.scheduleReconnect();
    }
  }

  private disconnected(socket: WebSocket): void {
    if (this.socket !== socket) return;
    this.socket = null;
    this.setConnected(false);
    this.onConnectionError?.();
    this.failPending(
      new ScoreApiError(
        "接続が切断されました。送信済み操作の結果は不明です。再接続後に状態を確認してください",
        "ConnectionClosed",
      ),
      new ScoreApiError("接続が切断され、未送信の操作は取り消されました", "ConnectionClosed"),
    );
    this.scheduleReconnect();
  }

  private abandon(socket: WebSocket, error: ScoreApiError): void {
    if (this.socket !== socket) return;
    this.socket = null;
    this.setConnected(false);
    this.failPending(
      error,
      new ScoreApiError("接続が切断され、未送信の操作は取り消されました", "ConnectionClosed"),
    );
    socket.close();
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
    const socket = this.socket;
    const timer = window.setTimeout(() => {
      if (this.pending?.reject !== next.reject) return;
      this.abandon(
        socket,
        new ScoreApiError(
          "応答がタイムアウトしました。送信済み操作の結果は不明です。再接続後に状態を確認してください",
          "Timeout",
        ),
      );
    }, 10000);
    this.pending = { ...next, timer };
    try {
      socket.send(JSON.stringify(next.command));
    } catch {
      this.abandon(
        socket,
        new ScoreApiError(
          "送信に失敗しました。操作結果を確認してから再操作してください",
          "ConnectionClosed",
        ),
      );
    }
  }

  private failPending(error: ScoreApiError, queuedError = error): void {
    if (this.pending) {
      window.clearTimeout(this.pending.timer);
      this.pending.reject(error);
      this.pending = null;
    }
    for (const item of this.queue.splice(0)) item.reject(queuedError);
  }

  private setConnected(value: boolean): void {
    if (this.connected === value) return;
    this.connected = value;
    for (const listener of this.listeners) listener(value);
  }
}

export function isPlaybackStatus(value: Record<string, unknown>): value is PlaybackStatus {
  const validPosition = (position: unknown) =>
    position === null ||
    (typeof position === "object" &&
      position !== null &&
      typeof (position as Record<string, unknown>).measureId === "string" &&
      typeof (position as Record<string, unknown>).beatOffset === "string");
  const validDetails = (details: unknown) =>
    Array.isArray(details) &&
    details.every((item) => {
      if (typeof item !== "object" || item === null) return false;
      const detail = item as Record<string, unknown>;
      return (
        typeof detail.measureId === "string" &&
        typeof detail.reason === "string" &&
        (detail.noteIndex === undefined ||
          (Number.isInteger(detail.noteIndex) && (detail.noteIndex as number) >= 0))
      );
    });
  const failure = value.lastError;
  const validFailure =
    failure === null ||
    (typeof failure === "object" &&
      failure !== null &&
      typeof (failure as Record<string, unknown>).code === "string" &&
      typeof (failure as Record<string, unknown>).message === "string" &&
      ((failure as Record<string, unknown>).revision === null ||
        Number.isInteger((failure as Record<string, unknown>).revision)) &&
      validPosition((failure as Record<string, unknown>).position) &&
      validDetails((failure as Record<string, unknown>).details));
  const warnings = value.warnings;
  const validWarnings =
    Array.isArray(warnings) &&
    warnings.every((warning) => {
      if (typeof warning !== "object" || warning === null) return false;
      const item = warning as Record<string, unknown>;
      return (
        Number.isSafeInteger(item.id) &&
        (item.id as number) > 0 &&
        typeof item.code === "string" &&
        typeof item.message === "string" &&
        Number.isInteger(item.revision) &&
        validPosition(item.position) &&
        item.position !== null &&
        validDetails(item.details)
      );
    });
  return (
    ["Playing", "Paused", "Stopped", "WaitingForData"].includes(String(value.state)) &&
    validPosition(value.position) &&
    Number.isInteger(value.revision) &&
    validFailure &&
    validWarnings
  );
}
