import { colorScheme, computed, signal, Storage } from "cppsh";
import { loadFsHost } from "./hostModules";
import type { PikeDaemonStatus, PikeProbeResult, PikeWorkspaceSessionSummary } from "./pike/client";
import { DARK_THEME, LIGHT_THEME } from "./theme";
import type {
  ChatMessage,
  CompletionItem,
  FilePreviewState,
  GitDiffMode,
  MessageAttachment,
  ModelOption,
  ProjectEntry,
  RightPanelTab,
  Thread,
  ThreadLifecycleSection,
  TransportLogEntry,
  TransportMode,
  WorktreeCleanupRequest,
} from "./types";

const STORAGE_KEY_THREADS = "cppsh.ade.threads.v1";
const STORAGE_KEY_PREFS = "cppsh.ade.prefs.v1";
const STORAGE_KEY_PROJECTS = "cppsh.ade.projects.v1";
const STORAGE_KEY_WINDOW = "cppsh.ade.window.v1";
const STORAGE_KEY_DRAFTS = "cppsh.ade.drafts.v1";
const STORAGE_KEY_STASH = "cppsh.ade.stash.v1";

export interface StashedDraft {
  id: string;
  text: string;
  createdAt: string;
  threadTitle?: string;
}

function loadDraftsMap(): Record<string, string> {
  try {
    const raw = Storage.get(STORAGE_KEY_DRAFTS);
    if (raw) {
      const parsed = JSON.parse(raw) as Record<string, unknown>;
      if (parsed && typeof parsed === "object") {
        const out: Record<string, string> = {};
        for (const [k, v] of Object.entries(parsed)) {
          if (typeof v === "string" && v.length > 0) out[k] = v;
        }
        return out;
      }
    }
  } catch {
    // Ignore corrupt drafts storage
  }
  return {};
}

function loadStashedDrafts(): StashedDraft[] {
  try {
    const raw = Storage.get(STORAGE_KEY_STASH);
    if (raw) {
      const parsed = JSON.parse(raw) as StashedDraft[];
      if (Array.isArray(parsed)) {
        return parsed.filter((d) => d && typeof d.id === "string" && typeof d.text === "string");
      }
    }
  } catch {
    // Ignore corrupt stash storage
  }
  return [];
}

const DEFAULT_MODEL_OPTIONS: ModelOption[] = [
  { id: "claude-sonnet-4", label: "Claude Sonnet", provider: "claude", reasoning: "balanced" },
  { id: "codex-5.3", label: "Codex 5.3", provider: "codex", reasoning: "deep" },
  { id: "gemini-4-neon", label: "Gemini Neon", provider: "gemini", reasoning: "fast" },
];

export const MODEL_OPTIONS = signal<ModelOption[]>(DEFAULT_MODEL_OPTIONS);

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

export const SKILLS = signal<CompletionItem[]>([
  {
    id: "skill-code-review",
    trigger: "$",
    label: "$code-review",
    description: "Standards + Spec two-axis code review",
    insertText: "$code-review ",
  },
  {
    id: "skill-tdd",
    trigger: "$",
    label: "$tdd",
    description: "Test-driven development workflow",
    insertText: "$tdd ",
  },
]);

export const SLASH_COMMANDS = signal<CompletionItem[]>([
  {
    id: "review",
    trigger: "/",
    label: "/review",
    description: "Run Standards + Spec two-axis review",
    insertText: "/review ",
  },
  {
    id: "bench",
    trigger: "/",
    label: "/bench",
    description: "Compare cppsh-bench against docs/benchmarks.md",
    insertText: "/bench ",
  },
  {
    id: "diff",
    trigger: "/",
    label: "/diff",
    description: "Summarize staged & unstaged workspace diffs",
    insertText: "/diff ",
  },
  {
    id: "seed200",
    trigger: "/",
    label: "/seed200",
    description: "Append 200 variable-height messages to test <List>",
    insertText: "/seed200 ",
  },
]);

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

export interface WindowGeometry {
  width: number;
  height: number;
  maximized: boolean;
  fullscreen: boolean;
}

function clampDim(value: unknown, min: number, fallback: number): number {
  if (typeof value !== "number" || !Number.isFinite(value)) return fallback;
  return Math.max(min, Math.min(16384, Math.round(value)));
}

function loadWindowGeometry(): WindowGeometry {
  const fallback: WindowGeometry = { width: 1260, height: 800, maximized: false, fullscreen: false };
  try {
    const raw = Storage.get(STORAGE_KEY_WINDOW);
    if (!raw) return fallback;
    const parsed = JSON.parse(raw) as Partial<WindowGeometry>;
    return {
      width: clampDim(parsed.width, 640, fallback.width),
      height: clampDim(parsed.height, 480, fallback.height),
      maximized: parsed.maximized === true,
      fullscreen: parsed.fullscreen === true,
    };
  } catch {
    return fallback;
  }
}

/** Read once at startup so `<Window>` initial geometry props stay stable during live resizes. */
export const initialWindowGeometry: WindowGeometry = loadWindowGeometry();

let windowSaveTimer: ReturnType<typeof setTimeout> | null = null;
let pendingWindowGeometry: WindowGeometry | null = null;

function flushWindowGeometry(): void {
  if (windowSaveTimer !== null) {
    clearTimeout(windowSaveTimer);
    windowSaveTimer = null;
  }
  if (!pendingWindowGeometry) return;
  try {
    Storage.set(STORAGE_KEY_WINDOW, JSON.stringify(pendingWindowGeometry));
  } catch {
    // Ignore storage write errors
  }
  pendingWindowGeometry = null;
}

/**
 * Debounced window geometry persistence (150 ms native debounce + 250 ms storage coalescing).
 * GTK reports unmaximized default dimensions even while maximized, so restore size is preserved.
 */
export function persistWindowBounds(bounds: {
  width: number;
  height: number;
  maximized: boolean;
  fullscreen: boolean;
}): void {
  if (!Number.isFinite(bounds.width) || !Number.isFinite(bounds.height)) return;
  if (bounds.width < 320 || bounds.height < 240) return;
  windowMaximized.set(bounds.maximized);
  pendingWindowGeometry = {
    width: clampDim(bounds.width, 640, initialWindowGeometry.width),
    height: clampDim(bounds.height, 480, initialWindowGeometry.height),
    maximized: bounds.maximized,
    fullscreen: bounds.fullscreen,
  };
  if (windowSaveTimer !== null) clearTimeout(windowSaveTimer);
  windowSaveTimer = setTimeout(flushWindowGeometry, 250);
}

interface StoredPrefs {
  themeOverride: "auto" | "dark" | "light";
  sidebarWidth: number;
  sidebarOpen?: boolean;
  inspectorWidth: number;
  inspectorOpen: boolean;
  terminalOpen?: boolean;
  terminalHeight?: number;
  workspacePath: string;
  rightPanelTab?: RightPanelTab;
  gitDiffMode?: GitDiffMode;
  gitBaseBranch?: string;
}

function loadProjects(): ProjectEntry[] {
  try {
    const raw = Storage.get(STORAGE_KEY_PROJECTS);
    if (raw) {
      const parsed = JSON.parse(raw) as ProjectEntry[];
      if (Array.isArray(parsed)) {
        return parsed.filter((p) => p && typeof p.path === "string" && p.path.length > 0);
      }
    }
  } catch {
    // Ignore corrupt project storage
  }
  return [];
}

export function basenameOf(path: string): string {
  const trimmed = path.replace(/\/+$/, "");
  const idx = trimmed.lastIndexOf("/");
  return idx >= 0 ? trimmed.slice(idx + 1) : trimmed || path;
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
        sidebarOpen: typeof parsed.sidebarOpen === "boolean" ? parsed.sidebarOpen : true,
        inspectorWidth:
          typeof parsed.inspectorWidth === "number"
            ? Math.max(240, Math.min(440, parsed.inspectorWidth))
            : 300,
        inspectorOpen: typeof parsed.inspectorOpen === "boolean" ? parsed.inspectorOpen : true,
        terminalOpen: typeof parsed.terminalOpen === "boolean" ? parsed.terminalOpen : false,
        terminalHeight:
          typeof parsed.terminalHeight === "number"
            ? Math.max(140, Math.min(520, parsed.terminalHeight))
            : 240,
        workspacePath:
          typeof parsed.workspacePath === "string" && parsed.workspacePath.length > 0
            ? parsed.workspacePath
            : "",
        rightPanelTab:
          parsed.rightPanelTab === "preview" || parsed.rightPanelTab === "details"
            ? parsed.rightPanelTab
            : "diff",
        gitDiffMode: parsed.gitDiffMode === "branch" ? "branch" : "uncommitted",
        gitBaseBranch: typeof parsed.gitBaseBranch === "string" ? parsed.gitBaseBranch : "",
      };
    }
  } catch {
    // Ignore corrupt storage entries
  }
  return {
    themeOverride: "dark",
    sidebarWidth: 256,
    sidebarOpen: true,
    inspectorWidth: 300,
    inspectorOpen: true,
    terminalOpen: false,
    terminalHeight: 240,
    workspacePath: "",
    rightPanelTab: "diff",
    gitDiffMode: "uncommitted",
    gitBaseBranch: "",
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
export const sidebarOpen = signal<boolean>(initialPrefs.sidebarOpen ?? true);
export const inspectorWidth = signal<number>(initialPrefs.inspectorWidth);
export const inspectorOpen = signal<boolean>(initialPrefs.inspectorOpen);
export const terminalOpen = signal<boolean>(initialPrefs.terminalOpen ?? false);
export const terminalHeight = signal<number>(initialPrefs.terminalHeight ?? 240);
export const workspacePath = signal<string>(initialPrefs.workspacePath);
export const projects = signal<ProjectEntry[]>(loadProjects());

// Right panel (Git Diff / File Preview / Details) state.
export const rightPanelTab = signal<RightPanelTab>(initialPrefs.rightPanelTab ?? "diff");
export const gitDiffMode = signal<GitDiffMode>(initialPrefs.gitDiffMode ?? "uncommitted");
export const gitBaseBranch = signal<string>(initialPrefs.gitBaseBranch ?? "");
export const gitDiffRefreshNonce = signal<number>(0);
export const filePreview = signal<FilePreviewState | null>(null);
export const pendingWorktreeCleanup = signal<WorktreeCleanupRequest | null>(null);

// Per-workspace cached file lists for @file completion (invalidated on turn finish).
export const workspaceFilesCache = signal<Record<string, string[]>>({});
export const workspaceFilesLoading = signal<Record<string, boolean>>({});

export const transportMode = signal<TransportMode>("simulator");
export const serverBaseUrl = signal<string>("http://127.0.0.1:4319");
export const wsConnected = signal<boolean>(false);

// Pike host availability & live daemon/probe/workspace session state.
export const pikeAvailable = signal<boolean>(false);
export const pikeInitializing = signal<boolean>(false);
export const pikeDaemonStatus = signal<PikeDaemonStatus | null>(null);
export const pikeProbe = signal<PikeProbeResult | null>(null);
export const pikeWorkspaceSessions = signal<PikeWorkspaceSessionSummary[]>([]);
export const pikeError = signal<string>("");
export const transportLogs = signal<TransportLogEntry[]>([
  {
    id: crypto.randomUUID(),
    time: nowTimeLabel(),
    channel: "sim",
    summary: "ADE workbench ready (Simulator mode). Start server.ts for Live WS+SSE.",
  },
]);

const draftsByThread: Record<string, string> = loadDraftsMap();
const attachmentsByThread: Record<string, MessageAttachment[]> = {};
let draftSaveTimer: ReturnType<typeof setTimeout> | null = null;

function schedulePersistDrafts(): void {
  if (draftSaveTimer !== null) clearTimeout(draftSaveTimer);
  draftSaveTimer = setTimeout(() => {
    draftSaveTimer = null;
    try {
      Storage.set(STORAGE_KEY_DRAFTS, JSON.stringify(draftsByThread));
    } catch {
      // Ignore storage write errors
    }
  }, 250);
}

export const composerText = signal<string>(
  initialThreads[0]?.id ? (draftsByThread[initialThreads[0].id] ?? "") : ""
);
export const pendingAttachments = signal<MessageAttachment[]>([]);
export const stashedDrafts = signal<StashedDraft[]>(loadStashedDrafts());

function persistStashedDrafts(): void {
  try {
    Storage.set(STORAGE_KEY_STASH, JSON.stringify(stashedDrafts()));
  } catch {
    // Ignore storage write errors
  }
}

export function stashCurrentDraft(): boolean {
  const text = composerText().trim();
  if (!text) return false;
  const entry: StashedDraft = {
    id: crypto.randomUUID(),
    text: composerText(),
    createdAt: nowTimeLabel(),
    threadTitle: activeThread()?.title,
  };
  stashedDrafts.update((prev) => [entry, ...prev].slice(0, 20));
  persistStashedDrafts();
  composerText.set("");
  const tid = activeThreadId();
  if (tid) {
    delete draftsByThread[tid];
    schedulePersistDrafts();
  }
  showToast("Draft stashed");
  return true;
}

export function restoreStashedDraft(id: string): void {
  const target = stashedDrafts().find((d) => d.id === id);
  if (!target) return;
  const current = composerText().trim();
  stashedDrafts.update((prev) => {
    const rest = prev.filter((d) => d.id !== id);
    if (!current) return rest;
    return [
      {
        id: crypto.randomUUID(),
        text: composerText(),
        createdAt: nowTimeLabel(),
        threadTitle: activeThread()?.title,
      },
      ...rest,
    ].slice(0, 20);
  });
  persistStashedDrafts();
  composerText.set(target.text);
  const tid = activeThreadId();
  if (tid) {
    draftsByThread[tid] = target.text;
    schedulePersistDrafts();
  }
}

export function deleteStashedDraft(id: string): void {
  stashedDrafts.update((prev) => prev.filter((d) => d.id !== id));
  persistStashedDrafts();
}

let trackedDraftThreadId = initialThreads[0]?.id ?? "";

/** Syncs composer draft text & attachments whenever the active thread switches. */
export function syncThreadDraft(nextThreadId: string): void {
  if (nextThreadId === trackedDraftThreadId) return;
  if (trackedDraftThreadId) {
    const curText = composerText();
    if (curText.length > 0) draftsByThread[trackedDraftThreadId] = curText;
    else delete draftsByThread[trackedDraftThreadId];
    const curAtts = pendingAttachments();
    if (curAtts.length > 0) attachmentsByThread[trackedDraftThreadId] = curAtts;
    else delete attachmentsByThread[trackedDraftThreadId];
    schedulePersistDrafts();
  }
  trackedDraftThreadId = nextThreadId;
  clearThreadUnread(nextThreadId);
  composerText.set(nextThreadId ? (draftsByThread[nextThreadId] ?? "") : "");
  pendingAttachments.set(nextThreadId ? (attachmentsByThread[nextThreadId] ?? []) : []);
}

export function recordActiveDraftText(text: string): void {
  const tid = trackedDraftThreadId || activeThreadId();
  if (!tid) return;
  if (text.length > 0) draftsByThread[tid] = text;
  else delete draftsByThread[tid];
  schedulePersistDrafts();
}

export const stickToBottom = signal<boolean>(true);
export const paletteOpen = signal<boolean>(false);
export const shortcutsHelpOpen = signal<boolean>(false);
export const composerFocused = signal<boolean>(false);
export const composerFocusNonce = signal<number>(0);
export const unreadThreadIds = signal<ReadonlySet<string>>(new Set());
export const windowMaximized = signal<boolean>(initialWindowGeometry.maximized);

export function markThreadUnread(threadId: string): void {
  if (!threadId || threadId === activeThreadId()) return;
  unreadThreadIds.update((prev) => {
    if (prev.has(threadId)) return prev;
    const next = new Set(prev);
    next.add(threadId);
    return next;
  });
}

export function clearThreadUnread(threadId: string): void {
  if (!threadId) return;
  unreadThreadIds.update((prev) => {
    if (!prev.has(threadId)) return prev;
    const next = new Set(prev);
    next.delete(threadId);
    return next;
  });
}

/** Injects a `@path:line` + code snippet review citation into the Composer and focuses it. */
export function insertCodeReviewReference(
  filePath: string,
  lineNumber: number | undefined,
  snippet: string
): void {
  const loc = lineNumber !== undefined ? `@${filePath}:${lineNumber}` : `@${filePath}`;
  const trimmed = snippet.trim();
  const block = trimmed.length > 0 ? `Regarding ${loc}:\n> ${trimmed}\n\n` : `Regarding ${loc}: `;
  composerText.update((prev) => {
    const next = prev.trim().length > 0 ? `${prev.trimEnd()}\n\n${block}` : block;
    recordActiveDraftText(next);
    return next;
  });
  composerFocusNonce.update((n) => n + 1);
  showToast(`Cited ${loc} in Composer`);
}

export function stepActiveThread(delta: -1 | 1): void {
  const list = threads();
  if (list.length <= 1) return;
  const curIdx = list.findIndex((t) => t.id === activeThreadId());
  const nextIdx =
    curIdx < 0 ? 0 : (curIdx + delta + list.length) % list.length;
  const target = list[nextIdx];
  if (!target) return;
  activeThreadId.set(target.id);
  if (target.projectPath) selectProject(target.projectPath);
}

export function jumpToThreadIndex(index: number): void {
  const target = threads()[index];
  if (!target) return;
  activeThreadId.set(target.id);
  if (target.projectPath) selectProject(target.projectPath);
}

// Pike daemon disconnect / reconnect UX state.
export type DaemonConnectionState = "connected" | "disconnected" | "reconnecting";
export const daemonConnectionState = signal<DaemonConnectionState>("connected");
export const daemonDisconnectReason = signal<string>("");
export const statusToast = signal<string>("");

// Live working timer (ticks once per second ONLY while at least one thread is streaming)
const streamingStartedAt = signal<Record<string, number>>({});
const workingNowTick = signal<number>(Date.now());
let workingTimerHandle: ReturnType<typeof setInterval> | null = null;

function syncWorkingTimer(): void {
  const hasActive = Object.keys(streamingStartedAt()).length > 0;
  if (hasActive && workingTimerHandle === null) {
    workingNowTick.set(Date.now());
    workingTimerHandle = setInterval(() => {
      workingNowTick.set(Date.now());
    }, 1000);
  } else if (!hasActive && workingTimerHandle !== null) {
    clearInterval(workingTimerHandle);
    workingTimerHandle = null;
  }
}

export function formatElapsedCompact(totalSeconds: number): string {
  const secs = Math.max(0, Math.floor(totalSeconds));
  if (secs < 60) return `${secs}s`;
  const mins = Math.floor(secs / 60);
  const rem = secs % 60;
  if (mins < 60) return `${mins}m ${String(rem).padStart(2, "0")}s`;
  const hrs = Math.floor(mins / 60);
  return `${hrs}h ${String(mins % 60).padStart(2, "0")}m`;
}

export function activeStreamingElapsed(): string {
  const tid = activeThreadId();
  const started = streamingStartedAt()[tid];
  if (!started) return "";
  const secs = Math.max(0, Math.floor((workingNowTick() - started) / 1000));
  return formatElapsedCompact(secs);
}
export const simulatorStreaming = signal<boolean>(false);
export const isStreaming = computed<boolean>(() => {
  if (transportMode() === "pike") {
    const st = activeThread()?.status;
    return st === "streaming" || st === "waiting_approval";
  }
  return simulatorStreaming();
});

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

export function getThreadSection(t: Thread): ThreadLifecycleSection {
  if (t.pinned) return "Pinned";
  if (t.settled) return "Settled";
  if (t.status === "streaming") return "Working";
  return "Active";
}

export function sortThreadsByRecency(list: readonly Thread[]): Thread[] {
  return [...list].sort((a, b) => (b.updatedAtMs ?? 0) - (a.updatedAtMs ?? 0));
}

export function groupThreadsByLifecycle(list: readonly Thread[]): Array<{
  section: ThreadLifecycleSection;
  items: Thread[];
}> {
  const buckets: Record<ThreadLifecycleSection, Thread[]> = {
    Pinned: [],
    Active: [],
    Working: [],
    Settled: [],
  };
  for (const t of list) buckets[getThreadSection(t)].push(t);
  return (["Pinned", "Active", "Working", "Settled"] as const)
    .map((section) => ({ section, items: sortThreadsByRecency(buckets[section]) }))
    .filter((g) => g.items.length > 0);
}

export function threadsForProject(projectPath: string | undefined): Thread[] {
  const norm = projectPath ? normalizePath(projectPath) : "";
  return threads().filter((t) => {
    const tp = t.projectPath || t.cwd ? normalizePath(t.projectPath || t.cwd || "") : "";
    if (tp) return tp === norm;
    if (!norm) return true;
    // Legacy threads without projectPath/cwd belong to the active workspace.
    return normalizePath(initialPrefs.workspacePath) === norm && !t.checkoutKind;
  });
}

export function normalizePath(p: string): string {
  return p.replace(/\/+$/, "") || "/";
}

export function threadWorkspaceCwd(t: Thread | undefined): string {
  if (t?.worktreePath) return t.worktreePath;
  if (t?.cwd) return t.cwd;
  if (t?.projectPath) return t.projectPath;
  const wp = workspacePath();
  if (wp) return wp;
  return pikeDaemonStatus()?.hostCwd ?? "";
}

export const sortedThreads = computed<Thread[]>(() => {
  return sortThreadsByRecency(threads());
});

export function persistPrefs(): void {
  try {
    const prefs: StoredPrefs = {
      themeOverride: themeOverride(),
      sidebarWidth: Math.round(sidebarWidth()),
      sidebarOpen: sidebarOpen(),
      inspectorWidth: Math.round(inspectorWidth()),
      inspectorOpen: inspectorOpen(),
      terminalOpen: terminalOpen(),
      terminalHeight: Math.round(terminalHeight()),
      workspacePath: workspacePath(),
      rightPanelTab: rightPanelTab(),
      gitDiffMode: gitDiffMode(),
      gitBaseBranch: gitBaseBranch(),
    };
    Storage.set(STORAGE_KEY_PREFS, JSON.stringify(prefs));
  } catch {
    // Ignore storage write errors
  }
}

export function persistProjects(): void {
  try {
    Storage.set(STORAGE_KEY_PROJECTS, JSON.stringify(projects()));
  } catch {
    // Ignore storage write errors
  }
}

export function addProject(rawPath: string): ProjectEntry {
  const path = normalizePath(rawPath);
  const existing = projects().find((p) => normalizePath(p.path) === path);
  if (existing) {
    workspacePath.set(existing.path);
    persistPrefs();
    return existing;
  }
  const entry: ProjectEntry = {
    path,
    name: basenameOf(path),
    addedAt: Date.now(),
    collapsed: false,
  };
  projects.update((prev) => [...prev, entry]);
  workspacePath.set(path);
  persistProjects();
  persistPrefs();
  return entry;
}

export function removeProject(path: string): void {
  const norm = normalizePath(path);
  projects.update((prev) => prev.filter((p) => normalizePath(p.path) !== norm));
  persistProjects();
  if (normalizePath(workspacePath()) === norm) {
    const next = projects()[0]?.path ?? "";
    workspacePath.set(next);
    persistPrefs();
  }
  showToast(`Removed project ${basenameOf(norm)}`);
}

export function toggleProjectCollapsed(path: string): void {
  const norm = normalizePath(path);
  projects.update((prev) =>
    prev.map((p) => (normalizePath(p.path) === norm ? { ...p, collapsed: !p.collapsed } : p))
  );
  persistProjects();
}

export function selectProject(path: string): void {
  workspacePath.set(path);
  persistPrefs();
}

export function requestGitDiffRefresh(): void {
  gitDiffRefreshNonce.update((n) => n + 1);
}

export function invalidateWorkspaceFiles(cwd?: string): void {
  if (!cwd) {
    workspaceFilesCache.set({});
    return;
  }
  const norm = normalizePath(cwd);
  workspaceFilesCache.update((prev) => {
    if (!(norm in prev)) return prev;
    const next = { ...prev };
    delete next[norm];
    return next;
  });
}

export function openRightPanel(tab: RightPanelTab): void {
  rightPanelTab.set(tab);
  if (!inspectorOpen()) inspectorOpen.set(true);
  persistPrefs();
}

export async function openFilePreview(
  root: string,
  path: string,
  line?: number
): Promise<void> {
  openRightPanel("preview");
  const absPath = path.startsWith("/") ? path : `${normalizePath(root)}/${path}`;
  filePreview.set({
    root,
    path,
    absPath,
    line,
    content: "",
    sizeBytes: 0,
    truncated: false,
    loading: true,
  });
  const fsHost = await loadFsHost();
  if (!fsHost) {
    filePreview.set({
      root,
      path,
      absPath,
      line,
      content: "",
      sizeBytes: 0,
      truncated: false,
      loading: false,
      error: "host/fs is unavailable in this runtime (launch via cppsh-ade).",
    });
    return;
  }
  try {
    const res = await fsHost.readFileText({ root, path, maxBytes: 1024 * 1024 });
    const current = filePreview();
    if (current?.absPath !== absPath) return;
    filePreview.set({
      root,
      path,
      absPath,
      line,
      content: res.content,
      sizeBytes: res.sizeBytes,
      truncated: res.truncated,
      loading: false,
    });
  } catch (err) {
    const current = filePreview();
    if (current?.absPath !== absPath) return;
    filePreview.set({
      root,
      path,
      absPath,
      line,
      content: "",
      sizeBytes: 0,
      truncated: false,
      loading: false,
      error: err instanceof Error ? err.message : String(err),
    });
  }
}

export function requestWorktreeCleanup(req: WorktreeCleanupRequest): void {
  pendingWorktreeCleanup.set(req);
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

export interface CreateThreadOptions {
  title?: string;
  projectPath?: string;
  checkoutKind?: "shared" | "worktree" | "scratch";
  branch?: string;
  worktreePath?: string;
  baseBranch?: string;
}

export function createNewThread(
  titleOrOpts: string | CreateThreadOptions = "New agent session"
): Thread {
  const opts: CreateThreadOptions =
    typeof titleOrOpts === "string" ? { title: titleOrOpts } : titleOrOpts;
  const title = opts.title ?? "New agent session";
  const id = `thr-${crypto.randomUUID().slice(0, 8)}`;
  const models = MODEL_OPTIONS();
  const activeModel = activeThread()?.modelId;
  const checkoutKind = opts.checkoutKind ?? (opts.worktreePath ? "worktree" : "shared");
  const projectPath =
    checkoutKind === "scratch" ? undefined : (opts.projectPath ?? workspacePath() ?? undefined);
  const branch =
    opts.branch ??
    (checkoutKind === "scratch"
      ? "scratch"
      : transportMode() === "pike"
        ? "shared checkout"
        : `feat/${id.slice(4)}`);
  const thread: Thread = {
    id,
    title,
    branch,
    modelId: activeModel ?? models[0]?.id ?? "mock/mock",
    pinned: false,
    status: "idle",
    updatedAt: nowTimeLabel().slice(0, 5),
    updatedAtMs: Date.now(),
    changedFiles: [],
    projectPath,
    cwd: opts.worktreePath ?? projectPath,
    checkoutKind,
    worktreePath: opts.worktreePath,
    baseBranch: opts.baseBranch,
    settled: false,
    thinkingLevel: activeThread()?.thinkingLevel ?? "high",
    planMode: activeThread()?.planMode ?? false,
    executionPolicy: activeThread()?.executionPolicy ?? "approval_required",
    deliveryMode: activeThread()?.deliveryMode ?? "follow_up",
    messages:
      transportMode() === "pike"
        ? []
        : [
            {
              id: crypto.randomUUID(),
              role: "system",
              author: "System",
              timestamp: nowTimeLabel(),
              content: `Session ${id} initialized (${checkoutKind}${projectPath ? `: ${basenameOf(projectPath)}` : ""}). Type a prompt, @file, /command, or $skill below.`,
            },
          ],
  };
  threads.update((prev) => [thread, ...prev]);
  activeThreadId.set(id);
  persistThreads();
  return thread;
}

const SEED_THREAD_IDS = new Set(["thr-spec1-ade", "thr-ws-sse", "thr-keyboard-ux"]);

/** Removes built-in Simulator demo threads once real Pike transport is live. */
export function clearSeedThreadsIfPike(): void {
  const remaining = threads().filter((t) => !SEED_THREAD_IDS.has(t.id));
  if (remaining.length === threads().length) return;
  threads.set(remaining);
  if (!remaining.some((t) => t.id === activeThreadId())) {
    if (remaining.length > 0) {
      activeThreadId.set(sortThreadsByRecency(remaining)[0].id);
    } else {
      createNewThread();
    }
  }
  persistThreads();
}

export function updateThread(threadId: string, updater: (t: Thread) => Thread): void {
  threads.update((prev) => prev.map((t) => (t.id === threadId ? updater(t) : t)));
}

export function togglePinThread(threadId: string): void {
  threads.update((prev) =>
    prev.map((t) =>
      t.id === threadId ? { ...t, pinned: !t.pinned, settled: false } : t
    )
  );
  persistThreads();
}

function maybeRequestWorktreeCleanup(t: Thread): void {
  if (t.checkoutKind !== "worktree" || !t.worktreePath) return;
  const repoCwd = t.projectPath || workspacePath();
  if (!repoCwd) return;
  requestWorktreeCleanup({
    threadTitle: t.title,
    repoCwd,
    worktreePath: t.worktreePath,
    branch: t.branch,
  });
}

export function toggleSettleThread(threadId: string): void {
  const target = threads().find((t) => t.id === threadId);
  if (!target) return;
  const settling = !target.settled;
  threads.update((prev) =>
    prev.map((t) =>
      t.id === threadId
        ? { ...t, settled: settling, pinned: settling ? false : t.pinned, updatedAtMs: Date.now() }
        : t
    )
  );
  persistThreads();
  if (settling) {
    maybeRequestWorktreeCleanup(target);
    showToast(`Settled "${target.title.slice(0, 40)}"`);
  }
}

export function deleteThread(threadId: string): void {
  const current = threads();
  const target = current.find((t) => t.id === threadId);
  if (!target) return;
  const next = current.filter((t) => t.id !== threadId);
  threads.set(next);
  if (activeThreadId() === threadId) {
    activeThreadId.set(next.length > 0 ? sortThreadsByRecency(next)[0].id : "");
  }
  if (next.length === 0) {
    createNewThread();
  } else {
    persistThreads();
  }
  maybeRequestWorktreeCleanup(target);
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
        updatedAtMs: Date.now(),
        settled: false,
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
  const prevStatus = threads().find((t) => t.id === threadId)?.status;
  if (status === "streaming" && prevStatus !== "streaming") {
    streamingStartedAt.update((m) => ({ ...m, [threadId]: Date.now() }));
    syncWorkingTimer();
  } else if (status !== "streaming" && prevStatus === "streaming") {
    streamingStartedAt.update((m) => {
      if (!(threadId in m)) return m;
      const next = { ...m };
      delete next[threadId];
      return next;
    });
    syncWorkingTimer();
  }
  threads.update((prev) =>
    prev.map((t) =>
      t.id === threadId
        ? {
            ...t,
            status,
            ...(prevStatus === "streaming" && status !== "streaming"
              ? { updatedAtMs: Date.now(), updatedAt: nowTimeLabel().slice(0, 5) }
              : {}),
          }
        : t
    )
  );
  if (prevStatus === "streaming" && status !== "streaming") {
    markThreadUnread(threadId);
    const t = threads().find((x) => x.id === threadId);
    invalidateWorkspaceFiles(t ? threadWorkspaceCwd(t) : undefined);
    requestGitDiffRefresh();
  }
}

export function renameThread(threadId: string, title: string): void {
  const cleaned = title.trim();
  if (!cleaned) return;
  threads.update((prev) =>
    prev.map((t) => (t.id === threadId ? { ...t, title: cleaned } : t))
  );
  persistThreads();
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
