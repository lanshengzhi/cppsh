#!/usr/bin/env bun
// Zero-dependency local mock ADE server for examples/ade Live WS + SSE mode.
// Usage:
//   bun examples/ade/server.ts                   (TCP: http://127.0.0.1:4319)
//   bun examples/ade/server.ts --port 4319
//   bun examples/ade/server.ts --uds /tmp/cppsh-ade.sock

import { existsSync, unlinkSync } from "node:fs";

const args = process.argv.slice(2);
let port = 4319;
let udsPath: string | null = null;

for (let i = 0; i < args.length; i++) {
  if (args[i] === "--port" && args[i + 1]) {
    port = Number(args[++i]) || 4319;
  } else if (args[i] === "--uds" && args[i + 1]) {
    udsPath = args[++i];
  }
}

if (udsPath && existsSync(udsPath)) {
  unlinkSync(udsPath);
}

const clients = new Set<{ send(data: string): void }>();

function broadcastWs(payload: Record<string, unknown>): void {
  const encoded = JSON.stringify(payload);
  for (const ws of clients) {
    try {
      ws.send(encoded);
    } catch {
      clients.delete(ws);
    }
  }
}

function makeSseStream(prompt: string, modelId: string, threadId: string): ReadableStream<Uint8Array> {
  const encoder = new TextEncoder();
  const toolId = `live-tc-${crypto.randomUUID().slice(0, 6)}`;
  const tokens = [
    `**[Live SSE · ${modelId}]** `,
    `Received prompt \`${prompt.slice(0, 48)}\`. `,
    "Streaming UTF-8 chunks over `fetch().body.getReader()` + `TextDecoder({ stream: true })` ",
    "while control-plane telemetry flows concurrently on `WebSocket /ws`.\n\n",
    "• Press `Esc` mid-stream to verify `AbortController` cancels the HTTP worker cleanly.\n",
    "• Every token updates only the active `<List>` row with incremental Pango shaping.",
  ];

  let timer: ReturnType<typeof setTimeout> | null = null;
  let closed = false;

  return new ReadableStream<Uint8Array>({
    start(controller) {
      const sendEvent = (obj: Record<string, unknown>) => {
        if (closed) return;
        controller.enqueue(encoder.encode(`data: ${JSON.stringify(obj)}\n\n`));
      };

      const t0 = Date.now();
      sendEvent({
        type: "tool",
        tool: {
          id: toolId,
          name: "live_sse_dispatch",
          args: `${modelId} · ${threadId}`,
          status: "running",
          durationMs: 0,
          output: "Streaming from examples/ade/server.ts...",
        },
      });
      broadcastWs({
        type: "turn_started",
        threadId,
        message: `SSE stream opened for ${modelId}`,
      });

      let idx = 0;
      const tick = () => {
        if (closed) return;
        if (idx >= tokens.length) {
          sendEvent({
            type: "tool",
            tool: {
              id: toolId,
              name: "live_sse_dispatch",
              args: `${modelId} · ${threadId}`,
              status: "done",
              durationMs: Date.now() - t0,
              output: "All SSE frames delivered cleanly.",
            },
          });
          controller.enqueue(encoder.encode("data: [DONE]\n\n"));
          closed = true;
          controller.close();
          broadcastWs({
            type: "turn_completed",
            threadId,
            message: `SSE turn finished (${Date.now() - t0} ms)`,
          });
          return;
        }
        sendEvent({ type: "token", delta: tokens[idx++] });
        timer = setTimeout(tick, 90);
      };

      timer = setTimeout(tick, 120);
    },
    cancel() {
      closed = true;
      if (timer !== null) {
        clearTimeout(timer);
        timer = null;
      }
      broadcastWs({
        type: "turn_aborted",
        threadId,
        message: "Client aborted SSE stream via AbortController",
      });
    },
  });
}

const serverConfig = {
  fetch(req: Request, srv: { upgrade(r: Request): boolean }) {
    const url = new URL(req.url);

    if (url.pathname === "/ws") {
      if (srv.upgrade(req)) return undefined;
      return new Response("WebSocket upgrade failed", { status: 400 });
    }

    if (url.pathname === "/health") {
      return Response.json({
        ok: true,
        clients: clients.size,
        transport: udsPath ? `uds:${udsPath}` : `tcp:127.0.0.1:${port}`,
      });
    }

    if (url.pathname === "/api/chat/stream" && req.method === "POST") {
      return req
        .json()
        .then((body) => {
          const parsed = body as { prompt?: string; modelId?: string; threadId?: string };
          const stream = makeSseStream(
            parsed.prompt ?? "",
            parsed.modelId ?? "live-model",
            parsed.threadId ?? "default"
          );
          return new Response(stream, {
            status: 200,
            headers: {
              "Content-Type": "text/event-stream; charset=utf-8",
              "Cache-Control": "no-cache",
              Connection: "keep-alive",
            },
          });
        })
        .catch(() => new Response("Invalid JSON body", { status: 400 }));
    }

    return new Response("cppsh ADE mock server: /health, /ws, POST /api/chat/stream\n", {
      status: 200,
    });
  },
  websocket: {
    open(ws: { send(data: string): void }) {
      clients.add(ws);
      ws.send(
        JSON.stringify({
          type: "connected",
          message: `Connected to cppsh ADE mock server (${clients.size} client(s))`,
        })
      );
    },
    message(ws: { send(data: string): void }, message: string | Uint8Array) {
      const text = typeof message === "string" ? message : new TextDecoder().decode(message);
      try {
        const ev = JSON.parse(text) as { type?: string; threadId?: string };
        ws.send(
          JSON.stringify({
            type: "ack",
            message: `Ack ${ev.type ?? "msg"} (${ev.threadId ?? "default"})`,
          })
        );
      } catch {
        ws.send(JSON.stringify({ type: "echo", message: text.slice(0, 80) }));
      }
    },
    close(ws: { send(data: string): void }) {
      clients.delete(ws);
    },
  },
};

const server = udsPath
  ? Bun.serve({ unix: udsPath, ...serverConfig })
  : Bun.serve({ hostname: "127.0.0.1", port, ...serverConfig });

console.log(
  udsPath
    ? `cppsh ADE mock server listening on UDS ${udsPath}`
    : `cppsh ADE mock server listening on http://127.0.0.1:${server.port} (ws://127.0.0.1:${server.port}/ws)`
);
