# Issue #12: single-note pitch observation

Status: partial. These spectral observations do not establish the fundamental
pitch, score-to-key mapping, or pitch agreement between single notes and chords.
Do not treat them as verification of absolute pitch or release readiness.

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
