import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";

const root = new URL("../.github/skills/humming-stream-composer/examples/", import.meta.url);

async function score(name) {
  return JSON.parse(await readFile(new URL(`${name}/score.json`, root), "utf8"));
}

test("the two example scores retain their opening tempos and recognizable phrases", async () => {
  const green = await score("green-light");
  const echo = await score("unanswered-hill");
  for (const [measures, count, bpm] of [
    [green, 24, 132],
    [echo, 20, 120],
  ]) {
    assert.equal(measures.length, count);
    assert.deepEqual(measures[0].tempoChanges, [{ beatOffset: "0/1", bpm }]);
    for (const measure of measures) {
      assert.match(measure.timeSignature, /^\d+\/\d+$/);
      for (const note of measure.notes) {
        assert.match(note.beatOffset, /^\d+\/[1-9]\d*$/);
        assert.match(note.duration, /^\d+\/[1-9]\d*$/);
        assert.ok(["singleNote", "chord", "playKey", "fx"].includes(note.kind));
        assert.equal(typeof note.notation, "string");
      }
    }
  }
  assert.deepEqual(
    green[0].notes
      .filter((note) => note.kind === "singleNote")
      .slice(0, 3)
      .map((note) => note.notation),
    ["A5", "F#5", "E5"],
  );
  assert.deepEqual(
    echo[0].notes
      .filter((note) => note.kind === "singleNote")
      .slice(0, 4)
      .map((note) => note.notation),
    ["E3", "B4", "D5", "E5"],
  );
  const phrase = (notes) =>
    notes.map((note) => {
      const result = { ...note };
      delete result.velocity;
      return result;
    });
  assert.deepEqual(phrase(green[12].notes), phrase(green[0].notes));
});
