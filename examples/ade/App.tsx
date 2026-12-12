import {
  cleanup,
  Icon,
  List,
  mount,
  Selectable,
  signal,
  Text,
  View,
  type FileDropEvent,
  type KeyEvent,
  type PointerEvent,
  type ScrollEvent,
} from "cppsh";
import { Window, windowAction } from "cppsh/desktop";
import { Composer } from "./components/Composer";
import { Inspector } from "./components/Inspector";
import { MessageCard } from "./components/MessageCard";
import { Overlays } from "./components/Overlays";
import { Sidebar } from "./components/Sidebar";
import { Titlebar } from "./components/Titlebar";
import { ICONS } from "./icons";
import {
  activeThread,
  createNewThread,
  inspectorOpen,
  inspectorWidth,
  paletteOpen,
  pendingAttachments,
  persistPrefs,
  pushLog,
  showToast,
  sidebarWidth,
  statusToast,
  stickToBottom,
  theme,
} from "./store";
import { abortActiveStream, disconnectLiveSocket } from "./transport";

function PaneSplitter(props: { onDelta: (dx: number) => void; onFinish: () => void }) {
  const dragging = signal(false);
  let lastClientX = 0;

  const onPointerDown = (ev: PointerEvent) => {
    ev.setPointerCapture();
    dragging.set(true);
    lastClientX = ev.clientX;
  };

  const onPointerMove = (ev: PointerEvent) => {
    if (!dragging()) return;
    const dx = ev.clientX - lastClientX;
    lastClientX = ev.clientX;
    if (dx !== 0) props.onDelta(dx);
  };

  const onPointerUp = (ev: PointerEvent) => {
    if (!dragging()) return;
    dragging.set(false);
    if (ev.hasPointerCapture()) ev.releasePointerCapture();
    props.onFinish();
  };

  return (
    <View
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={onPointerUp}
      style={{
        width: 5,
        backgroundColor: dragging() ? theme().accent : "transparent",
        cursor: "col-resize",
      }}
    />
  );
}

function App() {
  const isMaximized = signal(false);
  let focusComposerFn: () => void = () => {};

  cleanup(() => {
    abortActiveStream();
    disconnectLiveSocket();
  });

  const handleGlobalKeyDown = (ev: KeyEvent) => {
    if ((ev.ctrl || ev.meta) && (ev.key === "k" || ev.key === "K")) {
      ev.preventDefault();
      paletteOpen.update((v) => !v);
      return;
    }
    if ((ev.ctrl || ev.meta) && (ev.key === "n" || ev.key === "N")) {
      ev.preventDefault();
      createNewThread();
      focusComposerFn();
      return;
    }
    if ((ev.ctrl || ev.meta) && (ev.key === "b" || ev.key === "B")) {
      ev.preventDefault();
      inspectorOpen.update((v) => !v);
      persistPrefs();
      return;
    }
    if (ev.key === "Escape" && !paletteOpen()) {
      abortActiveStream();
    }
  };

  const handleFileDrop = (ev: FileDropEvent) => {
    if (!ev.paths || ev.paths.length === 0) return;
    const added = ev.paths.map((p) => ({
      id: crypto.randomUUID(),
      kind: "file" as const,
      name: p.slice(p.lastIndexOf("/") + 1),
      detail: p,
    }));
    pendingAttachments.update((prev) => [...prev, ...added]);
    pushLog("desktop", `Dropped ${added.length} OS file(s) onto window`);
    showToast(`Attached ${added.length} dropped file(s)`);
  };

  const handleTimelineScroll = (ev: ScrollEvent) => {
    // Allow users to scroll up without being forced back down; re-stick near bottom.
    if (ev.y <= 8 && stickToBottom()) {
      // Near top of short list: keep sticking
      return;
    }
    if (ev.viewportHeight > 0 && ev.y > 0) {
      // Heuristic: if user scrolls upward significantly, show jump-to-bottom pill
      const messagesCount = activeThread()?.messages.length ?? 0;
      const approxTotal = messagesCount * 132;
      const nearBottom = ev.y + ev.viewportHeight >= approxTotal - 160;
      if (!nearBottom && stickToBottom()) {
        stickToBottom.set(false);
      } else if (nearBottom && !stickToBottom()) {
        stickToBottom.set(true);
      }
    }
  };

  const toggleMaximize = () => {
    const next = !isMaximized();
    isMaximized.set(next);
    void windowAction(next ? "maximize" : "unmaximize");
  };

  return (
    <Window
      id="ade-main"
      title="cppsh ADE Workbench"
      width={1260}
      height={800}
      titlebarStyle="custom"
      titlebarHeight={40}
      onKeyDown={handleGlobalKeyDown}
      onFileDrop={handleFileDrop}
    >
      <View
        style={{
          flex: 1,
          flexDirection: "column",
          backgroundColor: theme().bg,
          position: "relative",
        }}
      >
        <Titlebar isMaximized={isMaximized} onToggleMaximize={toggleMaximize} />

        {/* 3-Pane Body */}
        <View style={{ flex: 1, flexDirection: "row", overflow: "hidden" }}>
          <Sidebar />

          <PaneSplitter
            onDelta={(dx) =>
              sidebarWidth.update((w) => Math.max(190, Math.min(380, Math.round(w + dx))))
            }
            onFinish={persistPrefs}
          />

          {/* Center Timeline + Composer */}
          <View
            style={{
              flex: 1,
              flexDirection: "column",
              backgroundColor: theme().bg,
              position: "relative",
              overflow: "hidden",
            }}
          >
            {/* Active Thread Subheader */}
            <View
              style={{
                flexDirection: "row",
                alignItems: "center",
                justifyContent: "space-between",
                paddingHorizontal: 18,
                paddingVertical: 9,
                borderBottomWidth: 1,
                borderBottomColor: theme().borderSubtle,
                gap: 10,
              }}
            >
              <Text
                numberOfLines={1}
                ellipsizeMode="tail"
                style={{ fontSize: 13, fontWeight: 600, color: theme().text, flex: 1 }}
              >
                {activeThread()?.title ?? "No Active Thread"}
              </Text>
              <Text style={{ fontSize: 11, color: theme().textMuted }}>
                {activeThread()?.messages.length ?? 0} messages
              </Text>
            </View>

            {/* Variable-height Virtualized <List> inside <Selectable> */}
            <Selectable
              selectionColor={theme().selection}
              style={{ flex: 1, flexDirection: "column", overflow: "hidden" }}
            >
              <List
                data={activeThread()?.messages ?? []}
                estimatedItemHeight={132}
                overscan={6}
                stickToBottom={stickToBottom()}
                key={(m) => m.id}
                onScroll={handleTimelineScroll}
                style={{ flex: 1 }}
              >
                {(msg) => <MessageCard message={msg} />}
              </List>
            </Selectable>

            {/* Jump-to-bottom Floating Pill */}
            <If when={!stickToBottom()}>
              <View
                onPress={() => stickToBottom.set(true)}
                style={{
                  position: "absolute",
                  right: 24,
                  bottom: 136,
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 5,
                  paddingHorizontal: 12,
                  paddingVertical: 6,
                  borderRadius: 999,
                  backgroundColor: theme().accent,
                  cursor: "pointer",
                  zIndex: 10,
                }}
              >
                <Icon svg={ICONS.arrowDown} size={12} color="#ffffff" />
                <Text style={{ fontSize: 11, fontWeight: 600, color: "#ffffff" }}>
                  Follow Latest
                </Text>
              </View>
            </If>

            <Composer
              onRegisterFocus={(fn) => {
                focusComposerFn = fn;
              }}
            />
          </View>

          <If when={inspectorOpen()}>
            <PaneSplitter
              onDelta={(dx) =>
                inspectorWidth.update((w) => Math.max(240, Math.min(440, Math.round(w - dx))))
              }
              onFinish={persistPrefs}
            />
          </If>

          <If when={inspectorOpen()}>
            <Inspector />
          </If>
        </View>

        {/* Bottom Status Toast */}
        <If when={statusToast().length > 0}>
          <View
            style={{
              position: "absolute",
              right: 18,
              bottom: 18,
              paddingHorizontal: 12,
              paddingVertical: 7,
              borderRadius: 8,
              backgroundColor: theme().bgCard,
              borderWidth: 1,
              borderColor: theme().accent,
              zIndex: 40,
            }}
          >
            <Text style={{ fontSize: 12, color: theme().text }}>{statusToast()}</Text>
          </View>
        </If>

        <Overlays onFocusComposer={() => focusComposerFn()} />
      </View>
    </Window>
  );
}

mount(() => <App />);
