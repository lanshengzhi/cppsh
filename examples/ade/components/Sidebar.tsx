import { Clipboard, Icon, Input, Scroll, signal, Text, View } from "cppsh";
import { openFolderDialog, popupMenu, type MenuItem } from "cppsh/desktop";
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
  createNewThread,
  deleteThread,
  groupThreadsByLifecycle,
  paletteOpen,
  pendingWorktreeCleanup,
  pikeAvailable,
  pikeDaemonStatus,
  pikeError,
  pikeWorkspaceSessions,
  projects,
  pushLog,
  removeProject,
  requestWorktreeCleanup,
  selectProject,
  showToast,
  sidebarWidth,
  theme,
  threadsForProject,
  togglePinThread,
  toggleProjectCollapsed,
  toggleSettleThread,
  transportMode,
  unreadThreadIds,
  workspacePath,
  wsConnected,
} from "../store";
import { toggleTransportMode } from "../transport";
import type { ProjectEntry, Thread, ThreadLifecycleSection } from "../types";
import { Button, IconButton, Kbd } from "../ui/primitives";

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
      hoverStyle={{
        backgroundColor: isSelected() ? theme().bgActiveHover : theme().bgHover,
      }}
      activeStyle={{
        backgroundColor: isSelected() ? theme().bgActiveHover : theme().bgPressed,
      }}
      style={{
        paddingHorizontal: 9,
        paddingVertical: 7,
        borderRadius: 8,
        backgroundColor: isSelected() ? theme().bgActive : "transparent",
        borderWidth: isSelected() && theme().mode === "light" ? 1 : 0,
        borderColor: theme().border,
        gap: 3,
        transition: "background-color 110ms ease-out",
        cursor: "pointer",
      }}
    >
      <View style={{ flexDirection: "row", alignItems: "center", gap: 7 }}>
        <View
          style={{
            width: 6,
            height: 6,
            borderRadius: 3,
            backgroundColor: statusColor(item().status),
          }}
        />
        <Text
          numberOfLines={1}
          ellipsizeMode="tail"
          style={{
            flex: 1,
            fontSize: 12.5,
            fontWeight: isSelected() ? 600 : 400,
            color: item().settled ? theme().textMuted : isSelected() ? theme().text : theme().textSecondary,
          }}
        >
          {item().title}
        </Text>
        <If when={statusBadge(item().status).length > 0}>
          <View
            style={{
              paddingHorizontal: 5,
              paddingVertical: 1,
              borderRadius: 999,
              backgroundColor:
                item().status === "waiting_approval" ? theme().warningSoft : theme().accentSoft,
            }}
          >
            <Text style={{ fontSize: 8.5, fontWeight: 600, color: statusColor(item().status) }}>
              {statusBadge(item().status)}
            </Text>
          </View>
        </If>
        <If when={unreadThreadIds().has(item().id) && !isSelected()}>
          <View
            tooltip="Finished in background"
            style={{
              width: 7,
              height: 7,
              borderRadius: 4,
              backgroundColor: theme().accent,
            }}
          />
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
          paddingLeft: 13,
          gap: 5,
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 4, flex: 1 }}>
          <Icon
            svg={isWorktree() ? ICONS.worktree : ICONS.gitBranch}
            size={10}
            color={isWorktree() ? theme().accentText : theme().textTertiary}
          />
          <Text
            numberOfLines={1}
            ellipsizeMode="middle"
            style={{ fontSize: 10.5, color: isWorktree() ? theme().accentText : theme().textMuted, flex: 1 }}
          >
            {item().branch}
          </Text>
        </View>
        <Text style={{ fontSize: 10, fontVariant: "tabular-nums", color: theme().textTertiary }}>
          {item().updatedAt}
        </Text>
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
    <View animateLayout={{ duration: 150, easing: "ease-out" }} style={{ gap: 4 }}>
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
    const items: MenuItem[] = [
      {
        id: "pin",
        label: "Pinned",
        checked: thread.pinned,
        onSelect: () => togglePinThread(thread.id),
      },
      {
        id: "settle",
        label: "Settled",
        checked: Boolean(thread.settled),
        onSelect: () => toggleSettleThread(thread.id),
      },
      { type: "separator" },
      {
        id: "copy-sub",
        label: "Copy",
        submenu: [
          {
            id: "copy-id",
            label: "Thread ID",
            onSelect: () => {
              void Clipboard.writeText(thread.id).then(() => showToast(`Copied ${thread.id}`));
            },
          },
          ...(thread.branch
            ? [
                {
                  id: "copy-branch",
                  label: "Branch Name",
                  onSelect: () => {
                    void Clipboard.writeText(thread.branch).then(() =>
                      showToast(`Copied ${thread.branch}`)
                    );
                  },
                },
              ]
            : []),
          ...(thread.worktreePath || thread.projectPath
            ? [
                {
                  id: "copy-cwd",
                  label: "Workspace Path",
                  onSelect: () => {
                    const p = thread.worktreePath ?? thread.projectPath ?? "";
                    void Clipboard.writeText(p).then(() => showToast("Copied path"));
                  },
                },
              ]
            : []),
        ],
      },
      { type: "separator" },
    ];
    if (isWorktree) {
      items.push({
        id: "remove-wt",
        label: "Remove Worktree…",
        onSelect: () =>
          requestWorktreeCleanup({
            threadTitle: thread.title,
            repoCwd: thread.projectPath || workspacePath(),
            worktreePath: thread.worktreePath!,
            branch: thread.branch,
          }),
      });
    }
    items.push({
      id: "delete",
      label: "Delete Thread",
      onSelect: () => deleteThread(thread.id),
    });
    popupMenu({ x: clientX, y: clientY, items });
  };

  const openProjectMenu = (project: ProjectEntry, x: number, y: number) => {
    popupMenu({
      x,
      y,
      items: [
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
        { type: "separator" },
        {
          id: "copy-path",
          label: "Copy Project Path",
          onSelect: () =>
            void Clipboard.writeText(project.path).then(() => showToast("Copied path")),
        },
        { type: "separator" },
        {
          id: "remove-proj",
          label: "Remove Project (Keep Threads)",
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
      {/* Sidebar Chrome Header (t3code style: brand + New Thread + Quick Search) */}
      <View
        style={{
          paddingHorizontal: 10,
          paddingTop: 10,
          paddingBottom: 8,
          gap: 8,
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", justifyContent: "space-between" }}>
          <View style={{ flexDirection: "row", alignItems: "center", gap: 6, paddingLeft: 2 }}>
            <Icon svg={ICONS.spark} size={14} color={theme().accent} />
            <Text style={{ fontSize: 12.5, fontWeight: 700, color: theme().text, letterSpacing: 0.2 }}>
              cppsh ADE
            </Text>
          </View>
          <View style={{ flexDirection: "row", alignItems: "center", gap: 3 }}>
            <IconButton
              svg={ICONS.folder}
              size="xs"
              variant="ghost"
              tooltip="Add project folder"
              onPress={pickProject}
            />
            <IconButton
              svg={ICONS.plus}
              size="xs"
              variant="surface"
              tooltip="New thread (Ctrl+N)"
              onPress={() => {
                if (transportMode() === "pike" && pikeAvailable()) void openNewPikeThread();
                else createNewThread({ projectPath: workspacePath() || undefined });
              }}
            />
          </View>
        </View>

        <View
          onPress={() => paletteOpen.set(true)}
          hoverStyle={{ backgroundColor: theme().bgHover, borderColor: theme().borderHover }}
          activeStyle={{ backgroundColor: theme().bgPressed }}
          style={{
            flexDirection: "row",
            alignItems: "center",
            justifyContent: "space-between",
            paddingHorizontal: 9,
            paddingVertical: 6,
            borderRadius: 8,
            backgroundColor: theme().bgCard,
            borderWidth: 1,
            borderColor: theme().borderSubtle,
            cursor: "pointer",
            transition: "background-color 110ms ease-out, border-color 110ms ease-out",
          }}
        >
          <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
            <Icon svg={ICONS.search} size={12} color={theme().textMuted} />
            <Text style={{ fontSize: 11.5, color: theme().textMuted }}>Search…</Text>
          </View>
          <Kbd label="Ctrl+K" />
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
            <Button
              variant="danger"
              size="xs"
              disabled={removingWorktree()}
              label={removingWorktree() ? "Removing..." : "Remove Worktree"}
              onPress={confirmRemoveWorktree}
            />
            <Button
              variant="ghost"
              size="xs"
              label="Keep"
              onPress={() => pendingWorktreeCleanup.set(null)}
            />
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
                  hoverStyle={{ backgroundColor: theme().bgHover }}
                  activeStyle={{ backgroundColor: theme().bgPressed }}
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
                  <IconButton
                    svg={ICONS.plus}
                    size="xs"
                    variant="ghost"
                    onPress={() => void openNewPikeThread(proj().path)}
                  />
                  <IconButton
                    svg={ICONS.worktree}
                    size="xs"
                    variant="ghost"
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
                      <Button variant="primary" size="xs" label="Create Worktree" onPress={submitWorktree} />
                      <Button variant="ghost" size="xs" label="Cancel" onPress={() => creatingWorktreeFor.set(null)} />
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
                              hoverStyle={{
                                backgroundColor: theme().bgHover,
                                borderColor: theme().borderHover,
                              }}
                              activeStyle={{ backgroundColor: theme().bgPressed }}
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
            <IconButton
              svg={ICONS.plus}
              size="xs"
              variant="ghost"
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

      {/* Quiet Sidebar Footer: Live Transport Status + Add Project */}
      <View
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          paddingHorizontal: 10,
          paddingVertical: 8,
          borderTopWidth: 1,
          borderTopColor: theme().borderSubtle,
          gap: 6,
        }}
      >
        <View
          onPress={toggleTransportMode}
          tooltip={{ content: "Switch runtime transport (Pike / Live / Simulator)", placement: "top" }}
          hoverStyle={{ backgroundColor: theme().bgHover }}
          activeStyle={{ backgroundColor: theme().bgPressed }}
          style={{
            flexDirection: "row",
            alignItems: "center",
            gap: 6,
            paddingHorizontal: 7,
            paddingVertical: 4,
            borderRadius: 7,
            cursor: "pointer",
            flex: 1,
            transition: "background-color 110ms ease-out",
          }}
        >
          <View
            style={{
              width: 7,
              height: 7,
              borderRadius: 4,
              backgroundColor:
                transportMode() === "pike"
                  ? pikeDaemonStatus()?.running
                    ? theme().success
                    : theme().danger
                  : transportMode() === "live"
                    ? wsConnected()
                      ? theme().success
                      : theme().warning
                    : theme().accent,
            }}
          />
          <Text
            numberOfLines={1}
            ellipsizeMode="tail"
            style={{ fontSize: 11, fontWeight: 500, color: theme().textSecondary, flex: 1 }}
          >
            {transportMode() === "pike"
              ? pikeDaemonStatus()?.running
                ? `Pike ${pikeDaemonStatus()?.managed ? "Daemon" : "External"}`
                : "Pike Offline"
              : transportMode() === "live"
                ? wsConnected()
                  ? "Live WS+SSE"
                  : "Live (Offline)"
                : pikeError()
                  ? "Simulator"
                  : "Simulator"}
          </Text>
        </View>

        <IconButton
          svg={ICONS.plus}
          size="xs"
          variant="ghost"
          tooltip={{ content: "Add project folder", placement: "top" }}
          onPress={pickProject}
        />
      </View>
    </View>
  );
}
