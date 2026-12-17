# PCM WebSocket contract (#9/#10)

This implemented wire contract was agreed for issues #9/#10; the initial plan
did not specify these framing and reconnection details.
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
512 frames yield 4104 bytes. During safe stopped-state acquisition, only
`processBlock` is suspended: the render thread continues to publish 512-frame
silent blocks and the same queue advances the index normally. Score playback
remains stopped. After acquisition, plugin rendering resumes at the next PCM
position, before the state writer finishes. A failed write does not rewind PCM.
The receiver should use gaps caused by dropped blocks to insert silence.

The render-to-sender queue holds 16 blocks. When full, the oldest unsent block is
discarded and counted; `{"type":"pcmStats"}` returns the process-lifetime
`droppedBlocks` count. It also exposes `backpressureDisconnects`,
`pendingHighWaterBytes`, `pendingAtLastDisconnectBytes`, `stalledSendTimeouts`,
and `lastStalledSendMs` for transport
diagnosis; the pending values are observed IXWebSocket buffer bytes, not
kernel socket bytes. The sender is isolated from rendering. IXWebSocket pending
output is checked against 64 KiB before each PCM send. IXWebSocket server sends
can block while flushing even a single frame, so a separate watchdog also
disconnects a subscriber if a PCM send still has pending bytes after 250 ms
(at the next 5 ms watchdog poll, subject to OS scheduling).
With no concurrent control output, the blocking sender can have at most one
4108-byte framed PCM message pending; the 64 KiB guard is normally not reached.
This implementation limit is about 23 block periods at 48 kHz/512; it
favours reconnecting over delivering stale audio and can disconnect slow peers.
Either limit initiates closure with code 1013; a peer that stops reading may
observe an abnormal TCP/WebSocket close instead because the close frame itself
can be stuck behind queued bytes. Concurrent control messages and
kernel/network buffering are outside this PCM-specific limit. With no
subscriber, new render blocks are not intentionally queued.
A subscription generation filters blocks racing with disconnect or reconnect,
so no in-flight block from an old subscriber is delivered to the next.

`humming_pcm_backpressure` tests a real loopback socket with a small receive
buffer and suspended reads. It checks the pending-byte and send-age bounds,
render progress, transport closure, and a fresh subscription's position. Run:

```
ctest --test-dir build -C Debug -R "^humming_pcm_backpressure$" --output-on-failure
```

Use `-C Release` for the Release build. The test has a 90-second deadline.

The host integration includes the mandatory profile, shared stop/capture gate
and shutdown ownership. Save readiness checks the processed stop receipt,
host-managed note cleanup and pending sounding MIDI; plugin-output silence is
not an admission condition. Artificial capture silence is transport output, not
evidence of playback state. Queue lifetime covers both renderer and sender
threads; rendering never waits for the state writer or WebSocket delivery.

`humming_plugin_pcm_save` checks actual queue positions across normal rendering,
held acquisition, held writing and completion, for successful and failed writes.
`humming_vst_pcm_save` checks decoded binary frames through the actual test host
and WebSocket while acquisition and writing are held with named events. Its PCM
subscription begins during acquisition so previously buffered normal audio
cannot satisfy the acquisition check. The receiver retains every frame in a FIFO.
Both tests preserve the stopped score and old state while writing is pending.
These tests supplement, rather than replace, the existing capture and fault tests.

A limited real-Kontakt-to-PcmClient/AudioWorklet run was recorded in the
[issue #9](https://github.com/soymushroom/humming-stream/issues/9) and
[issue #10](https://github.com/soymushroom/humming-stream/issues/10) closure
comments. It verifies that specific saved state and test sequence, not every
Kontakt configuration or uninterrupted playback; the browser run used muted
output, so physical-speaker listening was not verified. Browser gap filling and
bounded recovery are covered by the synthetic Node/Chrome tests described in
[`web-audio/README.md`](../web-audio/README.md).
