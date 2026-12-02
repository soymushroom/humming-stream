# Issue #4: Auto Sustain and NoteOff

Status: verified for the isolated input-64 setting below, with the limited
production-score follow-up recorded at the end. Other notes, chord endings and
the cause of Kontakt's diagnostics are not established by this report.

## Environment

- Windows host, Kontakt 8 Player 8.14.1 VST3, Hummingbird 1.26.
- JUCE 8.0.10, commit `3af3ce009f6a02f6fa651008fffb5b41743a9fab`.
- Loaded `Hummingbird_stereo` using the Kontakt library browser. Its displayed name
  was not independently matched to a particular NKI file.
- 48 kHz, 512-sample blocks, MIDI channel 1, two output channels.
- The diagnostic renders without opening an OS audio device or creating a virtual
  audio or MIDI device. Kontakt may write its own settings and caches.
- The source instrument was not intentionally saved or overwritten. A temporary
  VST host-state file was captured after loading the instrument; it is not included
  in this repository.

## Procedure

The verified build uses an x64 MSVC developer environment, CMake, Ninja, and an
existing JUCE checkout; make sure CMake and Ninja are on `PATH`. Supply the
Kontakt VST3 path, a binary plugin state previously captured with
`AudioPluginInstance::getStateInformation` after loading `Hummingbird_stereo`, and
an output CSV path:

```powershell
cmake -S diagnostics\issue-4 -B <build-dir> -G Ninja -DCMAKE_BUILD_TYPE=Release -DJUCE_SOURCE_DIR=<juce-dir>
cmake --build <build-dir>
<build-dir>\issue4_measure.exe <kontakt-vst3> <state-file> <output.csv>
```

The executable pumps the Windows message loop while rendering the plugin and waits
60 seconds before sending MIDI. The CSV contains each captured block's starting
sample, two-channel RMS and peak. It contains measurements, not raw audio. Keep
state and output files outside the repository; the output path must not already
exist. Sample positions are calculated at
48 kHz; MIDI messages use their sample offset within each 512-sample block.

| Time | MIDI |
|---|---|
| 60.0 s | CC 54 = 127 |
| 60.2–60.3 s | E1 (40) on/off, selecting no legato |
| 61.0–62.0 s | Hummingbird key label E3 (64) on/off, velocity 100 |
| 66.0 s | CC 120 = 0 |
| 68.0 s | CC 54 = 0 |
| 68.2–68.3 s | E1 (40) on/off |
| 69.0–70.0 s | Hummingbird key label E3 (64) on/off, velocity 100 |
| 74.0 s | CC 120 = 0 |

## Observations

Four runs gave the same measured results, including a run of the diagnostic
source in this directory. RMS values are calculated over blocks
whose starting sample falls in each interval, using the root mean square of the
block RMS values. With CC 54 = 127, the playing RMS was 0.0427423 over 61–62 s,
and the measured RMS from 0.2 to 1.0 seconds after NoteOff was zero.
With CC 54 = 0, the playing RMS was 0.0338538, the RMS from 0.2 to 1.0 seconds
after NoteOff was 0.0049828, and from 1.0 to 2.0 seconds was 0.0026354; the
playing interval was 69–70 s. NoteOff
therefore has an audible release; it does not make the waveform zero at the exact
event sample. This confirms the observed behavior for this note and setting, not
the behavior of all notes or controller values.

Kontakt emitted approximately 27,000 `VirtualUnlock` errors with Windows error 158
at shutdown in each run. Their cause and impact are unknown. The test injects MIDI
directly and does not verify NoteOff scheduling through the score application.
A `PresetSlotManager::selectSlot: slot not found` message also appeared in the
repeat run; its impact is unknown.

## Production-score follow-up

The [limited score/save/restore record](https://github.com/soymushroom/humming-stream/blob/c66bf731625bd5d6869cee51ae0dcb7e8db69cf5/docs/verification/issue-8-score-save-cycle.md)
uses production Release integration `9040513`, a copied verification state,
fresh DB, channel 1, selection 40, CC24 = 0, CC54 = 127, 100 ms selection gap
and velocity 100. Its private scientific `E2` mapping uses input 64; the older
`E3` labels above are Hummingbird key labels, not scientific score pitches.

The score requests `normal`, offset `0/1`, duration `2/1` at 120 BPM: a one-second
note. Initial append and explicit replay after saved-state restoration each
produced a finite nonzero signal, then exact-zero PCM before the later explicit
stop. Both hosts exited zero and the source state hash remained unchanged.

Analysis of the preserved stereo captures `kontakt-cycle-5On0sf/score-1.f32`
and `score-2.f32` gives:

| Capture | Frames | First / last nonzero frame | Trailing exact-zero frames |
| --- | --- | --- | --- |
| Initial append | 205824 | 6849 / 58206 | 147617 |
| Restored replay | 215552 | 5313 / 56670 | 158881 |

Both nonzero spans are 1.069958 seconds. RMS from 1.2 to 2.0 seconds after
detected onset is exactly zero in both captures. Thus the score path ends the
observed note with a release tail; it does not make the waveform zero at the
exact musical end sample. No physical-speaker timing or direct interception
of Kontakt's internal MIDI processing is claimed. Exact scheduled MIDI offsets
are covered separately by the scheduler's synthetic tests.

The subsequent explicit stop invalidated earlier silence, and the production
all-output-channel gate still required its own processed stop receipt and
94 consecutive finite exact-zero blocks before saving. This is separate from
the stereo release observation. General chord/NoteOff behavior remains outside
this one-key result; `PresetSlotManager` / `VirtualUnlock` diagnostics remain
unexplained rather than silently treated as resolved.
