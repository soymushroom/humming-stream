import { useMemo, useRef, useState } from "react";
import ReactMarkdown from "react-markdown";
import remarkGfm from "remark-gfm";
import type { Measure } from "./model";

function localDate(date: Date): string {
  const pad = (number: number) => String(number).padStart(2, "0");
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())}`;
}

export function MemoTimeline({
  measures,
  onSelect,
}: {
  measures: Measure[];
  onSelect?: (measure: Measure) => void;
}) {
  const [month, setMonth] = useState(() => localDate(new Date()).slice(0, 7));
  const [day, setDay] = useState<string | null>(null);
  const [selectedId, setSelectedId] = useState<string | null>(null);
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
  const [year, monthNumber] = month.split("-").map(Number);
  const firstWeekday = new Date(year, monthNumber - 1, 1).getDay();
  const daysInMonth = new Date(year, monthNumber, 0).getDate();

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
    <div className="memo-review">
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
      <section className="memo-reader" aria-label="選択した生成メモ">
        {selected && (
          <article>
            <ReactMarkdown remarkPlugins={[remarkGfm]}>{selected.measure.memo}</ReactMarkdown>
          </article>
        )}
      </section>
    </div>
  );
}
