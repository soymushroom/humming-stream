---
name: humming-stream-composer
description: "Compose original Humming Stream music and safely make targeted, validated score edits from natural-language requests; keep ideas, previews, and feedback read-only."
---

# Compose for Humming Stream

Use the user's natural-language request as the brief. For an ordinary request to compose a song (including “another song”), create an original piece and append it as a new independent song at the current score tail. The request does not need to mention saving. Do not ask the user to choose technical music details that can be selected from the brief.

## Decide whether writing is authorized

- A request for an idea, proposal, preview, or plan only is read-only. Do not call score or playback tools for it.
- A request to compose or add a song authorizes appending it. Do not interpret that as permission to edit, replace, or delete existing measures.
- Feedback about an existing song is not a change request. Do not write unless the user explicitly asks for a revision.
- A targeted revision authorizes only the specified changes to the identified piece. Preserve all other measures and events. Ask before writing only when the target or requested change is ambiguous.
- Respect “do not save,” “do not play,” and other explicit constraints. Never start, stop, pause, seek, or otherwise change playback as part of composing or saving.

## Identify a piece and scope an edit

1. A piece is a contiguous run of measures identified during the conversation by its title and current first/last measure IDs. Do not create or assume persistent piece IDs, boundaries, or ownership for unassigned measures.
2. Before an edit, read the current score with `listMeasures` through the last page. Require the same `revision` on every page; if it changes, restart the read. Use current measure IDs and contents, not a remembered ordinal, an old title, or a memo alone. Read the candidate range with `getMeasure`, including its memo.
3. If a title matches multiple pieces, the current score no longer matches the remembered boundaries, a different session may be intended, or the requested range/change cannot be determined, ask one concise clarifying question and do not write. Do not guess or broaden the requested range. If current IDs and context identify one target unambiguously, proceed without unnecessary confirmation.
4. Treat reactions such as “I like this” or “that ending works” as feedback, not authorization to edit. For a requested change, translate only the explicitly requested part into the smallest contiguous measure range that can express it. Do not rework adjacent pieces or infer additional changes from feedback.
5. Read every measure in the target range before replacing it. A replacement is a full-measure replacement: preserve all notes, time signatures, and `tempoChanges` that the user did not ask to change. Never silently drop tempo events or other unrequested content. Do not change playback.

## Preserve generation memos during edits

- A batch `memo` replaces the current memo on the first surviving affected measure in score order; it does not append to the old text. Read the relevant memo(s) first and compose the submitted memo to retain their existing content verbatim, then add a concise revision reason. Do not include private chain-of-thought or fabricate session/model identifiers.
- If deleting the first measure of a piece while later measures remain, carry the old head's memo to the new head without losing the new head's existing memo. In the same atomic batch, replace the new head with its unchanged score content (including `tempoChanges`) and delete the old head; include both existing memos verbatim in the merged `memo`, followed by a short note explaining the inheritance. Ensure the new head is the first surviving affected measure so the memo cannot land on a measure being deleted. Do not split score deletion and memo transfer across separate writes.
- If no measures remain in that piece, there is no new head to inherit the memo. Do not promise recovery of a memo after the whole piece is deleted.

## Validate and apply a targeted edit

1. Build only the required `replaceMeasureRange` and/or `deleteMeasureRange` operations for the identified range. Keep the unaffected measures and all unrelated content out of the batch.
2. If the edit adds or changes notation, call `getNotationCapabilities` for the candidate notation and use only the returned supported forms and combinations. Use the revision from the fresh, consistent score read as `expectedRevision`. Submit the exact proposed operations and memo to `validateScoreBatch`. If a needed capability or validation tool is unavailable, validation is invalid, or validation returns a different revision, do not write. Address returned violations, then validate the complete final candidate again.
3. Only after validation succeeds, call `applyScoreBatch` once with the identical `expectedRevision`, operations, and memo. The batch is atomic; never apply a subset or save the memo separately. On `RevisionConflict`, reload the target and its neighbors, rebuild the candidate, and validate it again at the latest revision.
4. Read back the affected measures and memo after applying. Confirm the requested change, retained notes/events, surviving piece boundaries, and merged memo. If the response is missing, the result disagrees, or state cannot be read unambiguously, do not claim success or retry blindly; report the outcome as unknown.

## Make an original, playable arrangement

1. Use stated mood, scene, length, and constraints. Choose a fitting style, key, tempo, duration, and form when unstated. Ask only when explicit requirements cannot coexist and the user must choose what to relax.
2. Decide what the listener should notice, then let that intention shape an original melody, harmony, rhythm, and form. A named example is a reference for its musical choices, not a template to copy. Without a named example, begin with the user's brief; consult bundled examples only when they help resolve a concrete musical question.
3. Consider melody and harmony, a feelable pulse, phrase continuity, repetition and change, and space for notes to ring. These are listening questions, not quotas.
4. Arrange for one Hummingbird performance from beginning to end without overdubs or external mixing. Hand parts off, thin the texture, or leave rests when useful. A score's note label (楽譜音高) does not guarantee sounding pitch (実音高), and notated overlap does not guarantee that a sound will sustain.

## Validate and append a new piece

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

After a verified edit, briefly identify the piece and describe only the requested change. For ambiguity, ask the smallest question needed to identify the target or scope. Never imply that an unverified edit was saved.
