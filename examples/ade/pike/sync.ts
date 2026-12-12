import { notify } from "cppsh/desktop";
import {
  MODEL_OPTIONS,
  normalizePath,
  nowTimeLabel,
  pikeDaemonStatus,
  pushLog,
  requestGitDiffRefresh,
  invalidateWorkspaceFiles,
  updateThread,
  workspacePath,
} from "../store";
import type { ChatMessage, Thread, ThreadStatus, ToolCallItem } from "../types";
import type { PikeInteractionWire, PikeRecoveryWire } from "./protocol";
import type { ReadModelState } from "./reducer";

const notifiedInteractions = new Set<string>();
const MAX_NOTIFIED_INTERACTIONS = 512;

export function isRecoveryActive(rec?: PikeRecoveryWire | null): boolean {
  const phase = rec?.phase;
  return Boolean(phase && phase !== "idle" && phase !== "done" && phase !== "exhausted");
}

export function recoveryStatusLabel(rec?: PikeRecoveryWire | null): string {
  if (!rec || !isRecoveryActive(rec)) return "";
  const attempt = rec.retry_attempt ?? 1;
  const budget = rec.retry_budget !== undefined ? `/${rec.retry_budget}` : "";
  if (rec.phase === "countdown" || rec.phase === "scheduled") {
    const ms = Math.max(0, rec.retry_remaining_ms ?? rec.retry_delay_ms ?? 0);
    return `Retrying in ${Math.ceil(ms / 1000)}s (attempt ${attempt}${budget})`;
  }
  return `Retrying request… (attempt ${attempt}${budget})`;
}

function fmtTimestamp(ts?: string): string {
  if (!ts) return nowTimeLabel();
  const d = new Date(ts);
  if (Number.isNaN(d.getTime())) return nowTimeLabel();
  return d.toTimeString().slice(0, 8);
}

function parseDetails(detailsJson?: string): Record<string, unknown> {
  if (!detailsJson) return {};
  try {
    const v = JSON.parse(detailsJson) as unknown;
    return v && typeof v === "object" ? (v as Record<string, unknown>) : {};
  } catch {
    return {};
  }
}

function shortArgs(argsJson: string): string {
  try {
    const obj = JSON.parse(argsJson) as Record<string, unknown>;
    if (typeof obj.command === "string") return obj.command;
    if (typeof obj.path === "string") return obj.path;
    if (typeof obj.pattern === "string") return obj.pattern;
    return argsJson;
  } catch {
    return argsJson;
  }
}

function extractAssistant(rec: ReadModelState["records"][number]): {
  text: string;
  reasoning: string;
  toolCalls: ToolCallItem[];
} {
  let text = rec.text ?? "";
  let reasoning = rec.reasoning ?? "";
  if (!text && Array.isArray(rec.blocks)) {
    text = rec.blocks
      .filter((b) => b.type === "text" && typeof b.text === "string")
      .map((b) => String(b.text))
      .join("");
  }
  if (!reasoning && Array.isArray(rec.blocks)) {
    reasoning = rec.blocks
      .filter((b) => b.type === "thinking" && typeof b.thinking === "string")
      .map((b) => String(b.thinking))
      .join("\n");
  }
  const toolCalls: ToolCallItem[] = (rec.tool_calls ?? []).map((tc) => ({
    id: tc.id,
    name: tc.name,
    args: shortArgs(tc.arguments),
    status: "running",
    durationMs: 0,
    output: "",
  }));
  return { text, reasoning, toolCalls };
}

export function projectReadModelToMessages(state: ReadModelState): ChatMessage[] {
  const out: ChatMessage[] = [];
  const toolIndex = new Map<string, { msg: ChatMessage; tool: ToolCallItem }>();

  for (const rec of state.records) {
    const id = rec.id ?? `rec-${out.length}`;
    if (rec.type === "user") {
      out.push({
        id,
        role: "user",
        author: "You",
        timestamp: fmtTimestamp(rec.timestamp),
        content: rec.text ?? "",
        turnId: rec.turn_id,
        kind: "text",
      });
    } else if (rec.type === "assistant") {
      const { text, reasoning, toolCalls } = extractAssistant(rec);
      const msg: ChatMessage = {
        id,
        role: "assistant",
        author: rec.model || state.model || "Pike",
        timestamp: fmtTimestamp(rec.timestamp),
        content: text,
        turnId: rec.turn_id,
        reasoning,
        toolCalls,
        aborted: rec.stop_reason === "aborted",
        kind: "text",
      };
      out.push(msg);
      for (const tc of toolCalls) toolIndex.set(tc.id, { msg, tool: tc });
    } else if (rec.type === "tool_result") {
      const details = parseDetails(rec.details_json);
      const wallMs = typeof details.wall_time_ms === "number" ? details.wall_time_ms : 0;
      const exitCode = typeof details.exit_code === "number" ? details.exit_code : undefined;
      const existing = rec.tool_call_id ? toolIndex.get(rec.tool_call_id) : undefined;
      const status: ToolCallItem["status"] =
        rec.success && exitCode !== undefined && exitCode !== 0 ? "error" : rec.success ? "done" : "error";
      if (existing) {
        existing.tool.status = status;
        existing.tool.output = rec.content ?? "";
        existing.tool.durationMs = wallMs;
      } else {
        out.push({
          id,
          role: "assistant",
          author: rec.tool_name || "Tool",
          timestamp: fmtTimestamp(rec.timestamp),
          content: "",
          toolCalls: [
            {
              id: rec.tool_call_id ?? id,
              name: rec.tool_name ?? "tool",
              args: shortArgs(rec.arguments_json ?? "{}"),
              status,
              durationMs: wallMs,
              output: rec.content ?? "",
            },
          ],
        });
      }
    } else if (rec.type === "compaction") {
      out.push({
        id,
        role: "system",
        author: "Context Compaction",
        timestamp: fmtTimestamp(rec.timestamp),
        content: `Compacted ${rec.compacted_record_count ?? 0} earlier records${rec.tokens_before ? ` (~${rec.tokens_before.toLocaleString()} tokens)` : ""}.`,
        kind: "status",
        statusKind: "compaction",
        statusDetail: rec.summary,
      });
    } else if (rec.type === "user_bash") {
      const recAny = rec as Record<string, unknown>;
      out.push({
        id,
        role: "system",
        author: "Shell",
        timestamp: fmtTimestamp(rec.timestamp),
        content: "",
        kind: "user_bash",
        userBash: {
          command: String(recAny.command ?? rec.text ?? ""),
          stdout: String(recAny.stdout ?? rec.content ?? ""),
          stderr: String(recAny.stderr ?? ""),
          running: false,
          exitCode: typeof recAny.exit_code === "number" ? recAny.exit_code : undefined,
        },
      });
    }
  }

  // Overlay live active tools (stdout/stderr tail + running state) onto committed tool calls.
  const unmatchedActiveTools: ToolCallItem[] = [];
  for (const at of state.activeTools) {
    const existing = toolIndex.get(at.tool_call_id);
    const mapped: ToolCallItem = {
      id: at.tool_call_id,
      name: at.tool_name,
      args: shortArgs(at.arguments_json),
      status: at.awaiting_interaction_id
        ? "awaiting_approval"
        : at.running
          ? "running"
          : "done",
      durationMs: 0,
      output: at.stdout_tail ?? "",
      stderr: at.stderr_tail,
      progress: at.progress_json,
    };
    if (existing) {
      existing.tool.output = mapped.output || existing.tool.output;
      existing.tool.stderr = mapped.stderr;
      existing.tool.progress = mapped.progress;
      existing.tool.status = mapped.status;
    } else {
      unmatchedActiveTools.push(mapped);
    }
  }

  const hasLive =
    state.status === "running" ||
    state.streamingText.length > 0 ||
    state.streamingReasoning.length > 0 ||
    state.streamingToolCalls.length > 0 ||
    unmatchedActiveTools.length > 0;

  if (hasLive) {
    const streamedTools: ToolCallItem[] = state.streamingToolCalls.map((stc) => ({
      id: stc.id || `tc-idx-${stc.index}`,
      name: stc.name || "tool",
      args: shortArgs(stc.arguments_json),
      status: "running",
      durationMs: 0,
      output: "",
    }));
    for (const at of unmatchedActiveTools) {
      if (!streamedTools.some((t) => t.id === at.id)) streamedTools.push(at);
    }
    out.push({
      id: `live-${state.activeTurnId || "turn"}`,
      role: "assistant",
      author: state.model || "Pike",
      timestamp: nowTimeLabel(),
      content: state.streamingText,
      reasoning: state.streamingReasoning,
      reasoningStreaming:
        state.status === "running" &&
        state.streamingReasoning.length > 0 &&
        state.streamingText.length === 0,
      toolCalls: streamedTools,
      streaming: state.status === "running",
      kind: "text",
    });
  }

  if (state.todoList || state.proposedPlan) {
    out.push({
      id: `plan-${state.proposedPlan?.plan_id ?? "todo"}`,
      role: "system",
      author: state.proposedPlan?.streaming ? "Proposed Plan (streaming)" : "Plan & Tasks",
      timestamp: nowTimeLabel(),
      content: "",
      kind: "plan",
      todoList: state.todoList?.items,
      todoExplanation: state.todoList?.explanation,
      proposedPlan: state.proposedPlan
        ? {
            title: state.proposedPlan.title,
            markdown: state.proposedPlan.plan_markdown,
            streaming: state.proposedPlan.streaming,
          }
        : undefined,
    });
  }

  if (isRecoveryActive(state.recovery)) {
    out.push({
      // Stable per-turn ID: countdown patches update this row in place instead of spamming new rows.
      id: `recovery-${state.activeTurnId || state.lastTurnId || "live"}`,
      role: "system",
      author: "Recovery",
      timestamp: nowTimeLabel(),
      content: recoveryStatusLabel(state.recovery),
      kind: "status",
      statusKind: "recovery",
      statusDetail: state.recovery.error_message,
    });
  } else if (state.compaction?.status === "running") {
    out.push({
      id: `compacting-${state.revision}`,
      role: "system",
      author: "Context Compaction",
      timestamp: nowTimeLabel(),
      content: `Compacting context (${state.compaction.trigger ?? state.compaction.reason ?? "manual"})...`,
      kind: "status",
      statusKind: "compaction",
    });
  }

  return out;
}

function deriveThreadStatus(state: ReadModelState): ThreadStatus {
  if (state.pendingInteractions.length > 0) return "waiting_approval";
  if (state.status === "running") return "streaming";
  if (state.status === "closed") return "done";
  if (state.lastOutcome === "error") return "error";
  if (state.records.length > 0) return "done";
  return "idle";
}

function maybeNotifyInteractions(threadTitle: string, interactions: PikeInteractionWire[]): void {
  for (const it of interactions) {
    if (!it.interaction_id || notifiedInteractions.has(it.interaction_id)) continue;
    notifiedInteractions.add(it.interaction_id);
    if (notifiedInteractions.size > MAX_NOTIFIED_INTERACTIONS) {
      const oldest = notifiedInteractions.values().next().value;
      if (oldest !== undefined) notifiedInteractions.delete(oldest);
    }

    const payload = (it.payload ?? {}) as Record<string, unknown>;
    const threadLabel = threadTitle.split("\n")[0].slice(0, 40) || "Pike session";
    let title = "";
    let body = "";

    if (it.kind === "tool_approval") {
      title = `Approval needed: ${String(payload.tool_name ?? "tool")}`;
      body = `${threadLabel} · ${String(payload.command ?? payload.reason ?? "Review tool call")}`.slice(0, 180);
    } else if (it.kind === "structured_question") {
      title = "Agent has a question";
      body = String(
        (payload.questions as Array<{ question?: string }> | undefined)?.[0]?.question ??
          `${threadLabel} · Respond inline in cppsh ADE`
      ).slice(0, 180);
    } else if (it.kind === "mcp_elicitation") {
      const server = String(payload.server_name ?? payload.server ?? payload.server_id ?? "MCP server");
      title = `MCP input requested: ${server}`;
      body = String(payload.message ?? payload.prompt ?? `${threadLabel} · Provide input inline`).slice(0, 180);
    } else if (it.kind === "mcp_auth_refresh") {
      const server = String(payload.server_name ?? payload.server ?? payload.server_id ?? "MCP server");
      title = `MCP authorization needed: ${server}`;
      body = `${threadLabel} · Refresh credentials inline in cppsh ADE`.slice(0, 180);
    } else {
      continue;
    }

    // Passing `id` lets GNotification coalesce any OS-level retries for the same interaction.
    void notify({ id: `ade-interaction-${it.interaction_id}`, title, body, priority: "high" }).catch(() => {});
  }
}

export function syncPikeSessionToStore(threadId: string, state: ReadModelState): void {
  const messages = projectReadModelToMessages(state);
  const occ = state.contextOccupancy;
  const turnCost = state.turnTelemetry?.billed_usage;
  const models = MODEL_OPTIONS();
  const activeModel = models.find((m) => m.id === state.model);
  const nextStatus = deriveThreadStatus(state);
  let didSettleTurn = false;

  updateThread(threadId, (t) => {
    const firstUser = messages.find((m) => m.role === "user")?.content;
    const nextTitle =
      state.sessionName ||
      (t.title === "New agent session" && firstUser ? firstUser.slice(0, 54) : t.title);
    const justStarted = state.status === "running" && t.status !== "streaming";
    const justSettled = t.status === "streaming" && nextStatus !== "streaming";
    if (justSettled) didSettleTurn = true;
    const touched = justStarted || justSettled || t.messages.length !== messages.length;
    return {
      ...t,
      title: nextTitle,
      pikeSessionId: state.sessionId || t.pikeSessionId,
      pikeSessionLocator: state.sessionLocator || t.pikeSessionLocator,
      modelId: state.model || t.modelId,
      cwd: state.cwd || t.cwd,
      projectPath: t.projectPath || (state.cwd ? normalizePath(state.cwd) : undefined),
      activeCursor: state.activeCursor,
      lastTurnId: state.lastTurnId,
      thinkingLevel:
        (state.thinkingLevel as Thread["thinkingLevel"]) ?? t.thinkingLevel ?? "high",
      planMode: state.planMode,
      executionPolicy: state.executionPolicy?.preset ?? t.executionPolicy ?? "approval_required",
      status: nextStatus,
      settled: justStarted || justSettled ? false : t.settled,
      messages,
      queuedPrompts: state.queuedPrompts,
      pendingInteractions: state.pendingInteractions,
      recovery: state.recovery,
      compaction: state.compaction,
      mcpServers: state.mcpServers,
      lastOutcome: state.lastOutcome,
      lastError: state.lastErrorMessage,
      canResume:
        state.status === "idle" &&
        (state.lastOutcome === "aborted" ||
          state.lastOutcome === "error" ||
          state.interruptRequested),
      hydratedFullHistory: !state.hasDeferredPrefix && state.historyProjection === "full",
      telemetry: occ
        ? {
            usedTokens: occ.used_tokens,
            maxTokens: occ.max_tokens ?? activeModel?.contextWindow,
            autoCompactThreshold: occ.auto_compact_threshold,
            inputTokens: occ.input_tokens,
            outputTokens: occ.output_tokens,
            cacheReadTokens: occ.cache_read_tokens,
            cacheWriteTokens: occ.cache_write_tokens,
            reasoningTokens: occ.reasoning_tokens,
            turnCostUsd: turnCost?.total_cost_usd ?? 0,
            totalCostUsd: state.totalCostUsd,
            hasKnownCost: turnCost?.has_known_cost ?? state.totalCostUsd > 0,
          }
        : t.telemetry
          ? { ...t.telemetry, totalCostUsd: state.totalCostUsd }
          : undefined,
      ...(touched
        ? { updatedAt: nowTimeLabel().slice(0, 5), updatedAtMs: Date.now() }
        : {}),
    };
  });

  if (didSettleTurn) {
    if (state.cwd) invalidateWorkspaceFiles(state.cwd);
    requestGitDiffRefresh();
  }

  maybeNotifyInteractions(firstLine(messages) || "Pike session", state.pendingInteractions);
}

function firstLine(messages: ChatMessage[]): string {
  const u = messages.find((m) => m.role === "user");
  return u ? u.content.split("\n")[0] : "";
}

function basename(p: string): string {
  const trimmed = p.replace(/\/+$/, "");
  const idx = trimmed.lastIndexOf("/");
  return idx >= 0 ? trimmed.slice(idx + 1) : trimmed;
}

export function currentWorkspaceCwd(): string {
  const wp = workspacePath();
  // Default prefs use /workspace/cppsh placeholder; fall back to the native host's cwd.
  if (!wp || wp === "/workspace/cppsh") {
    const hostCwd = pikeDaemonStatus()?.hostCwd;
    if (hostCwd) return hostCwd;
  }
  return wp;
}

export function logPike(message: string): void {
  pushLog("pike", message);
}
