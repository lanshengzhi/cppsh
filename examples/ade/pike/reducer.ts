import type {
  PikeActiveToolWire,
  PikeContextOccupancyWire,
  PikeConversationRecordWire,
  PikeExecutionPolicySpecWire,
  PikeHistoryProjection,
  PikeInteractionCancelledEventFrame,
  PikeInteractionWire,
  PikeMcpServerSnapshotWire,
  PikeProposedPlanWire,
  PikeQueuedPromptWire,
  PikeReadModelPatchWire,
  PikeReadModelSnapshotWire,
  PikeRecoveryWire,
  PikeStreamingToolCallWire,
  PikeTodoListWire,
  PikeTurnTelemetryWire,
} from "./protocol";

export const MAX_TOOL_TAIL_CHARS = 16 * 1024;

export interface ReadModelState {
  revision: number;
  historyProjection: PikeHistoryProjection;
  sessionId: string;
  sessionTimestamp: string;
  sessionLocator: string;
  sessionDir: string;
  cwd: string;
  sessionName: string;
  provider: string;
  model: string;
  thinkingLevel: string;
  cacheRetention: string;
  promptCacheScope: string;
  steeringMode: string;
  followUpMode: string;
  autoCompactionEnabled: boolean;
  autoRetryEnabled: boolean;
  planMode: boolean;
  persisted: boolean;
  status: "idle" | "running" | "closed";
  activeCursor: string;
  recordCount: number;
  hasDeferredPrefix: boolean;
  hasCommittedGenesis: boolean;
  lineage: string[];
  records: PikeConversationRecordWire[];
  labels: Array<Record<string, unknown>>;
  prompt: string;
  activeTurnId: string;
  lastTurnId: string;
  lastPromptDropped: boolean;
  streamingText: string;
  streamingReasoning: string;
  streamingToolCalls: PikeStreamingToolCallWire[];
  activeTools: PikeActiveToolWire[];
  executionPolicy: PikeExecutionPolicySpecWire;
  pendingInteractions: PikeInteractionWire[];
  recovery: PikeRecoveryWire;
  queuedPrompts: PikeQueuedPromptWire[];
  promptRuns: number;
  interruptRequested: boolean;
  lastOutcome: string;
  lastErrorCode?: string;
  lastErrorMessage?: string;
  mcpServers: PikeMcpServerSnapshotWire[];
  lastMcpStatus?: string;
  contextOccupancy?: PikeContextOccupancyWire;
  turnTelemetry?: PikeTurnTelemetryWire;
  /** Latest billed cost per turn_id (prevents double counting multiple telemetry patches per turn). */
  billedCostByTurn: Record<string, number>;
  /** Cumulative session cost (USD) across tracked turns. */
  totalCostUsd: number;
  todoList: PikeTodoListWire | null;
  proposedPlan: PikeProposedPlanWire | null;
  turnSettled: boolean;
  compaction?: {
    status: "running" | "completed" | "noop" | "failed";
    trigger?: string;
    reason?: string;
    beforeTokens?: number;
    afterTokens?: number;
    summary?: string;
    error?: string;
  };
  userBash?: {
    command: string;
    stdout: string;
    stderr: string;
    running: boolean;
    exitCode?: number;
    signal?: number;
    error?: string;
  };
}

function clampTail(text: string | undefined): string {
  if (!text) return "";
  return text.length > MAX_TOOL_TAIL_CHARS ? text.slice(-MAX_TOOL_TAIL_CHARS) : text;
}

function sumBilledCosts(byTurn: Record<string, number>): number {
  let sum = 0;
  for (const key of Object.keys(byTurn)) sum += byTurn[key];
  return sum;
}

export function createInitialReadModel(): ReadModelState {
  return {
    revision: 0,
    historyProjection: "active_window",
    sessionId: "",
    sessionTimestamp: "",
    sessionLocator: "",
    sessionDir: "",
    cwd: "",
    sessionName: "",
    provider: "",
    model: "",
    thinkingLevel: "off",
    cacheRetention: "short",
    promptCacheScope: "prefix",
    steeringMode: "one_at_a_time",
    followUpMode: "one_at_a_time",
    autoCompactionEnabled: true,
    autoRetryEnabled: true,
    planMode: false,
    persisted: false,
    status: "idle",
    activeCursor: "",
    recordCount: 0,
    hasDeferredPrefix: false,
    hasCommittedGenesis: false,
    lineage: [],
    records: [],
    labels: [],
    prompt: "",
    activeTurnId: "",
    lastTurnId: "",
    lastPromptDropped: false,
    streamingText: "",
    streamingReasoning: "",
    streamingToolCalls: [],
    activeTools: [],
    executionPolicy: { preset: "approval_required" },
    pendingInteractions: [],
    recovery: {},
    queuedPrompts: [],
    promptRuns: 0,
    interruptRequested: false,
    lastOutcome: "",
    mcpServers: [],
    billedCostByTurn: {},
    totalCostUsd: 0,
    todoList: null,
    proposedPlan: null,
    turnSettled: true,
  };
}

export function applySnapshot(
  prev: ReadModelState,
  snapshot: PikeReadModelSnapshotWire,
  historyProjection: PikeHistoryProjection = "active_window"
): ReadModelState {
  const billedCostByTurn: Record<string, number> = { ...prev.billedCostByTurn };
  if (snapshot.turn_telemetry?.billed_usage) {
    const bu = snapshot.turn_telemetry.billed_usage;
    if (bu.turn_id && bu.has_known_cost) {
      billedCostByTurn[bu.turn_id] = bu.total_cost_usd;
    }
  }
  const activeTools = (snapshot.active_tools ?? []).map((t) => ({
    ...t,
    stdout_tail: clampTail(t.stdout_tail),
    stderr_tail: clampTail(t.stderr_tail),
  }));
  return {
    ...prev,
    revision: snapshot.revision,
    historyProjection,
    sessionId: snapshot.session_id,
    sessionTimestamp: snapshot.session_timestamp,
    sessionLocator: snapshot.session_locator,
    sessionDir: snapshot.session_dir,
    cwd: snapshot.cwd,
    sessionName: snapshot.session_name,
    provider: snapshot.provider,
    model: snapshot.model,
    thinkingLevel: snapshot.thinking_level,
    cacheRetention: snapshot.cache_retention,
    promptCacheScope: snapshot.prompt_cache_scope,
    steeringMode: snapshot.steering_mode,
    followUpMode: snapshot.follow_up_mode,
    autoCompactionEnabled: snapshot.auto_compaction_enabled,
    autoRetryEnabled: snapshot.auto_retry_enabled,
    planMode: snapshot.plan_mode ?? false,
    persisted: snapshot.persisted,
    status: snapshot.status,
    activeCursor: snapshot.active_cursor,
    recordCount: snapshot.record_count ?? snapshot.records.length,
    hasDeferredPrefix: snapshot.has_deferred_prefix,
    hasCommittedGenesis: snapshot.has_committed_genesis,
    lineage: [...snapshot.lineage],
    records: [...snapshot.records],
    labels: [...snapshot.labels],
    prompt: snapshot.prompt,
    activeTurnId: snapshot.active_turn_id,
    lastTurnId: snapshot.last_turn_id,
    lastPromptDropped: snapshot.last_prompt_dropped,
    streamingText: snapshot.streaming_text,
    streamingReasoning: snapshot.streaming_reasoning,
    streamingToolCalls: [...snapshot.streaming_tool_calls],
    activeTools,
    executionPolicy: snapshot.execution_policy ?? { preset: "approval_required" },
    pendingInteractions: [...snapshot.pending_interactions],
    recovery: snapshot.recovery ?? {},
    queuedPrompts: [...snapshot.queued_prompts],
    promptRuns: snapshot.prompt_runs,
    interruptRequested: snapshot.interrupt_requested,
    lastOutcome: snapshot.last_outcome,
    lastErrorCode: snapshot.last_error_code,
    lastErrorMessage: snapshot.last_error_message,
    mcpServers: [...(snapshot.mcp_servers ?? [])],
    lastMcpStatus: snapshot.last_mcp_status,
    contextOccupancy: snapshot.context_occupancy ?? snapshot.turn_telemetry?.context_occupancy,
    turnTelemetry: snapshot.turn_telemetry,
    billedCostByTurn,
    totalCostUsd: sumBilledCosts(billedCostByTurn),
    todoList: snapshot.todo_list ?? null,
    proposedPlan: snapshot.proposed_plan ?? null,
    turnSettled: snapshot.turn_settled,
  };
}

function upsertTool(
  tools: PikeActiveToolWire[],
  tool: PikeActiveToolWire
): PikeActiveToolWire[] {
  const idx = tools.findIndex((t) => t.tool_call_id === tool.tool_call_id);
  const nextTool: PikeActiveToolWire = {
    ...tool,
    stdout_tail: clampTail(tool.stdout_tail),
    stderr_tail: clampTail(tool.stderr_tail),
  };
  if (idx === -1) return [...tools, nextTool];
  const next = [...tools];
  next[idx] = nextTool;
  return next;
}

function patchActiveTool(
  tools: PikeActiveToolWire[],
  toolCallId: string,
  patch: Partial<PikeActiveToolWire>
): PikeActiveToolWire[] {
  const idx = tools.findIndex((t) => t.tool_call_id === toolCallId);
  if (idx === -1) return tools;
  const next = [...tools];
  next[idx] = { ...next[idx], ...patch };
  return next;
}

export function applyPatch(
  state: ReadModelState,
  patch: PikeReadModelPatchWire,
  revision: number
): ReadModelState {
  if (revision === state.revision) return state;
  if (revision !== state.revision + 1) {
    throw new Error(
      `Out-of-order ReadModelPatch revision ${revision} (expected ${state.revision + 1})`
    );
  }

  const base: ReadModelState = { ...state, revision };

  switch (patch.kind) {
    case "prompt_admitted":
      return {
        ...base,
        prompt: patch.prompt,
        activeTurnId: patch.turn_id,
        lastTurnId: patch.turn_id,
        status: "running",
        turnSettled: false,
        interruptRequested: false,
        lastPromptDropped: false,
        lastErrorCode: undefined,
        lastErrorMessage: undefined,
        recovery: {},
      };

    case "queued_prompts_changed":
      return { ...base, queuedPrompts: [...patch.prompts] };

    case "assistant_text_delta":
      return {
        ...base,
        streamingText: state.streamingText + patch.text,
        ...(state.recovery.phase && state.recovery.phase !== "idle" ? { recovery: {} } : {}),
      };

    case "assistant_reasoning_delta":
      return {
        ...base,
        streamingReasoning: state.streamingReasoning + patch.text,
        ...(state.recovery.phase && state.recovery.phase !== "idle" ? { recovery: {} } : {}),
      };

    case "assistant_tool_call_delta": {
      const idx = state.streamingToolCalls.findIndex((c) => c.index === patch.index);
      const existing = idx >= 0 ? state.streamingToolCalls[idx] : undefined;
      const updated: PikeStreamingToolCallWire = {
        index: patch.index,
        id: patch.id ?? existing?.id ?? "",
        name: patch.name ?? existing?.name ?? "",
        arguments_json: (existing?.arguments_json ?? "") + patch.arguments_delta,
      };
      const nextCalls =
        idx >= 0
          ? state.streamingToolCalls.map((c, i) => (i === idx ? updated : c))
          : [...state.streamingToolCalls, updated].sort((a, b) => a.index - b.index);
      return { ...base, streamingToolCalls: nextCalls };
    }

    case "record_appended": {
      const rec = patch.record;
      const alreadyPresent =
        rec.id !== undefined && state.records.some((r) => r.id === rec.id);
      const records = alreadyPresent ? state.records : [...state.records, rec];
      const isAssistant = rec.type === "assistant";
      return {
        ...base,
        records,
        recordCount: Math.max(state.recordCount + (alreadyPresent ? 0 : 1), records.length),
        activeCursor: patch.record_id || state.activeCursor,
        ...(rec.turn_id ? { lastTurnId: rec.turn_id } : {}),
        ...(isAssistant
          ? { streamingText: "", streamingReasoning: "", streamingToolCalls: [], recovery: {} }
          : {}),
      };
    }

    case "tool_started":
      return {
        ...base,
        activeTools: upsertTool(state.activeTools, patch.tool),
        ...(state.recovery.phase && state.recovery.phase !== "idle" ? { recovery: {} } : {}),
      };

    case "tool_output_delta": {
      const tool = state.activeTools.find((t) => t.tool_call_id === patch.tool_call_id);
      if (!tool) return base;
      const isStdout = patch.stream === "stdout";
      const prevTail = isStdout ? tool.stdout_tail : tool.stderr_tail;
      const nextTail = clampTail((prevTail ?? "") + patch.text);
      return {
        ...base,
        activeTools: patchActiveTool(state.activeTools, patch.tool_call_id, {
          ...(isStdout ? { stdout_tail: nextTail } : { stderr_tail: nextTail }),
        }),
      };
    }

    case "tool_progress_updated":
      return {
        ...base,
        activeTools: patchActiveTool(state.activeTools, patch.tool_call_id, {
          progress_json: patch.progress_json,
        }),
      };

    case "tool_phase_changed":
      return {
        ...base,
        activeTools: patchActiveTool(state.activeTools, patch.tool_call_id, {
          running: patch.running,
        }),
      };

    case "tool_completed": {
      const rec = patch.record;
      const alreadyPresent =
        rec.id !== undefined && state.records.some((r) => r.id === rec.id);
      const records = alreadyPresent ? state.records : [...state.records, rec];
      const activeTools = state.activeTools.filter(
        (t) => t.tool_call_id !== patch.tool_call_id
      );
      const pendingInteractions = state.pendingInteractions.filter(
        (i) => i.tool_call_id !== patch.tool_call_id
      );
      return {
        ...base,
        records,
        activeTools,
        pendingInteractions,
        recordCount: Math.max(state.recordCount + (alreadyPresent ? 0 : 1), records.length),
        activeCursor: patch.record_id || state.activeCursor,
      };
    }

    case "interrupt_requested":
      return { ...base, interruptRequested: true };

    case "session_settings_changed":
      return {
        ...base,
        ...(patch.provider !== undefined ? { provider: patch.provider } : {}),
        ...(patch.model !== undefined ? { model: patch.model } : {}),
        ...(patch.thinking_level !== undefined ? { thinkingLevel: patch.thinking_level } : {}),
        ...(patch.cache_retention !== undefined ? { cacheRetention: patch.cache_retention } : {}),
        ...(patch.prompt_cache_scope !== undefined
          ? { promptCacheScope: patch.prompt_cache_scope }
          : {}),
        ...(patch.steering_mode !== undefined ? { steeringMode: patch.steering_mode } : {}),
        ...(patch.follow_up_mode !== undefined ? { followUpMode: patch.follow_up_mode } : {}),
        ...(patch.auto_compaction_enabled !== undefined
          ? { autoCompactionEnabled: patch.auto_compaction_enabled }
          : {}),
        ...(patch.auto_retry_enabled !== undefined
          ? { autoRetryEnabled: patch.auto_retry_enabled }
          : {}),
        ...(patch.session_locator !== undefined ? { sessionLocator: patch.session_locator } : {}),
        ...(patch.session_name !== undefined ? { sessionName: patch.session_name } : {}),
      };

    case "run_finished":
      return {
        ...base,
        status: "idle",
        activeTurnId: "",
        lastTurnId: patch.turn_id || state.lastTurnId,
        turnSettled: true,
        interruptRequested: false,
        lastOutcome: patch.outcome,
        lastPromptDropped: patch.prompt_dropped,
        lastErrorCode: patch.error_code,
        lastErrorMessage: patch.error_message,
        streamingText: "",
        streamingReasoning: "",
        streamingToolCalls: [],
        activeTools: state.activeTools.map((t) => ({ ...t, running: false })),
        pendingInteractions: [],
        recovery: {},
      };

    case "turn_telemetry_updated": {
      const occupancy = patch.context_occupancy ?? patch.turn_telemetry?.context_occupancy;
      const turnTelemetry = patch.turn_telemetry ?? state.turnTelemetry;
      let billedCostByTurn = state.billedCostByTurn;
      if (patch.turn_telemetry?.billed_usage) {
        const bu = patch.turn_telemetry.billed_usage;
        if (bu.turn_id && bu.has_known_cost && state.billedCostByTurn[bu.turn_id] !== bu.total_cost_usd) {
          billedCostByTurn = { ...state.billedCostByTurn, [bu.turn_id]: bu.total_cost_usd };
        }
      }
      return {
        ...base,
        ...(occupancy ? { contextOccupancy: occupancy } : {}),
        ...(turnTelemetry ? { turnTelemetry } : {}),
        billedCostByTurn,
        totalCostUsd:
          billedCostByTurn === state.billedCostByTurn
            ? state.totalCostUsd
            : sumBilledCosts(billedCostByTurn),
      };
    }

    case "mcp_state_updated":
      return {
        ...base,
        mcpServers: [...patch.servers],
        ...(patch.status_message !== undefined ? { lastMcpStatus: patch.status_message } : {}),
      };

    case "execution_policy_changed":
      return { ...base, executionPolicy: patch.policy };

    case "interaction_opened": {
      const exists = state.pendingInteractions.some(
        (i) => i.interaction_id === patch.interaction.interaction_id
      );
      return {
        ...base,
        pendingInteractions: exists
          ? state.pendingInteractions
          : [...state.pendingInteractions, patch.interaction],
      };
    }

    case "interaction_resolved":
      return {
        ...base,
        pendingInteractions: state.pendingInteractions.filter(
          (i) => i.interaction_id !== patch.interaction_id
        ),
      };

    case "resources_reloaded":
      return {
        ...base,
        ...(patch.thinking_level !== undefined ? { thinkingLevel: patch.thinking_level } : {}),
      };

    case "session_replaced":
      return {
        ...base,
        sessionId: patch.session_id,
        sessionLocator: patch.session_locator,
        cwd: patch.cwd,
        provider: patch.provider,
        model: patch.model,
        thinkingLevel: patch.thinking_level,
      };

    case "session_closed":
      return { ...base, status: "closed", turnSettled: true, pendingInteractions: [], recovery: {} };

    case "plan_mode_changed":
      return { ...base, planMode: patch.plan_mode };

    case "todo_list_updated":
      return {
        ...base,
        todoList: { explanation: patch.explanation, items: [...patch.items] },
      };

    case "proposed_plan_delta":
      return {
        ...base,
        proposedPlan: {
          plan_id: patch.plan_id,
          title: patch.title,
          plan_markdown: patch.plan_markdown,
          streaming: true,
        },
      };

    case "proposed_plan_committed":
      return {
        ...base,
        proposedPlan: {
          plan_id: patch.plan_id,
          title: patch.title,
          plan_markdown: patch.plan_markdown,
          streaming: false,
        },
      };

    case "compaction_started":
      return {
        ...base,
        compaction: {
          status: "running",
          trigger: patch.trigger,
          reason: patch.reason,
          error: patch.error_code,
        },
      };

    case "compaction_completed":
      return {
        ...base,
        compaction: {
          status: patch.status,
          trigger: patch.trigger,
          beforeTokens: patch.before_tokens,
          afterTokens: patch.after_tokens,
          summary: patch.summary,
          error: patch.error,
        },
      };

    case "compaction_finished":
      return {
        ...base,
        compaction: {
          status: state.compaction?.status ?? (patch.success ? "completed" : "failed"),
          reason: patch.reason,
          beforeTokens: patch.tokens_before ?? state.compaction?.beforeTokens,
          afterTokens: patch.estimated_tokens_after ?? state.compaction?.afterTokens,
          summary: patch.summary ?? state.compaction?.summary,
        },
      };

    case "branch_switched":
      return {
        ...base,
        activeCursor: patch.active_cursor,
        lineage: [...patch.lineage],
        ...(patch.records ? { records: [...patch.records], recordCount: patch.records.length } : {}),
        ...(patch.session_name !== undefined ? { sessionName: patch.session_name } : {}),
        ...(patch.provider !== undefined ? { provider: patch.provider } : {}),
        ...(patch.model !== undefined ? { model: patch.model } : {}),
        ...(patch.thinking_level !== undefined ? { thinkingLevel: patch.thinking_level } : {}),
        ...(patch.plan_mode !== undefined ? { planMode: patch.plan_mode } : {}),
        ...(patch.todo_list !== undefined ? { todoList: patch.todo_list } : {}),
        ...(patch.proposed_plan !== undefined ? { proposedPlan: patch.proposed_plan } : {}),
        streamingText: "",
        streamingReasoning: "",
        streamingToolCalls: [],
      };

    case "user_bash_started":
      return {
        ...base,
        userBash: {
          command: patch.command,
          stdout: "",
          stderr: "",
          running: true,
        },
      };

    case "user_bash_output_delta": {
      const prevBash = state.userBash ?? {
        command: "",
        stdout: "",
        stderr: "",
        running: true,
      };
      const isStdout = patch.stream !== "stderr";
      return {
        ...base,
        userBash: {
          ...prevBash,
          ...(isStdout
            ? { stdout: clampTail(prevBash.stdout + patch.text) }
            : { stderr: clampTail(prevBash.stderr + patch.text) }),
        },
      };
    }

    case "user_bash_finished": {
      const prevBash = state.userBash ?? {
        command: patch.command ?? "",
        stdout: "",
        stderr: "",
        running: false,
      };
      return {
        ...base,
        userBash: {
          command: patch.command ?? prevBash.command,
          stdout: clampTail(patch.stdout ?? prevBash.stdout),
          stderr: clampTail(patch.stderr ?? prevBash.stderr),
          running: false,
          exitCode: patch.exit_code,
          signal: patch.signal,
          error: patch.error,
        },
      };
    }

    case "recovery_retry_scheduled":
    case "recovery_retry_countdown":
    case "recovery_retry_started":
      return {
        ...base,
        recovery: {
          ...state.recovery,
          phase:
            patch.kind === "recovery_retry_started"
              ? "retrying"
              : patch.kind === "recovery_retry_countdown"
                ? "countdown"
                : "scheduled",
          ...(patch.retry_attempt !== undefined ? { retry_attempt: patch.retry_attempt } : {}),
          ...(patch.retry_budget !== undefined ? { retry_budget: patch.retry_budget } : {}),
          ...(patch.retry_delay_ms !== undefined ? { retry_delay_ms: patch.retry_delay_ms } : {}),
          ...(patch.retry_remaining_ms !== undefined
            ? { retry_remaining_ms: patch.retry_remaining_ms }
            : {}),
          ...(patch.error_code !== undefined ? { error_code: patch.error_code } : {}),
          ...(patch.error_message !== undefined ? { error_message: patch.error_message } : {}),
        },
      };

    case "session_history_hydrated":
      return {
        ...base,
        hasDeferredPrefix: false,
        ...(patch.record_count !== undefined ? { recordCount: patch.record_count } : {}),
      };

    default:
      // Forward-compatible with future additive patches.
      return base;
  }
}

export function applyInteractionCancelled(
  state: ReadModelState,
  frame: PikeInteractionCancelledEventFrame
): ReadModelState {
  const pendingInteractions = state.pendingInteractions.filter((i) => {
    if (frame.interaction_id && i.interaction_id === frame.interaction_id) return false;
    if (frame.request_id && (i as { request_id?: string }).request_id === frame.request_id) {
      return false;
    }
    return true;
  });
  if (pendingInteractions.length === state.pendingInteractions.length) return state;
  return { ...state, pendingInteractions };
}
