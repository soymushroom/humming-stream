import { test } from 'node:test';
import { strict as assert } from 'node:assert';
import { makeSequence } from './sequence.mjs';

test('quarter-note candidates use the shared selection gap and retain prerequisites', () => {
  const { schedule, manifest } = makeSequence();
  assert.equal(manifest.events.length, 45);
  assert.deepEqual(manifest.events[0], { label: 'C shape1 strumDown', startFrame: 48000 });
  assert.deepEqual(schedule.midi.slice(0, 3).map((event) => [event.frame, event.kind, event.key]), [
    [47040, 'on', 0], [47040, 'on', 4], [47040, 'on', 7],
  ]);
  const gliss = manifest.events.find((event) => event.label === 'glissDown');
  assert.ok(schedule.midi.some((event) => event.frame === gliss.startFrame && event.kind === 'on' && event.key === 30));
  assert.ok(schedule.midi.some((event) => event.frame === gliss.startFrame + 12000 && event.kind === 'off' && event.key === 64));
  assert.equal(manifest.setup.length, 4);
  const active = new Set();
  for (const event of schedule.midi) {
    if (event.kind === 'on') {
      assert.equal(active.has(event.key), false, `overlapping key ${event.key}`);
      active.add(event.key);
    } else {
      assert.equal(active.delete(event.key), true, `unmatched note-off ${event.key}`);
    }
  }
  assert.equal(active.size, 0);
});
