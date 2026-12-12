import {
  Clipboard,
  computed,
  Icon,
  Input,
  signal,
  Text,
  View,
  type CaretRect,
  type ElementHandle,
  type KeyEvent,
  type PasteEvent,
} from "cppsh";
import { openFileDialog } from "cppsh/desktop";
import { buildFileAttachment, fuzzyFilter, loadGitHost } from "../hostModules";
import { ICONS } from "../icons";
import {
  clearPikeQueue,
  resumePikeRun,
  setPikeDeliveryMode,
  setPikeExecutionPolicy,
  setPikePlanMode,
  setPikeThinkingLevel,
  switchPikeModel,
} from "../pike/controller";
import {
  PIKE_EXECUTION_POLICY_PRESETS,
  PIKE_THINKING_LEVELS,
} from "../pike/protocol";
import {
  activeThread,
  composerText,
  isStreaming,
  MODEL_OPTIONS,
  normalizePath,
  pendingAttachments,
  pushLog,
  SAMPLE_PNG_BYTES,
  showToast,
  SKILLS,
  SLASH_COMMANDS,
  theme,
  threadWorkspaceCwd,
  transportMode,
  WORKSPACE_FILES,
  workspaceFilesCache,
  workspaceFilesLoading,
} from "../store";
import { abortActiveStream, sendPrompt } from "../transport";
import type { CompletionItem, ExecutionPolicyPreset, ThinkingLevel } from "../types";

function uint8ToBase64(bytes: Uint8Array): string {
  const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  let out = "";
  for (let i = 0; i < bytes.length; i += 3) {
    let v = bytes[i] << 16;
    if (i + 1 < bytes.length) v |= bytes[i + 1] << 8;
    if (i + 2 < bytes.length) v |= bytes[i + 2];
    out += alphabet[(v >> 18) & 0x3f];
    out += alphabet[(v >> 12) & 0x3f];
    out += i + 1 < bytes.length ? alphabet[(v >> 6) & 0x3f] : "=";
    out += i + 2 < bytes.length ? alphabet[v & 0x3f] : "=";
  }
  return out;
}

function policyLabel(p: ExecutionPolicyPreset): string {
  if (p === "full_access") return "Full Access";
  if (p === "auto_accept_edits") return "Auto Edits";
  return "Approve";
}

function extractCompletionQuery(
  text: string
): { trigger: "@" | "/" | "$"; query: string; start: number } | null {
  const match = /(?:^|\s)([@/$])([^\s@/$]*)$/.exec(text);
  if (!match) return null;
  const trigger = match[1] as "@" | "/" | "$";
  const query = match[2];
  const start = text.length - query.length - 1;
  return { trigger, query, start };
}

const requestedFileCaches = new Set<string>();

function ensureWorkspaceFilesLoaded(cwd: string): void {
  if (!cwd) return;
  const key = normalizePath(cwd);
  if (workspaceFilesCache()[key] || workspaceFilesLoading()[key] || requestedFileCaches.has(key)) {
    return;
  }
  requestedFileCaches.add(key);
  workspaceFilesLoading.update((prev) => ({ ...prev, [key]: true }));
  void loadGitHost()
    .then(async (git) => {
      if (!git || !(await git.isRepo(key))) return;
      const files = await git.lsFiles(key, 5000);
      workspaceFilesCache.update((prev) => ({ ...prev, [key]: files }));
    })
    .catch(() => {})
    .finally(() => {
      requestedFileCaches.delete(key);
      workspaceFilesLoading.update((prev) => ({ ...prev, [key]: false }));
    });
}

export function Composer(props: { onRegisterFocus?: (fn: () => void) => void }) {
  const inputRef: { current: ElementHandle | null } = { current: null };
  const selectedCompletionIdx = signal(0);
  const caretRect = signal<CaretRect | null>(null);
  const modelPickerOpen = signal(false);
  const thinkingPickerOpen = signal(false);

  if (props.onRegisterFocus) {
    props.onRegisterFocus(() => {
      inputRef.current?.focus();
    });
  }

  const activeQuery = computed(() => extractCompletionQuery(composerText()));

  const completions = computed<CompletionItem[]>(() => {
    const q = activeQuery();
    if (!q) return [];
    if (q.trigger === "@") {
      const cwd = threadWorkspaceCwd(activeThread());
      ensureWorkspaceFilesLoaded(cwd);
      const cached = cwd ? workspaceFilesCache()[normalizePath(cwd)] : undefined;
      const source = cached ?? WORKSPACE_FILES;
      return fuzzyFilter(source, q.query, (f) => f, 6).map((f) => ({
        id: `file-${f}`,
        trigger: "@" as const,
        label: f,
        description: cached ? "Workspace file (git ls-files)" : "Workspace file",
        insertText: `@${f} `,
      }));
    }
    if (q.trigger === "$") {
      return fuzzyFilter(SKILLS(), q.query, (c) => c.label.slice(1), 8).map((c) => ({
        id: c.id,
        trigger: "$" as const,
        label: c.label,
        description: c.description,
        insertText: c.insertText,
      }));
    }
    return fuzzyFilter(SLASH_COMMANDS(), q.query.replace(/^\//, ""), (c) => c.label.slice(1), 8).map((c) => ({
      id: c.id,
      trigger: "/" as const,
      label: c.label,
      description: c.description,
      insertText: c.insertText,
    }));
  });

  const applyCompletion = (item: CompletionItem) => {
    const q = activeQuery();
    if (!q) return;
    const text = composerText();
    const next = text.slice(0, q.start) + item.insertText;
    composerText.set(next);
    selectedCompletionIdx.set(0);
    inputRef.current?.focus();
  };

  const handleTextChange = (next: string) => {
    composerText.set(next);
    selectedCompletionIdx.set(0);
    if (extractCompletionQuery(next)) {
      caretRect.set(inputRef.current?.getCaretRect() ?? null);
    }
  };

  const submitCurrent = () => {
    const text = composerText();
    if (!text.trim() && pendingAttachments().length === 0) return;
    composerText.set("");
    void sendPrompt(text || "Please review the attached input.");
  };

  const handleKeyDown = (ev: KeyEvent) => {
    const items = completions();
    if (items.length > 0) {
      if (ev.key === "ArrowDown") {
        ev.preventDefault();
        ev.stopPropagation();
        selectedCompletionIdx.update((i) => (i + 1) % items.length);
        return;
      }
      if (ev.key === "ArrowUp") {
        ev.preventDefault();
        ev.stopPropagation();
        selectedCompletionIdx.update((i) => (i - 1 + items.length) % items.length);
        return;
      }
      if (ev.key === "Tab" || (ev.key === "Enter" && !ev.shift)) {
        ev.preventDefault();
        ev.stopPropagation();
        const chosen = items[Math.min(selectedCompletionIdx(), items.length - 1)];
        if (chosen) applyCompletion(chosen);
        return;
      }
      if (ev.key === "Escape") {
        ev.preventDefault();
        ev.stopPropagation();
        // Clear trailing trigger token
        const q = activeQuery();
        if (q) composerText.set(composerText().slice(0, q.start));
        return;
      }
    }

    if (ev.key === "Enter" && !ev.shift) {
      ev.preventDefault();
      ev.stopPropagation();
      submitCurrent();
    } else if (ev.key === "Escape" && isStreaming()) {
      ev.preventDefault();
      ev.stopPropagation();
      abortActiveStream();
    }
  };

  const attachFiles = () => {
    void openFileDialog({
      title: "Attach Files or Images to Prompt",
      multiple: true,
      defaultPath: threadWorkspaceCwd(activeThread()) || undefined,
    })
      .then(async (paths) => {
        if (!paths || paths.length === 0) return;
        const added = await Promise.all(paths.map((p) => buildFileAttachment(p)));
        pendingAttachments.update((prev) => [...prev, ...added]);
        pushLog("desktop", `Attached ${added.length} file(s) via openFileDialog`);
      })
      .catch((err: unknown) => showToast(`File dialog failed: ${String(err)}`));
  };

  const pasteClipboardImage = () => {
    void Clipboard.readImage()
      .then((img) => {
        if (!img) {
          showToast("No image in clipboard — click 'Sample PNG' first to test");
          return;
        }
        pendingAttachments.update((prev) => [
          ...prev,
          {
            id: crypto.randomUUID(),
            kind: "image",
            name: `clipboard-${prev.length + 1}.png`,
            detail: `${img.width}x${img.height} · ${img.data.byteLength} B`,
            base64: uint8ToBase64(img.data),
            mimeType: img.mimeType || "image/png",
          },
        ]);
        pushLog("desktop", `Read clipboard image (${img.width}x${img.height}, ${img.mimeType})`);
        showToast(`Attached clipboard image (${img.width}x${img.height})`);
      })
      .catch((err: unknown) => showToast(`Clipboard image error: ${String(err)}`));
  };

  const handlePaste = (ev: PasteEvent) => {
    if (ev.hasImage) {
      ev.preventDefault();
      pasteClipboardImage();
      return;
    }
    if (ev.hasText && ev.textLength > 32768) {
      ev.preventDefault();
      void Clipboard.readText()
        .then((text) => {
          pendingAttachments.update((prev) => [
            ...prev,
            {
              id: crypto.randomUUID(),
              kind: "text",
              name: `pasted-text-${prev.length + 1}.txt`,
              detail: `${ev.textLength.toLocaleString()} bytes`,
              textContent: text,
            },
          ]);
          showToast(`Converted ${ev.textLength.toLocaleString()} B paste to attachment`);
        })
        .catch(() => {});
    }
  };

  const cyclePolicy = () => {
    const cur = activeThread()?.executionPolicy ?? "approval_required";
    const idx = PIKE_EXECUTION_POLICY_PRESETS.indexOf(cur);
    const next =
      PIKE_EXECUTION_POLICY_PRESETS[(idx + 1) % PIKE_EXECUTION_POLICY_PRESETS.length] ??
      "approval_required";
    void setPikeExecutionPolicy(next);
  };

  const selectedModel = () =>
    MODEL_OPTIONS().find((m) => m.id === activeThread()?.modelId) ?? MODEL_OPTIONS()[0];
  const availableThinkingLevels = () =>
    selectedModel()?.reasoningLevels ?? [...PIKE_THINKING_LEVELS];
  const isPike = () => transportMode() === "pike";
  const deliveryMode = () => activeThread()?.deliveryMode ?? "follow_up";
  const queuedPrompts = () => activeThread()?.queuedPrompts ?? [];
  const canResume = () => Boolean(activeThread()?.canResume);

  const copySamplePng = () => {
    void Clipboard.writeImage({
      data: SAMPLE_PNG_BYTES,
      mimeType: "image/png",
      width: 1,
      height: 1,
    })
      .then(() => {
        pushLog("desktop", "Wrote 1x1 sample PNG to clipboard via Clipboard.writeImage");
        showToast("Sample PNG copied — click 'Paste Img' to attach");
      })
      .catch((err: unknown) => showToast(`Clipboard writeImage error: ${String(err)}`));
  };

  return (
    <View
      style={{
        paddingHorizontal: 16,
        paddingTop: 8,
        paddingBottom: 14,
        borderTopWidth: 1,
        borderTopColor: theme().borderSubtle,
        backgroundColor: theme().bg,
        position: "relative",
      }}
    >
      {/* Caret-anchored @ / Completion Popup */}
      <If when={completions().length > 0}>
        <View
          style={{
            position: "absolute",
            left: Math.min(260, Math.max(20, Math.round(caretRect()?.x ?? 24))),
            bottom: 118,
            width: 340,
            zIndex: 30,
            backgroundColor: theme().bgCard,
            borderRadius: 10,
            borderWidth: 1,
            borderColor: theme().border,
            padding: 6,
            gap: 2,
            boxShadow: {
              offsetX: 0,
              offsetY: 8,
              blurRadius: 20,
              color: "rgba(0,0,0,0.45)",
            },
          }}
        >
          <Text
            style={{
              fontSize: 10,
              fontWeight: "bold",
              color: theme().textMuted,
              paddingHorizontal: 8,
              paddingVertical: 3,
            }}
          >
            {activeQuery()?.trigger === "@"
              ? `ATTACH FILE (@)${workspaceFilesLoading()[normalizePath(threadWorkspaceCwd(activeThread()))] ? " · loading..." : ""}`
              : activeQuery()?.trigger === "$"
                ? "PIKE SKILL ($)"
                : "SLASH COMMAND (/)"} · Tab/Enter
          </Text>
          <Each of={completions()} key={(c) => c.id}>
            {(item, index) => {
              const active = () => index() === selectedCompletionIdx();
              return (
                <View
                  onPress={() => applyCompletion(item())}
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    justifyContent: "space-between",
                    paddingHorizontal: 8,
                    paddingVertical: 6,
                    borderRadius: 6,
                    backgroundColor: active() ? theme().bgActive : "transparent",
                    cursor: "pointer",
                    gap: 8,
                  }}
                >
                  <Text
                    numberOfLines={1}
                    ellipsizeMode="middle"
                    style={{
                      fontSize: 12,
                      fontWeight: active() ? 600 : 400,
                      color: active() ? theme().accentText : theme().text,
                      flex: 1,
                    }}
                  >
                    {item().label}
                  </Text>
                  <Text
                    numberOfLines={1}
                    ellipsizeMode="tail"
                    style={{ fontSize: 10, color: theme().textMuted, maxWidth: 150 }}
                  >
                    {item().description}
                  </Text>
                </View>
              );
            }}
          </Each>
        </View>
      </If>

      {/* Model Picker Popover */}
      <If when={modelPickerOpen()}>
        <View
          style={{
            position: "absolute",
            left: 16,
            bottom: 108,
            width: 320,
            maxHeight: 300,
            zIndex: 35,
            backgroundColor: theme().bgCard,
            borderRadius: 10,
            borderWidth: 1,
            borderColor: theme().border,
            padding: 6,
            gap: 2,
            boxShadow: { offsetX: 0, offsetY: 8, blurRadius: 20, color: "rgba(0,0,0,0.45)" },
          }}
        >
          <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().textMuted, padding: 6 }}>
            PIKE MODEL CATALOG ({MODEL_OPTIONS().length})
          </Text>
          <Each of={MODEL_OPTIONS()} key={(m) => m.id}>
            {(opt) => {
              const selected = () => activeThread()?.modelId === opt().id;
              return (
                <View
                  onPress={() => {
                    modelPickerOpen.set(false);
                    void switchPikeModel(opt().id);
                  }}
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    justifyContent: "space-between",
                    paddingHorizontal: 8,
                    paddingVertical: 6,
                    borderRadius: 6,
                    backgroundColor: selected() ? theme().bgActive : "transparent",
                    cursor: "pointer",
                    gap: 8,
                  }}
                >
                  <View style={{ flex: 1, gap: 1 }}>
                    <Text style={{ fontSize: 12, fontWeight: selected() ? 600 : 400, color: theme().text }}>
                      {opt().label}
                    </Text>
                    <Text style={{ fontSize: 10, color: theme().textMuted }}>
                      {opt().id}
                      {opt().contextWindow
                        ? ` · ${Math.round((opt().contextWindow ?? 0) / 1000)}k ctx`
                        : ""}
                    </Text>
                  </View>
                  <If when={selected()}>
                    <Icon svg={ICONS.check} size={12} color={theme().accent} />
                  </If>
                </View>
              );
            }}
          </Each>
        </View>
      </If>

      {/* Thinking Level Picker Popover */}
      <If when={thinkingPickerOpen()}>
        <View
          style={{
            position: "absolute",
            left: 220,
            bottom: 108,
            width: 210,
            zIndex: 35,
            backgroundColor: theme().bgCard,
            borderRadius: 10,
            borderWidth: 1,
            borderColor: theme().border,
            padding: 6,
            gap: 2,
            boxShadow: { offsetX: 0, offsetY: 8, blurRadius: 20, color: "rgba(0,0,0,0.45)" },
          }}
        >
          <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().textMuted, padding: 6 }}>
            THINKING LEVEL
          </Text>
          <Each of={availableThinkingLevels()} key={(l) => l}>
            {(lvl) => {
              const cur = () => activeThread()?.thinkingLevel ?? "high";
              const selected = () => cur() === lvl();
              return (
                <View
                  onPress={() => {
                    thinkingPickerOpen.set(false);
                    void setPikeThinkingLevel(lvl() as ThinkingLevel);
                  }}
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    justifyContent: "space-between",
                    paddingHorizontal: 8,
                    paddingVertical: 5,
                    borderRadius: 6,
                    backgroundColor: selected() ? theme().bgActive : "transparent",
                    cursor: "pointer",
                  }}
                >
                  <Text style={{ fontSize: 12, color: selected() ? theme().accentText : theme().text }}>
                    {lvl()}
                  </Text>
                  <If when={selected()}>
                    <Icon svg={ICONS.check} size={12} color={theme().accent} />
                  </If>
                </View>
              );
            }}
          </Each>
        </View>
      </If>

      {/* Main Composer Card */}
      <View
        style={{
          backgroundColor: theme().bgComposer,
          borderRadius: 12,
          borderWidth: 1,
          borderColor: theme().border,
          padding: 10,
          gap: 8,
        }}
      >
        {/* Queued Prompts Shelf (Pike follow_up / steer) */}
        <If when={queuedPrompts().length > 0}>
          <View
            style={{
              paddingHorizontal: 8,
              paddingVertical: 6,
              borderRadius: 7,
              backgroundColor: theme().bgCardAlt,
              borderWidth: 1,
              borderColor: theme().borderSubtle,
              gap: 4,
            }}
          >
            <View style={{ flexDirection: "row", alignItems: "center", justifyContent: "space-between" }}>
              <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().accentText }}>
                QUEUED PROMPTS ({queuedPrompts().length})
              </Text>
              <Text
                onPress={() => void clearPikeQueue()}
                style={{ fontSize: 10, color: theme().danger, cursor: "pointer" }}
              >
                Clear queue
              </Text>
            </View>
            <Each of={queuedPrompts()} key={(q) => q.id}>
              {(q) => (
                <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
                  <Text style={{ fontSize: 9, fontWeight: "bold", color: theme().warning }}>
                    {q().delivery === "steer" ? "STEER" : "NEXT"}
                  </Text>
                  <Text numberOfLines={1} ellipsizeMode="tail" style={{ fontSize: 11, color: theme().textSecondary, flex: 1 }}>
                    {q().text}
                  </Text>
                  <If when={q().image_count > 0}>
                    <Text style={{ fontSize: 10, color: theme().textMuted }}>[{q().image_count} img]</Text>
                  </If>
                </View>
              )}
            </Each>
          </View>
        </If>

        {/* Pending Attachments */}
        <If when={pendingAttachments().length > 0}>
          <View style={{ flexDirection: "row", flexWrap: "wrap", gap: 6 }}>
            <Each of={pendingAttachments()} key={(a) => a.id}>
              {(att) => (
                <View
                  onPress={() =>
                    pendingAttachments.update((prev) => prev.filter((x) => x.id !== att().id))
                  }
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    gap: 5,
                    paddingHorizontal: 8,
                    paddingVertical: 3,
                    borderRadius: 6,
                    backgroundColor: theme().bgCardAlt,
                    borderWidth: 1,
                    borderColor: theme().border,
                    cursor: "pointer",
                  }}
                >
                  <Icon
                    svg={att().kind === "image" ? ICONS.image : ICONS.paperclip}
                    size={11}
                    color={theme().accent}
                  />
                  <Text style={{ fontSize: 11, color: theme().text }}>{att().name}</Text>
                  <Text style={{ fontSize: 10, color: theme().textMuted }}>{att().detail} ×</Text>
                </View>
              )}
            </Each>
          </View>
        </If>

        {/* Custom-drawn Multiline Auto-Grow Input */}
        <Input
          ref={inputRef}
          multiline={true}
          autoGrow={true}
          maxHeight={180}
          value={composerText()}
          placeholder={
            isPike() && isStreaming()
              ? deliveryMode() === "steer"
                ? "Steer the active run... (Enter to steer, Shift+Enter for newline)"
                : "Queue a follow-up prompt... (Enter to queue, Shift+Enter for newline)"
              : "Ask Pike... (@ for files, / for commands, Shift+Enter for newline, Enter to send)"
          }
          placeholderTextColor={theme().textMuted}
          selectionColor={theme().selection}
          caretColor={theme().caret}
          onChangeText={handleTextChange}
          onKeyDown={handleKeyDown}
          onPaste={handlePaste}
          style={{
            minHeight: 44,
            fontSize: 13,
            lineHeight: 20,
            color: theme().text,
            paddingHorizontal: 4,
            paddingVertical: 2,
          }}
        />

        {/* Toolbar Row */}
        <View
          style={{
            flexDirection: "row",
            alignItems: "center",
            justifyContent: "space-between",
            gap: 8,
            paddingTop: 6,
            borderTopWidth: 1,
            borderTopColor: theme().borderSubtle,
            flexWrap: "wrap",
          }}
        >
          {/* Left: Model / Thinking / Policy / Plan + Attachments */}
          <View style={{ flexDirection: "row", alignItems: "center", gap: 6, flexWrap: "wrap", flex: 1 }}>
            {/* Model Selector */}
            <View
              onPress={() => {
                modelPickerOpen.update((v) => !v);
                thinkingPickerOpen.set(false);
              }}
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 4,
                paddingHorizontal: 8,
                paddingVertical: 4,
                borderRadius: 6,
                backgroundColor: theme().accentSoft,
                borderWidth: 1,
                borderColor: theme().accent,
                cursor: "pointer",
              }}
            >
              <Text style={{ fontSize: 11, fontWeight: 600, color: theme().accentText }}>
                {selectedModel()?.label ?? activeThread()?.modelId ?? "Select model"}
              </Text>
              <Text style={{ fontSize: 9, color: theme().accentText }}>▾</Text>
            </View>

            {/* Thinking Level Selector (Pike) */}
            <If when={isPike()}>
              <View
                onPress={() => {
                  thinkingPickerOpen.update((v) => !v);
                  modelPickerOpen.set(false);
                }}
                style={{
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 4,
                  paddingHorizontal: 7,
                  paddingVertical: 4,
                  borderRadius: 6,
                  backgroundColor: theme().bgCardAlt,
                  borderWidth: 1,
                  borderColor: theme().borderSubtle,
                  cursor: "pointer",
                }}
              >
                <Text style={{ fontSize: 11, color: theme().textSecondary }}>
                  Think: {activeThread()?.thinkingLevel ?? "high"}
                </Text>
                <Text style={{ fontSize: 9, color: theme().textMuted }}>▾</Text>
              </View>

              {/* Execution Policy Toggle */}
              <View
                onPress={cyclePolicy}
                style={{
                  paddingHorizontal: 7,
                  paddingVertical: 4,
                  borderRadius: 6,
                  backgroundColor:
                    (activeThread()?.executionPolicy ?? "approval_required") === "full_access"
                      ? theme().warningSoft
                      : theme().bgCardAlt,
                  borderWidth: 1,
                  borderColor:
                    (activeThread()?.executionPolicy ?? "approval_required") === "full_access"
                      ? theme().warning
                      : theme().borderSubtle,
                  cursor: "pointer",
                }}
              >
                <Text
                  style={{
                    fontSize: 11,
                    color:
                      (activeThread()?.executionPolicy ?? "approval_required") === "full_access"
                        ? theme().warning
                        : theme().textSecondary,
                  }}
                >
                  {policyLabel(activeThread()?.executionPolicy ?? "approval_required")}
                </Text>
              </View>

              {/* Plan Mode Toggle */}
              <View
                onPress={() => void setPikePlanMode(!(activeThread()?.planMode ?? false))}
                style={{
                  paddingHorizontal: 7,
                  paddingVertical: 4,
                  borderRadius: 6,
                  backgroundColor: activeThread()?.planMode ? theme().accentSoft : theme().bgCardAlt,
                  borderWidth: 1,
                  borderColor: activeThread()?.planMode ? theme().accent : theme().borderSubtle,
                  cursor: "pointer",
                }}
              >
                <Text
                  style={{
                    fontSize: 11,
                    fontWeight: activeThread()?.planMode ? 600 : 400,
                    color: activeThread()?.planMode ? theme().accentText : theme().textSecondary,
                  }}
                >
                  Plan {activeThread()?.planMode ? "ON" : "OFF"}
                </Text>
              </View>
            </If>

            <View
              onPress={attachFiles}
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 4,
                paddingHorizontal: 7,
                paddingVertical: 4,
                borderRadius: 6,
                backgroundColor: theme().bgCardAlt,
                borderWidth: 1,
                borderColor: theme().borderSubtle,
                cursor: "pointer",
              }}
            >
              <Icon svg={ICONS.paperclip} size={11} color={theme().textSecondary} />
              <Text style={{ fontSize: 11, color: theme().textSecondary }}>Attach</Text>
            </View>

            <View
              onPress={pasteClipboardImage}
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 4,
                paddingHorizontal: 7,
                paddingVertical: 4,
                borderRadius: 6,
                backgroundColor: theme().bgCardAlt,
                borderWidth: 1,
                borderColor: theme().borderSubtle,
                cursor: "pointer",
              }}
            >
              <Icon svg={ICONS.image} size={11} color={theme().textSecondary} />
              <Text style={{ fontSize: 11, color: theme().textSecondary }}>Paste Img</Text>
            </View>
          </View>

          {/* Right: Queue/Steer + Stop / Resume / Send */}
          <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
            <If when={isPike() && isStreaming()}>
              <View
                onPress={() =>
                  setPikeDeliveryMode(deliveryMode() === "steer" ? "follow_up" : "steer")
                }
                style={{
                  paddingHorizontal: 8,
                  paddingVertical: 5,
                  borderRadius: 6,
                  backgroundColor:
                    deliveryMode() === "steer" ? theme().warningSoft : theme().bgCardAlt,
                  borderWidth: 1,
                  borderColor:
                    deliveryMode() === "steer" ? theme().warning : theme().borderSubtle,
                  cursor: "pointer",
                }}
              >
                <Text
                  style={{
                    fontSize: 11,
                    fontWeight: 600,
                    color: deliveryMode() === "steer" ? theme().warning : theme().textSecondary,
                  }}
                >
                  {deliveryMode() === "steer" ? "Steer" : "Queue"} ⇄
                </Text>
              </View>
            </If>

            <If when={canResume() && !isStreaming() && isPike()}>
              <View
                onPress={() => void resumePikeRun()}
                style={{
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 4,
                  paddingHorizontal: 10,
                  paddingVertical: 5,
                  borderRadius: 7,
                  backgroundColor: theme().accentSoft,
                  borderWidth: 1,
                  borderColor: theme().accent,
                  cursor: "pointer",
                }}
              >
                <Text style={{ fontSize: 12, fontWeight: 600, color: theme().accentText }}>
                  Resume
                </Text>
              </View>
            </If>

            <If when={composerText().trim().length > 0 || !isStreaming()}>
              <View
                onPress={submitCurrent}
                style={{
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 5,
                  paddingHorizontal: 12,
                  paddingVertical: 6,
                  borderRadius: 7,
                  backgroundColor:
                    composerText().trim().length > 0 ? theme().accent : theme().bgHover,
                  cursor: composerText().trim().length > 0 ? "pointer" : "not-allowed",
                }}
              >
                <Icon svg={ICONS.send} size={12} color="#ffffff" />
                <Text style={{ fontSize: 12, fontWeight: 600, color: "#ffffff" }}>
                  {isPike() && isStreaming()
                    ? deliveryMode() === "steer"
                      ? "Steer"
                      : "Queue"
                    : "Send"}
                </Text>
              </View>
            </If>

            <If when={isStreaming()}>
              <View
                onPress={abortActiveStream}
                style={{
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 5,
                  paddingHorizontal: 12,
                  paddingVertical: 6,
                  borderRadius: 7,
                  backgroundColor: theme().danger,
                  cursor: "pointer",
                }}
              >
                <Icon svg={ICONS.stop} size={11} color="#ffffff" />
                <Text style={{ fontSize: 12, fontWeight: 600, color: "#ffffff" }}>Stop (Esc)</Text>
              </View>
            </If>
          </View>
        </View>
      </View>
    </View>
  );
}
