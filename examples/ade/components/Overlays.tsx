import {
  computed,
  effect,
  Icon,
  Input,
  Overlay,
  Scroll,
  signal,
  Text,
  View,
  type ElementHandle,
  type KeyEvent,
} from "cppsh";
import { openFolderDialog } from "cppsh/desktop";
import { basename, exportThreadTranscript, fuzzyScore } from "../hostModules";
import { ICONS } from "../icons";
import {
  activeThread,
  activeThreadId,
  addProject,
  createNewThread,
  inspectorOpen,
  MODEL_OPTIONS,
  openRightPanel,
  paletteOpen,
  persistPrefs,
  pikeAvailable,
  selectProject,
  showToast,
  theme,
  themeOverride,
  threads,
  transportMode,
  workspacePath,
} from "../store";
import {
  openNewPikeThread,
  openNewWorktreePikeThread,
  reconnectPikeTransport,
  refreshPikeCatalog,
  setPikePlanMode,
  setPikeThinkingLevel,
  switchPikeModel,
} from "../pike/controller";
import { abortActiveStream, toggleTransportMode } from "../transport";
import { contextMenu } from "../store";
import type { CommandPaletteItem } from "../types";

interface PaletteRow extends CommandPaletteItem {
  category: "Actions" | "Models" | "Threads";
}

export function Overlays(props: { onFocusComposer: () => void }) {
  const query = signal("");
  const activeIdx = signal(0);
  const searchInputRef: { current: ElementHandle | null } = { current: null };

  const pickAndAddProject = () => {
    void openFolderDialog({ title: "Add Project Folder", defaultPath: workspacePath() || undefined })
      .then((paths) => {
        if (!paths || paths.length === 0) return;
        const entry = addProject(paths[0]);
        showToast(`Project added: ${entry.name}`);
      })
      .catch((err: unknown) => showToast(`Folder dialog failed: ${String(err)}`));
  };

  const allItems = (): PaletteRow[] => {
    const t = activeThread();
    const proj = t?.projectPath ?? workspacePath();
    const actions: PaletteRow[] = [
      {
        id: "new-thread",
        category: "Actions",
        title: "New Thread (Shared Checkout)",
        subtitle: proj ? `Create in ${basename(proj)}` : "Create a fresh Scratch session",
        shortcut: "Ctrl+N",
        run: () => {
          if (transportMode() === "pike" && pikeAvailable()) void openNewPikeThread(proj || undefined);
          else createNewThread({ projectPath: proj || undefined });
          props.onFocusComposer();
        },
      },
      {
        id: "new-worktree-thread",
        category: "Actions",
        title: "New Worktree Thread",
        subtitle: proj
          ? `Create isolated git worktree in ${basename(proj)}`
          : "Select or add a git project first",
        run: () => {
          if (!proj) {
            showToast("Add or select a project before creating a worktree");
            return;
          }
          const branch = `ade/${new Date().toISOString().slice(5, 16).replace(/[:T]/g, "-")}`;
          void openNewWorktreePikeThread(proj, branch);
        },
      },
      {
        id: "new-scratch",
        category: "Actions",
        title: "New Scratch Thread",
        subtitle: "Non-project thread outside any repository",
        run: () => {
          createNewThread({ checkoutKind: "scratch" });
          props.onFocusComposer();
        },
      },
      {
        id: "add-project",
        category: "Actions",
        title: "Add Project Folder",
        subtitle: "Register a local git repository in the sidebar",
        run: pickAndAddProject,
      },
      {
        id: "toggle-panel",
        category: "Actions",
        title: inspectorOpen() ? "Hide Right Panel" : "Show Right Panel",
        subtitle: "Toggle the Git Diff / File Preview pane",
        shortcut: "Ctrl+B",
        run: () => {
          inspectorOpen.update((v) => !v);
          persistPrefs();
        },
      },
      {
        id: "show-diff",
        category: "Actions",
        title: "Open Git Diff Panel",
        subtitle: "Uncommitted or Branch vs Base unified diff",
        run: () => openRightPanel("diff"),
      },
      {
        id: "show-preview",
        category: "Actions",
        title: "Open File Preview",
        subtitle: "Read-only workspace file preview with Open in Editor",
        run: () => openRightPanel("preview"),
      },
      {
        id: "toggle-plan",
        category: "Actions",
        title: `Toggle Plan Mode (${t?.planMode ? "ON" : "OFF"})`,
        subtitle: "Read-only planning ceiling for the active Pike session",
        run: () => void setPikePlanMode(!(t?.planMode ?? false)),
      },
      {
        id: "export-transcript",
        category: "Actions",
        title: "Export Transcript",
        subtitle: "Save active conversation as Markdown via host/fs",
        run: () => {
          if (!t) return;
          void exportThreadTranscript(t)
            .then((target) => {
              if (target) showToast(`Exported to ${target}`);
            })
            .catch((err: unknown) => showToast(`Export failed: ${String(err)}`));
        },
      },
      {
        id: "refresh-pike",
        category: "Actions",
        title: "Refresh Pike Models, Skills & Commands",
        subtitle: "Re-run probe and workspace snapshot without dropping sessions",
        run: () => void refreshPikeCatalog(),
      },
      ...(transportMode() === "pike"
        ? [
            {
              id: "reconnect-pike",
              category: "Actions" as const,
              title: "Reconnect Pike Daemon",
              subtitle: "Restart/reattach daemon connection and restore active sessions",
              run: () => void reconnectPikeTransport(),
            },
          ]
        : []),
      {
        id: "toggle-transport",
        category: "Actions",
        title: "Cycle Transport (Pike / Live WS+SSE / Simulator)",
        subtitle: "Switch backend transport mode",
        run: () => toggleTransportMode(),
      },
      {
        id: "toggle-theme",
        category: "Actions",
        title: "Switch Dark / Light Theme",
        subtitle: "Instant zero-layout visual recolor",
        run: () => {
          themeOverride.set(theme().mode === "dark" ? "light" : "dark");
          persistPrefs();
        },
      },
      {
        id: "abort-stream",
        category: "Actions",
        title: "Stop Active Run",
        subtitle: "Interrupt the active Pike turn",
        shortcut: "Esc",
        run: () => abortActiveStream(),
      },
      {
        id: "focus-composer",
        category: "Actions",
        title: "Focus Composer",
        subtitle: "Move keyboard focus to the prompt input",
        run: () => props.onFocusComposer(),
      },
    ];

    const models: PaletteRow[] = MODEL_OPTIONS().map((m) => ({
      id: `model-${m.id}`,
      category: "Models",
      title: `Switch Model: ${m.label}`,
      subtitle: `${m.id}${m.contextWindow ? ` · ${Math.round(m.contextWindow / 1000)}k ctx` : ""}`,
      run: () => {
        void switchPikeModel(m.id);
        if (m.reasoningLevels?.length && t && !m.reasoningLevels.includes(t.thinkingLevel ?? "high")) {
          void setPikeThinkingLevel(m.reasoningLevels[0]);
        }
      },
    }));

    const threadRows: PaletteRow[] = threads().map((th) => {
      const projLabel = th.projectPath ? basename(th.projectPath) : "Scratch";
      return {
        id: `thread-${th.id}`,
        category: "Threads",
        title: th.title,
        subtitle: `${projLabel} · ${th.branch}${th.checkoutKind === "worktree" ? " [worktree]" : ""} · ${th.status}`,
        shortcut: th.pinned ? "Pinned" : undefined,
        run: () => {
          activeThreadId.set(th.id);
          if (th.projectPath) selectProject(th.projectPath);
        },
      };
    });
    return [...actions, ...models, ...threadRows];
  };

  const filtered = computed<PaletteRow[]>(() => {
    const q = query().trim();
    const all = allItems();
    if (!q) {
      // Show actions first, then recent threads; keep list compact.
      return [...all.filter((i) => i.category !== "Models"), ...all.filter((i) => i.category === "Models").slice(0, 4)].slice(0, 14);
    }
    const threadList = threads();
    const scored: Array<{ row: PaletteRow; score: number; order: number }> = [];
    for (let i = 0; i < all.length; i++) {
      const row = all[i];
      let text = `${row.title} ${row.subtitle}`;
      if (row.category === "Threads") {
        const th = threadList.find((x) => `thread-${x.id}` === row.id);
        if (th) {
          text += " " + th.messages.map((m) => m.content).join(" ").slice(0, 2000);
        }
      }
      const s = fuzzyScore(text, q);
      if (s >= 0) scored.push({ row, score: s, order: i });
    }
    scored.sort((a, b) => b.score - a.score || a.order - b.order);
    return scored.slice(0, 16).map((s) => s.row);
  });

  const closePalette = () => {
    paletteOpen.set(false);
    query.set("");
    activeIdx.set(0);
  };

  effect(() => {
    if (paletteOpen()) {
      queueMicrotask(() => {
        searchInputRef.current?.focus();
      });
    }
  });

  const executeCommand = (cmd: PaletteRow) => {
    closePalette();
    cmd.run();
  };

  const handlePaletteKey = (ev: KeyEvent) => {
    const list = filtered();
    if (ev.key === "Escape") {
      ev.preventDefault();
      ev.stopPropagation();
      closePalette();
      return;
    }
    if (list.length === 0) return;
    if (ev.key === "ArrowDown") {
      ev.preventDefault();
      ev.stopPropagation();
      activeIdx.update((i) => (i + 1) % list.length);
    } else if (ev.key === "ArrowUp") {
      ev.preventDefault();
      ev.stopPropagation();
      activeIdx.update((i) => (i - 1 + list.length) % list.length);
    } else if (ev.key === "Enter") {
      ev.preventDefault();
      ev.stopPropagation();
      const chosen = list[Math.min(activeIdx(), list.length - 1)];
      if (chosen) executeCommand(chosen);
    }
  };

  return (
    <View style={{ position: "absolute", top: 0, left: 0, width: 0, height: 0 }}>
      <If when={paletteOpen()}>
        <Overlay
          modal={true}
          dismissOnOutsidePress={true}
          backdropColor={theme().bgOverlayBackdrop}
          onDismiss={closePalette}
          onKeyDown={handlePaletteKey}
          style={{ justifyContent: "flex-start", alignItems: "center", paddingTop: 64 }}
        >
          <View
            style={{
              width: 560,
              backgroundColor: theme().bgCard,
              borderRadius: 12,
              borderWidth: 1,
              borderColor: theme().border,
              overflow: "hidden",
              boxShadow: { offsetX: 0, offsetY: 16, blurRadius: 36, color: "rgba(0,0,0,0.55)" },
            }}
          >
            <View
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 8,
                paddingHorizontal: 14,
                paddingVertical: 10,
                borderBottomWidth: 1,
                borderBottomColor: theme().borderSubtle,
              }}
            >
              <Icon svg={ICONS.search} size={15} color={theme().accent} />
              <Input
                ref={searchInputRef}
                value={query()}
                placeholder="Search threads, branches, messages, models, or actions..."
                placeholderTextColor={theme().textMuted}
                caretColor={theme().caret}
                selectionColor={theme().selection}
                onChangeText={(v) => {
                  query.set(v);
                  activeIdx.set(0);
                }}
                onKeyDown={handlePaletteKey}
                style={{ flex: 1, height: 26, fontSize: 14, color: theme().text }}
              />
              <Text style={{ fontSize: 10, color: theme().textMuted }}>ESC</Text>
            </View>

            <Scroll style={{ maxHeight: 420, padding: 6 }}>
              <View style={{ gap: 2 }}>
                <If when={filtered().length === 0}>
                  <Text style={{ fontSize: 12, fontStyle: "italic", color: theme().textMuted, padding: 12 }}>
                    No matching threads, models, or actions.
                  </Text>
                </If>
                <Each of={filtered()} key={(c) => c.id}>
                  {(cmd, idx) => {
                    const active = () => idx() === activeIdx();
                    return (
                      <View
                        onPress={() => executeCommand(cmd())}
                        style={{
                          flexDirection: "row",
                          alignItems: "center",
                          justifyContent: "space-between",
                          paddingHorizontal: 10,
                          paddingVertical: 7,
                          borderRadius: 7,
                          backgroundColor: active() ? theme().bgActive : "transparent",
                          cursor: "pointer",
                          gap: 10,
                        }}
                      >
                        <View style={{ flex: 1, gap: 2 }}>
                          <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
                            <Text
                              style={{
                                fontSize: 9,
                                fontWeight: "bold",
                                color: cmd().category === "Threads" ? theme().accentText : theme().textMuted,
                              }}
                            >
                              {cmd().category === "Threads" ? "THREAD" : cmd().category === "Models" ? "MODEL" : "ACTION"}
                            </Text>
                            <Text
                              numberOfLines={1}
                              ellipsizeMode="tail"
                              style={{
                                flex: 1,
                                fontSize: 13,
                                fontWeight: active() ? 600 : 400,
                                color: active() ? theme().accentText : theme().text,
                              }}
                            >
                              {cmd().title}
                            </Text>
                          </View>
                          <Text numberOfLines={1} ellipsizeMode="tail" style={{ fontSize: 11, color: theme().textMuted }}>
                            {cmd().subtitle}
                          </Text>
                        </View>
                        <If when={Boolean(cmd().shortcut)}>
                          <Text
                            style={{
                              fontSize: 10,
                              color: theme().textSecondary,
                              backgroundColor: theme().bgHover,
                              paddingHorizontal: 6,
                              paddingVertical: 2,
                              borderRadius: 4,
                            }}
                          >
                            {cmd().shortcut ?? ""}
                          </Text>
                        </If>
                      </View>
                    );
                  }}
                </Each>
              </View>
            </Scroll>
          </View>
        </Overlay>
      </If>

      {/* Floating Right-Click Context Menu Overlay */}
      <If when={contextMenu() !== null}>
        <Overlay
          modal={false}
          dismissOnOutsidePress={true}
          backdropColor="rgba(0,0,0,0)"
          onDismiss={() => contextMenu.set(null)}
        >
          <View
            style={{
              position: "absolute",
              left: Math.max(8, Math.round(contextMenu()?.x ?? 120)),
              top: Math.max(8, Math.round(contextMenu()?.y ?? 120)),
              width: 220,
              backgroundColor: theme().bgCard,
              borderRadius: 9,
              borderWidth: 1,
              borderColor: theme().border,
              padding: 5,
              gap: 2,
              boxShadow: { offsetX: 0, offsetY: 10, blurRadius: 24, color: "rgba(0,0,0,0.45)" },
            }}
          >
            <If when={Boolean(contextMenu()?.title)}>
              <Text
                numberOfLines={1}
                ellipsizeMode="tail"
                style={{
                  fontSize: 10,
                  color: theme().textMuted,
                  paddingHorizontal: 8,
                  paddingVertical: 4,
                  borderBottomWidth: 1,
                  borderBottomColor: theme().borderSubtle,
                }}
              >
                {contextMenu()?.title ?? ""}
              </Text>
            </If>
            <Each of={contextMenu()?.actions ?? []} key={(a) => a.id}>
              {(act) => (
                <View
                  onPress={() => {
                    const fn = act().onSelect;
                    contextMenu.set(null);
                    fn();
                  }}
                  style={{ paddingHorizontal: 8, paddingVertical: 6, borderRadius: 6, cursor: "pointer" }}
                >
                  <Text style={{ fontSize: 12, color: act().danger ? theme().danger : theme().text }}>
                    {act().label}
                  </Text>
                </View>
              )}
            </Each>
          </View>
        </Overlay>
      </If>
    </View>
  );
}
