# Issue #100: chord stage-gap decision

## Decision

Use `chordStageGapMs: 10` for the bundled Hummingbird profile. Keep the
single-note `stageGapMs` at 50 ms. The user selected 10 ms after listening to
the audition pack and reporting no audible gap-dependent difference. This is
an operational choice, not a finding that 10 ms is the minimum safe or
successful interval.

## Listening record

The user listened to all 90 clips in the audition pack. Candidate responses
matched the supplied chord labels and transition conditions. The user did not
hear a difference attributable to the tested gaps and chose 10 ms rather than
0 ms. Confidence, shape, and strum direction were intentionally excluded from
the questions, so those properties were not independently judged by listening.

The GUI showed a shape different from the 100 ms comparison at 0 ms; the
10/25/50/100 ms displays matched that comparison. This is a display observation
after playback, not proof of the internal state at trigger time or the shape
of the rendered sound. Earlier isolated audio analysis could not independently
classify the Hybrid strum cases to the acceptance standard. Therefore neither
the listening nor the display establishes a verified common minimum, the
correctness of every voicing, or the strum direction.

## Implementation boundary

The ordered MIDI actions are unchanged. With the selected 10 ms interval,
chord-recognition NoteOn events remain at -20 ms, recognition NoteOff and shape
NoteOn events at -10 ms, and the trigger at 0 ms. The single-note selection
remains at -50 ms. Automated tests verify those offsets through the bundled
profile converter and verify that playback start and waiting-append scheduling
use those offsets. At 180 BPM, the score-write validator accepts a 20.83 ms
chord spacing and rejects a 10.42 ms spacing for the 20 ms selection sequence.
These automated checks do not verify Kontakt sound or hardware behavior.

The decision applies only to the bundled C/G, shape 1, down-strum profile. It
does not generalize to other patches, chords, shapes, articulations, or
unmeasured settings. After the user selected 10 ms, Issue #94 was narrowed to
that operating point rather than searching for a minimum across gaps. Its
limited listening and GUI findings are recorded separately; they do not prove
every Hybrid voice, trigger-time shape, or strum direction.
