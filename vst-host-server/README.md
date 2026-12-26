# C++ backend

This directory contains the SQLite-backed score stream, tempo map, archive,
bounded read-ahead, playback runtime, VST host and shared WebSocket/MCP command
dispatcher. There are two executables with deliberately different ownership:
`humming_stream_server.exe` is score-only and returns `PlaybackUnavailable` for
playback commands; `humming_vst_host.exe` loads the configured Hummingbird
profile, owns the plugin and playback runtime, and can serve the WebSocket API
and PCM stream. The host/API start-up and project-data safety instructions are
in the [repository README](../README.md); current development commands are in
[docs/development.md](../docs/development.md).

Score and tempo writes require an active profile; see the
[score/API contract](../docs/score-stream-contract.md) for validation and errors.

The implementation notes below retain intermediate milestones and test
observations. Statements describing a prototype as unwired or a feature as
unimplemented refer to that particular component or earlier milestone, not to
the current host as a whole. Use the linked current guides for operational
behavior. Historical Kontakt measurements remain limited to the exact saved
state and procedure recorded; they do not establish current key-label pitch,
other configurations, or a general hardware guarantee.

The default limits are 64 MiB of hot measure payloads, 1 GiB of archive files,
and 128 measures / 8 MiB per read-ahead snapshot. They are conservative starting
values, not production load-tested sizing. `StorageOptions` can override them;
`storageMetrics()` reports payload use, limits and available disk space. Writes
are rejected when the database volume reaches a 64 MiB free-space reserve;
segment creation also checks its volume and segment size against that reserve.
The reserve can be changed through `StorageOptions`. Archive accounting includes
old and orphaned segment files, which are never silently deleted. Archived edits
write and flush a new segment before committing the SQLite manifest. The caller
is responsible for scheduling archival and replacing old snapshots off the
playback thread; no database or filesystem access is needed to read a snapshot.
Snapshots include their revision, effective tempo before the first measure, and
the tempo points within the window. `ReadAheadQueue` is a bounded single-slot,
single-producer/single-consumer handoff; the playback owner must release older
snapshots instead of retaining an unbounded history.
The storage test traverses 4,096 measures with 16 notes each in 128-measure
snapshots, and tests a dense window against the 8 MiB cap. The 8 MiB window
provides headroom above this workload; 64 MiB leaves room for several such hot
windows, and 1 GiB provides 16 times the hot payload budget for archival.
These are conservative starting limits, not sustained disk-throughput or
production-scale sizing results.

The score validator accepts compact fraction strings and checks note starts against
the time signature exactly, without requiring the note end to fit inside the measure.
Supported notation is supplied explicitly via `NotationCapabilities`. The
bundled Hummingbird profile maps the canonical Normal Key labels `E3–C7` to
explicit MIDI input-key numbers. These symbolic labels identify instrument
keys; they do not establish sounding pitch or octave. Only listed spellings are
accepted, with no inferred enharmonic aliases. New databases atomically record
`hummingbird-key-label-v1`. Scientific-pitch, untagged and unknown-convention
databases remain readable, but single-note writes and playback are rejected
without changing stored notes; chord and tempo operations remain available.
No existing database is retagged or automatically converted. Programmatically
supplied synthetic test profiles do not establish production mappings. FX
notes use numeric-string notation and profile-defined instrument-selection and
input-key mappings, exposed by `getNotationCapabilities().fx`. The bundled
profile exposes Natural Harmonics as `kind: "singleNote"` with label notation
E3–A6 and `articulation: "naturalHarmonics"`; its selection key 37 and input
keys 64–105 remain profile-only. FX1 `harmonicsFx` (key 35, inputs 64–79),
FX2 `percussionFx` (key 39, inputs 64–97), FX3 `glissFx` (key 34, inputs
64–81), and FX4 `noiseFx` (key 33, inputs 64–83) use numeric-string notation.
Per-articulation single-note ranges and supported FX inputs are exposed through
`getNotationCapabilities`. The user approved, after listening, Picking Noise
(`pickingNoise`, Play Key 44), Muted Brush (`mutedBrush`, Play Key 45), and
`trill` for publication. `trill` is a single-note articulation across the whole
Normal Key range E3–C7 that shares the hammer-on / pull-off selection key 38
(manual p. 18; there is no separate Trill key) and, like those connectors,
requires an adjacent overlapping single note. Kontakt CC #44–#46 are not sent,
so a Kontakt key assignment that differs from the manual defaults must be
reflected in the profile. This approves the sounds, not their pitch or
instrument identity beyond the listening; no same-key repeat or aftertouch
(#142) is enabled.
Fraction numerator and denominator components are limited to 128 decimal digits
each, including leading zeroes, to bound validation work. This is an explicit
implementation limit not specified in the initial plan; longer inputs are rejected.
Tempo points may additionally use the exact end offset of a measure, so a
waiting tempo change can be stored at the next unrendered boundary. This does
not make the end offset valid for note starts or playback seeks. If an end point
and the next measure's zero point coincide, the latter takes precedence.

## MIDI scheduling building block

`MidiSchedule` converts control-thread-supplied onset and end sample positions
into a bounded immutable event sequence. The caller must resolve score
positions and tempo, include pre-roll, and ensure the window contains every
relevant note. Conflicting channel-wide selection sequences, overlapping MIDI
keys, insufficient pre-roll, unrepresentable stage gaps, and capacity overflow
are rejected rather than retimed. These conservative checks are not a complete
voice-management policy.

`MidiScheduleCursor` copies events into caller-owned storage in half-open,
consecutive render blocks without allocation, locking, I/O, or releasing
ownership. A too-small output buffer leaves the cursor unchanged.
`MidiScheduleHandoff` is a two-slot SPSC ownership handoff, bounded by event
count. The render consumer must release each view only after all cursors using
it have stopped; schedule destruction and handoff teardown occur off the render
thread. Publication and replacement also occur off the render thread.

`PlaybackStateMachine` models control-thread state transitions and returns
note-ending intentions; start and skip do not restore earlier notes. Its caller must resolve and validate
positions, supply actual append notifications, and apply those effects.

`ScorePlaybackControl` is an isolated control-thread prototype using
`ScoreStream`: it validates seeks, resolves and clamps 1/4/8-measure skips,
tracks a conservative started-measure high-water mark for edit guards, resumes
after an append, reads bounded snapshots and stores tempo at a supplied
next-unrendered position. Every score writer and control operation must be
serialized by the same owner. The supplied position is only reliable if the
future render owner acknowledges it at a safe block boundary. This older
control-thread prototype is not the production runtime; the host uses
`PlaybackRuntime` and the score-only executable intentionally has no playback
engine.

`findHeldNotes` scans from the score head one bounded snapshot at a time,
detects revision changes and computes remaining beat durations exactly across
time signatures. It rejects active-note capacity exhaustion or arithmetic
exceeding 4096 bits; the scan can take time proportional to score length.
`TempoTimeline` integrates tempo points from a bounded snapshot using exact
fractional beats and the stored binary BPM values, rounding only the final
sample count. To avoid accumulated rounding drift, compute event positions
from the same origin. Arithmetic exceeding 4096 bits and durations beyond the
snapshot are rejected by the single-snapshot methods. Worker-side score-duration
and inverse-sample helpers traverse revision-checked bounded snapshots for
notes spanning multiple windows, summing exactly before sample rounding;
they extrapolate only at the actual score tail. Long durations may require
scanning many windows off the render thread. `prepareRestorationFromTempo` combines the timeline with held-note
candidates and the MIDI converter to create a handoff-ready plan. It uses the
same conservative MIDI conflict checks, so simultaneous restorations can be
rejected. The caller must ensure the snapshot remains current.

`RealtimeVoices` is a fixed-capacity trigger-note ledger with no allocation or
I/O on render calls. It advances pending note ends during `WaitingForData`,
freezes them during pause, and accepts block-boundary retiming. Its caller
must supply tempo-resolved durations, publish retiming at a safe block boundary
and manage transitions. `MidiRenderPlan` and `RealtimeMidi` combine ordered
selection/shape messages with this ledger; `RenderPlanHandoff` offers a bounded
SPSC handoff. A plan must be detached or replaced before its view is released.
Ordinary replacement requires its setup/trigger events to have drained; fenced
tempo replanning can cancel pending events and release an in-flight selection
without ending trigger voices. A mock plugin test checks sample-offset output.

`ScorePlaybackBoundary` connects the typed command dispatcher to the control
prototype and a bounded nonblocking SPSC notice queue. An optional `RenderFence`
serializes a command lease with an in-flight render block; control may wait,
but a render callback never waits. A score write suspends subsequent blocks
until the worker installs a current plan and configures its clock. A refused
block does not advance transport; the host must define how to handle its audio.
While playback is active, tempo-map updates may touch only points at or after
the next unrendered position and cannot change the default tempo.
The bounded clock converts rendered sample counts back to score positions off
the render thread, including tempo and measure changes. At a window end the
worker must replenish or enter waiting before further commands can use the
clock. The score-only `humming_stream_server.exe` supplies no playback
configuration and reports playback unavailable. `humming_vst_host.exe` supplies
the profile, render callback and `PlaybackRuntimeOptions` described below.

`prepareScorePlan` performs bounded `readAhead`, tempo integration and held-note
lookup on a worker using an explicitly supplied profile. A revision-tagged plan
and bounded retimes can be published through `ScorePlanHandoff`; the render
owner installs it without I/O or allocation. The worker must check that the
revision remains current and the host must establish a block fence. The
synthetic integration test manually coordinates these steps: it drives real
score commands, publishes plans, changes tempo at a fenced boundary and appends
data after waiting while a note remains held. A separately linked render-only
test has no SQLite or network dependency and checks render-thread allocations.
The score-only executable exposes no notation capabilities by default and
does not load this profile. `humming_vst_host.exe` loads the configured YAML
profile and passes it into the runtime.

`findAppended` detects the actual successor of the exhausted tail after a
score-change notification, including coalesced writes. The worker must prepare
and install the plan, then `completeAppended` rechecks its revision before
resuming. A concurrent test runs those steps with a synthetic profile; the
worker detects changes through notifications. `prepareWaitingRetimes` scales the
fenced, actual remaining voice samples when a waiting tempo changes, including
notes already due. It rounds each conversion to a sample, so repeated changes
can accumulate rounding. The fenced `setPlaybackTempo` command now stores a
point at the exhausted measure's end and suspends the renderer. The synthetic
worker snapshots voices and applies retiming in maintenance callbacks, rejects
stale queued plans, then calls `completeWaitingTempo` only for the current
revision without an appended successor. When a successor exists,
`prepareWaitingContinuationRetimes` maps the actual remaining waiting-time
samples through its tempo timeline, and a continuation install applies those
retimes atomically. The worker must keep rendering fenced from snapshot through
installation, track which tempo has actually been applied to the voices, and
retry if a later revision invalidates its work.

`ServerComposition` is the C++ injection boundary used by the executable. With
no options it constructs the existing score-only server. A host may explicitly
supply `PlaybackRuntimeOptions` containing a complete profile, sample rate,
pre-roll and bounded read-ahead/event limits. It must use the composition's
`commands()` for all score writes and its `playback()` for the audio callback;
direct writes through another database connection bypass notifications and
are unsupported. The host must deliver `initialization()` before playback.
The profile source and its hardware verification are the host's responsibility;
no unverified values are installed by this repository.

The worker prepares bounded continuous successors outside the render fence and
publishes them for the audio caller to attach. Generation checks discard plans
invalidated by commands, and receipt acknowledgements confirm only blocks
successfully processed by the plugin. Ordinary progress and handoff do not
acquire the render fence. Explicit edits, transport changes and some other
preparation paths still use it and can refuse audio blocks.
The continuous read budget limits initial coverage and held-note end scans to
64 windows, 8 MiB of cumulative snapshot-accounted bytes and the supplied event
limit. These are logical snapshot limits, not bounds on SQLite page I/O.
The render callback performs no SQLite, filesystem, network or allocation work
and never waits on the worker. `render()` reports the number of frames consumed:
it can stop at a window boundary or return zero while delivering cleanup events.
The host must dispatch those events and not advance score time for refused or
unconsumed frames. On worker failure `lastError()` reports the error and the
fence remains suspended until a subsequent command; unsupported scheduling is
never silently shifted.
Before a score write, the command owner captures remaining active-voice beat
durations against the old revision while the render fence is held. This allows
tempo replanning to traverse later windows even after the tempo map changes;
coalesced writes retain the original capture. A rejected write is recaptured
after further rendering. This scan may delay commands and refuse audio blocks.
Trigger NoteOff is represented in the voice ledger, not in the plan's pending
event list: an active held note alone does not prevent continuation install.
Genuine unrendered selection or trigger events still prevent detach.

To shut down gracefully, send `stopPlayback`, keep rendering and delivering
cleanup events until `shutdownReady()` is true, then stop callbacks and destroy
the composition. Destruction joins the worker but cannot deliver MIDI to a
host that has already stopped callbacks. A test injects a synthetic profile
through this same composition, exercises MCP commands and mock render output,
conflicting writes, failure, read-ahead, stop and shutdown.

The production host has a playback runtime, but this does not imply gap-free
audio or general hardware validation: scheduling conflicts are rejected rather
than silently retimed, and render fences may produce gaps. Most automated tests
use synthetic profiles. The profile-level runtime test checks single-note MIDI
ordering and duration without loading a plugin. The bundled profile exposes
Normal Key labels `E3–C7` as input-key identifiers and the chord/shape/articulation
and Play Key combinations described in the current score/API contract;
RMS thresholds do not establish the intended sound or sounding pitch. The issue #3, #4, #6, #7, #9 and
#10 records document bounded milestones, not blanket validation of every
feature, patch, key or output device. See [verification records](../docs/verification/README.md)
and the [current score/API contract](../docs/score-stream-contract.md).

## Experimental VST3 host

`humming_vst_host` is an experimental host. Run it from a dedicated, empty
project directory, not from the repository: its working directory owns
`score_stream.db`, `score_archive`, `hummingbird_state.bin` and recovery files.
When using a separate project directory, pass `--profile` with the profile's
absolute path; the default profile path is relative to the working directory.
The default plugin is `C:\Program Files\Common Files\VST3\Kontakt 8.vst3`;
`--plugin` overrides it. The host does not scan plugin directories. `--gui`
opens the plugin editor for manual patch selection. Use Stop and wait for the
save-ready status before closing. Without `--gui`, startup is headless and
restores the project's state file if present, after the recovery check. No
audio or MIDI device is opened.
The host processes 48 kHz / 512-sample blocks on a separate thread. When
`--serve` or `--mcp` enables the API, rendered PCM is published to the bounded
queue and sent to a subscribed WebSocket client; the independent browser
receiver is documented in [`web-audio/README.md`](../web-audio/README.md).
Without API serving, PCM is not streamed. During state capture, plugin
processing is suspended at a block boundary. When PCM serving is enabled, the
render thread continues publishing silent blocks and advancing the PCM position.
Before loading an existing state the host rejects malformed JUCE VST3 state
envelopes without overwriting them. This is not proof that the plugin accepted
the contained state: JUCE's restoration API does not report that result.

For example, from the repository root, prepare an isolated project and use
absolute executable/profile paths (do not run until the operator is ready to
load the real plugin). This example assumes the Debug build in the short
`hs14-build` directory shown in the Windows instructions below. If using
[`docs/development.md`](../docs/development.md) instead, set `$build` to the
repository's `build` directory and `$configuration` to `Release` to match
those commands:

```powershell
$repo = (Resolve-Path .).Path
$build = Join-Path $env:USERPROFILE 'hs14-build'
$configuration = 'Debug'
$hostExe = Join-Path $build "$configuration\humming_vst_host.exe"
$profile = Join-Path $repo 'vst-host-server\instruments\hummingbird.yaml'
$project = Join-Path (Split-Path $repo -Parent) ('humming-project-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $project | Out-Null
Set-Location -LiteralPath $project
& $hostExe --gui --serve --profile $profile
# Stop, confirm Stopped/Ready, then close the editor; later start in this project with:
& $hostExe --serve --profile $profile
```

Starting without arguments enables the local score WebSocket API. With other
options, add `--serve` to enable it, or `--mcp` for that API
plus newline-delimited MCP on stdin/stdout. `--port N` optionally changes the
loopback port (default 8765). The WebSocket `{"type":"saveState"}` and MCP
`savePluginState` commands use the same host state service. An ordinary
`humming_stream_server` without a host returns `PluginStateUnavailable`.
The host serializes state capture on the JUCE message thread after the render
thread acknowledges suspension; concurrent requests return `PluginStateBusy`.
The adapter waits at most 15 seconds. `PluginStateTimeout` has an indeterminate
outcome: a plugin may still complete an in-flight save, so inspect state before
retrying. GUI-close saves use the same coordinator.
During controlled `vp run serve` shutdown, the host requests playback stop and
waits for its processed receipt and cleanup before saving.

`PluginRender` accepts the composition's optional injected `PlaybackRuntime`:
it sends profile initialization and sample-offset MIDI to the plugin. A refused or
partially consumed block still processes 512 plugin samples, while the
unconsumed score does not advance. This can cause an audible gap or timing
discontinuity; gap-free playback is not guaranteed. The host loads the
specified profile and uses its explicit mappings. The bundled profile maps
Normal Key labels `E3–C7` to MIDI input keys, with no chord mappings; these
labels are not a claim about sounding pitch. The separate score-only server
has no playback engine.

Synthetic tests cover MIDI offsets and generated audio through a project-built
VST3, save failures/concurrency, WebSocket and MCP saves, state restore,
headless startup, and shutdown. Limited real-Kontakt score playback and
save/restore observations on verification copies are recorded in the
[historical score/save cycle](../docs/verification/issue-8-score-save-cycle.md)
and [PCM contract](../docs/pcm-stream-contract.md). They do not establish pitch
for the current Normal Key labels, other patches/keys, or physical-speaker audio
quality. A plugin may itself block inside `processBlock` or state capture; this
host cannot guarantee third-party internals are nonblocking.

### State-save rendering and earlier interruption

The render thread emits silent PCM while plugin processing is suspended, and
state-file replacement runs on a separate thread after capture. Admission requires
a processed stop receipt and settled playback cleanup; plugin output silence is
not a save condition. Capture and playback mutations are mutually excluded. GUI
save failures can be retried.
Do not apply the experimental path to original instruments or patches.

The synthetic `AudioProcessor` diagnostic below checks for silent PCM during
the render fence and a slow capture; it does not prove per-block deadlines:

```powershell
Set-Location build
.\Debug\humming_plugin_host_test.exe --require-continuous
```

Before the silent-PCM change, in three Debug runs, a 160 ms delayed message loop produced **0** process calls;
a separate 160 ms state capture also produced **0** calls, with no overlapping
state/process calls. The same test measures a 160 ms no-save baseline and
requires at least 15 calls in each interval; this count is necessary but is
not sufficient to prove per-block deadlines. No real plugin is loaded.

#### Isolated concurrent VST3 observation

`humming_vst_concurrent_capture` intentionally bypasses the production save
coordinator **only in the test**. It loads the project-built synthetic VST3,
initializes it at 48 kHz / 512 samples, and runs the normal `PluginRender`
thread through a timestamping proxy. A test-only MIDI event arms the synthetic
plugin's atomic instrumentation. The message thread invokes the JUCE VST3
instance's `getStateInformation`; the synthetic component holds its state call
for at least 160 ms, counts overlapping process calls and marks their audio.
No device, real plugin, state file, or user configuration is used.

From the repository root, after building the target in both configurations:

```powershell
cmake --build build --config Debug --target humming_vst_concurrent_capture_test
cmake --build build --config Release --target humming_vst_concurrent_capture_test
ctest --test-dir build -C Debug -V -R '^humming_vst_concurrent_capture$'
ctest --test-dir build -C Release -V -R '^humming_vst_concurrent_capture$'
```

The trace gives wrapper and component state start/end, every wrapper process
call's start/end and start-to-start interval, the synthetic capture marker,
and interval/duration maxima. Times are relative to the wrapper state-call
start. The interval statistics include callbacks crossing capture boundaries;
the reported interval excess is the largest start-to-start interval minus
512/48000 seconds, clamped to zero, not an absolute deadline analysis.

In three consecutive runs per configuration on this machine, all six recorded
15 starts and 15 synthetic overlap/audio markers during the component's
160 ms-plus capture. The component confirmed its call was on the message
thread. Debug maximum start intervals were 11.040, 10.951 and 11.120 ms;
Release maxima were 11.219, 11.347 and 12.207 ms. The nominal period is
10.667 ms. The respective largest interval excesses were 0.373, 0.284, 0.453,
0.552, 0.680 and 1.541 ms, and the maximum measured process-call durations
were 0.209, 0.219, 0.224, 0.043, 0.049 and 0.064 ms. These are observations,
not real-time guarantees: the test only requires observable overlap, not every
deadline. Synthetic state and audio share only atomics for this experiment;
it does not test contention or mutable state inside Kontakt. The production
fence remains in place. During that fence the host now emits silent PCM rather
than calling the plugin.

[JUCE's pinned VST3 wrapper](https://github.com/juce-framework/JUCE/blob/3af3ce009f6a02f6fa651008fffb5b41743a9fab/modules/juce_audio_processors/format_types/juce_VST3PluginFormat.cpp#L3290)
requires state calls on the message thread and does not take its process mutex
in `getStateInformation`. The [VST3 threading model](https://steinbergmedia.github.io/vst3_dev_portal/pages/Technical%2BDocumentation/API%2BDocumentation/Index.html#vst-3-threading-model)
places state calls on the UI thread and processing on the audio thread; Steinberg
also [describes state changes while processing continues](https://forums.steinberg.net/t/clarification-about-icomponent-setstate-and-icomponent-getstate/201878).
Thus concurrent calls are not categorically prohibited by VST3, but JUCE does
not provide a generic lock-free state snapshot or a deadline guarantee for
arbitrary plugins. Removing the host fence would rely on plugin-specific
thread safety and could block inside the plugin; Kontakt has not been tested.
`suspendProcessing` or a callback mutex would instead produce silence or
block, not satisfy continuous processing.

The host cannot bound a slow `getStateInformation`. It does not assume that
Kontakt permits concurrent state capture and processing.
## MIDI conversion boundary

`HummingbirdMidi` converts the fixed profile loaded by `humming_vst_host` into
ordered MIDI actions used by the playback runtime. It rejects incomplete or
invalid assignments. `instruments/hummingbird.yaml` currently records explicit
single-note input-key mappings, the displayed Normal Key label range, MIDI
channel, velocity, stage gap and Auto Sustain off value. It has no chord
mappings, so the active profile does not expose chord notation or strum
articulations. The bundled single-note selection gap is 50 ms, supported by the
limited comparison and original-score replay in
[`docs/verification/issue-73-tempo-playback.md`](../docs/verification/issue-73-tempo-playback.md).
The earlier 100 ms observations remain in
[`docs/verification/issue-6-single-selection.md`](../docs/verification/issue-6-single-selection.md).
Neither value establishes a minimum for every note or a pitch guarantee. The profile does
not validate the loaded Kontakt configuration or establish sounding pitch.

The converter returns initialization CCs and per-note actions on a 1-based MIDI
channel. Selection and shape NoteOns precede the score onset by one or two
configured time gaps; their NoteOffs precede the next stage in vector order.
The trigger starts at onset and its NoteOff is anchored to the score note's end,
not the measure boundary. The production playback runtime resolves score
positions through the tempo map, supplies pre-roll, preserves event order, and
tracks active notes. Selection/shape state is channel-wide; conflicting
pre-roll or simultaneous triggers are rejected rather than silently retimed, so
gap-free playback is not guaranteed. The converter itself does not schedule
notes, enforce playback state, verify Kontakt settings, or establish
chord/single pitch alignment.

## Locked dependencies

- C++20 and CMake 3.24 or newer.
- JUCE 8.0.10, fetched with CMake `FetchContent` at commit `3af3ce009f6a02f6fa651008fffb5b41743a9fab`.
- SQLite 3.46.1, fetched as the official `sqlite-amalgamation-3460100.zip` archive with a SHA-256 hash.
- IXWebSocket 11.4.5, fetched with CMake `FetchContent` at commit `c5a02f1066fb0fde48f80f51178429a27f689a39`.
- yaml-cpp 0.8.0, fetched with CMake `FetchContent` at commit `f7320141120f720aecc4c32be25586e7da9eb978`.

IXWebSocket is configured with `USE_TLS=OFF`, `USE_OPEN_SSL=OFF`, `USE_MBED_TLS=OFF`, and `USE_ZLIB=OFF`. The WebSocket server binds to `ws://127.0.0.1:8765` by default. No system-wide installation is needed.

## Windows configure, build, and test

The following environment details are a historical local verification record:
Visual Studio 2022 Community MSVC 14.42, Windows SDK 10.0.22621.0, and bundled
CMake 3.29. The repository's current supported setup and commands are in
[docs/development.md](../docs/development.md).

From the repository root, invoke the bundled CMake and CTest directly. A short build/dependency root avoids Windows path-length failures:

```powershell
$cmake = 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$ctest = 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
$build = Join-Path $env:USERPROFILE 'hs14-build'
$deps = Join-Path $env:USERPROFILE 'hs14-deps'
& $cmake -S vst-host-server -B $build -G 'Visual Studio 17 2022' -A x64 -DCMAKE_CXX_STANDARD=20 "-DFETCHCONTENT_BASE_DIR=$deps"
& $cmake --build $build --config Debug --parallel 2
& $ctest --test-dir $build -C Debug --output-on-failure
& $cmake --build $build --config Release --parallel 2
& $ctest --test-dir $build -C Release --output-on-failure
```

The Windows backend GitHub Actions workflow also fetches dependencies and builds and tests both configurations on a fresh Windows 2022 runner.

The score-only server stores `score_stream.db` and `score_archive` in its
working directory. Do not start it from the repository or another project
directory. Create a dedicated, empty project directory and launch the
executable from there:

```powershell
$repo = (Resolve-Path .).Path
$build = Join-Path $env:USERPROFILE 'hs14-build'
$server = Join-Path $build 'Debug\humming_stream_server.exe'
$project = Join-Path (Split-Path $repo -Parent) ('humming-score-project-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $project | Out-Null
Set-Location -LiteralPath $project
& $server
```

The WebSocket API listens only on `127.0.0.1:8765`; send a JSON command with a
`type` field. An Origin header, if present, must be an `http` or `https` origin
whose host is exactly `localhost` or `127.0.0.1`, with an optional valid port.
Other, malformed, and duplicate Origins are rejected before upgrade. Clients
without an Origin header are allowed. This prevents untrusted websites from
accessing the API through a browser; it is **not authentication**: local
processes can omit or spoof Origin and access the API. IXWebSocket clients
automatically send a `ws` Origin unless explicitly overridden; use a permitted
`http` or `https` Origin with those clients. The handshake is limited to 8 KiB
per line, 64 KiB overall, and 127 header fields.

`--mcp` additionally serves newline-delimited MCP JSON-RPC on
standard input/output in the same process, and exits when stdin closes. Both
adapters use the same stream and revision checks. Writes return the new
revision; obtain a fresh revision before retrying a failed or uncertain write.
Score and tempo payloads do not accept `requestId`. Commands are limited to
1 MiB and JSON nesting depth 64.

The score-only server's default capabilities are empty, so it rejects notes
such as `E3`; the following example appends an empty measure. Use
`humming_vst_host.exe` with its profile for supported single-note playback.

For example:

```json
{"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]}
```

In MCP, call `applyScoreBatch` with the same arguments, omitting `type`.
Score tempo events are read with each measure and edited through
`applyScoreBatch`'s `tempoChanges` field. `getTempoMap`, `updateTempoMap`, and
`applyScoreTempoBatch` are not public commands. `setPlaybackTempo` remains a
transient playback-only control. `listMeasures`, `getMeasure`,
`getNotationCapabilities`, `getPlaybackStatus`, and `startPlayback` share the
same argument names. `getStorageMetrics` exposes storage usage, limits, and
available disk space. Archival and snapshot replenishment are internal
integration boundaries, not remote commands.
# PCM streaming

The implemented #9/#10 wire format, subscription, and backpressure contract is
documented in [`docs/pcm-stream-contract.md`](../docs/pcm-stream-contract.md).
