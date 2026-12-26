# Allow deletion of played measures during playback

Status: accepted; implemented.

Allow deleting played measures during playback while rejecting deletion of the current measure, so earlier score material can be edited without interrupting playback. Notes already sounding continue for their original duration, and already-rendered audio may remain audible; events not yet rendered are canceled. Reject the deletion if the remaining playback conflicts with a sustained note. Deleting a passed tempo event does not reconstruct the current tempo from earlier events; retain the runtime tempo already reached, and apply any future tempo effect of the edit from the next unrendered position (see [ADR 0008](0008-measure-tempo-events.md)).
