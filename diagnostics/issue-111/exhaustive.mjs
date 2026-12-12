import { existsSync, writeFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { arpeggios, playKeys, triggers } from './sequence.mjs';

const sampleRate = 48000;
const quarter = sampleRate / 2;
const roots = ['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B'];
const types = [
  ['', [0, 4, 7]], ['m', [0, 3, 7]], ['7', [0, 4, 10]], ['m7', [0, 3, 10]],
  ['maj7', [0, 4, 11]], ['9', [0, 2, 4, 10]], ['m9', [0, 2, 3, 10]], ['maj9', [0, 2, 11]],
  ['add9', [0, 2, 7]], ['sus4', [0, 5, 7]], ['dim7', [0, 3, 6, 9]], ['aug', [0, 4, 8]],
  [' RUSH', [0, 1, 3, 4]], ['7(b5)', [0, 4, 6]], ['m7(b5)', [0, 3, 6, 10]],
  ['7(#5)', [0, 4, 8, 10]], ['6', [0, 4, 9]], ['m6', [0, 3, 9]],
  ['6(9)', [0, 2, 4, 9]], ['m6(9)', [0, 2, 3, 9]], ['mMaj7', [0, 3, 11]],
  ['7(b9)', [0, 1, 4]], ['7(#9)', [0, 3, 4]], ['madd9', [0, 2, 3, 7]],
  ['7sus4', [0, 5, 10]], ['dim', [0, 3, 6]], ['m11', [0, 3, 5, 10]],
  ['9sus4', [0, 2, 5, 10]],
];

export function makeCatalog() {
  const result = [];
  for (const [suffix, offsets] of types) {
    for (const [root, rootName] of roots.entries()) {
      for (let shape = 1; shape <= 5; shape++) {
        for (const [articulation, triggerMidi] of [...triggers, ...arpeggios]) {
          result.push({
            kind: 'chord', notation: rootName + suffix, recognitionMidi: offsets.map((offset) => root + offset),
            shape: `shape${shape}`, shapeMidi: 112 + shape, articulation, triggerMidi,
            evidence: 'manual-derived-candidate',
          });
        }
      }
    }
  }
  for (const [notation, triggerMidi] of playKeys) {
    result.push({ kind: 'playKey', notation, triggerMidi, evidence: 'manual-derived-candidate' });
  }
  return result;
}

export function makeChunk(start, count) {
  const catalog = makeCatalog();
  if (!Number.isSafeInteger(start) || !Number.isSafeInteger(count) ||
      start < 0 || count < 1 || count > 600 || start + count > catalog.length) {
    throw new Error('Invalid candidate range; count must be between 1 and 600');
  }
  return makeRange(catalog, start, count);
}

export function makeFullSequence() {
  const catalog = makeCatalog();
  return makeRange(catalog, 0, catalog.length);
}

function makeRange(catalog, start, count) {
  const midi = [];
  const events = [];
  const setup = [];
  let onset = sampleRate;
  const emit = (frame, kind, key) => midi.push({ frame, kind, key });
  for (const [offset, candidate] of catalog.slice(start, start + count).entries()) {
    const index = start + offset;
    if (candidate.kind === 'chord') {
      for (const key of candidate.recognitionMidi) emit(onset - 960, 'on', key);
      for (const key of candidate.recognitionMidi) emit(onset - 480, 'off', key);
      emit(onset - 480, 'on', candidate.shapeMidi);
      emit(onset, 'off', candidate.shapeMidi);
    } else {
      const needsHold = ['fingerReleaseFretNoise', 'glissDown', 'fretPositionChangeNoise'].includes(candidate.notation);
      if (needsHold || candidate.notation === 'repeatSameNote') {
        emit(onset - 2400, 'on', 40);
        emit(onset, 'off', 40);
        emit(onset, 'on', 64);
        emit(onset + (needsHold ? quarter + quarter / 2 : quarter), 'off', 64);
        setup.push({ label: `E3 before ${candidate.notation}`, startFrame: onset, candidateIndex: index });
        onset += quarter;
      }
    }
    emit(onset, 'on', candidate.triggerMidi);
    emit(onset + quarter, 'off', candidate.triggerMidi);
    const label = candidate.kind === 'chord'
      ? `${candidate.notation} ${candidate.shape} ${candidate.articulation}` : candidate.notation;
    events.push({ ...candidate, index, label, startFrame: onset });
    onset += quarter;
  }
  midi.sort((a, b) => a.frame - b.frame);
  return {
    schedule: { sampleRate, frames: onset, midi },
    manifest: {
      sampleRate, channels: 2, background: { startFrame: 0, frameCount: quarter },
      totalCandidates: catalog.length, start, count, events, setup,
      limitations: 'Unverified recognition octave, shape applicability, string availability and saved settings; no publication is implied.',
    },
  };
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  if (process.argv.length === 5 && process.argv[2] === '--all') {
    const [, , , schedulePath, manifestPath] = process.argv;
    if (resolve(schedulePath) === resolve(manifestPath) || existsSync(schedulePath) || existsSync(manifestPath)) {
      throw new Error('Output paths must be new and distinct');
    }
    const { schedule, manifest } = makeFullSequence();
    writeFileSync(schedulePath, `${JSON.stringify(schedule)}\n`, { flag: 'wx' });
    writeFileSync(manifestPath, `${JSON.stringify(manifest, null, 2)}\n`, { flag: 'wx' });
    process.exit(0);
  }
  if (process.argv.length !== 6) {
    throw new Error('Usage: node exhaustive.mjs --all <schedule.json> <manifest.json> OR <start-index> <count> <schedule.json> <manifest.json>');
  }
  const [, , start, count, schedulePath, manifestPath] = process.argv;
  if (!/^\d+$/.test(start) || !/^\d+$/.test(count) || resolve(schedulePath) === resolve(manifestPath) ||
      existsSync(schedulePath) || existsSync(manifestPath)) {
    throw new Error('Invalid range or output paths; outputs must be new and distinct');
  }
  const { schedule, manifest } = makeChunk(Number(start), Number(count));
  writeFileSync(schedulePath, `${JSON.stringify(schedule)}\n`, { flag: 'wx' });
  writeFileSync(manifestPath, `${JSON.stringify(manifest, null, 2)}\n`, { flag: 'wx' });
}
