# Store tempo changes in measures and keep the current tempo in the host

Record tempo changes in the measures where they occur, so a score edit can commit notes and tempo together without knowing the IDs of new measures. Retire the separate tempo map and its read, update and combined score/tempo commands rather than maintaining two representations.

## Score edits

- `tempoChanges` contains events with a fractional `beatOffset` and a `bpm`. A measure may contain multiple events at distinct positions. A new measure without events gives no tempo instruction.
- When replacing a measure, omission preserves its events, `[]` clears them, and a supplied list replaces them in full. Validate the resulting notes and events together before committing.
- The composer specifies tempo at the start of a new piece. If extending an earlier piece would change the following piece's entry tempo, preserve that tempo in the same edit and report the adjustment afterwards. Do not guess an unknown boundary or tempo. This requires no persistent piece identity.

## Playback

The current tempo starts at 120 BPM when the host starts. Manual changes and encountered events update it. Manual changes do not edit the score and validate the future range at the proposed BPM before applying. Stopping, seeking and skipping retain the current tempo; apply an event exactly at the destination but never reconstruct tempo from earlier events.

This refines [ADR 0002](0002-score-scheduling-validation.md): validate the intended continuous performance on save, not every possible starting position and speed. Validate playback or relocation at the actual current tempo, and validate manual changes at the proposed tempo. Reject an unplayable operation without retiming notes or invalidating the saved score. Deleting an already passed event does not recompute the current tempo from history, superseding the tempo-point behavior in [ADR 0003](0003-delete-played-measures.md).

## Transition

After a backup and explicit approval, discard the legacy tempo points and stored default tempo without converting them to events. Preserve measures, notes and generation memos. Existing scores may play at a different speed. This decision does not authorize a data change now.

The guarded, manual procedure is documented in [the legacy tempo cutover guide](../score-tempo-cutover.md). Normal startup and reads do not perform this transition.
