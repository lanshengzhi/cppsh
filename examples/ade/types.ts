import type {
  PikeExecutionPolicyPreset,
  PikeInteractionWire,
  PikeMcpServerSnapshotWire,
  PikeQueuedPromptWire,
  PikeRecoveryWire,
  PikeThinkingLevel,
} from "./pike/protocol";
import type { ReadModelState } from "./pike/reducer";

export type AgentProvider = string;

export type ThreadStatus = "idle" | "streaming" | "done" | "error" | "waiting_approval";

export type TransportMode = "simulator" | "live" | "pike";

export type ThinkingLevel = PikeThinkingLevel;
export type ExecutionPolicyPreset = PikeExecutionPolicyPreset;

export interface ModelOption {
  id: string;
  label: string;
  provider: AgentProvider;
  reasoning: "fast" | "balanced" | "deep";
  reasoningLevels?: ThinkingLevel[];
  contextWindow?: number;
  supportsImages?: boolean;
}

export interface ToolCallItem {
  id: string;
  name: string;
  args: string;
  status: "running" | "done" | "error" | "awaiting_approval";
  durationMs: number;
  output: string;
  stderr?: string;
  progress?: string;
  startedAt?: number;
}

export interface TodoListItem {
  id?: string;
  text: string;
  status: "pending" | "in_progress" | "completed";
}

export interface ProposedPlanView {
  title?: string;
  markdown: string;
  streaming: boolean;
}

export interface UserBashView {
  command: string;
  stdout: string;
  stderr: string;
  running: boolean;
  exitCode?: number;
  signal?: number;
  error?: string;
}

export interface MessageTelemetry {
  usedTokens?: number;
  maxTokens?: number;
  turnCostUsd?: number;
}

export interface DiffHunk {
  path: string;
  additions: number;
  deletions: number;
  lines: string[];
}

export interface MessageAttachment {
  id: string;
  kind: "file" | "image" | "text";
  name: string;
  detail: string;
  base64?: string;
  mimeType?: string;
  textContent?: string;
}

export interface ChatMessage {
  id: string;
  role: "user" | "assistant" | "system" | "tool";
  author: string;
  timestamp: string;
  content: string;
  turnId?: string;
  kind?: "text" | "user_bash" | "status" | "plan";
  reasoning?: string;
  reasoningStreaming?: boolean;
  userBash?: UserBashView;
  statusKind?: "compaction" | "recovery" | "info" | "error";
  statusDetail?: string;
  todoList?: TodoListItem[];
  todoExplanation?: string;
  proposedPlan?: ProposedPlanView;
  telemetry?: MessageTelemetry;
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

export interface ThreadTelemetry {
  usedTokens: number;
  maxTokens?: number;
  autoCompactThreshold?: number;
  inputTokens: number;
  outputTokens: number;
  cacheReadTokens: number;
  cacheWriteTokens: number;
  reasoningTokens?: number;
  turnCostUsd: number;
  totalCostUsd: number;
  hasKnownCost: boolean;
}

export type CheckoutKind = "shared" | "worktree" | "scratch";

export type ThreadLifecycleSection = "Pinned" | "Active" | "Working" | "Settled";

export interface ProjectEntry {
  path: string;
  name: string;
  addedAt: number;
  collapsed?: boolean;
}

export type RightPanelTab = "diff" | "preview" | "details";

export type GitDiffMode = "uncommitted" | "branch";

export interface GitChangedFile {
  path: string;
  status: string;
  additions?: number;
  deletions?: number;
  untracked?: boolean;
}

export interface FilePreviewState {
  root: string;
  path: string;
  absPath: string;
  line?: number;
  content: string;
  sizeBytes: number;
  truncated: boolean;
  loading: boolean;
  error?: string;
}

export interface WorktreeCleanupRequest {
  threadTitle: string;
  repoCwd: string;
  worktreePath: string;
  branch: string;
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
  // Project / checkout / lifecycle metadata
  projectPath?: string;
  cwd?: string;
  checkoutKind?: CheckoutKind;
  worktreePath?: string;
  baseBranch?: string;
  settled?: boolean;
  updatedAtMs?: number;
  activeCursor?: string;
  lastTurnId?: string;
  // Pike session state
  pikeKey?: string;
  pikeSessionId?: string;
  pikeSessionLocator?: string;
  thinkingLevel?: ThinkingLevel;
  planMode?: boolean;
  executionPolicy?: ExecutionPolicyPreset;
  deliveryMode?: "follow_up" | "steer";
  queuedPrompts?: PikeQueuedPromptWire[];
  pendingInteractions?: PikeInteractionWire[];
  recovery?: PikeRecoveryWire;
  compaction?: ReadModelState["compaction"];
  telemetry?: ThreadTelemetry;
  canResume?: boolean;
  mcpServers?: PikeMcpServerSnapshotWire[];
  lastOutcome?: string;
  lastError?: string;
  hydratedFullHistory?: boolean;
}

export interface TransportLogEntry {
  id: string;
  time: string;
  channel: "ws" | "sse" | "sim" | "desktop" | "pike";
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
  trigger: "@" | "/" | "$";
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
