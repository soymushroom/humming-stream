import {
  useMemo,
  useLayoutEffect,
  useRef,
  useState,
  type KeyboardEvent,
  type PointerEvent,
  type ReactNode,
} from "react";
import ReactMarkdown from "react-markdown";
import remarkGfm from "remark-gfm";
import type { Measure } from "./model";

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

function localDate(date: Date): string {
  const pad = (number: number) => String(number).padStart(2, "0");
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())}`;
}

export function MemoTimeline({
  measures,
  playbackMemo,
  children,
  onSelect,
}: {
  measures: Measure[];
  playbackMemo?: string | null;
  children: ReactNode;
  onSelect?: (measure: Measure) => void;
}) {
  const [month, setMonth] = useState(() => localDate(new Date()).slice(0, 7));
  const [day, setDay] = useState<string | null>(null);
  const [selectedId, setSelectedId] = useState<string | null>(null);
  const [timelineWidth, setTimelineWidth] = useState(300);
  const [readerWidth, setReaderWidth] = useState(500);
  const [workspaceWidth, setWorkspaceWidth] = useState(0);
  const workspaceRef = useRef<HTMLDivElement>(null);
  const resizeDrag = useRef<ResizeDrag | null>(null);
  const listRef = useRef<HTMLDivElement>(null);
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
  const readerMemo = selected?.measure.memo ?? playbackMemo;
  const [year, monthNumber] = month.split("-").map(Number);
  const firstWeekday = new Date(year, monthNumber - 1, 1).getDay();
  const daysInMonth = new Date(year, monthNumber, 0).getDate();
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

  function chooseDay(date: string) {
    setDay(date);
    const list = listRef.current;
    if (!list) return;
    const target = memos.find(({ measure }) => localDate(new Date(measure.updatedAt)) >= date);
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
    <div className="workspace-viewport" role="region" aria-label="ノート・楽譜・Markdownの3カラム">
      <div
        className="workspace"
        ref={workspaceRef}
        style={
          {
            "--timeline-width": `${timelineWidth}px`,
            "--reader-width": `${readerWidth}px`,
          } as React.CSSProperties
        }
      >
        <section className="memo-timeline" aria-label="生成メモのタイムライン">
          <div className="memo-calendar">
            <label>
              月
              <input
                aria-label="カレンダーの月"
                type="month"
                value={month}
                onChange={(event) => {
                  if (event.target.value) setMonth(event.target.value);
                }}
              />
            </label>
            <div className="calendar-grid">
              {["日", "月", "火", "水", "木", "金", "土"].map((weekday) => (
                <span key={weekday}>{weekday}</span>
              ))}
              {Array.from({ length: firstWeekday }, (_, index) => (
                <span key={`blank-${index}`} />
              ))}
              {Array.from({ length: daysInMonth }, (_, index) => {
                const date = `${month}-${String(index + 1).padStart(2, "0")}`;
                return (
                  <button
                    type="button"
                    key={date}
                    aria-label={date}
                    aria-pressed={day === date}
                    onClick={() => chooseDay(date)}
                  >
                    {index + 1}
                  </button>
                );
              })}
            </div>
          </div>
          <div className="memo-list" ref={listRef}>
            {memos.map(({ measure, index }) => (
              <button
                type="button"
                data-memo-id={measure.id}
                key={measure.id}
                aria-pressed={selectedId === measure.id}
                onClick={() => {
                  setSelectedId(measure.id);
                  const date = localDate(new Date(measure.updatedAt));
                  setMonth(date.slice(0, 7));
                  setDay(date);
                  onSelect?.(measure);
                }}
              >
                <strong>小節 {index + 1}</strong>
                <time dateTime={measure.updatedAt}>
                  {new Intl.DateTimeFormat(undefined, {
                    dateStyle: "medium",
                    timeStyle: "short",
                  }).format(new Date(measure.updatedAt))}
                </time>
                <span>{measure.memo}</span>
              </button>
            ))}
          </div>
        </section>
        <div
          className="workspace-resizer"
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
        <div className="score-column">{children}</div>
        <div
          className="workspace-resizer"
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
        <section className="memo-reader" aria-label="選択した生成メモ">
          {readerMemo && (
            <article>
              <ReactMarkdown remarkPlugins={[remarkGfm]}>{readerMemo}</ReactMarkdown>
            </article>
          )}
        </section>
      </div>
    </div>
  );
}
