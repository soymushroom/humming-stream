# BPM changes and dense single-note playback (#73)

## Two independent failures

The original revision-7 score at 140 BPM / 48 kHz contained adjacent A3 notes
whose old sample calculations gave an end of 740572 and the following onset of
740571, excluding the common pre-roll. Rounding onset and duration separately
created a false one-sample overlap. The fix integrates each note end from the
same plan origin as its onset and rounds only after exact tempo integration,
including across bounded read-ahead windows. Genuine overlapping MIDI keys
remain rejected.

Review found a second rounding boundary: resetting the origin on each
read-ahead continuation discarded fractional samples while held voices kept
their original end. A public-runtime regression uses three one-beat windows
at 140 BPM: an A3 lasting 5/2 beats, an empty window, then A3 at beat 1/2.
Before the continuation fix,
`humming_playback_runtime_test.exe --fractional-tempo-windows` failed with
`finish repeated key across fractional tempo windows`. After carrying the
exact fractional sample phase into both the next plan and its clock, the test
delivers both NoteOn/NoteOff pairs. Window lengths are now 20571, 20572 and
20571 samples, rather than independently rounding each to 20571. Inverse
clock positions include that phase when applying a live tempo edit.

A follow-up review supplied a live-edit counterexample, reproduced by the
same command: after the first window and 10000 samples of the second, apply
90 BPM. Reconstructing a held voice's remaining beats from its rounded sample
count lost its note-end fraction, placing its retimed release at 32446 while
the next same-key onset was 32445. Plans now retain exact end phases alongside
their sample deadlines on the worker side. Only metadata matching the actual
voice ledger is carried between windows; tempo capture restores the fraction
before converting remaining samples to beats. No score rescan or render-thread
fraction arithmetic is needed. The regression passes uninterrupted playback,
one live change, and a second live change while the same note is held.

The same phase is retained through WaitingForData and appended-score
continuation, including time spent waiting and tempo edits in that state.
`--fractional-tempo-windows` also reproduces and fixes the same-key waiting
append case; a variant renders 1000 waiting samples, changes to 90 BPM, and
appends the retrigger at its exact remaining beat offset. The existing
`--waiting-append-short-voice` regression now asserts that a positive
sub-sample remainder survives 120 -> 400 -> 90 BPM edits during preparation:
the held release occurs one sample after the new score trigger, not at it.
Preparation already rendered is not replaced with the full startup allowance
on each edit (the final trigger/release offsets in this case are 71/72).
Already-due nonpositive exact remainders remain due.

The rebuilt host then reported a different error at revision 8 / 180 BPM:
`overlapping MIDI selection sequences`. A sixteenth note lasts 83.333 ms at
that tempo, less than the bundled 100 ms selection sequence. Two notes suffice
to reproduce this through the public tempo/start commands and real render
loop. The same notes pass at 140 BPM. This is not a stale binary or rounding
error. The original fix's short regression tests did not establish that the
full score would play at every requested tempo.

The minimal dense regression is
`humming_playback_runtime_test.exe --dense-tempo`: two consecutive sixteenth
notes after public stopped-tempo Apply/start commands. With the 100 ms profile,
180 BPM reports `PlaybackScheduleConflict: overlapping MIDI selection sequences`;
with 50 ms it delivers both trigger/release pairs at 180 and 240 BPM.
Both dense-note and cross-window regressions are included in the default
runtime test invocation, not only their command-line selectors.

Repeated browser runs exposed a live-edit preparation boundary as well:
140 -> 180 BPM at beat 7/50 leaves only 1760 samples before the next
sixteenth-note onset, less than the required 2400-sample selection lead.
The host correctly rejected that unprepared plan with
`insufficient MIDI pre-roll`; this was not a flaky browser-only timeout.
The deterministic `--dense-tempo` regression now includes this case.
Ledger replans calculate and add only the missing MIDI preparation (640
samples here). During that preparation score time stays at the accepted
next-unrendered position and active notes are extended by the same amount.
All future starts and ends retain their relative score timing. This may
briefly prolong a sounding note on a near-onset live edit; it does not
silence the note, shorten the measured selection gap or disable validation.
Start/seek and ordinary continuation still reject insufficient preparation.
Repeated live edits during this preparation retain only the unrendered
allowance and any newly missing MIDI lead time, rather than resetting the
full startup allowance. Both variants run in the default runtime suite.
The design source explicitly records this bounded preparation exception to
next-block tempo application.

## Real-instrument timing comparison

On Windows, the installed Kontakt 8 VST3 restored a copy of the active project's
Hummingbird host state. The original state was not saved or modified; its
SHA-256 was unchanged after the runs. All generated states, DBs and PCM stayed
in ignored project build directories. No OS audio/MIDI device was opened.
The historical environment identifies Kontakt 8 Player 8.14.1 / Hummingbird
1.26; this run did not independently reconfirm those displayed version labels.

The diagnostic's `--single-selection-gap` mode renders at 48 kHz / 512 samples,
channel 1, velocity 100, CC24 = 0 and CC54 = 127. After a 60-second loading
allowance, it tests input keys 64, 67, 72, 76, 81 and 86, first at 100 ms then
at 50 ms. Before each trial it sends CC120, selects major instrument key 28,
then selects no-legato single-note key 40. Selection NoteOff precedes the
Normal Key NoteOn at the same sample. Each note lasts one second.

Both timings produced finite, nonzero audio on all six inputs. Selection
intervals were exactly silent, as were the windows 300-400 ms after NoteOff.
For onset +120-900 ms, stereo RMS for 50 ms versus 100 ms was respectively:

| Input key | 100 ms RMS | 50 ms RMS |
| --- | ---: | ---: |
| 64 | 0.04084 | 0.03214 |
| 67 | 0.02769 | 0.02412 |
| 72 | 0.02368 | 0.02583 |
| 76 | 0.02441 | 0.01868 |
| 81 | 0.02367 | 0.01868 |
| 86 | 0.02022 | 0.01939 |

Waveforms were not bit-identical. Their strong autocorrelation periods agreed
within one sample for the first five inputs; input 86 selected periods 489
and 163 (a 3:1 multiple). This is a timing/selection comparison, not a sounding
pitch or octave certification. It does not establish a minimum reliable gap,
every exposed key, other patches, chords or arbitrary density. The diagnostic
exited with code 0. Kontakt's previously observed `VirtualUnlock` error-158
shutdown diagnostics also occurred; their cause remains unknown.

The bundled single-note gap is changed to the measured 50 ms candidate.
Every note still receives its selection message; score onsets and durations
are not compressed or shifted to fit. The conservative selection, same-key,
stage-separation, pre-roll and capacity checks remain active.

## Original-score replay

Separate production Release host runs used a fresh DB and separate copies of
the original saved state. The original 17 measures were captured read-only
through the local API; no original DB edits or retagging were performed.

| Selection gap | BPM | Result | Stereo peak |
| --- | ---: | --- | ---: |
| 100 ms | 140 | WaitingForData, no error | 0.30139 |
| 100 ms | 180 | Stopped, selection-sequence conflict | 0 |
| 50 ms | 140 | WaitingForData, no error | 0.30459 |
| 50 ms | 180 | WaitingForData, no error | 0.30667 |

Successful runs produced finite stereo PCM and traversed the complete score.
Both owned production hosts exited normally with code 0. Nonzero PCM is not
proof that every individual note was acoustically distinct, nor physical
speaker verification. The automated synthetic tests separately assert
individual trigger/release delivery and exercise the real browser Apply,
public HTTP MCP/control API, host render and end-of-score path.

The original score was also replayed through headless Chrome against a separate
real Kontakt production host using the bundled 50 ms profile. BPM was entered
in the actual UI and submitted using Apply, followed by Play:

| UI operation | Completion | PCM blocks (512 frames) | Stereo peak |
| --- | --- | ---: | ---: |
| Stopped: apply 140 BPM, play | Last measure, WaitingForData, no error | 2815 | 0.30765 |
| Stopped: apply 180 BPM, play | Last measure, WaitingForData, no error | 2186 | 0.30667 |
| Play at 140, apply 180 while playing | Last measure, WaitingForData, no error | 2267 | 0.31290 |

All samples received in those runs were finite, and the browser reported no
runtime errors. The live edit added an automation point at the next unrendered
position rather than rewriting the first tempo point. Audio was observed via
the production PCM WebSocket, not by listening to physical speakers.
The owned host exited with code 0, and the original saved-state SHA-256
remained unchanged.
