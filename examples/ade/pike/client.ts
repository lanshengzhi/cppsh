import {
  PIKE_HOST_PROTOCOL_VERSION,
  buildDaemonAttachParams,
  buildDaemonOpenSessionParams,
  buildDaemonWorkspaceSnapshotParams,
  encodeForkSessionParams,
  encodeHostResponse,
  encodeRequest,
  type PikeDaemonAttachInput,
  type PikeExecutionPolicySpecWire,
  type PikeForkSessionParamsInput,
  type PikeHistoryProjection,
  type PikeHostRequestFrame,
  type PikeInboundEventFrame,
  type PikeInboundFrame,
  type PikeMcpReconcileOpWire,
  type PikePatchEventFrame,
  type PikeSessionSpecWire,
  type PikeSnapshotEventFrame,
  type PikeThinkingLevel,
} from "./protocol";
import {
  applyInteractionCancelled,
  applyPatch,
  applySnapshot,
  createInitialReadModel,
  type ReadModelState,
} from "./reducer";

export interface PikeDaemonStatus {
  running: boolean;
  managed: boolean;
  socketPath: string;
  pikeBin: string;
  hostCwd?: string;
  pid?: number;
}

export interface PikeHostModule {
  ensureDaemon(opts?: { pikeBin?: string; daemonSocket?: string }): Promise<PikeDaemonStatus>;
  probe(opts?: {
    cwd?: string;
    refresh?: boolean;
    offline?: boolean;
  }): Promise<string>;
  listWorkspaceSessions(cwd: string): Promise<string>;
  connect(opts?: { pikeBin?: string; daemonSocket?: string }): Promise<{ connId: number }>;
  sendLine(connId: number, ndjsonLine: string): Promise<void>;
  close(connId: number): Promise<void>;
  daemonStatus?(): Promise<PikeDaemonStatus>;
  on(event: string, listener: (payload: any) => void): () => void;
}

/** Dynamically loads host/pike; returns null under plain cppsh-host (Simulator fallback). */
export async function loadPikeHost(): Promise<PikeHostModule | null> {
  try {
    const mod = (await import("host/pike")) as unknown as PikeHostModule;
    if (typeof mod?.ensureDaemon !== "function" || typeof mod?.connect !== "function") {
      return null;
    }
    return mod;
  } catch {
    return null;
  }
}

export class PikeProtocolError extends Error {
  readonly command: string;
  readonly errorCode?: string;

  constructor(command: string, detail: string, errorCode?: string) {
    super(`Pike Host Protocol ${command} failed${errorCode ? ` (${errorCode})` : ""}: ${detail}`);
    this.name = "PikeProtocolError";
    this.command = command;
    this.errorCode = errorCode;
  }
}

interface PendingRequest {
  command: string;
  resolve: (value: unknown) => void;
  reject: (reason: unknown) => void;
  timer: ReturnType<typeof setTimeout>;
}

interface PendingHostResponse {
  interactionId?: string;
  resolve: () => void;
  reject: (reason: unknown) => void;
  timer: ReturnType<typeof setTimeout>;
}

export interface PikeSessionEvent {
  frame: PikeInboundEventFrame | PikeHostRequestFrame;
  state: ReadModelState;
}

export interface PikeAttachResult {
  key?: string;
  sessionId: string;
  sessionLocator: string;
  cwd: string;
  model: string;
  reused: boolean;
  pikeVersion: string;
  protocolVersion: number;
  capabilities: string[];
  historyProjection: PikeHistoryProjection;
  snapshot: ReadModelState;
}

const DEFAULT_REQUEST_TIMEOUT_MS = 15_000;
const DEFAULT_HANDSHAKE_TIMEOUT_MS = 15_000;
const DEFAULT_COMPACT_TIMEOUT_MS = 120_000;

export interface PikeSessionChannelOptions {
  host: PikeHostModule;
  connId: number;
  requestTimeoutMs?: number;
  onEvent?: (ev: PikeSessionEvent) => void;
  onHostRequest?: (req: PikeHostRequestFrame, channel: PikeSessionChannel) => void;
  onClosed?: (error?: Error) => void;
}

export class PikeSessionChannel {
  readonly host: PikeHostModule;
  readonly connId: number;
  readonly requestTimeoutMs: number;
  state: ReadModelState = createInitialReadModel();
  capabilities: string[] = [];
  pikeVersion = "";
  closed = false;

  private nextSeq = 0;
  private hasSnapshot = false;
  private lastSnapshotFrame?: PikeSnapshotEventFrame;
  private snapshotWaiters: Array<{
    resolve: (frame: PikeSnapshotEventFrame) => void;
    reject: (err: unknown) => void;
    timer: ReturnType<typeof setTimeout>;
  }> = [];
  private pending = new Map<string, PendingRequest>();
  private pendingHostResponses = new Map<string, PendingHostResponse>();
  private onEvent?: (ev: PikeSessionEvent) => void;
  private onHostRequest?: (req: PikeHostRequestFrame, channel: PikeSessionChannel) => void;
  private onClosed?: (error?: Error) => void;

  constructor(opts: PikeSessionChannelOptions) {
    this.host = opts.host;
    this.connId = opts.connId;
    this.requestTimeoutMs = opts.requestTimeoutMs ?? DEFAULT_REQUEST_TIMEOUT_MS;
    this.onEvent = opts.onEvent;
    this.onHostRequest = opts.onHostRequest;
    this.onClosed = opts.onClosed;
  }

  async attach(
    input: PikeDaemonAttachInput,
    timeoutMs = DEFAULT_HANDSHAKE_TIMEOUT_MS
  ): Promise<PikeAttachResult> {
    const raw = await this.sendRequest<Record<string, unknown>>(
      "daemon_attach",
      buildDaemonAttachParams(input),
      timeoutMs
    );
    const protocolVersion = Number(raw.protocol_version ?? 0);
    const pikeVersion = String(raw.pike_version ?? "");
    if (protocolVersion !== PIKE_HOST_PROTOCOL_VERSION) {
      throw new PikeProtocolError(
        "daemon_attach",
        `Unsupported host protocol version ${protocolVersion} (expected ${PIKE_HOST_PROTOCOL_VERSION})`,
        "protocol_error"
      );
    }
    this.pikeVersion = pikeVersion;
    this.capabilities = Array.isArray(raw.capabilities)
      ? raw.capabilities.map((c) => String(c))
      : [];

    const snapEvent = await this.awaitInitialSnapshot(timeoutMs);
    return {
      key: raw.key !== undefined ? String(raw.key) : undefined,
      sessionId: String(raw.session_id || snapEvent.snapshot.session_id || ""),
      sessionLocator: String(raw.session_locator || snapEvent.snapshot.session_locator || ""),
      cwd: String(raw.cwd || snapEvent.snapshot.cwd || ""),
      model: String(raw.model || snapEvent.snapshot.model || ""),
      reused: Boolean(raw.reused),
      pikeVersion,
      protocolVersion,
      capabilities: this.capabilities,
      historyProjection: snapEvent.history_projection,
      snapshot: this.state,
    };
  }

  handleLine(rawLine: string): void {
    if (this.closed) return;
    let frame: PikeInboundFrame;
    try {
      frame = JSON.parse(rawLine) as PikeInboundFrame;
    } catch (err) {
      this.fail(new PikeProtocolError("parse", `Invalid JSON line: ${String(err)}`, "protocol_error"));
      return;
    }
    if (!frame || typeof frame !== "object" || typeof frame.type !== "string") return;

    if (frame.type === "response") {
      const id = frame.id;
      if (!id) return;
      const req = this.pending.get(id);
      if (req) {
        this.pending.delete(id);
        clearTimeout(req.timer);
        if (frame.success) {
          req.resolve(frame.data);
        } else {
          req.reject(
            new PikeProtocolError(frame.command, frame.error || "unknown error", frame.error_code)
          );
        }
        return;
      }
      const hostResp = this.pendingHostResponses.get(id);
      if (hostResp) {
        this.pendingHostResponses.delete(id);
        clearTimeout(hostResp.timer);
        if (frame.success) {
          hostResp.resolve();
        } else {
          hostResp.reject(
            new PikeProtocolError(
              frame.command || "host_response",
              frame.error || "host_response rejected",
              frame.error_code
            )
          );
        }
      }
      return;
    }

    if (frame.type === "event") {
      if (frame.event === "snapshot") {
        this.state = applySnapshot(this.state, frame.snapshot, frame.history_projection);
        this.hasSnapshot = true;
        this.lastSnapshotFrame = frame;
        const waiters = this.snapshotWaiters.splice(0);
        for (const w of waiters) {
          clearTimeout(w.timer);
          w.resolve(frame);
        }
        this.onEvent?.({ frame, state: this.state });
        return;
      }
      if (frame.event === "patch") {
        try {
          this.state = applyPatch(this.state, frame.patch, frame.revision);
        } catch (err) {
          this.fail(
            new PikeProtocolError(
              "patch",
              err instanceof Error ? err.message : String(err),
              "protocol_error"
            )
          );
          return;
        }
        if (frame.patch.kind === "interaction_resolved") {
          this.settleHostResponseWaiter({ interactionId: frame.patch.interaction_id });
        }
        this.onEvent?.({ frame, state: this.state });
        return;
      }
      if (frame.event === "interaction_cancelled") {
        this.settleHostResponseWaiter({
          hostRequestId: frame.request_id,
          interactionId: frame.interaction_id,
        });
        this.state = applyInteractionCancelled(this.state, frame);
        this.onEvent?.({ frame, state: this.state });
        return;
      }
      this.onEvent?.({ frame, state: this.state });
      return;
    }

    if (frame.type === "host_request") {
      this.onHostRequest?.(frame, this);
      this.onEvent?.({ frame, state: this.state });
    }
  }

  handleClosed(error?: string): void {
    if (this.closed) return;
    this.closed = true;
    const err = new PikeProtocolError(
      "transport",
      error || "Pike Host Protocol connection closed before response arrived.",
      "io_error"
    );
    this.failAllPending(err);
    this.onClosed?.(error ? err : undefined);
  }

  sendRequest<T = unknown>(
    command: string,
    params?: Record<string, unknown>,
    timeoutMs = this.requestTimeoutMs
  ): Promise<T> {
    if (this.closed) {
      return Promise.reject(
        new PikeProtocolError(command, "Pike Host Protocol client is closed.", "io_error")
      );
    }
    const id = `ade-${++this.nextSeq}`;
    return new Promise<T>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(
          new PikeProtocolError(
            command,
            `Timed out waiting for Pike '${command}' response after ${timeoutMs} ms.`,
            "timeout"
          )
        );
      }, timeoutMs);
      this.pending.set(id, {
        command,
        resolve: resolve as (v: unknown) => void,
        reject,
        timer,
      });
      this.host.sendLine(this.connId, encodeRequest(id, command, params)).catch((err) => {
        const entry = this.pending.get(id);
        if (!entry) return;
        this.pending.delete(id);
        clearTimeout(entry.timer);
        reject(err);
      });
    });
  }

  async sendHostResponse(input: {
    id: string;
    ok: boolean;
    result?: Record<string, unknown>;
    error?: string;
    awaitInteractionId?: string;
    timeoutMs?: number;
  }): Promise<void> {
    if (this.closed) {
      throw new PikeProtocolError("host_response", "Client is closed.", "io_error");
    }
    const line = encodeHostResponse(input.id, input.ok, input.result, input.error);
    if (!input.awaitInteractionId) {
      await this.host.sendLine(this.connId, line);
      return;
    }
    const timeoutMs = input.timeoutMs ?? this.requestTimeoutMs;
    await new Promise<void>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pendingHostResponses.delete(input.id);
        reject(
          new PikeProtocolError(
            "host_response",
            `Timed out waiting for host_response settlement after ${timeoutMs} ms.`,
            "timeout"
          )
        );
      }, timeoutMs);
      this.pendingHostResponses.set(input.id, {
        interactionId: input.awaitInteractionId,
        resolve,
        reject,
        timer,
      });
      this.host.sendLine(this.connId, line).catch((err) => {
        const entry = this.pendingHostResponses.get(input.id);
        if (!entry) return;
        this.pendingHostResponses.delete(input.id);
        clearTimeout(entry.timer);
        reject(err);
      });
    });
  }

  async respondToHostRequest(
    req: PikeHostRequestFrame,
    result?: Record<string, unknown>,
    opts?: { error?: string; awaitSettlement?: boolean }
  ): Promise<void> {
    const ok = !opts?.error;
    const interactionId = req.interaction_id;
    await this.sendHostResponse({
      id: req.id,
      ok,
      result,
      error: opts?.error,
      awaitInteractionId:
        opts?.awaitSettlement && ok && interactionId ? interactionId : undefined,
    });
  }

  async close(): Promise<void> {
    if (this.closed) return;
    this.closed = true;
    this.failAllPending(
      new PikeProtocolError("transport", "Client closed.", "io_error")
    );
    await this.host.close(this.connId).catch(() => {});
  }

  // Prompt & run control
  submitPrompt(input: {
    prompt: string;
    images?: Array<{ data: string; mime_type: string }>;
    rejectIfBusy?: boolean;
  }): Promise<{ queued: boolean; turn_id?: string }> {
    return this.sendRequest("submit_prompt", {
      prompt: input.prompt,
      reject_if_busy: input.rejectIfBusy ?? true,
      ...(input.images && input.images.length > 0 ? { images: input.images } : {}),
    });
  }

  steerPrompt(input: {
    prompt: string;
    images?: Array<{ data: string; mime_type: string }>;
  }): Promise<{ queued: boolean }> {
    return this.sendRequest("steer_prompt", {
      prompt: input.prompt,
      ...(input.images && input.images.length > 0 ? { images: input.images } : {}),
    });
  }

  followUpPrompt(input: {
    prompt: string;
    images?: Array<{ data: string; mime_type: string }>;
  }): Promise<{ queued: boolean }> {
    return this.sendRequest("follow_up_prompt", {
      prompt: input.prompt,
      ...(input.images && input.images.length > 0 ? { images: input.images } : {}),
    });
  }

  interruptRun(input?: { clearUserQueue?: boolean }): Promise<unknown> {
    return this.sendRequest("interrupt_run", {
      clear_user_queue: input?.clearUserQueue ?? true,
    });
  }

  resumeRun(): Promise<{ turn_id?: string }> {
    return this.sendRequest("resume_run");
  }

  clearQueuedPrompts(): Promise<unknown> {
    return this.sendRequest("clear_queued_prompts");
  }

  // Model / thinking / policy / plan controls
  switchModel(model: string): Promise<{ provider: string; model: string; thinking_level: string }> {
    return this.sendRequest("switch_model", { model });
  }

  setThinkingLevel(level: PikeThinkingLevel): Promise<{ thinking_level: string }> {
    return this.sendRequest("set_thinking_level", { level });
  }

  setCachePolicy(input: {
    cacheRetention?: "short" | "long";
    promptCacheScope?: "prefix" | "session";
    clearPromptCacheScope?: boolean;
  }): Promise<unknown> {
    return this.sendRequest("set_cache_policy", {
      ...(input.cacheRetention !== undefined ? { cache_retention: input.cacheRetention } : {}),
      ...(input.promptCacheScope !== undefined
        ? { prompt_cache_scope: input.promptCacheScope }
        : {}),
      ...(input.clearPromptCacheScope !== undefined
        ? { clear_prompt_cache_scope: input.clearPromptCacheScope }
        : {}),
    });
  }

  setSessionName(name: string): Promise<unknown> {
    return this.sendRequest("set_session_name", { name });
  }

  setPlanMode(planMode: boolean): Promise<{ plan_mode: boolean; changed: boolean }> {
    return this.sendRequest("set_plan_mode", { plan_mode: planMode });
  }

  setExecutionPolicy(policy: PikeExecutionPolicySpecWire): Promise<unknown> {
    return this.sendRequest("set_execution_policy", { policy });
  }

  switchBranch(input: {
    recordId?: string | null;
    turnId?: string;
    stopBackgroundJobs?: boolean;
  }): Promise<{ active_cursor: string }> {
    return this.sendRequest("switch_branch", {
      ...(input.recordId !== undefined ? { record_id: input.recordId } : {}),
      ...(input.turnId !== undefined ? { turn_id: input.turnId } : {}),
      ...(input.stopBackgroundJobs !== undefined
        ? { stop_background_jobs: input.stopBackgroundJobs }
        : {}),
    });
  }

  forkSession(input?: PikeForkSessionParamsInput): Promise<{
    session_id: string;
    session_locator: string;
    active_cursor: string | null;
  }> {
    const params: Record<string, unknown> = {};
    if (input?.sourceLocator !== undefined) params.source_locator = input.sourceLocator;
    if (input?.sourceKey !== undefined) params.source_key = input.sourceKey;
    if (input?.upToTurnId !== undefined) params.up_to_turn_id = input.upToTurnId;
    if (input?.upToEntryId !== undefined) params.up_to_entry_id = input.upToEntryId;
    if (input?.targetCwd !== undefined) params.target_cwd = input.targetCwd;
    return this.sendRequest(
      "fork_session",
      Object.keys(params).length > 0 ? params : undefined
    );
  }

  compactSession(input?: { instructions?: string; timeoutMs?: number }): Promise<unknown> {
    const instructions = input?.instructions?.trim();
    return this.sendRequest(
      "compact_session",
      instructions ? { instructions } : undefined,
      input?.timeoutMs ?? DEFAULT_COMPACT_TIMEOUT_MS
    );
  }

  async getSnapshot(historyProjection?: PikeHistoryProjection): Promise<{
    revision: number;
    history_projection: PikeHistoryProjection;
    snapshot: Parameters<typeof applySnapshot>[1];
  }> {
    const data = await this.sendRequest<{
      revision: number;
      history_projection: PikeHistoryProjection;
      snapshot: Parameters<typeof applySnapshot>[1];
    }>("get_snapshot", historyProjection ? { history_projection: historyProjection } : undefined);
    this.state = applySnapshot(this.state, data.snapshot, data.history_projection);
    this.onEvent?.({
      frame: {
        type: "event",
        event: "snapshot",
        revision: data.revision,
        history_projection: data.history_projection,
        snapshot: data.snapshot,
      },
      state: this.state,
    });
    return data;
  }

  async getHistory(): Promise<ReadModelState> {
    const data = await this.sendRequest<{
      revision: number;
      history_projection: PikeHistoryProjection;
      snapshot: Parameters<typeof applySnapshot>[1];
    }>("get_history");
    this.state = applySnapshot(this.state, data.snapshot, data.history_projection);
    this.onEvent?.({
      frame: {
        type: "event",
        event: "snapshot",
        revision: data.revision,
        history_projection: data.history_projection,
        snapshot: data.snapshot,
      },
      state: this.state,
    });
    return this.state;
  }

  getAvailableModels(): Promise<{
    active_provider: string;
    active_model: string;
    models: Array<Record<string, unknown>>;
  }> {
    return this.sendRequest("get_available_models");
  }

  getAvailableThinkingLevels(): Promise<{
    active_thinking_level: string;
    levels: string[];
  }> {
    return this.sendRequest("get_available_thinking_levels");
  }

  getCommands(): Promise<{
    commands: Array<{ name: string; description: string; source: string }>;
  }> {
    return this.sendRequest("get_commands");
  }

  runUserBash(input: {
    command: string;
    timeoutMs?: number;
    excludeFromContext?: boolean;
  }): Promise<unknown> {
    return this.sendRequest("run_user_bash", {
      command: input.command,
      ...(input.timeoutMs !== undefined ? { timeout_ms: input.timeoutMs } : {}),
      ...(input.excludeFromContext !== undefined
        ? { exclude_from_context: input.excludeFromContext }
        : {}),
    });
  }

  abortUserBash(): Promise<unknown> {
    return this.sendRequest("abort_user_bash");
  }

  reconcileMcpServers(operations: PikeMcpReconcileOpWire[]): Promise<unknown> {
    return this.sendRequest("reconcile_mcp_servers", { operations });
  }

  resolveInteraction(params: Record<string, unknown>): Promise<unknown> {
    return this.sendRequest("resolve_interaction", params);
  }

  private settleHostResponseWaiter(input: {
    hostRequestId?: string;
    interactionId?: string;
  }): void {
    if (input.hostRequestId) {
      const direct = this.pendingHostResponses.get(input.hostRequestId);
      if (direct) {
        this.pendingHostResponses.delete(input.hostRequestId);
        clearTimeout(direct.timer);
        direct.resolve();
      }
    }
    if (input.interactionId) {
      for (const [reqId, entry] of [...this.pendingHostResponses]) {
        if (entry.interactionId === input.interactionId) {
          this.pendingHostResponses.delete(reqId);
          clearTimeout(entry.timer);
          entry.resolve();
        }
      }
    }
  }

  private awaitInitialSnapshot(timeoutMs: number): Promise<PikeSnapshotEventFrame> {
    if (this.hasSnapshot && this.lastSnapshotFrame) {
      return Promise.resolve(this.lastSnapshotFrame);
    }
    return new Promise<PikeSnapshotEventFrame>((resolve, reject) => {
      const timer = setTimeout(() => {
        const idx = this.snapshotWaiters.findIndex((w) => w.timer === timer);
        if (idx >= 0) this.snapshotWaiters.splice(idx, 1);
        reject(
          new PikeProtocolError(
            "daemon_attach",
            `Timed out waiting for initial ReadModel snapshot after ${timeoutMs} ms.`,
            "timeout"
          )
        );
      }, timeoutMs);
      this.snapshotWaiters.push({ resolve, reject, timer });
    });
  }

  private failAllPending(err: Error): void {
    for (const [id, req] of [...this.pending]) {
      this.pending.delete(id);
      clearTimeout(req.timer);
      req.reject(err);
    }
    for (const [id, hr] of [...this.pendingHostResponses]) {
      this.pendingHostResponses.delete(id);
      clearTimeout(hr.timer);
      hr.reject(err);
    }
    const waiters = this.snapshotWaiters.splice(0);
    for (const w of waiters) {
      clearTimeout(w.timer);
      w.reject(err);
    }
  }

  private fail(err: Error): void {
    if (this.closed) return;
    this.closed = true;
    this.failAllPending(err);
    this.onClosed?.(err);
    void this.host.close(this.connId).catch(() => {});
  }
}

export interface PikeWorkspaceSessionSummary {
  session_id: string;
  key: string;
  path: string;
  session_locator: string;
  cwd: string;
  title: string;
  name: string;
  first_message: string;
  created_ms: number;
  updated_ms: number;
  record_count: number;
  message_count: number;
  is_streaming: boolean;
  attached: boolean;
  hosted: boolean;
}

export interface PikeProbeResult {
  pike_version: string;
  protocol_version: number;
  capabilities: string[];
  default_model?: string;
  enabled_models?: string[];
  providers?: Array<Record<string, unknown>>;
  models?: Array<{
    key: string;
    id: string;
    name?: string;
    provider: string;
    context_window?: number;
    max_output_tokens?: number;
    supports_reasoning?: boolean;
    reasoning_levels?: string[];
    input_modalities?: string[];
  }>;
  diagnostics?: Array<Record<string, unknown>>;
  [key: string]: unknown;
}

export interface OpenPikeSessionInput {
  threadId: string;
  cwd: string;
  key?: string;
  sessionId?: string;
  sessionLocator?: string;
  model?: string;
  thinking?: PikeThinkingLevel;
  planMode?: boolean;
  executionPolicy?: PikeExecutionPolicySpecWire;
  historyProjection?: PikeHistoryProjection;
}

export interface PikeClientOptions {
  host: PikeHostModule;
  requestTimeoutMs?: number;
  onSessionEvent?: (threadId: string, ev: PikeSessionEvent) => void;
  onSessionClosed?: (threadId: string, error?: Error) => void;
  onDaemonStatus?: (status: PikeDaemonStatus) => void;
  /** Fired when the daemon exits or a live socket closes unexpectedly (not via dispose/closeSession). */
  onTransportClosed?: (reason: string) => void;
}

export class PikeClient {
  readonly host: PikeHostModule;
  readonly sessions = new Map<string, PikeSessionChannel>();
  daemonStatus?: PikeDaemonStatus;
  probeResult?: PikeProbeResult;

  private opening = new Map<string, Promise<PikeSessionChannel>>();
  private controlConnId?: number;
  private controlSeq = 0;
  private controlPending = new Map<
    string,
    { resolve: (v: unknown) => void; reject: (e: unknown) => void; timer: ReturnType<typeof setTimeout> }
  >();
  private disposers: Array<() => void> = [];
  private opts: PikeClientOptions;
  private disposed = false;

  constructor(opts: PikeClientOptions) {
    this.host = opts.host;
    this.opts = opts;
    this.disposers.push(
      this.host.on("line", (p: { connId: number; line: string }) => this.routeLine(p)),
      this.host.on("closed", (p: { connId: number; error?: string }) => this.routeClosed(p)),
      this.host.on("daemon_status", (s: PikeDaemonStatus) => {
        this.daemonStatus = s;
        this.opts.onDaemonStatus?.(s);
      }),
      this.host.on("daemon_exited", (ev?: { code?: number; signal?: number }) => {
        if (this.daemonStatus) {
          this.daemonStatus = { ...this.daemonStatus, running: false };
          this.opts.onDaemonStatus?.(this.daemonStatus);
        }
        if (!this.disposed) {
          const detail = ev?.signal
            ? `Pike daemon exited (signal ${ev.signal})`
            : ev?.code !== undefined && ev.code !== 0
              ? `Pike daemon exited (code ${ev.code})`
              : "Pike daemon exited";
          this.opts.onTransportClosed?.(detail);
        }
      })
    );
  }

  async init(opts?: {
    pikeBin?: string;
    daemonSocket?: string;
    cwd?: string;
    refresh?: boolean;
    offline?: boolean;
  }): Promise<{ status: PikeDaemonStatus; probe: PikeProbeResult }> {
    if (this.disposed) throw new Error("PikeClient has been disposed");
    const status = await this.host.ensureDaemon({
      ...(opts?.pikeBin ? { pikeBin: opts.pikeBin } : {}),
      ...(opts?.daemonSocket ? { daemonSocket: opts.daemonSocket } : {}),
    });
    this.daemonStatus = status;
    const rawProbe = await this.host.probe({
      ...(opts?.cwd ? { cwd: opts.cwd } : {}),
      ...(opts?.refresh ? { refresh: true } : {}),
      ...(opts?.offline ? { offline: true } : {}),
    });
    this.probeResult = JSON.parse(rawProbe) as PikeProbeResult;
    return { status, probe: this.probeResult };
  }

  async listWorkspaceSessions(cwd: string): Promise<PikeWorkspaceSessionSummary[]> {
    const raw = await this.host.listWorkspaceSessions(cwd);
    return JSON.parse(raw) as PikeWorkspaceSessionSummary[];
  }

  async controlRpc<T = unknown>(
    command: string,
    params?: Record<string, unknown>,
    timeoutMs = DEFAULT_REQUEST_TIMEOUT_MS
  ): Promise<T> {
    if (this.controlConnId === undefined) {
      const conn = await this.host.connect();
      this.controlConnId = conn.connId;
    }
    const connId = this.controlConnId;
    const id = `ade-ctrl-${++this.controlSeq}`;
    return new Promise<T>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.controlPending.delete(id);
        reject(new PikeProtocolError(command, `Control RPC timed out after ${timeoutMs} ms`, "timeout"));
      }, timeoutMs);
      this.controlPending.set(id, { resolve: resolve as (v: unknown) => void, reject, timer });
      this.host.sendLine(connId, encodeRequest(id, command, params)).catch((err) => {
        const p = this.controlPending.get(id);
        if (!p) return;
        this.controlPending.delete(id);
        clearTimeout(p.timer);
        reject(err);
      });
    });
  }

  async daemonListSessions(): Promise<Array<Record<string, unknown>>> {
    const data = await this.controlRpc<{ sessions: Array<Record<string, unknown>> }>(
      "daemon_list_sessions"
    );
    return data.sessions ?? [];
  }

  async daemonOpenSession(input: {
    key: string;
    cwd?: string;
    sessionSpec?: PikeSessionSpecWire;
  }): Promise<Record<string, unknown>> {
    return this.controlRpc("daemon_open_session", buildDaemonOpenSessionParams(input));
  }

  async daemonCloseSession(key: string, force = false): Promise<void> {
    await this.controlRpc("daemon_close_session", { key, force });
  }

  async daemonForkSession(
    input: PikeForkSessionParamsInput
  ): Promise<{ session_id: string; session_locator: string; active_cursor: string | null }> {
    return this.controlRpc("daemon_fork_session", encodeForkSessionParams(input));
  }

  async workspaceSnapshot(cwd: string): Promise<Record<string, unknown>> {
    return this.controlRpc("daemon_workspace_snapshot", buildDaemonWorkspaceSnapshotParams(cwd));
  }

  async openSession(input: OpenPikeSessionInput): Promise<PikeSessionChannel> {
    if (this.disposed) throw new Error("PikeClient has been disposed");
    const existing = this.sessions.get(input.threadId);
    if (existing && !existing.closed) return existing;
    const inFlight = this.opening.get(input.threadId);
    if (inFlight) return inFlight;

    const promise = this.doOpenSession(input);
    this.opening.set(input.threadId, promise);
    try {
      return await promise;
    } finally {
      if (this.opening.get(input.threadId) === promise) {
        this.opening.delete(input.threadId);
      }
    }
  }

  private async doOpenSession(input: OpenPikeSessionInput): Promise<PikeSessionChannel> {
    const conn = await this.host.connect();
    const channel = new PikeSessionChannel({
      host: this.host,
      connId: conn.connId,
      requestTimeoutMs: this.opts.requestTimeoutMs,
      onEvent: (ev) => this.opts.onSessionEvent?.(input.threadId, ev),
      onClosed: (err) => {
        if (this.sessions.get(input.threadId) === channel) {
          this.sessions.delete(input.threadId);
        }
        this.opts.onSessionClosed?.(input.threadId, err);
      },
    });

    const hasResumeTarget = Boolean(input.sessionLocator || input.sessionId);
    const sessionSpec: PikeSessionSpecWire = {
      session_mode: hasResumeTarget ? "open" : "new",
      ...(hasResumeTarget
        ? { session_arg: input.sessionLocator ?? input.sessionId }
        : {}),
      cwd: input.cwd,
      allow_interactions: true,
      ...(input.model ? { model: input.model } : {}),
      ...(input.thinking ? { thinking: input.thinking } : {}),
      ...(input.planMode !== undefined ? { plan_mode: input.planMode } : {}),
      execution_policy: input.executionPolicy ?? { preset: "approval_required" },
    };

    // Register before awaiting attach so routeLine() delivers the attach response & snapshot.
    this.sessions.set(input.threadId, channel);
    try {
      await channel.attach({
        key: input.key ?? `ade-${input.threadId}`,
        historyProjection: input.historyProjection ?? "active_window",
        sessionSpec,
      });
    } catch (err) {
      if (this.sessions.get(input.threadId) === channel) {
        this.sessions.delete(input.threadId);
      }
      await channel.close();
      throw err;
    }
    return channel;
  }

  getSession(threadId: string): PikeSessionChannel | undefined {
    const ch = this.sessions.get(threadId);
    return ch && !ch.closed ? ch : undefined;
  }

  async closeSession(
    threadId: string,
    opts?: { closeDaemonSession?: boolean; force?: boolean }
  ): Promise<void> {
    this.opening.delete(threadId);
    const ch = this.sessions.get(threadId);
    this.sessions.delete(threadId);
    if (ch) {
      const key = `ade-${threadId}`;
      await ch.close();
      if (opts?.closeDaemonSession) {
        await this.daemonCloseSession(key, opts.force ?? false).catch(() => {});
      }
    }
  }

  async dispose(): Promise<void> {
    if (this.disposed) return;
    this.disposed = true;
    for (const off of this.disposers.splice(0)) off();
    const channels = [...this.sessions.values()];
    this.sessions.clear();
    await Promise.allSettled(channels.map((c) => c.close()));
    if (this.controlConnId !== undefined) {
      await this.host.close(this.controlConnId).catch(() => {});
      this.controlConnId = undefined;
    }
    for (const [id, p] of [...this.controlPending]) {
      this.controlPending.delete(id);
      clearTimeout(p.timer);
      p.reject(new Error("PikeClient disposed"));
    }
  }

  private routeLine(p: { connId: number; line: string }): void {
    if (!p || typeof p.connId !== "number" || typeof p.line !== "string") return;
    if (this.controlConnId === p.connId) {
      try {
        const frame = JSON.parse(p.line) as {
          type?: string;
          id?: string;
          success?: boolean;
          data?: unknown;
          error?: string;
          error_code?: string;
          command?: string;
        };
        if (frame.type === "response" && frame.id) {
          const pending = this.controlPending.get(frame.id);
          if (!pending) return;
          this.controlPending.delete(frame.id);
          clearTimeout(pending.timer);
          if (frame.success) {
            pending.resolve(frame.data);
          } else {
            pending.reject(
              new PikeProtocolError(
                frame.command ?? "control",
                frame.error ?? "control RPC failed",
                frame.error_code
              )
            );
          }
        }
      } catch {
        // Ignore malformed control lines.
      }
      return;
    }
    for (const channel of this.sessions.values()) {
      if (channel.connId === p.connId) {
        channel.handleLine(p.line);
        return;
      }
    }
  }

  private routeClosed(p: { connId: number; error?: string }): void {
    if (!p || typeof p.connId !== "number") return;
    if (this.controlConnId === p.connId) {
      this.controlConnId = undefined;
      for (const [id, pending] of [...this.controlPending]) {
        this.controlPending.delete(id);
        clearTimeout(pending.timer);
        pending.reject(
          new PikeProtocolError("control", p.error || "Control connection closed", "io_error")
        );
      }
      return;
    }
    for (const channel of [...this.sessions.values()]) {
      if (channel.connId === p.connId) {
        channel.handleClosed(p.error);
        if (p.error && !this.disposed) {
          this.opts.onTransportClosed?.(p.error);
        }
        return;
      }
    }
    if (p.error && !this.disposed) {
      this.opts.onTransportClosed?.(p.error);
    }
  }
}
