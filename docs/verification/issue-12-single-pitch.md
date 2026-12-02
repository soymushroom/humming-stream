# Issue #12: single-note pitch observation

Status: comparison recorded; mixed playback is not released.
The historical MIDI 96 spectral observations do not establish its
fundamental pitch or a score-to-key range mapping. The later low-key probe adds
time-domain evidence for MIDI 64 only; it does not establish chord agreement
or release readiness. The [production comparison](issue-3-production-comparison.md)
later records C/G strums and single-note candidates in the same process;
mixed playback remains outside the release scope.

## Configuration

- Windows host, Kontakt 8 Player 8.14.1 VST3, Hummingbird 1.26.
- `Hummingbird_stereo` loaded from the library browser; its displayed name was
  not independently matched to a particular NKI file.
- JUCE 8.0.10, 48 kHz, 512-sample blocks and MIDI channel 1. No OS audio
  device or virtual audio/MIDI device was opened.
- The instrument was not intentionally saved or overwritten. A temporary VST
  host-state file captured after loading is required but is not in this repo.

## Isolated MIDI 96 observation

Build the diagnostic described in `issue-3-hummingbird-key-chord.md`, then
provide a new output path and run:

```powershell
<build-dir>\issue3_chord_measure.exe <kontakt-vst3> <state-file> <output.csv> --pitch96
```

Both the CSV and companion `.f32` must not exist. Keep the state and generated
audio outside the repository. The diagnostic renders for 84 seconds to allow
instrument loading. At 60 seconds it sends CC 54 = 127 and CC 24 = 0. At 61,
66, 71, 76 and 81 seconds it plays MIDI notes 96, 95, 96, 97 and 96 for one
second each. Before each note it sends CC 120 = 0 at -600 ms, single-note
Instrument Select 40 NoteOn at -200 ms and NoteOff at -100 ms. NoteOn velocity
is 100. At 83.5 seconds it sends CC 120 = 0.

In the recorded run, all three MIDI 96 trials had zero stereo PCM peak between
190 ms and 10 ms before NoteOn. An FFT of the channel mean from 90 to 290 ms
after NoteOn, using a Hann window and 131072 points, gave approximate peak
magnitudes 6.13 near 526 Hz and 24.08 near 1048 Hz in each trial. MIDI 95
and 97 had stronger peaks near 495 and 556 Hz, respectively. The 96 pattern
also occurred in the first trial, with no preceding note in this run.

The weaker lower-frequency component could be a fundamental or another
component; these measurements alone do not decide. No conclusion about a
fixed octave offset, other keys, or a code change follows. The `PresetSlotManager`
and `VirtualUnlock` messages were again observed, with unknown cause and effect.

## Isolated low-key periodicity probe

The same diagnostic accepts `--pitch-low`. It uses the same reset, selection,
velocity and one-second NoteOn/NoteOff procedure as `--pitch96`, but the inputs
at 61, 66, 71, 76 and 81 seconds are 64, 67, 64, 67 and 64:

```powershell
<build-dir>\issue3_chord_measure.exe <kontakt-vst3> <state-file> <new-output.csv> --pitch-low
```

In the recorded run, the process exited with zero and the source state SHA-256
was unchanged. Every interval from 190 to 10 ms before NoteOn had exactly zero
stereo PCM peak. No audio device was opened or patch saved.

For each channel, analyze the 300 ms windows starting 120 and 500 ms after
NoteOn. Remove the mean, then calculate mean squared differences between the
first 13,000 samples and their shifts from 1 through 1,400 samples. Divide each
difference by the cumulative mean through that lag. Starting at lag 48, take
the first local minimum below 0.1 and interpolate its lag with the neighboring
three-point parabola; frequency is 48,000 divided by that lag. This
cumulative-mean-normalized difference procedure distinguishes a weak fundamental
from a stronger second harmonic rather than taking the largest FFT peak.

| Input and trial | Left channel, 120 / 500 ms (Hz) | Right channel, 120 / 500 ms (Hz) |
| --- | --- | --- |
| 64, first | 82.5490 / 82.5679 | 82.6208 / 82.6427 |
| 67, first | 99.2580 / 98.8609 | 98.5828 / 98.2462 |
| 64, second | 82.5495 / 82.5679 | 82.6211 / 82.6427 |
| 67, second | 99.1131 / 98.6479 | 98.7356 / 98.2891 |
| 64, third | 82.5495 / 82.5679 | 82.6211 / 82.6427 |

For input 64, the left-channel normalized difference at the selected full
period was 0.0224-0.0253; at half that period it was 0.2938-0.9943. The lower
periodicity is therefore not interchangeable with the stronger approximately
165 Hz spectral component. These repeated estimates are consistent with
scientific E2 (82.4069 Hz) in this restored patch, not E3/E4 inferred from a
Kontakt label or MIDI input number.

This supports a one-key E2-to-input-64 candidate, not an octave correction for
other keys. Input 67 shows more channel/window variation and is not published
as a map here. Playback through the score runtime, NoteOff/stop, safe save,
restore and replay with an explicitly guarded map are still required. The
`PresetSlotManager`/`VirtualUnlock` diagnostics remain unexplained.

The later [score/save/restore experiment](issue-8-score-save-cycle.md) completed
those E2-only runtime checks. The production comparison also found a C3
candidate whose early periodicity estimate exceeded the declared 15-cent
tolerance. Nearby spectral components alone do not prove chord/single
agreement, considering voicings, harmonics and channel/window variation.
That candidate is not adopted, and this report does not approve mixed playback.
