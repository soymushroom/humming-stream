import { randomUUID } from "node:crypto";
import { createServer } from "node:http";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { setTimeout as delay } from "node:timers/promises";
import { WebSocket } from "ws";
import { Server } from "@modelcontextprotocol/sdk/server/index.js";
import {
  CallToolRequestSchema,
  ErrorCode,
  ListToolsRequestSchema,
  McpError,
} from "@modelcontextprotocol/sdk/types.js";
import { StreamableHTTPServerTransport } from "@modelcontextprotocol/sdk/server/streamableHttp.js";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const tools = JSON.parse(
  readFileSync(path.join(root, "vst-host-server", "schemas", "mcp-tools.json"), "utf8"),
);
const readyMarker = "HUMMING_HTTP_MCP_READY";
const defaultPort = 8766;
const defaultHostPort = 8765;
const bodyLimitBytes = 2 * 1024 * 1024;

function commandError(code, message) {
  const error = new Error(message);
  error.code = code;
  return error;
}

export class HostCommandClient {
  constructor({
    port = defaultHostPort,
    WebSocketConstructor = WebSocket,
    reconnectDelayMs = 150,
    commandTimeoutMs = 120_000,
  } = {}) {
    this.url = `ws://127.0.0.1:${port}`;
    this.WebSocketConstructor = WebSocketConstructor;
    this.reconnectDelayMs = reconnectDelayMs;
    this.commandTimeoutMs = commandTimeoutMs;
    this.socket = null;
    this.pending = null;
    this.queue = Promise.resolve();
    this.waiters = new Set();
    this.closed = false;
    this.reconnectTimer = null;
    this.connect();
  }

  isConnected() {
    return this.socket?.readyState === this.WebSocketConstructor.OPEN;
  }

  connect() {
    if (this.closed) return;
    let socket;
    try {
      socket = new this.WebSocketConstructor(this.url);
    } catch {
      this.scheduleReconnect();
      return;
    }
    this.socket = socket;
    socket.on("open", () => {
      for (const resolve of this.waiters) resolve();
      this.waiters.clear();
    });
    socket.on("message", (data, isBinary) => {
      if (isBinary) return;
      const pending = this.pending;
      if (!pending || pending.socket !== socket) {
        socket.terminate();
        return;
      }
      clearTimeout(pending.timer);
      this.pending = null;
      try {
        pending.resolve(JSON.parse(data.toString()));
      } catch {
        pending.reject(commandError("UnknownOutcome", "Host returned an invalid response."));
        socket.terminate();
      }
    });
    socket.on("close", () => {
      if (this.socket === socket) this.socket = null;
      if (this.pending?.socket === socket) {
        const pending = this.pending;
        this.pending = null;
        clearTimeout(pending.timer);
        pending.reject(
          commandError("UnknownOutcome", "Host disconnected before the command result arrived."),
        );
      }
      if (!this.closed) this.scheduleReconnect();
    });
    socket.on("error", () => {});
  }

  scheduleReconnect() {
    if (this.closed || this.reconnectTimer) return;
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null;
      this.connect();
    }, this.reconnectDelayMs);
    this.reconnectTimer.unref?.();
  }

  waitUntilConnected(timeoutMs = 10_000) {
    if (this.isConnected()) return Promise.resolve();
    if (this.closed)
      return Promise.reject(commandError("HostUnavailable", "Host client is closed."));
    return new Promise((resolve, reject) => {
      const finish = (error) => {
        clearTimeout(timer);
        this.waiters.delete(onOpen);
        if (error) reject(error);
        else resolve();
      };
      const onOpen = () => finish();
      const timer = setTimeout(
        () =>
          finish(
            commandError(
              "HostUnavailable",
              `Host WebSocket did not connect within ${timeoutMs}ms.`,
            ),
          ),
        timeoutMs,
      );
      this.waiters.add(onOpen);
      if (this.isConnected()) onOpen();
    });
  }

  execute(command) {
    if (!this.isConnected() || this.closed)
      return Promise.reject(commandError("HostUnavailable", "Host WebSocket is disconnected."));
    const task = this.queue.then(() => {
      const socket = this.socket;
      if (!socket || socket.readyState !== this.WebSocketConstructor.OPEN || this.closed)
        throw commandError("HostUnavailable", "Host WebSocket is disconnected.");
      return new Promise((resolve, reject) => {
        const pending = {
          socket,
          resolve,
          reject,
          timer: setTimeout(() => {
            if (this.pending?.socket !== socket) return;
            this.pending = null;
            reject(
              commandError("UnknownOutcome", "Host command timed out; its result is unknown."),
            );
            socket.terminate();
          }, this.commandTimeoutMs),
        };
        this.pending = pending;
        try {
          socket.send(JSON.stringify(command), (error) => {
            if (!error) return;
            if (this.pending !== pending) return;
            this.pending = null;
            clearTimeout(pending.timer);
            reject(
              commandError(
                "UnknownOutcome",
                "Host disconnected while sending the command; its result is unknown.",
              ),
            );
            socket.terminate();
          });
        } catch {
          if (this.pending === pending) this.pending = null;
          clearTimeout(pending.timer);
          reject(
            commandError(
              "UnknownOutcome",
              "Host disconnected while sending the command; its result is unknown.",
            ),
          );
          socket.terminate();
        }
      });
    });
    this.queue = task.catch(() => {});
    return task;
  }

  drain() {
    return this.queue;
  }

  async close() {
    this.closed = true;
    clearTimeout(this.reconnectTimer);
    this.reconnectTimer = null;
    const socket = this.socket;
    this.socket = null;
    if (this.pending) {
      const pending = this.pending;
      this.pending = null;
      clearTimeout(pending.timer);
      pending.reject(
        commandError("UnknownOutcome", "Host client closed before the command result arrived."),
      );
    }
    for (const resolve of this.waiters) resolve();
    this.waiters.clear();
    socket?.close();
    if (socket && socket.readyState !== this.WebSocketConstructor.CLOSED) {
      await Promise.race([new Promise((resolve) => socket.once("close", resolve)), delay(1_000)]);
      if (socket.readyState !== this.WebSocketConstructor.CLOSED) socket.terminate();
    }
  }
}

function rawHeaderValues(request, name) {
  const values = [];
  for (let i = 0; i < request.rawHeaders.length; i += 2) {
    if (request.rawHeaders[i].toLowerCase() === name.toLowerCase())
      values.push(request.rawHeaders[i + 1]);
  }
  return values;
}

export function validLoopbackAuthority(value, expectedPort) {
  const match = /^(localhost|127\.0\.0\.1)(?::([0-9]{1,5}))?$/i.exec(value);
  if (!match) return false;
  if (match[2] === undefined) return expectedPort === 80;
  const port = Number(match[2]);
  return port > 0 && port <= 65535 && port === expectedPort;
}

function validOrigin(value) {
  const match = /^https?:\/\/(localhost|127\.0\.0\.1)(?::([0-9]{1,5}))?$/i.exec(value);
  if (!match) return false;
  return match[2] === undefined || Number(match[2]) <= 65535;
}

function respondError(response, status, message) {
  response.writeHead(status, {
    "Content-Type": "text/plain; charset=utf-8",
    "Content-Length": Buffer.byteLength(message),
    Connection: "close",
  });
  response.end(message);
}

async function readJsonBody(request) {
  if (!/^application\/json(?:\s*;|$)/i.test(request.headers["content-type"] ?? ""))
    throw commandError("BadRequest", "Content-Type must be application/json.");
  const declared = Number(request.headers["content-length"]);
  if (Number.isFinite(declared) && declared > bodyLimitBytes)
    throw commandError("BodyTooLarge", "Request body exceeds 2 MiB.");
  const chunks = [];
  let length = 0;
  for await (const chunk of request) {
    length += chunk.length;
    if (length > bodyLimitBytes) throw commandError("BodyTooLarge", "Request body exceeds 2 MiB.");
    chunks.push(chunk);
  }
  try {
    return JSON.parse(Buffer.concat(chunks).toString("utf8"));
  } catch {
    throw commandError("BadRequest", "Request body must be valid JSON.");
  }
}

export async function startHttpMcpServer({
  port = defaultPort,
  hostPort = defaultHostPort,
  hostClient = new HostCommandClient({ port: hostPort }),
  readyTimeoutMs = 10_000,
} = {}) {
  try {
    await hostClient.waitUntilConnected(readyTimeoutMs);
  } catch (error) {
    await hostClient.close();
    throw error;
  }
  const sessions = new Map();
  let closing = false;
  let closePromise;

  const createSession = () => {
    let sessionId;
    let mcpReady;
    const transport = new StreamableHTTPServerTransport({
      sessionIdGenerator: randomUUID,
      enableJsonResponse: true,
      onsessioninitialized: (id) => {
        sessionId = id;
        sessions.set(id, { transport, mcp, ready: mcpReady });
      },
      onsessionclosed: (id) => {
        sessions.delete(id);
      },
    });
    const mcp = new Server(
      { name: "humming-stream", version: "0.1.0" },
      { capabilities: { tools: {} } },
    );
    mcp.setRequestHandler(ListToolsRequestSchema, async () => ({ tools }));
    mcp.setRequestHandler(CallToolRequestSchema, async (request) => {
      const name = request.params.name;
      const args = request.params.arguments ?? {};
      if (Object.hasOwn(args, "type"))
        throw new McpError(ErrorCode.InvalidParams, "Unexpected type argument");
      let result;
      try {
        result = await hostClient.execute({ type: name, ...args });
      } catch (error) {
        throw new McpError(ErrorCode.InternalError, error.message);
      }
      const response = {
        content: [{ type: "text", text: JSON.stringify(result, null, 2) }],
      };
      if (result && typeof result === "object" && Object.hasOwn(result, "error"))
        response.isError = true;
      return response;
    });
    transport.onclose = () => {
      if (sessionId) sessions.delete(sessionId);
      void mcp.close();
    };
    mcpReady = mcp.connect(transport);
    return { transport, mcp, ready: mcpReady };
  };

  const server = createServer(async (request, response) => {
    const hosts = rawHeaderValues(request, "host");
    const origins = rawHeaderValues(request, "origin");
    if (hosts.length !== 1 || !validLoopbackAuthority(hosts[0], server.address()?.port ?? port)) {
      respondError(response, 400, "Invalid Host header.");
      return;
    }
    if (origins.length > 1 || (origins.length === 1 && !validOrigin(origins[0]))) {
      respondError(response, 403, "Untrusted Origin.");
      return;
    }
    if (closing) {
      respondError(response, 503, "MCP server is shutting down.");
      return;
    }
    const origin = origins[0];
    if (origin) {
      response.setHeader("Access-Control-Allow-Origin", origin);
      response.setHeader("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
      response.setHeader(
        "Access-Control-Allow-Headers",
        "Content-Type, MCP-Session-Id, MCP-Protocol-Version, Last-Event-ID",
      );
      response.setHeader("Access-Control-Expose-Headers", "MCP-Session-Id, MCP-Protocol-Version");
      response.setHeader("Access-Control-Max-Age", "600");
      response.setHeader("Vary", "Origin");
    }
    if (request.method === "OPTIONS") {
      if (!origin) {
        respondError(response, 400, "Origin is required for CORS preflight.");
        return;
      }
      response.writeHead(204);
      response.end();
      return;
    }
    if (request.url !== "/mcp") {
      respondError(response, 404, "Not found.");
      return;
    }

    const sessionHeaders = rawHeaderValues(request, "mcp-session-id");
    if (sessionHeaders.length > 1) {
      respondError(response, 400, "Duplicate MCP-Session-Id header.");
      return;
    }
    let parsedBody;
    if (request.method === "POST") {
      try {
        parsedBody = await readJsonBody(request);
      } catch (error) {
        respondError(response, error.code === "BodyTooLarge" ? 413 : 400, error.message);
        return;
      }
    }
    const sessionId = sessionHeaders[0];
    let session = sessionId ? sessions.get(sessionId) : null;
    if (sessionId && !session) {
      respondError(response, 404, "Unknown MCP session.");
      return;
    }
    if (!session) {
      if (request.method !== "POST" || parsedBody?.method !== "initialize") {
        respondError(response, 400, "A session must be initialized before use.");
        return;
      }
      session = createSession();
    }
    try {
      await session.ready;
      await session.transport.handleRequest(request, response, parsedBody);
    } catch (error) {
      if (response.headersSent) response.destroy(error);
      else respondError(response, 500, "MCP request handling failed.");
    }
  });

  try {
    await new Promise((resolve, reject) => {
      const onError = (error) => {
        server.off("listening", onListening);
        reject(error);
      };
      const onListening = () => {
        server.off("error", onError);
        resolve();
      };
      server.once("error", onError);
      server.once("listening", onListening);
      server.listen(port, "127.0.0.1");
    });
  } catch (error) {
    await Promise.all(
      [...sessions.values()].map(({ transport, mcp }) =>
        Promise.all([transport.close(), mcp.close()]),
      ),
    );
    await hostClient.close();
    throw error;
  }

  return {
    port: server.address().port,
    url: `http://127.0.0.1:${server.address().port}/mcp`,
    close() {
      closePromise ??= (async () => {
        closing = true;
        const stopped = new Promise((resolve) => server.close(resolve));
        for (const { transport, mcp } of sessions.values()) {
          await transport.close();
          await mcp.close();
        }
        await hostClient.drain();
        await hostClient.close();
        server.closeAllConnections?.();
        await stopped;
      })();
      return closePromise;
    },
  };
}

export function parseHttpMcpArgs(argv) {
  const options = { port: defaultPort, hostPort: defaultHostPort };
  const seen = new Set();
  for (let index = 0; index < argv.length; index += 1) {
    const name = argv[index];
    if (name !== "--port" && name !== "--host-port")
      throw new Error(`Unknown HTTP MCP option: ${name}`);
    if (seen.has(name)) throw new Error(`Option may only be specified once: ${name}`);
    const raw = argv[++index];
    if (!raw || !/^[0-9]+$/.test(raw)) throw new Error(`Expected a port after ${name}`);
    const value = Number(raw);
    if (value < 1 || value > 65535) throw new Error(`Invalid port after ${name}`);
    options[name === "--port" ? "port" : "hostPort"] = value;
    seen.add(name);
  }
  return options;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  let service;
  let stopPromise;
  const stop = async () => {
    stopPromise ??= service ? service.close() : Promise.resolve();
    await stopPromise;
  };
  const stopProcess = () => {
    void stop().then(
      () => process.exit(0),
      (error) => {
        process.stderr.write(`HTTP MCP shutdown failed: ${error.message}\n`);
        process.exit(1);
      },
    );
  };
  process.once("SIGTERM", stopProcess);
  process.once("SIGINT", stopProcess);
  try {
    service = await startHttpMcpServer(parseHttpMcpArgs(process.argv.slice(2)));
    process.stdout.write(`${readyMarker} ${service.url}\n`);
  } catch (error) {
    process.stderr.write(`HTTP MCP startup failed: ${error.message}\n`);
    process.exitCode = 1;
  }
}
