# Limited real Kontakt score/save/restore cycle

This is a historical record of the save gate before issue #134. Current saves
still require a processed stop receipt and settled playback cleanup, but plugin
output silence is no longer an admission condition; see
[`architecture.md`](../architecture.md).

## Scope and environment

Integration commit `9040513` combines the initial-append/position fixes with
explicit mappings and legacy-DB protection. Its backend matches the original
PR #38 source. Debug and Release each passed 11 targeted integration tests,
including the public runtime, score/API, GUI, startup and PCM-save tests.
The original mapping unit `dd7d884` separately passed 16 tests per configuration.

The production Release `humming_vst_host.exe` then ran on Windows with Kontakt
8 Player 8.14.1 and Hummingbird 1.26, at 48 kHz / 512 samples. No synthetic host
or test-only hooks were used. The host opened no OS audio device.

Only a copied verification state and a fresh project/DB were used. The original
state's SHA-256 stayed unchanged. No source instrument or patch was saved.
Tuning/transposition settings came from that restored verification state and
were not changed by the host; their independent GUI inspection is not recorded
by this run. This result is therefore not a general preset/configuration claim.

The private verification profile used channel 1, velocity 100, a 100 ms stage
gap, single-instrument selection input 40, CC24 = 0 and CC54 = 127. Its only
single-note mapping was scientific `E2` to input 64, with `normal` articulation.
At the time of this experiment the bundled profile remained empty. The later
limited adoption below does not extend this measurement to other settings or
enable chord/single-note mixed playback.

## Executed sequence

Each host used the same isolated project with an ephemeral loopback API port:

```text
humming_vst_host --profile <verification-profile> --mcp --port <owned-port>
```

The controller kept MCP stdin open, used separate control and PCM WebSockets,
and serialized control commands. A response timeout would close the connection
and fail without retransmitting a mutation.

1. First boot reported `WaitingForData`, null position and revision 0. After
   60 seconds of sample-loading allowance, stereo output was exactly zero.
2. Set default tempo to 120 BPM with the current revision, then append one
   `4/4` measure containing the note below. First append automatically started
   playback; no explicit start was sent.
3. Capture 4.5 seconds of PCM. Scheduled NoteOff left 290 consecutive exact-zero
   stereo blocks before any explicit stop. Playback reached `WaitingForData`
   with no `lastError`. Saving in that state was asserted to return
   `PluginStateNotStopped`.
4. Send explicit stop. Earlier silence did not bypass the gate: nine completed
   save requests returned `PluginStateNotSilent`, then the tenth succeeded.
   The production gate requires that stop's processed receipt and 94 consecutive
   finite, exact-zero blocks across all plugin output channels. The stereo
   observer is not itself a replacement for that all-channel gate.
5. Close the sockets and MCP stdin. The owned host exited normally with code 0.
6. Boot again from the saved copy and the same DB. Revision remained 2, position
   was null and stored measures did not auto-replay. After the same loading
   allowance, explicitly start the saved measure.
7. The same note sounded, followed by 311 exact-zero stereo blocks before stop.
   Explicit stop again reset readiness: eight `PluginStateNotSilent` responses
   preceded a successful ninth save. The second host also exited with code 0.

```json
{
  "timeSignature": "4/4",
  "notes": [{
    "kind": "singleNote",
    "notation": "E2",
    "articulation": "normal",
    "beatOffset": "0/1",
    "duration": "2/1"
  }]
}
```

The note duration is one second at 120 BPM. Both captures had peak 0.204041,
finite samples and consecutive PCM frame positions without gaps/overlaps.
The second boot loaded the first save's state bytes. Its emitted pitch, rather
than the void return of `setStateInformation`, provides the limited semantic
restore check.

## Pitch check

The cumulative-mean-normalized difference procedure in
[the isolated pitch record](issue-12-single-pitch.md) was applied to 300 ms
windows starting 120 and 500 ms after detected onset, separately per channel.
The estimator was first checked against 48 kHz synthetic E2 and 440 Hz, both
alone and with a second harmonic three times as strong. All four estimates
were within 0.05 Hz of their reference.

| Boot | Left, 120 / 500 ms (Hz) | Right, 120 / 500 ms (Hz) |
| --- | --- | --- |
| Initial append | 82.5487 / 82.5679 | 82.6207 / 82.6428 |
| Saved-state replay | 82.5487 / 82.5679 | 82.6207 / 82.6428 |

These are +2.98 to +4.95 cents relative to scientific E2 (82.4069 Hz), within
the declared 15-cent tolerance. Selected-period normalized differences were
0.0173-0.0253, versus 0.1337-0.9944 at half the period, distinguishing the lower
periodicity from the stronger approximately 165 Hz harmonic. Matching windows
before/after restore differed by less than 0.5 Hz (the reported estimates agree
to the shown precision).

## Remaining boundaries

This verifies the limited one-key score -> NoteOff -> stop -> gated save ->
restart -> same-key replay -> save path in that copied state. Other keys,
articulations, chord selection/shape, chord/single-note pitch agreement,
browser output and physical speakers are not established by this run.
`PresetSlotManager` / `VirtualUnlock` diagnostics remain unexplained.
Generated state and raw PCM remain outside Git.

## Limited bundled-profile adoption

The bundled schema-version-2 profile adopts only scientific `E2` / `normal`
to input 64, using the channel, velocity, selection gap, selection key and
controller values recorded above. The evidence is the isolated three-trial
input-64 periodicity in [the pitch record](issue-12-single-pitch.md), the
known-frequency calibration and repeated save/restore score cycle here.
It is not a MIDI-number or key-label octave conversion.

Capabilities expose only that explicit spelling and articulation, without a
continuous range. Other pitches, aliases, chord mappings, single-note strums
and mixed playback are not released. Untagged or unknown-notation existing
DBs remain read-only for single-note changes and reject their single-note
playback; this adoption does not reinterpret or migrate them.

This is an operational gate for the measured saved configuration, not a
claim for every preset with the same displayed name. Operators must reverify
after changing the patch, tuning, transposition, key assignments, articulation
or saved plugin configuration. The application adds no validation flag,
fingerprint or startup prompt and continues to trust saved plugin state.
