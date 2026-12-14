# Start playback immediately after rewinding while waiting

Status: accepted; implemented.

When playback has reached the end of the available score, a backward skip from
`WaitingForData` starts playback immediately at the selected score position.
Do not wait for an append before resuming there. This supersedes the earlier
behavior from #75, which deferred the rewind until more score data arrived.

Ordinary score appends continue to resume `WaitingForData` automatically, with
no new setting. A backward skip while paused preserves `Paused`; resuming then
starts from the selected position. The accepted skip exposes `Playing` and its
selected position through playback status; asynchronous preparation failures
remain subject to the existing `lastError` contract.
