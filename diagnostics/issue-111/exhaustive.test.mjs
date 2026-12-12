import { test } from 'node:test';
import { strict as assert } from 'node:assert';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { makeCatalog, makeChunk, makeFullSequence } from './exhaustive.mjs';

test('catalog includes all manual-derived chords, shapes and triggers without claiming verification', () => {
  const catalog = makeCatalog();
  assert.equal(catalog.length, 23526);
  assert.deepEqual(catalog[0], {
    kind: 'chord', notation: 'C', recognitionMidi: [0, 4, 7],
    shape: 'shape1', shapeMidi: 113, articulation: 'strumDown',
    triggerMidi: 48, evidence: 'manual-derived-candidate',
  });
  assert.deepEqual(catalog[23519], {
    kind: 'chord', notation: 'B9sus4', recognitionMidi: [11, 13, 16, 21],
    shape: 'shape5', shapeMidi: 117, articulation: 'arpeggioString1',
    triggerMidi: 60, evidence: 'manual-derived-candidate',
  });
  assert.deepEqual(catalog.slice(-6).map(({ notation }) => notation), [
    'fingerReleaseFretNoise', 'glissDown', 'fretPositionChangeNoise',
    'pickingNoise', 'mutedBrushNoise', 'repeatSameNote',
  ]);
});

test('chunk produces quarter-note MIDI and a manifest for a contiguous slice', () => {
  const { schedule, manifest } = makeChunk(69, 2);
  assert.equal(manifest.totalCandidates, 23526);
  assert.deepEqual(manifest.events.map(({ index, label, startFrame }) => [index, label, startFrame]), [
    [69, 'C shape5 arpeggioString1', 48000],
    [70, 'C# shape1 strumDown', 72000],
  ]);
  assert.ok(schedule.midi.some(({ frame, kind, key }) => frame === 47040 && kind === 'on' && key === 0));
  assert.ok(schedule.midi.some(({ frame, kind, key }) => frame === 47520 && kind === 'on' && key === 117));
  assert.ok(schedule.midi.some(({ frame, kind, key }) => frame === 48000 && kind === 'on' && key === 60));
  assert.equal(schedule.frames, 96000);
});

test('play-key chunk preserves setup and rejects unsafe slice boundaries', () => {
  const { schedule, manifest } = makeChunk(23520, 6);
  assert.equal(manifest.setup.length, 4);
  const gliss = manifest.events.find(({ label }) => label === 'glissDown');
  assert.ok(schedule.midi.some(({ frame, kind, key }) =>
    frame === gliss.startFrame + 12000 && kind === 'off' && key === 64));
  assert.throws(() => makeChunk(-1, 1));
  assert.throws(() => makeChunk(23525, 2));
  assert.throws(() => makeChunk(0, 601));
});

test('one continuous sequence covers every candidate without chunk backgrounds', () => {
  const { schedule, manifest } = makeFullSequence();
  assert.equal(manifest.events.length, 23526);
  assert.equal(manifest.events[0].startFrame, 48000);
  assert.equal(manifest.events[23519].startFrame, 564504000);
  assert.equal(manifest.events[23525].startFrame, 564744000);
  assert.equal(schedule.frames, 564768000);
  assert.equal(manifest.setup.length, 4);
});

test('all slices cover the catalog without gaps and each play key has its own setup', () => {
  const catalog = makeCatalog();
  const seen = new Set();
  for (let start = 0; start < catalog.length; start += 600) {
    const { schedule, manifest } = makeChunk(start, Math.min(600, catalog.length - start));
    assert.ok(schedule.frames <= 48000 * 3600);
    for (const event of manifest.events) {
      assert.equal(seen.has(event.index), false);
      seen.add(event.index);
      assert.equal(event.label, event.kind === 'chord'
        ? `${event.notation} ${event.shape} ${event.articulation}` : event.notation);
    }
  }
  assert.equal(seen.size, 23526);
  for (const index of [23520, 23521, 23522, 23525]) {
    const { schedule, manifest } = makeChunk(index, 1);
    assert.equal(manifest.setup.length, 1);
    assert.ok(schedule.midi.some(({ kind, key }) => kind === 'on' && key === 64));
    assert.equal(manifest.events[0].startFrame, 72000);
  }
});

test('CLI emits a new schedule and evaluator-compatible manifest without overwriting', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-exhaustive-'));
  try {
    const schedule = join(dir, 'schedule.json');
    const manifest = join(dir, 'manifest.json');
    const script = fileURLToPath(new URL('./exhaustive.mjs', import.meta.url));
    const run = () => spawnSync(process.execPath, [script, '69', '2', schedule, manifest], { encoding: 'utf8' });
    assert.equal(run().status, 0);
    assert.equal(JSON.parse(readFileSync(schedule)).frames, 96000);
    assert.deepEqual(JSON.parse(readFileSync(manifest)).events.map((event) => event.startFrame), [48000, 72000]);
    writeFileSync(schedule, 'keep');
    assert.notEqual(run().status, 0);
    assert.equal(readFileSync(schedule, 'utf8'), 'keep');
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
