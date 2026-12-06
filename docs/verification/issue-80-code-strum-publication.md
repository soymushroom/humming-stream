# Issue #80: Hummingbird code and strum publication gate

## Decision

The bundled profile continues to publish only single-note Normal Key labels
`E3–C7`. Its chord, chord-shape, and Strum Key maps remain empty, so no chord
symbol or strum articulation is currently available through the host/MCP API.

Existing hardware records identify **C major** and **G major**, shape 1, and
down-strum as candidates, but they do not justify enabling them in the current
profile: those runs used a 100 ms stage gap, while the bundled profile now uses
50 ms. The 50 ms hardware comparison covered single-note selections, not chord
recognition or strumming. No Kontakt process was available in the current
session to recheck these candidates at the bundled timing. Do not infer that
the 50 ms chord sequence works from the single-note timing results.

The connected MCP capability snapshot during this review reported
`singleNoteRange: E3–C7`, no chords, and only the `normal` articulation. It did
not identify the Kontakt or Hummingbird version or settings, so this is an API
snapshot, not hardware-verification evidence.

## Reusable hardware evidence

The historical production runs are recorded in
[Issue #3's key/chord verification](issue-3-hummingbird-key-chord.md) and its
[production follow-up](issue-3-production-comparison.md). They used Windows,
Kontakt 8 Player 8.14.1, Hummingbird 1.26, and the displayed
`Hummingbird_stereo` patch. The displayed patch name was not independently
matched to an NKI file. Runs used copies of the saved plugin state and private
candidate profiles; the source patch was not saved, and the original state
hash remained unchanged.

For the production follow-up, common settings were MIDI channel 1, velocity
100, stage gap 100 ms, CC 24 = 0, CC 54 = 127, 48 kHz stereo rendering, and
120 BPM. Each chord case used a fresh 4/4 measure at offset 0/1 with duration
2/1. Selection NoteOn(s) were sent 200 ms before the trigger; selection
NoteOff(s) and shape 1 (MIDI 113 / F7) were sent 100 ms before it; shape
NoteOff and down-strum (MIDI 48 / C2) were sent at the trigger; strum NoteOff
followed one second later. The recorded recognition inputs and observations
were:

| Candidate | Recognition inputs | Recorded observation |
| --- | --- | --- |
| C major | 0, 4, 7 | Finite, nonzero PCM; prominent components included 130.79, 196.20, 330.17, and 392.09 Hz. |
| G major | 7, 11, 14 | Finite, nonzero PCM; prominent components included 99.28, 145.92, 196.52, 247.28, 294.03, and 392.24 Hz. |

These are limited observations, not proof of every string, voicing, or
single-note/chord pitch alignment. The earlier diagnostic also compared
User Chord candidates 32 and 25 with and without shape 1, but did not establish
their arbitrary root mapping or independently establish the initial shape.
The later GUI-correlated run associated 32 and 25 with User Chord 1 and 2,
respectively, without establishing arbitrary roots or other User Chord
settings.

## Keep unpublished pending

- Rechecking C major and G major with the current 50 ms profile timing, or
  otherwise establishing a configuration whose chord timing matches the
  recorded 100 ms runs.
- Confirming any additional chord symbols, User Chord root mappings, shapes,
  or strum articulations. In particular, strum-up, muted strums, and shapes
  other than shape 1 have no approval from these records.
- Recording the exact target versions, patch/settings, MIDI sequence, and
  observations for any newly verified combination before adding it to the
  profile.
