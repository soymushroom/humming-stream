import {
  useCallback,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
  type KeyboardEvent,
  type PointerEvent,
  type ReactNode,
} from "react";
import { Calendar, type ISODateString } from "@astryxdesign/core/Calendar";
import { Badge } from "@astryxdesign/core/Badge";
import { Icon } from "@astryxdesign/core/Icon";
import { Markdown } from "@astryxdesign/core/Markdown";
import { Hash, Pencil, Plus, Tag } from "lucide-react";
import type { MeasureSummary, PlaybackState } from "./model";
import type { MemoWindow, MemoWindowAnchor } from "./api";

type ResizeDrag = {
  startX: number;
  readerWidth: number;
};

const SCORE_MIN_WIDTH = 360;
const TIMELINE_WIDTH = 300;
const READER_MIN_WIDTH = 320;
const RESIZER_WIDTH = 8;
const MEMO_HEIGHT = 144;

function localDate(date: Date): ISODateString {
  const pad = (number: number) => String(number).padStart(2, "0");
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())}` as ISODateString;
}

function localTimestamp(value: string): string {
  const date = new Date(value);
  const pad = (number: number) => String(number).padStart(2, "0");
  return `${date.getFullYear()}/${pad(date.getMonth() + 1)}/${pad(date.getDate())} ${pad(date.getHours())}:${pad(date.getMinutes())}`;
}

function MeasureId({ measure }: { measure: MeasureSummary }) {
  return (
    <Badge
      role="group"
      aria-label={`小節ID ${measure.id.slice(-12)}`}
      icon={<Icon icon={Tag} size="sm" />}
      label={measure.id.slice(-12)}
    />
  );
}

function MeasureDates({ measure }: { measure: MeasureSummary }) {
  return (
    <>
      <Badge
        role="group"
        aria-label={`作成日時 ${localTimestamp(measure.createdAt)}`}
        icon={<Icon icon={Plus} size="sm" />}
        label={<time dateTime={measure.createdAt}>{localTimestamp(measure.createdAt)}</time>}
      />
      <Badge
        role="group"
        aria-label={`更新日時 ${localTimestamp(measure.updatedAt)}`}
        icon={<Icon icon={Pencil} size="sm" />}
        label={<time dateTime={measure.updatedAt}>{localTimestamp(measure.updatedAt)}</time>}
      />
    </>
  );
}

function MeasureMetadata({ measure }: { measure: MeasureSummary }) {
  return (
    <>
      <MeasureId measure={measure} />
      <MeasureDates measure={measure} />
    </>
  );
}

export function MemoTimeline({
  revision,
  loadWindow,
  onLoadError,
  playbackMeasureId,
  playbackState,
  children,
  onSelect,
}: {
  revision: number | null;
  loadWindow: (anchor: MemoWindowAnchor, limit: number, revision: number) => Promise<MemoWindow>;
  onLoadError: (cause: unknown) => void;
  playbackMeasureId: string | null;
  playbackState: PlaybackState | null;
  children: ReactNode;
  onSelect?: (measure: MeasureSummary) => void;
}) {
  const [day, setDay] = useState(() => localDate(new Date()));
  const [focusDate, setFocusDate] = useState(day);
  const [selectedId, setSelectedId] = useState<string | null>(null);
  const [selectedMemo, setSelectedMemo] = useState<MeasureSummary | null>(null);
  const [windowPage, setWindowPage] = useState<MemoWindow | null>(null);
  const [listViewport, setListViewport] = useState({ top: 0, height: 104 });
  const [pendingScroll, setPendingScroll] = useState<number | null>(null);
  const [readerWidth, setReaderWidth] = useState(500);
  const [workspaceWidth, setWorkspaceWidth] = useState(0);
  const workspaceRef = useRef<HTMLDivElement>(null);
  const resizeDrag = useRef<ResizeDrag | null>(null);
  const listRef = useRef<HTMLDivElement>(null);
  const requestId = useRef(0);
  const pendingNavigation = useRef<number | null>(null);
  const windowRequestActive = useRef(false);
  const queuedWindowRequest = useRef<(() => Promise<void>) | null>(null);
  const selectedIdRef = useRef(selectedId);
  selectedIdRef.current = selectedId;
  const validatedRevision = useRef<number | null>(null);
  const lastPlaybackMeasureId = useRef<string | null>(null);
  const lastPlaybackState = useRef<PlaybackState | null>(null);
  const lastMemoRevision = useRef<number | null>(null);
  const memos = windowPage?.measures ?? [];
  const selected = memos.find((measure) => measure.id === selectedId);
  const readerMemo = selected ?? (selectedMemo?.id === selectedId ? selectedMemo : null);
  const requestWindow = useCallback(
    (anchor: MemoWindowAnchor, jump = false, requestedLimit?: number) => {
      if (revision === null) return;
      if (!jump && pendingNavigation.current !== null) return;
      const request = ++requestId.current;
      if (jump) pendingNavigation.current = request;
      const height = listRef.current?.clientHeight ?? MEMO_HEIGHT;
      const limit = Math.min(1000, requestedLimit ?? 3 * (Math.ceil(height / MEMO_HEIGHT) + 1));
      const read = async () => {
        try {
          const page = await loadWindow(anchor, limit, revision);
          if (request !== requestId.current) return;
          if (jump && page.anchorIndex !== null) setPendingScroll(page.anchorIndex);
          else if (jump) pendingNavigation.current = null;
          if (page.totalCount === 0) {
            setSelectedId(null);
            setSelectedMemo(null);
          }
          setWindowPage(page);
        } catch (cause: unknown) {
          if (request === requestId.current) {
            pendingNavigation.current = null;
            onLoadError(cause);
          }
        }
      };
      if (windowRequestActive.current) {
        queuedWindowRequest.current = read;
        return;
      }
      windowRequestActive.current = true;
      void (async () => {
        let next: (() => Promise<void>) | null = read;
        while (next) {
          await next();
          next = queuedWindowRequest.current;
          queuedWindowRequest.current = null;
        }
        windowRequestActive.current = false;
      })();
    },
    [loadWindow, onLoadError, revision],
  );
  useEffect(() => {
    setWindowPage(null);
    if (revision !== null) requestWindow({ fromIndex: 1 });
    return () => {
      requestId.current++;
      pendingNavigation.current = null;
      queuedWindowRequest.current = null;
    };
  }, [revision, requestWindow]);
  useEffect(() => {
    if (revision === null) {
      lastPlaybackMeasureId.current = null;
      lastPlaybackState.current = null;
      lastMemoRevision.current = null;
      return;
    }
    if (!playbackMeasureId || !playbackState) return;
    if (
      playbackState === "Stopped" &&
      lastPlaybackState.current !== null &&
      lastPlaybackState.current !== "Stopped"
    ) {
      lastPlaybackMeasureId.current = playbackMeasureId;
      lastPlaybackState.current = playbackState;
      return;
    }
    lastPlaybackState.current = playbackState;
    if (
      lastPlaybackMeasureId.current === playbackMeasureId &&
      lastMemoRevision.current === revision
    )
      return;
    let active = true;
    void loadWindow({ aroundMeasureId: playbackMeasureId }, 1, revision)
      .then((page) => {
        if (!active) return;
        lastPlaybackMeasureId.current = playbackMeasureId;
        lastMemoRevision.current = revision;
        const measure = page.anchorIndex === null ? null : page.measures[0];
        if (!measure?.memo) return;
        setSelectedId(measure.id);
        setSelectedMemo(measure);
        const date = localDate(new Date(measure.updatedAt));
        setDay(date);
        setFocusDate(date);
        requestWindow({ aroundMeasureId: measure.id }, true);
      })
      .catch((cause: unknown) => {
        if (active) onLoadError(cause);
      });
    return () => {
      active = false;
    };
  }, [loadWindow, onLoadError, playbackMeasureId, playbackState, revision, requestWindow]);
  useEffect(() => {
    if (revision === null || revision === validatedRevision.current) return;
    validatedRevision.current = revision;
    const id = selectedIdRef.current;
    if (!id) return;
    let active = true;
    void loadWindow({ aroundMeasureId: id }, 1, revision)
      .then((page) => {
        if (!active || selectedIdRef.current !== id) return;
        if (page.anchorIndex === null) {
          setSelectedId(null);
          setSelectedMemo(null);
        } else {
          setSelectedMemo(page.measures[0]);
        }
      })
      .catch((cause: unknown) => {
        if (active) onLoadError(cause);
      });
    return () => {
      active = false;
    };
  }, [loadWindow, onLoadError, revision]);
  useLayoutEffect(() => {
    const list = listRef.current;
    if (!list) return;
    const update = () =>
      setListViewport((previous) =>
        previous.top === list.scrollTop && previous.height === list.clientHeight
          ? previous
          : { top: list.scrollTop, height: list.clientHeight },
      );
    update();
    const observer = new ResizeObserver(update);
    observer.observe(list);
    return () => observer.disconnect();
  }, []);
  useLayoutEffect(() => {
    if (pendingScroll === null || !listRef.current) return;
    const list = listRef.current;
    list.scrollTop = (pendingScroll - 1) * MEMO_HEIGHT;
    pendingNavigation.current = null;
    setListViewport({ top: list.scrollTop, height: list.clientHeight });
    setPendingScroll(null);
  }, [pendingScroll, windowPage]);
  useEffect(() => {
    if (!windowPage || revision === null || pendingScroll !== null) return;
    const count = Math.ceil(listViewport.height / MEMO_HEIGHT) + 1;
    const visible = Math.floor(listViewport.top / MEMO_HEIGHT) + 1;
    const first = Math.max(1, visible - count);
    const last = Math.min(windowPage.totalCount, visible + 2 * count - 1);
    if (
      windowPage.startIndex === first &&
      windowPage.measures.length === Math.max(0, last - first + 1)
    )
      return;
    requestWindow({ fromIndex: first }, false, Math.max(1, last - first + 1));
  }, [listViewport, pendingScroll, requestWindow, revision, windowPage]);
  const horizontalOverflow =
    workspaceWidth > 0 &&
    workspaceWidth > (workspaceRef.current?.parentElement?.clientWidth ?? workspaceWidth);
  const readerMaxWidth = horizontalOverflow
    ? undefined
    : workspaceWidth > 0
      ? Math.max(
          READER_MIN_WIDTH,
          workspaceWidth - SCORE_MIN_WIDTH - TIMELINE_WIDTH - RESIZER_WIDTH,
        )
      : undefined;

  useLayoutEffect(() => {
    const workspace = workspaceRef.current;
    const viewport = workspace?.parentElement;
    if (!workspace || !viewport) return;
    const updateWidth = () => setWorkspaceWidth(workspace.clientWidth);
    updateWidth();
    const observer = new ResizeObserver(updateWidth);
    observer.observe(workspace);
    observer.observe(viewport);
    return () => observer.disconnect();
  }, []);

  function resizeReader(delta: number, startWidth = readerWidth) {
    const workspace = workspaceRef.current;
    if (!workspace) return;
    const overflowing = Boolean(
      workspace.parentElement && workspace.parentElement.clientWidth < workspace.clientWidth,
    );
    const maximum = overflowing
      ? Number.POSITIVE_INFINITY
      : workspace.clientWidth - SCORE_MIN_WIDTH - TIMELINE_WIDTH - RESIZER_WIDTH;
    setReaderWidth(Math.max(READER_MIN_WIDTH, Math.min(startWidth - delta, maximum)));
  }

  function beginResize(event: PointerEvent<HTMLDivElement>) {
    event.preventDefault();
    event.currentTarget.setPointerCapture(event.pointerId);
    resizeDrag.current = {
      startX: event.clientX,
      readerWidth,
    };
  }

  function moveResize(event: PointerEvent<HTMLDivElement>) {
    const drag = resizeDrag.current;
    if (!drag) return;
    resizeReader(event.clientX - drag.startX, drag.readerWidth);
  }

  function endResize(event: PointerEvent<HTMLDivElement>) {
    if (event.currentTarget.hasPointerCapture(event.pointerId)) {
      event.currentTarget.releasePointerCapture(event.pointerId);
    }
    resizeDrag.current = null;
  }

  function resizeFromKeyboard(event: KeyboardEvent<HTMLDivElement>) {
    if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
      event.preventDefault();
      const direction = event.key === "ArrowRight" ? 1 : -1;
      resizeReader(direction * 20);
    }
  }

  function chooseDay(date: ISODateString) {
    setDay(date);
    setFocusDate(date);
    const [year, month, dayOfMonth] = date.split("-").map(Number);
    const start = new Date(year, month - 1, dayOfMonth);
    const end = new Date(year, month - 1, dayOfMonth + 1);
    requestWindow({ dayStart: start.toISOString(), dayEnd: end.toISOString() }, true);
  }

  return (
    <div
      className="workspace-viewport h-dvh w-full overflow-x-auto"
      role="region"
      aria-label="ノート・楽譜・Markdownの3カラム"
    >
      <div
        className="workspace grid h-full min-h-0 min-w-[936px]"
        ref={workspaceRef}
        style={{
          width: `max(100%, ${TIMELINE_WIDTH + readerWidth + SCORE_MIN_WIDTH + RESIZER_WIDTH}px)`,
          gridTemplateColumns: `${TIMELINE_WIDTH}px minmax(${SCORE_MIN_WIDTH}px, 1fr) ${RESIZER_WIDTH}px ${readerWidth}px`,
        }}
      >
        <section
          className="memo-timeline flex min-h-0 min-w-0 flex-col overflow-hidden"
          aria-label="生成メモのタイムライン"
        >
          <div className="memo-calendar flex shrink-0 justify-center p-2">
            <Calendar
              value={day}
              focusDate={focusDate}
              onFocusDateChange={setFocusDate}
              onChange={chooseDay}
            />
          </div>
          <div
            className="memo-list min-h-0 overflow-y-auto"
            ref={listRef}
            onScroll={(event) => {
              const list = event.currentTarget;
              setListViewport({ top: list.scrollTop, height: list.clientHeight });
            }}
          >
            <div
              aria-hidden="true"
              style={{ height: `${((windowPage?.startIndex ?? 1) - 1) * MEMO_HEIGHT}px` }}
            />
            {memos.map((measure) => (
              <button
                type="button"
                className="grid h-[144px] w-full cursor-pointer gap-1 overflow-hidden border-t border-border p-2 text-left hover:bg-card aria-pressed:bg-card"
                data-memo-id={measure.id}
                key={measure.id}
                aria-pressed={selectedId === measure.id}
                onClick={() => {
                  setSelectedId(measure.id);
                  setSelectedMemo(measure);
                  const date = localDate(new Date(measure.updatedAt));
                  setDay(date);
                  setFocusDate(date);
                  onSelect?.(measure);
                }}
              >
                <div className="memo-measure-title flex items-center gap-1">
                  <Badge
                    role="group"
                    aria-label={`小節No ${measure.ordinal}`}
                    icon={<Icon icon={Hash} size="sm" />}
                    label={measure.ordinal}
                  />
                </div>
                <div className="flex flex-wrap gap-1">
                  <MeasureMetadata measure={measure} />
                </div>
                <span className="line-clamp-2 self-start text-xs">{measure.memo}</span>
              </button>
            ))}
            <div
              aria-hidden="true"
              style={{
                height: `${Math.max(0, (windowPage?.totalCount ?? 0) - (windowPage?.startIndex ?? 1) + 1 - memos.length) * MEMO_HEIGHT}px`,
              }}
            />
          </div>
        </section>
        <div className="score-column flex min-h-0 min-w-0 flex-col border-l border-border">
          {children}
        </div>
        <div
          className="workspace-resizer z-10 cursor-col-resize touch-none bg-border hover:bg-border-strong focus-visible:bg-border-strong"
          role="separator"
          aria-label="Markdown幅を変更"
          aria-orientation="vertical"
          aria-valuemin={READER_MIN_WIDTH}
          aria-valuemax={readerMaxWidth}
          aria-valuenow={readerWidth}
          tabIndex={0}
          onPointerDown={beginResize}
          onPointerMove={moveResize}
          onPointerUp={endResize}
          onPointerCancel={endResize}
          onKeyDown={resizeFromKeyboard}
        />
        <section
          className="memo-reader min-h-0 min-w-0 overflow-auto p-4 break-words"
          aria-label="選択した生成メモ"
        >
          {readerMemo && (
            <article>
              <header className="mb-4 flex flex-wrap items-center gap-2">
                <MeasureMetadata measure={readerMemo} />
              </header>
              <Markdown>{readerMemo.memo ?? ""}</Markdown>
            </article>
          )}
        </section>
      </div>
    </div>
  );
}
