# Represent Natural Harmonics as a single-note technique

The Hummingbird manual places Natural Harmonics in its broad FX Instruments family, but the score models a pitched note with an input-key range, not a numbered FX trigger. Represent it as `kind: "singleNote"` with `articulation: "naturalHarmonics"` and note-label notation, while keeping the instrument-selection MIDI key in the profile; this distinguishes it from FX1 and preserves the single-note score shape.

## Considered option

Using `kind: "fx"` with numeric input-key notation would mirror the manual's instrument-family heading, but would make a pitched Normal Key note use the FX event form and obscure its E3–A6 note range.
