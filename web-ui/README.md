# Score UI

React/Vite score visualizer and playback controls for the local WebSocket API.
Run `npm install` once, then `npm run dev`. The default endpoint is
`ws://127.0.0.1:8765`; it can be overridden with `window.__SCORE_WS_URL__`
before the app loads. The UI only reads measures and sends playback/tempo
commands; it does not edit the score, send MIDI, or play PCM.

The score-only server currently reports `PlaybackUnavailable` for playback
status and control. In that case the UI shows that playback is unavailable and
disables the transport rather than implying that hardware playback works.

The score wraps at 75% zoom or below. This threshold was checked in a local
1280 × 800 browser viewport: at 75% (171 px per measure), five complete
measures fit in the 78% of the row after the playhead gutter. At that width,
note names, beat lanes, and measure boundaries remain legible; the transition
keeps every bar intact while moving navigation into vertical rows.

`npm run test` launches headless Chrome with a dedicated profile under
`.browser-profile` and an in-process WebSocket mock. It never connects to a
Kontakt instance or produces audio.
