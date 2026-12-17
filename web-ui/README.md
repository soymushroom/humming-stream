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
case the UI reports the error in a toast and disables the transport rather
than implying that hardware playback works.

The API has no response IDs, so requests are serialized on one WebSocket. A
timeout discards that connection, fails unsent queued requests, and reports
that the sent operation's result is unknown; it is never automatically
replayed. Reconnection reloads the score window, tempo and playback status before
enabling controls. Check the refreshed state before deliberately trying an
operation again. If a continuously changing score cannot be reloaded after
three attempts, reload the page. A changed playback-status revision also reloads
the score window, so external MCP edits appear without reconnecting. Reaching
`WaitingForData` keeps the loaded measures visible.

The generation memo timeline lists current measure memos by measure update time,
breaking ties in score order. Dates use the browser's local time zone. Choose a
calendar date to scroll to its entries, the nearest earlier entry if none exist,
or the first later entry if there are no earlier entries. This changes neither
the selected memo nor playback. Choosing a memo selects it and seeks to the
start of its measure: Playing and Paused remain unchanged, Stopped becomes
Paused, and WaitingForData becomes Playing. Playback selects each encountered
memo and aligns the calendar and timeline; measures without memos retain the
previous selection. At startup the current playback memo is selected if present,
otherwise the calendar selects today. With no memos both the timeline and
reader are empty. The reader displays GFM Markdown; embedded HTML is shown as
text and unsafe links are disabled. Blank-line-separated Markdown paragraphs
are visually separated, without splitting single newlines or changing stored
memo text. Above the memo, read-only chips show the last 12 characters of the
measure ID, creation time, and update time, in that order; timestamps use
local `YYYY/MM/DD HH:mm` format and the chips wrap when needed.

An acknowledged operation followed by a failed status read is reported as
successful with its subsequent state unconfirmed, not as an unknown operation
result. Controls remain disabled until a fresh snapshot is loaded; the
acknowledged operation is never replayed.

Playback status must include `lastError`. An asynchronous failure is reported
in a four-second toast and blocks play, resume and skip until an explicit stop has completed
and a fresh status confirms the error is cleared. A failed status read is not
treated as confirmation that playback succeeded or that an error was cleared.

The calendar/timeline, score and Markdown panes are resizable. Narrow windows
scroll horizontally instead of hiding a pane. The score remains in one row,
using the available height above the transport. Pitch and guide spacing adapt
to the height without stretching notes or text; on very short screens the
score scrolls vertically while the transport stays at the bottom. Every
displayed measure shows its score-wide number and the last 12 characters of
its ID, and the current measure remains highlighted. Score and memo details are loaded
in separate bounded windows around the visible ranges, with about one viewport
on each side. Scrolling reloads evicted details. Score windows follow score
order; memo windows follow update time with score-order ties. Both use
score-wide measure numbers. While playing, the score follows the current
measure; manual score scrolling is preserved while paused or stopped.

`vp run test` runs the real-WebSocket timeout correlation regression and
launches headless Chrome with a dedicated profile under `.browser-profile`
and an in-process WebSocket mock. It never connects to a Kontakt instance or
produces audio. Set `SCORE_UI_SCREENSHOT` to a file path when running
`node tests/browser.mjs` to capture a 1920×1080 mock-data screenshot.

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
