---
name: humming-stream-composer
description: "Compose original Humming Stream music from natural-language requests and safely append validated scores; keep ideas, previews, and feedback read-only."
---

# Compose for Humming Stream

Use the user's natural-language request as the brief. For an ordinary request to compose a song (including “another song”), create an original piece and append it as a new independent song at the current score tail. A request to continue a song authorizes extending that identified piece, including when it is not the last piece. The request does not need to mention saving. Do not ask the user to choose technical music details that can be selected from the brief.

## Decide whether writing is authorized

- A request for an idea, proposal, preview, or plan only is read-only. Do not call score or playback tools for it.
- A request to compose or add a song authorizes appending it. A request to continue an existing song authorizes adding continuation measures at that song's end. Neither request authorizes unrelated edits, replacement, or deletion.
- Feedback about an existing song is not a change request. Do not write unless the user explicitly asks for a revision.
- Respect “do not save,” “do not play,” and other explicit constraints. Never start, stop, pause, seek, or otherwise change playback as part of composing or saving.

## Make an original, playable arrangement

1. Use stated mood, scene, length, and constraints. Choose a fitting style, key, tempo, duration, and form when unstated. Ask only when explicit requirements cannot coexist and the user must choose what to relax.
2. Decide what the listener should notice, then let that intention shape an original melody, harmony, rhythm, and form. A named example is a reference for its musical choices, not a template to copy. Without a named example, begin with the user's brief; consult bundled examples only when they help resolve a concrete musical question.
3. Consider melody and harmony, a feelable pulse, phrase continuity, repetition and change, and space for notes to ring. These are listening questions, not quotas.
4. Arrange for one Hummingbird performance from beginning to end without overdubs or external mixing. Hand parts off, thin the texture, or leave rests when useful. A score's note label (楽譜音高) does not guarantee sounding pitch (実音高), and notated overlap does not guarantee that a sound will sustain.

## Continue an existing piece

1. Identify the piece from the conversation and compare its known first and last measure IDs, title, and available generation memo with the current score. Read enough score-ordered measures to confirm its exact boundary and the next piece, if any. Do not create persistent piece boundaries or infer a boundary from a title, ordinal, or old memo alone. If the boundary, target, or next piece is ambiguous, ask before writing.
2. Read the target range and its successor at one consistent revision. Before writing, use `getScoreContinuations` on the next piece's existing first measure to record any notes already crossing into it. After saving, use the new measure IDs to check continuations into the inserted measures and the next piece, ensuring the result matches the planned notes. Preserve existing measure IDs, order, notes, time signatures, and tempo events outside the extension, except for a necessary entry-tempo compensation at the next piece's head.
3. If the piece is already at the score tail, append the continuation with `appendMeasures`. If another piece follows, insert the continuation immediately before that piece's first measure with `insertMeasuresBefore`. Do not append an internal continuation at the score tail as a workaround. This preserves the following piece's stable IDs and score content; only displayed ordinals and elapsed start times move.
4. Before composing, record the following piece's effective entry tempo from the current `getTempoMap` and the measure-local `tempoChanges` in score order. If the next piece already has an explicit tempo event at its first beat, preserve it exactly. If it has no explicit entry event and the continuation would change its inherited tempo, add a `tempoChanges` event at `"0/1"` on that first measure to restore the previously known BPM. Apply any compensation in the same batch as the continuation. If the tempo would not change, do not add a redundant event. Never guess the old BPM; if it cannot be determined from the current score and tempo map, ask before writing.
5. Preserve the existing generation memo verbatim, including its five headings and content. Append a concise note describing the continuation and any tempo decision; do not replace the original request or invent missing history. The batch memo belongs to its first affected measure. Make the first operation a `replaceMeasureRange` of the target piece's first measure using its exact existing content, then append or insert the continuation. This retains the measure ID and content and makes the target head the first affected measure, so the updated memo stays there—not on the inserted measures or following piece.
6. If an edit cannot be applied because playback is active, ask whether the user wants playback stopped; do not stop it yourself or move playback.

## Validate and save the score

1. Before writing, inspect the connected MCP tool list and schemas. Require `listMeasures`, `getMeasure`, `getNotationCapabilities`, `validateScoreBatch`, and `applyScoreBatch`. Continuations also require `getScoreContinuations` and `getTempoMap`. If validation or any needed tool is unavailable, do not write; explain what is missing.
2. For a new song, read the score tail with `listMeasures`, paging with `nextCursor` until the last page. For a continuation, read the target piece, its successor, and the required tempo context. Keep one consistent `revision` across all pages and reads; if revisions disagree, restart the read. Record `totalCount` and `revision`. A new song starts at ordinal `totalCount + 1` (or 1 for an empty score); a continuation starts at the ordinal where its new measures are inserted. Never infer the current revision, boundary, or ordinal from a previous turn.
3. Choose the piece and complete every new measure before validating. For a new song, put its opening tempo in the first measure as a `tempoChanges` event at `"0/1"`. For a continuation, retain the target piece's musical direction and apply only the known compensation described above. Use compact score values: fraction strings for beat offsets and durations, and `kind` plus `notation` for notes. Do not put MIDI note numbers or `requestId` in score payloads.
4. Call `getNotationCapabilities` with only the chord names being considered. Use the returned allowed chord shapes and shape/articulation combinations, plus the returned capabilities for any other notation. Do not assume that independently allowed shapes and articulations can be combined.
5. Prepare a non-empty Markdown `memo` for a new song's first measure, or preserve and extend the target piece's memo for a continuation. Keep all five existing headings: `Session info`, `Model`, `Request`, `Thinking`, and `Plan`. Record available session and agent identifiers, the model if known, the user's request, and a concise summary of musical intent and arrangement choices. For a continuation, retain the original memo verbatim and append the continuation note. Mark unavailable details as unavailable; never invent identifiers or a model. Do not include private chain-of-thought, validation logs, or a transcript of internal reasoning.
6. Build the complete ordered operation list: an append for a new song; or, for a continuation, the unchanged target-head replacement followed by an append or insertion before the next piece. Include a tempo compensation only when it is known to be required. Send the exact operations and memo together to `validateScoreBatch` with the just-read `expectedRevision`. Validation must return `valid: true` at that revision. Fix all returned violations and suggestions, then validate the complete final candidate again. Validation is not a reservation and does not authorize changing the candidate after it passes.
7. Only after validation succeeds, call `applyScoreBatch` once with the identical `expectedRevision`, ordered operations, and memo. The score, any opening or compensating tempo event, and memo must be committed atomically. Do not save the memo or tempo compensation separately.
8. Verify the result before reporting success: the saved score, memo, and returned start measure must agree. The apply response must identify the exact inserted measures and the same first measure. Read the added measures back from `listMeasures` at the expected start ordinal and read the target piece's first measure with `getMeasure`. For an internal continuation, also read back the following piece's first measure and confirm its ID, score content, and entry tempo are preserved. Confirm that:
   - the returned inserted measures and read-back score match the submitted measures in order;
   - the first inserted measure ID is the measure at the start ordinal;
   - the target piece's first measure has the exact memo submitted, including the retained original content; and
   - the returned ordinal is the actual 1-based score ordinal.
   If compensation was added, confirm that it is at the following piece's first measure and restores the previously recorded BPM. If any result, memo, tempo, or ordinal is missing or disagrees, do not claim success. Explain that the save could not be confirmed.

## Conflicts and unknown outcomes

- On `RevisionConflict`, reload the target piece, its boundary and successor, tempo context, and revision. Rebuild and validate the complete operation list and memo against the latest state before any new save attempt. Never reuse stale validation.
- A timeout, disconnect, or malformed response after `applyScoreBatch` may mean the write committed. Do not immediately retry. Reconnect and read the affected measures, revision, memo, and tempo. If the exact continuation appears once at the confirmed boundary, the following piece's IDs and score content are unchanged, and the memo and entry tempo agree, report the verified result. If the edit is definitely absent and the score is otherwise unchanged, rebuild and revalidate against the fresh revision before retrying. If the state is ambiguous, changed concurrently, or cannot be read, stop without retrying and say the outcome is unknown.
- Never claim success based only on validation, a transport acknowledgment, an estimated ordinal, or a partial read. Do not use request IDs or blind retries to suppress duplicates.

## Respond

After a verified save, respond in the user's language with the song title and actual starting measure. If a known tempo compensation was applied, report the restored BPM and following piece's starting measure as well. For a preview, return a concise proposal without implying it was saved or verified. For missing tools, validation failures, conflicts, ambiguity, or an unknown save outcome, explain the blocker plainly and do not present an unverified title or measure as a successful result.
