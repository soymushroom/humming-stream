import {
  useMemo,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
  type KeyboardEvent,
  type PointerEvent,
  type ReactNode,
} from "react";
import { Calendar, type ISODateString } from "@astryxdesign/core/Calendar";
import { Markdown } from "@astryxdesign/core/Markdown";
import type { MeasureSummary } from "./model";

type ResizeBoundary = "timeline" | "reader";
type ResizeDrag = {
  boundary: ResizeBoundary;
  startX: number;
  timelineWidth: number;
  readerWidth: number;
};

const SCORE_MIN_WIDTH = 360;
const TIMELINE_MIN_WIDTH = 240;
const READER_MIN_WIDTH = 320;
const RESIZER_WIDTH = 8;

function localDate(date: Date): ISODateString {
  const pad = (number: number) => String(number).padStart(2, "0");
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())}` as ISODateString;
}

function localTimestamp(value: string): string {
  const date = new Date(value);
  const pad = (number: number) => String(number).padStart(2, "0");
  return `${date.getFullYear()}/${pad(date.getMonth() + 1)}/${pad(date.getDate())} ${pad(date.getHours())}:${pad(date.getMinutes())}`;
}

export function MemoTimeline({
  measures,
  playbackMemo,
  children,
  onSelect,
}: {
  measures: MeasureSummary[];
  playbackMemo?: {
    sourceMeasureId: string;
    text: string;
    createdAt: string;
    updatedAt: string;
  } | null;
  children: ReactNode;
  onSelect?: (measure: MeasureSummary) => void;
}) {
  const [day, setDay] = useState(() => localDate(new Date()));
  const [focusDate, setFocusDate] = useState(day);
  const [selectedId, setSelectedId] = useState<string | null>(null);
  const [timelineWidth, setTimelineWidth] = useState(300);
  const [readerWidth, setReaderWidth] = useState(500);
  const [workspaceWidth, setWorkspaceWidth] = useState(0);
  const workspaceRef = useRef<HTMLDivElement>(null);
  const resizeDrag = useRef<ResizeDrag | null>(null);
  const listRef = useRef<HTMLDivElement>(null);
  const pendingFollow = useRef<string | null>(null);
  const memos = useMemo(
    () =>
      measures
        .map((measure, index) => ({ measure, index }))
        .filter(({ measure }) => Boolean(measure.memo))
        .sort(
          (a, b) =>
            Date.parse(a.measure.updatedAt) - Date.parse(b.measure.updatedAt) || a.index - b.index,
        ),
    [measures],
  );
  const selected = memos.find(({ measure }) => measure.id === selectedId);
  const readerMemo =
    selected?.measure ??
    (playbackMemo && selectedId === playbackMemo.sourceMeasureId
      ? {
          id: playbackMemo.sourceMeasureId,
          memo: playbackMemo.text,
          createdAt: playbackMemo.createdAt,
          updatedAt: playbackMemo.updatedAt,
        }
      : null);
  useEffect(() => {
    if (!playbackMemo) return;
    setSelectedId(playbackMemo.sourceMeasureId);
    pendingFollow.current = playbackMemo.sourceMeasureId;
    const date = localDate(new Date(playbackMemo.updatedAt));
    setDay(date);
    setFocusDate(date);
  }, [playbackMemo]);
  useLayoutEffect(() => {
    const list = listRef.current;
    if (!list || !pendingFollow.current) return;
    const item = Array.from(list.querySelectorAll<HTMLElement>("[data-memo-id]")).find(
      (element) => element.dataset.memoId === pendingFollow.current,
    );
    if (!item) return;
    list.scrollTop += item.getBoundingClientRect().top - list.getBoundingClientRect().top;
    pendingFollow.current = null;
  }, [selectedId, memos]);
  const horizontalOverflow =
    workspaceWidth > 0 &&
    workspaceWidth > (workspaceRef.current?.parentElement?.clientWidth ?? workspaceWidth);
  const timelineMaxWidth = horizontalOverflow
    ? undefined
    : workspaceWidth > 0
      ? Math.max(
          TIMELINE_MIN_WIDTH,
          workspaceWidth - SCORE_MIN_WIDTH - readerWidth - RESIZER_WIDTH * 2,
        )
      : undefined;
  const readerMaxWidth = horizontalOverflow
    ? undefined
    : workspaceWidth > 0
      ? Math.max(
          READER_MIN_WIDTH,
          workspaceWidth - SCORE_MIN_WIDTH - timelineWidth - RESIZER_WIDTH * 2,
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

  function resize(boundary: ResizeBoundary, delta: number, startWidth?: number) {
    const workspace = workspaceRef.current;
    if (!workspace) return;
    const currentWidth = startWidth ?? (boundary === "timeline" ? timelineWidth : readerWidth);
    const overflowing = Boolean(
      workspace.parentElement && workspace.parentElement.clientWidth < workspace.clientWidth,
    );
    const maximum = overflowing
      ? Number.POSITIVE_INFINITY
      : workspace.clientWidth -
        SCORE_MIN_WIDTH -
        (boundary === "timeline" ? readerWidth : timelineWidth) -
        RESIZER_WIDTH * 2;
    if (boundary === "timeline") {
      setTimelineWidth(Math.max(TIMELINE_MIN_WIDTH, Math.min(currentWidth + delta, maximum)));
    } else {
      setReaderWidth(Math.max(READER_MIN_WIDTH, Math.min(currentWidth - delta, maximum)));
    }
  }

  function beginResize(boundary: ResizeBoundary, event: PointerEvent<HTMLDivElement>) {
    event.preventDefault();
    event.currentTarget.setPointerCapture(event.pointerId);
    resizeDrag.current = {
      boundary,
      startX: event.clientX,
      timelineWidth,
      readerWidth,
    };
  }

  function moveResize(event: PointerEvent<HTMLDivElement>) {
    const drag = resizeDrag.current;
    if (!drag) return;
    resize(
      drag.boundary,
      event.clientX - drag.startX,
      drag.boundary === "timeline" ? drag.timelineWidth : drag.readerWidth,
    );
  }

  function endResize(event: PointerEvent<HTMLDivElement>) {
    if (event.currentTarget.hasPointerCapture(event.pointerId)) {
      event.currentTarget.releasePointerCapture(event.pointerId);
    }
    resizeDrag.current = null;
  }

  function resizeFromKeyboard(boundary: ResizeBoundary, event: KeyboardEvent<HTMLDivElement>) {
    if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
      event.preventDefault();
      const direction = event.key === "ArrowRight" ? 1 : -1;
      resize(boundary, direction * 20);
    }
  }

  function chooseDay(date: ISODateString) {
    pendingFollow.current = null;
    setDay(date);
    setFocusDate(date);
    const list = listRef.current;
    if (!list) return;
    const target =
      memos.find(({ measure }) => localDate(new Date(measure.updatedAt)) === date) ??
      [...memos].reverse().find(({ measure }) => localDate(new Date(measure.updatedAt)) < date) ??
      memos[0];
    const element = target
      ? Array.from(list.querySelectorAll<HTMLElement>("[data-memo-id]")).find(
          (item) => item.dataset.memoId === target.measure.id,
        )
      : null;
    list.scrollTop = element
      ? list.scrollTop + element.getBoundingClientRect().top - list.getBoundingClientRect().top
      : list.scrollHeight;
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
          width: `max(100%, ${timelineWidth + readerWidth + 376}px)`,
          gridTemplateColumns: `${timelineWidth}px 8px minmax(360px, 1fr) 8px ${readerWidth}px`,
        }}
      >
        <section
          className="memo-timeline flex min-h-0 min-w-0 flex-col overflow-hidden"
          aria-label="生成メモのタイムライン"
        >
          <div className="memo-calendar shrink-0 p-2">
            <Calendar
              value={day}
              focusDate={focusDate}
              onFocusDateChange={setFocusDate}
              onChange={chooseDay}
            />
          </div>
          <div className="memo-list min-h-0 overflow-y-auto" ref={listRef}>
            {memos.map(({ measure }) => (
              <button
                type="button"
                className="grid w-full cursor-pointer gap-1 border-t border-border p-3 text-left hover:bg-card aria-pressed:bg-card"
                data-memo-id={measure.id}
                key={measure.id}
                aria-pressed={selectedId === measure.id}
                onClick={() => {
                  setSelectedId(measure.id);
                  const date = localDate(new Date(measure.updatedAt));
                  setDay(date);
                  setFocusDate(date);
                  onSelect?.(measure);
                }}
              >
                <strong>
                  {measure.ordinal} · {measure.id.slice(-12)}
                </strong>
                <time className="text-xs text-secondary" dateTime={measure.updatedAt}>
                  {localTimestamp(measure.updatedAt)}
                </time>
                <span className="line-clamp-2 text-xs">{measure.memo}</span>
              </button>
            ))}
          </div>
        </section>
        <div
          className="workspace-resizer z-10 cursor-col-resize touch-none bg-border hover:bg-border-strong focus-visible:bg-border-strong"
          role="separator"
          aria-label="タイムライン幅を変更"
          aria-orientation="vertical"
          aria-valuemin={TIMELINE_MIN_WIDTH}
          aria-valuemax={timelineMaxWidth}
          aria-valuenow={timelineWidth}
          tabIndex={0}
          onPointerDown={(event) => beginResize("timeline", event)}
          onPointerMove={moveResize}
          onPointerUp={endResize}
          onPointerCancel={endResize}
          onKeyDown={(event) => resizeFromKeyboard("timeline", event)}
        />
        <div className="score-column flex min-h-0 min-w-0 flex-col">{children}</div>
        <div
          className="workspace-resizer z-10 cursor-col-resize touch-none bg-border hover:bg-border-strong focus-visible:bg-border-strong"
          role="separator"
          aria-label="Markdown幅を変更"
          aria-orientation="vertical"
          aria-valuemin={READER_MIN_WIDTH}
          aria-valuemax={readerMaxWidth}
          aria-valuenow={readerWidth}
          tabIndex={0}
          onPointerDown={(event) => beginResize("reader", event)}
          onPointerMove={moveResize}
          onPointerUp={endResize}
          onPointerCancel={endResize}
          onKeyDown={(event) => resizeFromKeyboard("reader", event)}
        />
        <section
          className="memo-reader min-h-0 min-w-0 overflow-auto p-4 break-words"
          aria-label="選択した生成メモ"
        >
          {readerMemo && (
            <article>
              <header>
                <div>{readerMemo.id.slice(-12)}</div>
                <time dateTime={readerMemo.createdAt}>{localTimestamp(readerMemo.createdAt)}</time>
                <br />
                <time dateTime={readerMemo.updatedAt}>{localTimestamp(readerMemo.updatedAt)}</time>
              </header>
              <Markdown>{readerMemo.memo ?? ""}</Markdown>
            </article>
          )}
        </section>
      </div>
    </div>
  );
}
