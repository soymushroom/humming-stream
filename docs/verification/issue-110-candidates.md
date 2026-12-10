# Issue #110: private verification candidates

`diagnostics/issue-110/verification.yaml` is an explicitly selected diagnostic
profile, not the bundled public profile. Its keys are documented defaults,
not evidence of the current Kontakt state or successful audio. The private
profile's capabilities describe configured inputs, not verified compatibility.

The public profile's C and G recognition inputs are retained. The official
manual p.28 also gives Gm as G-1, A#-1, D0 (19, 22, 26) and G9sus4 as
G-2, A-2, C-1, F-1 (7, 9, 12, 17). Other chord types and roots are not
configured: interval diagrams alone do not establish an accepted octave
placement. User Chord is excluded.

The profile maps the documented shape 1–5, eight strum keys, six individual
Arpeggio Keys and six Play Keys from pp.22–25. The profile format allows their
cross-product with the four configured chords for experiments; it does not
establish that every combination exists or sounds. The manual's p.23 explicitly
shows that some arpeggio strings can be silent for particular chords and
shapes. Applicable chord/shape/trigger combinations remain unconfirmed and
must not be inferred from this profile's capabilities. Existing Normal Key
labels are retained, including E3 for Play Key prerequisite experiments.

Hold Keys F1, F#1 and G1 require a note to be released while the Hold Key is
down; a standalone key press is not sufficient. A prior note can overlap the
Hold Key and end during its duration. A#1 repeats the preceding note. Any
evaluation must record the setup events as well as the evaluated intervals.
Key assignments are customizable; the saved state and factory defaults must be
checked separately. MIDI selection uses the same 10 ms chord stage gap for all
chords; there is no per-chord interval setting.

See [the candidate source and limits](issue-108-audio-evaluation.md) and
[chord-recognition research](../research/hummingbird-chord-recognition-selection.md).
No new candidate is added to the bundled profile by this change.
