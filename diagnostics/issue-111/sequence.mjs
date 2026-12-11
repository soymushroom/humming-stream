import { writeFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

const sampleRate = 48000;
const quarter = sampleRate / 2;
const chords = [
  ['C', [0, 4, 7], 1],
  ['G', [7, 11, 14], 1],
  ['Gm', [19, 22, 26], 2],
  ['G9sus4', [7, 9, 12, 17], 2],
];
export const triggers = [
  ['strumDown', 48], ['strumUp', 49], ['mutedStrumDown', 50], ['mutedStrumUp', 51],
  ['lowerStringsDown', 54], ['lowerStringsUp', 56], ['upperStringsDown', 58], ['upperStringsUp', 61],
];
export const arpeggios = [
  ['arpeggioString6', 52], ['arpeggioString5', 53], ['arpeggioString4', 55],
  ['arpeggioString3', 57], ['arpeggioString2', 59], ['arpeggioString1', 60],
];
export const playKeys = [
  ['fingerReleaseFretNoise', 29], ['glissDown', 30], ['fretPositionChangeNoise', 31],
  ['pickingNoise', 32], ['mutedBrushNoise', 33], ['repeatSameNote', 34],
];

export function makeSequence() {
  const midi = [];
  const events = [];
  const setup = [];
  let onset = sampleRate;
  const emit = (frame, kind, key) => midi.push({ frame, kind, key });
  for (const [chord, notes, shape] of chords) {
    const chordTriggers = chord === 'C' ? [...triggers, ...arpeggios] :
      chord === 'Gm' ? [...triggers, arpeggios[1]] : triggers;
    for (const [articulation, trigger] of chordTriggers) {
      for (const key of notes) emit(onset - 960, 'on', key);
      for (const key of notes) emit(onset - 480, 'off', key);
      emit(onset - 480, 'on', 112 + shape);
      emit(onset, 'off', 112 + shape);
      emit(onset, 'on', trigger);
      emit(onset + quarter, 'off', trigger);
      events.push({ label: `${chord} shape${shape} ${articulation}`, startFrame: onset });
      onset += quarter;
    }
  }
  for (let i = 0; i < playKeys.length; i++) {
    const [label, key] = playKeys[i];
    if (i < 3 || i === 5) {
      emit(onset - 2400, 'on', 40);
      emit(onset, 'off', 40);
      emit(onset, 'on', 64);
      emit(onset + (i < 3 ? quarter + quarter / 2 : quarter), 'off', 64);
      setup.push({ label: `E3 before ${label}`, startFrame: onset });
      onset += quarter;
    }
    emit(onset, 'on', key);
    emit(onset + quarter, 'off', key);
    events.push({ label, startFrame: onset });
    onset += quarter;
  }
  midi.sort((a, b) => a.frame - b.frame);
  return {
    schedule: { sampleRate, frames: onset, midi },
    manifest: {
      sampleRate, channels: 2, background: { startFrame: 0, frameCount: quarter },
      events, setup,
    },
  };
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  if (process.argv.length !== 4) throw new Error('Usage: node sequence.mjs <schedule.json> <manifest.json>');
  const { schedule, manifest } = makeSequence();
  writeFileSync(process.argv[2], `${JSON.stringify(schedule)}\n`, { flag: 'wx' });
  writeFileSync(process.argv[3], `${JSON.stringify(manifest, null, 2)}\n`, { flag: 'wx' });
}
