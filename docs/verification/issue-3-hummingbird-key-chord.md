# Issue #3: Hummingbird key and chord verification

Status: assignments recorded for the adopted no-legato single-note setting.
The C/G recognition and Strum observations apply only to the configuration below.
Later production-host observations correlate User Chord
1/2 selection with their GUI names; arbitrary roots, other chords and other
performance settings remain unverified. Unverified mappings are not release
profile values. See the [production follow-up](issue-3-production-comparison.md)
for the separate score-driven observations and limits.

## Configuration and GUI observations

- Windows host; Kontakt 8 Player 8.14.1 VST3; Hummingbird 1.26.
- Loaded `Hummingbird_stereo` via Kontakt's library browser. Its displayed name
  was not independently matched to a particular NKI file.
- JUCE 8.0.10, commit `3af3ce009f6a02f6fa651008fffb5b41743a9fab`, 48 kHz,
  512-sample blocks and MIDI channel 1. No OS audio device or virtual audio/MIDI
  device was opened.
- The source instrument was not intentionally saved or overwritten. A temporary
  VST host-state file was captured after loading the instrument; it is not
  included in this repository.
- On the GUI, no-legato single-note Instrument Select was E1 (MIDI 40), major
  was E0 (28), minor was D#0 (27), and shape 1 was F7 (113). Strum 1 was C2
  (48); the Normal Key range was shown as E3–C7.
- User Chord 1 and 2 were shown with G#0 (32) and C#0 (25), respectively.
  GUI labels alone do not prove their MIDI behavior. User Chord 1's displayed
  shape had open strings 1, 2 and 6, fret 1 on string 3, fret 2 on strings 4
  and 5, and string 6 selected as root.

## Recognition and trigger experiment

The diagnostic in `diagnostics/issue-3/chord` restores a binary JUCE plugin
state captured after loading the instrument. The verified build uses an x64
MSVC developer environment, CMake, Ninja, and an existing JUCE checkout; make
sure CMake and Ninja are on `PATH`. Provide a non-existing output path:

```powershell
cmake -S diagnostics\issue-3\chord -B <build-dir> -G Ninja -DCMAKE_BUILD_TYPE=Release -DJUCE_SOURCE_DIR=<juce-dir>
cmake --build <build-dir>
<build-dir>\issue3_chord_measure.exe <kontakt-vst3> <state-file> <output.csv>
```

The program renders without opening an audio device. After 60 seconds of
rendering it sends CC 54 = 127 and CC 24 = 0. For each of the following inputs
it sends the selection NoteOn(s) at the same sample, selection NoteOff(s) and
shape 1 NoteOn at +100 ms, shape NoteOff and Strum 1 NoteOn at +200 ms, and
Strum NoteOff at +1200 ms. There is no CC 120 between cases. Each NoteOn uses
velocity 100. The first selection starts at 60.8 s, with the others at 66.8,
72.8 and 78.8 s; CC 120 is sent at 83 s.

| Selection notes | Intended selection | Prominent frequencies after Strum (Hz) |
| --- | --- | --- |
| 0, 4, 7 | C major recognition | 130.7, 196.3, 330.0, 392.2 |
| 7, 11, 14 | G major recognition | 99.2, 146.1, 196.7, 247.2 |
| 32 | User Chord 1 candidate | 104.0, 262.2, 311.3, 415 |
| 25 | User Chord 2 candidate | 138.1, 277.2, 329.6, 415.6 |

The two recognition results contain prominent frequencies consistent with C
and G chord tones; this is not a full analysis of every string. The recorded
peak during each selection interval, from selection onset to just before the
Strum, was zero. Frequencies were calculated from the mean of both channels
using a Hann window from 0.1 to 0.9 seconds after Strum NoteOn, a 131072-point
FFT, and local peaks between 70 and 2000 Hz. In a separate test the higher
recognition inputs 12/16/19
(C) and 19/23/26 (G) also produced consistent peaks, with the same ordering
and 10 ms gaps, but with CC 120 between cases. Neither experiment establishes
the minimum reliable gap or behavior for other chords.

The single-key candidates produced different audio, but key 32 did not simply
match the E-shaped User Chord 1 shown in the GUI. Selection, root and shape
interaction for User Chords are not established by these observations.

## User Chord and shape ordering

The same diagnostic also accepts `--user-chord` and `--user-chord2`. Each
run restores the same saved state in a new process. After CC 54 = 127 and
CC 24 = 0 at 60 seconds, it sends CC 120 = 0 at 600 ms before each Strum,
a candidate selection NoteOn at -200 ms and NoteOff at -100 ms, and Strum 1
(48) NoteOn at onset and NoteOff after one second. In the second and fourth
cases only, shape 1 (113) is pressed at -100 ms and released at Strum onset.
The Strums start at 61, 66, 71 and 76 seconds. Velocity is 100; CC 120 = 0
is also sent at 83.5 seconds. The candidate sequences are:

| Mode | Selection keys in order |
| --- | --- |
| `--user-chord` | 32, 32, 25, 25 |
| `--user-chord2` | 25, 25, 32, 32 |

In the recorded runs, all four selection intervals per run had zero stereo
peak. The six strongest local peaks between 70 and 1000 Hz were computed
from the channel mean, 0.1–0.9 seconds after each Strum, with a Hann window
and 131072-point FFT. The following lists selected prominent components:

| Run and selection | Without shape key (Hz) | With shape 1 (Hz) |
| --- | --- | --- |
| First run, 32 then 32 | 104.0, 262.2, 310.9, 414.9 | 104.0, 261.8, 311.3, 415.3 |
| First run, 25 then 25 | 104.0, 311.6, 414.9, 494.0 | 137.7, 276.9, 330.0, 415.3 |
| Second run, 25 then 25 | 138.1, 277.2, 330.0, 415.3 | 137.7, 277.2, 415.6, 554.4 |
| Second run, 32 then 32 | 137.7, 276.9, 349.4, 415.6 | 104.0, 262.2, 311.6, 414.9 |

Without a shape key, the later candidate in each run retained prominent
components near the previous candidate's range; pressing shape 1 changed the
subsequent components. These observations indicate an ordering interaction,
not proof of the selected chord, root, shape or its MIDI mapping. The initial
shape in each restored state was not independently established, individual
strings were not isolated, and both `PresetSlotManager` and `VirtualUnlock`
messages occurred with unknown cause and effect. Further GUI-correlated tests
are required before publishing User Chord mappings.

The CSV stores each block's starting sample, stereo RMS and peak. The companion
`.f32` contains interleaved stereo float32 PCM starting at the first CSV
sample. Both output paths must be new; keep the state and generated audio
outside the repository. The tested host emitted `PresetSlotManager` and many
`VirtualUnlock` errors; their cause and effect remain unknown.
