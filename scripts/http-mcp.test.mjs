import assert from "node:assert/strict";
import { createServer } from "node:http";
import { connect } from "node:net";
import { WebSocketServer } from "ws";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StreamableHTTPClientTransport } from "@modelcontextprotocol/sdk/client/streamableHttp.js";
import { readFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";
import {
  HostCommandClient,
  parseHttpMcpArgs,
  startHttpMcpServer,
  validLoopbackAuthority,
} from "./http-mcp.mjs";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const expectedTools = [
  "applyScoreBatch",
  "validateScoreBatch",
  "applyScoreTempoBatch",
  "updateTempoMap",
  "listMeasures",
  "listMemoWindow",
  "getMeasure",
  "getScoreContinuations",
  "getTempoMap",
  "getNotationCapabilities",
  "getStorageMetrics",
  "getPlaybackStatus",
  "startPlayback",
  "pausePlayback",
  "resumePlayback",
  "stopPlayback",
  "skipPlayback",
  "seekPlayback",
  "setPlaybackTempo",
  "savePluginState",
];

async function syntheticHost(onCommand = (command) => ({ accepted: command.type })) {
  const commands = [];
  const server = new WebSocketServer({ host: "127.0.0.1", port: 0 });
  server.on("connection", (socket) => {
    socket.on("message", async (message) => {
      const command = JSON.parse(message.toString());
      commands.push(command);
      const result = await onCommand(command);
      if (result !== undefined) socket.send(JSON.stringify(result));
    });
  });
  await new Promise((resolve) => server.once("listening", resolve));
  return {
    port: server.address().port,
    server,
    commands,
    terminateClients: () => {
      for (const client of server.clients) client.terminate();
    },
    close: () => {
      for (const client of server.clients) client.terminate();
      return new Promise((resolve) => server.close(resolve));
    },
  };
}

async function connectMcp(url) {
  const client = new Client({ name: "issue-60-test-client", version: "1.0.0" });
  const transport = new StreamableHTTPClientTransport(new URL(url));
  await client.connect(transport);
  return { client, close: () => client.close() };
}

test("parses the configurable loopback port and rejects invalid service options", () => {
  assert.deepEqual(parseHttpMcpArgs([]), { port: 8766, hostPort: 8765 });
  assert.deepEqual(parseHttpMcpArgs(["--port", "9876"]), { port: 9876, hostPort: 8765 });
  assert.throws(() => parseHttpMcpArgs(["--port", "0"]), /Invalid port/);
  assert.throws(() => parseHttpMcpArgs(["--host", "0.0.0.0"]), /Unknown HTTP MCP option/);
});

test("negotiates the 2025-06-18 protocol version over Streamable HTTP", async () => {
  const host = await syntheticHost();
  const service = await startHttpMcpServer({
    port: 0,
    hostPort: host.port,
    hostClient: new HostCommandClient({ port: host.port }),
  });
  const headers = {
    Accept: "application/json, text/event-stream",
    "Content-Type": "application/json",
  };
  try {
    const initialized = await fetch(service.url, {
      method: "POST",
      headers,
      body: JSON.stringify({
        jsonrpc: "2.0",
        id: 1,
        method: "initialize",
        params: {
          protocolVersion: "2025-06-18",
          capabilities: {},
          clientInfo: { name: "protocol-version-test", version: "1.0.0" },
        },
      }),
    });
    assert.equal(initialized.status, 200);
    const sessionId = initialized.headers.get("mcp-session-id");
    assert.ok(sessionId);
    assert.equal((await initialized.json()).result.protocolVersion, "2025-06-18");
    const listed = await fetch(service.url, {
      method: "POST",
      headers: {
        ...headers,
        "MCP-Session-Id": sessionId,
        "MCP-Protocol-Version": "2025-06-18",
      },
      body: JSON.stringify({ jsonrpc: "2.0", id: 2, method: "tools/list" }),
    });
    assert.equal(listed.status, 200);
    assert.equal((await listed.json()).result.tools.length, expectedTools.length);
  } finally {
    await service.close();
    await host.close();
  }
});

test("the official Streamable HTTP client initializes, lists the shared schemas and calls tools", async () => {
  const continuationNotes = [
    {
      beatOffset: "0/1",
      duration: "2/1",
      kind: "singleNote",
      notation: "E4",
    },
  ];
  const host = await syntheticHost((command) => {
    if (command.type === "getScoreContinuations") return { revision: 12, notes: continuationNotes };
    if (command.expectedRevision === 9)
      return { error: { code: "RevisionConflict", message: "stale revision" } };
    return { accepted: command.type, expectedRevision: command.expectedRevision ?? null };
  });
  const bridge = new HostCommandClient({ port: host.port });
  const service = await startHttpMcpServer({ port: 0, hostPort: host.port, hostClient: bridge });
  const client = await connectMcp(service.url);
  try {
    const listed = await client.client.listTools();
    assert.deepEqual(listed.tools.map((tool) => tool.name).sort(), [...expectedTools].sort());
    const sourceSchema = JSON.parse(
      await readFile(path.join(root, "vst-host-server", "schemas", "mcp-tools.json"), "utf8"),
    );
    assert.deepEqual(listed.tools, sourceSchema);
    const argumentsByTool = {
      applyScoreBatch: { expectedRevision: 0, operations: [] },
      validateScoreBatch: {
        expectedRevision: 0,
        operations: [{ op: "appendMeasures", measures: [{ timeSignature: "4/4", notes: [] }] }],
      },
      applyScoreTempoBatch: {
        expectedRevision: 0,
        operations: [{ op: "appendMeasures", measures: [{ timeSignature: "4/4", notes: [] }] }],
        tempo: { defaultBpm: 120, upsertPoints: [], deletePoints: [] },
      },
      updateTempoMap: {
        defaultBpm: 120,
        expectedRevision: 0,
        upsertPoints: [],
        deletePoints: [],
      },
      listMeasures: { limit: 1 },
      listMemoWindow: { limit: 1 },
      getMeasure: { measureId: "measure-1" },
      getScoreContinuations: { measureId: "measure-1" },
      getTempoMap: {},
      getNotationCapabilities: { chords: ["C", "Missing"] },
      getStorageMetrics: {},
      getPlaybackStatus: {},
      startPlayback: { position: { measureId: "measure-1", beatOffset: "0/1" } },
      pausePlayback: {},
      resumePlayback: {},
      stopPlayback: {},
      skipPlayback: { direction: "next", measureCount: 1 },
      seekPlayback: { position: { measureId: "measure-1", beatOffset: "0/1" } },
      setPlaybackTempo: { bpm: 120, expectedRevision: 0 },
      savePluginState: {},
    };
    for (const name of expectedTools) {
      const result = await client.client.callTool({ name, arguments: argumentsByTool[name] });
      assert.deepEqual(
        JSON.parse(result.content[0].text),
        name === "getScoreContinuations"
          ? { revision: 12, notes: continuationNotes }
          : { accepted: name, expectedRevision: argumentsByTool[name].expectedRevision ?? null },
      );
    }
    const conflict = await client.client.callTool({
      name: "applyScoreBatch",
      arguments: { expectedRevision: 9, operations: [] },
    });
    assert.equal(conflict.isError, true);
    assert.deepEqual(JSON.parse(conflict.content[0].text), {
      error: { code: "RevisionConflict", message: "stale revision" },
    });
    assert.deepEqual(
      host.commands.map((command) => command.type),
      [...expectedTools, "applyScoreBatch"],
    );
    assert.deepEqual(
      host.commands.find((command) => command.type === "seekPlayback"),
      { type: "seekPlayback", position: { measureId: "measure-1", beatOffset: "0/1" } },
    );
    for (const command of host.commands.filter(({ type }) =>
      [
        "applyScoreBatch",
        "validateScoreBatch",
        "applyScoreTempoBatch",
        "updateTempoMap",
        "setPlaybackTempo",
      ].includes(type),
    )) {
      assert.equal(Object.hasOwn(command, "requestId"), false);
    }
    assert.equal(host.commands[0].expectedRevision, 0);
    assert.equal(host.commands[1].expectedRevision, 0);
    assert.equal(host.commands.at(-1).expectedRevision, 9);
  } finally {
    await client.close();
    await service.close();
    await host.close();
  }
});

test("independent MCP clients share the host without mixing concurrent results", async () => {
  const host = await syntheticHost(async (command) => {
    await new Promise((resolve) => setTimeout(resolve, command.type === "getTempoMap" ? 20 : 2));
    return { result: command.type };
  });
  const service = await startHttpMcpServer({
    port: 0,
    hostPort: host.port,
    hostClient: new HostCommandClient({ port: host.port }),
  });
  const first = await connectMcp(service.url);
  const second = await connectMcp(service.url);
  try {
    const results = await Promise.all([
      first.client.callTool({ name: "getTempoMap", arguments: {} }),
      second.client.callTool({ name: "getPlaybackStatus", arguments: {} }),
    ]);
    assert.deepEqual(
      results.map((result) => JSON.parse(result.content[0].text)),
      [{ result: "getTempoMap" }, { result: "getPlaybackStatus" }],
    );
    assert.deepEqual(host.commands.map((command) => command.type).sort(), [
      "getPlaybackStatus",
      "getTempoMap",
    ]);
  } finally {
    await Promise.all([first.close(), second.close()]);
    await service.close();
    await host.close();
  }
});

test("loopback Host and Origin checks reject rebinding and restrict CORS", async () => {
  const host = await syntheticHost();
  const service = await startHttpMcpServer({
    port: 0,
    hostPort: host.port,
    hostClient: new HostCommandClient({ port: host.port }),
  });
  try {
    const trusted = await fetch(service.url, {
      method: "OPTIONS",
      headers: {
        Origin: "http://localhost:5173",
        "Access-Control-Request-Method": "POST",
      },
    });
    assert.equal(trusted.status, 204);
    assert.equal(trusted.headers.get("access-control-allow-origin"), "http://localhost:5173");
    const rejected = await fetch(service.url, {
      method: "OPTIONS",
      headers: { Origin: "https://evil.example" },
    });
    assert.equal(rejected.status, 403);
    assert.equal(rejected.headers.get("access-control-allow-origin"), null);
    const duplicateOrigin = await rawRequest(service.port, [
      "Origin: http://localhost:5173",
      "Origin: http://127.0.0.1:5173",
    ]);
    assert.equal(duplicateOrigin.status, 403);
    const invalidHost = await rawRequest(service.port, ["Host: attacker.example"]);
    assert.equal(invalidHost.status, 400);
    const duplicateHost = await rawRequest(service.port, [
      `Host: 127.0.0.1:${service.port}`,
      `Host: localhost:${service.port}`,
    ]);
    assert.equal(duplicateHost.status, 400);
    const missingPort = await rawRequest(service.port, ["Host: localhost"]);
    assert.equal(missingPort.status, 400);
    assert.match(missingPort.body, /Invalid Host header/);
    const noOrigin = await fetch(service.url);
    assert.notEqual(noOrigin.status, 403);
  } finally {
    await service.close();
    await host.close();
  }
});

test("loopback Host authorities require the listener port unless it is HTTP default 80", () => {
  assert.equal(validLoopbackAuthority("localhost", 80), true);
  assert.equal(validLoopbackAuthority("localhost", 8766), false);
  assert.equal(validLoopbackAuthority("localhost:8766", 8766), true);
  assert.equal(validLoopbackAuthority("localhost:80", 8766), false);
});

test("an HTTP bind failure leaves the existing listener untouched", async () => {
  const occupied = createServer();
  await new Promise((resolve) => occupied.listen(0, "127.0.0.1", resolve));
  let hostClientClosed = false;
  const hostClient = {
    waitUntilConnected: async () => {},
    close: async () => {
      hostClientClosed = true;
    },
    drain: async () => {},
  };
  try {
    await assert.rejects(
      startHttpMcpServer({
        port: occupied.address().port,
        hostClient,
      }),
      /EADDRINUSE/,
    );
    assert.equal(occupied.listening, true);
    assert.equal(hostClientClosed, true);
  } finally {
    await new Promise((resolve) => occupied.close(resolve));
  }
});

function rawRequest(port, headers) {
  return new Promise((resolve, reject) => {
    const socket = connect(port, "127.0.0.1");
    let response = "";
    socket.once("connect", () => {
      const requestHeaders = headers.some((header) => /^host:/i.test(header))
        ? headers
        : [`Host: 127.0.0.1:${port}`, ...headers];
      socket.write(
        `GET /mcp HTTP/1.1\r\n${requestHeaders.join("\r\n")}\r\nConnection: close\r\n\r\n`,
      );
    });
    socket.on("data", (chunk) => {
      response += chunk.toString();
    });
    socket.once("end", () => {
      const status = Number(/^HTTP\/1\.1 (\d+)/.exec(response)?.[1]);
      const [headers, ...body] = response.split("\r\n\r\n");
      resolve({ status, headers, body: body.join("\r\n\r\n") });
    });
    socket.once("error", reject);
  });
}

test("a sent command that loses its host response is unknown and never replayed", async () => {
  const host = await syntheticHost((command) =>
    command.type === "applyScoreBatch" ? new Promise(() => {}) : { accepted: command.type },
  );
  const bridge = new HostCommandClient({
    port: host.port,
    reconnectDelayMs: 10,
    commandTimeoutMs: 500,
  });

  test("HTTP calls fail unknown after host disconnect and work again after reconnect", async () => {
    const host = await syntheticHost((command) =>
      command.type === "applyScoreBatch" ? new Promise(() => {}) : { accepted: command.type },
    );
    const bridge = new HostCommandClient({
      port: host.port,
      reconnectDelayMs: 10,
      commandTimeoutMs: 500,
    });
    const service = await startHttpMcpServer({
      port: 0,
      hostPort: host.port,
      hostClient: bridge,
    });
    const client = await connectMcp(service.url);
    try {
      const pending = client.client.callTool({
        name: "applyScoreBatch",
        arguments: { expectedRevision: 4, operations: [] },
      });
      const deadline = Date.now() + 1_000;
      while (host.commands.length === 0 && Date.now() < deadline)
        await new Promise((resolve) => setTimeout(resolve, 5));
      assert.equal(host.commands.length, 1);
      host.terminateClients();
      await assert.rejects(pending, (error) => error.code === -32603);
      await bridge.waitUntilConnected();
      const recovered = await client.client.callTool({
        name: "getPlaybackStatus",
        arguments: {},
      });
      assert.deepEqual(JSON.parse(recovered.content[0].text), {
        accepted: "getPlaybackStatus",
      });
      assert.equal(host.commands.filter(({ type }) => type === "applyScoreBatch").length, 1);
    } finally {
      await client.close();
      await service.close();
      await host.close();
    }
  });
  await bridge.waitUntilConnected();
  try {
    const pending = bridge.execute({
      type: "applyScoreBatch",
      expectedRevision: 4,
      operations: [],
    });
    await new Promise((resolve) => setTimeout(resolve, 20));
    host.terminateClients();
    await assert.rejects(pending, (error) => error.code === "UnknownOutcome");
    await assert.rejects(
      bridge.execute({ type: "stopPlayback" }),
      (error) => error.code === "HostUnavailable",
    );
    await bridge.waitUntilConnected();
    assert.deepEqual(await bridge.execute({ type: "getPlaybackStatus" }), {
      accepted: "getPlaybackStatus",
    });
    await new Promise((resolve) => setTimeout(resolve, 30));
    assert.equal(host.commands.filter((command) => command.type === "applyScoreBatch").length, 1);
  } finally {
    await bridge.close();
    await host.close();
  }
});
