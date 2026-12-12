import { closeSync, existsSync, fstatSync, openSync, readFileSync, readSync, unlinkSync, writeFileSync, writeSync } from 'node:fs';
import { resolve } from 'node:path';

const [pcmPath, manifestPath, wavPath, reportPath, option] = process.argv.slice(2);
if (!pcmPath || !manifestPath || !wavPath || !reportPath ||
    (process.argv.length !== 6 && (process.argv.length !== 7 || option !== '--full-interval'))) {
  throw new Error('Usage: node evaluate.mjs <capture.f32> <manifest.json> <output.wav> <report.json> [--full-interval]');
}
const middleHalf = option !== '--full-interval';
if (resolve(wavPath) === resolve(reportPath) || existsSync(wavPath) || existsSync(reportPath)) {
  throw new Error('Output paths must be different and must not already exist');
}

const manifest = JSON.parse(readFileSync(manifestPath, 'utf8'));
const { sampleRate, channels, background, events } = manifest;
if (!Number.isSafeInteger(sampleRate) || sampleRate <= 0 || sampleRate % (middleHalf ? 8 : 2) !== 0 || channels !== 2 ||
    !background || !Array.isArray(events) || events.length === 0) {
  throw new Error('Invalid capture manifest');
}
const pcmFile = openSync(pcmPath, 'r');
const frameBytes = channels * 4;
const pcmBytes = fstatSync(pcmFile).size;
if (!Number.isSafeInteger(pcmBytes) || pcmBytes % frameBytes !== 0) throw new Error('Incomplete PCM frame');
const frameCount = pcmBytes / frameBytes;
const dataBytes = frameCount * channels * 2;
if (dataBytes + 36 > 0xffffffff) throw new Error('Capture exceeds WAV size limit');

function readExact(buffer, position) {
  let offset = 0;
  while (offset < buffer.length) {
    const bytes = readSync(pcmFile, buffer, offset, buffer.length - offset, position + offset);
    if (bytes === 0) throw new Error('Incomplete PCM frame');
    offset += bytes;
  }
}

function rms(startFrame, count) {
  if (!Number.isSafeInteger(startFrame) || !Number.isSafeInteger(count) ||
      startFrame < 0 || count <= 0 || startFrame + count > frameCount) {
    throw new Error('Audio interval outside capture');
  }
  const pcm = Buffer.alloc(count * frameBytes);
  readExact(pcm, startFrame * frameBytes);
  let sum = 0;
  for (let i = 0; i < count * channels; i++) {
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
  const intervalFrames = sampleRate / 2;
  if (!Number.isSafeInteger(event.startFrame) || event.startFrame < 0 ||
      event.startFrame + intervalFrames > frameCount) throw new Error('Audio interval outside capture');
  const rmsStartFrame = event.startFrame + (middleHalf ? sampleRate / 8 : 0);
  const rmsFrameCount = middleHalf ? sampleRate / 4 : intervalFrames;
  const value = rms(rmsStartFrame, rmsFrameCount);
  return {
    label: event.label,
    startFrame: event.startFrame,
    startSeconds: event.startFrame / sampleRate,
    durationSeconds: 0.5,
    rmsStartFrame,
    rmsFrameCount,
    rms: value,
    rmsDbfs: value === 0 ? null : 20 * Math.log10(value),
    passed: value >= threshold,
  };
});

const header = Buffer.alloc(44);
header.write('RIFF', 0);
header.writeUInt32LE(dataBytes + 36, 4);
header.write('WAVEfmt ', 8);
header.writeUInt32LE(16, 16);
header.writeUInt16LE(1, 20);
header.writeUInt16LE(channels, 22);
header.writeUInt32LE(sampleRate, 24);
header.writeUInt32LE(sampleRate * channels * 2, 28);
header.writeUInt16LE(channels * 2, 32);
header.writeUInt16LE(16, 34);
header.write('data', 36);
header.writeUInt32LE(dataBytes, 40);
const report = {
  sampleRate,
  channels,
  background,
  backgroundRms,
  backgroundRmsDbfs: backgroundRms === 0 ? null : 20 * Math.log10(backgroundRms),
  threshold,
  thresholdDbfs: 20 * Math.log10(threshold),
  events: results,
  limitations: middleHalf
    ? 'RMS uses the middle half of each candidate interval. Previous-event tails and noise can still be present, and short transients may be missed; RMS does not verify onset, pitch, or chord tones.'
    : 'RMS can include previous-event tails and noise; it does not verify individual onset, pitch, or chord tones.',
};
let wavFile;
let created = false;
try {
  wavFile = openSync(wavPath, 'wx');
  created = true;
  const writeAll = (buffer) => {
    let offset = 0;
    while (offset < buffer.length) {
      const written = writeSync(wavFile, buffer, offset, buffer.length - offset);
      if (written === 0) throw new Error('Could not write WAV');
      offset += written;
    }
  };
  writeAll(header);
  for (let position = 0; position < pcmBytes; position += 1024 * 1024) {
    const pcm = Buffer.alloc(Math.min(1024 * 1024, pcmBytes - position));
    readExact(pcm, position);
    const wav = Buffer.alloc(pcm.length / 2);
    for (let i = 0; i < pcm.length / 4; i++) {
      const sample = pcm.readFloatLE(i * 4);
      if (!Number.isFinite(sample)) throw new Error('Non-finite PCM sample');
      wav.writeInt16LE(Math.round(Math.max(-1, Math.min(1, sample)) * (sample < 0 ? 32768 : 32767)), i * 2);
    }
    writeAll(wav);
  }
  closeSync(wavFile);
  wavFile = undefined;
  writeFileSync(reportPath, `${JSON.stringify(report, null, 2)}\n`, { flag: 'wx' });
} catch (error) {
  if (wavFile !== undefined) closeSync(wavFile);
  if (created) unlinkSync(wavPath);
  throw error;
} finally {
  closeSync(pcmFile);
}
