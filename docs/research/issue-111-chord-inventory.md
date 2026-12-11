# Issue #111: Hummingbird chord inventory

## Scope and evidence

Issue #111 asks for continuous 120 BPM quarter-note audio evaluation of
identifiable non-User Chord combinations using the factory-default settings.
New candidates are released only if every enumerated target passes. A copied
saved state has not been confirmed to match those defaults; the partial
45-interval capture had two silent Play Key intervals. This inventory does not
establish that any new candidate is playable or eligible for publication.

The primary source is the [official English Hummingbird manual][manual].
Page numbers below are PDF pages. Page 18 lists default Instrument Select
keys; pages 110–123 show chord-recognition patterns. These are **different
selection methods**: a single Instrument Select MIDI key is not a complete
root-specific chord-recognition MIDI input. The manual's key labels use
`C-2 = MIDI 0`; the numbers below are converted using page 132. Assignments
are customizable and the current saved state has not been verified.

## Chord types and documented default selection keys

The following 28 types appear in the recognition section. Intervals below are
transcribed from the existing [issue #108 inventory][issue108];
the diagrams on pp.110, 114 and 123 were additionally inspected, but the
remaining diagrams have not each been visually rechecked for this inventory.
`R` is the root; parentheses denote notes the manual says may be omitted.
Recognition intervals specify note relationships, not confirmed absolute MIDI
octave placements. `—` means no corresponding default Instrument Select key
was found on p.18, not that chord recognition is unsupported.

| Type | Recognition intervals | Instrument Select key | MIDI | Page |
| --- | --- | --- | ---: | ---: |
| major | R, major 3rd, 5th | E0 | 28 | 110 |
| minor | R, minor 3rd, 5th | D#0 | 27 | 110 |
| 7th | R, major 3rd, minor 7th, (5th) | G0 | 31 | 111 |
| m7 | R, minor 3rd, minor 7th, (5th) | F#0 | 30 | 111 |
| maj7 | R, major 3rd, major 7th, (5th) | B-1 | 23 | 112 |
| 9th | R, 2nd, major 3rd, minor 7th, (5th) | A#-1 | 22 | 112 |
| m9 | R, 2nd, minor 3rd, minor 7th, (5th) | A-1 | 21 | 113 |
| maj9 | R, 2nd, major 7th, (3rd, 5th) | G#-1 | 20 | 113 |
| add9 | R, 2nd, 5th | D0 | 26 | 114 |
| sus4 | R, 4th, 5th | F0 | 29 | 114 |
| dim7 | R, minor 3rd, diminished 5th, diminished 7th | G-1 | 19 | 115 |
| aug | R, major 3rd, augmented 5th | F#-1 | 18 | 115 |
| RUSH | R, minor 2nd, minor 3rd, major 3rd | F-1 | 17 | 116 |
| 7(b5) | R, major 3rd, flat 5th, (minor 7th) | E-1 | 16 | 116 |
| m7(b5) | R, minor 3rd, flat 5th, minor 7th | D#-1 | 15 | 117 |
| 7(#5) | R, major 3rd, sharp 5th, minor 7th | D-1 | 14 | 117 |
| 6th | R, major 3rd, 6th, (5th) | C#-1 | 13 | 118 |
| m6 | R, minor 3rd, 6th, (5th) | C-1 | 12 | 118 |
| 6(9) | R, 2nd, major 3rd, 6th, (5th) | B-2 | 11 | 119 |
| m6(9) | R, 2nd, minor 3rd, 6th, (5th) | A#-2 | 10 | 119 |
| mMaj7 | R, minor 3rd, major 7th, (5th) | A-2 | 9 | 120 |
| 7(b9) | R, flat 2nd, major 3rd, (5th, minor 7th) | G#-2 | 8 | 120 |
| 7(#9) | R, sharp 2nd, major 3rd, (5th, minor 7th) | G-2 | 7 | 121 |
| madd9 | R, 2nd, minor 3rd, 5th | F#-2 | 6 | 121 |
| 7sus4 | R, 4th, minor 7th, (5th) | F-2 | 5 | 122 |
| dim | R, minor 3rd, diminished 5th | E-2 | 4 | 122 |
| m11 | R, minor 3rd, 4th, minor 7th, (5th) | — | — | 123 |
| 9sus4 | R, 2nd, 4th, minor 7th, (5th) | — | — | 123 |

The RUSH pattern is a recognition input, not its sounding chord tones
([manual][manual] p.116). In particular, the add9 row records the manual's
recognition pattern, not a general definition of an add9 chord.

## Root-specific recognition MIDI

| Chord | Recognition input MIDI | Evidence and status |
| --- | --- | --- |
| C major | 0, 4, 7 | Existing profile and historical audio observation; see [issue #3](../verification/issue-3-hummingbird-key-chord.md). |
| G major | 7, 11, 14 | Existing profile and historical audio observation; see [issue #3](../verification/issue-3-hummingbird-key-chord.md). |
| Gm | 19, 22, 26 | Manual p.28 gives G-1, A#-1, D0; converted to MIDI. Current saved-state compatibility is unconfirmed. |
| G9sus4 | 7, 9, 12, 17 | Manual p.28 gives G-2, A-2, C-1, F-1; converted to MIDI. Current saved-state compatibility is unconfirmed. |
| Other roots and types | Not established | Recognition intervals are listed above, but accepted absolute octave placement has not been established. |

For inventory purposes, roots may be represented as C, C#/Db, D, D#/Eb, E,
F, F#/Gb, G, G#/Ab, A, A#/Bb and B, combined with the types above. This is a
way to name possible root/type pairs, **not a claim that every pair, shape,
or absolute MIDI placement was documented or verified**. The diagrams do not
label their absolute octaves. The manual also describes the key range as
C-2–E1 on p.16 and C-2–E0 on p.30. Neither range discrepancy nor octave
independence has been resolved. See the [recognition research](hummingbird-chord-recognition-selection.md).

## Common names without a confirmed mapping here

Examples include sus2, 11, 13, maj11 and m13. No corresponding entry was
identified in the p.110–123 recognition index or p.18 default Instrument
Select table. Their recognition MIDI is unconfirmed; absence from those tables
does not prove that the instrument cannot recognize them or an equivalent
spelling. This is not an exhaustive list of all possible chord names.

The manual separately lists dyads on pp.104–109. They are not included in the
28 chord types above. User Chords are excluded from #111.

## Interpretation for #111

The 28 documented recognition types are not the same as four root-specific
configured candidates, and neither is a list of verified audio. Enumerating
additional root/type combinations, determining usable MIDI placement and
applicable shapes, and verifying factory settings remain necessary before the
full capture. Use the same chord selection interval for all candidates; do not
add per-chord interval tests. RMS cannot prove the identity, pitch, or onset
of each event because tails and noise can contribute.

[manual]: https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf
[issue108]: https://github.com/soymushroom/humming-stream/blob/6806da05c8b3752eb8027e5dd4a499bcfef7045e/docs/verification/issue-108-audio-evaluation.md
