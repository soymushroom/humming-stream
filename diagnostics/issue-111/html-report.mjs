import { readFileSync, statSync, writeFileSync } from 'node:fs';
import { basename, dirname, resolve } from 'node:path';

const [manifestPath, reportPath, audioPath, outputPath] = process.argv.slice(2);
if (process.argv.length !== 6) {
  throw new Error('Usage: node html-report.mjs <manifest.json> <report.json> <audio.wav> <report.html>');
}
if (dirname(resolve(audioPath)).toLowerCase() !== dirname(resolve(outputPath)).toLowerCase()) {
  throw new Error('The audio and HTML must be in the same directory');
}
if (!statSync(audioPath).isFile()) throw new Error('Audio path must be a file');
const manifest = JSON.parse(readFileSync(manifestPath, 'utf8'));
const report = JSON.parse(readFileSync(reportPath, 'utf8'));
if (!Number.isSafeInteger(manifest.sampleRate) || manifest.sampleRate <= 0 ||
    manifest.sampleRate !== report.sampleRate || manifest.channels !== report.channels ||
    !Array.isArray(manifest.events) || !Array.isArray(report.events) ||
    manifest.events.length === 0 || manifest.events.length !== report.events.length ||
    !Number.isFinite(report.thresholdDbfs)) {
  throw new Error('Invalid or incompatible manifest and report');
}
for (let i = 0; i < manifest.events.length; i++) {
  const m = manifest.events[i];
  const r = report.events[i];
  const hasRmsWindow = r.rmsStartFrame !== undefined || r.rmsFrameCount !== undefined;
  if (typeof m.label !== 'string' || m.label !== r.label ||
      !Number.isSafeInteger(m.startFrame) || m.startFrame < 0 || m.startFrame !== r.startFrame ||
      r.startSeconds !== m.startFrame / manifest.sampleRate ||
      !Number.isFinite(r.durationSeconds) || r.durationSeconds <= 0 ||
      (hasRmsWindow && (!Number.isSafeInteger(r.rmsStartFrame) || !Number.isSafeInteger(r.rmsFrameCount) ||
        r.rmsFrameCount <= 0 || r.rmsStartFrame < m.startFrame ||
        r.rmsStartFrame + r.rmsFrameCount > m.startFrame + r.durationSeconds * manifest.sampleRate)) ||
      !Number.isFinite(r.rms) || r.rms < 0 ||
      !(r.rmsDbfs === null || Number.isFinite(r.rmsDbfs)) || typeof r.passed !== 'boolean') {
    throw new Error(`Invalid or mismatched interval at index ${i}`);
  }
}
const json = JSON.stringify({ manifest, report, audio: encodeURIComponent(basename(audioPath)) })
  .replace(/</g, '\\u003c').replace(/\u2028/g, '\\u2028').replace(/\u2029/g, '\\u2029');
const template = readFileSync(new URL('./html-report-template.html', import.meta.url), 'utf8');
writeFileSync(outputPath, template.replace('<!--REPORT_DATA-->', () => json), { flag: 'wx' });
