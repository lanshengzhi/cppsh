import {
  clearPikeQueue,
  disposePikeTransport,
  ensurePikeSession,
  initPikeTransport,
  interruptPikeRun,
  openNewPikeThread,
  respondToPikeApproval,
  respondToPikeQuestion,
  resumePikeRun,
  sendPikePrompt,
  setPikeDeliveryMode,
  setPikeExecutionPolicy,
  setPikePlanMode,
  setPikeThinkingLevel,
  switchPikeModel,
} from "../../examples/ade/pike/controller";
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";
import {
  activeThread,
  pikeAvailable,
  pikeError,
  transportMode,
  workspacePath,
} from "../../examples/ade/store";
import type { ChatMessage } from "../../examples/ade/types";

function sleep(ms: number): Promise<void> {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

async function waitFor(pred: () => boolean, label: string, timeoutMs = 10000): Promise<void> {
  const start = Date.now();
  while (!pred()) {
    if (Date.now() - start > timeoutMs) {
      const t = activeThread();
      throw new Error(
        `Timeout waiting for ${label} (status=${t?.status}, interactions=${t?.pendingInteractions?.length ?? 0}, err=${t?.lastError ?? ""}, transcript=${allText(t?.messages ?? []).slice(-500)})`
      );
    }
    await sleep(15);
  }
}

function allText(messages: ChatMessage[]): string {
  return messages
    .map((m) =>
      [
        m.content,
        m.reasoning ?? "",
        ...(m.toolCalls ?? []).map((tc) => `${tc.name}:${tc.args}:${tc.output}:${tc.stderr ?? ""}`),
        m.proposedPlan?.markdown ?? "",
      ].join("\n")
    )
    .join("\n");
}

export async function runAdePikeE2E(cwd: string): Promise<string[]> {
  const log: string[] = [];
  workspacePath.set(cwd);

  const ok = await initPikeTransport({ force: true, silent: true });
  log.push(`init:${ok}:${transportMode()}:${pikeAvailable()}`);
  if (!ok) return log;

  await openNewPikeThread();
  const thread = activeThread();
  if (!thread) throw new Error("no active thread after openNewPikeThread");
  const ch = await ensurePikeSession(thread);
  if (!ch) throw new Error(`ensurePikeSession returned null: ${pikeError()}`);
  log.push(`attached:${ch.state.sessionId.length > 0}:${ch.state.executionPolicy.preset}`);

  // Model / Thinking / Policy / Plan controls
  await switchPikeModel("mock/mock");
  await setPikeThinkingLevel("low");
  await setPikeExecutionPolicy("approval_required");
  await setPikePlanMode(true);
  await waitFor(() => activeThread()?.planMode === true, "plan mode on");
  await setPikePlanMode(false);
  await waitFor(() => activeThread()?.planMode === false, "plan mode off");
  log.push(
    `controls:${activeThread()?.modelId}:${activeThread()?.thinkingLevel}:${activeThread()?.executionPolicy}`
  );

  // Turn 1: reasoning + update_todo + propose_plan + bash (approval_required -> inline approval)
  await sendPikePrompt("Execute plan with approval");
  await waitFor(
    () => activeThread()?.pendingInteractions?.some((i) => i.kind === "tool_approval") ?? false,
    "tool_approval card"
  );
  const approval = activeThread()!.pendingInteractions![0];
  log.push(`approval:${approval.kind}:${String(approval.payload.tool_name)}`);

  const midText = allText(activeThread()!.messages);
  const midMsgs = activeThread()!.messages;
  const hasStreamingPlan = midMsgs.some(
    (m) => m.kind === "plan" && Boolean(m.proposedPlan?.markdown.includes("# M1 Plan"))
  );
  log.push(
    `mid:reasoning=${midText.includes("Planning the work")}:plan=${hasStreamingPlan}`
  );

  // Accept for session so subsequent bash in turn 2 does not prompt again.
  await respondToPikeApproval(approval, "accept_for_session");

  // Turn 2: ask_user structured question card
  await waitFor(
    () =>
      activeThread()?.pendingInteractions?.some((i) => i.kind === "structured_question") ?? false,
    "structured_question card"
  );
  const question = activeThread()!.pendingInteractions!.find(
    (i) => i.kind === "structured_question"
  )!;
  log.push(`question:${question.kind}`);
  await respondToPikeQuestion(question, [{ question_id: "q_mode", selected_values: ["fast"] }]);

  await waitFor(() => activeThread()?.status === "done", "first prompt done");
  const afterTurn1 = allText(activeThread()!.messages);
  const bashTool = activeThread()!
    .messages.flatMap((m) => m.toolCalls ?? [])
    .find((tc) => tc.name === "bash");
  const committedTodo = activeThread()!.messages.some(
    (m) => m.kind === "plan" && (m.todoList?.length ?? 0) >= 2
  );
  log.push(
    `turn1:text=${afterTurn1.includes("All tasks completed successfully.")}:bash=${bashTool?.status}:${bashTool?.output.includes("approved-tail-ok")}:todo=${committedTodo}:telemetry=${(activeThread()?.telemetry?.usedTokens ?? 0) > 0}`
  );

  // Turn 2: long-running bash (auto-approved via session grant), test Queue + Clear + Steer + Stop + Resume.
  await sendPikePrompt("Run slow command");
  await waitFor(
    () =>
      activeThread()?.status === "streaming" &&
      allText(activeThread()!.messages).includes("sleep 1.5"),
    "slow bash running"
  );

  await sendPikePrompt("queued follow-up");
  await waitFor(() => (activeThread()?.queuedPrompts?.length ?? 0) === 1, "queued prompt visible");
  log.push(`queue:${activeThread()?.queuedPrompts?.[0]?.delivery}:${activeThread()?.queuedPrompts?.[0]?.text}`);
  await clearPikeQueue();
  await waitFor(() => (activeThread()?.queuedPrompts?.length ?? 0) === 0, "queue cleared");

  setPikeDeliveryMode("steer");
  await sendPikePrompt("STEER_DIRECTIVE");
  await sleep(40);
  await interruptPikeRun(true);
  await waitFor(
    () => activeThread()?.status === "done" && activeThread()?.canResume === true,
    "interrupted -> resumable"
  );
  log.push(`stopped:${activeThread()?.lastOutcome}:canResume=${activeThread()?.canResume}`);

  await resumePikeRun();
  await waitFor(
    () => allText(activeThread()!.messages).includes("Resumed after interrupt."),
    "resumed turn finished"
  );
  await waitFor(() => activeThread()?.status === "done", "resumed settled");
  log.push(`resumed:${activeThread()?.status}:${allText(activeThread()!.messages).includes("Resumed after interrupt.")}`);

  await disposePikeTransport();
  log.push(`disposed:${!pikeAvailable()}`);
  return log;
}

const g = globalThis as Record<string, unknown>;
const cwd = typeof g.__ADE_E2E_CWD === "string" ? g.__ADE_E2E_CWD : "/tmp";
const out = signal("running");

g.__ADE_E2E_DONE = false;
runAdePikeE2E(cwd)
  .then((steps) => {
    g.__ADE_E2E_DONE = true;
    out.set("OK|" + steps.join("|"));
  })
  .catch((err: unknown) => {
    g.__ADE_E2E_DONE = true;
    out.set("ERROR:" + (err instanceof Error ? err.message : String(err)));
  });

mount(() => {
  const t = element("text");
  insert(t, () => out());
  return t;
});
