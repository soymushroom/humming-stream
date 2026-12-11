# Issue #111: exhaustive candidate capture plan

This is a capture plan, not an audio result or a publication decision. The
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
note-on. Each chunk has an initial second of silence, the first half of which
is used as background. Four Play Keys require an extra 0.5-second setup.

## Generating chunks

From the worktree root, for example:

```powershell
node diagnostics\issue-111\exhaustive.mjs 0 600 schedule-000.json manifest-000.json
```

The arguments are the zero-based start index, count (1–600), and two distinct
new output paths. Repeat for starts 600, 1200, ..., 23400; the final count is
126. No existing output is overwritten. Each schedule can be supplied to
`chord_measure` using its `--sequence` option, and the corresponding manifest
to `diagnostics\issue-108\evaluate.mjs`. Each capture and evaluation must use
new output paths. Each manifest includes its global indices, local frame
positions, full candidate details, setup and background range.

The 40 chunks contain about 3 hours 16 minutes 45 seconds of captured audio
including chunk backgrounds and setup, plus the capture host's 60-second
warm-up per invocation. Separate invocations restart the plugin and do not
establish uninterrupted playback across chunk boundaries. Combining their
audio or producing a unified time-indexed report is **not implemented**. Thus
this plan alone does not satisfy #111's one-file continuous-audio requirement.
A suitable continuous capture/streaming evaluation or a separately justified
assembly strategy still needs to be implemented and verified before the full
capture.

## Evaluation and release boundary

Retain the original settings and record the plugin version and capture state;
factory-default equivalence remains unconfirmed. The existing evaluator reports
RMS against the greater of background +6 dB and -80 dBFS for each candidate,
but previous-event tails and noise can satisfy that threshold. It does not
verify an onset, pitch, or chord tones. Do not treat a silent inapplicable
string as a proven failure or an audible tail as proof of the intended note.

No new capability is published by this plan. #111 remains open and its draft
PR remains unmerged until the capture, all applicable evaluation, state
verification and publication conditions are resolved.
