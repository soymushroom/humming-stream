---
name: humming-stream-composer
description: Compose and append a short piece to a humming-stream score through its MCP server. Use when asked to write, add, or continue a song, melody, or chord progression in humming-stream.
---

# Compose for humming-stream

Work only through the humming-stream MCP tools. Everything the server enforces (playable timing, allowed notation) comes back from the tools; read it there.

## 0. Check the server

The server must offer `validateScoreBatch`. When it is missing, stop and tell the user the humming-stream server needs updating. Nothing is appended in that case.

## 1. Decide the piece before any note

Write these down in your own words; the piece is done when each has an answer:

- **Mood and key**: one sentence, from the request.
- **Progression**: one chord per beat-group, with a role for every 4 measures (state, move, answer, resolve). Delay the resolution; speed up chord motion only just before the cadence.
- **Theme**: one short rhythmic idea (for example "two short notes up, two long notes sing"). Keep its identity, but state it in four forms across the piece: the plain form, a shifted form (starts an eighth early or late), a shortened form (drops or merges a note), and an answer form (the same shape with its long note moved). Pitches always follow the current chord.
- **Rhythm arc**: give each 4-measure role its own density. State is sparse, move adds notes and off-beat accents, the peak is the busiest, the ending thins out. Within a role, vary which beat the chord lands on and where the rests are. Fix the anchors so the variety stays coherent: the first measure of each role starts on the downbeat, and every measure still has one beat where the theme or the chord is clearly heard.
- **Harmonic rhythm**: most measures hold one chord for the whole measure, some change at the half measure, and the measure before a role change may carry a passing or turnaround chord. Use one chord from outside the key on purpose, once.
- **Peak**: one measure holds the highest note.
- **Ending**: close on a theme fragment and a long chord, with room for the sound to ring.

A request names mood and length; the other answers are yours, so two different requests give two different pieces.

## 2. Look up what the notation allows

1. `getPlaybackStatus` gives the current `revision`.
2. `getNotationCapabilities` with `chords` set to the chord names of your progression gives their shapes and articulations. Use only names it returns; names it lists under `unknownChords` need replacing.

## 3. Write the measures

Compose measure by measure as JSON for `appendMeasures`.

- Long melody notes sit on chord tones or tensions, so a chord change is audible from the melody alone.
- Chords ring: hold low-string chords for most of a measure and layer high strings above.
- Cutting (muted strums) belongs where the arrangement needs groove: under long melody notes and in answer measures. Move it around: on the offbeat in some measures, a single accent in others, and none in the sparse ones.
- Melody timing: mix long, short, and rest-led entries. Put one anticipation (a note just before the chord change) in each move or answer role, and leave a breath before the peak.
- Percussive hits and FX fill gaps in the melody.

## 4. Validate, repair, append

1. Send the measures to `validateScoreBatch` with the current `expectedRevision`.
2. When it reports violations, fix every one using each `suggestion`, then validate again. The step is done when it returns `valid: true`.
3. Send the same measures to `applyScoreBatch`, with a `memo` in the format below. The user's request to add the piece is the go-ahead; hold the append only when the user asked to hear the plan first.
4. When `applyScoreBatch` reports `RevisionConflict`, read the status again, revalidate, and retry.

## 5. Review before saving

Before step 4.3, read your own measures once for musical fit:

- Does the theme return recognisably, with pitches following the chord?
- Does every long note belong to its chord?
- Do chords ring long enough to carry the progression, with cutting placed on purpose?
- Is the peak a single measure?
- Lay the measures side by side: do two neighbouring measures share the same onset pattern for both chord and melody? Change one of them with a theme form from step 1, and keep the anchors so it stays one piece.
- Could each rhythm change be explained as one of the four theme forms or the density arc? If not, undo it; unexplained variation is noise.

Revise, then validate again.

## 6. Report

Say what was appended (measure count, key, progression, theme). You cannot hear the result, so describe it as written, and leave judging how it sounds to the user.

## Memo format

Markdown with exactly these headings:

```
## Session info
(agent name and session id; write "取得できず" when the id is unavailable)
## Model
(model name)
## Request
(the user's request)
## Thinking
(summary of the compositional decisions from step 1)
## Plan
(chord progression per measure group)
```

## Reference example (one mood among many)

A calm G major / E minor piece of 20 measures: A 1-4, A' 5-8, B 9-12, A'' 13-16, ring-out 17-20. Theme rhythm repeated five times with pitches following the chords; peak in measure 13; ends on a theme fragment and a long chord. Take the structure of the thinking from it, and choose a different mood, key, and form for a different request.
