import assert from "node:assert/strict";
import { normalizeMeasure } from "../src/model.ts";

const measure = normalizeMeasure({
  id: "measure-1",
  orderKey: "order-1",
  createdAt: "2026-01-01T00:00:00.000Z",
  updatedAt: "2026-01-01T00:00:00.000Z",
  timeSignature: "4/4",
  notes: [],
  tempoChanges: [
    { beatOffset: "0/1", bpm: 96 },
    { beatOffset: "2/1", bpm: 108 },
  ],
});

assert.deepEqual(measure.tempoChanges, [
  { beatOffset: "0/1", bpm: 96 },
  { beatOffset: "2/1", bpm: 108 },
]);
assert.throws(
  () =>
    normalizeMeasure({
      id: "measure-1",
      orderKey: "order-1",
      createdAt: "2026-01-01T00:00:00.000Z",
      updatedAt: "2026-01-01T00:00:00.000Z",
      timeSignature: "4/4",
      notes: [],
      tempoChanges: [{ beatOffset: "4/1", bpm: 96 }],
    }),
  /outside the measure/,
);
