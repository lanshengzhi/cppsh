// Pike Host Protocol v1 wire types & command builders.
// Ported from t3code/packages/provider-pike/src/server/hostProtocolSchema.ts (plain TS, no Effect dep).

export const PIKE_HOST_PROTOCOL_VERSION = 1;

export type PikeHistoryProjection = "full" | "active_window" | "metadata_only";

export type PikeThinkingLevel =
  | "off"
  | "minimal"
  | "low"
  | "medium"
  | "high"
  | "xhigh"
  | "max";

export const PIKE_THINKING_LEVELS: readonly PikeThinkingLevel[] = [
  "off",
  "minimal",
  "low",
  "medium",
  "high",
  "xhigh",
  "max",
];

export type PikeExecutionPolicyPreset =
  | "approval_required"
  | "auto_accept_edits"
  | "full_access";

export const PIKE_EXECUTION_POLICY_PRESETS: readonly PikeExecutionPolicyPreset[] = [
  "approval_required",
  "auto_accept_edits",
  "full_access",
];

export type PikePolicyDisposition = "allow" | "ask" | "deny";

export interface PikeToolPolicyRuleWire {
  disposition?: PikePolicyDisposition;
  allow_in_plan_mode?: boolean;
}

export interface PikeMcpServerPolicyRuleWire {
  read_only?: PikePolicyDisposition;
  mutating?: PikePolicyDisposition;
  allow_in_plan_mode?: boolean;
  tool_rules?: Record<string, PikePolicyDisposition | PikeToolPolicyRuleWire>;
}

export interface PikeExecutionPolicySpecWire {
  preset?: PikeExecutionPolicyPreset;
  read_workspace?: PikePolicyDisposition;
  read_outside_workspace?: PikePolicyDisposition;
  edit_workspace?: PikePolicyDisposition;
  edit_outside_workspace?: PikePolicyDisposition;
  bash?: PikePolicyDisposition;
  mcp_read_only?: PikePolicyDisposition;
  mcp_mutating?: PikePolicyDisposition;
  other_dynamic?: PikePolicyDisposition;
  extra_roots?: string[];
  mcp_server_rules?: Record<string, PikeMcpServerPolicyRuleWire>;
  tool_rules?: Record<string, PikePolicyDisposition | PikeToolPolicyRuleWire>;
}

export interface PikeMcpServerSpecWire {
  name: string;
  transport: "http" | "stdio";
  url?: string;
  headers?: Record<string, string>;
  argv?: string[];
  env?: Record<string, string>;
  cwd?: string;
  enabled?: boolean;
  exposure?: "deferred" | "direct" | "hidden";
  tool_exposure?: Record<string, "deferred" | "direct" | "hidden">;
  description?: string;
  initialize_timeout_ms?: number;
  request_timeout_ms?: number;
}

export interface PikeSessionSpecWire {
  session_mode?: "new" | "open" | "in_memory" | "continue";
  session_arg?: string;
  session_id?: string;
  session_dir?: string;
  session_name?: string;
  cwd?: string;
  config_dir?: string;
  provider?: string;
  model?: string;
  thinking?: PikeThinkingLevel;
  cache_retention?: "short" | "long";
  prompt_cache_scope?: "prefix" | "session";
  codemode?: "on" | "off" | "only";
  plan_mode?: boolean;
  background_tasks?: boolean;
  offline?: boolean;
  execution_policy?: PikeExecutionPolicySpecWire;
  allow_interactions?: boolean;
  project_trust_override?: boolean;
  disabled_skills?: string[];
  mcp_mode?: string;
  explicit_mcp_servers?: PikeMcpServerSpecWire[];
  host_instructions?: string;
  host_system_suffix?: string;
  history_projection?: PikeHistoryProjection;
}

export interface PikeContextOccupancyWire {
  used_tokens: number;
  max_tokens?: number;
  auto_compact_threshold?: number;
  input_tokens: number;
  output_tokens: number;
  cache_read_tokens: number;
  cache_write_tokens: number;
  cache_write_1h_tokens?: number;
  reasoning_tokens?: number;
  prompt_cache_ttl_ms?: number;
  prompt_cache_expires_at?: string;
  updated_at?: string;
}

export interface PikeTurnBilledUsageWire {
  turn_id: string;
  input_tokens: number;
  output_tokens: number;
  cache_read_tokens: number;
  cache_write_tokens: number;
  cache_write_1h_tokens?: number;
  reasoning_tokens?: number;
  total_tokens: number;
  total_cost_usd: number;
  has_known_cost: boolean;
  cost_source: string;
  list_cost_usd?: number;
}

export interface PikeTurnTelemetryWire {
  turn_id: string;
  context_occupancy?: PikeContextOccupancyWire;
  billed_usage: PikeTurnBilledUsageWire;
}

export interface PikeStreamingToolCallWire {
  index: number;
  id: string;
  name: string;
  arguments_json: string;
}

export interface PikeActiveToolWire {
  tool_call_id: string;
  tool_name: string;
  arguments_json: string;
  running: boolean;
  stdout_tail?: string;
  stderr_tail?: string;
  progress_json?: string;
  awaiting_interaction_id?: string;
}

export interface PikeQueuedPromptWire {
  id: number;
  delivery: "steer" | "follow_up";
  text: string;
  synthetic: boolean;
  synthetic_kind?: string;
  image_count: number;
}

export interface PikeMcpServerSnapshotWire {
  name: string;
  scope: string;
  source_path?: string;
  override_path?: string;
  transport: string;
  enabled: boolean;
  exposure: string;
  status: string;
  tool_count: number;
  tool_names: string[];
  has_resources: boolean;
  summary?: string;
  error_message?: string;
  authorization_url?: string;
}

export interface PikeTodoListItemWire {
  id?: string;
  text: string;
  status: "pending" | "in_progress" | "completed";
}

export interface PikeTodoListWire {
  explanation?: string;
  items: PikeTodoListItemWire[];
}

export interface PikeProposedPlanWire {
  plan_id: string;
  title?: string;
  plan_markdown: string;
  streaming: boolean;
}

export interface PikeStructuredQuestionOptionWire {
  label: string;
  description: string;
  value?: string;
  preview?: string;
}

export interface PikeStructuredQuestionWire {
  id: string;
  header: string;
  question: string;
  options?: PikeStructuredQuestionOptionWire[];
  multi_select?: boolean;
  min_selections?: number;
  allow_custom_answer?: boolean;
  initial_answer?: string | string[];
  required?: boolean;
}

export interface PikeStructuredQuestionPayloadWire {
  tool_call_id?: string;
  questions: PikeStructuredQuestionWire[];
}

export interface PikeStructuredQuestionAnswerWire {
  question_id: string;
  selected_values: string[];
  custom_text?: string;
}

export type PikeToolApprovalDecision = "accept" | "accept_for_session" | "decline" | "cancel";

export interface PikeSessionGrantWire {
  kind: string;
  label?: string;
  tool_name?: string;
  command_prefix?: string[];
  path_glob?: string;
  [key: string]: unknown;
}

export interface PikeToolApprovalPayloadWire {
  tool_call_id: string;
  tool_name: string;
  arguments_json: string;
  category?: string;
  command?: string;
  reason?: string;
  target_paths?: string[];
  outside_root_paths?: string[];
  proposed_session_grants?: PikeSessionGrantWire[];
  read_only?: boolean;
}

export interface PikeInteractionWire {
  interaction_id: string;
  turn_id?: string;
  tool_call_id?: string;
  kind: "tool_approval" | "structured_question" | "mcp_elicitation" | string;
  payload: Record<string, unknown>;
}

export interface PikeRecoveryWire {
  phase?: string;
  retry_attempt?: number;
  retry_budget?: number;
  retry_delay_ms?: number;
  retry_remaining_ms?: number;
  error_code?: string;
  error_message?: string;
  compaction_count?: number;
  [key: string]: unknown;
}

export interface PikeConversationRecordWire {
  type: string;
  id?: string;
  parent_id?: string | null;
  timestamp?: string;
  turn_id?: string;
  text?: string;
  reasoning?: string;
  tool_calls?: Array<{ id: string; name: string; arguments: string }>;
  provider?: string;
  model?: string;
  thinking_level?: string;
  stop_reason?: string;
  error_message?: string;
  tool_call_id?: string;
  tool_name?: string;
  arguments_json?: string;
  success?: boolean;
  content?: string;
  error_code?: string;
  details_json?: string;
  raw_byte_size?: number;
  usage?: Record<string, unknown>;
  blocks?: Array<Record<string, unknown>>;
  kind?: string;
  name?: string;
  summary?: string;
  target_id?: string | null;
  timestamp_ms?: number;
  [key: string]: unknown;
}

export interface PikeReadModelSnapshotWire {
  revision: number;
  session_id: string;
  session_timestamp: string;
  session_locator: string;
  session_dir: string;
  cwd: string;
  parent_session?: string;
  session_name: string;
  provider: string;
  model: string;
  thinking_level: string;
  cache_retention: string;
  prompt_cache_scope: string;
  steering_mode: string;
  follow_up_mode: string;
  auto_compaction_enabled: boolean;
  auto_retry_enabled: boolean;
  plan_mode?: boolean;
  persisted: boolean;
  status: "idle" | "running" | "closed";
  active_cursor: string;
  record_count?: number;
  retained_turn_ids?: string[];
  unsupported_record_count: number;
  has_deferred_prefix: boolean;
  has_committed_genesis: boolean;
  lineage: string[];
  records: PikeConversationRecordWire[];
  labels: Array<Record<string, unknown>>;
  prompt: string;
  active_turn_id: string;
  last_turn_id: string;
  last_prompt_dropped: boolean;
  streaming_text: string;
  streaming_reasoning: string;
  streaming_tool_calls: PikeStreamingToolCallWire[];
  active_tools: PikeActiveToolWire[];
  active_background_jobs?: Array<Record<string, unknown>>;
  execution_policy: PikeExecutionPolicySpecWire;
  pending_interactions: PikeInteractionWire[];
  recovery: PikeRecoveryWire;
  queued_prompts: PikeQueuedPromptWire[];
  prompt_runs: number;
  interrupt_requested: boolean;
  last_outcome: string;
  last_error_code?: string;
  last_error_message?: string;
  resources?: Record<string, unknown>;
  mcp_servers?: PikeMcpServerSnapshotWire[];
  last_mcp_status?: string;
  context_occupancy?: PikeContextOccupancyWire;
  turn_telemetry?: PikeTurnTelemetryWire;
  todo_list?: PikeTodoListWire | null;
  proposed_plan?: PikeProposedPlanWire | null;
  turn_settled: boolean;
  quiescent?: boolean;
}

export type PikeReadModelPatchWire =
  | { kind: "prompt_admitted"; prompt: string; synthetic?: boolean; turn_id: string }
  | { kind: "queued_prompts_changed"; prompts: PikeQueuedPromptWire[] }
  | { kind: "assistant_text_delta"; text: string }
  | { kind: "assistant_reasoning_delta"; text: string }
  | {
      kind: "assistant_tool_call_delta";
      index: number;
      id?: string;
      name?: string;
      arguments_delta: string;
    }
  | {
      kind: "record_appended";
      record_id: string;
      parent_id: string;
      timestamp: string;
      turn_id?: string;
      record: PikeConversationRecordWire;
    }
  | { kind: "tool_started"; tool: PikeActiveToolWire }
  | {
      kind: "tool_output_delta";
      tool_call_id: string;
      stream: "stdout" | "stderr";
      text: string;
    }
  | { kind: "tool_progress_updated"; tool_call_id: string; progress_json: string }
  | { kind: "tool_phase_changed"; tool_call_id: string; running: boolean }
  | {
      kind: "tool_completed";
      tool_call_id: string;
      record_id: string;
      parent_id: string;
      timestamp: string;
      turn_id?: string;
      record: PikeConversationRecordWire;
    }
  | { kind: "interrupt_requested" }
  | {
      kind: "session_settings_changed";
      provider?: string;
      model?: string;
      thinking_level?: string;
      cache_retention?: string;
      prompt_cache_scope?: string;
      steering_mode?: string;
      follow_up_mode?: string;
      auto_compaction_enabled?: boolean;
      auto_retry_enabled?: boolean;
      session_locator?: string;
      session_name?: string;
    }
  | {
      kind: "run_finished";
      outcome: "completed" | "aborted" | "error";
      error_code?: string;
      error_message?: string;
      finish_reason: string;
      turn_id: string;
      prompt_dropped: boolean;
    }
  | {
      kind: "turn_telemetry_updated";
      context_occupancy?: PikeContextOccupancyWire;
      turn_telemetry?: PikeTurnTelemetryWire;
    }
  | {
      kind: "mcp_state_updated";
      servers: PikeMcpServerSnapshotWire[];
      status_message?: string;
    }
  | { kind: "execution_policy_changed"; policy: PikeExecutionPolicySpecWire }
  | { kind: "interaction_opened"; interaction: PikeInteractionWire }
  | {
      kind: "interaction_resolved";
      interaction_id: string;
      reason: string;
      resolution?: Record<string, unknown>;
    }
  | { kind: "resources_reloaded"; resources: Record<string, unknown>; thinking_level?: string }
  | {
      kind: "session_replaced";
      reason: string;
      session_id: string;
      session_locator: string;
      cwd: string;
      provider: string;
      model: string;
      thinking_level: string;
    }
  | { kind: "session_closed" }
  | { kind: "plan_mode_changed"; plan_mode: boolean }
  | { kind: "todo_list_updated"; explanation?: string; items: PikeTodoListItemWire[] }
  | {
      kind: "proposed_plan_delta";
      plan_id: string;
      title?: string;
      markdown_delta: string;
      plan_markdown: string;
      streaming: true;
    }
  | {
      kind: "proposed_plan_committed";
      plan_id: string;
      title?: string;
      plan_markdown: string;
      streaming: false;
    }
  | {
      kind: "compaction_started";
      reason: string;
      trigger?: "manual" | "proactive" | "reactive";
      compaction_attempt?: number;
      error_code?: string;
    }
  | {
      kind: "compaction_completed";
      status: "completed" | "noop" | "failed";
      trigger?: "manual" | "proactive" | "reactive";
      before_tokens?: number;
      after_tokens?: number;
      summary?: string;
      compacted_record_count?: number;
      kept_record_count?: number;
      first_kept_record_id?: string;
      error?: string;
    }
  | {
      kind: "compaction_finished";
      reason?: string;
      success?: boolean;
      aborted?: boolean;
      will_retry?: boolean;
      summary?: string;
      first_kept_record_id?: string;
      tokens_before?: number;
      estimated_tokens_after?: number;
    }
  | {
      kind: "branch_switched";
      active_cursor: string;
      lineage: string[];
      records?: PikeConversationRecordWire[];
      session_name?: string;
      provider?: string;
      model?: string;
      thinking_level?: string;
      plan_mode?: boolean;
      todo_list?: PikeTodoListWire | null;
      proposed_plan?: PikeProposedPlanWire | null;
      compaction_count?: number;
    }
  | { kind: "user_bash_started"; request_id?: string; command: string }
  | {
      kind: "user_bash_output_delta";
      request_id?: string;
      stream?: "stdout" | "stderr";
      text: string;
    }
  | {
      kind: "user_bash_finished";
      request_id?: string;
      command?: string;
      exit_code?: number;
      signal?: number;
      stdout?: string;
      stderr?: string;
      error?: string;
    }
  | {
      kind: "recovery_retry_scheduled" | "recovery_retry_countdown" | "recovery_retry_started";
      retry_attempt?: number;
      retry_budget?: number;
      retry_delay_ms?: number;
      retry_remaining_ms?: number;
      error_code?: string;
      error_message?: string;
    }
  | { kind: "session_history_hydrated"; record_count?: number }
  | {
      kind:
        | "background_job_started"
        | "background_job_finished"
        | "session_exported";
      [key: string]: unknown;
    };

export interface PikeMcpReconcileOpWire {
  op: "upsert" | "remove" | "reconnect";
  server_name?: string;
  server?: PikeMcpServerSpecWire;
}

// Inbound frames (Pike -> Host)
export interface PikeResponseOkFrame<T = unknown> {
  type: "response";
  id?: string;
  command: string;
  success: true;
  data?: T;
}

export interface PikeResponseErrorFrame {
  type: "response";
  id?: string;
  command: string;
  success: false;
  error_code?: string;
  error: string;
  data?: unknown;
}

export type PikeResponseFrame<T = unknown> = PikeResponseOkFrame<T> | PikeResponseErrorFrame;

export interface PikeSnapshotEventFrame {
  type: "event";
  event: "snapshot";
  revision: number;
  history_projection: PikeHistoryProjection;
  snapshot: PikeReadModelSnapshotWire;
}

export interface PikePatchEventFrame {
  type: "event";
  event: "patch";
  revision: number;
  patch: PikeReadModelPatchWire;
}

export interface PikeInteractionCancelledEventFrame {
  type: "event";
  event: "interaction_cancelled";
  request_id: string;
  interaction_id?: string;
  kind?: string;
  reason?: string;
}

export type PikeInboundEventFrame =
  | PikeSnapshotEventFrame
  | PikePatchEventFrame
  | PikeInteractionCancelledEventFrame;

export interface PikeHostRequestFrame {
  type: "host_request";
  id: string;
  kind: "tool_approval" | "structured_question" | "mcp_elicitation" | "mcp_auth_refresh" | string;
  interaction_id?: string;
  turn_id?: string;
  tool_call_id?: string;
  payload: Record<string, unknown>;
}

export type PikeInboundFrame =
  | PikeResponseFrame
  | PikeInboundEventFrame
  | PikeHostRequestFrame;

// Outbound frames (Host -> Pike)
export interface PikeRequestFrame {
  type: "request";
  id: string;
  command: string;
  params?: Record<string, unknown>;
}

export interface PikeHostResponseFrame {
  type: "host_response";
  id: string;
  ok: boolean;
  result?: Record<string, unknown>;
  error?: string;
}

export function encodeRequest(
  id: string,
  command: string,
  params?: Record<string, unknown>
): string {
  const frame: PikeRequestFrame = { type: "request", id, command };
  if (params !== undefined) frame.params = params;
  return JSON.stringify(frame);
}

export function encodeHostResponse(
  id: string,
  ok: boolean,
  result?: Record<string, unknown>,
  error?: string
): string {
  const frame: PikeHostResponseFrame = { type: "host_response", id, ok };
  if (result !== undefined) frame.result = result;
  if (error !== undefined) frame.error = error;
  return JSON.stringify(frame);
}

export function encodeDaemonPing(id: string): string {
  return encodeRequest(id, "daemon_ping");
}

export function encodeDaemonListSessions(id: string): string {
  return encodeRequest(id, "daemon_list_sessions");
}

export interface PikeDaemonOpenSessionInput {
  key: string;
  cwd?: string;
  sessionSpec?: PikeSessionSpecWire;
}

export function buildDaemonOpenSessionParams(
  input: PikeDaemonOpenSessionInput
): Record<string, unknown> {
  return {
    key: input.key,
    ...(input.cwd !== undefined ? { cwd: input.cwd } : {}),
    ...(input.sessionSpec !== undefined ? { session_spec: input.sessionSpec } : {}),
  };
}

export function encodeDaemonOpenSession(
  id: string,
  input: PikeDaemonOpenSessionInput
): string {
  return encodeRequest(id, "daemon_open_session", buildDaemonOpenSessionParams(input));
}

export interface PikeDaemonAttachInput {
  key?: string;
  historyProjection?: PikeHistoryProjection;
  sessionSpec: PikeSessionSpecWire;
}

export function buildDaemonAttachParams(
  input: PikeDaemonAttachInput
): Record<string, unknown> {
  return {
    ...(input.key !== undefined ? { key: input.key } : {}),
    protocol_version: PIKE_HOST_PROTOCOL_VERSION,
    history_projection: input.historyProjection ?? "active_window",
    session_spec: {
      allow_interactions: true,
      ...input.sessionSpec,
      history_projection: input.historyProjection ?? "active_window",
    },
  };
}

export function encodeDaemonAttach(id: string, input: PikeDaemonAttachInput): string {
  return encodeRequest(id, "daemon_attach", buildDaemonAttachParams(input));
}

export function encodeDaemonCloseSession(
  id: string,
  key: string,
  force = false
): string {
  return encodeRequest(id, "daemon_close_session", { key, force });
}

export function buildDaemonWorkspaceSnapshotParams(
  cwd: string,
  opts?: { refresh?: boolean; offline?: boolean; projectTrustOverride?: boolean }
): Record<string, unknown> {
  return {
    cwd,
    ...(opts?.refresh !== undefined ? { refresh: opts.refresh } : {}),
    ...(opts?.offline !== undefined ? { offline: opts.offline } : {}),
    ...(opts?.projectTrustOverride !== undefined
      ? { project_trust_override: opts.projectTrustOverride }
      : {}),
  };
}

export interface PikeForkSessionParamsInput {
  sourceLocator?: string;
  sourceKey?: string;
  upToTurnId?: string;
  upToEntryId?: string;
  targetCwd?: string;
}

export function encodeForkSessionParams(
  input?: PikeForkSessionParamsInput
): Record<string, unknown> {
  const params: Record<string, unknown> = {};
  if (input?.sourceLocator !== undefined) params.source_locator = input.sourceLocator;
  if (input?.sourceKey !== undefined) params.source_key = input.sourceKey;
  if (input?.upToTurnId !== undefined) params.up_to_turn_id = input.upToTurnId;
  if (input?.upToEntryId !== undefined) params.up_to_entry_id = input.upToEntryId;
  if (input?.targetCwd !== undefined) params.target_cwd = input.targetCwd;
  return params;
}

export function encodeDaemonForkSession(
  id: string,
  input: PikeForkSessionParamsInput
): string {
  return encodeRequest(id, "daemon_fork_session", encodeForkSessionParams(input));
}

export function encodeDaemonWorkspaceSnapshot(
  id: string,
  cwd: string,
  opts?: { refresh?: boolean; offline?: boolean; projectTrustOverride?: boolean }
): string {
  return encodeRequest(id, "daemon_workspace_snapshot", buildDaemonWorkspaceSnapshotParams(cwd, opts));
}

export function encodeToolApprovalResolution(input: {
  decision: PikeToolApprovalDecision;
  feedback?: string;
  sessionGrants?: PikeSessionGrantWire[];
}): Record<string, unknown> {
  const out: Record<string, unknown> = { decision: input.decision };
  if (input.feedback) out.feedback = input.feedback;
  if (input.sessionGrants && input.sessionGrants.length > 0) {
    out.session_grants = input.sessionGrants;
  }
  return out;
}

export function encodeStructuredQuestionResolution(input: {
  outcome: "answered" | "cancelled";
  answers?: PikeStructuredQuestionAnswerWire[];
}): Record<string, unknown> {
  const out: Record<string, unknown> = { outcome: input.outcome };
  if (input.answers) out.answers = input.answers;
  return out;
}

export function encodeMcpElicitationResolution(input: {
  action: "accept" | "decline" | "cancel";
  contentJson?: string;
}): Record<string, unknown> {
  const out: Record<string, unknown> = { action: input.action };
  if (input.contentJson !== undefined) out.content_json = input.contentJson;
  return out;
}
