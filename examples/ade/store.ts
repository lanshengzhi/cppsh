import { colorScheme, computed, signal, Storage } from "cppsh";
import { DARK_THEME, LIGHT_THEME } from "./theme";
import type {
  ChatMessage,
  ContextMenuState,
  MessageAttachment,
  ModelOption,
  Thread,
  TransportLogEntry,
  TransportMode,
} from "./types";

const STORAGE_KEY_THREADS = "cppsh.ade.threads.v1";
const STORAGE_KEY_PREFS = "cppsh.ade.prefs.v1";

export const MODEL_OPTIONS: ModelOption[] = [
  { id: "claude-sonnet-4", label: "Claude Sonnet", provider: "claude", reasoning: "balanced" },
  { id: "codex-5.3", label: "Codex 5.3", provider: "codex", reasoning: "deep" },
  { id: "gemini-4-neon", label: "Gemini Neon", provider: "gemini", reasoning: "fast" },
];

export const WORKSPACE_FILES = [
  "libs/core/src/core.cpp",
  "libs/js/src/runtime_impl.hpp",
  "libs/platform-linux/src/cppsh_view.cpp",
  "libs/platform-linux/src/pango_text.cpp",
  "tools/compiler/compile.ts",
  "types/cppsh.d.ts",
  "examples/ade/App.tsx",
  "examples/ade/server.ts",
];

export const SLASH_COMMANDS = [
  { id: "review", label: "/review", description: "Run Standards + Spec two-axis review" },
  { id: "bench", label: "/bench", description: "Compare cppsh-bench against docs/benchmarks.md" },
  { id: "diff", label: "/diff", description: "Summarize staged & unstaged workspace diffs" },
  { id: "seed200", label: "/seed200", description: "Append 200 variable-height messages to test <List>" },
];

export function nowTimeLabel(): string {
  const d = new Date();
  const hh = String(d.getHours()).padStart(2, "0");
  const mm = String(d.getMinutes()).padStart(2, "0");
  const ss = String(d.getSeconds()).padStart(2, "0");
  return `${hh}:${mm}:${ss}`;
}

// 1x1 blue PNG sample encoded cleanly via Uint8Array for Clipboard.writeImage demo.
export const SAMPLE_PNG_BYTES = new Uint8Array([
  0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
  0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53,
  0xde, 0x00, 0x00, 0x00, 0x0c, 0x49, 0x44, 0x41, 0x54, 0x08, 0xd7, 0x63, 0x38, 0x98, 0xf8, 0x0f,
  0x00, 0x01, 0x63, 0x01, 0x36, 0xa2, 0x12, 0x3a, 0x46, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
  0x44, 0xae, 0x42, 0x60, 0x82,
]);

function makeInitialThreads(): Thread[] {
  const t1Diff = {
    path: "libs/platform-linux/src/pango_text.cpp",
    additions: 18,
    deletions: 4,
    lines: [
      "@@ -214,6 +214,20 @@ ShapedText PangoTextEngine::recolor(const ShapedText& prev, Color c) {",
      "   ShapedText next = prev;",
      "-  next.color = c;",
      "+  next.default_color = c;",
      "+  for (auto& run : next.runs) {",
      "+    if (!run.has_explicit_color) run.color = c;",
      "+  }",
      "   return next;",
      " }",
    ],
  };

  return [
    {
      id: "thr-spec1-ade",
      title: "Verify single-pass Pango recolor & 60 Hz ADE streaming",
      branch: "feat/ade-infrastructure-foundation",
      modelId: "claude-sonnet-4",
      pinned: true,
      status: "done",
      updatedAt: "13:42",
      changedFiles: [
        t1Diff,
        {
          path: "libs/core/src/core.cpp",
          additions: 42,
          deletions: 7,
          lines: [
            "@@ -410,4 +410,12 @@ void Core::commit() {",
            "+  if (dirty_layout_nodes_.empty() && !dirty_texts_.empty()) {",
            "+    flush_recolor_only();",
            "+    return;",
            "+  }",
          ],
        },
      ],
      messages: [
        {
          id: "msg-1",
          role: "user",
          author: "You",
          timestamp: "13:40:12",
          content:
            "Audit @libs/platform-linux/src/pango_text.cpp and confirm color-only text updates bypass both Yoga layout and Pango shaping.",
        },
        {
          id: "msg-2",
          role: "assistant",
          author: "Claude Sonnet",
          timestamp: "13:40:19",
          content:
            "Verified the single-pass text pipeline. Color-only changes route through **TextEngine::recolor()** (`1.1 µs` on release) without touching Yoga or Pango layout. Drag-select any paragraph here to test `<Selectable>` and `Selection.copy()`.",
          toolCalls: [
            {
              id: "tc-1",
              name: "read_file",
              args: "libs/platform-linux/src/pango_text.cpp:200-260",
              status: "done",
              durationMs: 4,
              output: "Confirmed recolor() preserves GlyphRun vectors and only updates default run color.",
            },
            {
              id: "tc-2",
              name: "run_command",
              args: "./build/release/apps/bench/cppsh-bench --filter ade",
              status: "done",
              durationMs: 182,
              output: "ADE 60 Hz 1,200-row streaming: 288.1 µs / frame (1.7% of 16.6 ms budget).",
            },
          ],
          diff: t1Diff,
          codeBlock: {
            language: "tsx",
            code: `<List data={messages()} estimatedItemHeight={132} stickToBottom={stickToBottom()}>\n  {(msg) => <MessageCard message={msg} />}\n</List>`,
          },
        },
      ],
    },
    {
      id: "thr-ws-sse",
      title: "Wire WebSocket control plane + SSE token streaming with AbortController",
      branch: "feat/transport-live",
      modelId: "codex-5.3",
      pinned: false,
      status: "idle",
      updatedAt: "13:18",
      changedFiles: [
        {
          path: "examples/ade/transport.ts",
          additions: 96,
          deletions: 0,
          lines: [
            "+const reader = response.body.getReader();",
            "+const decoder = new TextDecoder();",
            "+while (!controller.signal.aborted) { ... }",
          ],
        },
      ],
      messages: [
        {
          id: "msg-ws-1",
          role: "user",
          author: "You",
          timestamp: "13:15:04",
          content: "Start `bun examples/ade/server.ts` and switch the titlebar pill to **Live WS+SSE** to test real background-thread WebSocket + streaming fetch cancellation.",
        },
        {
          id: "msg-ws-2",
          role: "assistant",
          author: "Codex 5.3",
          timestamp: "13:15:11",
          content:
            "Ready. In **Simulator** mode this thread streams locally with zero setup. Toggle to **Live WS+SSE** in the titlebar once `bun examples/ade/server.ts` is running, then press `Esc` mid-stream to verify `AbortController` teardown.",
        },
      ],
    },
    {
      id: "thr-keyboard-ux",
      title: "Keyboard-first navigation: Ctrl+K palette, @file & /slash caret popups",
      branch: "main",
      modelId: "gemini-4-neon",
      pinned: false,
      status: "idle",
      updatedAt: "12:55",
      changedFiles: [],
      messages: [
        {
          id: "msg-kb-1",
          role: "assistant",
          author: "Gemini Neon",
          timestamp: "12:55:00",
          content:
            "Try these keyboard & pointer flows:\n• Press `Ctrl+K` to open the modal Command Palette (focus-trapped `<Overlay>`).\n• Type `@` or `/` in the composer below to see `getCaretRect()` anchored completions.\n• Drag the left or right pane dividers (`col-resize` + pointer capture).\n• Right-click any thread in the sidebar for a native-positioned context menu.",
        },
      ],
    },
  ];
}

interface StoredPrefs {
  themeOverride: "auto" | "dark" | "light";
  sidebarWidth: number;
  inspectorWidth: number;
  inspectorOpen: boolean;
  workspacePath: string;
}

function loadPrefs(): StoredPrefs {
  try {
    const raw = Storage.get(STORAGE_KEY_PREFS);
    if (raw) {
      const parsed = JSON.parse(raw) as Partial<StoredPrefs>;
      return {
        themeOverride:
          parsed.themeOverride === "light" || parsed.themeOverride === "dark"
            ? parsed.themeOverride
            : "dark",
        sidebarWidth:
          typeof parsed.sidebarWidth === "number"
            ? Math.max(200, Math.min(380, parsed.sidebarWidth))
            : 256,
        inspectorWidth:
          typeof parsed.inspectorWidth === "number"
            ? Math.max(240, Math.min(440, parsed.inspectorWidth))
            : 300,
        inspectorOpen: typeof parsed.inspectorOpen === "boolean" ? parsed.inspectorOpen : true,
        workspacePath:
          typeof parsed.workspacePath === "string" && parsed.workspacePath.length > 0
            ? parsed.workspacePath
            : "/workspace/cppsh",
      };
    }
  } catch {
    // Ignore corrupt storage entries
  }
  return {
    themeOverride: "dark",
    sidebarWidth: 256,
    inspectorWidth: 300,
    inspectorOpen: true,
    workspacePath: "/workspace/cppsh",
  };
}

function loadThreads(): Thread[] {
  try {
    const raw = Storage.get(STORAGE_KEY_THREADS);
    if (raw) {
      const parsed = JSON.parse(raw) as Thread[];
      if (Array.isArray(parsed) && parsed.length > 0) {
        return parsed;
      }
    }
  } catch {
    // Fallback to initial seed threads
  }
  return makeInitialThreads();
}

const initialPrefs = loadPrefs();
const initialThreads = loadThreads();

export const threads = signal<Thread[]>(initialThreads);
export const activeThreadId = signal<string>(initialThreads[0]?.id ?? "");
export const themeOverride = signal<"auto" | "dark" | "light">(initialPrefs.themeOverride);
export const sidebarWidth = signal<number>(initialPrefs.sidebarWidth);
export const inspectorWidth = signal<number>(initialPrefs.inspectorWidth);
export const inspectorOpen = signal<boolean>(initialPrefs.inspectorOpen);
export const workspacePath = signal<string>(initialPrefs.workspacePath);

export const transportMode = signal<TransportMode>("simulator");
export const serverBaseUrl = signal<string>("http://127.0.0.1:4319");
export const wsConnected = signal<boolean>(false);
export const transportLogs = signal<TransportLogEntry[]>([
  {
    id: crypto.randomUUID(),
    time: nowTimeLabel(),
    channel: "sim",
    summary: "ADE workbench ready (Simulator mode). Start server.ts for Live WS+SSE.",
  },
]);

export const composerText = signal<string>("");
export const pendingAttachments = signal<MessageAttachment[]>([]);
export const stickToBottom = signal<boolean>(true);
export const paletteOpen = signal<boolean>(false);
export const contextMenu = signal<ContextMenuState | null>(null);
export const statusToast = signal<string>("");
export const isStreaming = signal<boolean>(false);

let toastTimer: number | null = null;

export function showToast(msg: string): void {
  statusToast.set(msg);
  if (toastTimer !== null) clearTimeout(toastTimer);
  toastTimer = setTimeout(() => {
    statusToast.set("");
    toastTimer = null;
  }, 3200);
}

export function pushLog(channel: TransportLogEntry["channel"], summary: string): void {
  transportLogs.update((prev) => {
    const next: TransportLogEntry[] = [
      { id: crypto.randomUUID(), time: nowTimeLabel(), channel, summary },
      ...prev,
    ];
    return next.length > 60 ? next.slice(0, 60) : next;
  });
}

export const theme = computed(() => {
  const override = themeOverride();
  if (override === "light") return LIGHT_THEME;
  if (override === "dark") return DARK_THEME;
  return colorScheme() === "light" ? LIGHT_THEME : DARK_THEME;
});

export const activeThread = computed<Thread | undefined>(() => {
  const id = activeThreadId();
  return threads().find((t) => t.id === id) ?? threads()[0];
});

export const sortedThreads = computed<Thread[]>(() => {
  const list = [...threads()];
  list.sort((a, b) => Number(b.pinned) - Number(a.pinned));
  return list;
});

export function persistPrefs(): void {
  try {
    const prefs: StoredPrefs = {
      themeOverride: themeOverride(),
      sidebarWidth: Math.round(sidebarWidth()),
      inspectorWidth: Math.round(inspectorWidth()),
      inspectorOpen: inspectorOpen(),
      workspacePath: workspacePath(),
    };
    Storage.set(STORAGE_KEY_PREFS, JSON.stringify(prefs));
  } catch {
    // Ignore storage write errors
  }
}

export function persistThreads(): void {
  try {
    // Persist up to 24 threads / 60 messages per thread to keep Storage snappy
    const trimmed = threads()
      .slice(0, 24)
      .map((t) => ({
        ...t,
        status: t.status === "streaming" ? ("idle" as const) : t.status,
        messages: t.messages.slice(-60).map((m) => ({ ...m, streaming: false })),
      }));
    Storage.set(STORAGE_KEY_THREADS, JSON.stringify(trimmed));
  } catch {
    // Ignore storage write errors
  }
}

export function createNewThread(title = "New agent session"): Thread {
  const id = `thr-${crypto.randomUUID().slice(0, 8)}`;
  const thread: Thread = {
    id,
    title,
    branch: `feat/${id.slice(4)}`,
    modelId: activeThread()?.modelId ?? MODEL_OPTIONS[0].id,
    pinned: false,
    status: "idle",
    updatedAt: nowTimeLabel().slice(0, 5),
    changedFiles: [],
    messages: [
      {
        id: crypto.randomUUID(),
        role: "system",
        author: "System",
        timestamp: nowTimeLabel(),
        content: `Session ${id} initialized in ${workspacePath()}. Type a prompt, @file, or /command below.`,
      },
    ],
  };
  threads.update((prev) => [thread, ...prev]);
  activeThreadId.set(id);
  persistThreads();
  return thread;
}

export function togglePinThread(threadId: string): void {
  threads.update((prev) =>
    prev.map((t) => (t.id === threadId ? { ...t, pinned: !t.pinned } : t))
  );
  persistThreads();
}

export function deleteThread(threadId: string): void {
  const current = threads();
  if (current.length <= 1) {
    showToast("Cannot delete the last remaining thread");
    return;
  }
  const next = current.filter((t) => t.id !== threadId);
  threads.set(next);
  if (activeThreadId() === threadId) {
    activeThreadId.set(next[0].id);
  }
  persistThreads();
}

export function setThreadModel(threadId: string, modelId: string): void {
  threads.update((prev) =>
    prev.map((t) => (t.id === threadId ? { ...t, modelId } : t))
  );
  persistThreads();
}

export function appendMessage(threadId: string, msg: ChatMessage): void {
  threads.update((prev) =>
    prev.map((t) => {
      if (t.id !== threadId) return t;
      const shouldRetitle =
        msg.role === "user" &&
        (t.title === "New agent session" || t.messages.length <= 1);
      return {
        ...t,
        title: shouldRetitle ? msg.content.slice(0, 54) : t.title,
        updatedAt: nowTimeLabel().slice(0, 5),
        messages: [...t.messages, msg],
      };
    })
  );
}

export function updateMessage(
  threadId: string,
  messageId: string,
  updater: (m: ChatMessage) => ChatMessage
): void {
  threads.update((prev) =>
    prev.map((t) => {
      if (t.id !== threadId) return t;
      return {
        ...t,
        messages: t.messages.map((m) => (m.id === messageId ? updater(m) : m)),
      };
    })
  );
}

export function setThreadStatus(threadId: string, status: Thread["status"]): void {
  threads.update((prev) =>
    prev.map((t) => (t.id === threadId ? { ...t, status } : t))
  );
}

export function seedStressMessages(count = 200): void {
  const target = activeThread();
  if (!target) return;
  const generated: ChatMessage[] = [];
  for (let i = 0; i < count; i++) {
    const isUser = i % 3 === 0;
    const withCode = !isUser && i % 4 === 1;
    const withDiff = !isUser && i % 6 === 2;
    generated.push({
      id: `stress-${crypto.randomUUID().slice(0, 8)}`,
      role: isUser ? "user" : "assistant",
      author: isUser ? "You" : "Stress Agent",
      timestamp: nowTimeLabel(),
      content: isUser
        ? `[Stress #${i + 1}] Verify variable-height virtualized <List> row measurement and scroll anchoring.`
        : `[Stress #${i + 1}] **Measured row** with *italic* emphasis and \`inline_token_${i}\`. Variable-height rows keep scroll anchor stability during 60 Hz streaming.`,
      codeBlock: withCode
        ? {
            language: "cpp",
            code: `// Row ${i + 1}\nauto batch = core.commit();\nassert(batch.ops.size() < 32);`,
          }
        : undefined,
      diff: withDiff
        ? {
            path: `libs/core/src/row_${i + 1}.cpp`,
            additions: 3,
            deletions: 1,
            lines: [
              `-  return old_height(${i});`,
              `+  return measured_height(${i}, viewport_width);`,
            ],
          }
        : undefined,
    });
  }
  threads.update((prev) =>
    prev.map((t) =>
      t.id === target.id
        ? { ...t, messages: [...t.messages, ...generated], updatedAt: nowTimeLabel().slice(0, 5) }
        : t
    )
  );
  stickToBottom.set(true);
  pushLog("sim", `Seeded ${count} variable-height messages into ${target.id}`);
  showToast(`Seeded ${count} messages (total: ${target.messages.length + count})`);
}
