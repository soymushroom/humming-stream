import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';

const cli = fileURLToPath(new URL('./evaluate.mjs', import.meta.url));

test('writes a listenable WAV and reports each quarter note against the noise floor', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-evaluate-'));
  try {
    const raw = Buffer.alloc(48000 * 2 * 2 * 4);
    for (let frame = 48000; frame < 96000; frame++) {
      const value = frame < 72000 ? 0.1 : 0;
      raw.writeFloatLE(value, frame * 8);
      raw.writeFloatLE(value, frame * 8 + 4);
    }
    const pcm = join(dir, 'capture.f32');
    const manifest = join(dir, 'manifest.json');
    const wav = join(dir, 'capture.wav');
    const report = join(dir, 'report.json');
    writeFileSync(pcm, raw);
    writeFileSync(
      manifest,
      JSON.stringify({
        sampleRate: 48000,
        channels: 2,
        background: { startFrame: 0, frameCount: 24000 },
        events: [
          { label: 'C', startFrame: 48000 },
          { label: 'G', startFrame: 72000 },
        ],
      }),
    );
    const run = spawnSync(process.execPath, [cli, pcm, manifest, wav, report], { encoding: 'utf8' });
    assert.equal(run.status, 0, run.stderr);
    const result = JSON.parse(readFileSync(report, 'utf8'));
    assert.equal(result.thresholdDbfs, -80);
    assert.deepEqual(result.events.map(({ label, passed }) => ({ label, passed })), [
      { label: 'C', passed: true },
      { label: 'G', passed: false },
    ]);
    assert.equal(result.events[0].startSeconds, 1);
    assert.ok(Math.abs(result.events[0].rmsDbfs + 20) < 0.001);
    const audio = readFileSync(wav);
    assert.equal(audio.toString('ascii', 0, 4), 'RIFF');
    assert.equal(audio.toString('ascii', 8, 12), 'WAVE');
    assert.equal(audio.readUInt32LE(24), 48000);
    assert.equal(audio.readUInt32LE(40), 96000 * 2 * 2);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('requires a quarter note to exceed the measured background by 6 dB', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-evaluate-'));
  try {
    const raw = Buffer.alloc(72000 * 2 * 4);
    for (let frame = 0; frame < 72000; frame++) {
      const value = frame < 24000 ? 0.01 : frame < 48000 ? 0.015 : 0.025;
      raw.writeFloatLE(value, frame * 8);
      raw.writeFloatLE(value, frame * 8 + 4);
    }
    const pcm = join(dir, 'capture.f32');
    const manifest = join(dir, 'manifest.json');
    const report = join(dir, 'report.json');
    writeFileSync(pcm, raw);
    writeFileSync(manifest, JSON.stringify({
      sampleRate: 48000,
      channels: 2,
      background: { startFrame: 0, frameCount: 24000 },
      events: [{ label: 'quiet', startFrame: 24000 }, { label: 'loud', startFrame: 48000 }],
    }));
    const run = spawnSync(process.execPath, [cli, pcm, manifest, join(dir, 'out.wav'), report], { encoding: 'utf8' });
    assert.equal(run.status, 0, run.stderr);
    const result = JSON.parse(readFileSync(report, 'utf8'));
    assert.ok(Math.abs(result.thresholdDbfs + 34) < 0.001);
    assert.deepEqual(result.events.map(({ passed }) => passed), [false, true]);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('does not create an audio file when the report already exists', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-evaluate-'));
  try {
    const pcm = join(dir, 'capture.f32');
    const manifest = join(dir, 'manifest.json');
    const wav = join(dir, 'out.wav');
    const report = join(dir, 'report.json');
    writeFileSync(pcm, Buffer.alloc(48000 * 2 * 4));
    writeFileSync(manifest, JSON.stringify({
      sampleRate: 48000,
      channels: 2,
      background: { startFrame: 0, frameCount: 24000 },
      events: [{ label: 'C', startFrame: 24000 }],
    }));
    writeFileSync(report, 'keep');
    const run = spawnSync(process.execPath, [cli, pcm, manifest, wav, report], { encoding: 'utf8' });
    assert.notEqual(run.status, 0);
    assert.equal(readFileSync(report, 'utf8'), 'keep');
    assert.equal(existsSync(wav), false);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('rejects non-finite samples rather than reporting a misleading result', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-evaluate-'));
  try {
    const raw = Buffer.alloc(48000 * 2 * 4);
    raw.writeFloatLE(NaN, 24000 * 8);
    const pcm = join(dir, 'capture.f32');
    const manifest = join(dir, 'manifest.json');
    const wav = join(dir, 'out.wav');
    const report = join(dir, 'report.json');
    writeFileSync(pcm, raw);
    writeFileSync(manifest, JSON.stringify({
      sampleRate: 48000,
      channels: 2,
      background: { startFrame: 0, frameCount: 24000 },
      events: [{ label: 'C', startFrame: 24000 }],
    }));
    const run = spawnSync(process.execPath, [cli, pcm, manifest, wav, report], { encoding: 'utf8' });
    assert.notEqual(run.status, 0);
    assert.match(run.stderr, /Non-finite PCM sample/);
    assert.equal(existsSync(wav), false);
    assert.equal(existsSync(report), false);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('evaluates a candidate spanning a processing boundary', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-evaluate-'));
  try {
    const raw = Buffer.alloc(160000 * 8);
    for (let frame = 120000; frame < 144000; frame++) {
      raw.writeFloatLE(0.1, frame * 8);
      raw.writeFloatLE(0.1, frame * 8 + 4);
    }
    const pcm = join(dir, 'capture.f32');
    const manifest = join(dir, 'manifest.json');
    const wav = join(dir, 'capture.wav');
    const report = join(dir, 'report.json');
    writeFileSync(pcm, raw);
    writeFileSync(manifest, JSON.stringify({
      sampleRate: 48000, channels: 2, background: { startFrame: 0, frameCount: 24000 },
      events: [{ label: 'boundary', startFrame: 120000 }],
    }));
    const run = spawnSync(process.execPath, [cli, pcm, manifest, wav, report], { encoding: 'utf8' });
    assert.equal(run.status, 0, run.stderr);
    const result = JSON.parse(readFileSync(report, 'utf8'));
    assert.equal(result.events[0].passed, true);
    assert.ok(Math.abs(result.events[0].rmsDbfs + 20) < 0.001);
    assert.equal(readFileSync(wav).readInt16LE(44 + 120000 * 4), 3277);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('removes incomplete output if an unmeasured sample is non-finite', () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-evaluate-'));
  try {
    const raw = Buffer.alloc(80000 * 8);
    raw.writeFloatLE(NaN, 79000 * 8);
    const pcm = join(dir, 'capture.f32');
    const manifest = join(dir, 'manifest.json');
    const wav = join(dir, 'capture.wav');
    const report = join(dir, 'report.json');
    writeFileSync(pcm, raw);
    writeFileSync(manifest, JSON.stringify({
      sampleRate: 48000, channels: 2, background: { startFrame: 0, frameCount: 24000 },
      events: [{ label: 'C', startFrame: 24000 }],
    }));
    const run = spawnSync(process.execPath, [cli, pcm, manifest, wav, report], { encoding: 'utf8' });
    assert.notEqual(run.status, 0);
    assert.match(run.stderr, /Non-finite PCM sample/);
    assert.equal(existsSync(wav), false);
    assert.equal(existsSync(report), false);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
