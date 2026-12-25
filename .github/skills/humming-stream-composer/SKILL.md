---
name: humming-stream-composer
description: "Create an original music-composition proposal for Humming Stream when the user asks for an idea or plan only. Do not write score data or change playback."
---

# Compose a proposal

Use this guidance only for a proposal, preview, or other request that does not authorize score changes. A request for an idea is not permission to save it.

## Keep the request read-only

- Do not call Humming Stream tools, inspect the current score or playback state, run scripts, or read repository source to compose the proposal.
- Do not create, edit, validate, or save score data. Do not start, stop, pause, seek, or otherwise change playback.
- Return a plain-language proposal only. Do not claim that it was saved, tested, playable, or heard. A score-shaped proposal remains unverified until separately implemented and checked.

## Shape an original idea

1. Use the user's stated mood, scene, length, and constraints as the brief. For unstated choices, select a fitting style, key, tempo, duration, and form without asking the user to fill in musical terminology.
2. Choose one thing the listener should notice, such as a phrase returning with a changed ending, a harmonic detour, or a rhythmic answer. Let that intention guide the piece's progression and shape; do not impose a stock form.
3. Describe a short, recognizable musical idea and how it could return or change. Repetition can help it become memorable; vary it only when the variation serves the idea.
4. Consider whether the melody and harmony support the intended effect, whether the pulse is easy to feel, whether phrases connect naturally, and whether held notes can ring or need space from the next event. Muted strums, rests, and thinner textures are options when they serve the groove or make a moment clearer. These are listening questions, not quotas: do not require a modulation, a non-chord tone, a peak note, a new rhythm in every measure, or continuous accompaniment.
5. Arrange for one Hummingbird performance without overdubs or external mixing. Give melody, bass, and accompaniment room by handing parts off, thinning the texture, or leaving rests instead of requiring separate simultaneous recordings. A score's note label (楽譜音高) does not guarantee sounding pitch (実音高), and notated overlap does not guarantee that a sound will sustain under the next note.
6. If a named example's content is in the request or supplied references, discuss its relevant musical choices before proposing the new idea. The bundled [examples](examples/README.md) include 青信号の裏拍 and 返事のない坂. Borrow the principle the user likes, not the example's notes or whole form. If its content is unavailable without reading repository source, ask for it rather than inventing details. Without a named reference, begin with the brief and consult an example only if it resolves a concrete question; a proposal must work without any example.

If explicit requirements cannot coexist in a one-instrument arrangement, identify the conflict and ask which requirement may be relaxed rather than quietly dropping one.

## Present the proposal

Keep it concise and in the user's language. Include the intended mood and scale, a title or working title, the central musical idea, a possible form or harmonic direction, and how the arrangement leaves the idea audible on one instrument. Adapt these details to the request instead of filling a rigid template. Note any unresolved trade-off; do not include JSON, internal validation steps, or claims of listening confirmation.
