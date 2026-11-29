# Browser PCM receiver

This is a UI-independent ES module for the provisional
[`#9` PCM contract](../docs/pcm-stream-contract.md). Serve it from localhost
over HTTP (or another secure context accepted by the host's Origin policy).
It has no runtime dependencies. A future UI must call `start()` from a user
gesture so the browser permits audio playback:

```js
import { PcmClient } from "./src/pcm-client.js";

const pcm = new PcmClient({
  onState: ({ state, message }) => console.log(state, message)
});
await pcm.start();
// Later: await pcm.stop();
// To reconnect, call start() again from a user gesture.
```

`start()` prepares the audio context and opens a socket; `playing` is reported
only after the subscription acknowledgement, not after the first audio sample.
`stop()` closes the socket and context. A socket close, rejected subscription,
invalid or overlapping block, processor failure, or capacity overflow reports
`error` and closes the session; reconnect is explicit, never automatic. A new
session discards all old samples and uses its first block's position as the new
baseline. No score or transport-control UI is included.

The receiver requests a 48 kHz AudioContext and rejects any context reporting a
different rate rather than changing pitch. Browser autoplay policy, secure
context requirements, and hardware/browser resampling are outside this module.
The worklet holds at most 8192 source frames by default; up to 16 blocks may also
be in transit to it. Overload disconnects rather than growing these queues or
silently shifting audio. WebSocket/browser-internal buffering is not controlled
by this bound. Sparse future positions occupy only their actual samples, not the
gap. After the first block arrives, each rendered frame advances the source
position, including silence during gaps and underruns; data arriving after its
playback time is discarded. Before the first block there is no position baseline.

## Verification

With Node.js 24:

```powershell
cd web-audio
npm test
node .\browser-test\run.js
```

The browser test runs Chrome headless with a uniquely named disposable profile
inside this directory, a synthetic localhost WebSocket server and an
`OfflineAudioContext`. It does not open an audio output device. Set `CHROME_PATH`
to select a Chrome executable. It tests the real browser WebSocket decoder and
AudioWorklet together; the client lifecycle is covered separately with mocks.
Real output devices and real VST plugins are not tested. The existing #8
state-save render suspension remains unresolved.
