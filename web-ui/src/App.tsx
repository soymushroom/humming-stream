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
  beatsPerMeasure,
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

function errorPositionLabel(position: PlaybackPosition): string {
  return `${position.measureId} · ${position.beatOffset}`;
}

function App() {
  const toast = useToast();
  const apiRef = useRef<ScoreApi | null>(null);
  const pcmRef = useRef<PcmClient | null>(null);
  const [pcmState, setPcmState] = useState<PcmState>({ state: "stopped" });
  const canvasRef = useRef<HTMLDivElement>(null);
  const rowsRef = useRef<HTMLDivElement>(null);
  const [connected, setConnected] = useState(false);
  const [ready, setReady] = useState(false);
  const [measures, setMeasures] = useState<Measure[]>([]);
  const [scoreRevision, setScoreRevision] = useState<number | null>(null);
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
  const noteSegmentsByMeasure = useMemo(() => noteSegments(measures), [measures]);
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
          (playback && playback.revision !== tempo.revision)
        ) {
          continue;
        }
        if (!active) return;
        setMeasures(score);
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
    if (status?.state !== "Playing" || currentMeasureIndex < 0) return;
    const canvas = canvasRef.current;
    const previous = rowsRef.current?.querySelector<HTMLElement>(
      `[data-measure-id="${CSS.escape(measures[Math.max(0, currentMeasureIndex - 1)].id)}"]`,
    );
    if (canvas && previous) canvas.scrollLeft = previous.offsetLeft;
  }, [currentMeasureIndex, measures, status?.state]);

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
      <MemoTimeline measures={measures} playbackMemo={displayedMemo?.text} onSelect={seekToMemo}>
        <div className="score-stage flex h-full min-h-0 min-w-0 flex-col">
          <section className="score-panel flex min-h-0 min-w-0 flex-1 flex-col" aria-label="スコア">
            <div
              className="score-canvas row-scroll min-h-0 flex-1 overflow-auto"
              id="score-canvas"
              ref={canvasRef}
              aria-label="楽譜ビジュアライザ"
            >
              <div className="score-rows relative w-max min-w-full p-3" ref={rowsRef}>
                <div className="score-row row-track flex w-max" role="group" aria-label="譜面">
                  {measures.map((measure, index) => {
                    const beats = ratio(beatsPerMeasure(measure.timeSignature));
                    const segments = noteSegmentsByMeasure[index];
                    return (
                      <article
                        className={`measure relative h-[220px] w-[228px] shrink-0 border-x border-border ${index === currentMeasureIndex ? "bg-card" : ""}`}
                        data-measure-id={measure.id}
                        data-current={index === currentMeasureIndex}
                        key={measure.id}
                        aria-label={`小節 ${index + 1}, ${measure.timeSignature}`}
                      >
                        <header className="measure-head flex h-[29px] items-center justify-between px-2 text-xs text-secondary">
                          <strong>{String(index + 1).padStart(2, "0")}</strong>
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
