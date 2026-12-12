# Issue #111: exhaustive candidate capture

On 2026-12-11–12, one uninterrupted diagnostic-host invocation rendered all
23,526 manual-derived candidates described in `issue-111-exhaustive-plan.md`.
The 48 kHz stereo WAV is 3:16:06 long. The local artifacts are in
`projects\issue-111-exhaustive-20261211`:

- `candidates.wav`: the single continuous file for listening.
- `manifest.json`: candidate MIDI, shapes, articulation and start frames.
- `report.json`: corresponding RMS values and pass/fail results.
- `capture.csv.f32`, `capture.csv`, `schedule.json`, and `capture.log`: source
  PCM, block trace, MIDI schedule and diagnostic log.
- `completion.json`: capture/evaluation completion and saved-state hash.
- `report-complete.html`: local interactive report, including filters, interval
  details and playback. Open it in a browser with `candidates.wav` in the same
  directory; no web service is needed.
- `report-heatmap.html`: the same report with a chord/shape by articulation
  RMS heatmap. Its cells are individual intervals, not aggregates; selecting a
  cell plays that interval. The report's filters apply to the heatmap as well.
  Independent Play Keys remain in the interval list.

To generate a new report from an existing capture without overwriting files:

```powershell
node diagnostics\issue-111\html-report.mjs C:\path\manifest.json C:\path\report.json C:\path\candidates.wav C:\path\report.html
```

The HTML embeds the result data and links to the WAV by relative filename.
Use a new HTML path in the WAV's directory. The generator rejects mismatched
manifest/report intervals. The **前後0.5秒を含む** playback option includes the
preceding setup for Play Keys that need one.

The manifest and report each contain 23,526 entries and their labels and start
frames match. Background RMS was zero, so the threshold was -80 dBFS.
22,672 intervals met the threshold and 854 did not: 828 `arpeggioString5`,
24 `arpeggioString1`, one `pickingNoise` and one `mutedBrushNoise`. The WAV
header and file length agree, an independent probe identifies 48 kHz stereo
16-bit PCM, and FFmpeg decoded the complete file without reporting errors.

These are RMS results, not a determination that every failed candidate is an
applicable playable combination. Some shapes do not include every string, and
the candidate set includes shapes and recognition inputs whose applicability
has not been established. Tails and noise can also make an interval pass
without proving its intended event sounded. Neither onset, pitch, chord tones
nor uninterrupted listening have been verified by this measurement.

The capture used a copy of the previously saved Kontakt 8 state; its SHA-256
remained `EE56DDBCD1A949D5E28DC9516A57F06511A2D85CDE4E51C3506A2F24A47792C1`
and the source copy was unchanged. Hummingbird version, patch identity and
factory-default equivalence are still unconfirmed. The log contains one
`PresetSlotManager::selectSlot` error and 27,454 `VirtualUnlock` errors.

No new capabilities are released. #111 remains open and its PR remains a draft:
there are failed intervals, unresolved applicability and plugin errors,
unverified settings and no completed listening decision.
