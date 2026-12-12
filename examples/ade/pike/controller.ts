import { basename, loadFsHost, loadGitHost } from "../hostModules";
import {
  activeThread,
  activeThreadId,
  addProject,
  clearSeedThreadsIfPike,
  createNewThread,
  daemonConnectionState,
  daemonDisconnectReason,
  MODEL_OPTIONS,
  normalizePath,
  pendingAttachments,
  persistPrefs,
  pikeAvailable,
  pikeDaemonStatus,
  pikeError,
  pikeInitializing,
  pikeProbe,
  pikeWorkspaceSessions,
  projects,
  pushLog,
  requestGitDiffRefresh,
  setThreadStatus,
  showToast,
  SKILLS,
  SLASH_COMMANDS,
  stickToBottom,
  threadWorkspaceCwd,
  threads,
  transportMode,
  updateThread,
  workspacePath,
} from "../store";
import type {
  CompletionItem,
  ExecutionPolicyPreset,
  ModelOption,
  ThinkingLevel,
  Thread,
} from "../types";
import {
  loadPikeHost,
  PikeClient,
  type PikeSessionChannel,
} from "./client";
import {
  PIKE_THINKING_LEVELS,
  type PikeInteractionWire,
  type PikeStructuredQuestionAnswerWire,
  type PikeThinkingLevel,
  type PikeToolApprovalDecision,
} from "./protocol";
import {
  currentWorkspaceCwd,
  syncPikeSessionToStore,
} from "./sync";

let client: PikeClient | null = null;
let initPromise: Promise<boolean> | null = null;
let reconnectPromise: Promise<boolean> | null = null;
let intentionalClose = false;
let offFsConfigChanged: (() => void) | null = null;
let configRefreshTimer: ReturnType<typeof setTimeout> | null = null;
const hostRequestIds = new Map<string, string>(); // interaction_id -> host_request.id
const attachedThreadIds = new Set<string>();

function markDaemonDisconnected(reason: string): void {
  if (intentionalClose) return;
  if (client) {
    for (const tid of client.sessions.keys()) attachedThreadIds.add(tid);
  }
  daemonDisconnectReason.set(reason || "Connection to Pike daemon lost");
  daemonConnectionState.set("disconnected");
}

function applyProbeModels(probe: ReturnType<typeof pikeProbe>): void {
  if (!probe) return;
  const catalog = (probe.models ?? []).map<ModelOption>((m) => {
    const levels = (m.reasoning_levels ?? []).filter((l): l is PikeThinkingLevel =>
      (PIKE_THINKING_LEVELS as readonly string[]).includes(l)
    );
    return {
      id: m.key,
      label: m.name || m.key,
      provider: m.provider,
      reasoning: levels.includes("high") || levels.includes("xhigh") ? "deep" : "balanced",
      reasoningLevels: levels.length > 0 ? levels : [...PIKE_THINKING_LEVELS],
      contextWindow: m.context_window,
      supportsImages: (m.input_modalities ?? []).includes("image"),
    };
  });
  if (catalog.length > 0) MODEL_OPTIONS.set(catalog);
}

function mergeCommands(
  commands: Array<{ name?: unknown; description?: unknown; source?: unknown; kind?: unknown; argument_hint?: unknown }>,
  skills?: Array<{ name?: unknown; description?: unknown }>
): void {
  const slash: CompletionItem[] = [
    {
      id: "cmd-seed200",
      trigger: "/",
      label: "/seed200",
      description: "Append 200 variable-height messages to stress-test <List>",
      insertText: "/seed200 ",
    },
  ];
  const skillItems: CompletionItem[] = [];
  const seenSlash = new Set<string>(["seed200"]);
  const seenSkills = new Set<string>();

  for (const c of commands) {
    const rawName = String(c.name ?? "").trim();
    if (!rawName) continue;
    const desc = String(c.description ?? "Pike command");
    const hint = typeof c.argument_hint === "string" && c.argument_hint ? ` ${c.argument_hint}` : "";
    const isSkill = c.kind === "skill" || c.source === "skill" || rawName.startsWith("skill:");
    if (isSkill) {
      const skillName = rawName.startsWith("skill:") ? rawName.slice(6) : rawName;
      if (skillName && !seenSkills.has(skillName)) {
        seenSkills.add(skillName);
        skillItems.push({
          id: `skill-${skillName}`,
          trigger: "$",
          label: `$${skillName}`,
          description: `Skill · ${desc}`,
          insertText: `$${skillName} `,
        });
      }
    } else if (!seenSlash.has(rawName)) {
      seenSlash.add(rawName);
      slash.push({
        id: `cmd-${rawName}`,
        trigger: "/",
        label: `/${rawName}`,
        description: `${desc}${hint}`,
        insertText: `/${rawName} `,
      });
    }
  }

  for (const s of skills ?? []) {
    const name = String(s.name ?? "").trim();
    if (!name || seenSkills.has(name)) continue;
    seenSkills.add(name);
    skillItems.push({
      id: `skill-${name}`,
      trigger: "$",
      label: `$${name}`,
      description: `Skill · ${String(s.description ?? name)}`,
      insertText: `$${name} `,
    });
  }

  if (slash.length > 1 || commands.length > 0) SLASH_COMMANDS.set(slash);
  if (skillItems.length > 0) SKILLS.set(skillItems);
}

async function refreshWorkspaceCommands(cwd: string): Promise<void> {
  if (!client) return;
  try {
    const ws = await client.workspaceSnapshot(cwd);
    const cmds = Array.isArray(ws.slash_commands) ? ws.slash_commands : [];
    const skills = Array.isArray(ws.skills) ? ws.skills : [];
    mergeCommands(cmds as Array<Record<string, unknown>>, skills as Array<Record<string, unknown>>);
  } catch {
    // Untrusted or non-Pike workspace: keep built-in fallback commands.
  }
  for (const ch of client.sessions.values()) {
    if (ch.closed) continue;
    try {
      const res = await ch.getCommands();
      if (Array.isArray(res.commands)) mergeCommands(res.commands);
    } catch {
      // Session may be mid-handshake.
    }
  }
}

/** Re-probes models, skills, and commands without disposing active Pike sessions. */
export async function refreshPikeCatalog(cwd?: string): Promise<void> {
  if (!client || !pikeAvailable()) {
    await initPikeTransport({ silent: true });
    return;
  }
  const targetCwd = cwd ?? currentWorkspaceCwd();
  try {
    const { probe } = await client.init({ cwd: targetCwd });
    pikeProbe.set(probe);
    pikeDaemonStatus.set(client.daemonStatus ?? null);
    applyProbeModels(probe);
    await refreshWorkspaceCommands(targetCwd);
    pushLog("pike", `Refreshed Pike catalog (${MODEL_OPTIONS().length} models, ${SKILLS().length} skills)`);
  } catch (err) {
    pushLog("pike", `Catalog refresh failed: ${String(err)}`);
  }
}

async function setupPikeConfigWatch(): Promise<void> {
  if (offFsConfigChanged) return;
  const fsHost = await loadFsHost();
  if (!fsHost) return;
  try {
    await fsHost.watchPikeConfig();
    offFsConfigChanged = fsHost.on("pike_config_changed", () => {
      if (configRefreshTimer !== null) clearTimeout(configRefreshTimer);
      configRefreshTimer = setTimeout(() => {
        configRefreshTimer = null;
        void refreshPikeCatalog();
      }, 300);
    });
  } catch (err) {
    pushLog("pike", `Config watch unavailable: ${String(err)}`);
  }
}

function defaultModelId(): string {
  return pikeProbe()?.default_model ?? MODEL_OPTIONS()[0]?.id ?? "mock/mock";
}

export function getPikeClient(): PikeClient | null {
  return client;
}

export async function initPikeTransport(opts?: {
  force?: boolean;
  silent?: boolean;
  keepPikeModeOnError?: boolean;
}): Promise<boolean> {
  if (initPromise && !opts?.force) return initPromise;
  initPromise = (async () => {
    pikeInitializing.set(true);
    pikeError.set("");
    try {
      const host = await loadPikeHost();
      if (!host) {
        pikeAvailable.set(false);
        if (!opts?.silent) {
          showToast("host/pike unavailable — staying in Simulator mode");
        }
        return false;
      }
      intentionalClose = true;
      await client?.dispose().catch(() => {});
      intentionalClose = false;
      hostRequestIds.clear();

      const cwd = currentWorkspaceCwd();
      client = new PikeClient({
        host,
        onSessionEvent: (threadId, ev) => {
          attachedThreadIds.add(threadId);
          syncPikeSessionToStore(threadId, ev.state);
          if (ev.frame.type === "host_request" && ev.frame.interaction_id) {
            hostRequestIds.set(ev.frame.interaction_id, ev.frame.id);
          }
        },
        onSessionClosed: (threadId, err) => {
          if (err) {
            if (!intentionalClose) attachedThreadIds.add(threadId);
            pushLog("pike", `Session ${threadId} disconnected: ${err.message}`);
            setThreadStatus(threadId, "error");
            if (!intentionalClose && client?.daemonStatus?.running === false) {
              markDaemonDisconnected(err.message);
            }
          } else {
            attachedThreadIds.delete(threadId);
            pushLog("pike", `Session ${threadId} detached`);
          }
        },
        onDaemonStatus: (st) => {
          pikeDaemonStatus.set(st);
          if (!st.running && pikeAvailable() && !intentionalClose) {
            markDaemonDisconnected("Pike daemon is not running");
          }
        },
        onTransportClosed: (reason) => {
          markDaemonDisconnected(reason);
        },
      });

      const { probe } = await client.init({ cwd });
      pikeProbe.set(probe);
      pikeDaemonStatus.set(client.daemonStatus ?? null);

      applyProbeModels(probe);
      await refreshWorkspaceCommands(cwd);
      void setupPikeConfigWatch();

      pikeAvailable.set(true);
      transportMode.set("pike");
      daemonConnectionState.set("connected");
      daemonDisconnectReason.set("");
      clearSeedThreadsIfPike();
      if (!workspacePath() && client.daemonStatus?.hostCwd) {
        workspacePath.set(client.daemonStatus.hostCwd);
        persistPrefs();
      }
      const activeWs = currentWorkspaceCwd();
      if (activeWs && projects().length === 0) {
        addProject(activeWs);
      }
      if (threads().length === 0) {
        createNewThread({ projectPath: activeWs });
      }
      pushLog("pike", `Connected to Pike ${probe.pike_version} (protocol v${probe.protocol_version})`);
      await refreshPikeWorkspaceSessions(activeWs);
      if (!opts?.silent) {
        showToast(`Pike ready · ${MODEL_OPTIONS().length} model(s)`);
      }
      return true;
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err);
      pikeError.set(msg);
      pikeAvailable.set(false);
      if (transportMode() === "pike" && !opts?.keepPikeModeOnError) transportMode.set("simulator");
      pushLog("pike", `Init failed: ${msg}`);
      if (!opts?.silent) showToast(`Pike init failed: ${msg.slice(0, 80)}`);
      return false;
    } finally {
      pikeInitializing.set(false);
    }
  })();
  return initPromise;
}

/**
 * One-click reconnect: re-runs `ensureDaemon` (respawning a managed daemon if needed),
 * re-probes the catalog, and re-attaches previously attached + active sessions.
 */
export async function reconnectPikeTransport(): Promise<boolean> {
  if (reconnectPromise) return reconnectPromise;
  daemonConnectionState.set("reconnecting");
  const toReattach = new Set<string>(attachedThreadIds);
  const activeId = activeThreadId();
  if (activeId) toReattach.add(activeId);
  for (const t of threads()) {
    if (t.status === "streaming" || t.status === "waiting_approval") toReattach.add(t.id);
  }

  reconnectPromise = (async () => {
    intentionalClose = true;
    try {
      await client?.dispose().catch(() => {});
    } finally {
      intentionalClose = false;
    }
    client = null;
    initPromise = null;
    hostRequestIds.clear();

    const ok = await initPikeTransport({ force: true, silent: true, keepPikeModeOnError: true });
    if (!ok) {
      daemonConnectionState.set("disconnected");
      daemonDisconnectReason.set(pikeError() || "Failed to reconnect to Pike daemon");
      return false;
    }

    const targets = threads().filter((t) => toReattach.has(t.id));
    const results = await Promise.allSettled(targets.map((t) => ensurePikeSession(t)));
    const attachedCount = results.filter((r) => r.status === "fulfilled" && r.value !== null).length;
    daemonConnectionState.set("connected");
    daemonDisconnectReason.set("");
    requestGitDiffRefresh();
    pushLog("pike", `Reconnected to Pike daemon (${attachedCount}/${targets.length} sessions re-attached)`);
    showToast(`Reconnected to Pike · ${attachedCount} session(s) restored`);
    return true;
  })().finally(() => {
    reconnectPromise = null;
  });

  return reconnectPromise;
}

export async function refreshPikeWorkspaceSessions(cwd?: string): Promise<void> {
  if (!client) return;
  try {
    const target = normalizePath(cwd ?? currentWorkspaceCwd());
    const list = await client.listWorkspaceSessions(target);
    // Ignore stale responses if the user switched projects while listing.
    if (normalizePath(currentWorkspaceCwd()) === target) {
      pikeWorkspaceSessions.set(list);
    }
  } catch (err) {
    pushLog("pike", `Session discovery failed: ${String(err)}`);
  }
}

export async function setPikeWorkspace(cwd: string): Promise<void> {
  const norm = normalizePath(cwd);
  workspacePath.set(norm);
  persistPrefs();
  if (!pikeAvailable()) {
    await initPikeTransport({ silent: true });
    return;
  }
  pikeWorkspaceSessions.set([]);
  await Promise.allSettled([
    refreshPikeCatalog(norm),
    refreshPikeWorkspaceSessions(norm),
  ]);
  requestGitDiffRefresh();
}

export async function ensurePikeSession(thread: Thread): Promise<PikeSessionChannel | null> {
  if (!client) {
    const ok = await initPikeTransport({ silent: true });
    if (!ok || !client) return null;
  }
  const existing = client.getSession(thread.id);
  if (existing) return existing;

  const cwd = threadWorkspaceCwd(thread) || currentWorkspaceCwd();
  const models = MODEL_OPTIONS();
  const modelId = models.some((m) => m.id === thread.modelId) ? thread.modelId : defaultModelId();
  try {
    attachedThreadIds.add(thread.id);
    const channel = await client.openSession({
      threadId: thread.id,
      cwd,
      sessionId: thread.pikeSessionId,
      sessionLocator: thread.pikeSessionLocator,
      model: modelId,
      thinking: thread.thinkingLevel ?? "high",
      planMode: thread.planMode ?? false,
      executionPolicy: { preset: thread.executionPolicy ?? "approval_required" },
      historyProjection: "active_window",
    });
    updateThread(thread.id, (t) => ({
      ...t,
      modelId,
      pikeKey: `ade-${thread.id}`,
      pikeSessionId: channel.state.sessionId,
      pikeSessionLocator: channel.state.sessionLocator,
    }));
    syncPikeSessionToStore(thread.id, channel.state);
    void channel
      .getCommands()
      .then((res) => {
        if (Array.isArray(res.commands)) mergeCommands(res.commands);
      })
      .catch(() => {});
    if (channel.state.pendingInteractions.length > 0) {
      // Rebuild host_request correlation for pending interactions after re-attach.
      for (const it of channel.state.pendingInteractions) {
        if (it.interaction_id && !hostRequestIds.has(it.interaction_id)) {
          hostRequestIds.set(it.interaction_id, `pending-${it.interaction_id}`);
        }
      }
    }
    return channel;
  } catch (err) {
    const msg = err instanceof Error ? err.message : String(err);
    pikeError.set(msg);
    pushLog("pike", `Attach failed for ${thread.id}: ${msg}`);
    showToast(`Pike attach failed: ${msg.slice(0, 80)}`);
    setThreadStatus(thread.id, "error");
    return null;
  }
}

export async function openNewPikeThread(projectPath?: string): Promise<Thread> {
  const proj = projectPath ?? workspacePath() ?? undefined;
  if (proj) workspacePath.set(proj);
  const t = createNewThread({
    projectPath: proj,
    checkoutKind: proj ? "shared" : "scratch",
  });
  if (transportMode() === "pike" && pikeAvailable()) {
    void ensurePikeSession(t);
  }
  return t;
}

export function slugifySegment(input: string): string {
  const slug = input
    .toLowerCase()
    .replace(/[^a-z0-9._/-]+/g, "-")
    .replace(/\/+/g, "-")
    .replace(/^-+|-+$/g, "")
    .slice(0, 60);
  return slug || "session";
}

/** Creates an isolated git worktree under ~/.local/share/cppsh-ade/worktrees/<project>/<slug>. */
export async function openNewWorktreePikeThread(
  projectPath: string,
  branchName: string,
  baseRef?: string
): Promise<Thread | null> {
  const proj = normalizePath(projectPath);
  const branch = branchName.trim();
  if (!branch) {
    showToast("Enter a branch name for the new worktree");
    return null;
  }
  const gitHost = await loadGitHost();
  if (!gitHost) {
    showToast("host/git is unavailable — cannot create worktree");
    return null;
  }
  const fsHost = await loadFsHost();
  const paths = fsHost ? await fsHost.hostPaths() : null;
  const wtRoot =
    paths?.worktreesDir ??
    `${paths?.homeDir ?? "/tmp"}/.local/share/cppsh-ade/worktrees`;
  const worktreePath = `${wtRoot}/${slugifySegment(basename(proj))}/${slugifySegment(branch)}-${crypto
    .randomUUID()
    .slice(0, 6)}`;

  try {
    showToast(`Creating worktree ${branch}...`);
    await gitHost.worktreeAdd({
      repoCwd: proj,
      worktreePath,
      newBranch: branch,
      ...(baseRef?.trim() ? { baseRef: baseRef.trim() } : {}),
    });
  } catch (err) {
    showToast(`Worktree failed: ${err instanceof Error ? err.message : String(err)}`);
    return null;
  }

  addProject(proj);
  const t = createNewThread({
    title: `Worktree: ${branch}`,
    projectPath: proj,
    checkoutKind: "worktree",
    branch,
    worktreePath,
    baseBranch: baseRef?.trim() || undefined,
  });
  pushLog("pike", `Created worktree ${worktreePath} on branch ${branch}`);
  if (transportMode() === "pike" && pikeAvailable()) {
    void ensurePikeSession(t);
  }
  showToast(`Worktree ready: ${branch}`);
  return t;
}

export async function resumePikeWorkspaceSession(sessionId: string): Promise<void> {
  const summary = pikeWorkspaceSessions().find((s) => s.session_id === sessionId);
  if (!summary) return;
  const existing = threads().find((t) => t.pikeSessionId === sessionId);
  const thread =
    existing ??
    (() => {
      const t = createNewThread(summary.title || "Resumed Pike session");
      updateThread(t.id, (prev) => ({
        ...prev,
        pikeSessionId: summary.session_id,
        pikeSessionLocator: summary.session_locator || summary.path,
        pikeKey: summary.key,
        status: summary.is_streaming ? "streaming" : "idle",
      }));
      return t;
    })();
  updateThread(thread.id, (prev) => ({
    ...prev,
    pikeSessionId: summary.session_id,
    pikeSessionLocator: summary.session_locator || summary.path,
    pikeKey: summary.key,
  }));
  stickToBottom.set(true);
  const ch = await ensurePikeSession({ ...thread, pikeSessionId: summary.session_id, pikeSessionLocator: summary.session_locator || summary.path });
  if (ch) showToast(`Resumed ${summary.title.slice(0, 40)}`);
}

/**
 * Pike expands `/skill:<name> <args>` when it leads the prompt. Translate the first
 * `$skill` mention matching a known Pike skill (without touching `$HOME` / `$1` / `${var}`).
 */
export function expandSkillMentions(text: string): string {
  const known = new Set(SKILLS().map((s) => s.label.replace(/^\$/, "")));
  if (known.size === 0) return text;
  const re = /(^|\s)\$([a-zA-Z0-9][a-zA-Z0-9_-]*(?::[a-zA-Z0-9_-]+)*)(?=\s|$|[.,!?;:])/g;
  let match: RegExpExecArray | null;
  while ((match = re.exec(text)) !== null) {
    const name = match[2];
    if (!known.has(name)) continue;
    const tokenStart = match.index + match[1].length;
    const tokenEnd = tokenStart + name.length + 1;
    const rest = (text.slice(0, tokenStart) + text.slice(tokenEnd)).trim();
    return `/skill:${name}${rest ? ` ${rest}` : ""}`;
  }
  return text;
}

export async function sendPikePrompt(rawText: string): Promise<void> {
  const trimmed = rawText.trim();
  if (!trimmed) return;
  if (trimmed === "/seed200") {
    const { seedStressMessages } = await import("../store");
    seedStressMessages(200);
    return;
  }
  const thread = activeThread();
  if (!thread) return;
  const channel = await ensurePikeSession(thread);
  if (!channel) return;

  const atts = pendingAttachments();
  pendingAttachments.set([]);
  const images = atts
    .filter(
      (a): a is typeof a & { base64: string; mimeType: string } =>
        a.kind === "image" && Boolean(a.base64) && Boolean(a.mimeType)
    )
    .map((a) => ({ data: a.base64, mime_type: a.mimeType }));

  let text = expandSkillMentions(trimmed);
  const textBlocks = atts
    .filter((a) => a.kind === "text" && Boolean(a.textContent))
    .map((a) => `<attachment name="${a.name}">\n${a.textContent}\n</attachment>`);
  const fileRefs = atts
    .filter((a) => a.kind === "file" && Boolean(a.detail))
    .map((a) => `@${a.detail}`);
  if (textBlocks.length > 0) text += `\n\n${textBlocks.join("\n\n")}`;
  if (fileRefs.length > 0) text += `\n\nAttached files: ${fileRefs.join(", ")}`;

  stickToBottom.set(true);
  try {
    if (channel.state.status === "running") {
      const delivery = thread.deliveryMode ?? "follow_up";
      if (delivery === "steer") {
        await channel.steerPrompt({ prompt: text, images });
        pushLog("pike", `Steered active run on ${thread.id}`);
      } else {
        await channel.followUpPrompt({ prompt: text, images });
        pushLog("pike", `Queued follow-up prompt on ${thread.id}`);
      }
    } else {
      await channel.submitPrompt({ prompt: text, images, rejectIfBusy: false });
      pushLog("pike", `Submitted prompt on ${thread.id}`);
    }
  } catch (err) {
    showToast(`Send failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export async function interruptPikeRun(clearUserQueue = true): Promise<void> {
  const thread = activeThread();
  if (!thread || !client) return;
  const ch = client.getSession(thread.id);
  if (!ch) return;
  try {
    await ch.interruptRun({ clearUserQueue });
    pushLog("pike", `Interrupt requested on ${thread.id}`);
  } catch (err) {
    showToast(`Stop failed: ${String(err)}`);
  }
}

export async function resumePikeRun(): Promise<void> {
  const thread = activeThread();
  if (!thread) return;
  const ch = await ensurePikeSession(thread);
  if (!ch) return;
  try {
    stickToBottom.set(true);
    await ch.resumeRun();
    pushLog("pike", `Resumed run on ${thread.id}`);
  } catch (err) {
    showToast(`Resume failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export async function clearPikeQueue(): Promise<void> {
  const thread = activeThread();
  const ch = thread && client?.getSession(thread.id);
  if (!ch) return;
  await ch.clearQueuedPrompts().catch((err) => showToast(String(err)));
}

export async function switchPikeModel(modelId: string): Promise<void> {
  const thread = activeThread();
  if (!thread) return;
  updateThread(thread.id, (t) => ({ ...t, modelId }));
  persistPrefs();
  if (transportMode() !== "pike") return;
  const ch = await ensurePikeSession(thread);
  if (!ch) return;
  try {
    await ch.switchModel(modelId);
    const avail = await ch.getAvailableThinkingLevels().catch(() => null);
    if (avail?.active_thinking_level) {
      updateThread(thread.id, (t) => ({
        ...t,
        thinkingLevel: avail.active_thinking_level as ThinkingLevel,
      }));
    }
    showToast(`Model: ${modelId}`);
  } catch (err) {
    showToast(`Model switch failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export async function setPikeThinkingLevel(level: ThinkingLevel): Promise<void> {
  const thread = activeThread();
  if (!thread) return;
  updateThread(thread.id, (t) => ({ ...t, thinkingLevel: level }));
  if (transportMode() !== "pike") return;
  const ch = await ensurePikeSession(thread);
  if (!ch) return;
  try {
    await ch.setThinkingLevel(level);
  } catch (err) {
    showToast(`Thinking level failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export async function setPikeExecutionPolicy(preset: ExecutionPolicyPreset): Promise<void> {
  const thread = activeThread();
  if (!thread) return;
  updateThread(thread.id, (t) => ({ ...t, executionPolicy: preset }));
  if (transportMode() !== "pike") return;
  const ch = await ensurePikeSession(thread);
  if (!ch) return;
  try {
    await ch.setExecutionPolicy({ preset });
    pushLog("pike", `Execution policy: ${preset}`);
  } catch (err) {
    showToast(`Policy update failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export async function setPikePlanMode(planMode: boolean): Promise<void> {
  const thread = activeThread();
  if (!thread) return;
  updateThread(thread.id, (t) => ({ ...t, planMode }));
  if (transportMode() !== "pike") return;
  const ch = await ensurePikeSession(thread);
  if (!ch) return;
  try {
    await ch.setPlanMode(planMode);
    showToast(planMode ? "Plan Mode ON (read-only ceiling)" : "Plan Mode OFF");
  } catch (err) {
    showToast(`Plan mode failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export async function compactPikeSession(instructions?: string): Promise<void> {
  const thread = activeThread();
  if (!thread || !client) return;
  const ch = await ensurePikeSession(thread);
  if (!ch) return;
  try {
    await ch.compactSession({ instructions });
    showToast("Context compaction requested");
  } catch (err) {
    showToast(`Compaction failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export async function hydratePikeHistory(): Promise<void> {
  const thread = activeThread();
  const ch = thread && client?.getSession(thread.id);
  if (!ch) return;
  try {
    const state = await ch.getHistory();
    syncPikeSessionToStore(thread.id, state);
    showToast(`Loaded ${state.records.length} records`);
  } catch (err) {
    showToast(`History load failed: ${String(err)}`);
  }
}

export async function switchPikeBranch(target: {
  recordId?: string | null;
  turnId?: string;
}): Promise<void> {
  const thread = activeThread();
  const ch = thread && client?.getSession(thread.id);
  if (!thread || !ch) return;
  try {
    stickToBottom.set(true);
    await ch.switchBranch({
      ...(target.recordId !== undefined ? { recordId: target.recordId } : {}),
      ...(target.turnId ? { turnId: target.turnId } : {}),
      stopBackgroundJobs: true,
    });
    // `branch_switched` carries lineage/cursor but not records; pull the active window
    // snapshot so the timeline reflects the rolled-back branch immediately.
    await ch.getSnapshot("active_window");
    syncPikeSessionToStore(thread.id, ch.state);
    requestGitDiffRefresh();
    showToast("Conversation branched (Pike switch_branch)");
  } catch (err) {
    showToast(`Branch switch failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export async function respondToPikeApproval(
  interaction: PikeInteractionWire,
  decision: PikeToolApprovalDecision,
  opts?: { feedback?: string }
): Promise<void> {
  const payload = interaction.payload as Record<string, unknown>;
  const result: Record<string, unknown> = { decision };
  if (opts?.feedback?.trim()) result.feedback = opts.feedback.trim();
  if (decision === "accept_for_session" && Array.isArray(payload.proposed_session_grants)) {
    result.session_grants = payload.proposed_session_grants;
  }
  await resolvePikeInteraction(interaction, result);
}

export async function respondToPikeQuestion(
  interaction: PikeInteractionWire,
  answers: PikeStructuredQuestionAnswerWire[] | null
): Promise<void> {
  const result: Record<string, unknown> = answers
    ? { outcome: "answered", answers }
    : { outcome: "cancelled" };
  await resolvePikeInteraction(interaction, result);
}

export async function respondToPikeMcpElicitation(
  interaction: PikeInteractionWire,
  action: "accept" | "decline" | "cancel",
  contentJson?: string
): Promise<void> {
  const result: Record<string, unknown> = { action };
  if (contentJson !== undefined && contentJson.trim().length > 0) {
    try {
      JSON.parse(contentJson);
    } catch {
      showToast("Elicitation content must be valid JSON");
      return;
    }
    result.content_json = contentJson;
  }
  await resolvePikeInteraction(interaction, result);
}

export async function respondToPikeMcpAuthRefresh(
  interaction: PikeInteractionWire,
  refreshed: boolean,
  headersJson?: string
): Promise<void> {
  const ch = activeThread() && client?.getSession(activeThread()!.id);
  if (!ch) return;
  const reqId = hostRequestIds.get(interaction.interaction_id);
  try {
    if (reqId && !reqId.startsWith("pending-")) {
      let headers: Record<string, string> | undefined;
      if (headersJson?.trim()) headers = JSON.parse(headersJson) as Record<string, string>;
      await ch.respondToHostRequest(
        {
          type: "host_request",
          id: reqId,
          kind: "mcp_auth_refresh",
          interaction_id: interaction.interaction_id,
          payload: interaction.payload,
        },
        refreshed ? { refreshed: true, ...(headers ? { headers } : {}) } : { refreshed: false }
      );
    }
  } catch (err) {
    showToast(`Auth refresh failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

async function resolvePikeInteraction(
  interaction: PikeInteractionWire,
  result: Record<string, unknown>
): Promise<void> {
  const thread = activeThread();
  const ch = thread && client?.getSession(thread.id);
  if (!thread || !ch) return;
  const interactionId = interaction.interaction_id;
  const reqId = hostRequestIds.get(interactionId);
  try {
    if (reqId && !reqId.startsWith("pending-")) {
      await ch.respondToHostRequest(
        {
          type: "host_request",
          id: reqId,
          kind: interaction.kind,
          interaction_id: interactionId,
          tool_call_id: interaction.tool_call_id,
          payload: interaction.payload,
        },
        result,
        { awaitSettlement: true }
      );
    } else {
      // Fallback for interactions restored from snapshot without a live host_request frame.
      await ch.resolveInteraction({
        interaction_id: interactionId,
        kind: interaction.kind,
        ...result,
      });
    }
    hostRequestIds.delete(interactionId);
    showToast("Response sent");
  } catch (err) {
    showToast(`Resolve failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

export function setPikeDeliveryMode(mode: "follow_up" | "steer"): void {
  const thread = activeThread();
  if (!thread) return;
  updateThread(thread.id, (t) => ({ ...t, deliveryMode: mode }));
}

export async function disposePikeTransport(): Promise<void> {
  intentionalClose = true;
  attachedThreadIds.clear();
  daemonConnectionState.set("connected");
  daemonDisconnectReason.set("");
  for (const off of hostRequestIds.keys()) hostRequestIds.delete(off);
  if (offFsConfigChanged) {
    offFsConfigChanged();
    offFsConfigChanged = null;
  }
  if (configRefreshTimer !== null) {
    clearTimeout(configRefreshTimer);
    configRefreshTimer = null;
  }
  const c = client;
  client = null;
  initPromise = null;
  pikeAvailable.set(false);
  if (c) await c.dispose().catch(() => {});
}
