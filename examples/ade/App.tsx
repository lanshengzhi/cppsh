import {
  cleanup,
  Clipboard,
  computed,
  effect,
  FocusScope,
  Icon,
  Input,
  List,
  mount,
  registerKeymap,
  Selectable,
  Selection,
  signal,
  Text,
  View,
  windowSize,
  type ElementHandle,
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
import { TerminalDrawer, toggleTerminalDrawer } from "./components/TerminalDrawer";
import { TimelineMinimap } from "./components/TimelineMinimap";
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
import {
  activeThread,
  activeThreadId,
  composerFocused,
  composerText,
  createNewThread,
  daemonConnectionState,
  daemonDisconnectReason,
  initialWindowGeometry,
  inspectorOpen,
  inspectorWidth,
  jumpToThreadIndex,
  paletteOpen,
  pendingAttachments,
  persistPrefs,
  persistWindowBounds,
  pikeAvailable,
  pikeDaemonStatus,
  pushLog,
  recordActiveDraftText,
  shortcutsHelpOpen,
  showToast,
  sidebarOpen,
  sidebarWidth,
  statusToast,
  stepActiveThread,
  stickToBottom,
  theme,
  transportMode,
  windowMaximized,
  workspacePath,
} from "./store";
import { abortActiveStream, disconnectLiveSocket } from "./transport";
import { Badge, Button, IconButton } from "./ui/primitives";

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
  const timelineListRef = signal<ElementHandle | null>(null);
  const timelineScrollRatio = signal(1);
  const findOpen = signal(false);
  const findQuery = signal("");
  const findCursor = signal(0);
  const findInputRef = signal<ElementHandle | null>(null);
  const scrollPosByThread = new Map<string, { y: number; atBottom: boolean }>();
  let focusComposerFn: () => void = () => {};
  let lastAttachedThreadId = "";
  let lastRestoredThreadId = "";

  // Detect host/pike at runtime; gracefully stays in Simulator mode under plain cppsh-host.
  void initPikeTransport({ silent: true });

  cleanup(() => {
    abortActiveStream();
    disconnectLiveSocket();
    void disposePikeTransport();
  });

  // Declarative app-level keymap (automatically cleaned up with App owner; respects editing vs notEditing).
  registerKeymap([
    {
      keys: "mod+k",
      when: "always",
      handler: () => paletteOpen.update((v) => !v),
    },
    {
      keys: "mod+n",
      when: "always",
      handler: () => {
        if (transportMode() === "pike" && pikeAvailable()) {
          void openNewPikeThread(workspacePath() || undefined);
        } else {
          createNewThread({ projectPath: workspacePath() || undefined });
        }
        focusComposerFn();
      },
    },
    {
      keys: "mod+f",
      when: "always",
      handler: () => {
        findOpen.set(true);
        queueMicrotask(() => findInputRef()?.focus());
      },
    },
    {
      keys: "mod+b",
      when: "always",
      handler: () => {
        inspectorOpen.update((v) => !v);
        persistPrefs();
      },
    },
    {
      keys: "mod+shift+b",
      when: "always",
      handler: () => {
        sidebarOpen.update((v) => !v);
        persistPrefs();
      },
    },
    {
      keys: "mod+j",
      when: "always",
      handler: () => toggleTerminalDrawer(),
    },
    {
      keys: "ctrl+`",
      when: "always",
      handler: () => toggleTerminalDrawer(),
    },
    {
      keys: "mod+/",
      when: "always",
      handler: () => shortcutsHelpOpen.update((v) => !v),
    },
    {
      keys: "alt+arrowup",
      when: "always",
      handler: () => stepActiveThread(-1),
    },
    {
      keys: "alt+arrowdown",
      when: "always",
      handler: () => stepActiveThread(1),
    },
    ...([1, 2, 3, 4, 5, 6, 7, 8, 9] as const).map((n) => ({
      keys: `mod+${n}`,
      when: "always" as const,
      handler: () => jumpToThreadIndex(n - 1),
    })),
    {
      keys: "/",
      when: "notEditing",
      handler: () => focusComposerFn(),
    },
    {
      keys: "escape",
      when: "always",
      preventDefault: false,
      handler: () => {
        if (shortcutsHelpOpen()) {
          shortcutsHelpOpen.set(false);
          return;
        }
        if (paletteOpen()) return;
        if (findOpen()) {
          findOpen.set(false);
          findQuery.set("");
          findCursor.set(0);
          return;
        }
        if (activeSelection()) {
          Selection.clear();
          activeSelection.set(null);
          return;
        }
        abortActiveStream();
      },
    },
  ]);

  const findMatches = computed<number[]>(() => {
    const q = findQuery().trim().toLowerCase();
    if (!q) return [];
    const msgs = activeThread()?.messages ?? [];
    const hits: number[] = [];
    for (let i = 0; i < msgs.length; i++) {
      const m = msgs[i];
      const hay =
        `${m.content}\n${m.reasoning ?? ""}\n${m.proposedPlan?.markdown ?? ""}\n` +
        (m.toolCalls ?? []).map((tc) => `${tc.name} ${tc.args} ${tc.output}`).join("\n");
      if (hay.toLowerCase().includes(q)) hits.push(i);
    }
    return hits;
  });

  const jumpToFindMatch = (matchIdx: number) => {
    const hits = findMatches();
    if (hits.length === 0) return;
    const wrapped = ((matchIdx % hits.length) + hits.length) % hits.length;
    findCursor.set(wrapped);
    const msgIdx = hits[wrapped];
    stickToBottom.set(false);
    timelineListRef()?.scrollToIndex({ index: msgIdx, align: "center", animated: true });
  };

  const handleFindKeyDown = (ev: KeyEvent) => {
    if (ev.key === "Escape") {
      ev.preventDefault();
      ev.stopPropagation();
      findOpen.set(false);
      findQuery.set("");
      findCursor.set(0);
      focusComposerFn();
    } else if (ev.key === "Enter") {
      ev.preventDefault();
      ev.stopPropagation();
      jumpToFindMatch(findCursor() + (ev.shift ? -1 : 1));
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
    const tid = activeThreadId();
    if (ev.viewportHeight <= 0 || ev.contentHeight <= ev.viewportHeight + 2) {
      if (tid) scrollPosByThread.set(tid, { y: 0, atBottom: true });
      timelineScrollRatio.set(1);
      if (!stickToBottom()) stickToBottom.set(true);
      return;
    }
    const maxScroll = Math.max(1, ev.contentHeight - ev.viewportHeight);
    timelineScrollRatio.set(Math.max(0, Math.min(1, ev.y / maxScroll)));
    const distanceFromBottom = ev.contentHeight - (ev.y + ev.viewportHeight);
    const nearBottom = distanceFromBottom <= 48;
    if (tid) scrollPosByThread.set(tid, { y: ev.y, atBottom: nearBottom });
    if (!nearBottom && stickToBottom()) {
      stickToBottom.set(false);
    } else if (nearBottom && !stickToBottom()) {
      stickToBottom.set(true);
    }
  };

  // Restore saved scroll position (or follow bottom) cleanly when switching threads.
  effect(() => {
    const tid = activeThreadId();
    if (!tid || tid === lastRestoredThreadId) return;
    lastRestoredThreadId = tid;
    activeSelection.set(null);
    const saved = scrollPosByThread.get(tid);
    if (saved && !saved.atBottom) {
      stickToBottom.set(false);
      queueMicrotask(() => {
        timelineListRef()?.scrollTo({ y: saved.y, animated: false });
      });
    } else {
      stickToBottom.set(true);
      queueMicrotask(() => {
        timelineListRef()?.scrollToEnd({ animated: false });
      });
    }
  });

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
      titlebarHeight={44}
      onFileDrop={handleFileDrop}
      onBoundsChange={handleWindowBoundsChange}
    >
      <View
        onKeyDown={(ev: KeyEvent) => {
          // t3code Type-to-Focus: typing printable text outside any input/modal focuses Composer
          if (
            composerFocused() ||
            findOpen() ||
            paletteOpen() ||
            shortcutsHelpOpen() ||
            ev.ctrl ||
            ev.meta ||
            ev.alt
          ) {
            return;
          }
          if (ev.key.length === 1 && ev.key !== " ") {
            ev.preventDefault();
            const next = composerText() + ev.key;
            composerText.set(next);
            recordActiveDraftText(next);
            focusComposerFn();
          }
        }}
        style={{
          flex: 1,
          flexDirection: "column",
          backgroundColor: theme().bg,
          position: "relative",
        }}
      >
        <Titlebar
          isMaximized={isMaximized}
          onToggleMaximize={toggleMaximize}
          findOpen={findOpen}
          onToggleFind={() => {
            const next = !findOpen();
            findOpen.set(next);
            if (next) queueMicrotask(() => findInputRef()?.focus());
          }}
          telemetryLabel={telemetryLabel}
        />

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
          <If when={sidebarOpen()}>
            <Sidebar />
          </If>

          <If when={sidebarOpen()}>
            <PaneSplitter
              onDelta={(dx) =>
                sidebarWidth.update((w) => Math.max(190, Math.min(380, Math.round(w + dx))))
              }
              onFinish={persistPrefs}
            />
          </If>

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
            {/* In-Thread Find Bar (Ctrl+F) wrapped in FocusScope for automatic focus trap + restore */}
            <If when={findOpen()}>
              <FocusScope
                trapped={true}
                restoreFocus={true}
                autoFocus={true}
                style={{
                  position: "absolute",
                  right: 18,
                  top: 10,
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 6,
                  paddingHorizontal: 9,
                  paddingVertical: 6,
                  borderRadius: 9,
                  backgroundColor: theme().bgCard,
                  borderWidth: 1,
                  borderColor: theme().border,
                  boxShadow: theme().shadowPopover,
                  zIndex: 25,
                }}
              >
                <Icon svg={ICONS.search} size={12} color={theme().accent} />
                <Input
                  ref={findInputRef}
                  value={findQuery()}
                  placeholder="Find in thread…"
                  placeholderTextColor={theme().textMuted}
                  caretColor={theme().caret}
                  selectionColor={theme().selection}
                  onChangeText={(v) => {
                    findQuery.set(v);
                    findCursor.set(0);
                    if (v.trim().length > 0 && findMatches().length > 0) {
                      jumpToFindMatch(0);
                    }
                  }}
                  onKeyDown={handleFindKeyDown}
                  style={{ width: 180, height: 22, fontSize: 12, color: theme().text }}
                />
                <Text
                  style={{
                    fontSize: 10,
                    fontVariant: "tabular-nums",
                    color: theme().textMuted,
                    minWidth: 40,
                    textAlign: "right",
                  }}
                >
                  {findQuery().trim().length === 0
                    ? ""
                    : findMatches().length === 0
                      ? "0 / 0"
                      : `${Math.min(findCursor() + 1, findMatches().length)} / ${findMatches().length}`}
                </Text>
                <Button
                  variant="ghost"
                  size="xs"
                  label="↑"
                  disabled={findMatches().length === 0}
                  onPress={() => jumpToFindMatch(findCursor() - 1)}
                />
                <Button
                  variant="ghost"
                  size="xs"
                  label="↓"
                  disabled={findMatches().length === 0}
                  onPress={() => jumpToFindMatch(findCursor() + 1)}
                />
                <IconButton
                  svg={ICONS.close}
                  size="xs"
                  variant="ghost"
                  tooltip="Close find (Esc)"
                  onPress={() => {
                    findOpen.set(false);
                    findQuery.set("");
                    findCursor.set(0);
                  }}
                />
              </FocusScope>
            </If>

            {/* Variable-height Virtualized <List> inside <Selectable> (or t3code DraftHero when empty) */}
            <View style={{ flex: 1, position: "relative", overflow: "hidden" }}>
              <If when={(activeThread()?.messages.length ?? 0) === 0}>
                <View
                  style={{
                    flex: 1,
                    alignItems: "center",
                    justifyContent: "center",
                    paddingHorizontal: 24,
                    gap: 16,
                  }}
                >
                  <View style={{ alignItems: "center", gap: 6 }}>
                    <Icon svg={ICONS.spark} size={22} color={theme().accent} />
                    <Text
                      style={{
                        fontSize: 20,
                        fontWeight: 600,
                        color: theme().text,
                        letterSpacing: -0.2,
                      }}
                    >
                      {activeThread()?.title || "Start a new thread"}
                    </Text>
                    <Text style={{ fontSize: 12.5, color: theme().textMuted }}>
                      Ask a question, review changes, or run tasks in your workspace.
                    </Text>
                  </View>
                  <View
                    style={{
                      flexDirection: "row",
                      flexWrap: "wrap",
                      justifyContent: "center",
                      gap: 8,
                      maxWidth: 620,
                    }}
                  >
                    <Button
                      variant="surface"
                      size="sm"
                      pill={true}
                      icon={ICONS.gitDiff}
                      label="Review current git diff"
                      onPress={() => {
                        composerText.set("Review my uncommitted git diff and flag potential bugs or regressions.");
                        focusComposerFn();
                      }}
                    />
                    <Button
                      variant="surface"
                      size="sm"
                      pill={true}
                      icon={ICONS.search}
                      label="Explain this architecture"
                      onPress={() => {
                        composerText.set("Give me a concise architectural overview of this repository.");
                        focusComposerFn();
                      }}
                    />
                    <Button
                      variant="surface"
                      size="sm"
                      pill={true}
                      icon={ICONS.terminal}
                      label="Run tests & fix failures"
                      onPress={() => {
                        composerText.set("Run the test suite and diagnose any failing tests.");
                        focusComposerFn();
                      }}
                    />
                  </View>
                </View>
              </If>

              <If when={(activeThread()?.messages.length ?? 0) > 0}>
                <Selectable
                  selectionColor={theme().selection}
                  onSelectionChange={handleTimelineSelection}
                  style={{ flex: 1, flexDirection: "column", overflow: "hidden" }}
                >
                  <List
                    ref={timelineListRef}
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
              </If>
              {/* Subtle top scroll-edge fade (t3code workspace-titlebar-scroll-fade) */}
              <View
                style={{
                  position: "absolute",
                  top: 0,
                  left: 0,
                  right: 0,
                  height: 14,
                  pointerEvents: "none",
                  backgroundImage: `linear-gradient(to bottom, ${theme().bg}, transparent)`,
                }}
              />

              {/* Interactive Right-Edge Timeline Minimap (t3code TimelineMinimap) */}
              <TimelineMinimap
                messages={() => activeThread()?.messages ?? []}
                scrollRatio={timelineScrollRatio}
                onJumpToIndex={(idx) => {
                  stickToBottom.set(false);
                  timelineListRef()?.scrollToIndex({ index: idx, align: "center", animated: true });
                }}
              />
            </View>

            {/* Jump-to-bottom Floating Pill */}
            <If when={!stickToBottom()}>
              <Button
                variant="primary"
                size="sm"
                pill={true}
                icon={ICONS.arrowDown}
                label="Follow Latest"
                onPress={() => {
                  stickToBottom.set(true);
                  timelineListRef()?.scrollToEnd({ animated: true });
                }}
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

            {/* Persistent per-thread embedded PTY terminal drawer (Ctrl+J) */}
            <TerminalDrawer />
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
