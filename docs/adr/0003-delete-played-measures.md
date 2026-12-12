# Allow deletion of played measures during playback

Status: accepted; implementation pending.

Allow deleting played measures during playback while rejecting deletion of the current measure, so earlier score material can be edited without interrupting playback. Notes already sounding continue for their original duration, and already-rendered audio may remain audible; events not yet rendered are canceled. Reject the deletion if the remaining playback conflicts with a sustained note, and apply tempo changes caused by deleting tempo points from the next unrendered position.
