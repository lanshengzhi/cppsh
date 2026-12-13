import {
  Icon,
  Native,
  Text,
  View,
  computed,
  effect,
  signal,
  type ElementHandle,
  type PointerEvent,
} from "cppsh";
import { loadTerminalHost, type TerminalHostModule } from "../hostModules";
import { ICONS } from "../icons";
import {
  activeThread,
  persistPrefs,
  showToast,
  terminalHeight,
  terminalOpen,
  theme,
  threadWorkspaceCwd,
  workspacePath,
} from "../store";
import { Badge, IconButton } from "../ui/primitives";

interface TerminalTab {
  id: string;
  sessionId: string;
  label: string;
  title: string;
  cwd: string;
  exited: boolean;
  exitCode: number | null;
  restartNonce: number;
  clearNonce: number;
}

const DARK_ANSI = [
  "#15161e",
  "#f7768e",
  "#9ece6a",
  "#e0af68",
  "#7aa2f7",
  "#bb9af7",
  "#7dcfff",
  "#a9b1d6",
  "#414868",
  "#f7768e",
  "#9ece6a",
  "#e0af68",
  "#7aa2f7",
  "#bb9af7",
  "#7dcfff",
  "#c0caf5",
];

const LIGHT_ANSI = [
  "#1e293b",
  "#dc2626",
  "#16a34a",
  "#ca8a04",
  "#2563eb",
  "#9333ea",
  "#0891b2",
  "#64748b",
  "#475569",
  "#ef4444",
  "#22c55e",
  "#eab308",
  "#3b82f6",
  "#a855f7",
  "#06b6d4",
  "#0f172a",
];

let nextTabSeq = 1;
const tabsByThread = signal<Record<string, TerminalTab[]>>({});
const activeTabByThread = signal<Record<string, string>>({});
const terminalHostMod = signal<TerminalHostModule | null>(null);
const terminalHostChecked = signal(false);

void loadTerminalHost().then((mod) => {
  terminalHostMod.set(mod);
  terminalHostChecked.set(true);
});

function currentThreadKey(): string {
  return activeThread()?.id || "global";
}

function currentCwd(): string {
  return threadWorkspaceCwd(activeThread()) || workspacePath() || "";
}

function ensureTabForThread(threadKey: string): TerminalTab {
  const existing = tabsByThread()[threadKey];
  if (existing && existing.length > 0) {
    const activeId = activeTabByThread()[threadKey];
    return existing.find((t) => t.id === activeId) ?? existing[0];
  }
  const seq = nextTabSeq++;
  const tab: TerminalTab = {
    id: `t${seq}`,
    sessionId: `ade:${threadKey}:${seq}`,
    label: `Shell ${seq}`,
    title: "",
    cwd: currentCwd(),
    exited: false,
    exitCode: null,
    restartNonce: 0,
    clearNonce: 0,
  };
  tabsByThread.update((map) => ({ ...map, [threadKey]: [tab] }));
  activeTabByThread.update((map) => ({ ...map, [threadKey]: tab.id }));
  return tab;
}

export function toggleTerminalDrawer(): void {
  const next = !terminalOpen();
  terminalOpen.set(next);
  if (next) {
    ensureTabForThread(currentThreadKey());
  }
  persistPrefs();
}

/** Opens the active thread's terminal drawer and runs a shell snippet directly in the PTY. */
export function runCommandInTerminal(command: string): void {
  const cleaned = command.trim();
  if (!cleaned) return;
  const mod = terminalHostMod();
  const wasOpen = terminalOpen();
  const tab = ensureTabForThread(currentThreadKey());
  if (!wasOpen) {
    terminalOpen.set(true);
    persistPrefs();
  }
  if (!mod) {
    showToast("Embedded PTY terminal requires cppsh-ade host");
    return;
  }
  const writeNow = (attemptsLeft: number) => {
    try {
      const ok = mod.write(tab.sessionId, `${cleaned}\n`);
      if (ok) {
        showToast("Sent command to terminal");
        return;
      }
    } catch {
      // Retry briefly while newly mounted <Native component="terminal"> initializes PTY
    }
    if (attemptsLeft > 0) {
      setTimeout(() => writeNow(attemptsLeft - 1), 80);
    }
  };
  setTimeout(() => writeNow(10), wasOpen ? 16 : 120);
}

function HorizontalSplitter(props: { onDelta: (dy: number) => void; onFinish: () => void }) {
  const dragging = signal(false);
  let lastY = 0;

  return (
    <View
      onPointerDown={(e: PointerEvent) => {
        e.setPointerCapture();
        dragging.set(true);
        lastY = e.clientY;
      }}
      onPointerMove={(e: PointerEvent) => {
        if (!dragging()) return;
        const dy = e.clientY - lastY;
        if (dy !== 0) {
          lastY = e.clientY;
          props.onDelta(dy);
        }
      }}
      onPointerUp={(e: PointerEvent) => {
        if (!dragging()) return;
        dragging.set(false);
        if (e.hasPointerCapture()) e.releasePointerCapture();
        props.onFinish();
      }}
      hoverStyle={{
        backgroundColor: dragging() ? theme().accent : theme().borderHover,
      }}
      style={{
        height: 5,
        backgroundColor: dragging() ? theme().accent : theme().borderSubtle,
        cursor: "row-resize",
      }}
    />
  );
}

export function TerminalDrawer() {
  const nativeRef = signal<ElementHandle | null>(null);

  const threadKey = computed(() => currentThreadKey());

  const tabs = computed<TerminalTab[]>(() => tabsByThread()[threadKey()] ?? []);

  const activeTab = computed<TerminalTab | null>(() => {
    const list = tabs();
    if (list.length === 0) return null;
    const aid = activeTabByThread()[threadKey()];
    return list.find((t) => t.id === aid) ?? list[0];
  });

  // Ensure every opened thread has at least one persistent shell tab and focus it.
  effect(() => {
    if (!terminalOpen()) return;
    const key = threadKey();
    ensureTabForThread(key);
    const activeId = activeTabByThread()[key];
    void activeId;
    setTimeout(() => {
      nativeRef()?.focus();
    }, 16);
  });

  const addTab = () => {
    const key = threadKey();
    const list = tabsByThread()[key] ?? [];
    const seq = nextTabSeq++;
    const tab: TerminalTab = {
      id: `t${seq}`,
      sessionId: `ade:${key}:${seq}`,
      label: `Shell ${list.length + 1}`,
      title: "",
      cwd: currentCwd(),
      exited: false,
      exitCode: null,
      restartNonce: 0,
      clearNonce: 0,
    };
    tabsByThread.update((map) => ({ ...map, [key]: [...(map[key] ?? []), tab] }));
    activeTabByThread.update((map) => ({ ...map, [key]: tab.id }));
  };

  const closeTab = (tab: TerminalTab) => {
    const key = threadKey();
    const mod = terminalHostMod();
    if (mod) {
      try {
        mod.close(tab.sessionId);
      } catch {
        // Ignore close errors
      }
    }
    const list = (tabsByThread()[key] ?? []).filter((t) => t.id !== tab.id);
    tabsByThread.update((map) => ({ ...map, [key]: list }));
    if (list.length === 0) {
      activeTabByThread.update((map) => {
        const next = { ...map };
        delete next[key];
        return next;
      });
      terminalOpen.set(false);
      persistPrefs();
    } else if (activeTabByThread()[key] === tab.id) {
      activeTabByThread.update((map) => ({ ...map, [key]: list[list.length - 1].id }));
    }
  };

  const patchTab = (sessionId: string, updater: (t: TerminalTab) => TerminalTab) => {
    tabsByThread.update((map) => {
      let changed = false;
      const next: Record<string, TerminalTab[]> = {};
      for (const [k, list] of Object.entries(map)) {
        next[k] = list.map((t) => {
          if (t.sessionId !== sessionId) return t;
          changed = true;
          return updater(t);
        });
      }
      return changed ? next : map;
    });
  };

  const clearActive = () => {
    const t = activeTab();
    if (!t) return;
    patchTab(t.sessionId, (cur) => ({ ...cur, clearNonce: cur.clearNonce + 1 }));
    nativeRef()?.focus();
  };

  const restartActive = () => {
    const t = activeTab();
    if (!t) return;
    const cwd = currentCwd();
    patchTab(t.sessionId, (cur) => ({
      ...cur,
      cwd: cwd || cur.cwd,
      exited: false,
      exitCode: null,
      restartNonce: cur.restartNonce + 1,
    }));
    nativeRef()?.focus();
  };

  const nativeProps = computed<Record<string, unknown>>(() => {
    const t = activeTab();
    const th = theme();
    const isDark = th.mode === "dark";
    return {
      sessionId: t?.sessionId ?? "ade:default",
      cwd: t?.cwd ?? currentCwd(),
      fontFamily: "JetBrains Mono, monospace",
      fontSize: 12,
      bg: isDark ? "#09090b" : "#fafafa",
      fg: isDark ? "#f4f4f5" : "#18181b",
      cursor: isDark ? "#b4cbff" : "#26384e",
      selectionBg: isDark ? "#273552" : "#cbdcf2",
      ansi: isDark ? DARK_ANSI : LIGHT_ANSI,
      restartNonce: t?.restartNonce ?? 0,
      clearNonce: t?.clearNonce ?? 0,
    };
  });

  const handleNativeEvent = (ev: Record<string, unknown>) => {
    const type = typeof ev.type === "string" ? ev.type : "";
    const sid = typeof ev.sessionId === "string" ? ev.sessionId : "";
    if (type === "shortcut") {
      const key = typeof ev.key === "string" ? ev.key : "";
      if (key === "ctrl+j" || key === "ctrl+`") {
        toggleTerminalDrawer();
      }
      return;
    }
    if (type === "title" && sid) {
      const title = typeof ev.title === "string" ? ev.title : "";
      patchTab(sid, (cur) => ({ ...cur, title }));
    } else if (type === "exit" && sid) {
      const code = typeof ev.exitCode === "number" ? ev.exitCode : 0;
      patchTab(sid, (cur) => ({ ...cur, exited: true, exitCode: code }));
    }
  };

  return (
    <If when={terminalOpen()}>
      <View
        style={{
          height: terminalHeight(),
          flexDirection: "column",
          backgroundColor: theme().bg,
          overflow: "hidden",
        }}
      >
        <HorizontalSplitter
          onDelta={(dy) =>
            terminalHeight.update((h) => Math.max(140, Math.min(520, Math.round(h - dy))))
          }
          onFinish={persistPrefs}
        />

        {/* Terminal Drawer Header & Tab Strip */}
        <View
          style={{
            height: 32,
            flexDirection: "row",
            alignItems: "center",
            justifyContent: "space-between",
            paddingHorizontal: 10,
            backgroundColor: theme().bgSidebar,
            borderBottomWidth: 1,
            borderBottomColor: theme().borderSubtle,
            gap: 8,
          }}
        >
          <View style={{ flexDirection: "row", alignItems: "center", gap: 4, flex: 1, overflow: "hidden" }}>
            <Icon svg={ICONS.terminal} size={13} color={theme().accentText} />
            <Each of={tabs()} key={(t) => t.id}>
              {(tab) => {
                const isActive = () => activeTab()?.id === tab().id;
                const displayTitle = () => tab().title || tab().label;
                return (
                  <View
                    onPress={() => {
                      activeTabByThread.update((m) => ({ ...m, [threadKey()]: tab().id }));
                      setTimeout(() => nativeRef()?.focus(), 16);
                    }}
                    hoverStyle={{ backgroundColor: theme().bgHover }}
                    style={{
                      flexDirection: "row",
                      alignItems: "center",
                      gap: 5,
                      paddingHorizontal: 8,
                      paddingVertical: 3,
                      borderRadius: 6,
                      backgroundColor: isActive() ? theme().bgCard : "transparent",
                      borderWidth: 1,
                      borderColor: isActive() ? theme().border : "transparent",
                      cursor: "pointer",
                      maxWidth: 210,
                    }}
                  >
                    <View
                      style={{
                        width: 6,
                        height: 6,
                        borderRadius: 3,
                        backgroundColor: tab().exited
                          ? tab().exitCode === 0
                            ? theme().textMuted
                            : theme().danger
                          : theme().success,
                      }}
                    />
                    <Text
                      numberOfLines={1}
                      ellipsizeMode="tail"
                      style={{
                        fontSize: 11,
                        fontWeight: isActive() ? 600 : 400,
                        color: isActive() ? theme().text : theme().textSecondary,
                      }}
                    >
                      {displayTitle()}
                    </Text>
                    <If when={tab().exited}>
                      <Badge
                        label={`exit ${tab().exitCode ?? 0}`}
                        tone={tab().exitCode === 0 ? "neutral" : "danger"}
                      />
                    </If>
                    <IconButton
                      svg={ICONS.close}
                      size="xs"
                      variant="ghost"
                      tooltip="Close terminal"
                      onPress={() => closeTab(tab())}
                    />
                  </View>
                );
              }}
            </Each>

            <IconButton
              svg={ICONS.plus}
              size="xs"
              variant="ghost"
              tooltip="New terminal tab"
              onPress={addTab}
            />
          </View>

          <View style={{ flexDirection: "row", alignItems: "center", gap: 4 }}>
            <Text
              numberOfLines={1}
              ellipsizeMode="tail"
              style={{ fontSize: 10, color: theme().textMuted, maxWidth: 220 }}
            >
              {activeTab()?.cwd || currentCwd() || "~"}
            </Text>
            <IconButton
              svg={ICONS.refresh}
              size="xs"
              variant="ghost"
              tooltip="Restart shell"
              onPress={restartActive}
            />
            <IconButton
              svg={ICONS.archive}
              size="xs"
              variant="ghost"
              tooltip="Clear terminal"
              onPress={clearActive}
            />
            <IconButton
              svg={ICONS.close}
              size="xs"
              variant="ghost"
              tooltip="Hide terminal (Ctrl+J)"
              onPress={toggleTerminalDrawer}
            />
          </View>
        </View>

        {/* Native PTY Terminal Surface (or graceful fallback under plain cppsh-host) */}
        <If when={terminalHostMod() !== null}>
          <Native
            ref={nativeRef}
            component="terminal"
            props={nativeProps()}
            onNativeEvent={handleNativeEvent}
            style={{ flex: 1 }}
          />
        </If>
        <If when={terminalHostChecked() && terminalHostMod() === null}>
          <View
            style={{
              flex: 1,
              alignItems: "center",
              justifyContent: "center",
              padding: 16,
              gap: 6,
            }}
          >
            <Text style={{ fontSize: 12, fontWeight: 600, color: theme().textSecondary }}>
              Embedded PTY terminal requires the cppsh-ade host binary.
            </Text>
            <Text style={{ fontSize: 11, color: theme().textMuted }}>
              Launch with ./build/release/apps/ade/cppsh-ade to use live libvterm shell sessions.
            </Text>
          </View>
        </If>
      </View>
    </If>
  );
}
