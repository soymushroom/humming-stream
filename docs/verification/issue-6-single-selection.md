# Issue #6: single-note selection timing

Status: partial. This checks two single notes in one plugin state; it does not
establish general chord mappings or mixed playback. Later score-driven
integration is recorded separately below.

On Windows, Kontakt 8 Player 8.14.1 and Hummingbird 1.26 were loaded from the
same temporary plugin state described in `issue-4-auto-sustain.md`. The JUCE
host rendered at 48 kHz, 512 samples, two channels, MIDI channel 1, with no OS
audio device. CC 54 was 127, CC 24 was 0, and NoteOn velocity was 100.

After at least 60 seconds of rendering, a major Instrument Select key (MIDI 28)
was pressed and released. Then E1 (MIDI 40, single-note no-legato) was pressed
100 ms before the target note. At the target onset, E1 NoteOff was sent before
the target NoteOn at the same sample offset. Hummingbird key labels E3 (MIDI 64) and G3 (MIDI 67)
were each held for one second in separate trials; the major key was selected
again before each single-note selection. The E3 trial began at 61 seconds and
the G3 trial at 73 seconds. Between them the diagnostic also played a C chord
using recognition and Strum. No source instrument or NKI was saved.

Compared with a separate run of the same state and audio setup where E1 was
pressed 200 ms and released 100 ms before each target onset, the interleaved
stereo PCM from 0.1 to 0.9 seconds after onset was bit-identical for each of
the two notes. Selection from 0.3 seconds before the target onset was silent;
the RMS from 0.2 to 1.0 seconds after the target NoteOff was zero in each
trial. These observations support the tested 100 ms ordering for E3 and G3
only, not a minimum reliable gap or other instrument configurations. The
exact earlier reference sequence did not include the extra major selection.

Kontakt emitted a `PresetSlotManager` message and approximately 27,000
`VirtualUnlock` error 158 messages at shutdown; their cause and effect remain
unknown. The MIDI was injected directly, not by the score scheduler.

## Production follow-up and adopted-value evidence

The [score/save/restore experiment](issue-8-score-save-cycle.md) verifies the
private scientific E2-to-input-64 mapping through the production scheduler,
including restored replay. The [same-process comparison](issue-3-production-comparison.md)
records subsequent chord selections, GUI names and PCM with the same copied state.

| Fixed value | Evidence and scope |
| --- | --- |
| Channel 1 / velocity 100 / stage gap 100ms | Original direct-input procedure and production score follow-ups |
| Single-note selection 40 | GUI no-legato assignment, the original ordering comparison and E2 score replay |
| CC24 = 0 | Fixed Hybrid setup in the original and production procedures |
| CC54 = 127 | Auto Sustain comparison and score-driven NoteOff / release observations |
| E2 input 64 | Isolated periodicity, saved-state replay and the later same-process comparison; no range inference |

The converter's ordering, shape/trigger timing, one-strum-per-trigger and unsupported
notation tests use explicit synthetic fixtures. The 100ms chord pre-roll defect
discovered in production composition is addressed by PR #41, not by changing
the converter's MIDI order. Unadopted keys, roots, shapes and mixed playback
remain separate release limits; candidate 72 is not an accepted C3 mapping.
