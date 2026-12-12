import {
  computed,
  effect,
  Icon,
  Input,
  Overlay,
  signal,
  Text,
  View,
  type ElementHandle,
  type KeyEvent,
} from "cppsh";
import { ICONS } from "../icons";
import {
  contextMenu,
  createNewThread,
  inspectorOpen,
  paletteOpen,
  persistPrefs,
  seedStressMessages,
  theme,
  themeOverride,
} from "../store";
import { abortActiveStream, toggleTransportMode } from "../transport";
import type { CommandPaletteItem } from "../types";

export function Overlays(props: { onFocusComposer: () => void }) {
  const query = signal("");
  const activeIdx = signal(0);
  const searchInputRef: { current: ElementHandle | null } = { current: null };

  const allCommands = (): CommandPaletteItem[] => [
    {
      id: "new-thread",
      title: "New Agent Thread",
      subtitle: "Create a fresh session in the sidebar",
      shortcut: "Ctrl+N",
      run: () => {
        createNewThread();
        props.onFocusComposer();
      },
    },
    {
      id: "toggle-transport",
      title: "Toggle Simulator / Live WS+SSE Mode",
      subtitle: "Connect to bun examples/ade/server.ts or switch offline",
      run: () => toggleTransportMode(),
    },
    {
      id: "seed-200",
      title: "Seed 200 Variable-Height Messages",
      subtitle: "Stress test virtualized <List estimatedItemHeight stickToBottom />",
      run: () => seedStressMessages(200),
    },
    {
      id: "toggle-inspector",
      title: "Toggle Right Inspector Pane",
      subtitle: "Show or hide Diff summary & Transport log",
      shortcut: "Ctrl+B",
      run: () => {
        inspectorOpen.update((v) => !v);
        persistPrefs();
      },
    },
    {
      id: "toggle-theme",
      title: "Switch Dark / Light Theme",
      subtitle: "Instant zero-layout visual recolor",
      run: () => {
        themeOverride.set(theme().mode === "dark" ? "light" : "dark");
        persistPrefs();
      },
    },
    {
      id: "abort-stream",
      title: "Stop Active Stream",
      subtitle: "Trigger AbortController cancellation",
      shortcut: "Esc",
      run: () => abortActiveStream(),
    },
    {
      id: "focus-composer",
      title: "Focus Multiline Composer",
      subtitle: "Move keyboard focus to the prompt input",
      run: () => props.onFocusComposer(),
    },
  ];

  const filtered = computed(() => {
    const q = query().trim().toLowerCase();
    const list = allCommands();
    if (!q) return list;
    return list.filter(
      (c) => c.title.toLowerCase().includes(q) || c.subtitle.toLowerCase().includes(q)
    );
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

  const executeCommand = (cmd: CommandPaletteItem) => {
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
      {/* Modal Command Palette Overlay (Focus-Trapped) */}
      <If when={paletteOpen()}>
        <Overlay
          modal={true}
          dismissOnOutsidePress={true}
          backdropColor={theme().bgOverlayBackdrop}
          onDismiss={closePalette}
          onKeyDown={handlePaletteKey}
          style={{ justifyContent: "flex-start", alignItems: "center", paddingTop: 72 }}
        >
          <View
            style={{
              width: 520,
              backgroundColor: theme().bgCard,
              borderRadius: 12,
              borderWidth: 1,
              borderColor: theme().border,
              overflow: "hidden",
              boxShadow: {
                offsetX: 0,
                offsetY: 16,
                blurRadius: 36,
                color: "rgba(0,0,0,0.55)",
              },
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
                placeholder="Type a command (e.g. 'seed', 'live', 'theme')..."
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

            <View style={{ padding: 6, gap: 2 }}>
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
                        paddingVertical: 8,
                        borderRadius: 7,
                        backgroundColor: active() ? theme().bgActive : "transparent",
                        cursor: "pointer",
                        gap: 10,
                      }}
                    >
                      <View style={{ flex: 1, gap: 2 }}>
                        <Text
                          style={{
                            fontSize: 13,
                            fontWeight: active() ? 600 : 400,
                            color: active() ? theme().accentText : theme().text,
                          }}
                        >
                          {cmd().title}
                        </Text>
                        <Text style={{ fontSize: 11, color: theme().textMuted }}>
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
              width: 210,
              backgroundColor: theme().bgCard,
              borderRadius: 9,
              borderWidth: 1,
              borderColor: theme().border,
              padding: 5,
              gap: 2,
              boxShadow: {
                offsetX: 0,
                offsetY: 10,
                blurRadius: 24,
                color: "rgba(0,0,0,0.45)",
              },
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
                  style={{
                    paddingHorizontal: 8,
                    paddingVertical: 6,
                    borderRadius: 6,
                    cursor: "pointer",
                  }}
                >
                  <Text
                    style={{
                      fontSize: 12,
                      color: act().danger ? theme().danger : theme().text,
                    }}
                  >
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
