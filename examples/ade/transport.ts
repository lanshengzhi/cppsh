import { notify } from "cppsh/desktop";
import { interruptPikeRun, sendPikePrompt } from "./pike/controller";
import {
  activeThread,
  appendMessage,
  isStreaming,
  MODEL_OPTIONS,
  nowTimeLabel,
  pendingAttachments,
  persistThreads,
  pikeAvailable,
  pushLog,
  seedStressMessages,
  serverBaseUrl,
  setThreadStatus,
  showToast,
  simulatorStreaming,
  stickToBottom,
  transportMode,
  updateMessage,
  wsConnected,
} from "./store";
import type { ChatMessage, ToolCallItem } from "./types";

let activeAbort: AbortController | null = null;
let activeSocket: WebSocket | null = null;

export function abortActiveStream(): void {
  if (transportMode() === "pike") {
    void interruptPikeRun(true);
    return;
  }
  if (activeAbort) {
    activeAbort.abort("user_cancelled");
    activeAbort = null;
    pushLog(transportMode() === "live" ? "sse" : "sim", "Aborted active stream via AbortController");
    showToast("Generation stopped (AbortController)");
  }
}

export function disconnectLiveSocket(): void {
  if (activeSocket) {
    try {
      activeSocket.close(1000, "mode_switch");
    } catch {
      // Ignore close errors
    }
    activeSocket = null;
  }
  wsConnected.set(false);
}

export function connectLiveSocket(): void {
  disconnectLiveSocket();
  try {
    const httpUrl = new URL(serverBaseUrl());
    const wsProtocol = httpUrl.protocol === "https:" ? "wss:" : "ws:";
    const wsUrl = new URL(`${wsProtocol}//${httpUrl.host}/ws`);
    wsUrl.searchParams.set("client", "cppsh-ade");
    wsUrl.searchParams.set("session", activeThread()?.id ?? "default");

    const ws = new WebSocket(wsUrl);
    activeSocket = ws;

    ws.onopen = () => {
      wsConnected.set(true);
      pushLog("ws", `Connected ${wsUrl.toString()}`);
      ws.send(
        JSON.stringify({
          type: "hello",
          threadId: activeThread()?.id ?? "default",
          timestamp: Date.now(),
        })
      );
    };

    ws.onmessage = (ev) => {
      const text = typeof ev.data === "string" ? ev.data : new TextDecoder().decode(ev.data);
      try {
        const parsed = JSON.parse(text) as { type?: string; message?: string; status?: string };
        pushLog("ws", `${parsed.type ?? "event"}: ${parsed.message ?? parsed.status ?? text.slice(0, 64)}`);
      } catch {
        pushLog("ws", `frame: ${text.slice(0, 64)}`);
      }
    };

    ws.onerror = (ev) => {
      wsConnected.set(false);
      pushLog("ws", `error: ${ev.message || "connection failed (is server.ts running?)"}`);
    };

    ws.onclose = (ev) => {
      wsConnected.set(false);
      pushLog("ws", `closed (code=${ev.code})`);
      if (activeSocket === ws) activeSocket = null;
    };
  } catch (err) {
    wsConnected.set(false);
    pushLog("ws", `invalid URL: ${String(err)}`);
  }
}

export function toggleTransportMode(): void {
  const current = transportMode();
  if (current === "pike") {
    transportMode.set("live");
    connectLiveSocket();
    showToast("Switched to Live WS + SSE mode");
  } else if (current === "live") {
    disconnectLiveSocket();
    transportMode.set("simulator");
    pushLog("sim", "Switched back to built-in Simulator mode");
    showToast("Switched to offline Simulator mode");
  } else if (pikeAvailable()) {
    transportMode.set("pike");
    showToast("Switched to real Pike daemon transport");
  } else {
    transportMode.set("live");
    connectLiveSocket();
    showToast("Switched to Live WS + SSE mode");
  }
}

async function runSimulatedStream(
  threadId: string,
  assistantId: string,
  prompt: string,
  controller: AbortController
): Promise<void> {
  const toolId = `tc-${crypto.randomUUID().slice(0, 6)}`;
  const tool: ToolCallItem = {
    id: toolId,
    name: prompt.startsWith("/bench") ? "run_benchmark" : "inspect_workspace",
    args: prompt.slice(0, 48),
    status: "running",
    durationMs: 0,
    output: "Scanning shadow tree & reactive graph...",
  };

  updateMessage(threadId, assistantId, (m) => ({
    ...m,
    toolCalls: [tool],
  }));

  const tokens = [
    "Analyzed your request ",
    `\`${prompt.slice(0, 42)}\``,
    ". ",
    "The **cppsh** engine thread is streaming chunks directly into the variable-height `<List stickToBottom />` ",
    "while keeping layout incremental and zero-alloc on unchanged siblings.\n\n",
    "• *Typography*: `<Span>` inline bold/italic/code highlights shaped in a single Pango pass.\n",
    "• *Cancellation*: press `Esc` or click **Stop** at any time to trigger `AbortController.abort()`.\n",
    "• *Selection*: drag across this response and copy via `Ctrl+C` or the card toolbar.",
  ];

  const t0 = Date.now();
  await new Promise<void>((resolve) => {
    let idx = 0;
    let timer: number | null = null;

    const finish = (aborted: boolean) => {
      if (timer !== null) {
        clearTimeout(timer);
        timer = null;
      }
      updateMessage(threadId, assistantId, (m) => ({
        ...m,
        streaming: false,
        aborted,
        toolCalls: m.toolCalls?.map((tc) =>
          tc.id === toolId
            ? {
                ...tc,
                status: aborted ? "error" : "done",
                durationMs: Date.now() - t0,
                output: aborted
                  ? "Cancelled by AbortController"
                  : "Completed with 0 Yoga relayouts on unaffected rows.",
              }
            : tc
        ),
        codeBlock: aborted
          ? undefined
          : {
              language: "ts",
              code: `const ac = new AbortController();\nconst res = await fetch("/api/chat/stream", { signal: ac.signal });\nconst reader = res.body!.getReader();`,
            },
      }));
      resolve();
    };

    controller.signal.addEventListener("abort", () => finish(true), { once: true });

    const step = () => {
      if (controller.signal.aborted) return;
      if (idx >= tokens.length) {
        finish(false);
        return;
      }
      const chunk = tokens[idx++];
      updateMessage(threadId, assistantId, (m) => ({
        ...m,
        content: m.content + chunk,
      }));
      timer = setTimeout(step, 95);
    };

    timer = setTimeout(step, 140);
  });
}

async function runLiveSseStream(
  threadId: string,
  assistantId: string,
  prompt: string,
  modelId: string,
  controller: AbortController
): Promise<void> {
  const endpoint = new URL("/api/chat/stream", serverBaseUrl());
  pushLog("sse", `POST ${endpoint.pathname} (model=${modelId})`);

  if (activeSocket && activeSocket.readyState === WebSocket.OPEN) {
    activeSocket.send(
      JSON.stringify({ type: "prompt_start", threadId, modelId, promptPreview: prompt.slice(0, 60) })
    );
  }

  const response = await fetch(endpoint, {
    method: "POST",
    headers: { "Content-Type": "application/json", Accept: "text/event-stream" },
    body: JSON.stringify({ threadId, modelId, prompt }),
    signal: controller.signal,
  });

  if (!response.ok || !response.body) {
    throw new Error(`HTTP ${response.status} ${response.statusText}`);
  }

  const reader = response.body.getReader();
  const decoder = new TextDecoder();
  let buffer = "";

  try {
    while (true) {
      const { done, value } = await reader.read();
      if (done) break;
      if (value) {
        buffer += decoder.decode(value, { stream: true });
        let sepIdx = buffer.indexOf("\n\n");
        while (sepIdx !== -1) {
          const frame = buffer.slice(0, sepIdx);
          buffer = buffer.slice(sepIdx + 2);
          for (const line of frame.split("\n")) {
            if (!line.startsWith("data:")) continue;
            const payload = line.slice(5).trim();
            if (payload === "[DONE]") break;
            try {
              const ev = JSON.parse(payload) as {
                type: string;
                delta?: string;
                tool?: ToolCallItem;
              };
              if (ev.type === "token" && ev.delta) {
                updateMessage(threadId, assistantId, (m) => ({
                  ...m,
                  content: m.content + ev.delta,
                }));
              } else if (ev.type === "tool" && ev.tool) {
                const tool = ev.tool;
                updateMessage(threadId, assistantId, (m) => ({
                  ...m,
                  toolCalls: [...(m.toolCalls ?? []).filter((x) => x.id !== tool.id), tool],
                }));
              }
            } catch {
              // Ignore non-JSON SSE comments
            }
          }
          sepIdx = buffer.indexOf("\n\n");
        }
      }
    }
    updateMessage(threadId, assistantId, (m) => ({ ...m, streaming: false }));
    pushLog("sse", "Stream completed cleanly");
  } finally {
    reader.releaseLock();
  }
}

export async function sendPrompt(rawText: string): Promise<void> {
  const prompt = rawText.trim();
  if (!prompt) return;

  if (transportMode() === "pike") {
    await sendPikePrompt(prompt);
    return;
  }

  if (prompt === "/seed200") {
    seedStressMessages(200);
    return;
  }

  const thread = activeThread();
  if (!thread) return;

  if (isStreaming()) {
    abortActiveStream();
  }

  const atts = pendingAttachments();
  pendingAttachments.set([]);

  const userMsg: ChatMessage = {
    id: crypto.randomUUID(),
    role: "user",
    author: "You",
    timestamp: nowTimeLabel(),
    content: prompt,
    attachments: atts.length > 0 ? atts : undefined,
  };
  appendMessage(thread.id, userMsg);
  stickToBottom.set(true);

  const models = MODEL_OPTIONS();
  const model = models.find((m) => m.id === thread.modelId) ?? models[0];
  const assistantId = crypto.randomUUID();
  const assistantMsg: ChatMessage = {
    id: assistantId,
    role: "assistant",
    author: model.label,
    timestamp: nowTimeLabel(),
    content: "",
    streaming: true,
  };
  appendMessage(thread.id, assistantMsg);

  const controller = new AbortController();
  activeAbort = controller;
  simulatorStreaming.set(true);
  setThreadStatus(thread.id, "streaming");

  queueMicrotask(() => {
    pushLog(
      transportMode() === "live" ? "sse" : "sim",
      `Started turn ${assistantId.slice(0, 8)} on ${model.label}`
    );
  });

  try {
    if (transportMode() === "live") {
      await runLiveSseStream(thread.id, assistantId, prompt, model.id, controller);
    } else {
      await runSimulatedStream(thread.id, assistantId, prompt, controller);
    }
    setThreadStatus(thread.id, controller.signal.aborted ? "idle" : "done");
    if (!controller.signal.aborted) {
      void notify({
        title: "ADE Turn Complete",
        body: `${model.label} finished responding in "${thread.title.slice(0, 36)}"`,
        priority: "low",
      }).catch(() => {});
    }
  } catch (err) {
    const aborted = controller.signal.aborted;
    updateMessage(thread.id, assistantId, (m) => ({
      ...m,
      streaming: false,
      aborted,
      content:
        m.content +
        (aborted
          ? "\n\n*[Stream cancelled]*"
          : `\n\n*Live stream error: ${String(err)}. Start \`bun examples/ade/server.ts\` or switch to Simulator mode.*`),
    }));
    setThreadStatus(thread.id, aborted ? "idle" : "error");
    pushLog("sse", aborted ? "Aborted stream" : `Error: ${String(err)}`);
  } finally {
    if (activeAbort === controller) activeAbort = null;
    simulatorStreaming.set(false);
    persistThreads();
  }
}
