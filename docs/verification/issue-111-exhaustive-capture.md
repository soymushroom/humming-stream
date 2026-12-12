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

The original full-interval evaluation found 22,672 passes, but the sample below
found a silent interval among them. The user chose the revised middle-half
evaluation as the release source. It found 20,835 passes: 20,832 chord
combinations and three independent Play Keys. It excluded 2,688 chord
combinations and three Play Keys. The two previously exposed C/G shape1
down-strums remain included, so the increase is 20,833. The revised report and
audio are `report-middle-half.json`, `report-middle-half.html`, and
`candidates-middle-half.wav` in the same project directory. Compared with the
original evaluation, 1,837 passes became failures and no failure became a pass.
The narrower window can still include tails and can miss short transients.

The user adopted this evaluation as the publication source of truth and chose
to release its passing candidates despite the unconfirmed instrument version,
patch identity and factory-default equivalence. This decision does not establish
those properties or the cause or effect of the logged plugin errors. It
supersedes #111's original all-pass and factory-default confirmation gates.

## MCP sample

On 2026-12-12, a separate project with a copy of the state above played ten
released candidates through MCP and captured the PCM stream. All ten measures
were observed during playback without reported playback errors or dropped PCM.
The following RMS values cover 0.5 seconds beginning approximately 0.2 seconds
after each intended onset; they do not prove pitch, chord tones or shape.

| Chord | Shape | Articulation | RMS dBFS |
| --- | --- | --- | ---: |
| C | shape1 | strumDown | -23.90 |
| Gm | shape2 | arpeggioString5 | -28.77 |
| F#maj7 | shape3 | strumUp | -25.94 |
| A7 | shape4 | mutedStrumDown | -33.40 |
| D9 | shape5 | lowerStringsUp | -30.10 |
| Bdim7 | shape2 | upperStringsDown | -30.02 |
| C RUSH | shape4 | arpeggioString6 | silence |
| E7(#5) | shape3 | arpeggioString4 | -26.52 |
| A#m11 | shape5 | arpeggioString2 | -31.17 |
| G9sus4 | shape1 | arpeggioString3 | -31.45 |

`C RUSH / shape4 / arpeggioString6` was also captured alone in another
isolated project: its entire PCM recording had zero peak and RMS despite
playback advancing without error. In the original exhaustive capture this
interval passed at -43.33 dBFS, but its first 0.1 seconds measured -36.34
dBFS and the remaining 0.4 seconds were silent. The immediately preceding
interval decayed from -24.08 to -29.42 dBFS, making residual audio a plausible
explanation for the pass. Other threshold-passing intervals were not rechecked.

The local sample artifacts are in
`projects\issue-111-mcp-sample-20261212-run4` and
`projects\issue-111-mcp-sample-20261212-run5`. They contain the PCM WAV,
MCP statuses, and host stderr. The earlier failed run3 is not a successful
playback capture.

After adopting the middle-half report, ten candidates in the revised scope
were captured again through MCP in `projects\issue-111-mcp-sample-20261212-run6`.
All ten measures were observed playing, with no reported playback errors or
dropped PCM. The same 0.5-second post-onset windows measured:

| Chord | Shape | Articulation | RMS dBFS |
| --- | --- | --- | ---: |
| C | shape1 | strumDown | -24.64 |
| Gm | shape2 | arpeggioString5 | -29.52 |
| F#maj7 | shape3 | strumUp | -26.70 |
| A7 | shape4 | mutedStrumDown | -36.15 |
| D9 | shape5 | lowerStringsUp | -30.99 |
| Bdim7 | shape2 | upperStringsDown | -30.89 |
| C RUSH | shape4 | arpeggioString4 | -32.62 |
| E7(#5) | shape3 | arpeggioString4 | -28.32 |
| A#m11 | shape5 | arpeggioString2 | -31.05 |
| G9sus4 | shape1 | arpeggioString3 | -32.38 |

These are ten sampled chord combinations, not a complete hardware retest or
verification of pitch, chord tones, or shape. The sample project used a copy
of the same state and its SHA-256 remained unchanged. Hummingbird version,
patch identity, and factory-default equivalence remain unconfirmed. The host
stderr again contains `PresetSlotManager::selectSlot` and `VirtualUnlock`
errors; their causes remain unconfirmed.

The compact exclusion list records SHA-256 hashes of the capture manifest and
report. Verify the generated profile and count without the capture:

```powershell
node diagnostics\issue-111\release-profile.mjs check diagnostics\issue-111\release-exclusions.json vst-host-server\instruments\hummingbird.yaml
```

With the original artifacts, use `verify` to compare every candidate, its
recorded result and the generated profile:

```powershell
node diagnostics\issue-111\release-profile.mjs verify projects\issue-111-exhaustive-20261211\manifest.json projects\issue-111-exhaustive-20261211\report-middle-half.json diagnostics\issue-111\release-exclusions.json vst-host-server\instruments\hummingbird.yaml
```
