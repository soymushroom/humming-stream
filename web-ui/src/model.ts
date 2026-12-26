export type PlaybackState = "Playing" | "Paused" | "Stopped" | "WaitingForData";

export type PlaybackPosition = {
  measureId: string;
  beatOffset: string;
};

export type PlaybackError = {
  code: string;
  message: string;
  revision: number | null;
  position: PlaybackPosition | null;
  details: Array<{ measureId: string; noteIndex?: number; reason: string }>;
};

export type PlaybackWarning = PlaybackError & {
  id: number;
  revision: number;
  position: PlaybackPosition;
};

export type MeasureNote = {
  beatOffset: string;
  duration: string;
  kind: "chord" | "singleNote" | "playKey" | "fx";
  notation: string;
  articulation?: string;
  shape?: string;
  velocity?: number;
};

export type TempoChange = {
  beatOffset: string;
  bpm: number;
};

export type Measure = {
  id: string;
  orderKey: string;
  ordinal?: number;
  createdAt: string;
  updatedAt: string;
  memo?: string;
  timeSignature: string;
  notes: MeasureNote[];
  tempoChanges?: TempoChange[];
};

export type MeasureSummary = Pick<
  Measure,
  "id" | "orderKey" | "createdAt" | "updatedAt" | "memo"
> & { ordinal: number };

export type PlaybackStatus = {
  state: PlaybackState;
  position: PlaybackPosition | null;
  revision: number;
  lastError: PlaybackError | null;
  warnings: PlaybackWarning[];
};

export type Fraction = {
  numerator: bigint;
  denominator: bigint;
};

export type NoteKindPresentation = {
  kindLabel: string;
  label: string;
  mark: string;
  lane: number | null;
  className: string;
};

export function noteKindPresentation(note: MeasureNote): NoteKindPresentation {
  switch (note.kind) {
    case "chord":
      return {
        kindLabel: "コード",
        label: `${note.notation}${note.shape ? ` ${note.shape}` : ""}`,
        mark: articulationMark(note.articulation ?? ""),
        lane: 46,
        className: "chord-note border-border-strong bg-accent-bg text-on-accent",
      };
    case "singleNote":
      return {
        kindLabel: "単音",
        label: note.notation,
        mark: "",
        lane: null,
        className: "single-note border-blue-ring bg-blue-subtle text-primary",
      };
    case "fx":
      return {
        kindLabel: "FX",
        label: note.notation,
        mark: "",
        lane: 46,
        className: "fx-note border-border-strong bg-accent-bg text-on-accent",
      };
    case "playKey":
      return {
        kindLabel: "Play Key",
        label: note.notation,
        mark: "",
        lane: 46,
        className: "chord-note border-border-strong bg-accent-bg text-on-accent",
      };
  }
}

export type NoteSegment = {
  note: MeasureNote;
  left: number;
  width: number;
  continuesFromPrevious: boolean;
  continuesToNext: boolean;
};

function reduced(numerator: bigint, denominator: bigint): Fraction {
  let a = numerator < 0n ? -numerator : numerator;
  let b = denominator;
  while (b !== 0n) [a, b] = [b, a % b];
  return { numerator: numerator / a, denominator: denominator / a };
}

export function fraction(value: string): Fraction {
  const match = /^(\d+)\/([1-9]\d*)$/.exec(value);
  if (!match) throw new Error(`Invalid score fraction: ${value}`);
  return reduced(BigInt(match[1]), BigInt(match[2]));
}

export function add(a: Fraction, b: Fraction): Fraction {
  return reduced(
    a.numerator * b.denominator + b.numerator * a.denominator,
    a.denominator * b.denominator,
  );
}

export function subtract(a: Fraction, b: Fraction): Fraction {
  return reduced(
    a.numerator * b.denominator - b.numerator * a.denominator,
    a.denominator * b.denominator,
  );
}

export function compare(a: Fraction, b: Fraction): number {
  const difference = a.numerator * b.denominator - b.numerator * a.denominator;
  return difference < 0n ? -1 : difference > 0n ? 1 : 0;
}

export function ratio(value: Fraction): number {
  const magnitude = value.numerator < 0n ? -value.numerator : value.numerator;
  const numeratorShift = Math.max(0, magnitude.toString(2).length - 53);
  const denominatorShift = Math.max(0, value.denominator.toString(2).length - 53);
  const mantissa =
    Number(magnitude >> BigInt(numeratorShift)) /
    Number(value.denominator >> BigInt(denominatorShift));
  const exponent = numeratorShift - denominatorShift;
  const half = Math.trunc(exponent / 2);
  const result = mantissa * 2 ** half * 2 ** (exponent - half);
  return value.numerator < 0n ? -result : result;
}

function relativeRatio(value: Fraction, total: Fraction): number {
  return ratio({
    numerator: value.numerator * total.denominator,
    denominator: value.denominator * total.numerator,
  });
}

export function beatsPerMeasure(timeSignature: string): Fraction {
  const match = /^([1-9]\d*)\/([1-9]\d*)$/.exec(timeSignature);
  if (!match) throw new Error(`Invalid time signature: ${timeSignature}`);
  return reduced(BigInt(match[1]) * 4n, BigInt(match[2]));
}

export function normalizeMeasure(raw: unknown): Measure {
  if (!raw || typeof raw !== "object") throw new Error("Invalid measure");
  const value = raw as Record<string, unknown>;
  if (
    typeof value.id !== "string" ||
    typeof value.orderKey !== "string" ||
    typeof value.createdAt !== "string" ||
    typeof value.updatedAt !== "string" ||
    typeof value.timeSignature !== "string" ||
    !Array.isArray(value.notes)
  ) {
    throw new Error("Invalid measure fields");
  }
  const memo = value.memo;
  if (
    value.ordinal !== undefined &&
    (!Number.isSafeInteger(value.ordinal) || Number(value.ordinal) < 1)
  ) {
    throw new Error("Invalid measure ordinal");
  }
  if (memo !== undefined && typeof memo !== "string") {
    throw new Error("Invalid measure memo");
  }
  const time = beatsPerMeasure(value.timeSignature);
  const tempoChanges = value.tempoChanges;
  if (tempoChanges !== undefined && !Array.isArray(tempoChanges)) {
    throw new Error("Invalid measure tempo changes");
  }
  const normalizedTempoChanges = tempoChanges?.map((item): TempoChange => {
    if (!item || typeof item !== "object") throw new Error("Invalid tempo change");
    const change = item as Record<string, unknown>;
    if (
      typeof change.beatOffset !== "string" ||
      typeof change.bpm !== "number" ||
      !Number.isFinite(change.bpm) ||
      change.bpm <= 0
    ) {
      throw new Error("Invalid tempo change fields");
    }
    const offset = fraction(change.beatOffset);
    if (offset.numerator < 0n || compare(offset, time) >= 0) {
      throw new Error("Tempo change position is outside the measure");
    }
    return { beatOffset: change.beatOffset, bpm: change.bpm };
  });
  if (
    normalizedTempoChanges?.some(
      (change, index) =>
        index > 0 &&
        compare(
          fraction(normalizedTempoChanges[index - 1].beatOffset),
          fraction(change.beatOffset),
        ) >= 0,
    )
  ) {
    throw new Error("Tempo changes must be in strictly increasing measure order");
  }
  const notes = value.notes.map((item): MeasureNote => {
    if (!item || typeof item !== "object") throw new Error("Invalid note");
    const note = item as Record<string, unknown>;
    if (
      typeof note.beatOffset !== "string" ||
      typeof note.duration !== "string" ||
      (note.kind !== "chord" &&
        note.kind !== "singleNote" &&
        note.kind !== "playKey" &&
        note.kind !== "fx") ||
      typeof note.notation !== "string" ||
      (note.kind === "chord" && typeof note.articulation !== "string") ||
      (note.kind === "fx" &&
        (!/^\d+$/.test(note.notation) ||
          !["harmonicsFx", "percussionFx", "glissFx", "noiseFx"].includes(
            String(note.articulation),
          ))) ||
      (note.articulation !== undefined && typeof note.articulation !== "string") ||
      (note.shape !== undefined && (note.kind !== "chord" || typeof note.shape !== "string")) ||
      (note.kind === "playKey" && note.articulation !== undefined) ||
      (note.velocity !== undefined &&
        (typeof note.velocity !== "number" ||
          !Number.isInteger(note.velocity) ||
          note.velocity < 1 ||
          note.velocity > 127))
    ) {
      throw new Error("Invalid note fields");
    }
    const offset = fraction(note.beatOffset);
    const duration = fraction(note.duration);
    if (compare(offset, time) >= 0 || duration.numerator <= 0n) {
      throw new Error("Note position or duration is outside the measure");
    }
    return {
      beatOffset: note.beatOffset,
      duration: note.duration,
      kind: note.kind,
      notation: note.notation,
      ...(note.articulation === undefined ? {} : { articulation: note.articulation }),
      ...(note.shape === undefined ? {} : { shape: note.shape }),
      ...(note.velocity === undefined ? {} : { velocity: note.velocity }),
    };
  });
  return {
    id: value.id,
    orderKey: value.orderKey,
    ...(value.ordinal === undefined ? {} : { ordinal: value.ordinal as number }),
    createdAt: value.createdAt,
    updatedAt: value.updatedAt,
    ...(memo === undefined ? {} : { memo }),
    timeSignature: value.timeSignature,
    notes,
    ...(normalizedTempoChanges === undefined ? {} : { tempoChanges: normalizedTempoChanges }),
  };
}

export function advanceContinuations(
  measures: Measure[],
  carryIn: MeasureNote[],
  targetOrdinal: number,
): MeasureNote[] {
  let elapsed = fraction("0/1");
  const pending = carryIn.map((note) => ({ note, end: fraction(note.duration) }));
  for (const measure of measures) {
    if (measure.ordinal === undefined || measure.ordinal >= targetOrdinal) break;
    for (const note of measure.notes) {
      pending.push({
        note,
        end: add(add(elapsed, fraction(note.beatOffset)), fraction(note.duration)),
      });
    }
    elapsed = add(elapsed, beatsPerMeasure(measure.timeSignature));
  }
  return pending
    .filter(({ end }) => compare(end, elapsed) > 0)
    .map(({ note, end }) => {
      const remaining = subtract(end, elapsed);
      return {
        ...note,
        beatOffset: "0/1",
        duration: `${remaining.numerator}/${remaining.denominator}`,
      };
    });
}

export function noteSegments(measures: Measure[], carryIn: MeasureNote[] = []): NoteSegment[][] {
  const starts: Fraction[] = [];
  let cursor: Fraction = { numerator: 0n, denominator: 1n };
  for (const measure of measures) {
    starts.push(cursor);
    cursor = add(cursor, beatsPerMeasure(measure.timeSignature));
  }
  const result = measures.map(() => [] as NoteSegment[]);
  for (let sourceIndex = -1; sourceIndex < measures.length; sourceIndex++) {
    const notes = sourceIndex < 0 ? carryIn : measures[sourceIndex].notes;
    for (const note of notes) {
      const noteStart =
        sourceIndex < 0 ? fraction("0/1") : add(starts[sourceIndex], fraction(note.beatOffset));
      const noteEnd = add(noteStart, fraction(note.duration));
      for (
        let measureIndex = Math.max(0, sourceIndex);
        measureIndex < measures.length;
        measureIndex++
      ) {
        const start = starts[measureIndex];
        if (compare(noteEnd, start) <= 0) break;
        const measure = measures[measureIndex];
        const end = add(start, beatsPerMeasure(measure.timeSignature));
        if (compare(noteStart, end) >= 0) break;
        const visibleStart = compare(noteStart, start) < 0 ? start : noteStart;
        const visibleEnd = compare(noteEnd, end) > 0 ? end : noteEnd;
        const beats = beatsPerMeasure(measure.timeSignature);
        const offset = subtract(visibleStart, start);
        const duration = subtract(visibleEnd, visibleStart);
        const left = relativeRatio(offset, beats);
        const width = relativeRatio(duration, beats);
        result[measureIndex].push({
          note,
          left: left * 100,
          width: width * 100,
          continuesFromPrevious: sourceIndex < 0 || compare(noteStart, start) < 0,
          continuesToNext: compare(noteEnd, end) > 0,
        });
      }
    }
  }
  return result;
}

export function beatNumber(value: string): number {
  return ratio(fraction(value));
}

export function pitchLane(notation: string): number {
  const match = /^([A-G])(#?)([0-8])$/.exec(notation);
  if (!match) return 50;
  const semitone = { C: 0, D: 2, E: 4, F: 5, G: 7, A: 9, B: 11 }[match[1] as "A"];
  const midi = (Number(match[3]) + 1) * 12 + semitone + (match[2] ? 1 : 0);
  return 88 - ((midi - 24) / 72) * 70;
}

export function articulationMark(value: string): string {
  if (value.includes("Down")) return "↓";
  if (value.includes("Up")) return "↑";
  return "";
}
