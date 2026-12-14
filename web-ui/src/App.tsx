import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { ScoreApi, ScoreApiError, isPlaybackStatus } from "./api";
import { PcmClient, type PcmState } from "../../web-audio/src/pcm-client.js";
import workletUrl from "../../web-audio/src/pcm-worklet.js?worker&url";
import { MemoTimeline } from "./MemoTimeline";
import {
  articulationMark,
  beatsPerMeasure,
  compare,
  fraction,
  noteSegments,
  pitchLane,
  ratio,
  type Measure,
  type PlaybackPosition,
  type PlaybackState,
  type PlaybackStatus,
} from "./model";

declare global {
  interface Window {
    __SCORE_WS_URL__?: string;
  }
}

const WRAP_ZOOM_THRESHOLD = 0.75;
const MIN_ZOOM = 0.5;
const MAX_ZOOM = 1.4;

function measureLabel(index: number, count: number): string {
  if (index < 0) return "—";
  return `${index + 1} / ${count}`;
}

function errorPositionLabel(position: PlaybackPosition): string {
  return `${position.measureId} · ${position.beatOffset}`;
}

function stateLabel(state: PlaybackState | null, unavailableMessage: string): string {
  if (!state) return unavailableMessage || "状態を取得できません";
  return {
    Playing: "再生中",
    Paused: "一時停止",
    Stopped: "停止中",
    WaitingForData: "データ待機中",
  }[state];
}

function App() {
  const apiRef = useRef<ScoreApi | null>(null);
  const pcmRef = useRef<PcmClient | null>(null);
  const [pcmState, setPcmState] = useState<PcmState>({ state: "stopped" });
  const canvasRef = useRef<HTMLDivElement>(null);
  const rowsRef = useRef<HTMLDivElement>(null);
  const programmaticScroll = useRef(false);
  const [connected, setConnected] = useState(false);
  const [ready, setReady] = useState(false);
  const [measures, setMeasures] = useState<Measure[]>([]);
  const [scoreRevision, setScoreRevision] = useState<number | null>(null);
  const [status, setStatus] = useState<PlaybackStatus | null>(null);
  const [playbackNotice, setPlaybackNotice] = useState("");
  const [bpm, setBpm] = useState<number | null>(null);
  const [tempoPoints, setTempoPoints] = useState<
    Array<{
      position: PlaybackPosition;
      bpm: number;
    }>
  >([]);
  const [bpmInput, setBpmInput] = useState("");
  const [zoom, setZoom] = useState(1);
  const [canvasWidth, setCanvasWidth] = useState(0);
  const [following, setFollowing] = useState(true);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");

  useEffect(() => {
    const pcm = new PcmClient({
      url: window.__SCORE_WS_URL__ ?? "ws://127.0.0.1:8765",
      workletUrl,
      onState: setPcmState,
    });
    pcmRef.current = pcm;
    return () => {
      pcmRef.current = null;
      void pcm.stop();
    };
  }, []);

  const [displayedMemo, setDisplayedMemo] = useState<{
    sourceMeasureId: string;
    text: string;
    createdAt: string;
    updatedAt: string;
  } | null>(null);
  const projectMeasureIdentityRef = useRef<string | null>(null);
  const lastPlaybackMeasureIdRef = useRef<string | null>(null);
  const lastPlaybackStateRef = useRef<PlaybackState | null>(null);
  const currentMeasureIndex = useMemo(() => {
    if (status?.position) {
      const found = measures.findIndex((measure) => measure.id === status.position?.measureId);
      if (found >= 0) return found;
    }
    return -1;
  }, [measures, status?.position]);
  const currentMeasure = currentMeasureIndex >= 0 ? measures[currentMeasureIndex] : null;
  const currentPosition = status?.position ?? null;
  const noteSegmentsByMeasure = useMemo(() => noteSegments(measures), [measures]);
  const formatLocalDateTime = (value: string) =>
    new Intl.DateTimeFormat(undefined, {
      dateStyle: "medium",
      timeStyle: "short",
    }).format(new Date(value));

  useEffect(() => {
    if (!connected || !ready) return;

    // The score API has no project ID, so use the complete measure-ID set.
    const projectMeasureIdentity = measures
      .map((measure) => measure.id)
      .sort()
      .join("\0");
    if (
      projectMeasureIdentityRef.current !== null &&
      projectMeasureIdentityRef.current !== projectMeasureIdentity
    ) {
      setDisplayedMemo(null);
      lastPlaybackMeasureIdRef.current = null;
      lastPlaybackStateRef.current = null;
    }
    projectMeasureIdentityRef.current = projectMeasureIdentity;

    if (!currentMeasure) return;
    if (status?.state === "Stopped" && lastPlaybackStateRef.current !== "Stopped") {
      lastPlaybackMeasureIdRef.current = currentMeasure.id;
      lastPlaybackStateRef.current = status.state;
      return;
    }
    const previousMeasureId = lastPlaybackMeasureIdRef.current;
    const previousIndex = previousMeasureId
      ? measures.findIndex((measure) => measure.id === previousMeasureId)
      : -1;
    const currentIndex = currentMeasureIndex;
    let memoMeasure: Measure | null = null;
    if (previousIndex < 0 || previousIndex === currentIndex) {
      memoMeasure = currentMeasure.memo ? currentMeasure : null;
    } else {
      const step = currentIndex > previousIndex ? 1 : -1;
      for (let index = previousIndex + step; index !== currentIndex + step; index += step) {
        const measure = measures[index];
        if (measure?.memo) memoMeasure = measure;
      }
    }
    lastPlaybackMeasureIdRef.current = currentMeasure.id;
    lastPlaybackStateRef.current = status?.state ?? null;
    if (memoMeasure?.memo) {
      const next = {
        sourceMeasureId: memoMeasure.id,
        text: memoMeasure.memo,
        createdAt: memoMeasure.createdAt,
        updatedAt: memoMeasure.updatedAt,
      };
      setDisplayedMemo((previous) =>
        previous?.sourceMeasureId === next.sourceMeasureId &&
        previous.text === next.text &&
        previous.createdAt === next.createdAt &&
        previous.updatedAt === next.updatedAt
          ? previous
          : next,
      );
    }
  }, [connected, currentMeasure, currentMeasureIndex, measures, ready, status?.state]);

  const effectiveBpm = useMemo(() => {
    if (bpm === null || !currentPosition) return bpm;
    const positionIndex = measures.findIndex((measure) => measure.id === currentPosition.measureId);
    if (positionIndex < 0) return bpm;
    let result = bpm;
    let selectedIndex = -1;
    let selectedOffset = { numerator: 0n, denominator: 1n };
    for (const point of tempoPoints) {
      const pointIndex = measures.findIndex((measure) => measure.id === point.position.measureId);
      if (pointIndex < 0 || pointIndex > positionIndex) continue;
      const offset = fraction(point.position.beatOffset);
      const isBeforeCurrent =
        pointIndex < positionIndex ||
        (pointIndex === positionIndex &&
          compare(offset, fraction(currentPosition.beatOffset)) <= 0);
      const isAfterSelected =
        pointIndex > selectedIndex ||
        (pointIndex === selectedIndex && compare(offset, selectedOffset) > 0);
      if (isBeforeCurrent && isAfterSelected) {
        result = point.bpm;
        selectedIndex = pointIndex;
        selectedOffset = offset;
      }
    }
    return result;
  }, [bpm, currentPosition, measures, tempoPoints]);
  const measureWidth = Math.round(228 * zoom);
  const rowCapacity =
    zoom <= WRAP_ZOOM_THRESHOLD && canvasWidth > 0
      ? Math.max(1, Math.floor(canvasWidth / measureWidth))
      : Math.max(1, measures.length);
  const rowCount = measures.length === 0 ? 0 : Math.ceil(measures.length / rowCapacity);
  const waiting = status?.state === "WaitingForData";

  const refreshStatus = useCallback(async () => {
    const api = apiRef.current;
    if (!api) return;
    const response = await api.send("getPlaybackStatus");
    if (!isPlaybackStatus(response)) throw new ScoreApiError("Invalid getPlaybackStatus response");
    setPlaybackNotice("");
    setStatus((current) => {
      if (
        current?.state === response.state &&
        current.revision === response.revision &&
        current.position?.measureId === response.position?.measureId &&
        current.position?.beatOffset === response.position?.beatOffset &&
        JSON.stringify(current.lastError) === JSON.stringify(response.lastError)
      ) {
        return current;
      }
      return response;
    });
  }, []);

  useEffect(() => {
    const url = window.__SCORE_WS_URL__ ?? "ws://127.0.0.1:8765";
    const api = new ScoreApi(url);
    apiRef.current = api;
    const unsubscribe = api.subscribe(setConnected);
    api.start();
    return () => {
      unsubscribe();
      api.close();
      apiRef.current = null;
    };
  }, []);

  useEffect(() => {
    if (!connected) {
      setReady(false);
      setStatus(null);
      setMeasures([]);
      setScoreRevision(null);
      setBpm(null);
      setTempoPoints([]);
      return;
    }
    if (scoreRevision !== null && (!status || scoreRevision === status.revision)) return;
    let active = true;
    const api = apiRef.current!;
    setReady(false);
    void (async () => {
      // Score reads are not atomic; do not enable controls on a mixed revision.
      for (let attempt = 0; attempt < 3; attempt++) {
        const before = await api.send("getTempoMap");
        let score: Measure[];
        try {
          score = await api.listMeasures();
        } catch (cause) {
          if (cause instanceof ScoreApiError && cause.code === "RevisionConflict") continue;
          throw cause;
        }
        const tempo = await api.send("getTempoMap");
        let playback: PlaybackStatus | null = null;
        try {
          const response = await api.send("getPlaybackStatus");
          if (!isPlaybackStatus(response))
            throw new ScoreApiError("Invalid getPlaybackStatus response");
          playback = response;
        } catch (cause) {
          if (!(cause instanceof ScoreApiError) || cause.code !== "PlaybackUnavailable")
            throw cause;
        }
        if (
          !Number.isInteger(before.revision) ||
          !Number.isInteger(tempo.revision) ||
          typeof tempo.defaultBpm !== "number" ||
          !Array.isArray(tempo.points)
        )
          throw new ScoreApiError("Invalid getTempoMap response");
        if (
          before.revision !== tempo.revision ||
          (playback && playback.revision !== tempo.revision)
        ) {
          continue;
        }
        if (!active) return;
        setMeasures(score);
        setScoreRevision(tempo.revision as number);
        setBpm(tempo.defaultBpm);
        setBpmInput((value) => value || String(tempo.defaultBpm));
        setTempoPoints(tempo.points as Array<{ position: PlaybackPosition; bpm: number }>);
        setStatus(playback);
        setPlaybackNotice(playback ? "" : "再生エンジン未提供");
        setReady(true);
        return;
      }
      throw new ScoreApiError(
        "楽譜が更新中のため再取得できません。ページを再読み込みしてください",
        "RevisionConflict",
      );
    })().catch((cause: unknown) => {
      if (active) setError(cause instanceof Error ? cause.message : "状態を取得できません");
    });
    return () => {
      active = false;
    };
  }, [connected, scoreRevision, status?.revision]);

  useEffect(() => {
    if (!connected || !ready || !status) return;
    let active = true;
    void apiRef
      .current!.send("getTempoMap")
      .then((response) => {
        if (!active) return;
        if (typeof response.defaultBpm === "number") setBpm(response.defaultBpm);
        if (Array.isArray(response.points)) {
          setTempoPoints(response.points as Array<{ position: PlaybackPosition; bpm: number }>);
        }
      })
      .catch((cause: unknown) => {
        if (active) setError(cause instanceof Error ? cause.message : "テンポを取得できません");
      });
    return () => {
      active = false;
    };
  }, [
    connected,
    ready,
    status?.position?.beatOffset,
    status?.position?.measureId,
    status?.revision,
  ]);

  useEffect(() => {
    if (!connected || !ready) return;
    const timer = window.setInterval(() => {
      void refreshStatus().catch((cause: unknown) => {
        if (cause instanceof ScoreApiError && cause.code === "PlaybackUnavailable") {
          setStatus(null);
          setPlaybackNotice("再生エンジン未提供");
        } else if (!(
          cause instanceof ScoreApiError && ["Timeout", "ConnectionClosed"].includes(cause.code)
        )) {
          setReady(false);
          setStatus(null);
          setError("再生状態を確認できません。再接続後に状態を確認してください。");
          apiRef.current?.reconnect();
        }
      });
    }, 750);
    return () => window.clearInterval(timer);
  }, [connected, ready, refreshStatus]);

  useLayoutEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const resize = () => setCanvasWidth(canvas.clientWidth);
    resize();
    const observer = new ResizeObserver(resize);
    observer.observe(canvas);
    return () => observer.disconnect();
  }, []);

  useLayoutEffect(() => {
    if (!following || currentMeasureIndex < 0 || measures.length === 0 || canvasWidth === 0) return;
    const rows = rowsRef.current;
    const canvas = canvasRef.current;
    if (!rows || !canvas) return;
    const activeRowIndex = Math.floor(currentMeasureIndex / rowCapacity);
    const row = rows.querySelector<HTMLElement>(`[data-row-index="${activeRowIndex}"]`);
    const scroller = row?.querySelector<HTMLElement>(".row-scroll");
    const measureId = measures[currentMeasureIndex].id;
    const measure = rows.querySelector<HTMLElement>(`[data-measure-id="${CSS.escape(measureId)}"]`);
    if (!row || !scroller || !measure) return;
    const localIndex = currentMeasureIndex % rowCapacity;
    const width = measure.getBoundingClientRect().width || measureWidth;
    programmaticScroll.current = true;
    scroller.scrollLeft = Math.max(0, localIndex * width);
    const canvasRect = canvas.getBoundingClientRect();
    const rowRect = row.getBoundingClientRect();
    if (rowRect.top < canvasRect.top || rowRect.bottom > canvasRect.bottom) {
      canvas.scrollTop += rowRect.top - canvasRect.top - 10;
    }
    requestAnimationFrame(() => {
      programmaticScroll.current = false;
    });
  }, [canvasWidth, currentMeasureIndex, following, measureWidth, measures, rowCapacity, zoom]);

  const run = useCallback(
    async (action: () => Promise<unknown>) => {
      setBusy(true);
      setError("");
      try {
        await action();
        try {
          await refreshStatus();
        } catch {
          setReady(false);
          setStatus(null);
          setError(
            "操作は成功しましたが、その後の再生状態を確認できません。再接続後の状態を確認し、操作を繰り返さないでください。",
          );
          apiRef.current?.reconnect();
        }
      } catch (cause) {
        setError(cause instanceof Error ? cause.message : "操作に失敗しました");
      } finally {
        setBusy(false);
      }
    },
    [refreshStatus],
  );

  const startOrResume = useCallback(
    () =>
      run(async () => {
        const api = apiRef.current!;
        if (status?.state === "Paused") {
          await api.send("resumePlayback");
          return;
        }
        if (measures.length === 0) throw new Error("再生できる小節がありません");
        const position =
          status?.state === "WaitingForData" && status.position
            ? status.position
            : { measureId: measures[0].id, beatOffset: "0/1" };
        await api.send("startPlayback", { position });
      }),
    [measures, run, status],
  );

  const pause = useCallback(
    () =>
      run(async () => {
        await apiRef.current!.send("pausePlayback");
      }),
    [run],
  );

  const stop = useCallback(
    () =>
      run(async () => {
        await apiRef.current!.send("stopPlayback");
      }),
    [run],
  );

  const skip = useCallback(
    (direction: "previous" | "next", measureCount: number) =>
      run(async () => {
        await apiRef.current!.send("skipPlayback", { direction, measureCount });
      }),
    [run],
  );

  const seekToMemo = useCallback(
    (measure: Measure) =>
      run(async () => {
        await apiRef.current!.send("seekPlayback", {
          position: { measureId: measure.id, beatOffset: "0/1" },
        });
      }),
    [run],
  );

  const applyTempo = useCallback(() => {
    const value = Number(bpmInput);
    if (!Number.isFinite(value) || value <= 0) {
      setError("BPMは正の数値を入力してください");
      return;
    }
    void run(async () => {
      const api = apiRef.current!;
      let revision = status?.revision;
      if (revision === undefined) {
        const fresh = await api.send("getPlaybackStatus");
        if (!isPlaybackStatus(fresh)) throw new ScoreApiError("Invalid getPlaybackStatus response");
        setStatus(fresh);
        revision = fresh.revision;
      }
      try {
        await api.send("setPlaybackTempo", { bpm: value, expectedRevision: revision });
      } catch (cause) {
        if (!(cause instanceof ScoreApiError) || cause.code !== "RevisionConflict") throw cause;
        const fresh = await api.send("getPlaybackStatus");
        if (!isPlaybackStatus(fresh)) throw new ScoreApiError("Invalid getPlaybackStatus response");
        setStatus(fresh);
        await api.send("setPlaybackTempo", { bpm: value, expectedRevision: fresh.revision });
      }
      setBpm(value);
    });
  }, [bpmInput, refreshStatus, run, status?.revision]);

  const setZoomBy = useCallback((amount: number) => {
    setZoom((current) =>
      Math.max(MIN_ZOOM, Math.min(MAX_ZOOM, Math.round((current + amount) * 100) / 100)),
    );
  }, []);

  const returnToCurrentMeasure = () => {
    setFollowing(true);
    requestAnimationFrame(() => {
      const canvas = canvasRef.current;
      if (canvas) setCanvasWidth(canvas.clientWidth);
    });
  };

  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      const target = event.target as HTMLElement | null;
      const editing = target?.matches(
        "input, textarea, select, button, a, [role='button'], [contenteditable='true']",
      );
      if (editing || event.repeat || event.altKey || event.ctrlKey || event.metaKey) return;
      if (event.code === "Space") {
        event.preventDefault();
        if (!connected || !ready || busy || !status || status.lastError) return;
        if (status?.state === "Playing") void pause();
        else void startOrResume();
      } else if (event.key === "Escape" && (status?.state !== "Stopped" || status?.lastError)) {
        event.preventDefault();
        if (!connected || !ready || busy || !status) return;
        void stop();
      } else if (event.key === "+" || event.key === "=") {
        event.preventDefault();
        setZoomBy(0.05);
      } else if (event.key === "-") {
        event.preventDefault();
        setZoomBy(-0.05);
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [busy, connected, pause, ready, setZoomBy, startOrResume, status, stop]);

  const handleManualScroll = () => {
    if (!programmaticScroll.current) setFollowing(false);
  };

  const playEnabled =
    connected && ready && !busy && status !== null && !status.lastError && measures.length > 0;
  const controlsEnabled = connected && ready && !busy && status !== null;
  const navigationEnabled = controlsEnabled && !status?.lastError;

  return (
    <main className="app-shell">
      <header className="topbar">
        <div className="brand">
          <span className="brand-mark" aria-hidden="true">
            HS
          </span>
          <div>
            <p className="eyebrow">HUMMING STREAM</p>
            <h1>Score Player</h1>
          </div>
        </div>
        <div className="connection" role="status" aria-live="polite">
          <span
            className={`connection-dot ${connected ? "is-connected" : ""}`}
            aria-hidden="true"
          />
          {connected ? "API 接続中" : "API 未接続"}
        </div>
      </header>

      <section className="audio-controls" aria-label="音声接続">
        <button
          type="button"
          onClick={() => {
            void pcmRef.current?.start().catch(() => {});
          }}
          disabled={["connecting", "subscribed", "receiving", "recovering"].includes(
            pcmState.state,
          )}
        >
          音声を有効化
        </button>
        <button
          type="button"
          onClick={() => void pcmRef.current?.stop()}
          disabled={["stopped", "error"].includes(pcmState.state)}
        >
          音声を切断
        </button>
        <span role="status" aria-live="polite">
          音声:{" "}
          {
            {
              stopped: "切断中",
              connecting: "接続中",
              subscribed: "購読承認済み（データ待ち）",
              receiving: "PCM受信中",
              recovering: `復旧中 (${pcmState.attempt ?? 0}/${pcmState.maxAttempts ?? 3})`,
              error: `エラー: ${pcmState.message ?? "音声開始に失敗しました"}。音声を有効化して再試行してください`,
            }[pcmState.state]
          }
        </span>
        <small>PCM受信は譜面の再生や可聴音を保証しません。</small>
      </section>

      <section className="transport-summary" aria-label="再生状態">
        <div className="summary-item">
          <span className="summary-label">STATE</span>
          <strong>{stateLabel(status?.state ?? null, playbackNotice)}</strong>
        </div>
        <div className="summary-item">
          <span className="summary-label">MEASURE</span>
          <strong>{measureLabel(currentMeasureIndex, measures.length)}</strong>
        </div>
        <div className="summary-item">
          <span className="summary-label">TEMPO</span>
          <strong>{effectiveBpm === null ? "—" : `${effectiveBpm} BPM`}</strong>
        </div>
        <div className="summary-item">
          <span className="summary-label">MEASURES</span>
          <strong>{measures.length}</strong>
        </div>
      </section>

      <MemoTimeline measures={measures} playbackMemo={displayedMemo?.text} onSelect={seekToMemo}>
        <div className="score-column">
          <section className="score-context" aria-label="小節の詳細">
            <section className="context-panel measure-metadata" aria-label="現在小節の日時">
              <h2>現在小節</h2>
              {currentMeasure ? (
                <dl>
                  <div>
                    <dt>小節ID</dt>
                    <dd className="current-measure-id">{currentMeasure.id}</dd>
                  </div>
                  <div>
                    <dt>小節作成日時</dt>
                    <dd>
                      <time dateTime={currentMeasure.createdAt}>
                        {formatLocalDateTime(currentMeasure.createdAt)}
                      </time>
                    </dd>
                  </div>
                  <div>
                    <dt>小節更新日時</dt>
                    <dd>
                      <time dateTime={currentMeasure.updatedAt}>
                        {formatLocalDateTime(currentMeasure.updatedAt)}
                      </time>
                    </dd>
                  </div>
                </dl>
              ) : (
                <p>再生位置がありません</p>
              )}
            </section>
            {displayedMemo && (
              <section
                className="context-panel generation-memo"
                aria-label="最後に表示した生成メモ"
                aria-live="polite"
              >
                <header className="memo-header">
                  <h2>生成メモ</h2>
                  <dl className="memo-source">
                    <div>
                      <dt>メモ小節ID</dt>
                      <dd className="memo-source-id">{displayedMemo.sourceMeasureId}</dd>
                    </div>
                    <div>
                      <dt>小節作成日時</dt>
                      <dd>
                        <time dateTime={displayedMemo.createdAt}>
                          {formatLocalDateTime(displayedMemo.createdAt)}
                        </time>
                      </dd>
                    </div>
                    <div>
                      <dt>小節更新日時</dt>
                      <dd>
                        <time dateTime={displayedMemo.updatedAt}>
                          {formatLocalDateTime(displayedMemo.updatedAt)}
                        </time>
                      </dd>
                    </div>
                  </dl>
                </header>
                <p className="generation-memo-text">{displayedMemo.text}</p>
              </section>
            )}
          </section>

          <div className="score-stage">
            <section className="score-panel" aria-label="スコア">
              <div
                className="score-canvas"
                id="score-canvas"
                ref={canvasRef}
                aria-label="楽譜ビジュアライザ"
                onWheel={handleManualScroll}
                onTouchStart={() => setFollowing(false)}
                onScroll={handleManualScroll}
              >
                <div className="score-rows" ref={rowsRef}>
                  {measures.length === 0 && (
                    <div className="empty-score">
                      {connected ? "楽譜を読み込んでいます…" : "APIに接続して楽譜を読み込みます"}
                    </div>
                  )}
                  {Array.from({ length: rowCount }, (_, rowIndex) => {
                    const first = rowIndex * rowCapacity;
                    const last = Math.min(measures.length, first + rowCapacity);
                    return (
                      <div className="score-row" data-row-index={rowIndex} key={rowIndex}>
                        <div
                          className="row-scroll"
                          role="group"
                          aria-label={`譜面 ${rowIndex + 1}行目`}
                          tabIndex={0}
                          onWheel={handleManualScroll}
                          onScroll={handleManualScroll}
                        >
                          <div className="row-track">
                            {measures.slice(first, last).map((measure, localIndex) => {
                              const index = first + localIndex;
                              const beats = ratio(beatsPerMeasure(measure.timeSignature));
                              const segments = noteSegmentsByMeasure[index];
                              return (
                                <article
                                  className="measure"
                                  data-measure-id={measure.id}
                                  data-current={index === currentMeasureIndex}
                                  key={measure.id}
                                  style={
                                    {
                                      "--measure-width": `${measureWidth}px`,
                                    } as React.CSSProperties
                                  }
                                  aria-label={`小節 ${index + 1}, ${measure.timeSignature}`}
                                >
                                  <header className="measure-head">
                                    <strong>{String(index + 1).padStart(2, "0")}</strong>
                                    <span>{measure.timeSignature}</span>
                                  </header>
                                  <div className="measure-body">
                                    <div
                                      className="beat-grid"
                                      aria-hidden="true"
                                      style={{
                                        gridTemplateColumns: `repeat(${Math.max(1, Math.ceil(beats))}, 1fr)`,
                                      }}
                                    >
                                      {Array.from(
                                        { length: Math.max(1, Math.ceil(beats)) },
                                        (_, beat) => (
                                          <span key={beat} />
                                        ),
                                      )}
                                    </div>
                                    {segments.map((segment, noteIndex) => {
                                      const { note } = segment;
                                      const mark =
                                        note.kind === "chord"
                                          ? articulationMark(note.articulation ?? "")
                                          : "";
                                      const label = segment.continuesFromPrevious
                                        ? ""
                                        : note.kind === "chord"
                                          ? `${note.notation}${note.shape ? ` ${note.shape}` : ""}`
                                          : note.notation;
                                      const lane =
                                        note.kind === "singleNote" ? pitchLane(note.notation) : 50;
                                      return (
                                        <div
                                          className={`note ${note.kind === "singleNote" ? "single-note" : "chord-note"} ${segment.continuesFromPrevious ? "continues-in" : ""} ${segment.continuesToNext ? "continues-out" : ""}`}
                                          data-continues-from-previous={
                                            segment.continuesFromPrevious
                                          }
                                          data-continues-to-next={segment.continuesToNext}
                                          key={`${index}-${noteIndex}-${note.beatOffset}-${note.notation}`}
                                          style={{
                                            left: `${segment.left}%`,
                                            width: `${segment.width}%`,
                                            top: note.kind === "singleNote" ? `${lane}%` : "46%",
                                          }}
                                          aria-label={`${note.kind === "chord" ? "コード" : note.kind === "singleNote" ? "単音" : "Play Key"} ${note.notation}${note.shape ? ` ${note.shape}` : ""}${segment.continuesFromPrevious ? " 継続" : ""}`}
                                        >
                                          {!segment.continuesFromPrevious && mark && (
                                            <span className="note-mark" aria-hidden="true">
                                              {mark}
                                            </span>
                                          )}
                                          {label}
                                        </div>
                                      );
                                    })}
                                  </div>
                                </article>
                              );
                            })}
                          </div>
                        </div>
                        {rowIndex < rowCount - 1 && (
                          <svg
                            className="wrap-turn"
                            aria-hidden="true"
                            viewBox="0 0 1000 13"
                            preserveAspectRatio="none"
                            style={{
                              left: `${rowCapacity * measureWidth}px`,
                              width: `${Math.max(1, canvasWidth - rowCapacity * measureWidth)}px`,
                            }}
                          >
                            <defs>
                              <marker
                                id={`wrap-arrow-${rowIndex}`}
                                viewBox="0 0 8 8"
                                refX="7"
                                refY="4"
                                markerWidth="5"
                                markerHeight="5"
                                orient="auto"
                              >
                                <path d="M 0 0 L 8 4 L 0 8 z" fill="currentColor" />
                              </marker>
                            </defs>
                            <path
                              d="M 1000 0 C 1000 9 0 4 0 13"
                              markerEnd={`url(#wrap-arrow-${rowIndex})`}
                            />
                          </svg>
                        )}
                      </div>
                    );
                  })}
                </div>
                {waiting && (
                  <div className="waiting-note" role="status">
                    次の小節を待っています
                  </div>
                )}
              </div>
              <div className="score-footer">
                <span>小節順 · 右から左へ再生</span>
                <div className="zoom-controls" role="group" aria-label="譜面の拡大縮小">
                  <button
                    type="button"
                    aria-label="譜面を縮小"
                    onClick={() => setZoomBy(-0.05)}
                    disabled={zoom <= MIN_ZOOM}
                  >
                    −
                  </button>
                  <span className="zoom-readout" aria-live="polite">
                    {Math.round(zoom * 100)}%
                  </span>
                  <button
                    type="button"
                    aria-label="譜面を拡大"
                    onClick={() => setZoomBy(0.05)}
                    disabled={zoom >= MAX_ZOOM}
                  >
                    ＋
                  </button>
                  <button
                    type="button"
                    className="follow-button"
                    aria-label="現在小節へ戻る"
                    aria-pressed={following}
                    onClick={returnToCurrentMeasure}
                  >
                    {following ? "追従中" : "現在小節へ戻る"}
                  </button>
                </div>
              </div>
            </section>

            <section className="player-dock" aria-label="再生操作">
              <div className="skip-cluster">
                <div className="skip-group" role="group" aria-label="前の小節へ">
                  {[8, 4, 1].map((count) => (
                    <button
                      type="button"
                      aria-label={`${count}小節戻る`}
                      disabled={!navigationEnabled}
                      key={`previous-${count}`}
                      onClick={() => skip("previous", count)}
                    >
                      −{count}
                    </button>
                  ))}
                </div>
                <div className="transport-buttons" role="group" aria-label="再生操作">
                  <button
                    type="button"
                    className="play-button"
                    aria-label="再生"
                    title="再生 (Space)"
                    disabled={!playEnabled || status?.state === "Playing"}
                    onClick={() => void startOrResume()}
                  >
                    ▶
                  </button>
                  <button
                    type="button"
                    aria-label="一時停止"
                    title="一時停止"
                    disabled={!controlsEnabled || status?.state !== "Playing"}
                    onClick={() => void pause()}
                  >
                    Ⅱ
                  </button>
                  <button
                    type="button"
                    aria-label="停止"
                    title="停止 (Esc)"
                    disabled={
                      !controlsEnabled || (status?.state === "Stopped" && !status.lastError)
                    }
                    onClick={() => void stop()}
                  >
                    ■
                  </button>
                </div>
                <div className="skip-group" role="group" aria-label="次の小節へ">
                  {[1, 4, 8].map((count) => (
                    <button
                      type="button"
                      aria-label={`${count}小節進む`}
                      disabled={!navigationEnabled}
                      key={`next-${count}`}
                      onClick={() => skip("next", count)}
                    >
                      +{count}
                    </button>
                  ))}
                </div>
              </div>

              <form
                className="tempo-control"
                onSubmit={(event) => {
                  event.preventDefault();
                  applyTempo();
                }}
              >
                <label htmlFor="bpm-input">BPM</label>
                <input
                  id="bpm-input"
                  aria-label="テンポ BPM"
                  type="number"
                  min="0"
                  step="any"
                  inputMode="decimal"
                  value={bpmInput}
                  disabled={!controlsEnabled}
                  aria-invalid={Boolean(error && error.includes("BPM"))}
                  onChange={(event) => setBpmInput(event.target.value)}
                />
                <button type="submit" aria-label="テンポを適用" disabled={!controlsEnabled}>
                  適用
                </button>
              </form>

              <div className="dock-meta">
                <strong className="dock-state">
                  {`再生状態: ${stateLabel(status?.state ?? null, playbackNotice)}`}
                </strong>
                <span className="keyboard-hint">
                  Space 再生 / 一時停止 · Esc 停止 · + / − ズーム
                </span>
                {status && <span className="revision">revision {status.revision}</span>}
              </div>
            </section>
          </div>
        </div>
      </MemoTimeline>
      <p className="live-error" role="alert" aria-live="assertive">
        {error}
        {status?.lastError && (
          <span>
            {` ${status.lastError.code}: ${status.lastError.message} `}
            {status.lastError.position &&
              `失敗位置 ${errorPositionLabel(status.lastError.position)} `}
            {status.lastError.revision !== null && `失敗時 revision ${status.lastError.revision} `}
            {status.lastError.details.map((detail, index) => (
              <span key={index}>
                {`${detail.measureId}${detail.noteIndex === undefined ? "" : ` #${detail.noteIndex}`}: ${detail.reason} `}
              </span>
            ))}
            停止で確認し、原因を修正してください。
          </span>
        )}
      </p>
    </main>
  );
}

export default App;
