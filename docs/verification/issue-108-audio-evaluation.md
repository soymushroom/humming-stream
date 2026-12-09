# Issue #108: Hummingbird audio evaluation

## Candidate sources and limits

The source is the [official Hummingbird manual](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf).
The key labels below use its octave convention, not scientific pitch notation.
Numeric MIDI values other than those explicitly numbered in the manual are
converted from that convention. These are documented defaults, not proof of
the current saved plugin settings or of successful playback.

| Candidate | Default keys | Manual pages |
| --- | --- | --- |
| Chord type examples | major E0, minor D#0, 7th G0, add9 D0, sus4 F0 | 18 |
| Shape / string | F7–A7: shapes 1–5; A#7: string 1 | 25 |
| Full strum | C2 down, C#2 up | 22 |
| Muted strum | D2 down, D#2 up | 22 |
| Strings 4–6 strum | F#2 down, G#2 up | 22 |
| Strings 1–3 strum | A#2 down, C#3 up | 22 |
| Arpeggio | E2, F2, G2, A2, B2, C3: strings 6–1 | 16, 23 |
| Play Keys | F1 finger-release/fret noise; F#1 Gliss Down; G1 fret/position-change noise; G#1 picking noise; A1 muted brush noise; A#1 repeat same note | 24 |

User Chord is excluded. The complete default chord-type assignments and chord
recognition intervals require reading the manual's diagrams; the extracted
text is incomplete. Which shape, string, or trigger combinations apply to each
chord is also not established by this table. The manual's chord-recognition
range descriptions differ; do not infer missing mappings. See
[the detailed source review](../research/hummingbird-chord-recognition-selection.md)
and [manual notes](../research/prominy-hummingbird.md).

The historical Kontakt 8 Player 8.14.1 / Hummingbird 1.26 observation used
C/G, shape 1, full down. It does not establish that the current state has all
factory defaults. The plugin assignments are customizable, and neither a
nonzero audio result nor a saved-state hash proves their values.

## Pilot capture

The diagnostic uses a copy of an existing saved state and does not save it.
It sends CC 54 = 127 and CC 24 = 0, waits for loading, then captures 2.5 seconds
of stereo float PCM at 48 kHz. C and G start at 1.0 and 1.5 seconds of the
capture, respectively, and each lasts one quarter note at 120 BPM. Selection
is 20 ms before each trigger, shape selection 10 ms before it. This is the
shared chord interval, not a per-chord interval test.

Build the existing chord diagnostic with its CMake project and an existing JUCE
checkout, then invoke its `--quarter-chords` mode with the Kontakt VST3 path,
the copied state, and a new CSV path. It writes the trace and a sibling
`.f32` file without overwriting existing files. After capture, run:

```powershell
node diagnostics\issue-108\evaluate.mjs <capture.csv.f32> diagnostics\issue-108\quarter-chords.json <output.wav> <report.json>
```

The WAV is 16-bit stereo PCM. The JSON report records each labeled start,
the RMS of its 0.5-second interval, and its result. Background RMS is measured
over the first 0.5 seconds of the capture; the threshold is the greater of
background RMS + 6 dB and -80 dBFS. A zero RMS is represented by `null` in dBFS.
Non-finite samples and intervals outside the capture are rejected. The output
paths must be new; never overwrite existing project or user files.

RMS does not prove that the current event sounded: a preceding release tail or
noise can mask a failed trigger. It does not establish pitch, chord tones, or
the exact sound of any technique. The pilot neither approves new candidates nor
proves that the current saved settings match the factory defaults.

## Local pilot observation

On 2026-12-09, the diagnostic rendered a copy of the active project's saved
state with Kontakt VST3 8.14.1 on Windows. The original state matched the copy
before and after the run. The current Hummingbird version, patch identity, and
whether its settings match factory defaults were not independently confirmed.
Background RMS was zero, giving a -80 dBFS threshold; the C and G intervals
measured -22.12 and -20.80 dBFS, respectively, and passed that threshold.
The diagnostic exited successfully, but Kontakt logged a
`PresetSlotManager::selectSlot` error and `VirtualUnlock` errors. These remain
unexplained and are not evidence that the plugin configuration is correct.
The local WAV and report are kept with the private diagnostic capture, not in
the repository. No acoustic judgment was performed.
