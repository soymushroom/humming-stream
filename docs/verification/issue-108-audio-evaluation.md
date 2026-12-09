# Issue #108: Hummingbird audio evaluation

## Candidate sources and limits

The source is the [official Hummingbird manual](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf).
The key labels below use its octave convention, not scientific pitch notation.
Numeric MIDI values other than those explicitly numbered in the manual are
converted from that convention. These are documented defaults, not proof of
the current saved plugin settings or of successful playback.

| Candidate | Default keys | Manual pages |
| --- | --- | --- |
| Shape / string | F7–A7 (113–117): shapes 1–5; A#7 (118): string 1 | 25 |
| Full strum | C2 (48) down, C#2 (49) up | 22 |
| Muted strum | D2 (50) down, D#2 (51) up | 22 |
| Strings 4–6 strum | F#2 (54) down, G#2 (56) up | 22 |
| Strings 1–3 strum | A#2 (58) down, C#3 (61) up | 22 |
| Arpeggio | E2, F2, G2, A2, B2, C3 (52, 53, 55, 57, 59, 60): strings 6–1 | 16, 23 |
| Play Keys | F1 (29) finger-release/fret noise; F#1 (30) Gliss Down; G1 (31) fret/position-change noise; G#1 (32) picking noise; A1 (33) muted brush noise; A#1 (34) repeat same note | 24 |

User Chord is excluded. Which shape, string, or trigger combinations apply to
each chord is not established by this table. The manual's chord-recognition
range descriptions differ; do not infer missing mappings. See
[the detailed source review](../research/hummingbird-chord-recognition-selection.md)
and [manual notes](../research/prominy-hummingbird.md).

### Chord recognition candidates

The following non-User Chord types and interval descriptions are listed on
manual pages 110–123. Intervals are relative to the root; parentheses indicate
tones the manual says may be omitted. The key-switch column records the
corresponding assigned instrument on page 18 where identifiable. Two types
have no corresponding assigned key listed there; recognition is a separate
selection method. `RUSH` uses a recognition pattern, not the chord's actual
notes. The interval names do not establish which octave placement the current
plugin accepts, nor that each candidate has been played successfully. To
convert these key labels to MIDI numbers, the manual's convention is
`12 * (octave + 2) + semitone`, with C as semitone 0.

| Type | Recognition intervals | Default instrument select | Page |
| --- | --- | --- | --- |
| major | root, major 3rd, 5th | E0 | 110 |
| minor | root, minor 3rd, 5th | D#0 | 110 |
| 7th | root, major 3rd, minor 7th, (5th) | G0 | 111 |
| m7 | root, minor 3rd, minor 7th, (5th) | F#0 | 111 |
| maj7 | root, major 3rd, major 7th, (5th) | B-1 | 112 |
| 9th | root, 2nd, major 3rd, minor 7th, (5th) | A#-1 | 112 |
| m9 | root, 2nd, minor 3rd, minor 7th, (5th) | A-1 | 113 |
| maj9 | root, 2nd, major 7th, (3rd, 5th) | G#-1 | 113 |
| add9 | root, 2nd, 5th | D0 | 114 |
| sus4 | root, 4th, 5th | F0 | 114 |
| dim7 | root, minor 3rd, diminished 5th, diminished 7th | G-1 | 115 |
| aug | root, major 3rd, augmented 5th | F#-1 | 115 |
| RUSH | root, minor 2nd, minor 3rd, major 3rd | F-1 | 116 |
| 7(b5) | root, major 3rd, flat 5th, (minor 7th) | E-1 | 116 |
| m7(b5) | root, minor 3rd, flat 5th, minor 7th | D#-1 | 117 |
| 7(#5) | root, major 3rd, sharp 5th, minor 7th | D-1 | 117 |
| 6th | root, major 3rd, 6th, (5th) | C#-1 | 118 |
| m6 | root, minor 3rd, 6th, (5th) | C-1 | 118 |
| 6(9) | root, 2nd, major 3rd, 6th, (5th) | B-2 | 119 |
| m6(9) | root, 2nd, minor 3rd, 6th, (5th) | A#-2 | 119 |
| mMaj7 | root, minor 3rd, major 7th, (5th) | A-2 | 120 |
| 7(b9) | root, flat 2nd, major 3rd, (5th, minor 7th) | G#-2: flat9 | 120 |
| 7(#9) | root, sharp 2nd, major 3rd, (5th, minor 7th) | G-2: sharp9 | 121 |
| madd9 | root, 2nd, minor 3rd, 5th | F#-2 | 121 |
| 7sus4 | root, 4th, minor 7th, (5th) | F-2 | 122 |
| dim | root, minor 3rd, diminished 5th | E-2 | 122 |
| m11 | root, minor 3rd, 4th, minor 7th, (5th) | not listed | 123 |
| 9sus4 | root, 2nd, 4th, minor 7th, (5th) | not listed | 123 |

Page 18 also lists default instrument-select assignments for single-note,
harmonics, octave, and FX instruments, and unassigned dyads. Their mapping to
independent score events and the applicability of their combinations remain
outside this pilot. The complete set of applicable chord/shape/trigger
combinations and settings of the current saved state remain unconfirmed.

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
