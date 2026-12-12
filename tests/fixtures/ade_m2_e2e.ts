import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";
import { loadGitHost, loadFsHost } from "../../examples/ade/hostModules";
import {
  disposePikeTransport,
  ensurePikeSession,
  expandSkillMentions,
  initPikeTransport,
  openNewWorktreePikeThread,
  respondToPikeApproval,
  sendPikePrompt,
  switchPikeBranch,
} from "../../examples/ade/pike/controller";
import {
  activeThread,
  addProject,
  filePreview,
  getThreadSection,
  openFilePreview,
  pendingAttachments,
  pendingWorktreeCleanup,
  pikeAvailable,
  SKILLS,
  toggleSettleThread,
  workspacePath,
} from "../../examples/ade/store";

function sleep(ms: number): Promise<void> {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

async function waitFor(pred: () => boolean, label: string, timeoutMs = 12000): Promise<void> {
  const start = Date.now();
  while (!pred()) {
    if (Date.now() - start > timeoutMs) {
      const t = activeThread();
      throw new Error(
        `Timeout waiting for ${label} (status=${t?.status}, err=${t?.lastError ?? ""}, previewErr=${filePreview()?.error ?? ""})`
      );
    }
    await sleep(20);
  }
}

export async function runAdeM2E2E(cwd: string): Promise<string[]> {
  const log: string[] = [];
  workspacePath.set(cwd);
  const proj = addProject(cwd);
  log.push(`project:${proj.name.length > 0}`);

  const ok = await initPikeTransport({ force: true, silent: true });
  if (!ok || !pikeAvailable()) throw new Error("Pike transport failed to initialize");
  log.push("init:true");

  const git = await loadGitHost();
  const fs = await loadFsHost();
  if (!git || !fs) throw new Error("host/git or host/fs unavailable");
  log.push(`skills:${SKILLS().length > 0}`);

  const wtThread = await openNewWorktreePikeThread(cwd, "ade/m2-e2e", "main");
  if (!wtThread || !wtThread.worktreePath) throw new Error("worktree thread creation failed");
  const wtPath = wtThread.worktreePath;
  const wts = await git.worktreeList(cwd);
  log.push(`worktree:${wts.length === 2}:${getThreadSection(wtThread)}`);

  const ch = await ensurePikeSession(wtThread);
  if (!ch) throw new Error("ensurePikeSession failed for worktree thread");

  // Image chip + >32 KiB large-text paste chip + $skill mention.
  pendingAttachments.set([
    {
      id: "img-1",
      kind: "image",
      name: "pixel.png",
      detail: "1x1",
      base64: "AQIDBA==",
      mimeType: "image/png",
    },
    {
      id: "txt-1",
      kind: "text",
      name: "pasted-text-1.txt",
      detail: "40.0 KiB",
      textContent: "L".repeat(40 * 1024),
    },
  ]);
  const expanded = expandSkillMentions("$code-review inspect @README.md");
  if (!expanded.startsWith("/skill:code-review ")) {
    throw new Error(`$skill expansion failed: ${expanded.slice(0, 60)}`);
  }

  await sendPikePrompt("$code-review inspect @README.md");
  await waitFor(
    () => activeThread()?.pendingInteractions?.some((i) => i.kind === "tool_approval") ?? false,
    "bash approval card"
  );
  const approval = activeThread()!.pendingInteractions![0];
  await respondToPikeApproval(approval, "accept_for_session");
  await waitFor(() => activeThread()?.status === "done", "worktree turn done");
  log.push(`turn:${getThreadSection(activeThread()!)}:${pendingAttachments().length === 0}`);

  // Simulate a follow-up edit in the worktree and verify host/git + host/fs preview.
  await fs.writeExportFile(`${wtPath}/README.md`, "hello ade\nm2-e2e-change\n");
  const st = await git.status(wtPath);
  const hasNew = st.some((e) => e.path === "m2-feature.ts" && e.indexStatus === "?");
  const hasMod = st.some((e) => e.path === "README.md" && e.workTreeStatus === "M");
  const diff = await git.diff({ cwd: wtPath, mode: "uncommitted" });
  if (!hasNew || !hasMod || !diff.includes("+m2-e2e-change")) {
    throw new Error(`diff mismatch: new=${hasNew} mod=${hasMod} diffLen=${diff.length}`);
  }
  log.push("git-diff:true");

  await openFilePreview(wtPath, "m2-feature.ts");
  await waitFor(() => !filePreview()?.loading, "file preview load");
  if (filePreview()?.error || !filePreview()?.content.includes("m2 = true")) {
    throw new Error(`preview failed: ${filePreview()?.error ?? filePreview()?.content}`);
  }
  log.push("preview:true");

  // Roll back conversation to just after the first user prompt via Pike switch_branch.
  const firstUser = activeThread()?.messages.find((m) => m.role === "user");
  if (!firstUser) throw new Error("no user message recorded");
  const beforeCount = activeThread()?.messages.length ?? 0;
  await switchPikeBranch({ recordId: firstUser.id });
  const afterMsgs = activeThread()?.messages ?? [];
  const rolledBack =
    afterMsgs.length < beforeCount &&
    afterMsgs.filter((m) => m.role === "assistant").length === 0;
  log.push(`rollback:${rolledBack}`);
  if (!rolledBack) {
    throw new Error(`rollback failed: before=${beforeCount} after=${afterMsgs.length}`);
  }

  // Settle worktree thread -> moves to Settled & offers non-modal worktree removal.
  toggleSettleThread(wtThread.id);
  const settledSection = getThreadSection(activeThread()!);
  const cleanup = pendingWorktreeCleanup();
  if (settledSection !== "Settled" || cleanup?.worktreePath !== wtPath) {
    throw new Error(`settle/cleanup mismatch: section=${settledSection}`);
  }
  await git.worktreeRemove({ repoCwd: cwd, worktreePath: wtPath, force: true });
  pendingWorktreeCleanup.set(null);
  const wtsAfter = await git.worktreeList(cwd);
  log.push(`settled-cleanup:${wtsAfter.length === 1}`);

  await disposePikeTransport();
  log.push(`disposed:${!pikeAvailable()}`);
  return log;
}

const g = globalThis as Record<string, unknown>;
const cwd = typeof g.__ADE_M2_CWD === "string" ? g.__ADE_M2_CWD : "/tmp";
const out = signal("running");

runAdeM2E2E(cwd)
  .then((steps) => out.set("OK|" + steps.join("|")))
  .catch((err: unknown) => out.set("ERROR:" + (err instanceof Error ? err.message : String(err))));

mount(() => {
  const t = element("text");
  insert(t, () => out());
  return t;
});
