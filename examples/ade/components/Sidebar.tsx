import { Clipboard, Icon, Input, Scroll, signal, Text, View } from "cppsh";
import { openFolderDialog } from "cppsh/desktop";
import { loadGitHost } from "../hostModules";
import { ICONS } from "../icons";
import {
  ensurePikeSession,
  openNewPikeThread,
  openNewWorktreePikeThread,
  resumePikeWorkspaceSession,
  setPikeWorkspace,
} from "../pike/controller";
import {
  activeThreadId,
  addProject,
  contextMenu,
  createNewThread,
  deleteThread,
  groupThreadsByLifecycle,
  pikeAvailable,
  pikeWorkspaceSessions,
  persistPrefs,
  projects,
  pushLog,
  removeProject,
  requestWorktreeCleanup,
  selectProject,
  pendingWorktreeCleanup,
  showToast,
  sidebarWidth,
  theme,
  threadsForProject,
  togglePinThread,
  toggleProjectCollapsed,
  toggleSettleThread,
  transportMode,
  workspacePath,
} from "../store";
import type { ProjectEntry, Thread, ThreadLifecycleSection } from "../types";

function statusColor(status: Thread["status"]): string {
  const t = theme();
  if (status === "streaming") return t.accent;
  if (status === "waiting_approval") return t.warning;
  if (status === "done") return t.success;
  if (status === "error") return t.danger;
  return t.textMuted;
}

function statusBadge(status: Thread["status"]): string {
  if (status === "waiting_approval") return "NEEDS INPUT";
  if (status === "streaming") return "WORKING";
  if (status === "error") return "ERROR";
  return "";
}

function sectionColor(section: ThreadLifecycleSection): string {
  const t = theme();
  if (section === "Pinned") return t.warning;
  if (section === "Working") return t.accent;
  if (section === "Settled") return t.textMuted;
  return t.textSecondary;
}

function SmallIconButton(props: {
  svg: string;
  title: string;
  color?: string;
  onPress: () => void;
}) {
  return (
    <View
      onPress={props.onPress}
      style={{
        paddingHorizontal: 4,
        paddingVertical: 2,
        borderRadius: 4,
        backgroundColor: theme().bgCardAlt,
        cursor: "pointer",
      }}
    >
      <Icon svg={props.svg} size={11} color={props.color ?? theme().textSecondary} />
    </View>
  );
}

function ThreadRow(props: { thread: Thread; onMenu: (t: Thread, x: number, y: number) => void }) {
  const item = () => props.thread;
  const isSelected = () => item().id === activeThreadId();
  const isWorktree = () => item().checkoutKind === "worktree";
  return (
    <View
      onPress={() => {
        const t = item();
        activeThreadId.set(t.id);
        if (t.projectPath) selectProject(t.projectPath);
      }}
      onContextMenu={(ev) => props.onMenu(item(), ev.clientX, ev.clientY)}
      style={{
        paddingHorizontal: 9,
        paddingVertical: 7,
        borderRadius: 7,
        backgroundColor: isSelected() ? theme().bgActive : "transparent",
        borderLeftWidth: isSelected() ? 3 : 0,
        borderLeftColor: theme().accent,
        gap: 3,
        cursor: "pointer",
      }}
    >
      <View style={{ flexDirection: "row", alignItems: "center", gap: 5 }}>
        <Icon
          svg={
            item().status === "done"
              ? ICONS.check
              : item().status === "error"
                ? ICONS.alert
                : item().status === "waiting_approval"
                  ? ICONS.bell
                  : ICONS.spark
          }
          size={11}
          color={statusColor(item().status)}
        />
        <Text
          numberOfLines={1}
          ellipsizeMode="tail"
          style={{
            flex: 1,
            fontSize: 12,
            fontWeight: isSelected() ? 600 : 400,
            color: item().settled ? theme().textMuted : isSelected() ? theme().text : theme().textSecondary,
          }}
        >
          {item().title}
        </Text>
        <If when={statusBadge(item().status).length > 0}>
          <View
            style={{
              paddingHorizontal: 4,
              paddingVertical: 1,
              borderRadius: 3,
              backgroundColor:
                item().status === "waiting_approval" ? theme().warningSoft : theme().accentSoft,
            }}
          >
            <Text style={{ fontSize: 8, fontWeight: "bold", color: statusColor(item().status) }}>
              {statusBadge(item().status)}
            </Text>
          </View>
        </If>
        <If when={item().pinned}>
          <Icon svg={ICONS.pin} size={10} color={theme().warning} />
        </If>
      </View>

      <View
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          gap: 5,
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 4, flex: 1 }}>
          <Icon
            svg={isWorktree() ? ICONS.worktree : ICONS.gitBranch}
            size={10}
            color={isWorktree() ? theme().accent : theme().textMuted}
          />
          <Text
            numberOfLines={1}
            ellipsizeMode="middle"
            style={{ fontSize: 10, color: isWorktree() ? theme().accentText : theme().textMuted, flex: 1 }}
          >
            {item().branch}
          </Text>
          <If when={isWorktree()}>
            <Text
              style={{
                fontSize: 8,
                fontWeight: "bold",
                color: theme().accentText,
                backgroundColor: theme().accentSoft,
                paddingHorizontal: 3,
                borderRadius: 3,
              }}
            >
              WT
            </Text>
          </If>
        </View>
        <Text style={{ fontSize: 9, color: theme().textMuted }}>{item().updatedAt}</Text>
      </View>
    </View>
  );
}

function LifecycleGroups(props: {
  projectPath?: string;
  onThreadMenu: (t: Thread, x: number, y: number) => void;
}) {
  const groups = () => groupThreadsByLifecycle(threadsForProject(props.projectPath));
  return (
    <View style={{ gap: 4 }}>
      <Each of={groups()} key={(g) => g.section}>
        {(group) => (
          <View style={{ gap: 2 }}>
            <View style={{ flexDirection: "row", alignItems: "center", gap: 5, paddingHorizontal: 8, paddingTop: 4 }}>
              <View style={{ width: 4, height: 4, borderRadius: 2, backgroundColor: sectionColor(group().section) }} />
              <Text style={{ fontSize: 9, fontWeight: "bold", color: sectionColor(group().section), letterSpacing: 0.6 }}>
                {group().section.toUpperCase()} ({group().items.length})
              </Text>
            </View>
            <Each of={group().items} key={(t) => t.id}>
              {(t) => <ThreadRow thread={t()} onMenu={props.onThreadMenu} />}
            </Each>
          </View>
        )}
      </Each>
    </View>
  );
}

export function Sidebar() {
  const creatingWorktreeFor = signal<string | null>(null);
  const worktreeBranch = signal("");
  const worktreeBase = signal("");
  const removingWorktree = signal(false);

  const pickProject = () => {
    void openFolderDialog({ title: "Add Project Folder", defaultPath: workspacePath() || undefined })
      .then((paths) => {
        if (!paths || paths.length === 0) return;
        const entry = addProject(paths[0]);
        if (pikeAvailable()) void setPikeWorkspace(entry.path);
        pushLog("desktop", `Added project ${entry.path}`);
        showToast(`Project added: ${entry.name}`);
      })
      .catch((err: unknown) => showToast(`Folder dialog failed: ${String(err)}`));
  };

  const startWorktree = (project: ProjectEntry) => {
    selectProject(project.path);
    creatingWorktreeFor.set(project.path);
    worktreeBranch.set(`ade/${project.name.toLowerCase().replace(/[^a-z0-9]+/g, "-")}`);
    worktreeBase.set("");
  };

  const submitWorktree = () => {
    const proj = creatingWorktreeFor();
    if (!proj) return;
    const branch = worktreeBranch();
    const base = worktreeBase();
    creatingWorktreeFor.set(null);
    void openNewWorktreePikeThread(proj, branch, base || undefined);
  };

  const openThreadMenu = (thread: Thread, clientX: number, clientY: number) => {
    const isWorktree = thread.checkoutKind === "worktree" && Boolean(thread.worktreePath);
    contextMenu.set({
      x: clientX,
      y: clientY,
      title: thread.title,
      actions: [
        {
          id: "pin",
          label: thread.pinned ? "Unpin Thread" : "Pin Thread",
          onSelect: () => togglePinThread(thread.id),
        },
        {
          id: "settle",
          label: thread.settled ? "Unsettle (Reactivate)" : "Settle Thread",
          onSelect: () => toggleSettleThread(thread.id),
        },
        {
          id: "copy-id",
          label: "Copy Thread ID",
          onSelect: () => {
            void Clipboard.writeText(thread.id).then(() => showToast(`Copied ${thread.id}`));
          },
        },
        ...(isWorktree
          ? [
              {
                id: "remove-wt",
                label: "Remove Worktree...",
                danger: true,
                onSelect: () =>
                  requestWorktreeCleanup({
                    threadTitle: thread.title,
                    repoCwd: thread.projectPath || workspacePath(),
                    worktreePath: thread.worktreePath!,
                    branch: thread.branch,
                  }),
              },
            ]
          : []),
        {
          id: "delete",
          label: "Delete Thread",
          danger: true,
          onSelect: () => deleteThread(thread.id),
        },
      ],
    });
  };

  const openProjectMenu = (project: ProjectEntry, x: number, y: number) => {
    contextMenu.set({
      x,
      y,
      title: project.path,
      actions: [
        {
          id: "new-shared",
          label: "New Shared Thread",
          onSelect: () => {
            void openNewPikeThread(project.path);
          },
        },
        {
          id: "new-wt",
          label: "New Worktree Thread",
          onSelect: () => startWorktree(project),
        },
        {
          id: "copy-path",
          label: "Copy Project Path",
          onSelect: () => void Clipboard.writeText(project.path).then(() => showToast("Copied path")),
        },
        {
          id: "remove-proj",
          label: "Remove Project (keeps threads)",
          danger: true,
          onSelect: () => removeProject(project.path),
        },
      ],
    });
  };

  const confirmRemoveWorktree = () => {
    const req = pendingWorktreeCleanup();
    if (!req || removingWorktree()) return;
    removingWorktree.set(true);
    void loadGitHost()
      .then(async (git) => {
        if (!git) throw new Error("host/git unavailable");
        await git.worktreeRemove({ repoCwd: req.repoCwd, worktreePath: req.worktreePath, force: true });
        pendingWorktreeCleanup.set(null);
        pushLog("desktop", `Removed worktree ${req.worktreePath}`);
        showToast(`Removed worktree ${req.branch}`);
      })
      .catch((err: unknown) => showToast(`Remove worktree failed: ${String(err)}`))
      .finally(() => removingWorktree.set(false));
  };

  return (
    <View
      style={{
        width: sidebarWidth(),
        backgroundColor: theme().bgSidebar,
        borderRightWidth: 1,
        borderRightColor: theme().borderSubtle,
        flexDirection: "column",
      }}
    >
      {/* Header */}
      <View
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          paddingHorizontal: 10,
          paddingVertical: 9,
          borderBottomWidth: 1,
          borderBottomColor: theme().borderSubtle,
        }}
      >
        <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().textMuted, letterSpacing: 0.8 }}>
          PROJECTS & THREADS
        </Text>
        <View style={{ flexDirection: "row", alignItems: "center", gap: 4 }}>
          <SmallIconButton svg={ICONS.plus} title="Add Project" onPress={pickProject} />
          <View
            onPress={() => {
              if (transportMode() === "pike" && pikeAvailable()) void openNewPikeThread();
              else createNewThread({ projectPath: workspacePath() || undefined });
            }}
            style={{
              flexDirection: "row",
              alignItems: "center",
              gap: 3,
              paddingHorizontal: 7,
              paddingVertical: 3,
              borderRadius: 5,
              backgroundColor: theme().accentSoft,
              cursor: "pointer",
            }}
          >
            <Icon svg={ICONS.plus} size={10} color={theme().accentText} />
            <Text style={{ fontSize: 10, fontWeight: 600, color: theme().accentText }}>Thread</Text>
          </View>
        </View>
      </View>

      {/* Non-modal Worktree Cleanup Banner */}
      <If when={pendingWorktreeCleanup() !== null}>
        <View
          style={{
            margin: 8,
            padding: 9,
            borderRadius: 7,
            backgroundColor: theme().warningSoft,
            borderWidth: 1,
            borderColor: theme().warning,
            gap: 6,
          }}
        >
          <Text style={{ fontSize: 11, fontWeight: 600, color: theme().warning }}>
            Clean up worktree?
          </Text>
          <Text numberOfLines={2} ellipsizeMode="middle" style={{ fontSize: 10, color: theme().textSecondary }}>
            {pendingWorktreeCleanup()?.branch} · {pendingWorktreeCleanup()?.worktreePath}
          </Text>
          <View style={{ flexDirection: "row", gap: 6 }}>
            <View
              onPress={confirmRemoveWorktree}
              style={{
                paddingHorizontal: 8,
                paddingVertical: 4,
                borderRadius: 5,
                backgroundColor: theme().dangerSoft,
                borderWidth: 1,
                borderColor: theme().danger,
                cursor: "pointer",
              }}
            >
              <Text style={{ fontSize: 10, fontWeight: 600, color: theme().danger }}>
                {removingWorktree() ? "Removing..." : "Remove Worktree"}
              </Text>
            </View>
            <View
              onPress={() => pendingWorktreeCleanup.set(null)}
              style={{ paddingHorizontal: 8, paddingVertical: 4, borderRadius: 5, cursor: "pointer" }}
            >
              <Text style={{ fontSize: 10, color: theme().textSecondary }}>Keep</Text>
            </View>
          </View>
        </View>
      </If>

      <Scroll style={{ flex: 1, padding: 6, gap: 8 }}>
        <Each of={projects()} key={(p) => p.path}>
          {(proj) => {
            const isActiveProject = () => workspacePath() === proj().path;
            const threadCount = () => threadsForProject(proj().path).length;
            return (
              <View style={{ gap: 3 }}>
                <View
                  onPress={() => {
                    if (isActiveProject()) toggleProjectCollapsed(proj().path);
                    else {
                      selectProject(proj().path);
                      if (pikeAvailable()) void setPikeWorkspace(proj().path);
                    }
                  }}
                  onContextMenu={(ev) => openProjectMenu(proj(), ev.clientX, ev.clientY)}
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    gap: 5,
                    paddingHorizontal: 6,
                    paddingVertical: 6,
                    borderRadius: 6,
                    backgroundColor: isActiveProject() ? theme().bgCardAlt : "transparent",
                    cursor: "pointer",
                  }}
                >
                  <Icon
                    svg={proj().collapsed ? ICONS.chevronRight : ICONS.chevronDown}
                    size={11}
                    color={theme().textMuted}
                  />
                  <Icon svg={ICONS.folder} size={13} color={isActiveProject() ? theme().accent : theme().textSecondary} />
                  <Text
                    numberOfLines={1}
                    ellipsizeMode="middle"
                    style={{ flex: 1, fontSize: 12, fontWeight: 600, color: isActiveProject() ? theme().text : theme().textSecondary }}
                  >
                    {proj().name}
                  </Text>
                  <Text style={{ fontSize: 10, color: theme().textMuted }}>{threadCount()}</Text>
                  <SmallIconButton
                    svg={ICONS.plus}
                    title="New Shared Thread"
                    onPress={() => void openNewPikeThread(proj().path)}
                  />
                  <SmallIconButton
                    svg={ICONS.worktree}
                    title="New Worktree Thread"
                    color={theme().accentText}
                    onPress={() => startWorktree(proj())}
                  />
                </View>

                <If when={creatingWorktreeFor() === proj().path}>
                  <View
                    style={{
                      marginLeft: 14,
                      padding: 7,
                      borderRadius: 6,
                      backgroundColor: theme().bgCard,
                      borderWidth: 1,
                      borderColor: theme().accent,
                      gap: 5,
                    }}
                  >
                    <Text style={{ fontSize: 9, fontWeight: "bold", color: theme().accentText }}>
                      NEW WORKTREE · {proj().name}
                    </Text>
                    <Input
                      value={worktreeBranch()}
                      placeholder="Branch name (e.g. feat/login)"
                      placeholderTextColor={theme().textMuted}
                      caretColor={theme().caret}
                      onChangeText={worktreeBranch.set}
                      onKeyDown={(ev) => {
                        if (ev.key === "Enter") {
                          ev.preventDefault();
                          submitWorktree();
                        } else if (ev.key === "Escape") {
                          creatingWorktreeFor.set(null);
                        }
                      }}
                      style={{ fontSize: 11, color: theme().text, backgroundColor: theme().bgCode, padding: 4, borderRadius: 4 }}
                    />
                    <Input
                      value={worktreeBase()}
                      placeholder="Base ref (optional, defaults to HEAD)"
                      placeholderTextColor={theme().textMuted}
                      caretColor={theme().caret}
                      onChangeText={worktreeBase.set}
                      onKeyDown={(ev) => {
                        if (ev.key === "Enter") {
                          ev.preventDefault();
                          submitWorktree();
                        }
                      }}
                      style={{ fontSize: 10, color: theme().textSecondary, backgroundColor: theme().bgCode, padding: 4, borderRadius: 4 }}
                    />
                    <View style={{ flexDirection: "row", gap: 6 }}>
                      <View onPress={submitWorktree} style={{ paddingHorizontal: 8, paddingVertical: 3, borderRadius: 4, backgroundColor: theme().accent, cursor: "pointer" }}>
                        <Text style={{ fontSize: 10, fontWeight: 600, color: "#ffffff" }}>Create Worktree</Text>
                      </View>
                      <View onPress={() => creatingWorktreeFor.set(null)} style={{ paddingHorizontal: 8, paddingVertical: 3, borderRadius: 4, cursor: "pointer" }}>
                        <Text style={{ fontSize: 10, color: theme().textMuted }}>Cancel</Text>
                      </View>
                    </View>
                  </View>
                </If>

                <If when={!proj().collapsed}>
                  <View style={{ marginLeft: 8, gap: 4 }}>
                    <LifecycleGroups projectPath={proj().path} onThreadMenu={openThreadMenu} />

                    {/* Existing Pike CLI/TUI sessions discovered for this workspace */}
                    <If when={isActiveProject() && transportMode() === "pike" && pikeWorkspaceSessions().length > 0}>
                      <View style={{ marginTop: 4, gap: 3 }}>
                        <Text style={{ fontSize: 9, fontWeight: "bold", color: theme().textMuted, letterSpacing: 0.5, paddingHorizontal: 8 }}>
                          PIKE SESSIONS ({pikeWorkspaceSessions().length})
                        </Text>
                        <Each of={pikeWorkspaceSessions().slice(0, 8)} key={(s) => s.session_id}>
                          {(s) => (
                            <View
                              onPress={() => void resumePikeWorkspaceSession(s().session_id)}
                              style={{
                                paddingHorizontal: 8,
                                paddingVertical: 5,
                                borderRadius: 6,
                                backgroundColor: theme().bgCardAlt,
                                borderWidth: 1,
                                borderColor: theme().borderSubtle,
                                gap: 1,
                                cursor: "pointer",
                              }}
                            >
                              <View style={{ flexDirection: "row", alignItems: "center", gap: 4 }}>
                                <Icon svg={s().is_streaming ? ICONS.terminal : ICONS.spark} size={10} color={s().is_streaming ? theme().accent : theme().textMuted} />
                                <Text numberOfLines={1} ellipsizeMode="tail" style={{ fontSize: 11, color: theme().textSecondary, flex: 1 }}>
                                  {s().title}
                                </Text>
                              </View>
                              <Text style={{ fontSize: 9, color: theme().textMuted }}>
                                {s().message_count} msgs · {s().hosted ? "hosted" : "on disk"} · resume
                              </Text>
                            </View>
                          )}
                        </Each>
                      </View>
                    </If>
                  </View>
                </If>
              </View>
            );
          }}
        </Each>

        {/* Scratch bucket for non-project threads */}
        <View style={{ gap: 3, marginTop: 4 }}>
          <View
            style={{
              flexDirection: "row",
              alignItems: "center",
              gap: 5,
              paddingHorizontal: 6,
              paddingVertical: 5,
              borderRadius: 6,
              backgroundColor: theme().bgCardAlt,
            }}
          >
            <Icon svg={ICONS.terminal} size={12} color={theme().textMuted} />
            <Text style={{ flex: 1, fontSize: 11, fontWeight: 600, color: theme().textSecondary }}>
              Scratch ({threadsForProject(undefined).length})
            </Text>
            <SmallIconButton
              svg={ICONS.plus}
              title="New Scratch Thread"
              onPress={() => {
                const t = createNewThread({ checkoutKind: "scratch" });
                if (transportMode() === "pike" && pikeAvailable()) void ensurePikeSession(t);
              }}
            />
          </View>
          <View style={{ marginLeft: 8 }}>
            <LifecycleGroups projectPath={undefined} onThreadMenu={openThreadMenu} />
          </View>
        </View>
      </Scroll>

      <View
        style={{
          paddingHorizontal: 10,
          paddingVertical: 7,
          borderTopWidth: 1,
          borderTopColor: theme().borderSubtle,
        }}
      >
        <Text style={{ fontSize: 10, color: theme().textMuted }}>
          Right-click thread/project · Ctrl+K search
        </Text>
      </View>
    </View>
  );
}
