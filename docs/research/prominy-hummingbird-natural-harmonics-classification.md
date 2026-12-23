# Prominy Hummingbird Natural Harmonics classification

## Official manual

The official manual groups Natural Harmonics and FX1–FX4 under the **FX Instruments** family, but lists Natural Harmonics separately from the numbered FX instruments:

| Manual instrument number | Feature | Manual classification |
| --- | --- | --- |
| 3 | Natural Harmonics | FX Instrument |
| 4 | FX1 | Harmonics |
| 5 | FX2 | Percussion |
| 6 | FX3 | Slides |
| 7 | FX4 | Noise |

The manual gives Natural Harmonics and FX1 separate default Instrument Select switches (pp. 17–18). Play Keys are a separate feature family (p. 24). Therefore Natural Harmonics is not FX1, and is not a Play Key; it is a distinct member of the manual's broader FX Instruments family.

Sources: [Hummingbird User Manual, p. 17](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=17), [p. 18](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=18), [p. 24](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=24), and [p. 40](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=40).

## Repository comparison

The score now maps Natural Harmonics to `kind: "singleNote"` with label notation E3–A6 and `articulation: "naturalHarmonics"`. Selection key 37 and input keys 64–105 are in that articulation's profile mapping. Numbered FX are distinct: FX1 `harmonicsFx` uses selection key 35 and input keys 64–79; FX2 `percussionFx` uses key 39 and 64–97; FX3 `glissFx` uses key 34 and 64–81; FX4 `noiseFx` uses key 33 and 64–83. These ranges reflect the user's explicit approval of the report's Good rows. The profile mapping is not, by itself, live audio verification.

The score contract currently allows FX notes with numeric input-key notation and an articulation (`docs/score-stream-contract.md`). The manual establishes the instrument grouping and identities, but does not prescribe the score API's `kind` or articulation names.

## Natural Harmonics MIDI sequence

The manual's default selection is **C#1**, MIDI Note On 37; then play a **Normal Key from E3 through A6**, MIDI notes 64–105 (pp. 18, 102, 132). The assignment can be customized (p. 38). The manual does not state when the selection key must receive Note Off, whether the selection persists after release, or a required millisecond gap. Its sequencing/timing guidance on p. 26 is specifically for selecting a string or chord shape as well.

The current profile maps selection key 37 and input notes 64–105. The MIDI converter sends selection Note On 50 ms before onset, selection Note Off at onset, then trigger Note On at onset and Note Off at note end (`vst-host-server/src/hummingbird_midi.cpp`, `HummingbirdMidi::convert`). The 50 ms lead and selection Note Off timing are implementation choices; the manual does not prescribe them.

Sources: [Hummingbird User Manual, p. 18](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=18), [p. 26](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=26), [p. 38](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=38), [p. 102](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=102), and [p. 132](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf#page=132).
