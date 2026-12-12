import { createHash } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';
import { makeCatalog } from './exhaustive.mjs';
import { arpeggios, playKeys, triggers } from './sequence.mjs';

const catalog = makeCatalog();
const hash = (data) => createHash('sha256').update(data).digest('hex');
const quote = (value) => JSON.stringify(value);

function exclusionsFromCapture(manifestPath, reportPath) {
  const manifestBytes = readFileSync(manifestPath);
  const reportBytes = readFileSync(reportPath);
  const manifest = JSON.parse(manifestBytes);
  const report = JSON.parse(reportBytes);
  if (manifest.events.length !== catalog.length || report.events.length !== catalog.length ||
      manifest.start !== 0 || manifest.count !== catalog.length ||
      manifest.sampleRate !== 48000 || report.sampleRate !== manifest.sampleRate ||
      !Number.isFinite(report.threshold) || report.threshold <= 0) {
    throw new Error('Expected the complete capture and a valid threshold');
  }
  const excluded = [];
  for (const [index, candidate] of catalog.entries()) {
    const recorded = manifest.events[index];
    const result = report.events[index];
    for (const [key, value] of Object.entries(candidate)) {
      if (JSON.stringify(recorded[key]) !== JSON.stringify(value)) {
        throw new Error(`Candidate ${index} does not match ${key}`);
      }
    }
    if (recorded.index !== index || recorded.label !== result.label ||
        recorded.startFrame !== result.startFrame ||
        result.rmsStartFrame !== recorded.startFrame + manifest.sampleRate / 8 ||
        result.rmsFrameCount !== manifest.sampleRate / 4 || typeof result.passed !== 'boolean' ||
        !Number.isFinite(result.rms) || (result.rms >= report.threshold) !== result.passed) {
      throw new Error(`Capture result mismatch at ${index}`);
    }
    if (!result.passed) excluded.push(index);
  }
  if (excluded.length !== 2691 ||
      excluded.filter((i) => catalog[i].kind === 'chord').length !== 2688 ||
      excluded.filter((i) => catalog[i].kind === 'playKey').length !== 3) {
    throw new Error('Capture is not the approved 2691-interval exclusion set');
  }
  return { manifestSha256: hash(manifestBytes), reportSha256: hash(reportBytes), excluded };
}

function renderProfile(template, results) {
  template = template.replace(/\r\n/g, '\n');
  const excluded = new Set(results.excluded);
  if (excluded.size !== results.excluded.length || excluded.size !== 2691 ||
      [...excluded].some((i) => !Number.isInteger(i) || i < 0 || i >= catalog.length)) {
    throw new Error('Invalid release exclusion set');
  }
  const split = template.indexOf('  chordShapeKeys:');
  if (split < 0) throw new Error('Profile template has no chordShapeKeys');
  const lines = [template.slice(0, split).trimEnd()];
  lines.push('  chordShapeKeys:');
  for (let shape = 1; shape <= 5; shape++) lines.push(`    shape${shape}: ${112 + shape}`);
  lines.push('  strumKeys:');
  for (const [name, key] of [...triggers, ...arpeggios]) lines.push(`    ${name}: ${key}`);
  lines.push('  playKeyMappings:');
  for (const [name, key] of playKeys) {
    const index = catalog.findIndex((entry) => entry.kind === 'playKey' && entry.notation === name);
    if (!excluded.has(index)) lines.push(`    ${name}: ${key}`);
  }
  lines.push('  controllers:', '    autoSustain: 54', '  controllerValues:', '    autoSustainOff: 127',
    'notationMappings:', '  chords:');
  const chords = [...new Map(catalog.filter((entry) => entry.kind === 'chord')
    .map((entry) => [entry.notation, entry.recognitionMidi])).entries()];
  chords.forEach(([name], index) => lines.push(`    ${quote(name)}: chord${index}`));
  lines.push('logicalActions:', '  singleNote:', '    instrumentSelection:',
    '      method: instrumentSelectKey', '      midiNote: 40');
  chords.forEach(([, notes], index) => {
    lines.push(`  chord${index}:`, '    chordSelection:', '      method: chordRecognition',
      `      midiNotes: [${notes.join(', ')}]`, '    shapeSelection:', '      method: keySwitch', '      midiNote: 113');
  });
  lines.push('articulations:', '  normal:', '    trigger: normalKey');
  for (const [name] of [...triggers, ...arpeggios]) lines.push(`  ${name}:`, `    triggerKey: ${name}`);
  lines.push('chordAllowedShapeArticulations:');
  const byChord = new Map();
  for (const [index, entry] of catalog.entries()) {
    if (entry.kind !== 'chord' || excluded.has(index)) continue;
    if (!byChord.has(entry.notation)) byChord.set(entry.notation, new Map());
    const shapes = byChord.get(entry.notation);
    if (!shapes.has(entry.shape)) shapes.set(entry.shape, []);
    shapes.get(entry.shape).push(entry.articulation);
  }
  for (const [chord, shapes] of byChord) {
    lines.push(`  ${quote(chord)}:`);
    for (const [shape, names] of shapes) lines.push(`    ${shape}: [${names.join(', ')}]`);
  }
  return `${lines.join('\n')}\n`;
}

function checkProfile(results, profile) {
  if (renderProfile(profile, results) !== profile.replace(/\r\n/g, '\n')) {
    throw new Error('Release profile differs from exclusion data');
  }
  for (const notation of ['C', 'G']) {
    const index = catalog.findIndex((entry) => entry.kind === 'chord' && entry.notation === notation &&
      entry.shape === 'shape1' && entry.articulation === 'strumDown');
    if (index < 0 || results.excluded.includes(index)) throw new Error(`Existing ${notation} support is missing`);
  }
  console.log(`Released ${catalog.length - results.excluded.length} candidates, ${catalog.length - results.excluded.length - 2} new`);
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const [, , command, ...args] = process.argv;
  if (command === 'derive' && args.length === 3) {
    const results = exclusionsFromCapture(args[0], args[1]);
    writeFileSync(args[2], `${JSON.stringify(results, null, 2)}\n`, { flag: 'wx' });
  } else if (command === 'render' && args.length === 3) {
    const results = JSON.parse(readFileSync(args[0]));
    writeFileSync(args[2], renderProfile(readFileSync(args[1], 'utf8'), results));
  } else if (command === 'verify' && args.length === 4) {
    const derived = exclusionsFromCapture(args[0], args[1]);
    const saved = JSON.parse(readFileSync(args[2]));
    if (JSON.stringify(derived) !== JSON.stringify(saved)) throw new Error('Exclusion data differs from the capture');
    checkProfile(saved, readFileSync(args[3], 'utf8'));
  } else if (command === 'check' && args.length === 2) {
    checkProfile(JSON.parse(readFileSync(args[0])), readFileSync(args[1], 'utf8'));
  } else {
    throw new Error('Usage: release-profile.mjs derive <manifest> <report> <exclusions> | render <exclusions> <template> <output> | verify <manifest> <report> <exclusions> <profile> | check <exclusions> <profile>');
  }
}
