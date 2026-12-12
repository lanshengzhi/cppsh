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
import { Window, windowAction, type WindowBounds } from "cppsh/desktop";
import { Composer } from "./components/Composer";
import { InteractionShelf } from "./components/InteractionShelf";
import { MessageCard } from "./components/MessageCard";
import { Overlays } from "./components/Overlays";
import { RightPanel } from "./components/RightPanel";
import { Sidebar } from "./components/Sidebar";
import { Titlebar } from "./components/Titlebar";
import { buildFileAttachment } from "./hostModules";
import { ICONS } from "./icons";
import {
  disposePikeTransport,
  ensurePikeSession,
  initPikeTransport,
  openNewPikeThread,
  reconnectPikeTransport,
} from "./pike/controller";
import { isRecoveryActive, recoveryStatusLabel } from "./pike/sync";
import {
  activeThread,
  activeThreadId,
  createNewThread,
  daemonConnectionState,
  daemonDisconnectReason,
  initialWindowGeometry,
  inspectorOpen,
  inspectorWidth,
  paletteOpen,
  pendingAttachments,
  persistPrefs,
  persistWindowBounds,
  pikeAvailable,
  pikeDaemonStatus,
  pushLog,
  showToast,
  sidebarWidth,
  statusToast,
  stickToBottom,
  theme,
  transportMode,
  windowMaximized,
  workspacePath,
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
  const isMaximized = windowMaximized;
  let focusComposerFn: () => void = () => {};
  let lastAttachedThreadId = "";

  // Detect host/pike at runtime; gracefully stays in Simulator mode under plain cppsh-host.
  void initPikeTransport({ silent: true });

  cleanup(() => {
    abortActiveStream();
    disconnectLiveSocket();
    void disposePikeTransport();
  });

  const handleGlobalKeyDown = (ev: KeyEvent) => {
    if ((ev.ctrl || ev.meta) && (ev.key === "k" || ev.key === "K")) {
      ev.preventDefault();
      paletteOpen.update((v) => !v);
      return;
    }
    if ((ev.ctrl || ev.meta) && (ev.key === "n" || ev.key === "N")) {
      ev.preventDefault();
      if (transportMode() === "pike" && pikeAvailable()) {
        void openNewPikeThread(workspacePath() || undefined);
      } else {
        createNewThread({ projectPath: workspacePath() || undefined });
      }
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
    void Promise.all(ev.paths.map((p) => buildFileAttachment(p)))
      .then((added) => {
        pendingAttachments.update((prev) => [...prev, ...added]);
        pushLog("desktop", `Dropped ${added.length} OS file(s) onto window`);
        showToast(`Attached ${added.length} dropped file(s)`);
      })
      .catch((err: unknown) => showToast(`Drop attach failed: ${String(err)}`));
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

  const handleWindowBoundsChange = (bounds: WindowBounds) => {
    persistWindowBounds(bounds);
  };

  const showDaemonBanner = () =>
    transportMode() === "pike" &&
    (daemonConnectionState() !== "connected" ||
      (pikeDaemonStatus() !== null && !pikeDaemonStatus()!.running));

  const daemonBannerMessage = () => {
    if (daemonConnectionState() === "reconnecting") {
      return "Reconnecting to Pike daemon and restoring sessions…";
    }
    const reason = daemonDisconnectReason();
    return reason
      ? `Pike daemon disconnected: ${reason}`
      : "Pike daemon is not running. Running turns are paused until you reconnect.";
  };

  // Attach on thread switch in Pike mode without detaching background running sessions.
  const tid = activeThreadId();
  if (transportMode() === "pike" && pikeAvailable() && tid && tid !== lastAttachedThreadId) {
    lastAttachedThreadId = tid;
    const t = activeThread();
    if (t) void ensurePikeSession(t);
  }

  const telemetryLabel = () => {
    const tel = activeThread()?.telemetry;
    if (!tel) return "";
    const used =
      tel.usedTokens >= 1000 ? `${(tel.usedTokens / 1000).toFixed(1)}k` : String(tel.usedTokens);
    const max = tel.maxTokens
      ? tel.maxTokens >= 1000
        ? `${Math.round(tel.maxTokens / 1000)}k`
        : String(tel.maxTokens)
      : "?";
    const cost = tel.hasKnownCost ? ` · $${tel.totalCostUsd.toFixed(4)}` : "";
    return `ctx ${used}/${max}${cost}`;
  };

  return (
    <Window
      id="ade-main"
      title="cppsh ADE Workbench"
      width={initialWindowGeometry.width}
      height={initialWindowGeometry.height}
      maximized={initialWindowGeometry.maximized}
      titlebarStyle="custom"
      titlebarHeight={40}
      onKeyDown={handleGlobalKeyDown}
      onFileDrop={handleFileDrop}
      onBoundsChange={handleWindowBoundsChange}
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

        {/* Non-blocking daemon disconnect & one-click reconnect banner */}
        <If when={showDaemonBanner()}>
          <View
            style={{
              flexDirection: "row",
              alignItems: "center",
              gap: 8,
              paddingHorizontal: 14,
              paddingVertical: 7,
              backgroundColor: theme().warningSoft,
              borderBottomWidth: 1,
              borderBottomColor: theme().warning,
            }}
          >
            <Icon svg={ICONS.alert} size={13} color={theme().warning} />
            <Text
              numberOfLines={2}
              ellipsizeMode="tail"
              style={{ flex: 1, fontSize: 11, color: theme().text }}
            >
              {daemonBannerMessage()}
            </Text>
            <View
              onPress={() => {
                if (daemonConnectionState() !== "reconnecting") void reconnectPikeTransport();
              }}
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 5,
                paddingHorizontal: 10,
                paddingVertical: 4,
                borderRadius: 5,
                backgroundColor: theme().warning,
                opacity: daemonConnectionState() === "reconnecting" ? 0.7 : 1,
                cursor: "pointer",
              }}
            >
              <Icon svg={ICONS.refresh} size={11} color="#ffffff" />
              <Text style={{ fontSize: 11, fontWeight: 600, color: "#ffffff" }}>
                {daemonConnectionState() === "reconnecting" ? "Reconnecting…" : "Reconnect"}
              </Text>
            </View>
          </View>
        </If>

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
              <If when={Boolean(activeThread()?.branch)}>
                <View
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    gap: 4,
                    paddingHorizontal: 7,
                    paddingVertical: 2,
                    borderRadius: 5,
                    backgroundColor: theme().bgCardAlt,
                    borderWidth: 1,
                    borderColor: theme().borderSubtle,
                  }}
                >
                  <Icon
                    svg={activeThread()?.checkoutKind === "worktree" ? ICONS.worktree : ICONS.gitBranch}
                    size={10}
                    color={theme().accentText}
                  />
                  <Text style={{ fontSize: 10, color: theme().accentText }}>
                    {activeThread()?.branch}
                    {activeThread()?.checkoutKind === "worktree" ? " · worktree" : ""}
                  </Text>
                </View>
              </If>
              <If when={isRecoveryActive(activeThread()?.recovery)}>
                <View
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    gap: 4,
                    paddingHorizontal: 7,
                    paddingVertical: 2,
                    borderRadius: 5,
                    backgroundColor: theme().warningSoft,
                    borderWidth: 1,
                    borderColor: theme().warning,
                  }}
                >
                  <Icon svg={ICONS.refresh} size={10} color={theme().warning} />
                  <Text style={{ fontSize: 10, fontWeight: 600, color: theme().warning }}>
                    {recoveryStatusLabel(activeThread()?.recovery)}
                  </Text>
                </View>
              </If>
              <If when={telemetryLabel().length > 0}>
                <Text style={{ fontSize: 11, fontWeight: 600, color: theme().accentText }}>
                  {telemetryLabel()}
                </Text>
              </If>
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

            {/* Non-blocking inline approvals / questions / MCP elicitations */}
            <InteractionShelf />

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
            <RightPanel />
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
