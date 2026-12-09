import { existsSync, readFileSync, writeFileSync } from 'node:fs';
import { resolve } from 'node:path';

const [pcmPath, manifestPath, wavPath, reportPath] = process.argv.slice(2);
if (!pcmPath || !manifestPath || !wavPath || !reportPath || process.argv.length !== 6) {
  throw new Error('Usage: node evaluate.mjs <capture.f32> <manifest.json> <output.wav> <report.json>');
}
if (resolve(wavPath) === resolve(reportPath) || existsSync(wavPath) || existsSync(reportPath)) {
  throw new Error('Output paths must be different and must not already exist');
}

const manifest = JSON.parse(readFileSync(manifestPath, 'utf8'));
const { sampleRate, channels, background, events } = manifest;
if (!Number.isSafeInteger(sampleRate) || sampleRate <= 0 || sampleRate % 2 !== 0 || channels !== 2 ||
    !background || !Array.isArray(events) || events.length === 0) {
  throw new Error('Invalid capture manifest');
}
const pcm = readFileSync(pcmPath);
const frameBytes = channels * 4;
if (pcm.length % frameBytes !== 0) throw new Error('Incomplete PCM frame');
const frameCount = pcm.length / frameBytes;

function rms(startFrame, count) {
  if (!Number.isSafeInteger(startFrame) || !Number.isSafeInteger(count) ||
      startFrame < 0 || count <= 0 || startFrame + count > frameCount) {
    throw new Error('Audio interval outside capture');
  }
  let sum = 0;
  for (let i = startFrame * channels; i < (startFrame + count) * channels; i++) {
    const sample = pcm.readFloatLE(i * 4);
    if (!Number.isFinite(sample)) throw new Error('Non-finite PCM sample');
    sum += sample * sample;
  }
  return Math.sqrt(sum / (count * channels));
}

const backgroundRms = rms(background.startFrame, background.frameCount);
const threshold = Math.max(backgroundRms * 10 ** (6 / 20), 10 ** (-80 / 20));
const results = events.map((event) => {
  if (typeof event.label !== 'string' || !event.label) throw new Error('Invalid event label');
  const value = rms(event.startFrame, sampleRate / 2);
  return {
    label: event.label,
    startFrame: event.startFrame,
    startSeconds: event.startFrame / sampleRate,
    durationSeconds: 0.5,
    rms: value,
    rmsDbfs: value === 0 ? null : 20 * Math.log10(value),
    passed: value >= threshold,
  };
});

const wav = Buffer.alloc(44 + frameCount * channels * 2);
wav.write('RIFF', 0);
wav.writeUInt32LE(wav.length - 8, 4);
wav.write('WAVEfmt ', 8);
wav.writeUInt32LE(16, 16);
wav.writeUInt16LE(1, 20);
wav.writeUInt16LE(channels, 22);
wav.writeUInt32LE(sampleRate, 24);
wav.writeUInt32LE(sampleRate * channels * 2, 28);
wav.writeUInt16LE(channels * 2, 32);
wav.writeUInt16LE(16, 34);
wav.write('data', 36);
wav.writeUInt32LE(wav.length - 44, 40);
for (let i = 0; i < frameCount * channels; i++) {
  const sample = pcm.readFloatLE(i * 4);
  if (!Number.isFinite(sample)) throw new Error('Non-finite PCM sample');
  wav.writeInt16LE(Math.round(Math.max(-1, Math.min(1, sample)) * (sample < 0 ? 32768 : 32767)), 44 + i * 2);
}
const report = {
  sampleRate,
  channels,
  background,
  backgroundRms,
  backgroundRmsDbfs: backgroundRms === 0 ? null : 20 * Math.log10(backgroundRms),
  threshold,
  thresholdDbfs: 20 * Math.log10(threshold),
  events: results,
  limitations: 'RMS can include previous-event tails and noise; it does not verify individual onset, pitch, or chord tones.',
};
writeFileSync(wavPath, wav, { flag: 'wx' });
writeFileSync(reportPath, `${JSON.stringify(report, null, 2)}\n`, { flag: 'wx' });
