# Browser PCM receiver

This is a UI-independent ES module for the implemented
[PCM contract](../docs/pcm-stream-contract.md). Serve it from localhost
over HTTP (or another secure context accepted by the host's Origin policy).
It has no runtime dependencies. The Score UI uses it independently of transport
controls. Call `start()` from a user gesture so the browser permits audio playback:

```js
import { PcmClient } from "./src/pcm-client.js";

const pcm = new PcmClient({
  onState: ({ state, message }) => console.log(state, message)
});
await pcm.start();
// Later: await pcm.stop();
// To reconnect, call start() again from a user gesture.
```

`start()` prepares the audio context and waits for the worklet to render before
opening a socket. One five-second deadline covers context resume, module loading
and worklet readiness. On timeout it closes the context, reports an error and
allows a manual retry; `stop()` also cancels a pending startup. `subscribed` is reported
after acknowledgement, and `receiving` after the first valid block. Neither
state guarantees that the score is playing or sound is audible.
`stop()` closes the socket and context. A socket close, rejected subscription,
invalid or overlapping block, processor failure, or capacity overflow reports
`error` and closes the session. A manual `start()` discards all old samples and
uses its first block's position as the new baseline.

## Manual playback

With the host serving PCM, run the following command from the repository root.
It requires Python 3.

```powershell
python -m http.server 8000 --bind 127.0.0.1 --directory .\web-audio
```

Open `http://127.0.0.1:8000/` and run the following in the browser developer
console. Click the displayed button to start audio from a user gesture.

```js
const { PcmClient } = await import("./src/pcm-client.js");
const pcm = new PcmClient({ onState: (state) => console.log(state) });
for (const [label, run] of [
  ["PCM接続", () => pcm.start()],
  ["PCM切断", () => pcm.stop()]
]) {
  const button = document.createElement("button");
  button.textContent = label;
  button.onclick = () => { void run().catch(console.error); };
  document.body.append(button);
}
```

For a nondefault host port, set the constructor's `url`. Only one PCM
subscriber is allowed. Disconnecting PCM does not stop host playback.

The receiver requests a 48 kHz AudioContext and rejects any context reporting a
different rate rather than changing pitch. Browser autoplay policy, secure
context requirements, and hardware/browser resampling are outside this module.
The worklet holds at most 8192 source frames by default; up to 16 blocks may also
be in transit to it. Overload disconnects rather than growing these queues or
silently shifting audio. WebSocket/browser-internal buffering is not controlled
by this bound. Sparse future positions occupy only their actual samples, not the
gap. Before the first block there is no position baseline.
At each connection, `PcmClient` first buffers 4096 frames of timeline coverage
(normally eight blocks, about 85.3 ms at 48 kHz), capped by the configured ring
capacity. Known gaps count as timed silence, not missing data. During this
initial buffering the worklet outputs silence without consuming source positions.
This bounded lead absorbs normal delivery jitter instead of immediately making
the next block late. It uses the existing ring capacity and does not increase
queue limits. Once output starts, positions advance normally; it does not pause
the timeline or replay late data to hide a later underrun. Each rendered frame
then advances the source position, including silence during gaps and underruns;
data arriving after its playback time is discarded. If data starts but the
prebuffer never fills within its target duration plus 2048 output frames, the
worklet requests the same bounded recovery without consuming source positions.
If the first PCM block does not arrive within five seconds after subscription,
the client also requests bounded recovery without inventing a consumed position.

An empty ring for 2048 consecutive output frames (about 42.7 ms at 48 kHz)
indicates an **unknown-data underrun**, not a known position gap. Advancing
forever while packets remain a fixed amount late would otherwise cause permanent
silence. The client closes the socket and context, reports
`{state: "recovering", attempt, maxAttempts: 3, position}`, waits 100 ms and
subscribes again. It makes at most three such attempts per manual `start()`;
another underrun reports `error` and stops. A socket failure or rejected
subscription also stops with `error`. `stop()` cancels pending recovery.

Recovery is an explicit timeline discontinuity: output is silent while
disconnected, and source positions skipped during that interval are not
reconstructed as timed silence. The new session uses the first arriving block's
position, but never below the old rendered position (`position` is a decimal
frame-index string). Earlier samples are discarded, so already-consumed
positions cannot be played again. In contrast, if a later block is already
queued, its known gap is filled in full with silence, however long, and does not
trigger recovery. An empty ring cannot distinguish a delayed packet from
interrupted PCM production; the bounded recovery and final error are intentional in both
cases. A subscription acknowledgement reports `subscribed` even if no PCM has
arrived yet; neither it nor `receiving` asserts audible recovery.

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
AudioWorklet together, including same-rate delayed data and a new recovery
baseline; the client's bounded reconnect lifecycle is covered separately with mocks.
Real output devices and real VST plugins are not tested. During safe stopped-state
acquisition, the host continues to publish silent PCM and advance its sample
position, then resumes plugin rendering before the state writer finishes.
The synthetic browser test does not verify this actual-host save integration.
