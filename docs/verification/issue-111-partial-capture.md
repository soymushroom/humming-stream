# Issue #111: partial audio capture

This is a partial diagnostic, not completion of the full candidate evaluation
or permission to release new candidates. On 2026-12-10 a copy of the active
saved state was rendered through Kontakt 8 VST3 8.14.1. The source copy's
SHA-256 hash was unchanged; the capture copy's hash afterwards matched it.
Hummingbird version, patch identity, and equality with factory defaults remain
unconfirmed. Kontakt logged one `PresetSlotManager::selectSlot` error and
19,864 `VirtualUnlock` errors.

The 25.5-second stereo WAV, MIDI schedule, interval manifest, raw PCM, trace,
and per-interval report are in the local project directory
`projects/issue-111-audio-86a4f5c2`. The sequence covers C and G with shape 1,
Gm and G9sus4 with shape 2, eight strum triggers for each, six C shape 1
Arpeggio Keys, Gm shape 2 string 5, and six Play Keys. Setup notes before Hold Keys overlap their
quarter-note intervals so the preceding note ends while the key is held.
The same 10 ms chord stage gap is used throughout. The recording uses a copied
saved state, not a confirmed factory-default state.

The first 0.5 seconds are background. Background RMS was zero; the threshold
was -80 dBFS. Of 45 measured 0.5-second candidate intervals, 43 met the
threshold; `pickingNoise` at 23.5 seconds and `mutedBrushNoise` at 24.0 seconds
had zero RMS and failed. The complete start-time mapping and values are in
`manifest.json` and `report.json`. Other chords, shape combinations, and
unidentified recognition assignments were not evaluated.

RMS can include previous-event tails and noise and does not prove each event
started or sounded. It does not judge pitch or chord tones. No new capability
is released: this capture has failures, incomplete coverage, unexplained plugin
errors, and an unverified state.
