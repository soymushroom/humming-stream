# Issue #111: sample investigation of silent arpeggio intervals

Source: [Prominy Hummingbird English user manual][manual], PDF pages 23, 25,
26, 30, 75, 82 and 96. This is a sample investigation, not a classification of
all failed intervals. No instrument or new capture was used.

The existing `manifest.json` and `report.json` in
`projects\issue-111-exhaustive-20261211` identify these zero-RMS intervals.
The threshold was -80 dBFS. The manual's Arpeggio Key F2 corresponds to
string 5 and C3 to string 1 (p.23). Shape selection keys can be customized;
p.25 maps defaults G7, G#7 and A7 to shape 3, 4 and 5, respectively. Page 26
requires articulation selection, shape selection and triggering to be
sequential. The recording used inferred recognition inputs and a saved state
whose factory-default equivalence has not been established.

| Candidate | String | Start in WAV | Manual evidence |
| --- | ---: | ---: | --- |
| Cm shape3 | 5 | 439.5 s | The minor shape3 mapping on p.75 has marks on strings 1–4, not 5. |
| Gm shape3 | 5 | 684.5 s | Same minor shape3 mapping (p.75). |
| Aadd9 shape3 | 5 | 3694.5 s | The add9 shape3 mapping on p.82 has no mark on string 5. |
| Aadd9 shape4 | 5 | 3701.5 s | The add9 shape4 mapping on p.82 has no mark on string 5. |
| C7(#9) shape1 | 1 | 9247.5 s | The 7(#9) shape1 mapping on p.96 has no mark on string 1. |

These diagram observations are consistent with an unassigned string and the
observed silence, but do not prove which instrument and shape were actually
selected in the capture. In particular, p.23 explicitly gives Aadd9 with the
root on string 5 as having sound on string 5 and no sound on string 6; that is
a different shape and cannot be generalized to all Aadd9 shapes.

The same record also has zero-RMS string-5 intervals for Cm and Gm shapes 4
and 5, and Aadd9 shape 5. Those shapes are not shown in their respective
mapping diagrams (pp.75 and 82). The manual does not establish from those
diagrams what selecting those undocumented shapes does, including whether it
falls back to another shape. Their silence cannot be classified as expected
solely from this evidence.

The p.82 shape4 diagram is labeled “string 4 root”, while p.25 lists the
shared key switch as “string 3 / chord shape 4”. The key's single-note string
selection and chord-shape selection are distinct functions; these labels
should not be treated as proof that the captured chord used a particular root
string.

There are 854 failed intervals in the original full-interval report: 828 string-5 and 24
string-1 arpeggios, plus the independent `pickingNoise` and `mutedBrushNoise`
Play Keys. All 854 have RMS zero. The two Play Keys are not chord strings and
cannot be explained by an unassigned chord string. The other arpeggio failures
have not been individually checked against the mapping diagrams. RMS includes
tails and noise, so a passing interval alone does not establish that its
specific string sounded.

[manual]: https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf
