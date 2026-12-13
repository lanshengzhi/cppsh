import {
  cleanup,
  Clipboard,
  Icon,
  List,
  mount,
  Selectable,
  Selection,
  signal,
  Text,
  View,
  windowSize,
  type FileDropEvent,
  type KeyEvent,
  type PointerEvent,
  type ScrollEvent,
  type SelectionChangeEvent,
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
  composerText,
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
import { Badge, Button } from "./ui/primitives";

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
      hoverStyle={{
        backgroundColor: dragging() ? theme().accent : theme().borderHover,
      }}
      style={{
        width: 5,
        backgroundColor: dragging() ? theme().accent : "transparent",
        cursor: "col-resize",
      }}
    />
  );
}

function formatBlockquote(raw: string): string {
  return raw
    .trim()
    .split("\n")
    .map((line) => `> ${line}`)
    .join("\n");
}

function App() {
  const isMaximized = windowMaximized;
  const activeSelection = signal<SelectionChangeEvent | null>(null);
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
      if (activeSelection()) {
        Selection.clear();
        activeSelection.set(null);
        return;
      }
      abortActiveStream();
    }
  };

  const handleTimelineSelection = (ev: SelectionChangeEvent) => {
    if (!ev.dragging && ev.text.trim().length > 0 && ev.bounds) {
      activeSelection.set(ev);
    } else {
      activeSelection.set(null);
    }
  };

  const applySelectionToComposer = (suffix: string) => {
    const sel = activeSelection();
    if (!sel) return;
    const block = `${formatBlockquote(sel.text)}\n\n${suffix}`;
    composerText.update((prev) =>
      prev.trim().length > 0 ? `${prev.trimEnd()}\n\n${block}` : block
    );
    Selection.clear();
    activeSelection.set(null);
    focusComposerFn();
  };

  const selectionToolbarPos = () => {
    const sel = activeSelection();
    if (!sel?.bounds) return { left: 0, top: 0 };
    const toolbarW = 216;
    const toolbarH = 34;
    const vw = windowSize().width || 1200;
    const vh = windowSize().height || 800;
    const rawLeft = sel.bounds.x + sel.bounds.width * 0.5 - toolbarW * 0.5;
    const left = Math.max(12, Math.min(vw - toolbarW - 12, Math.round(rawLeft)));
    const above = sel.bounds.y - toolbarH - 8;
    const below = sel.bounds.y + sel.bounds.height + 8;
    const top = above >= 48 ? Math.round(above) : Math.min(vh - toolbarH - 12, Math.round(below));
    return { left, top };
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
            <Button
              variant="warning"
              size="xs"
              icon={ICONS.refresh}
              disabled={daemonConnectionState() === "reconnecting"}
              label={daemonConnectionState() === "reconnecting" ? "Reconnecting…" : "Reconnect"}
              onPress={() => {
                if (daemonConnectionState() !== "reconnecting") void reconnectPikeTransport();
              }}
            />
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
                <Badge
                  tone={activeThread()?.checkoutKind === "worktree" ? "accent" : "neutral"}
                  icon={activeThread()?.checkoutKind === "worktree" ? ICONS.worktree : ICONS.gitBranch}
                  label={`${activeThread()?.branch ?? ""}${activeThread()?.checkoutKind === "worktree" ? " · worktree" : ""}`}
                />
              </If>
              <If when={isRecoveryActive(activeThread()?.recovery)}>
                <Badge
                  tone="warning"
                  icon={ICONS.refresh}
                  label={recoveryStatusLabel(activeThread()?.recovery)}
                />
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
              onSelectionChange={handleTimelineSelection}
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
              <Button
                variant="primary"
                size="sm"
                pill={true}
                icon={ICONS.arrowDown}
                label="Follow Latest"
                onPress={() => stickToBottom.set(true)}
                style={{
                  position: "absolute",
                  right: 24,
                  bottom: 136,
                  zIndex: 10,
                  boxShadow: theme().shadowPopover,
                }}
              />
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

        {/* Floating Selection Action Toolbar (Copy / Quote / Ask) */}
        <If when={activeSelection() !== null}>
          <View
            style={{
              position: "absolute",
              left: selectionToolbarPos().left,
              top: selectionToolbarPos().top,
              flexDirection: "row",
              alignItems: "center",
              gap: 3,
              padding: 4,
              borderRadius: 8,
              backgroundColor: theme().bgCard,
              borderWidth: 1,
              borderColor: theme().border,
              boxShadow: theme().shadowPopover,
              zIndex: 38,
            }}
          >
            <Button
              variant="ghost"
              size="xs"
              icon={ICONS.copy}
              label="Copy"
              onPress={() => {
                const text = activeSelection()?.text ?? "";
                if (!text) return;
                void Clipboard.writeText(text).then(() =>
                  showToast(`Copied ${text.length} selected chars`)
                );
                Selection.clear();
                activeSelection.set(null);
              }}
            />
            <View style={{ width: 1, height: 14, backgroundColor: theme().borderSubtle }} />
            <Button
              variant="ghost"
              size="xs"
              icon={ICONS.quote}
              label="Quote"
              onPress={() => applySelectionToComposer("")}
            />
            <Button
              variant="soft"
              size="xs"
              icon={ICONS.spark}
              label="Ask"
              onPress={() => applySelectionToComposer("Explain / review this: ")}
            />
          </View>
        </If>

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
              boxShadow: theme().shadowPopover,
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
