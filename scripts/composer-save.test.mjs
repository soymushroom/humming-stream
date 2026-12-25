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

async function createLocalComposerMcp({ loseApplyResponse = false } = {}) {
  const state = {
    revision: 7,
    measures: [
      {
        id: "seed-1",
        orderKey: "a",
        ordinal: 1,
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
          const inserted = command.operations[0].measures.map((measure, index) => ({
            ...measure,
            id: `added-${state.revision}-${index + 1}`,
            orderKey: `z${index + 1}`,
            ...(index === 0 && command.memo !== undefined ? { memo: command.memo } : {}),
          }));
          state.measures.push(...inserted);
          state.revision += 1;
          result = { revision: state.revision, inserted, deletedMeasureIds: [] };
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

test("the Composer Skill preserves continuation boundaries, downstream tempo, and generation notes", async () => {
  const skill = await readFile(skillPath, "utf8");
  assert.match(
    skill,
    /## Continue an existing piece[\s\S]*at the score tail[\s\S]*appendMeasures[\s\S]*another piece follows[\s\S]*insertMeasuresBefore/i,
  );
  assert.match(skill, /following piece[\s\S]*stable IDs[\s\S]*score[\s\S]*entry tempo/i);
  assert.match(skill, /tempoChanges[\s\S]*same batch[\s\S]*compensat/i);
  assert.match(
    skill,
    /first operation[\s\S]*replaceMeasureRange[\s\S]*exact existing content[\s\S]*target head the first affected measure/i,
  );
  assert.match(skill, /Preserve the existing generation memo verbatim[\s\S]*Append/i);
  assert.match(skill, /ambiguous[\s\S]*(?:boundary|tempo)[\s\S]*(?:ask|confirm)/i);
  assert.match(skill, /report[\s\S]*(?:tempo compensation|compensating tempo)/i);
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
