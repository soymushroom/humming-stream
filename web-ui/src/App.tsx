import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { ScoreApi, ScoreApiError, isPlaybackStatus } from "./api";
import { PcmClient, type PcmState } from "../../web-audio/src/pcm-client.js";
import workletUrl from "../../web-audio/src/pcm-worklet.js?worker&url";
import { MemoTimeline } from "./MemoTimeline";
import { Icon } from "@astryxdesign/core/Icon";
import { useToast } from "@astryxdesign/core/Toast";
import {
  Play,
  Pause,
  Square,
  Volume2,
  VolumeX,
  ChevronsLeft,
  ChevronsRight,
  SkipBack,
  SkipForward,
} from "lucide-react";
import {
  articulationMark,
  advanceContinuations,
  beatsPerMeasure,
  noteSegments,
  pitchLane,
  ratio,
  type Measure,
  type MeasureNote,
  type MeasureSummary,
  type PlaybackPosition,
  type PlaybackState,
  type PlaybackStatus,
} from "./model";

declare global {
  interface Window {
    __SCORE_WS_URL__?: string;
  }
}

function errorPositionLabel(position: PlaybackPosition): string {
  return `${position.measureId} · ${position.beatOffset}`;
}

const MEASURE_WIDTH = 228;

function App() {
  const toast = useToast();
  const apiRef = useRef<ScoreApi | null>(null);
  const pcmRef = useRef<PcmClient | null>(null);
  const [pcmState, setPcmState] = useState<PcmState>({ state: "stopped" });
  const canvasRef = useRef<HTMLDivElement>(null);
  const [connected, setConnected] = useState(false);
  const [ready, setReady] = useState(false);
  const [measures, setMeasures] = useState<Measure[]>([]);
  const [memoSummaries, setMemoSummaries] = useState<MeasureSummary[]>([]);
  const [continuations, setContinuations] = useState<{ id: string; notes: MeasureNote[] } | null>(
    null,
  );
  const measuresRef = useRef<Measure[]>([]);
  measuresRef.current = measures;
  const [totalCount, setTotalCount] = useState(0);
  const [viewport, setViewport] = useState({ left: 0, width: 360 });
  const [scoreRevision, setScoreRevision] = useState<number | null>(null);
  const boundaryRef = useRef<{
    revision: number;
    measures: Measure[];
    notes: MeasureNote[];
  } | null>(null);
  if (
    boundaryRef.current?.revision === scoreRevision &&
    boundaryRef.current?.measures[0]?.id === measures[0]?.id
  ) {
    boundaryRef.current.measures = measures;
  }
  const [status, setStatus] = useState<PlaybackStatus | null>(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const playbackUnavailableRef = useRef(false);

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
  const noteSegmentsByMeasure = useMemo(
    () =>
      noteSegments(
        measures,
        continuations && continuations.id === measures[0]?.id ? continuations.notes : [],
      ),
    [measures, continuations],
  );
  useEffect(() => {
    if (error) {
      toast({ type: "error", body: error, isAutoHide: true, autoHideDuration: 4000 });
      setError("");
    }
  }, [error, toast]);

  const playbackError = status?.lastError;
  useEffect(() => {
    if (!playbackError) return;
    const position = playbackError.position
      ? ` 失敗位置 ${errorPositionLabel(playbackError.position)}`
      : "";
    const details = playbackError.details
      .map(
        (detail) =>
          `${detail.measureId}${detail.noteIndex === undefined ? "" : ` #${detail.noteIndex}`}: ${detail.reason}`,
      )
      .join(" ");
    toast({
      type: "error",
      body: `${playbackError.code}: ${playbackError.message}${position} ${details} 停止で確認し、原因を修正してください。`,
      isAutoHide: true,
      autoHideDuration: 4000,
    });
  }, [playbackError, toast]);
  useEffect(() => {
    if (pcmState.state === "error") setError(pcmState.message ?? "音声開始に失敗しました");
  }, [pcmState]);

  useEffect(() => {
    if (!connected || !ready) return;

    if (!currentMeasure) return;
    if (
      status?.state === "Stopped" &&
      lastPlaybackStateRef.current !== null &&
      lastPlaybackStateRef.current !== "Stopped"
    ) {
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

  const refreshStatus = useCallback(async () => {
    const api = apiRef.current;
    if (!api) return;
    const response = await api.send("getPlaybackStatus");
    if (!isPlaybackStatus(response)) throw new ScoreApiError("Invalid getPlaybackStatus response");
    playbackUnavailableRef.current = false;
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
    let outageNotified = false;
    const api = new ScoreApi(url, () => {
      if (!outageNotified) {
        outageNotified = true;
        setError("接続が切断されたか、接続できません。再接続後に状態を確認してください。");
      }
    });
    apiRef.current = api;
    const unsubscribe = api.subscribe((value) => {
      if (value) outageNotified = false;
      setConnected(value);
    });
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
      setMemoSummaries([]);
      setDisplayedMemo(null);
      lastPlaybackMeasureIdRef.current = null;
      lastPlaybackStateRef.current = null;
      setTotalCount(0);
      setScoreRevision(null);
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
        let score;
        try {
          const width = canvasRef.current?.clientWidth ?? 360;
          score = await api.listMeasureRange(
            { fromOrdinal: 1 },
            Math.min(1000, 3 * (Math.ceil(width / MEASURE_WIDTH) + 1)),
          );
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
          if (active && !playbackUnavailableRef.current) {
            playbackUnavailableRef.current = true;
            setError(cause.message);
          }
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
          score.revision !== tempo.revision ||
          (playback && playback.revision !== tempo.revision)
        ) {
          continue;
        }
        if (!active) return;
        setMeasures(score.measures);
        setTotalCount(score.totalCount);
        setScoreRevision(tempo.revision as number);
        setStatus(playback);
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
    const first = measuresRef.current[0];
    if (!connected || !ready || scoreRevision === null || !first) {
      boundaryRef.current = null;
      setContinuations(null);
      return;
    }
    if (first.ordinal === 1) {
      boundaryRef.current = { revision: scoreRevision, measures: measuresRef.current, notes: [] };
      setContinuations(null);
      return;
    }
    const previous = boundaryRef.current;
    const previousFirst = previous?.measures[0]?.ordinal;
    const previousLast = previous?.measures.at(-1)?.ordinal;
    if (
      previous &&
      previous.revision === scoreRevision &&
      first.ordinal !== undefined &&
      previousFirst !== undefined &&
      previousLast !== undefined &&
      first.ordinal > previousFirst &&
      first.ordinal <= previousLast + 1
    ) {
      const notes = advanceContinuations(previous.measures, previous.notes, first.ordinal);
      boundaryRef.current = { revision: scoreRevision, measures: measuresRef.current, notes };
      setContinuations({ id: first.id, notes });
      return;
    }
    let active = true;
    setContinuations(null);
    void apiRef
      .current!.getScoreContinuations(first, scoreRevision)
      .then((notes) => {
        if (active) {
          boundaryRef.current = { revision: scoreRevision, measures: measuresRef.current, notes };
          setContinuations({ id: first.id, notes });
        }
      })
      .catch((cause: unknown) => {
        if (!active) return;
        if (cause instanceof ScoreApiError && cause.code === "RevisionConflict")
          setScoreRevision(null);
        else setError(cause instanceof Error ? cause.message : "継続音を取得できません");
      });
    return () => {
      active = false;
    };
  }, [connected, ready, scoreRevision, measures[0]?.id]);

  useEffect(() => {
    if (!connected || !ready || scoreRevision === null) return;
    let active = true;
    void apiRef
      .current!.listMemoSummaries(scoreRevision)
      .then((summaries) => {
        if (active) setMemoSummaries(summaries);
      })
      .catch((cause: unknown) => {
        if (!active) return;
        if (cause instanceof ScoreApiError && cause.code === "RevisionConflict")
          setScoreRevision(null);
        else setError(cause instanceof Error ? cause.message : "メモを取得できません");
      });
    return () => {
      active = false;
    };
  }, [connected, ready, scoreRevision]);

  useEffect(() => {
    if (!connected || !ready) return;
    const timer = window.setInterval(() => {
      void refreshStatus().catch((cause: unknown) => {
        if (cause instanceof ScoreApiError && cause.code === "PlaybackUnavailable") {
          setStatus(null);
          if (!playbackUnavailableRef.current) {
            playbackUnavailableRef.current = true;
            setError(cause.message);
          }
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
    const update = () => setViewport({ left: canvas.scrollLeft, width: canvas.clientWidth });
    update();
    const observer = new ResizeObserver(update);
    observer.observe(canvas);
    return () => observer.disconnect();
  }, []);

  useEffect(() => {
    if (!connected || !ready || scoreRevision === null || totalCount === 0) return;
    const api = apiRef.current!;
    const count = Math.max(1, Math.ceil(viewport.width / MEASURE_WIDTH) + 1);
    const visible = Math.min(
      totalCount,
      Math.floor(Math.max(0, viewport.left - 12) / MEASURE_WIDTH) + 1,
    );
    const first = Math.max(1, visible - count);
    const last = Math.min(totalCount, visible + 2 * count - 1);
    let active = true;
    void (async () => {
      let existing = measuresRef.current;
      const currentFirst = existing[0]?.ordinal ?? 0;
      const currentLast = existing.at(-1)?.ordinal ?? 0;
      if (first > currentLast || last < currentFirst || !existing.length) {
        const page = await api.listMeasureRange({ fromOrdinal: first }, last - first + 1);
        if (page.revision !== scoreRevision)
          throw new ScoreApiError("Score changed", "RevisionConflict");
        existing = page.measures;
      } else {
        if (first < currentFirst) {
          const page = await api.listMeasureRange(
            { beforeOrderKey: existing[0].orderKey },
            currentFirst - first,
          );
          if (page.revision !== scoreRevision)
            throw new ScoreApiError("Score changed", "RevisionConflict");
          existing = [...page.measures, ...existing];
        }
        if (last > currentLast) {
          const page = await api.listMeasureRange(
            { afterOrderKey: existing.at(-1)!.orderKey },
            last - currentLast,
          );
          if (page.revision !== scoreRevision)
            throw new ScoreApiError("Score changed", "RevisionConflict");
          existing = [...existing, ...page.measures];
        }
        existing = existing.filter(
          (measure) => measure.ordinal! >= first && measure.ordinal! <= last,
        );
      }
      if (active) setMeasures(existing);
    })().catch((cause: unknown) => {
      if (!active) return;
      if (cause instanceof ScoreApiError && cause.code === "RevisionConflict") {
        setScoreRevision(null);
      } else {
        setError(cause instanceof Error ? cause.message : "楽譜を取得できません");
      }
    });
    return () => {
      active = false;
    };
  }, [connected, ready, scoreRevision, totalCount, viewport.left, viewport.width]);

  useEffect(() => {
    if (
      !connected ||
      !ready ||
      status?.state !== "Playing" ||
      !status.position ||
      scoreRevision === null
    )
      return;
    const api = apiRef.current!;
    const id = status.position.measureId;
    let active = true;
    void (async () => {
      let ordinal = measuresRef.current.find((measure) => measure.id === id)?.ordinal;
      if (ordinal === undefined) {
        const measure = await api.getMeasure(id);
        const before = await api.listMeasureRange({ beforeOrderKey: measure.orderKey }, 1);
        if (before.revision !== scoreRevision)
          throw new ScoreApiError("Score changed", "RevisionConflict");
        ordinal = (before.measures.at(-1)?.ordinal ?? 0) + 1;
      }
      if (!active || !canvasRef.current) return;
      const canvas = canvasRef.current;
      canvas.scrollLeft = Math.max(0, (ordinal - 2) * MEASURE_WIDTH + (ordinal > 1 ? 12 : 0));
      setViewport({ left: canvas.scrollLeft, width: canvas.clientWidth });
    })().catch((cause: unknown) => {
      if (!active) return;
      if (cause instanceof ScoreApiError && cause.code === "RevisionConflict")
        setScoreRevision(null);
      else setError(cause instanceof Error ? cause.message : "再生位置を取得できません");
    });
    return () => {
      active = false;
    };
  }, [connected, ready, scoreRevision, status?.state, status?.position?.measureId]);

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
        let position = status?.state === "WaitingForData" ? status.position : null;
        if (!position) {
          let first = measures.find((measure) => measure.ordinal === 1);
          if (!first) {
            const page = await api.listMeasureRange({ fromOrdinal: 1 }, 1);
            if (page.revision !== scoreRevision) {
              const latest = await api.send("getPlaybackStatus");
              if (!isPlaybackStatus(latest) || latest.revision !== page.revision)
                throw new ScoreApiError("Score changed", "RevisionConflict");
              setStatus(latest);
            }
            first = page.measures[0];
          }
          if (!first) throw new Error("再生できる小節がありません");
          position = { measureId: first.id, beatOffset: "0/1" };
        }
        await api.send("startPlayback", { position });
      }),
    [measures, run, scoreRevision, status],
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
    (measure: MeasureSummary) =>
      run(async () => {
        await apiRef.current!.send("seekPlayback", {
          position: { measureId: measure.id, beatOffset: "0/1" },
        });
      }),
    [run],
  );

  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      const target = event.target as HTMLElement | null;
      const editing = target?.matches(
        "input, textarea, select, button, a, [role='button'], [contenteditable='true']",
      );
      if (
        event.defaultPrevented ||
        editing ||
        event.repeat ||
        event.altKey ||
        event.ctrlKey ||
        event.metaKey
      )
        return;
      if (event.code === "Space") {
        event.preventDefault();
        if (!connected || !ready || busy || !status || status.lastError) return;
        if (status?.state === "Playing") void pause();
        else void startOrResume();
      } else if (event.key === "Escape" && (status?.state !== "Stopped" || status?.lastError)) {
        event.preventDefault();
        if (!connected || !ready || busy || !status) return;
        void stop();
      } else if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
        event.preventDefault();
        if (!connected || !ready || busy || !status || status.lastError) return;
        void skip(event.key === "ArrowLeft" ? "previous" : "next", event.shiftKey ? 4 : 1);
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [busy, connected, pause, ready, skip, startOrResume, status, stop]);

  const playEnabled =
    connected && ready && !busy && status !== null && !status.lastError && measures.length > 0;
  const controlsEnabled = connected && ready && !busy && status !== null;
  const navigationEnabled = controlsEnabled && !status?.lastError;

  return (
    <main className="h-dvh bg-body text-primary">
      <MemoTimeline measures={memoSummaries} playbackMemo={displayedMemo} onSelect={seekToMemo}>
        <div className="score-stage flex h-full min-h-0 min-w-0 flex-col">
          <section className="score-panel flex min-h-0 min-w-0 flex-1 flex-col" aria-label="スコア">
            <div
              className="score-canvas row-scroll min-h-0 flex-1 overflow-auto"
              id="score-canvas"
              ref={canvasRef}
              aria-label="楽譜ビジュアライザ"
              onScroll={(event) => {
                const canvas = event.currentTarget;
                setViewport({ left: canvas.scrollLeft, width: canvas.clientWidth });
              }}
            >
              <div className="score-rows relative w-max min-w-full p-3">
                <div className="score-row row-track flex w-max" role="group" aria-label="譜面">
                  <div
                    className="shrink-0"
                    aria-hidden="true"
                    style={{ width: `${((measures[0]?.ordinal ?? 1) - 1) * MEASURE_WIDTH}px` }}
                  />
                  {measures.map((measure, index) => {
                    const beats = ratio(beatsPerMeasure(measure.timeSignature));
                    const segments = noteSegmentsByMeasure[index];
                    return (
                      <article
                        className={`measure relative h-[220px] w-[228px] shrink-0 border-x border-border ${index === currentMeasureIndex ? "bg-card" : ""}`}
                        data-measure-id={measure.id}
                        data-ordinal={measure.ordinal}
                        data-current={index === currentMeasureIndex}
                        key={measure.id}
                        aria-label={`小節 ${measure.ordinal}, ${measure.timeSignature}`}
                      >
                        <header className="measure-head flex h-[29px] items-center justify-between px-2 text-xs text-secondary">
                          <strong>
                            {String(measure.ordinal).padStart(2, "0")}
                            {index === currentMeasureIndex ? ` · ${measure.id.slice(-12)}` : ""}
                          </strong>
                          <span>{measure.timeSignature}</span>
                        </header>
                        <div className="measure-body relative h-[191px] overflow-hidden">
                          {[23, 33, 43, 53, 63].map((position) => (
                            <span
                              aria-hidden="true"
                              className="pointer-events-none absolute inset-x-0 border-t border-border"
                              key={position}
                              style={{ top: `${position}%` }}
                            />
                          ))}
                          <div
                            className="beat-grid pointer-events-none absolute inset-0 grid"
                            aria-hidden="true"
                            style={{
                              gridTemplateColumns: `repeat(${Math.max(1, Math.ceil(beats))}, 1fr)`,
                            }}
                          >
                            {Array.from({ length: Math.max(1, Math.ceil(beats)) }, (_, beat) => (
                              <span className="border-l border-dashed border-border" key={beat} />
                            ))}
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
                            const lane = note.kind === "singleNote" ? pitchLane(note.notation) : 50;
                            return (
                              <div
                                className={`note absolute z-10 flex h-5 min-w-[5px] items-center overflow-hidden border px-1 text-[10px] whitespace-nowrap ${note.kind === "singleNote" ? "single-note border-blue-ring bg-blue-subtle text-primary" : "chord-note border-border-strong bg-accent-bg text-on-accent"} ${segment.continuesFromPrevious ? "continues-in border-l-0" : ""} ${segment.continuesToNext ? "continues-out border-r-0" : ""}`}
                                data-continues-from-previous={segment.continuesFromPrevious}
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
                  <div
                    className="shrink-0"
                    aria-hidden="true"
                    style={{
                      width: `${Math.max(0, totalCount - (measures.at(-1)?.ordinal ?? 0)) * MEASURE_WIDTH}px`,
                    }}
                  />
                </div>
              </div>
            </div>
          </section>

          <section
            className="player-dock sticky bottom-0 flex min-h-14 shrink-0 items-center justify-center gap-1 border-t border-border bg-body px-1"
            aria-label="再生操作"
          >
            <div className="skip-group flex" role="group" aria-label="前の小節へ">
              {[8, 4, 1].map((count) => (
                <button
                  type="button"
                  className="flex min-h-10 items-center gap-0.5 px-1 hover:bg-card disabled:opacity-40"
                  aria-label={`${count}小節戻る`}
                  disabled={!navigationEnabled}
                  key={`previous-${count}`}
                  onClick={() => skip("previous", count)}
                >
                  <Icon icon={count === 1 ? SkipBack : ChevronsLeft} size="sm" />
                  {count !== 1 && <span className="text-xs">{count}</span>}
                </button>
              ))}
            </div>
            <div className="transport-buttons flex" role="group" aria-label="再生操作">
              <button
                type="button"
                className="flex min-h-10 items-center px-1 hover:bg-card disabled:opacity-40"
                aria-label="再生"
                disabled={!playEnabled || status?.state === "Playing"}
                onClick={() => void startOrResume()}
              >
                <Icon icon={Play} size="sm" />
              </button>
              <button
                type="button"
                className="flex min-h-10 items-center px-1 hover:bg-card disabled:opacity-40"
                aria-label="一時停止"
                title="一時停止"
                disabled={!controlsEnabled || status?.state !== "Playing"}
                onClick={() => void pause()}
              >
                <Icon icon={Pause} size="sm" />
              </button>
              <button
                type="button"
                className="flex min-h-10 items-center px-1 hover:bg-card disabled:opacity-40"
                aria-label="停止"
                disabled={!controlsEnabled || (status?.state === "Stopped" && !status.lastError)}
                onClick={() => void stop()}
              >
                <Icon icon={Square} size="sm" />
              </button>
            </div>
            <div className="skip-group flex" role="group" aria-label="次の小節へ">
              {[1, 4, 8].map((count) => (
                <button
                  type="button"
                  className="flex min-h-10 items-center gap-0.5 px-1 hover:bg-card disabled:opacity-40"
                  aria-label={`${count}小節進む`}
                  disabled={!navigationEnabled}
                  key={`next-${count}`}
                  onClick={() => skip("next", count)}
                >
                  <Icon icon={count === 1 ? SkipForward : ChevronsRight} size="sm" />
                  {count !== 1 && <span className="text-xs">{count}</span>}
                </button>
              ))}
            </div>
            <button
              type="button"
              className="flex min-h-10 items-center px-1 hover:bg-card"
              aria-label={
                ["stopped", "error"].includes(pcmState.state) ? "音声を有効化" : "音声を切断"
              }
              onClick={() => {
                if (["stopped", "error"].includes(pcmState.state))
                  void pcmRef.current?.start().catch(() => {});
                else void pcmRef.current?.stop();
              }}
            >
              <Icon
                icon={["stopped", "error"].includes(pcmState.state) ? VolumeX : Volume2}
                size="sm"
              />
            </button>
          </section>
        </div>
      </MemoTimeline>
    </main>
  );
}

export default App;
