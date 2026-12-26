# Issue #163: following-piece entry tempo

On integration `7b97fc3`, a disposable synthetic score was played continuously
through the current Release host, Kontakt 8 and a copy of the previously used
Hummingbird prototype state. The original state and its copy had matching
hashes after the run. The project had a new score database and used a separately
allocated loopback port; no connected MCP service or production score was used.

The first piece established 120 BPM. The following piece had no entry tempo and
two E3 normal-key notes, one beat apart. After the baseline pass, a single batch
inserted a one-beat, 60 BPM continuation before the following piece and added
120 BPM at beat zero of the unchanged following measure. Readback confirmed its
ID and both notes were preserved and the compensation was saved at revision 2.
Both passes reached `WaitingForData` without a playback error or status warning.

The 48 kHz stereo PCM stream had no sequence gaps in either capture. Using
5 ms, non-overlapping windows and the RMS of the larger absolute channel
sample, the first two attacks exceeding 0.001 were:

| Pass | Attack windows (seconds from capture start) | Separation |
| --- | --- | --- |
| Before insertion | 1.375, 1.870 | 0.495 s |
| After insertion and compensation | 2.330, 2.830 | 0.500 s |

These are approximate acoustic attack estimates, not MIDI timestamps or proof
of exact pitch, patch identity, sound quality or human listening. Separate
capture starts are not synchronized to playback commands, so their absolute
times should not be compared. The 0.5 s spacing is consistent with the
intended 120 BPM in this scenario.

The reusable `humming_vst_following_piece_tempo` test separately runs the
same compensation pattern through the actual playback renderer and synthetic
VST, whose audio transitions mirror its received note-on messages. At 48 kHz
it measured 24,000 samples before and after compensation, versus 48,000 with
the 60 BPM insertion and no compensation. This negative control is not a
Kontakt recording.

The isolated host exited normally using rollback, without saving plugin state.
Kontakt logged one preset-slot lookup error at startup and 4,890 VirtualUnlock
errors during shutdown; there were no other error lines. These errors limit
the conclusion to the observed two-note timing, not a clean Kontakt run or
general plugin-state correctness.

On integration of `f767bbc` over `aab00c6`, the Release synthetic VST playback,
following-piece tempo, score playback integration, realtime MIDI and MIDI
schedule tests all passed. The following-piece test again reported 24,000
samples before and after compensation and 48,000 without compensation. This
rerun did not repeat the Kontakt capture or resolve its logged errors.
