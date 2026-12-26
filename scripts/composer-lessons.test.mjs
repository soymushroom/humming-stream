import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";

const root = new URL("../.github/skills/humming-stream-composer/examples/", import.meta.url);

test("the bundled skill directly locates each named lesson and its score and audio", async () => {
  const skill = await readFile(new URL("../SKILL.md", root), "utf8");
  for (const [title, folder] of [
    ["青信号の裏拍", "green-light"],
    ["返事のない坂", "unanswered-hill"],
  ]) {
    assert.ok(skill.includes(`[${title}](examples/${folder}/README.md)`));
    const lesson = await readFile(new URL(`${folder}/README.md`, root), "utf8");
    assert.ok(lesson.includes("[譜面](score.json)"));
    assert.ok(lesson.includes("](isolated-render.flac)"));
    assert.ok((await readFile(new URL(`${folder}/isolated-render.flac`, root))).length > 0);
    assert.ok((await score(folder)).length > 0);
  }
});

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
