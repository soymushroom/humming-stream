import { spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { test } from 'node:test';
import assert from 'node:assert/strict';

const chromePath = 'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe';
const cli = fileURLToPath(new URL('./html-report.mjs', import.meta.url));
const wait = (milliseconds) => new Promise((resolve) => setTimeout(resolve, milliseconds));

test('heatmap shows each chord shape and articulation result and filters without aggregating', {
  skip: !existsSync(chromePath) && 'Chrome is not installed at the standard Windows path',
  timeout: 30000,
}, async () => {
  const dir = mkdtempSync(join(tmpdir(), 'humming-heatmap-'));
  const profile = join(dir, 'profile');
  const manifestPath = join(dir, 'manifest.json');
  const reportPath = join(dir, 'report.json');
  const audioPath = join(dir, 'audio.wav');
  const outputPath = join(dir, 'report.html');
  const specifications = [
    ['C', 'shape1', 'strumDown', -20, true],
    ['C', 'shape2', 'strumDown', null, false],
    ['C', 'shape1', 'arpeggioString6', -30, true],
    ['G', 'shape1', 'strumDown', -90, false],
  ];
  const events = specifications.map(([notation, shape, articulation], index) => ({
    index, notation, shape, articulation, kind: 'chord', triggerMidi: 48, shapeMidi: 113,
    recognitionMidi: [0, 4, 7], label: `${notation} ${shape} ${articulation}`,
    startFrame: (index + 1) * 24000,
  }));
  const results = specifications.map(([, , , rmsDbfs, passed], index) => ({
    label: events[index].label, startFrame: events[index].startFrame, startSeconds: (index + 1) / 2,
    durationSeconds: 0.5, rms: rmsDbfs === null ? 0 : 10 ** (rmsDbfs / 20), rmsDbfs, passed,
  }));
  writeFileSync(manifestPath, JSON.stringify({ sampleRate: 48000, channels: 2, events, setup: [] }));
  writeFileSync(reportPath, JSON.stringify({ sampleRate: 48000, channels: 2, thresholdDbfs: -80, events: results }));
  const wav = Buffer.alloc(44 + 48000 * 3 * 4);
  wav.write('RIFF', 0); wav.writeUInt32LE(wav.length - 8, 4); wav.write('WAVEfmt ', 8);
  wav.writeUInt32LE(16, 16); wav.writeUInt16LE(1, 20); wav.writeUInt16LE(2, 22);
  wav.writeUInt32LE(48000, 24); wav.writeUInt32LE(192000, 28); wav.writeUInt16LE(4, 32);
  wav.writeUInt16LE(16, 34); wav.write('data', 36); wav.writeUInt32LE(wav.length - 44, 40);
  writeFileSync(audioPath, wav);
  const generated = spawnSync(process.execPath, [cli, manifestPath, reportPath, audioPath, outputPath], { encoding: 'utf8' });
  assert.equal(generated.status, 0, generated.stderr);
  const chrome = spawn(chromePath, ['--headless=new', '--disable-gpu', '--mute-audio',
    '--no-first-run', '--remote-debugging-port=0', `--user-data-dir=${profile}`, 'about:blank'], { stdio: 'ignore' });
  let socket;
  try {
    let port;
    for (let i = 0; i < 100 && !port; i++) {
      try { port = Number(readFileSync(join(profile, 'DevToolsActivePort'), 'utf8').split('\n')[0]); } catch {}
      if (!port) await wait(100);
    }
    assert.ok(port, 'Chrome did not start');
    const targets = await (await fetch(`http://127.0.0.1:${port}/json`)).json();
    socket = new WebSocket(targets.find((target) => target.type === 'page').webSocketDebuggerUrl);
    await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });
    let id = 0;
    const pending = new Map();
    socket.onmessage = ({ data }) => {
      const message = JSON.parse(data);
      if (pending.has(message.id)) {
        const { resolve, reject } = pending.get(message.id);
        pending.delete(message.id);
        message.error ? reject(new Error(message.error.message)) : resolve(message.result);
      }
    };
    const send = (method, params = {}) => new Promise((resolve, reject) => {
      const requestId = ++id;
      pending.set(requestId, { resolve, reject });
      socket.send(JSON.stringify({ id: requestId, method, params }));
    });
    const evaluate = async (expression) => {
      const result = await send('Runtime.evaluate', { expression, returnByValue: true });
      if (result.exceptionDetails) throw new Error(JSON.stringify(result.exceptionDetails));
      return result.result.value;
    };
    await send('Page.enable');
    await send('Page.navigate', { url: pathToFileURL(outputPath).href });
    let ready = false;
    for (let i = 0; i < 100 && !ready; i++) {
      try { ready = await evaluate("document.querySelector('#summary')?.textContent.includes('4 区間')"); } catch {}
      if (!ready) await wait(100);
    }
    assert.ok(ready, 'Report did not render');
    assert.equal(await evaluate("document.querySelectorAll('#heatmap-rows tr').length"), 3);
    assert.match(await evaluate("document.querySelector('#heatmap-rows [data-index=\"0\"]').textContent"), /-20\.00.*以上/);
    assert.match(await evaluate("document.querySelector('#heatmap-rows [data-index=\"1\"]').textContent"), /−∞.*未達/);
    assert.match(await evaluate("document.querySelector('#heatmap-rows [data-index=\"3\"]').textContent"), /-90\.00.*未達/);
    const point = await evaluate(`(() => {
      const button = document.querySelector('#heatmap-rows [data-index="1"]');
      button.scrollIntoView();
      const box = button.getBoundingClientRect();
      return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
    })()`);
    await send('Input.dispatchMouseEvent', { type: 'mousePressed', ...point, button: 'left', clickCount: 1 });
    await send('Input.dispatchMouseEvent', { type: 'mouseReleased', ...point, button: 'left', clickCount: 1 });
    await wait(1500);
    assert.match(await evaluate("document.querySelector('#detail').textContent"), /C shape2 strumDown/);
    const playback = await evaluate("({ time: document.querySelector('#audio').currentTime, paused: document.querySelector('#audio').paused, message: document.querySelector('#playback').textContent })");
    assert.ok(playback.time > 1 && playback.time < 1.7, `Unexpected playback time: ${playback.time}`);
    assert.equal(playback.paused, true);
    assert.doesNotMatch(playback.message, /再生できません/);
    await evaluate("document.querySelector('#shape').value='shape2'; document.querySelector('#shape').dispatchEvent(new Event('change'))");
    assert.equal(await evaluate("document.querySelectorAll('#heatmap-rows tr').length"), 1);
    assert.match(await evaluate("document.querySelector('#heatmap-rows tr').textContent"), /C.*shape2/);
    await evaluate("document.querySelector('#status').value='pass'; document.querySelector('#status').dispatchEvent(new Event('change'))");
    assert.equal(await evaluate("document.querySelectorAll('#heatmap-rows tr').length"), 0);
  } finally {
    socket?.close();
    chrome.kill();
    if (chrome.exitCode === null) await new Promise((resolve) => chrome.once('exit', resolve));
    rmSync(dir, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
  }
});
