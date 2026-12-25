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

async function createLocalComposerMcp({ loseApplyResponse = false, initialMeasures } = {}) {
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
