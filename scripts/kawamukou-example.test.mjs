import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const example = path.join(root, "docs", "examples", "kawamukou-no-akari");

function fraction(value) {
  const match = /^(\d+)\/(\d+)$/.exec(value);
  assert.ok(match, `${value} must be a fraction string`);
  return Number(match[1]) / Number(match[2]);
}

function keyLabelNumber(value) {
  const match = /^([A-G])(#?)([3-7])$/.exec(value);
  assert.ok(match, `${value} must be a Normal Key label`);
  const semitones = { C: 0, D: 2, E: 4, F: 5, G: 7, A: 9, B: 11 };
  return (Number(match[3]) + 1) * 12 + semitones[match[1]] + (match[2] ? 1 : 0);
}

test("the lesson score is a single-line MCP append with a clear first-measure tempo", async () => {
  const score = JSON.parse(await readFile(path.join(example, "score-batch.json"), "utf8"));
  assert.deepEqual(Object.keys(score).sort(), ["expectedRevision", "memo", "operations"]);
  assert.equal(score.expectedRevision, 0);
  assert.equal(score.operations.length, 1);
  assert.deepEqual(Object.keys(score.operations[0]).sort(), ["measures", "op"]);
  assert.equal(score.operations[0].op, "appendMeasures");

  const measures = score.operations[0].measures;
  assert.equal(measures.length, 16);
  assert.equal(measures[0].tempoChanges.length, 1);
  assert.deepEqual(measures[0].tempoChanges[0], { beatOffset: "0/1", bpm: 72 });
  assert.ok(measures.slice(1).every((measure) => !("tempoChanges" in measure)));

  let previousEnd = 0;
  for (const [measureIndex, measure] of measures.entries()) {
    assert.equal(measure.timeSignature, "4/4");
    for (const note of measure.notes) {
      assert.equal(note.kind, "singleNote");
      const label = keyLabelNumber(note.notation);
      assert.ok(
        label >= keyLabelNumber("E3") && label <= keyLabelNumber("C7"),
        `${note.notation} must be in the normal-note range`,
      );
      assert.ok(note.articulation === undefined || note.articulation === "normal");
      const start = fraction(note.beatOffset);
      const duration = fraction(note.duration);
      assert.ok(start >= 0 && start < 4);
      assert.ok(duration > 0);
      const absoluteStart = measureIndex * 4 + start;
      assert.ok(absoluteStart >= previousEnd, "notes must be handed off, not overlapped");
      previousEnd = absoluteStart + duration;
    }
  }

  const serialized = JSON.stringify(score);
  assert.doesNotMatch(serialized, /requestId|midiNote|sessionId/i);
  const firstMotif = measures[0].notes.slice(0, 4).map((note) => note.notation);
  assert.deepEqual(firstMotif, ["F#4", "A4", "F#4", "E4"]);
  assert.deepEqual(
    measures[14].notes.map((note) => note.notation),
    firstMotif,
    "the opening call returns before the accompaniment-only close",
  );
  assert.deepEqual(measures[8].notes, [
    { beatOffset: "0/1", duration: "2/1", kind: "singleNote", notation: "A3" },
  ]);
  assert.deepEqual(measures[15].notes, [
    { beatOffset: "0/1", duration: "5/2", kind: "singleNote", notation: "D4" },
  ]);
});

test("the paired lesson states the form, handoffs, and honest listening status", async () => {
  const lesson = await readFile(path.join(example, "lesson.md"), "utf8");
  const status = await readFile(path.join(example, "listening-status.md"), "utf8");
  assert.match(lesson, /D → A\/C# → Bm7 → G/);
  assert.match(lesson, /一台のHummingbird/);
  assert.match(lesson, /伴奏.*(?:退|引)/);
  assert.match(lesson, /ファ♯.*ラ.*ファ♯.*ミ/);
  assert.match(status, /未実施/);
  assert.match(status, /重ね録り|外部ミックス/);
  assert.doesNotMatch(`${lesson}\n${status}`, /user-attachments|sessionId|session ID/i);
});

test("the lesson links its own recording without claiming human listening", async () => {
  const lesson = await readFile(path.join(example, "lesson.md"), "utf8");
  const status = await readFile(path.join(example, "listening-status.md"), "utf8");
  assert.match(lesson, /\]\(isolated-render\.flac\)/);
  assert.match(status, /聴取確認.*未実施/);
  const audio = await readFile(path.join(example, "isolated-render.flac"));
  assert.equal(audio.subarray(0, 4).toString("ascii"), "fLaC");
});
