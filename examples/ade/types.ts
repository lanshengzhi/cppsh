export type AgentProvider = "claude" | "codex" | "gemini";

export type ThreadStatus = "idle" | "streaming" | "done" | "error";

export type TransportMode = "simulator" | "live";

export interface ModelOption {
  id: string;
  label: string;
  provider: AgentProvider;
  reasoning: "fast" | "balanced" | "deep";
}

export interface ToolCallItem {
  id: string;
  name: string;
  args: string;
  status: "running" | "done" | "error";
  durationMs: number;
  output: string;
}

export interface DiffHunk {
  path: string;
  additions: number;
  deletions: number;
  lines: string[];
}

export interface MessageAttachment {
  id: string;
  kind: "file" | "image";
  name: string;
  detail: string;
}

export interface ChatMessage {
  id: string;
  role: "user" | "assistant" | "system";
  author: string;
  timestamp: string;
  content: string;
  codeBlock?: {
    language: string;
    code: string;
  };
  diff?: DiffHunk;
  toolCalls?: ToolCallItem[];
  attachments?: MessageAttachment[];
  streaming?: boolean;
  aborted?: boolean;
}

export interface Thread {
  id: string;
  title: string;
  branch: string;
  modelId: string;
  pinned: boolean;
  status: ThreadStatus;
  updatedAt: string;
  messages: ChatMessage[];
  changedFiles: DiffHunk[];
}

export interface TransportLogEntry {
  id: string;
  time: string;
  channel: "ws" | "sse" | "sim" | "desktop";
  summary: string;
}

export interface ContextMenuAction {
  id: string;
  label: string;
  danger?: boolean;
  onSelect: () => void;
}

export interface ContextMenuState {
  x: number;
  y: number;
  title?: string;
  actions: ContextMenuAction[];
}

export interface CompletionItem {
  id: string;
  trigger: "@" | "/";
  label: string;
  description: string;
  insertText: string;
}

export interface CommandPaletteItem {
  id: string;
  title: string;
  subtitle: string;
  shortcut?: string;
  run: () => void;
}
