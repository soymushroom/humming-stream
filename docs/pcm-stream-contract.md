# PCM WebSocket contract (provisional, #9 → #10)

This is an early interoperability decision, not a detail specified by the initial plan.
The host's loopback WebSocket retains the existing Origin checks. A client sends
`{"type":"subscribePcm"}` and receives `{"type":"pcmSubscription","ok":true}`
before audio. At most one connection can subscribe; another receives `ok:false`.
Other connections may continue to use score and control commands. Closing the
subscriber releases it; old blocks are never replayed to a new subscriber.
The first position after reconnect is the new receiver baseline.

Each binary WebSocket message is exactly one block: an unsigned 64-bit little-endian
index of the first stereo frame, followed by interleaved L,R IEEE 754 Float32
little-endian samples. The index counts frames from zero at process render start,
not score position; playback pause, stop, and skip do not rewind it. At 48 kHz,
512 frames yield 4104 bytes. Render suspension produces no blocks and does not
advance this index. The receiver should use gaps to insert silence.

The render-to-sender queue holds 16 blocks. When full, the oldest unsent block is
discarded and counted; `{"type":"pcmStats"}` returns the process-lifetime
`droppedBlocks` count. The sender is isolated from rendering. IXWebSocket pending
output is checked against 64 KiB before each PCM send; exceeding the limit
disconnects it with close code 1013. Concurrent control messages and
kernel/network buffering are outside this PCM-specific limit. With no
subscriber, new render blocks are not intentionally queued.
A subscription generation filters blocks racing with disconnect or reconnect,
so no in-flight block from an old subscriber is delivered to the next.

#7 and #8 are unmerged dependencies. Real Kontakt and real device validation
remain outstanding. #8 state saving suspends `processBlock`; this interruption
is unresolved and is not solved by the PCM queue. AudioWorklet and browser
gap handling belong to #10.
