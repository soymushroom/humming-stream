# Score UI

React/Vite score visualizer and playback controls for the local WebSocket API.
Use Node.js 24.15.0 (`.node-version`) and pnpm 10.32.1
(`package.json`) locally and in CI. Install the globally pinned Vite+ 1.9.0
CLI and use the root pnpm workspace lockfile. With Vite+ environment management
enabled, it can provide the pinned Node.js and pnpm versions; otherwise install
those versions yourself before continuing.

Run these PowerShell commands from `web-ui`:

```powershell
$env:VP_VERSION = (Get-Content .\.vite-plus-version -Raw).Trim()
$env:VP_NODE_MANAGER = 'no'
$env:VP_PM_MANAGER = 'no'
try { Invoke-RestMethod https://vite.plus/ps1 | Invoke-Expression }
finally {
  Remove-Item Env:VP_VERSION
  Remove-Item Env:VP_NODE_MANAGER
  Remove-Item Env:VP_PM_MANAGER
}
Set-Location ..
vp install --frozen-lockfile
Set-Location .\web-ui
vp run dev
```

The pinned CLI also runs `vp run build`, `vp run check`, and `vp run test`.
CI installs the same version from `.vite-plus-version` and uses the root
lockfile. From the repository root, `vp run build` builds the UI and the
Windows VST host Release; `vp run build` in this directory builds only the UI.
The default endpoint is
`ws://127.0.0.1:8765`; it can be overridden with `window.__SCORE_WS_URL__`
before the app loads. The UI only reads measures and sends playback commands
and has independent controls for PCM audio; it does not edit the score, change
tempo, or send MIDI. Enabling audio requires a user gesture and a 48 kHz
AudioWorklet.

The VST host provides playback status and control when started with `--serve`.
The separate score-only server reports `PlaybackUnavailable` instead. In that
case the UI shows that playback is unavailable and disables the transport rather
than implying that hardware playback works.

The API has no response IDs, so requests are serialized on one WebSocket. A
timeout discards that connection, fails unsent queued requests, and reports
that the sent operation's result is unknown; it is never automatically
replayed. Reconnection reloads the score, tempo and playback status before
enabling controls. Check the refreshed state before deliberately trying an
operation again. If a continuously changing score cannot be reloaded after
three attempts, reload the page. A changed playback-status revision also reloads
the score snapshot, so external MCP edits appear without reconnecting. Reaching
`WaitingForData` keeps the loaded measures visible.

The generation memo timeline lists current measure memos by measure update time,
breaking ties in score order. Dates use the browser's local time zone. Choose a
calendar date to scroll the list to the first memo on or after that date, or to
the end if none exists; this does not change playback. Choosing a memo seeks to
the start of its measure and displays its GFM Markdown. Embedded HTML is shown
as text and unsafe links are disabled.
The existing playback-following memo display remains separate.

An acknowledged operation followed by a failed status read is reported as
successful with its subsequent state unconfirmed, not as an unknown operation
result. Controls remain disabled until a fresh snapshot is loaded; the
acknowledged operation is never replayed.

Playback status must include `lastError`. An asynchronous failure remains
visible and blocks play, resume and skip until an explicit stop has completed
and a fresh status confirms the error is cleared. A failed status read is not
treated as confirmation that playback succeeded or that an error was cleared.

The score wraps at 75% zoom or below. This threshold was checked in a local
1280 × 800 browser viewport: at 75% (171 px per measure), five complete
measures fit in the 78% of the row after the playhead gutter. At that width,
note names, beat lanes, and measure boundaries remain legible; the transition
keeps every bar intact while moving navigation into vertical rows.

`vp run test` runs the real-WebSocket timeout correlation regression and
launches headless Chrome with a dedicated profile under `.browser-profile`
and an in-process WebSocket mock. It never connects to a Kontakt instance or
produces audio.

On Windows, `vp run test:streaming` uses the Release host and synthetic VST
already built in `build-vp` to check external HTTP MCP appends, score display,
sustained AudioWorklet output and the end-of-score waiting state. It creates a
temporary project and uses ephemeral host, MCP and UI ports, leaving an existing
`vp run serve` instance alone. The headless browser is muted; an analyser checks
the rendered signal, not physical speakers or Kontakt. The host shuts down
through its normal stop/save path; a failed shutdown retains the temporary project.

On Windows, after building `humming_vst_profile_process_test` in `build-vp`,
`node tests/synthetic-serve.mjs` runs the real `vp run serve` with a disposable
synthetic-only project and profile. It uses a muted browser analyser after the
AudioWorklet to observe output, and exercises playback through UI and HTTP MCP.
The test drives the CLI confirmation using a test-only terminal shim; the host
still checks its normal save and shutdown conditions. A failed shutdown retains
the test project for inspection. Ports 5173 and 8765 must be free.
