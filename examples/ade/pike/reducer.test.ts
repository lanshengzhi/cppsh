import { PikeClient, PikeSessionChannel, type PikeHostModule } from "./client";
import {
  encodeHostResponse,
  encodeRequest,
  type PikeInboundFrame,
  type PikeReadModelSnapshotWire,
} from "./protocol";
import {
  applyInteractionCancelled,
  applyPatch,
  applySnapshot,
  createInitialReadModel,
  type ReadModelState,
} from "./reducer";

function assert(cond: unknown, msg: string): asserts cond {
  if (!cond) throw new Error(`Assertion failed: ${msg}`);
}

function assertEq<T>(actual: T, expected: T, msg: string): void {
  if (actual !== expected) {
    throw new Error(`Assertion failed: ${msg} (expected ${String(expected)}, got ${String(actual)})`);
  }
}

interface GoldenLine {
  dir: "c2s" | "s2c";
  frame: PikeInboundFrame | { type: string; id?: string; command?: string };
}

export function replayGoldenTranscript(jsonl: string, name: string): ReadModelState | null {
  let state = createInitialReadModel();
  let sawSnapshot = false;
  const lines = jsonl.split("\n");
  for (let i = 0; i < lines.length; i++) {
    const raw = lines[i].trim();
    if (!raw) continue;
    const entry = JSON.parse(raw) as GoldenLine;
    if (entry.dir !== "s2c") continue;
    const frame = entry.frame;
    if (frame.type === "event") {
      if (frame.event === "snapshot") {
        state = applySnapshot(
          state,
          frame.snapshot as PikeReadModelSnapshotWire,
          frame.history_projection
        );
        sawSnapshot = true;
      } else if (frame.event === "patch") {
        assert(sawSnapshot, `${name}: patch before snapshot at line ${i + 1}`);
        state = applyPatch(state, frame.patch, frame.revision);
      } else if (frame.event === "interaction_cancelled") {
        state = applyInteractionCancelled(state, frame);
      }
    }
  }
  if (!sawSnapshot) return null; // control-RPC-only transcript (e.g. daemon_probe / workspace_snapshot)
  assertEq(state.status === "closed" || state.turnSettled || state.status === "idle", true, `${name}: settled`);
  return state;
}

function makeMockHost() {
  const listeners = new Map<string, Set<(p: any) => void>>();
  const sent: Array<{ connId: number; line: string }> = [];
  let nextConn = 1;
  let daemonClosed = 0;
  const host: PikeHostModule = {
    async ensureDaemon() {
      return { running: true, managed: true, socketPath: "/tmp/mock.sock", pikeBin: "pike", pid: 42 };
    },
    async probe() {
      return JSON.stringify({
        pike_version: "0.1.0",
        protocol_version: 1,
        capabilities: ["host_protocol_v1", "plan_mode", "structured_questions"],
        default_model: "mock/mock",
        models: [
          {
            key: "mock/mock",
            id: "mock",
            name: "Mock Model",
            provider: "mock",
            context_window: 200000,
            reasoning_levels: ["off", "low", "high"],
          },
        ],
      });
    },
    async listWorkspaceSessions() {
      return "[]";
    },
    async connect() {
      return { connId: nextConn++ };
    },
    async sendLine(connId, line) {
      sent.push({ connId, line });
    },
    async close(connId) {
      daemonClosed++;
      emit("closed", { connId });
    },
    on(ev, fn) {
      let set = listeners.get(ev);
      if (!set) {
        set = new Set();
        listeners.set(ev, set);
      }
      set.add(fn);
      return () => set.delete(fn);
    },
  };
  function emit(ev: string, payload: unknown) {
    for (const fn of listeners.get(ev) ?? []) fn(payload);
  }
  function pushFrame(connId: number, frame: unknown) {
    emit("line", { connId, line: JSON.stringify(frame) });
  }
  return { host, sent, pushFrame, emit, closedCount: () => daemonClosed };
}

function baseSnapshot(sessionId: string): PikeReadModelSnapshotWire {
  return {
    revision: 0,
    session_id: sessionId,
    session_timestamp: "2026-01-01T00:00:00.000Z",
    session_locator: `/tmp/${sessionId}.jsonl`,
    session_dir: "/tmp",
    cwd: "/tmp",
    session_name: "",
    provider: "mock",
    model: "mock/mock",
    thinking_level: "high",
    cache_retention: "short",
    prompt_cache_scope: "prefix",
    steering_mode: "one_at_a_time",
    follow_up_mode: "one_at_a_time",
    auto_compaction_enabled: true,
    auto_retry_enabled: true,
    plan_mode: false,
    persisted: true,
    status: "idle",
    active_cursor: "",
    record_count: 0,
    retained_turn_ids: [],
    unsupported_record_count: 0,
    has_deferred_prefix: false,
    has_committed_genesis: false,
    lineage: [],
    records: [],
    labels: [],
    prompt: "",
    active_turn_id: "",
    last_turn_id: "",
    last_prompt_dropped: false,
    streaming_text: "",
    streaming_reasoning: "",
    streaming_tool_calls: [],
    active_tools: [],
    execution_policy: { preset: "approval_required" },
    pending_interactions: [],
    recovery: { phase: "idle", compaction_count: 0 },
    queued_prompts: [],
    prompt_runs: 0,
    interrupt_requested: false,
    last_outcome: "",
    todo_list: null,
    proposed_plan: null,
    turn_settled: true,
  };
}

export async function runPikeClientTests(): Promise<void> {
  const mock = makeMockHost();
  const events: string[] = [];
  const client = new PikeClient({
    host: mock.host,
    onSessionEvent: (_tid, ev) => {
      if (ev.frame.type === "event" && ev.frame.event === "patch") {
        events.push(ev.frame.patch.kind);
      } else if (ev.frame.type === "host_request") {
        events.push(`host_request:${ev.frame.kind}`);
      }
    },
  });

  const init = await client.init({ cwd: "/tmp" });
  assertEq(init.status.running, true, "daemon running");
  assertEq(init.probe.models?.[0]?.key, "mock/mock", "probe model catalog");

  const openPromise = client.openSession({
    threadId: "t1",
    cwd: "/tmp",
    executionPolicy: { preset: "approval_required" },
  });
  // Wait for attach request to be written.
  await Promise.resolve();
  const attachReq = mock.sent.find((s) => s.line.includes('"daemon_attach"'));
  assert(attachReq, "daemon_attach sent");
  const attachFrame = JSON.parse(attachReq.line) as {
    id: string;
    params: { key: string; session_spec: { execution_policy: { preset: string } } };
  };
  assertEq(attachFrame.params.session_spec.execution_policy.preset, "approval_required", "default policy");

  mock.pushFrame(attachReq.connId, {
    type: "response",
    id: attachFrame.id,
    command: "daemon_attach",
    success: true,
    data: {
      key: attachFrame.params.key,
      session_id: "sess-1",
      session_locator: "/tmp/sess-1.jsonl",
      cwd: "/tmp",
      model: "mock/mock",
      reused: false,
      pike_version: "0.1.0",
      protocol_version: 1,
      capabilities: ["host_protocol_v1"],
      history_projection: "active_window",
    },
  });
  mock.pushFrame(attachReq.connId, {
    type: "event",
    event: "snapshot",
    revision: 0,
    history_projection: "active_window",
    snapshot: baseSnapshot("sess-1"),
  });

  const channel = await openPromise;
  assertEq(channel.state.sessionId, "sess-1", "attached session id");
  assertEq(channel.state.totalCostUsd, 0, "initial cost");

  // Streaming + tool tail + telemetry accumulation (no double-count per turn).
  channel.handleLine(
    JSON.stringify({
      type: "event",
      event: "patch",
      revision: 1,
      patch: { kind: "prompt_admitted", prompt: "hi", turn_id: "turn-1" },
    })
  );
  channel.handleLine(
    JSON.stringify({
      type: "event",
      event: "patch",
      revision: 2,
      patch: { kind: "assistant_reasoning_delta", text: "thinking..." },
    })
  );
  channel.handleLine(
    JSON.stringify({
      type: "event",
      event: "patch",
      revision: 3,
      patch: {
        kind: "tool_started",
        tool: { tool_call_id: "tc-1", tool_name: "bash", arguments_json: "{}", running: true },
      },
    })
  );
  channel.handleLine(
    JSON.stringify({
      type: "event",
      event: "patch",
      revision: 4,
      patch: { kind: "tool_output_delta", tool_call_id: "tc-1", stream: "stdout", text: "out-1\n" },
    })
  );
  channel.handleLine(
    JSON.stringify({
      type: "event",
      event: "patch",
      revision: 5,
      patch: { kind: "tool_output_delta", tool_call_id: "tc-1", stream: "stderr", text: "err-1\n" },
    })
  );
  assertEq(channel.state.activeTools[0]?.stdout_tail, "out-1\n", "stdout tail");
  assertEq(channel.state.activeTools[0]?.stderr_tail, "err-1\n", "stderr tail");

  for (const rev of [6, 7]) {
    channel.handleLine(
      JSON.stringify({
        type: "event",
        event: "patch",
        revision: rev,
        patch: {
          kind: "turn_telemetry_updated",
          context_occupancy: {
            used_tokens: 1500,
            max_tokens: 200000,
            input_tokens: 1200,
            output_tokens: 300,
            cache_read_tokens: 0,
            cache_write_tokens: 0,
          },
          turn_telemetry: {
            turn_id: "turn-1",
            billed_usage: {
              turn_id: "turn-1",
              input_tokens: 1200,
              output_tokens: 300,
              cache_read_tokens: 0,
              cache_write_tokens: 0,
              total_tokens: 1500,
              total_cost_usd: 0.0125,
              has_known_cost: true,
              cost_source: "estimated",
            },
          },
        },
      })
    );
  }
  assertEq(channel.state.totalCostUsd, 0.0125, "per-turn cost not double counted");
  assertEq(channel.state.contextOccupancy?.used_tokens, 1500, "context occupancy");

  // Non-blocking tool_approval via host_request + host_response.
  const approvalReq = {
    type: "host_request",
    id: "hr-1",
    kind: "tool_approval",
    interaction_id: "int-1",
    turn_id: "turn-1",
    tool_call_id: "tc-1",
    payload: {
      tool_call_id: "tc-1",
      tool_name: "bash",
      arguments_json: '{"command":"ls"}',
      proposed_session_grants: [{ kind: "bash", label: "Allow bash" }],
    },
  } as const;
  channel.handleLine(JSON.stringify(approvalReq));
  channel.handleLine(
    JSON.stringify({
      type: "event",
      event: "patch",
      revision: 8,
      patch: { kind: "interaction_opened", interaction: { ...approvalReq, payload: approvalReq.payload } },
    })
  );
  assertEq(channel.state.pendingInteractions.length, 1, "interaction opened");

  const respondPromise = channel.respondToHostRequest(
    approvalReq,
    { decision: "accept_for_session", session_grants: [{ kind: "bash" }] },
    { awaitSettlement: true }
  );
  const respLine = mock.sent.find((s) => s.line.includes('"host_response"'));
  assert(respLine, "host_response sent");
  const parsedResp = JSON.parse(respLine.line) as {
    id: string;
    ok: boolean;
    result: { decision: string };
  };
  assertEq(parsedResp.id, "hr-1", "host_response id");
  assertEq(parsedResp.result.decision, "accept_for_session", "accept_for_session decision");

  channel.handleLine(
    JSON.stringify({
      type: "response",
      id: "hr-1",
      command: "host_response",
      success: true,
    })
  );
  channel.handleLine(
    JSON.stringify({
      type: "event",
      event: "patch",
      revision: 9,
      patch: { kind: "interaction_resolved", interaction_id: "int-1", reason: "accepted" },
    })
  );
  await respondPromise;
  assertEq(channel.state.pendingInteractions.length, 0, "interaction resolved");

  // Out-of-order revision must fail the channel cleanly.
  let closedErr = "";
  const strictChannel = new PikeSessionChannel({
    host: mock.host,
    connId: 999,
    onClosed: (err) => {
      closedErr = err?.message ?? "";
    },
  });
  strictChannel.handleLine(
    JSON.stringify({
      type: "event",
      event: "snapshot",
      revision: 0,
      history_projection: "metadata_only",
      snapshot: baseSnapshot("sess-strict"),
    })
  );
  strictChannel.handleLine(
    JSON.stringify({
      type: "event",
      event: "patch",
      revision: 3,
      patch: { kind: "assistant_text_delta", text: "bad" },
    })
  );
  assert(closedErr.includes("Out-of-order"), "out-of-order patch rejected");

  await client.dispose();
  assertEq(mock.closedCount() >= 2, true, "connections closed on dispose");
  assertEq(encodeRequest("1", "daemon_ping"), '{"type":"request","id":"1","command":"daemon_ping"}', "encodeRequest");
  assertEq(
    encodeHostResponse("h1", true, { outcome: "cancelled" }),
    '{"type":"host_response","id":"h1","ok":true,"result":{"outcome":"cancelled"}}',
    "encodeHostResponse"
  );
}

function runRecoveryLifecycleTest(): void {
  let state = applySnapshot(createInitialReadModel(), baseSnapshot("sess-recovery"));
  state = applyPatch(state, { kind: "prompt_admitted", prompt: "hi", turn_id: "turn-1" }, 1);
  state = applyPatch(
    state,
    { kind: "recovery_retry_scheduled", retry_attempt: 1, retry_budget: 3, retry_delay_ms: 5000, error_message: "429 rate limit" },
    2
  );
  assertEq(state.recovery.phase, "scheduled", "recovery scheduled");
  state = applyPatch(
    state,
    { kind: "recovery_retry_countdown", retry_attempt: 1, retry_budget: 3, retry_remaining_ms: 2500 },
    3
  );
  assertEq(state.recovery.phase, "countdown", "recovery countdown");
  assertEq(state.recovery.retry_remaining_ms, 2500, "recovery remaining ms");
  state = applyPatch(state, { kind: "recovery_retry_started", retry_attempt: 1 }, 4);
  assertEq(state.recovery.phase, "retrying", "recovery retrying");
  state = applyPatch(state, { kind: "assistant_text_delta", text: "Recovered!" }, 5);
  assert(!state.recovery.phase, "recovery cleared once assistant output resumes");

  // Also verify run_finished clears a pending countdown.
  state = applyPatch(
    state,
    { kind: "recovery_retry_scheduled", retry_attempt: 2, retry_budget: 3, retry_delay_ms: 1000 },
    6
  );
  assertEq(state.recovery.phase, "scheduled", "second recovery scheduled");
  state = applyPatch(
    state,
    { kind: "run_finished", turn_id: "turn-1", outcome: "error", prompt_dropped: false },
    7
  );
  assert(!state.recovery.phase, "recovery cleared on run_finished");
}

export function runAllPikeTests(readFixture: (name: string) => string | null): string[] {
  const summaries: string[] = [];
  const fixtures = [
    "01_handshake_and_turn_streaming.jsonl",
    "02_approvals_and_elicitation.jsonl",
    "03_steering_interrupt_and_resume.jsonl",
    "04_mcp_auth_refresh.jsonl",
    "07_daemon_workspace_snapshot_undecided_and_trusted.jsonl",
    "08_plan_mode_and_read_only_ceiling.jsonl",
    "09_planning_tools_and_structured_questions.jsonl",
    "10_branch_rollback_and_restart_durability.jsonl",
    "11_concurrent_fork_and_context_handoff.jsonl",
    "12_compaction_and_full_history_hydration.jsonl",
  ];
  for (const name of fixtures) {
    const content = readFixture(name);
    if (content === null) continue;
    const finalState = replayGoldenTranscript(content, name);
    if (!finalState) {
      summaries.push(`${name}: control-rpc-ok`);
      continue;
    }
    summaries.push(`${name}: rev=${finalState.revision} records=${finalState.records.length}`);
  }
  assert(summaries.length > 0, "at least one golden fixture replayed");
  return summaries;
}

if (typeof process !== "undefined" && Array.isArray(process.argv) && process.argv[1]?.endsWith("reducer.test.ts")) {
  const { readFileSync, existsSync } = await import("node:fs");
  const { join } = await import("node:path");
  const dir = "/home/lansy/Work/github/coding-agent/pike/tests/fixtures/host_protocol";
  const summaries = runAllPikeTests((name) => {
    const p = join(dir, name);
    return existsSync(p) ? readFileSync(p, "utf8") : null;
  });
  await runPikeClientTests();
  runRecoveryLifecycleTest();
  console.log(`OK: replayed ${summaries.length} Pike golden transcripts`);
  for (const s of summaries) console.log("  " + s);
  console.log("OK: PikeClient handshake / streaming / telemetry / approval / revision guard / recovery lifecycle");
}
