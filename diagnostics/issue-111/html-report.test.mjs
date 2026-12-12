import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';

const cli = fileURLToPath(new URL('./html-report.mjs', import.meta.url));

test('generates a self-contained report linked to the local audio without overwriting', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-report-'));
  try {
    const manifest = join(dir, 'manifest.json');
    const report = join(dir, 'report.json');
    const audio = join(dir, 'candidate sounds.wav');
    const html = join(dir, 'report.html');
    writeFileSync(manifest, JSON.stringify({
      sampleRate: 48000, channels: 2, events: [
        { index: 0, label: 'C shape1 strumDown', notation: 'C', kind: 'chord', shape: 'shape1',
          articulation: 'strumDown', triggerMidi: 48, recognitionMidi: [0, 4, 7], startFrame: 48000 },
      ], setup: [],
    }));
    writeFileSync(report, JSON.stringify({
      sampleRate: 48000, channels: 2, thresholdDbfs: -80, events: [
        { label: 'C shape1 strumDown', startFrame: 48000, startSeconds: 1,
          durationSeconds: 0.5, rms: 0.1, rmsDbfs: -20, passed: true },
      ],
    }));
    writeFileSync(audio, '');
    const run = () => spawnSync(process.execPath, [cli, manifest, report, audio, html], { encoding: 'utf8' });
    const first = run();
    assert.equal(first.status, 0, first.stderr);
    const document = readFileSync(html, 'utf8');
    assert.match(document, /candidate%20sounds\.wav/);
    assert.match(document, /C shape1 strumDown/);
    assert.notEqual(run().status, 0);
    assert.equal(readFileSync(html, 'utf8'), document);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('rejects mismatched results rather than linking the wrong audio interval', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-report-'));
  try {
    const manifest = join(dir, 'manifest.json');
    const report = join(dir, 'report.json');
    const audio = join(dir, 'audio.wav');
    const html = join(dir, 'report.html');
    writeFileSync(manifest, JSON.stringify({ sampleRate: 48000, channels: 2,
      events: [{ label: 'C', startFrame: 48000 }] }));
    writeFileSync(report, JSON.stringify({ sampleRate: 48000, channels: 2,
      thresholdDbfs: -80, events: [{ label: 'G', startFrame: 48000 }] }));
    writeFileSync(audio, '');
    const run = spawnSync(process.execPath, [cli, manifest, report, audio, html], { encoding: 'utf8' });
    assert.notEqual(run.status, 0);
    assert.match(run.stderr, /mismatched interval at index 0/);
    assert.equal(existsSync(html), false);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
