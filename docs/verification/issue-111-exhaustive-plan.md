# Issue #111: exhaustive candidate capture

This describes the capture procedure, not a publication decision. The
existing 45-event partial capture is documented separately in
`issue-111-partial-capture.md`.

## Candidate selection

The generator includes all 28 documented recognition patterns in
`docs/research/issue-111-recognition-midi-sources.md` for all 12 roots, all five
shape keys, all eight Strum Keys and all six Arpeggio Keys: 23,520 combinations.
It adds the six independent Play Keys, for 23,526 candidates. A representative
preceding note is scheduled where a Play Key requires one. Selection does not
depend on a previous hardware or audio test.

These are candidates, not 23,526 confirmed playable combinations. Recognition
MIDI uses one derived low-octave input per root and pattern; optional notes and
other octave placements are not enumerated. The manual's dim7 diagrams include
a labeling inconsistency, as documented in the source inventory. Available
shapes and strings depend on the mapping: for example, the manual explicitly
notes that some arpeggio strings can be silent. Consequently silence is not
automatically an instrument failure, and RMS alone cannot determine
applicability. User Chords, ordinary Normal Keys, FX and CC-controlled
techniques are not part of this candidate set.

Every candidate interval is 0.5 seconds at 120 BPM. Chord selections use the
same 10 ms gap between recognition note-off and shape note-off / articulation
note-on. Each sequence has an initial second of silence, the first half of which
is used as background. Four Play Keys require an extra 0.5-second setup.

## Continuous capture

Generate the complete continuous schedule and corresponding manifest in new
paths from the worktree root:

```powershell
node diagnostics\issue-111\exhaustive.mjs --all schedule.json manifest.json
```

Supply the schedule to `chord_measure` using its `--sequence` option, then pass
its `.f32` PCM and the manifest to `diagnostics\issue-108\evaluate.mjs`.
By default this evaluates the middle half of each quarter-note interval
(0.125–0.375 seconds after onset), while retaining the complete WAV:

```powershell
node diagnostics\issue-108\evaluate.mjs capture.f32 manifest.json candidates.wav report.json
```

For historical comparisons only, `--full-interval` restores the old RMS window.
Reports generated from historical data retain their original RMS window.

Each capture and evaluation must use new output paths. The manifest includes global
indices, frame positions, candidate details, setup and background range.
This sequence is approximately 3 hours 16 minutes 6 seconds, plus the capture
host's 60-second warm-up. It produces approximately 4.52 GB of float PCM and
2.26 GB of WAV. The host writes sequence PCM on a bounded background queue;
if the writer cannot keep up, the capture fails rather than silently dropping
samples. The evaluator processes PCM in bounded pieces.

The generated WAV is one file from one invocation, not an assembly of
independently captured chunks. Check the capture's exit status and evaluation
report before treating it as complete. A failed or interrupted capture can
leave partial PCM; do not treat it as a valid result. The host renders samples
in order but does not measure real-time audio-device underruns.

## Optional chunk diagnostics

For shorter independent diagnostics, for example:

```powershell
node diagnostics\issue-111\exhaustive.mjs 0 600 schedule-000.json manifest-000.json
```

The arguments are the zero-based start index, count (1–600), and two distinct
new output paths. Repeat for starts 600, 1200, ..., 23400; the final count is
126. No existing output is overwritten.

The 40 chunks contain about 3 hours 16 minutes 45 seconds of captured audio
including chunk backgrounds and setup, plus the capture host's 60-second
warm-up per invocation. Separate invocations restart the plugin and do not
establish uninterrupted playback across chunk boundaries; they are not a
substitute for the continuous capture.

## Evaluation and release boundary

Retain the original settings and record the plugin version and capture state;
factory-default equivalence remains unconfirmed. The existing evaluator reports
RMS against the greater of background +6 dB and -80 dBFS for each candidate.
The middle-half window reduces but does not eliminate previous-event tails or
noise, and may miss short transients. The HTML report can play the RMS window,
the complete candidate interval, or surrounding context. RMS does not
verify an onset, pitch, or chord tones. Do not treat a silent inapplicable
string as a proven failure or an audible tail as proof of the intended note.

The user adopted this capture's middle-half RMS results as the publication
source of truth: publish the passing candidates and exclude the failures. The
user also accepted the unconfirmed instrument version, patch identity and
factory-default equivalence as documented limitations rather than release
blockers. See [the capture record](issue-111-exhaustive-capture.md) for the
counts, sampled MCP playback and limitations.
