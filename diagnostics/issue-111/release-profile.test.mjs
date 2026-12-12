import { strict as assert } from 'node:assert';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmdirSync, unlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

test('release check verifies the profile against all approved and excluded candidates', () => {
  const script = fileURLToPath(new URL('./release-profile.mjs', import.meta.url));
  const exclusions = fileURLToPath(new URL('./release-exclusions.json', import.meta.url));
  const profile = fileURLToPath(new URL('../../vst-host-server/instruments/hummingbird.yaml', import.meta.url));
  const run = (path) => spawnSync(process.execPath, [script, 'check', exclusions, path], { encoding: 'utf8' });
  const result = run(profile);
  assert.equal(result.status, 0, result.stderr);
  assert.match(result.stdout, /Released 20835 candidates, 20833 new/);

  const directory = mkdtempSync(join(tmpdir(), 'humming-release-'));
  const changed = join(directory, 'profile.yaml');
  try {
    const text = readFileSync(profile, 'utf8');
    writeFileSync(changed, text.replace('midiNote: 113', 'midiNote: 114'));
    assert.notEqual(run(changed).status, 0);
  } finally {
    unlinkSync(changed);
    rmdirSync(directory);
  }
});
