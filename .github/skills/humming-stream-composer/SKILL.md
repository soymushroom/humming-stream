---
name: humming-stream-composer
description: "Compose original Humming Stream music from natural-language requests and safely append validated scores; keep ideas, previews, and feedback read-only."
---

# Compose for Humming Stream

Use the user's natural-language request as the brief. For an ordinary request to compose a song (including “another song”), create an original piece and append it as a new independent song at the current score tail. The request does not need to mention saving. Do not ask the user to choose technical music details that can be selected from the brief.

## Decide whether writing is authorized

- A request for an idea, proposal, preview, or plan only is read-only. Do not call score or playback tools for it.
- A request to compose or add a song authorizes appending it. Do not interpret that as permission to edit, replace, or delete existing measures.
- Feedback about an existing song is not a change request. Do not write unless the user explicitly asks for a revision.
- Respect “do not save,” “do not play,” and other explicit constraints. Never start, stop, pause, seek, or otherwise change playback as part of composing or saving.

## Make an original, playable arrangement

1. Use stated mood, scene, length, and constraints. Choose a fitting style, key, tempo, duration, and form when unstated. Ask only when explicit requirements cannot coexist and the user must choose what to relax.
2. Decide what the listener should notice, then let that intention shape an original melody, harmony, rhythm, and form. A named example is a reference for its musical choices, not a template to copy. Without a named example, begin with the user's brief; consult bundled examples only when they help resolve a concrete musical question.
3. Consider melody and harmony, a feelable pulse, phrase continuity, repetition and change, and space for notes to ring. These are listening questions, not quotas.
4. Arrange for one Hummingbird performance from beginning to end without overdubs or external mixing. Hand parts off, thin the texture, or leave rests when useful. A score's note label (楽譜音高) does not guarantee sounding pitch (実音高), and notated overlap does not guarantee that a sound will sustain.

## Validate and append the score

1. Before writing, inspect the connected MCP tool list and schemas. Require `listMeasures`, `getMeasure`, `getNotationCapabilities`, `validateScoreBatch`, and `applyScoreBatch`. If validation or any needed tool is unavailable, do not write; explain what is missing.
2. Read the score tail with `listMeasures`, paging with `nextCursor` until the last page. Keep a consistent `revision` across pages; if pages disagree, restart the read. Record `totalCount` and `revision`. The new song starts at ordinal `totalCount + 1` (or 1 for an empty score). Do not infer the current revision from a previous turn or use a guessed ordinal.
3. Choose the piece and complete every measure before validating. Put its tempo in the first measure as a `tempoChanges` event at `"0/1"`. Use compact score values: fraction strings for beat offsets and durations, and `kind` plus `notation` for notes. Do not put MIDI note numbers or `requestId` in score payloads.
4. Call `getNotationCapabilities` with only the chord names being considered. Use the returned allowed chord shapes and shape/articulation combinations, plus the returned capabilities for any other notation. Do not assume that independently allowed shapes and articulations can be combined.
5. Prepare a non-empty Markdown `memo` for the new song's first measure. Include all five headings: `Session info`, `Model`, `Request`, `Thinking`, and `Plan`. Record available session and agent identifiers, the model if known, the user's request, a concise summary of the musical intention and arrangement choices, and the title, form, and progression. Mark unavailable details as unavailable; never invent identifiers or a model. Do not include private chain-of-thought, validation logs, or a transcript of internal reasoning.
6. Build one append operation, `{"op":"appendMeasures","measures":[...]}`. Send the exact same measures and memo together to `validateScoreBatch` with the just-read `expectedRevision`. Validation must return `valid: true` at that revision. Fix all returned violations and suggestions, then validate the complete final candidate again. Validation is not a reservation and does not authorize changing the candidate after it passes.
7. Only after validation succeeds, call `applyScoreBatch` once with the identical `expectedRevision`, append operation, measures, and memo. The score, opening tempo, and memo must be committed in this one atomic operation. Do not save the memo separately or use tempo-map tools.
8. Verify the result before reporting success: the saved score, memo, and returned start measure must agree. The apply response must identify exactly the measures in the submitted append and the same first measure. Read the added measures back from `listMeasures` at the expected start ordinal and read the first measure with `getMeasure`. Confirm that:
   - the returned inserted measures and read-back score match the submitted measures in order;
   - the first inserted measure ID is the measure at the start ordinal;
   - that measure has the exact non-empty memo submitted; and
   - the returned ordinal is the actual 1-based score ordinal.
   If any result, memo, or ordinal is missing or disagrees, do not claim success. Explain that the save could not be confirmed.

## Conflicts and unknown outcomes

- On `RevisionConflict`, reload the score tail and revision. Reconsider the current tail, then validate the complete append and memo again with the latest revision before any new save attempt. Never reuse stale validation.
- A timeout, disconnect, or malformed response after `applyScoreBatch` may mean the write committed. Do not immediately retry. Reconnect and read the score, revision, measures, and memo. If the exact append is present once, contiguously after the previously read tail at the expected start ordinal, and its content and memo agree across `listMeasures` and `getMeasure`, report the verified result. If the append is definitely absent and the score is otherwise unchanged, rebuild and revalidate against the fresh revision before retrying. If the state is ambiguous, changed concurrently, or cannot be read, stop without retrying and say the outcome is unknown.
- Never claim success based only on validation, a transport acknowledgment, an estimated ordinal, or a partial read. Do not use request IDs or blind retries to suppress duplicates.

## Respond

After a verified save, respond in the user's language with only the song title and its actual starting measure. For a preview, return a concise proposal without implying it was saved or verified. For missing tools, validation failures, conflicts, or an unknown save outcome, explain the blocker plainly and do not present an unverified title or measure as a successful result.
