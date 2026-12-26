import assert from "node:assert/strict";
import { WebSocketServer } from "ws";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StreamableHTTPClientTransport } from "@modelcontextprotocol/sdk/client/streamableHttp.js";
import { readFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";
import { HostCommandClient, startHttpMcpServer } from "./http-mcp.mjs";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const skillPath = path.join(root, ".github", "skills", "humming-stream-composer", "SKILL.md");
const memo = [
  "## Session info\nAgent: local integration test",
  "## Model\nUnavailable",
  "## Request\nもう一曲",
  "## Thinking\nA short returning phrase leaves room between melody and response.",
  "## Plan\n灯る道; A minor, four measures; Am → F → C → G.",
].join("\n\n");
const measures = [
  {
    timeSignature: "4/4",
    tempoChanges: [{ beatOffset: "0/1", bpm: 96 }],
    notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "E4" }],
  },
  {
    timeSignature: "4/4",
    notes: [{ beatOffset: "2/1", duration: "1/1", kind: "singleNote", notation: "G4" }],
  },
];

function scoreMeasure({ timeSignature, notes, tempoChanges }) {
  return {
    timeSignature,
    notes,
    ...(tempoChanges === undefined ? {} : { tempoChanges }),
  };
}

function effectiveTempoAt(measures, measureId, defaultBpm = 120) {
  let bpm = defaultBpm;
  for (const measure of measures) {
    for (const change of measure.tempoChanges ?? []) bpm = change.bpm;
    if (measure.id === measureId) return bpm;
  }
  throw new Error(`Measure not found: ${measureId}`);
}

async function createLocalComposerMcp({
  loseApplyResponse = false,
  initialMeasures,
  initialPlaybackState = "Stopped",
  failPlaybackStart = false,
} = {}) {
  const state = {
    revision: 7,
    measures: initialMeasures?.map((measure) => structuredClone(measure)) ?? [
      {
        id: "seed-1",
        orderKey: "a",
        timeSignature: "4/4",
        notes: [],
        memo: "existing score",
      },
    ],
    playback: {
      state: initialPlaybackState,
      position:
        initialPlaybackState === "WaitingForData"
          ? { measureId: "seed-1", beatOffset: "0/1" }
          : null,
      lastError: null,
    },
  };
  const commands = [];
  let applyResponseLost = false;
  const host = new WebSocketServer({ host: "127.0.0.1", port: 0 });
  host.on("connection", (socket) => {
    socket.on("message", (message) => {
      const command = JSON.parse(message.toString());
      commands.push(command);
      let result;
      if (command.type === "listMeasures") {
        const start = (command.fromOrdinal ?? 1) - 1;
        const selected = state.measures.slice(start, start + command.limit);
        result = {
          measures: selected.map((measure, index) => ({ ...measure, ordinal: start + index + 1 })),
          nextCursor: null,
          revision: state.revision,
          totalCount: state.measures.length,
        };
      } else if (command.type === "getMeasure") {
        result = state.measures.find(({ id }) => id === command.measureId);
      } else if (command.type === "getPlaybackStatus") {
        result = structuredClone(state.playback);
      } else if (command.type === "startPlayback") {
        if (failPlaybackStart) {
          result = { error: { code: "InternalError", message: "isolated playback start failure" } };
        } else if (!state.measures.some(({ id }) => id === command.position.measureId)) {
          result = { error: { code: "MeasureNotFound", message: "unknown measure" } };
        } else {
          state.playback = { ...state.playback, state: "Playing", position: command.position };
          result = { state: "Playing", position: command.position };
        }
      } else if (command.type === "stopPlayback") {
        state.playback.state = "Stopped";
        result = structuredClone(state.playback);
      } else if (command.type === "seekPlayback") {
        state.playback.position = command.position;
        if (state.playback.state === "WaitingForData") state.playback.state = "Playing";
        result = structuredClone(state.playback);
      } else if (command.type === "getNotationCapabilities") {
        result = {
          chordAllowedShapeArticulations: {
            Am: { x02210: ["strum"] },
            F: { 133211: ["strum"] },
          },
        };
      } else if (command.type === "validateScoreBatch") {
        result =
          command.expectedRevision !== state.revision
            ? { error: { code: "RevisionConflict", message: "stale revision" } }
            : { valid: true, revision: state.revision };
      } else if (command.type === "applyScoreBatch") {
        if (command.expectedRevision !== state.revision) {
          result = { error: { code: "RevisionConflict", message: "stale revision" } };
        } else {
          const inserted = [];
          const deletedMeasureIds = [];
          const changedIds = new Set();
          for (const operation of command.operations) {
            if (operation.op === "appendMeasures") {
              const additions = operation.measures.map((measure, index) => ({
                ...structuredClone(measure),
                id: `added-${state.revision}-${inserted.length + index + 1}`,
                orderKey: `z${inserted.length + index + 1}`,
              }));
              state.measures.push(...additions);
              inserted.push(...additions);
              additions.forEach(({ id }) => changedIds.add(id));
            } else if (operation.op === "insertMeasuresBefore") {
              const start = state.measures.findIndex(({ id }) => id === operation.beforeMeasureId);
              const additions = operation.measures.map((measure, index) => ({
                ...structuredClone(measure),
                id: `added-${state.revision}-${inserted.length + index + 1}`,
                orderKey: `z${inserted.length + index + 1}`,
              }));
              state.measures.splice(start, 0, ...additions);
              inserted.push(...additions);
              additions.forEach(({ id }) => changedIds.add(id));
            } else if (operation.op === "replaceMeasureRange") {
              const start = state.measures.findIndex(({ id }) => id === operation.firstMeasureId);
              for (let index = 0; index < operation.measureCount; index += 1) {
                const current = state.measures[start + index];
                const replacement = operation.replacementMeasures[index];
                state.measures[start + index] = {
                  ...current,
                  ...structuredClone(replacement),
                  id: current.id,
                  orderKey: current.orderKey,
                  ...(replacement.tempoChanges === undefined
                    ? current.tempoChanges === undefined
                      ? {}
                      : { tempoChanges: current.tempoChanges }
                    : {}),
                };
                changedIds.add(current.id);
              }
            } else if (operation.op === "deleteMeasureRange") {
              const start = state.measures.findIndex(({ id }) => id === operation.firstMeasureId);
              const removed = state.measures.splice(start, operation.measureCount);
              for (const measure of removed) {
                deletedMeasureIds.push(measure.id);
                changedIds.delete(measure.id);
              }
            }
          }
          if (command.memo !== undefined) {
            const memoTarget = state.measures.find(({ id }) => changedIds.has(id));
            if (memoTarget) {
              if (command.memo.length === 0) delete memoTarget.memo;
              else memoTarget.memo = command.memo;
            }
          }
          if (state.playback.state === "WaitingForData" && inserted.length > 0) {
            state.playback = {
              ...state.playback,
              state: "Playing",
              position: { measureId: inserted[0].id, beatOffset: "0/1" },
            };
          }
          state.revision += 1;
          result = { revision: state.revision, inserted, deletedMeasureIds };
          if (loseApplyResponse && !applyResponseLost) {
            applyResponseLost = true;
            socket.terminate();
            return;
          }
        }
      } else {
        result = { error: { code: "UnexpectedCommand", message: command.type } };
      }
      socket.send(JSON.stringify(result));
    });
  });
  await new Promise((resolve) => host.once("listening", resolve));
  const hostClient = new HostCommandClient({
    port: host.address().port,
    commandTimeoutMs: 500,
  });
  const service = await startHttpMcpServer({
    port: 0,
    hostPort: host.address().port,
    hostClient,
  });
  const client = new Client({ name: "isolated-composer-test", version: "1.0.0" });
  await client.connect(new StreamableHTTPClientTransport(new URL(service.url)));
  return {
    client,
    commands,
    state,
    hostClient,
    close: async () => {
      await client.close();
      await service.close();
      await hostClient.close();
      await new Promise((resolve) => host.close(resolve));
    },
  };
}

async function callJson(client, name, arguments_) {
  const response = await client.callTool({ name, arguments: arguments_ });
  const value = JSON.parse(response.content[0].text);
  return { response, value };
}

test("the Composer Skill authorizes ordinary composition and requires safe validation and confirmation", async () => {
  const skill = await readFile(skillPath, "utf8");
  assert.match(skill, /ordinary request to compose a song[\s\S]*append/i);
  assert.match(skill, /validateScoreBatch/);
  assert.match(skill, /expectedRevision/);
  assert.match(skill, /unknown outcome|unknown response/i);
  assert.match(skill, /Session info[\s\S]*Model[\s\S]*Request[\s\S]*Thinking[\s\S]*Plan/);
  assert.match(skill, /saved score[\s\S]*memo[\s\S]*start measure/i);
  assert.match(skill, /`measure` field of `getMeasure`/);
  assert.match(skill, /omitted `tempoChanges` and an empty array both mean no tempo events/i);
  assert.match(skill, /omitted single-note `articulation` and `"normal"` are equivalent/i);
  assert.match(skill, /proposal|preview/i);
});

test("the Composer Skill distinguishes feedback from targeted edits and resolves ambiguity before writing", async () => {
  const skill = await readFile(skillPath, "utf8");
  assert.match(skill, /feedback.*not.*write|not.*change request/i);
  assert.match(skill, /same name|ambiguous/i);
  assert.match(skill, /specific.*measure|targeted/i);
  assert.match(skill, /latest.*expectedRevision|expectedRevision.*latest/i);
  assert.match(skill, /tempoChanges.*preserv|preserv.*tempoChanges/i);
  assert.match(skill, /clarif|確認/i);
});

test("playback follows explicit intent and requires consent before disrupting active playback", async () => {
  const skill = await readFile(skillPath, "utf8");
  assert.match(skill, /explicit request.*startPlayback.*head/i);
  assert.match(skill, /already `Playing` at that exact head/i);
  assert.match(skill, /ask permission before interrupting it to play the requested piece/i);
  assert.match(
    skill,
    /composition or edit request alone never authorizes starting, stopping.*seeking/i,
  );
  assert.match(skill, /`WaitingForData` automatically resumes/i);
  assert.match(
    skill,
    /explicitly said .*do not play[\s\S]*ask whether to proceed[\s\S]*Do not save until the user agrees/i,
  );
  assert.match(skill, /ask permission to stop playback before any stop command or score write/i);
  assert.match(
    skill,
    /If permission is declined[\s\S]*make no score change[\s\S]*do not stop, rewind, seek/i,
  );
  assert.match(
    skill,
    /If permission is granted[\s\S]*reread the latest playback status and score\/revision/i,
  );
  assert.match(
    skill,
    /playback and score outcomes separately[\s\S]*start fails[\s\S]*save failure/i,
  );
});

test("an explicit playback request starts at the identified piece head in the isolated MCP", async () => {
  const initialMeasures = [
    {
      id: "piece-head",
      orderKey: "a",
      timeSignature: "4/4",
      notes: [],
      memo: "piece head",
    },
    { id: "piece-tail", orderKey: "b", timeSignature: "4/4", notes: [] },
  ];
  const local = await createLocalComposerMcp({ initialMeasures });
  try {
    const before = await callJson(local.client, "getPlaybackStatus", {});
    assert.equal(before.value.state, "Stopped");
    const started = await callJson(local.client, "startPlayback", {
      position: { measureId: "piece-head", beatOffset: "0/1" },
    });
    const after = await callJson(local.client, "getPlaybackStatus", {});
    assert.equal(started.value.state, "Playing");
    assert.deepEqual(after.value.position, { measureId: "piece-head", beatOffset: "0/1" });
    assert.deepEqual(
      local.commands.map(({ type }) => type),
      ["getPlaybackStatus", "startPlayback", "getPlaybackStatus"],
    );
  } finally {
    await local.close();
  }
});

test("a do-not-play append waits for permission and lets WaitingForData resume naturally", async (t) => {
  for (const permission of ["decline", "allow"]) {
    await t.test(permission, async () => {
      const local = await createLocalComposerMcp({ initialPlaybackState: "WaitingForData" });
      try {
        const before = await callJson(local.client, "getPlaybackStatus", {});
        assert.equal(before.value.state, "WaitingForData");
        const candidate = {
          expectedRevision: local.state.revision,
          memo,
          operations: [{ op: "appendMeasures", measures }],
        };

        if (permission === "decline") {
          assert.equal(local.state.measures.length, 1);
          assert.equal(local.state.playback.state, "WaitingForData");
          assert.deepEqual(
            local.commands.map(({ type }) => type),
            ["getPlaybackStatus"],
          );
        } else {
          const validated = await callJson(local.client, "validateScoreBatch", candidate);
          assert.equal(validated.value.valid, true);
          const applied = await callJson(local.client, "applyScoreBatch", candidate);
          assert.equal(applied.value.inserted.length, measures.length);
          const after = await callJson(local.client, "getPlaybackStatus", {});
          assert.equal(after.value.state, "Playing");
          assert.deepEqual(after.value.position, {
            measureId: applied.value.inserted[0].id,
            beatOffset: "0/1",
          });
          assert.equal(local.state.measures.length, 1 + measures.length);
          assert.equal(
            local.commands.some(({ type }) =>
              ["startPlayback", "stopPlayback", "seekPlayback"].includes(type),
            ),
            false,
          );
        }
      } finally {
        await local.close();
      }
    });
  }
});

test("a failed requested playback leaves the verified save intact and is not retried", async () => {
  const local = await createLocalComposerMcp({ failPlaybackStart: true });
  try {
    const before = await callJson(local.client, "listMeasures", { limit: 1000 });
    const candidate = {
      expectedRevision: before.value.revision,
      memo,
      operations: [{ op: "appendMeasures", measures }],
    };
    await callJson(local.client, "validateScoreBatch", candidate);
    const applied = await callJson(local.client, "applyScoreBatch", candidate);
    const start = await callJson(local.client, "startPlayback", {
      position: { measureId: applied.value.inserted[0].id, beatOffset: "0/1" },
    });

    assert.equal(start.response.isError, true);
    assert.equal(start.value.error.code, "InternalError");
    assert.equal(local.state.measures.length, 1 + measures.length);
    assert.equal(local.state.revision, before.value.revision + 1);
    assert.equal(local.commands.filter(({ type }) => type === "applyScoreBatch").length, 1);
  } finally {
    await local.close();
  }
});

test("active playback is left untouched on refusal and stopped only after consent in the isolated MCP", async (t) => {
  for (const permission of ["decline", "allow"]) {
    await t.test(permission, async () => {
      const initialMeasures = [
        {
          id: "editable-head",
          orderKey: "a",
          timeSignature: "4/4",
          notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "E4" }],
        },
      ];
      const local = await createLocalComposerMcp({
        initialMeasures,
        initialPlaybackState: "Playing",
      });
      try {
        const before = await callJson(local.client, "getPlaybackStatus", {});
        assert.equal(before.value.state, "Playing");

        if (permission === "decline") {
          assert.deepEqual(
            local.commands.map(({ type }) => type),
            ["getPlaybackStatus"],
          );
          assert.equal(local.state.measures[0].notes[0].notation, "E4");
          assert.equal(local.state.playback.state, "Playing");
        } else {
          assert.equal(
            (await callJson(local.client, "getPlaybackStatus", {})).value.state,
            "Playing",
          );
          await callJson(local.client, "stopPlayback", {});
          assert.equal(
            (await callJson(local.client, "getPlaybackStatus", {})).value.state,
            "Stopped",
          );
          const current = await callJson(local.client, "listMeasures", { limit: 1000 });
          const candidate = {
            expectedRevision: current.value.revision,
            memo: "Revision: raised the requested melody.",
            operations: [
              {
                op: "replaceMeasureRange",
                firstMeasureId: "editable-head",
                measureCount: 1,
                replacementMeasures: [
                  {
                    timeSignature: "4/4",
                    notes: [
                      { beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "G4" },
                    ],
                  },
                ],
              },
            ],
          };
          await callJson(local.client, "validateScoreBatch", candidate);
          await callJson(local.client, "applyScoreBatch", candidate);
          assert.equal(local.state.measures[0].notes[0].notation, "G4");
          assert.deepEqual(
            local.commands.map(({ type }) => type),
            [
              "getPlaybackStatus",
              "getPlaybackStatus",
              "stopPlayback",
              "getPlaybackStatus",
              "listMeasures",
              "validateScoreBatch",
              "applyScoreBatch",
            ],
          );
        }
      } finally {
        await local.close();
      }
    });
  }
});

test("the Composer Skill specifies continuation insertion, tempo compensation, and memo placement", async () => {
  const skill = await readFile(skillPath, "utf8");
  assert.match(
    skill,
    /## Continue an existing piece[\s\S]*score tail[\s\S]*appendMeasures[\s\S]*insertMeasuresBefore/i,
  );
  assert.match(skill, /measure-local `tempoChanges` in score order[\s\S]*known previous BPM/i);
  assert.match(skill, /same batch[\s\S]*replaceMeasureRange[\s\S]*first measure/i);
  assert.match(skill, /first operation[\s\S]*target piece's first measure/i);
  assert.match(skill, /following measure IDs and score content unchanged/i);
  assert.match(skill, /ask before writing if either boundary[\s\S]*following piece is ambiguous/i);
  assert.match(skill, /original BPM is not known from the score, ask rather than guessing/i);
  assert.match(
    skill,
    /If there is a following piece[\s\S]*use `getScoreContinuations` on its first measure[\s\S]*After saving, check continuation notes/i,
  );
  assert.match(skill, /if tempo compensation was applied[\s\S]*report its restored BPM/i);
});

test("a short composition request is validated, atomically appended, and verified at its actual ordinal", async () => {
  const local = await createLocalComposerMcp();
  try {
    const listed = await callJson(local.client, "listMeasures", { limit: 1000 });
    const startOrdinal = listed.value.totalCount + 1;
    const operation = { op: "appendMeasures", measures };
    const candidate = { expectedRevision: listed.value.revision, memo, operations: [operation] };
    const capabilities = await callJson(local.client, "getNotationCapabilities", {
      chords: ["Am", "F"],
    });
    assert.deepEqual(Object.keys(capabilities.value.chordAllowedShapeArticulations), ["Am", "F"]);

    const validation = await callJson(local.client, "validateScoreBatch", candidate);
    assert.deepEqual(validation.value, { valid: true, revision: 7 });
    assert.equal(local.state.measures.length, 1);

    const applied = await callJson(local.client, "applyScoreBatch", candidate);
    assert.equal(applied.value.revision, 8);
    const saved = await callJson(local.client, "getMeasure", {
      measureId: applied.value.inserted[0].id,
    });
    const after = await callJson(local.client, "listMeasures", {
      fromOrdinal: startOrdinal,
      limit: measures.length,
    });
    assert.equal(saved.value.memo, memo);
    assert.deepEqual(
      after.value.measures.map(({ timeSignature, notes, tempoChanges }) => ({
        timeSignature,
        notes,
        ...(tempoChanges === undefined ? {} : { tempoChanges }),
      })),
      measures,
    );
    assert.equal(after.value.measures[0].id, applied.value.inserted[0].id);
    assert.equal(after.value.measures[0].ordinal, startOrdinal);
    assert.deepEqual(local.commands.filter(({ type }) => type === "applyScoreBatch").length, 1);
    assert.equal(
      local.commands.some(({ type }) =>
        ["startPlayback", "stopPlayback", "seekPlayback"].includes(type),
      ),
      false,
    );
    assert.deepEqual(
      { title: "灯る道", startMeasure: after.value.measures[0].ordinal },
      { title: "灯る道", startMeasure: startOrdinal },
    );
  } finally {
    await local.close();
  }
});

test("a targeted edit changes only its identified piece range and preserves neighboring tempo events", async () => {
  const startingMeasures = [
    {
      id: "piece-a-head",
      orderKey: "a",
      timeSignature: "4/4",
      tempoChanges: [{ beatOffset: "0/1", bpm: 96 }],
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "E4" }],
      memo: "piece A memo",
    },
    {
      id: "piece-a-second",
      orderKey: "b",
      timeSignature: "4/4",
      tempoChanges: [{ beatOffset: "2/1", bpm: 108 }],
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "G4" }],
      memo: "piece A second measure",
    },
    {
      id: "piece-b-head",
      orderKey: "c",
      timeSignature: "3/4",
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "C4" }],
      memo: "piece B memo",
    },
  ];
  const local = await createLocalComposerMcp({ initialMeasures: startingMeasures });
  try {
    const before = await callJson(local.client, "listMeasures", { limit: 1000 });
    const replacement = {
      timeSignature: "4/4",
      tempoChanges: [{ beatOffset: "2/1", bpm: 108 }],
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "A4" }],
    };
    const candidate = {
      expectedRevision: before.value.revision,
      memo: "piece A second measure\n\nRevision: raised the requested melody.",
      operations: [
        {
          op: "replaceMeasureRange",
          firstMeasureId: "piece-a-second",
          measureCount: 1,
          replacementMeasures: [replacement],
        },
      ],
    };

    const validated = await callJson(local.client, "validateScoreBatch", candidate);
    assert.deepEqual(validated.value, { valid: true, revision: before.value.revision });
    const applied = await callJson(local.client, "applyScoreBatch", candidate);
    assert.equal(applied.value.revision, before.value.revision + 1);

    const after = await callJson(local.client, "listMeasures", { limit: 1000 });
    assert.equal(after.value.measures.length, 3);
    assert.deepEqual(after.value.measures[0], before.value.measures[0]);
    assert.equal(after.value.measures[1].id, "piece-a-second");
    assert.deepEqual(after.value.measures[1].notes, replacement.notes);
    assert.deepEqual(after.value.measures[1].tempoChanges, replacement.tempoChanges);
    assert.equal(after.value.measures[1].memo, candidate.memo);
    assert.deepEqual(after.value.measures[2], before.value.measures[2]);
    assert.deepEqual(
      local.commands.findLast(({ type }) => type === "applyScoreBatch").operations,
      candidate.operations,
    );
  } finally {
    await local.close();
  }
});

test("a tail continuation appends at the score end and preserves the generation memo", async () => {
  const originalMemo = [
    "## Session info\nAgent: isolated test",
    "## Model\nUnavailable",
    "## Request\nContinue the song",
    "## Thinking\nLet the motif open into a quieter answer.",
    "## Plan\nBlue Window; A–B–A.",
  ].join("\n\n");
  const initialMeasures = [
    {
      id: "tail-head",
      orderKey: "a",
      timeSignature: "4/4",
      tempoChanges: [{ beatOffset: "0/1", bpm: 100 }],
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "A4" }],
      memo: originalMemo,
    },
    {
      id: "tail-end",
      orderKey: "b",
      timeSignature: "4/4",
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "E4" }],
    },
  ];
  const extension = {
    timeSignature: "4/4",
    tempoChanges: [{ beatOffset: "0/1", bpm: 92 }],
    notes: [{ beatOffset: "0/1", duration: "2/1", kind: "singleNote", notation: "C5" }],
  };
  const updatedMemo = `${originalMemo}\n\n## Continuation\nResolved the final phrase with a slower return.`;
  const local = await createLocalComposerMcp({ initialMeasures });
  try {
    const before = await callJson(local.client, "listMeasures", { limit: 1000 });
    const candidate = {
      expectedRevision: before.value.revision,
      memo: updatedMemo,
      operations: [
        {
          op: "replaceMeasureRange",
          firstMeasureId: "tail-head",
          measureCount: 1,
          replacementMeasures: [scoreMeasure(initialMeasures[0])],
        },
        { op: "appendMeasures", measures: [extension] },
      ],
    };
    const validation = await callJson(local.client, "validateScoreBatch", candidate);
    assert.deepEqual(validation.value, { valid: true, revision: before.value.revision });
    assert.equal(local.state.revision, before.value.revision);

    const applied = await callJson(local.client, "applyScoreBatch", candidate);
    const after = await callJson(local.client, "listMeasures", { fromOrdinal: 3, limit: 1 });
    const savedHead = await callJson(local.client, "getMeasure", { measureId: "tail-head" });
    assert.equal(applied.value.inserted.length, 1);
    assert.equal(after.value.measures[0].ordinal, 3);
    assert.deepEqual(after.value.measures[0].notes, extension.notes);
    assert.equal(after.value.measures[0].memo, undefined);
    assert.equal(savedHead.value.memo, updatedMemo);
    assert.ok(savedHead.value.memo.startsWith(originalMemo));
    assert.deepEqual(savedHead.value.notes, initialMeasures[0].notes);
    assert.deepEqual(savedHead.value.tempoChanges, initialMeasures[0].tempoChanges);
  } finally {
    await local.close();
  }
});

test("internal continuation preserves the following score and compensates only when needed", async (t) => {
  const originalMemo = [
    "## Session info\nAgent: isolated test",
    "## Model\nUnavailable",
    "## Request\nContinue the song",
    "## Thinking\nLet the motif open into a quieter answer.",
    "## Plan\nBlue Window; A–B–A.",
  ].join("\n\n");
  const cases = [
    { name: "restores inherited tempo", extensionBpm: 88, expectedBpm: 100, compensation: true },
    {
      name: "preserves explicit entry tempo",
      extensionBpm: 88,
      nextTempoChanges: [{ beatOffset: "0/1", bpm: 112 }],
      expectedBpm: 112,
      compensation: false,
    },
    {
      name: "avoids unchanged-tempo compensation",
      extensionBpm: 100,
      expectedBpm: 100,
      compensation: false,
    },
  ];

  for (const scenario of cases) {
    await t.test(scenario.name, async () => {
      const initialMeasures = [
        {
          id: "piece-a-head",
          orderKey: "a",
          timeSignature: "4/4",
          tempoChanges: [{ beatOffset: "0/1", bpm: 100 }],
          notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "A4" }],
          memo: originalMemo,
        },
        {
          id: "piece-a-end",
          orderKey: "b",
          timeSignature: "4/4",
          notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "C5" }],
        },
        {
          id: "piece-b-head",
          orderKey: "c",
          timeSignature: "4/4",
          notes: [{ beatOffset: "1/1", duration: "1/1", kind: "singleNote", notation: "G4" }],
          memo: "Following piece memo",
          ...(scenario.nextTempoChanges === undefined
            ? {}
            : { tempoChanges: scenario.nextTempoChanges }),
        },
        {
          id: "piece-b-end",
          orderKey: "d",
          timeSignature: "4/4",
          notes: [{ beatOffset: "2/1", duration: "1/1", kind: "singleNote", notation: "E4" }],
        },
      ];
      const extension = {
        timeSignature: "4/4",
        tempoChanges: [{ beatOffset: "0/1", bpm: scenario.extensionBpm }],
        notes: [{ beatOffset: "0/1", duration: "2/1", kind: "singleNote", notation: "D5" }],
      };
      const updatedMemo = `${originalMemo}\n\n## Continuation\nAdded a bridge.`;
      const local = await createLocalComposerMcp({ initialMeasures });
      try {
        const before = await callJson(local.client, "listMeasures", { limit: 1000 });
        const candidateOperations = [
          {
            op: "replaceMeasureRange",
            firstMeasureId: "piece-a-head",
            measureCount: 1,
            replacementMeasures: [scoreMeasure(initialMeasures[0])],
          },
          {
            op: "insertMeasuresBefore",
            beforeMeasureId: "piece-b-head",
            measures: [extension],
          },
        ];
        if (scenario.compensation) {
          candidateOperations.push({
            op: "replaceMeasureRange",
            firstMeasureId: "piece-b-head",
            measureCount: 1,
            replacementMeasures: [
              scoreMeasure({
                ...initialMeasures[2],
                tempoChanges: [{ beatOffset: "0/1", bpm: scenario.expectedBpm }],
              }),
            ],
          });
        }
        const candidate = {
          expectedRevision: before.value.revision,
          memo: updatedMemo,
          operations: candidateOperations,
        };
        const validation = await callJson(local.client, "validateScoreBatch", candidate);
        assert.deepEqual(validation.value, { valid: true, revision: before.value.revision });
        assert.equal(local.state.revision, before.value.revision);

        const applied = await callJson(local.client, "applyScoreBatch", candidate);
        const after = await callJson(local.client, "listMeasures", { fromOrdinal: 3, limit: 3 });
        const savedHead = await callJson(local.client, "getMeasure", {
          measureId: "piece-a-head",
        });
        assert.deepEqual(
          after.value.measures.map(({ id }) => id),
          [applied.value.inserted[0].id, "piece-b-head", "piece-b-end"],
        );
        assert.deepEqual(after.value.measures[1].notes, initialMeasures[2].notes);
        assert.equal(after.value.measures[1].timeSignature, initialMeasures[2].timeSignature);
        assert.equal(after.value.measures[1].memo, initialMeasures[2].memo);
        assert.deepEqual(after.value.measures[2].notes, initialMeasures[3].notes);
        assert.equal(savedHead.value.memo, updatedMemo);
        assert.ok(savedHead.value.memo.startsWith(originalMemo));
        assert.equal(
          effectiveTempoAt(
            (await callJson(local.client, "listMeasures", { limit: 1000 })).value.measures,
            "piece-b-head",
          ),
          scenario.expectedBpm,
        );
        assert.deepEqual(
          after.value.measures[1].tempoChanges,
          scenario.compensation ? [{ beatOffset: "0/1", bpm: 100 }] : scenario.nextTempoChanges,
        );
        assert.equal(local.commands.filter(({ type }) => type === "applyScoreBatch").length, 1);
      } finally {
        await local.close();
      }
    });
  }
});

test("deleting a piece head inherits both memos on the new head in one validated batch", async () => {
  const startingMeasures = [
    {
      id: "piece-head",
      orderKey: "a",
      timeSignature: "4/4",
      tempoChanges: [{ beatOffset: "0/1", bpm: 102 }],
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "E4" }],
      memo: "Original opening: a rising pickup introduces the refrain.",
    },
    {
      id: "piece-next-head",
      orderKey: "b",
      timeSignature: "3/4",
      tempoChanges: [{ beatOffset: "1/1", bpm: 114 }],
      notes: [{ beatOffset: "1/1", duration: "1/2", kind: "singleNote", notation: "G4" }],
      memo: "Existing new-head memo: the held note begins the response.",
    },
    {
      id: "piece-last",
      orderKey: "c",
      timeSignature: "3/4",
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "A4" }],
      memo: "The melody returns.",
    },
    {
      id: "neighboring-piece",
      orderKey: "d",
      timeSignature: "4/4",
      notes: [{ beatOffset: "0/1", duration: "1/1", kind: "singleNote", notation: "C4" }],
      memo: "Unrelated piece.",
    },
  ];
  const local = await createLocalComposerMcp({ initialMeasures: startingMeasures });
  try {
    const before = await callJson(local.client, "listMeasures", { limit: 1000 });
    const oldHeadMemo = startingMeasures[0].memo;
    const newHeadMemo = startingMeasures[1].memo;
    const newHead = startingMeasures[1];
    const mergedMemo = [
      "## Existing new-head memo",
      newHeadMemo,
      "## Inherited memo from deleted head",
      oldHeadMemo,
      "## Revision",
      "Removed the original opening and retained its creative context.",
    ].join("\n\n");
    const candidate = {
      expectedRevision: before.value.revision,
      memo: mergedMemo,
      operations: [
        {
          op: "replaceMeasureRange",
          firstMeasureId: "piece-next-head",
          measureCount: 1,
          replacementMeasures: [
            {
              timeSignature: newHead.timeSignature,
              tempoChanges: newHead.tempoChanges,
              notes: newHead.notes,
            },
          ],
        },
        {
          op: "deleteMeasureRange",
          firstMeasureId: "piece-head",
          measureCount: 1,
        },
      ],
    };

    const validated = await callJson(local.client, "validateScoreBatch", candidate);
    assert.deepEqual(validated.value, { valid: true, revision: before.value.revision });
    const applied = await callJson(local.client, "applyScoreBatch", candidate);
    assert.deepEqual(applied.value.deletedMeasureIds, ["piece-head"]);

    const after = await callJson(local.client, "listMeasures", { limit: 1000 });
    assert.equal(after.value.measures.length, 3);
    assert.equal(after.value.measures[0].id, "piece-next-head");
    assert.equal(after.value.measures[0].memo, mergedMemo);
    assert.deepEqual(after.value.measures[0].notes, newHead.notes);
    assert.deepEqual(after.value.measures[0].tempoChanges, newHead.tempoChanges);
    assert.equal(after.value.measures[1].id, "piece-last");
    assert.equal(after.value.measures[2].id, "neighboring-piece");
    assert.equal(after.value.measures[2].memo, startingMeasures[3].memo);
    assert.equal(local.commands.filter(({ type }) => type === "applyScoreBatch").length, 1);
  } finally {
    await local.close();
  }
});

test("an apply with an unknown response is reconciled by reading score and memo, not replayed", async () => {
  const local = await createLocalComposerMcp({ loseApplyResponse: true });
  try {
    const before = await callJson(local.client, "listMeasures", { limit: 1000 });
    const candidate = {
      expectedRevision: before.value.revision,
      memo,
      operations: [{ op: "appendMeasures", measures }],
    };
    await callJson(local.client, "validateScoreBatch", candidate);
    await assert.rejects(
      () => callJson(local.client, "applyScoreBatch", candidate),
      /Host disconnected before the command result arrived/,
    );

    await local.hostClient.waitUntilConnected();
    const after = await callJson(local.client, "listMeasures", {
      fromOrdinal: before.value.totalCount + 1,
      limit: measures.length,
    });
    const saved = await callJson(local.client, "getMeasure", {
      measureId: after.value.measures[0].id,
    });
    assert.equal(after.value.revision, before.value.revision + 1);
    assert.equal(after.value.measures.length, measures.length);
    assert.equal(saved.value.memo, memo);
    assert.deepEqual(
      after.value.measures.map(({ timeSignature, notes, tempoChanges }) => ({
        timeSignature,
        notes,
        ...(tempoChanges === undefined ? {} : { tempoChanges }),
      })),
      measures,
    );
    assert.equal(local.commands.filter(({ type }) => type === "applyScoreBatch").length, 1);
  } finally {
    await local.close();
  }
});

test("a stale expectedRevision is rejected without changing the isolated score", async () => {
  const local = await createLocalComposerMcp();
  try {
    const stale = {
      expectedRevision: local.state.revision - 1,
      memo,
      operations: [{ op: "appendMeasures", measures }],
    };
    const result = await callJson(local.client, "validateScoreBatch", stale);
    assert.equal(result.response.isError, true);
    assert.equal(result.value.error.code, "RevisionConflict");
    assert.equal(local.state.measures.length, 1);
    assert.equal(local.state.revision, 7);
    assert.equal(
      local.commands.some(({ type }) => type === "applyScoreBatch"),
      false,
    );
  } finally {
    await local.close();
  }
});
