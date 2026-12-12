# Issue #111: root-specific chord-recognition MIDI (manual-derived)

Source: [Prominy Hummingbird English user manual](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf), pp.28, 30, 38, 110–123 and 132. User Chords and dyads are outside #111.

The table expands all 28 documented chord-recognition types across 12 roots (336 pairs). Every cell gives one **derived MIDI input candidate**, not a separately numbered MIDI example from the manual and not a hardware result. The manual's diagrams show pitch relationships but do not label absolute octaves. For a uniform example, the root is placed at C-2 through B-2 (MIDI 0–11); all other required notes are above it in the same relative octave. This convention is a choice, not a guarantee of accepted octave placement. All listed numbers are within the narrower C-2–E0 range described on p.30. Page 16 describes the Instrument Select key range through E1, so do not equate the two statements without qualification.

Not every expanded pair has its own unambiguous diagram: the p.115 dim7
section includes a diagram labeled D#sus4 and does not show a G#dim7 diagram.
The G#dim7 cell below follows the section's written interval rule; it is not
transcribed from a G#dim7 diagram.

Each cell omits the notes explicitly described as optional in the corresponding manual entry; it is one input per chord, not an enumeration of every optional-note or octave variation. RUSH is an instrument recognition pattern, not a claim about sounding chord tones (p.116). MIDI note numbering uses p.132. C major `[0,4,7]` and G major `[7,11,14]` also have historical observations. The p.28 G9sus4 example `[7,9,12,17]` matches this table; p.28 Gm `[19,22,26]` is an alternative one octave higher than this table's `[7,10,14]`. None of that verifies all other cells or the current saved state.

`–` in other documentation means a default Instrument Select key is not listed; it does not mean recognition notes are missing here. Names such as sus2, 11, 13, maj11 and m13 are not included because no corresponding recognition pattern was identified in pp.110–123. This is not a comprehensive list of all possible musical chord names. This document lists candidates; the [capture record](../verification/issue-111-exhaustive-capture.md) describes the adopted RMS-based release boundary.

## MIDI inputs

Column headers are roots; each row's type and root name the chord, e.g. the 7th row under C# is C#7. Commas separate simultaneous note numbers.

| Type (manual page) | C | C# | D | D# | E | F | F# | G | G# | A | A# | B |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| major (p.110) | 0,4,7 | 1,5,8 | 2,6,9 | 3,7,10 | 4,8,11 | 5,9,12 | 6,10,13 | 7,11,14 | 8,12,15 | 9,13,16 | 10,14,17 | 11,15,18 |
| minor (p.110) | 0,3,7 | 1,4,8 | 2,5,9 | 3,6,10 | 4,7,11 | 5,8,12 | 6,9,13 | 7,10,14 | 8,11,15 | 9,12,16 | 10,13,17 | 11,14,18 |
| 7th (p.111) | 0,4,10 | 1,5,11 | 2,6,12 | 3,7,13 | 4,8,14 | 5,9,15 | 6,10,16 | 7,11,17 | 8,12,18 | 9,13,19 | 10,14,20 | 11,15,21 |
| m7 (p.111) | 0,3,10 | 1,4,11 | 2,5,12 | 3,6,13 | 4,7,14 | 5,8,15 | 6,9,16 | 7,10,17 | 8,11,18 | 9,12,19 | 10,13,20 | 11,14,21 |
| maj7 (p.112) | 0,4,11 | 1,5,12 | 2,6,13 | 3,7,14 | 4,8,15 | 5,9,16 | 6,10,17 | 7,11,18 | 8,12,19 | 9,13,20 | 10,14,21 | 11,15,22 |
| 9th (p.112) | 0,2,4,10 | 1,3,5,11 | 2,4,6,12 | 3,5,7,13 | 4,6,8,14 | 5,7,9,15 | 6,8,10,16 | 7,9,11,17 | 8,10,12,18 | 9,11,13,19 | 10,12,14,20 | 11,13,15,21 |
| m9 (p.113) | 0,2,3,10 | 1,3,4,11 | 2,4,5,12 | 3,5,6,13 | 4,6,7,14 | 5,7,8,15 | 6,8,9,16 | 7,9,10,17 | 8,10,11,18 | 9,11,12,19 | 10,12,13,20 | 11,13,14,21 |
| maj9 (p.113) | 0,2,11 | 1,3,12 | 2,4,13 | 3,5,14 | 4,6,15 | 5,7,16 | 6,8,17 | 7,9,18 | 8,10,19 | 9,11,20 | 10,12,21 | 11,13,22 |
| add9 (p.114) | 0,2,7 | 1,3,8 | 2,4,9 | 3,5,10 | 4,6,11 | 5,7,12 | 6,8,13 | 7,9,14 | 8,10,15 | 9,11,16 | 10,12,17 | 11,13,18 |
| sus4 (p.114) | 0,5,7 | 1,6,8 | 2,7,9 | 3,8,10 | 4,9,11 | 5,10,12 | 6,11,13 | 7,12,14 | 8,13,15 | 9,14,16 | 10,15,17 | 11,16,18 |
| dim7 (p.115) | 0,3,6,9 | 1,4,7,10 | 2,5,8,11 | 3,6,9,12 | 4,7,10,13 | 5,8,11,14 | 6,9,12,15 | 7,10,13,16 | 8,11,14,17 | 9,12,15,18 | 10,13,16,19 | 11,14,17,20 |
| aug (p.115) | 0,4,8 | 1,5,9 | 2,6,10 | 3,7,11 | 4,8,12 | 5,9,13 | 6,10,14 | 7,11,15 | 8,12,16 | 9,13,17 | 10,14,18 | 11,15,19 |
| RUSH (p.116) | 0,1,3,4 | 1,2,4,5 | 2,3,5,6 | 3,4,6,7 | 4,5,7,8 | 5,6,8,9 | 6,7,9,10 | 7,8,10,11 | 8,9,11,12 | 9,10,12,13 | 10,11,13,14 | 11,12,14,15 |
| 7(b5) (p.116) | 0,4,6 | 1,5,7 | 2,6,8 | 3,7,9 | 4,8,10 | 5,9,11 | 6,10,12 | 7,11,13 | 8,12,14 | 9,13,15 | 10,14,16 | 11,15,17 |
| m7(b5) (p.117) | 0,3,6,10 | 1,4,7,11 | 2,5,8,12 | 3,6,9,13 | 4,7,10,14 | 5,8,11,15 | 6,9,12,16 | 7,10,13,17 | 8,11,14,18 | 9,12,15,19 | 10,13,16,20 | 11,14,17,21 |
| 7(#5) (p.117) | 0,4,8,10 | 1,5,9,11 | 2,6,10,12 | 3,7,11,13 | 4,8,12,14 | 5,9,13,15 | 6,10,14,16 | 7,11,15,17 | 8,12,16,18 | 9,13,17,19 | 10,14,18,20 | 11,15,19,21 |
| 6th (p.118) | 0,4,9 | 1,5,10 | 2,6,11 | 3,7,12 | 4,8,13 | 5,9,14 | 6,10,15 | 7,11,16 | 8,12,17 | 9,13,18 | 10,14,19 | 11,15,20 |
| m6 (p.118) | 0,3,9 | 1,4,10 | 2,5,11 | 3,6,12 | 4,7,13 | 5,8,14 | 6,9,15 | 7,10,16 | 8,11,17 | 9,12,18 | 10,13,19 | 11,14,20 |
| 6(9) (p.119) | 0,2,4,9 | 1,3,5,10 | 2,4,6,11 | 3,5,7,12 | 4,6,8,13 | 5,7,9,14 | 6,8,10,15 | 7,9,11,16 | 8,10,12,17 | 9,11,13,18 | 10,12,14,19 | 11,13,15,20 |
| m6(9) (p.119) | 0,2,3,9 | 1,3,4,10 | 2,4,5,11 | 3,5,6,12 | 4,6,7,13 | 5,7,8,14 | 6,8,9,15 | 7,9,10,16 | 8,10,11,17 | 9,11,12,18 | 10,12,13,19 | 11,13,14,20 |
| mMaj7 (p.120) | 0,3,11 | 1,4,12 | 2,5,13 | 3,6,14 | 4,7,15 | 5,8,16 | 6,9,17 | 7,10,18 | 8,11,19 | 9,12,20 | 10,13,21 | 11,14,22 |
| 7(b9) (p.120) | 0,1,4 | 1,2,5 | 2,3,6 | 3,4,7 | 4,5,8 | 5,6,9 | 6,7,10 | 7,8,11 | 8,9,12 | 9,10,13 | 10,11,14 | 11,12,15 |
| 7(#9) (p.121) | 0,3,4 | 1,4,5 | 2,5,6 | 3,6,7 | 4,7,8 | 5,8,9 | 6,9,10 | 7,10,11 | 8,11,12 | 9,12,13 | 10,13,14 | 11,14,15 |
| madd9 (p.121) | 0,2,3,7 | 1,3,4,8 | 2,4,5,9 | 3,5,6,10 | 4,6,7,11 | 5,7,8,12 | 6,8,9,13 | 7,9,10,14 | 8,10,11,15 | 9,11,12,16 | 10,12,13,17 | 11,13,14,18 |
| 7sus4 (p.122) | 0,5,10 | 1,6,11 | 2,7,12 | 3,8,13 | 4,9,14 | 5,10,15 | 6,11,16 | 7,12,17 | 8,13,18 | 9,14,19 | 10,15,20 | 11,16,21 |
| dim (p.122) | 0,3,6 | 1,4,7 | 2,5,8 | 3,6,9 | 4,7,10 | 5,8,11 | 6,9,12 | 7,10,13 | 8,11,14 | 9,12,15 | 10,13,16 | 11,14,17 |
| m11 (p.123) | 0,3,5,10 | 1,4,6,11 | 2,5,7,12 | 3,6,8,13 | 4,7,9,14 | 5,8,10,15 | 6,9,11,16 | 7,10,12,17 | 8,11,13,18 | 9,12,14,19 | 10,13,15,20 | 11,14,16,21 |
| 9sus4 (p.123) | 0,2,5,10 | 1,3,6,11 | 2,4,7,12 | 3,5,8,13 | 4,6,9,14 | 5,7,10,15 | 6,8,11,16 | 7,9,12,17 | 8,10,13,18 | 9,11,14,19 | 10,12,15,20 | 11,13,16,21 |

## Semitone offsets used

For each row, add the offsets below to the column root MIDI (C=0 through B=11). Optional tones are omitted.

| Type | Offsets |
| --- | --- |
| major | 0, 4, 7 |
| minor | 0, 3, 7 |
| 7th | 0, 4, 10 |
| m7 | 0, 3, 10 |
| maj7 | 0, 4, 11 |
| 9th | 0, 2, 4, 10 |
| m9 | 0, 2, 3, 10 |
| maj9 | 0, 2, 11 |
| add9 | 0, 2, 7 |
| sus4 | 0, 5, 7 |
| dim7 | 0, 3, 6, 9 |
| aug | 0, 4, 8 |
| RUSH | 0, 1, 3, 4 |
| 7(b5) | 0, 4, 6 |
| m7(b5) | 0, 3, 6, 10 |
| 7(#5) | 0, 4, 8, 10 |
| 6th | 0, 4, 9 |
| m6 | 0, 3, 9 |
| 6(9) | 0, 2, 4, 9 |
| m6(9) | 0, 2, 3, 9 |
| mMaj7 | 0, 3, 11 |
| 7(b9) | 0, 1, 4 |
| 7(#9) | 0, 3, 4 |
| madd9 | 0, 2, 3, 7 |
| 7sus4 | 0, 5, 10 |
| dim | 0, 3, 6 |
| m11 | 0, 3, 5, 10 |
| 9sus4 | 0, 2, 5, 10 |
