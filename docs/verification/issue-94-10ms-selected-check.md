# Issue #94: limited check of the selected 10 ms value

## Scope and outcome

After the user selected 10 ms as the operating value, Issue #94 was narrowed
from finding the shortest common gap to recording the selected 10 ms cases.
This check does not compare gaps to establish a minimum.

The audition pack contained 12 cases at 10 ms: C/G, standalone/single-note
transition, three repeats each. The user listened to all 90 clips, identified
the candidate chord labels and transition conditions correctly, and reported
no audible difference attributable to the tested gaps. Confidence, shape and
strum direction were excluded from the questions, so listening did not verify
those properties.

In the separate GUI-correlated run, the 10 ms cases' post-trigger fretboard
display matched the corresponding input-labelled 100 ms control display. The
direction indicator matched the down control. Captures were made roughly
0.4–0.8 seconds after the trigger; these are display observations, not proof
of the plugin's internal state at trigger time or of every sounding string.

## Limits

The 100 ms controls are input-labelled references, not independent acoustic
ground truth. The open-set audio classifier failed its predeclared validation
gate and was not used to classify candidate recordings. The recorded evidence
therefore does not independently establish every voice, the exact shape of
the Hybrid sound, or physical strum order. It also does not establish 10 ms
as a minimum or generalize to other settings.

Issue #100 owns the bundled 10 ms operating setting and its automated
profile/playback/score-validation checks. Any future claim about independent
Hybrid voicing or direction requires a separate valid reference method.
