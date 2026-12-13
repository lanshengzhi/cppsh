import {
  Clipboard,
  computed,
  effect,
  Icon,
  Input,
  Scroll,
  signal,
  Text,
  View,
  type CaretRect,
  type ElementHandle,
  type InputHighlight,
  type KeyEvent,
  type PasteEvent,
} from "cppsh";
import { openFileDialog } from "cppsh/desktop";
import { basename, buildFileAttachment, fuzzyFilter, loadGitHost } from "../hostModules";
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
  composerFocused,
  composerFocusNonce,
  composerText,
  deleteStashedDraft,
  isStreaming,
  MODEL_OPTIONS,
  normalizePath,
  pendingAttachments,
  pushLog,
  recordActiveDraftText,
  restoreStashedDraft,
  showToast,
  SKILLS,
  SLASH_COMMANDS,
  stashCurrentDraft,
  stashedDrafts,
  syncThreadDraft,
  theme,
  threadWorkspaceCwd,
  transportMode,
  WORKSPACE_FILES,
  workspaceFilesCache,
  workspaceFilesLoading,
} from "../store";
import { abortActiveStream, sendPrompt } from "../transport";
import type { CompletionItem, ExecutionPolicyPreset, ThinkingLevel } from "../types";
import { Button, IconButton, MenuRow, PopoverSurface, SectionLabel } from "../ui/primitives";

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

function policyDescription(p: ExecutionPolicyPreset): string {
  if (p === "full_access") return "Run edits & commands without asking";
  if (p === "auto_accept_edits") return "Auto-apply file edits; ask before commands";
  return "Ask before edits and commands";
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

function computeComposerHighlights(text: string): InputHighlight[] {
  if (!text) return [];
  const t = theme();
  const out: InputHighlight[] = [];
  // Highlight @file/path mentions, $skill tags, and leading /slash commands natively via Pango.
  const re = /(^|\s)(@[^\s@]+|\$[A-Za-z0-9_.-]+|\/[A-Za-z0-9_-]+)/g;
  let m: RegExpExecArray | null;
  while ((m = re.exec(text)) !== null) {
    const token = m[2];
    const start = m.index + m[1].length;
    const end = start + token.length;
    if (token.startsWith("/") && start !== 0) continue;
    if (token.startsWith("@")) {
      out.push({
        start,
        end,
        color: t.accentText,
        backgroundColor: t.accentSoft,
        fontWeight: 600,
        borderRadius: 4,
        paddingHorizontal: 2,
      });
    } else if (token.startsWith("$")) {
      out.push({
        start,
        end,
        color: t.success,
        backgroundColor: t.successSoft,
        fontWeight: 600,
        borderRadius: 4,
        paddingHorizontal: 2,
      });
    } else {
      out.push({
        start,
        end,
        color: t.warning,
        backgroundColor: t.warningSoft,
        fontWeight: 600,
        borderRadius: 4,
        paddingHorizontal: 2,
      });
    }
  }
  return out;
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
  const modelBtnRef = signal<ElementHandle | null>(null);
  const thinkingBtnRef = signal<ElementHandle | null>(null);
  const policyBtnRef = signal<ElementHandle | null>(null);
  const stashBtnRef = signal<ElementHandle | null>(null);
  const selectedCompletionIdx = signal(0);
  const caretRect = signal<CaretRect | null>(null);
  const modelPickerOpen = signal(false);
  const thinkingPickerOpen = signal(false);
  const policyPickerOpen = signal(false);
  const stashPickerOpen = signal(false);

  // Shell-style prompt history recall (↑ / ↓)
  let historyIdx = -1;
  let savedDraftBeforeHistory = "";

  const promptHistory = computed<string[]>(() => {
    const msgs = activeThread()?.messages ?? [];
    const out: string[] = [];
    for (const m of msgs) {
      if (m.role === "user" && m.content.trim().length > 0) {
        out.push(m.content);
      }
    }
    return out;
  });

  // Automatically save & restore per-thread drafts when switching threads
  effect(() => {
    const tid = activeThread()?.id ?? "";
    syncThreadDraft(tid);
    historyIdx = -1;
    savedDraftBeforeHistory = "";
  });

  // Focus composer when external panels (Diff/Preview review citation) request focus
  effect(() => {
    const n = composerFocusNonce();
    if (n > 0) {
      queueMicrotask(() => {
        const len = composerText().length;
        inputRef.current?.focus();
        inputRef.current?.setSelection(len, len);
      });
    }
  });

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

  const composerHighlights = computed<InputHighlight[]>(() =>
    computeComposerHighlights(composerText())
  );

  const applyCompletion = (item: CompletionItem) => {
    const q = activeQuery();
    if (!q) return;
    const text = composerText();
    selectedCompletionIdx.set(0);
    if (inputRef.current) {
      // Goes through InputEditor undo stack so Ctrl+Z cleanly reverts the completion.
      inputRef.current.insertText(item.insertText, {
        replaceStart: q.start,
        replaceEnd: text.length,
      });
      inputRef.current.focus();
    } else {
      composerText.set(text.slice(0, q.start) + item.insertText);
    }
  };

  const handleTextChange = (next: string) => {
    historyIdx = -1;
    composerText.set(next);
    recordActiveDraftText(next);
    selectedCompletionIdx.set(0);
    if (extractCompletionQuery(next)) {
      caretRect.set(inputRef.current?.getCaretRect() ?? null);
    }
  };

  const submitCurrent = () => {
    const text = composerText();
    if (!text.trim() && pendingAttachments().length === 0) return;
    historyIdx = -1;
    savedDraftBeforeHistory = "";
    composerText.set("");
    recordActiveDraftText("");
    void sendPrompt(text || "Please review the attached input.");
  };

  const handleKeyDown = (ev: KeyEvent) => {
    // Ctrl+Shift+S -> stash current draft
    if ((ev.ctrl || ev.meta) && ev.shift && !ev.alt && (ev.key === "s" || ev.key === "S")) {
      ev.preventDefault();
      ev.stopPropagation();
      stashCurrentDraft();
      return;
    }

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
        if (q) {
          const trimmed = composerText().slice(0, q.start);
          composerText.set(trimmed);
          recordActiveDraftText(trimmed);
        }
        return;
      }
    }

    // Shell-style Up / Down prompt history recall when caret is on first / last line
    if (!ev.ctrl && !ev.meta && !ev.alt && !ev.shift) {
      if (ev.key === "ArrowUp") {
        const hist = promptHistory();
        if (hist.length > 0) {
          const text = composerText();
          const sel = inputRef.current?.getSelection();
          const onFirstLine = !sel || !text.slice(0, sel.start).includes("\n");
          if (text.length === 0 || onFirstLine) {
            const nextIdx = historyIdx + 1;
            if (nextIdx < hist.length) {
              ev.preventDefault();
              ev.stopPropagation();
              if (historyIdx === -1) savedDraftBeforeHistory = text;
              historyIdx = nextIdx;
              const recalled = hist[hist.length - 1 - historyIdx];
              composerText.set(recalled);
              recordActiveDraftText(recalled);
              queueMicrotask(() => inputRef.current?.setSelection(recalled.length, recalled.length));
              return;
            }
          }
        }
      } else if (ev.key === "ArrowDown" && historyIdx >= 0) {
        const text = composerText();
        const sel = inputRef.current?.getSelection();
        const onLastLine = !sel || !text.slice(sel.end).includes("\n");
        if (onLastLine) {
          ev.preventDefault();
          ev.stopPropagation();
          historyIdx -= 1;
          const hist = promptHistory();
          const nextText =
            historyIdx >= 0 ? hist[hist.length - 1 - historyIdx] : savedDraftBeforeHistory;
          composerText.set(nextText);
          recordActiveDraftText(nextText);
          queueMicrotask(() => inputRef.current?.setSelection(nextText.length, nextText.length));
          return;
        }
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

  const selectedModel = () =>
    MODEL_OPTIONS().find((m) => m.id === activeThread()?.modelId) ?? MODEL_OPTIONS()[0];
  const availableThinkingLevels = () =>
    selectedModel()?.reasoningLevels ?? [...PIKE_THINKING_LEVELS];
  const isPike = () => transportMode() === "pike";
  const deliveryMode = () => activeThread()?.deliveryMode ?? "follow_up";
  const queuedPrompts = () => activeThread()?.queuedPrompts ?? [];
  const canResume = () => Boolean(activeThread()?.canResume);
  const canSubmit = () =>
    composerText().trim().length > 0 || pendingAttachments().length > 0;
  const currentPolicy = () => activeThread()?.executionPolicy ?? "approval_required";

  return (
    <View
      style={{
        width: "100%",
        maxWidth: 740,
        alignSelf: "center",
        paddingHorizontal: 20,
        paddingTop: 6,
        paddingBottom: 12,
        backgroundColor: theme().bg,
        position: "relative",
      }}
    >
      {/* Caret-anchored @ / $ Completion Popup */}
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
            boxShadow: theme().shadowPopover,
          }}
        >
          <SectionLabel
            label={
              activeQuery()?.trigger === "@"
                ? `ATTACH FILE (@)${workspaceFilesLoading()[normalizePath(threadWorkspaceCwd(activeThread()))] ? " · loading..." : ""} · Tab/Enter`
                : activeQuery()?.trigger === "$"
                  ? "PIKE SKILL ($) · Tab/Enter"
                  : "SLASH COMMAND (/) · Tab/Enter"
            }
          />
          <Each of={completions()} key={(c) => c.id}>
            {(item, index) => {
              const active = () => index() === selectedCompletionIdx();
              return (
                <View
                  onPress={() => applyCompletion(item())}
                  hoverStyle={{
                    backgroundColor: active() ? theme().bgActiveHover : theme().bgHover,
                  }}
                  activeStyle={{
                    backgroundColor: theme().bgPressed,
                  }}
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

      {/* Anchored Model Picker Popover */}
      <If when={modelPickerOpen()}>
        <PopoverSurface
          anchor={modelBtnRef()}
          placement="top-start"
          offset={6}
          onDismiss={() => modelPickerOpen.set(false)}
          style={{ width: 320 }}
        >
          <SectionLabel label={`MODEL CATALOG (${MODEL_OPTIONS().length})`} />
          <Scroll style={{ maxHeight: 260, gap: 2 }}>
            <Each of={MODEL_OPTIONS()} key={(m) => m.id}>
              {(opt) => (
                <MenuRow
                  label={opt().label}
                  description={`${opt().id}${opt().contextWindow ? ` · ${Math.round((opt().contextWindow ?? 0) / 1000)}k ctx` : ""}`}
                  selected={activeThread()?.modelId === opt().id}
                  onPress={() => {
                    modelPickerOpen.set(false);
                    void switchPikeModel(opt().id);
                  }}
                />
              )}
            </Each>
          </Scroll>
        </PopoverSurface>
      </If>

      {/* Anchored Thinking Level Picker Popover */}
      <If when={thinkingPickerOpen()}>
        <PopoverSurface
          anchor={thinkingBtnRef()}
          placement="top-start"
          offset={6}
          onDismiss={() => thinkingPickerOpen.set(false)}
          style={{ width: 200 }}
        >
          <SectionLabel label="THINKING LEVEL" />
          <Each of={availableThinkingLevels()} key={(l) => l}>
            {(lvl) => (
              <MenuRow
                label={lvl()}
                selected={(activeThread()?.thinkingLevel ?? "high") === lvl()}
                onPress={() => {
                  thinkingPickerOpen.set(false);
                  void setPikeThinkingLevel(lvl() as ThinkingLevel);
                }}
              />
            )}
          </Each>
        </PopoverSurface>
      </If>

      {/* Anchored Execution Policy Picker Popover */}
      <If when={policyPickerOpen()}>
        <PopoverSurface
          anchor={policyBtnRef()}
          placement="top-start"
          offset={6}
          onDismiss={() => policyPickerOpen.set(false)}
          style={{ width: 280 }}
        >
          <SectionLabel label="EXECUTION POLICY" />
          <Each of={[...PIKE_EXECUTION_POLICY_PRESETS]} key={(p) => p}>
            {(preset) => (
              <MenuRow
                label={policyLabel(preset())}
                description={policyDescription(preset())}
                selected={currentPolicy() === preset()}
                onPress={() => {
                  policyPickerOpen.set(false);
                  void setPikeExecutionPolicy(preset());
                }}
              />
            )}
          </Each>
        </PopoverSurface>
      </If>

      {/* Anchored Stashed Drafts Popover (t3code ComposerStashMenu) */}
      <If when={stashPickerOpen()}>
        <PopoverSurface
          anchor={stashBtnRef()}
          placement="top-start"
          offset={6}
          onDismiss={() => stashPickerOpen.set(false)}
          style={{ width: 320 }}
        >
          <SectionLabel label={`STASHED DRAFTS (${stashedDrafts().length})`} />
          <Scroll style={{ maxHeight: 220, gap: 3 }}>
            <Each of={stashedDrafts()} key={(d) => d.id}>
              {(draft) => (
                <View
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    gap: 6,
                    paddingHorizontal: 8,
                    paddingVertical: 6,
                    borderRadius: 7,
                    backgroundColor: theme().bgCardAlt,
                  }}
                >
                  <View
                    onPress={() => {
                      stashPickerOpen.set(false);
                      restoreStashedDraft(draft().id);
                      queueMicrotask(() => inputRef.current?.focus());
                    }}
                    hoverStyle={{ opacity: 0.85 }}
                    style={{ flex: 1, gap: 2, cursor: "pointer" }}
                  >
                    <Text
                      numberOfLines={2}
                      ellipsizeMode="tail"
                      style={{ fontSize: 11.5, color: theme().text }}
                    >
                      {draft().text}
                    </Text>
                    <Text style={{ fontSize: 9.5, color: theme().textMuted }}>
                      {draft().createdAt}{draft().threadTitle ? ` · ${draft().threadTitle}` : ""}
                    </Text>
                  </View>
                  <IconButton
                    svg={ICONS.close}
                    size="xs"
                    variant="ghost"
                    tooltip="Delete stashed draft"
                    onPress={() => deleteStashedDraft(draft().id)}
                  />
                </View>
              )}
            </Each>
          </Scroll>
        </PopoverSurface>
      </If>

      {/* Floating Rounded t3code Composer Surface */}
      <View
        focusWithinStyle={{
          borderColor: theme().borderFocus,
          outlineWidth: 1,
          outlineColor: theme().borderFocus,
        }}
        style={{
          backgroundColor: theme().bgComposer,
          borderRadius: 16,
          borderWidth: 1,
          borderColor: theme().border,
          paddingHorizontal: 14,
          paddingTop: 12,
          paddingBottom: 10,
          gap: 8,
          boxShadow: theme().shadowComposer,
          transition: "border-color 140ms ease-out, outline-color 140ms ease-out",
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
              <Button
                variant="ghost"
                size="xs"
                label="Clear queue"
                onPress={() => void clearPikeQueue()}
                style={{ paddingHorizontal: 5, paddingVertical: 1 }}
              />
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
                  hoverStyle={{
                    backgroundColor: theme().bgHover,
                    borderColor: theme().borderHover,
                  }}
                  activeStyle={{
                    backgroundColor: theme().bgPressed,
                  }}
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
                ? "Steer the active run…"
                : "Queue a follow-up prompt…"
              : "Ask anything… (@ files, $ skills, / commands)"
          }
          placeholderTextColor={theme().textMuted}
          selectionColor={theme().selection}
          caretColor={theme().caret}
          highlights={composerHighlights()}
          onChangeText={handleTextChange}
          onKeyDown={handleKeyDown}
          onPaste={handlePaste}
          onFocus={() => composerFocused.set(true)}
          onBlur={() => composerFocused.set(false)}
          style={{
            minHeight: 42,
            fontSize: 13.5,
            lineHeight: 20,
            color: theme().text,
            paddingHorizontal: 2,
            paddingVertical: 2,
          }}
        />

        {/* Quiet Inline Composer Controls Bar */}
        <View
          style={{
            flexDirection: "row",
            alignItems: "center",
            justifyContent: "space-between",
            gap: 8,
            paddingTop: 4,
            flexWrap: "wrap",
          }}
        >
          {/* Left: Quiet Pill Selectors + Icon-only Attachments */}
          <View style={{ flexDirection: "row", alignItems: "center", gap: 4, flexWrap: "wrap", flex: 1 }}>
            {/* Model Selector */}
            <Button
              ref={modelBtnRef}
              variant="ghost"
              size="sm"
              pill={true}
              tooltip="Switch model"
              label={selectedModel()?.label ?? activeThread()?.modelId ?? "Select model"}
              trailingText="▾"
              onPress={() => {
                modelPickerOpen.update((v) => !v);
                thinkingPickerOpen.set(false);
                policyPickerOpen.set(false);
              }}
              style={{ backgroundColor: theme().bgHover }}
            />

            {/* Thinking Level / Execution Policy / Plan Mode (Pike) */}
            <If when={isPike()}>
              <Button
                ref={thinkingBtnRef}
                variant="ghost"
                size="sm"
                pill={true}
                active={thinkingPickerOpen()}
                tooltip="Reasoning effort"
                label={`Think: ${activeThread()?.thinkingLevel ?? "high"}`}
                trailingText="▾"
                onPress={() => {
                  thinkingPickerOpen.update((v) => !v);
                  modelPickerOpen.set(false);
                  policyPickerOpen.set(false);
                }}
              />

              <Button
                ref={policyBtnRef}
                variant={currentPolicy() === "full_access" ? "warning" : "ghost"}
                size="sm"
                pill={true}
                active={policyPickerOpen() && currentPolicy() !== "full_access"}
                tooltip="Execution permission policy"
                label={policyLabel(currentPolicy())}
                trailingText="▾"
                onPress={() => {
                  policyPickerOpen.update((v) => !v);
                  modelPickerOpen.set(false);
                  thinkingPickerOpen.set(false);
                }}
              />

              <Button
                variant={activeThread()?.planMode ? "soft" : "ghost"}
                size="sm"
                pill={true}
                tooltip="Toggle Plan Mode"
                label={activeThread()?.planMode ? "Plan ON" : "Plan"}
                onPress={() => void setPikePlanMode(!(activeThread()?.planMode ?? false))}
              />
            </If>

            <View
              style={{
                width: 1,
                height: 14,
                backgroundColor: theme().borderSubtle,
                marginHorizontal: 2,
              }}
            />

            <IconButton
              svg={ICONS.paperclip}
              variant="ghost"
              size="sm"
              tooltip="Attach files"
              onPress={attachFiles}
            />

            <IconButton
              svg={ICONS.image}
              variant="ghost"
              size="sm"
              tooltip="Paste clipboard image"
              onPress={pasteClipboardImage}
            />

            <If when={composerText().trim().length > 0}>
              <IconButton
                svg={ICONS.archive}
                variant="ghost"
                size="sm"
                tooltip="Stash draft (Ctrl+Shift+S)"
                onPress={() => stashCurrentDraft()}
              />
            </If>

            <If when={stashedDrafts().length > 0}>
              <Button
                ref={stashBtnRef}
                variant="ghost"
                size="xs"
                pill={true}
                active={stashPickerOpen()}
                icon={ICONS.archive}
                label={`Stash (${stashedDrafts().length})`}
                tooltip="Restore a stashed draft"
                onPress={() => {
                  stashPickerOpen.update((v) => !v);
                  modelPickerOpen.set(false);
                  thinkingPickerOpen.set(false);
                  policyPickerOpen.set(false);
                }}
              />
            </If>
          </View>

          {/* Right: Queue/Steer + Resume + Pill Primary Send / Stop */}
          <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
            <If when={isPike() && isStreaming()}>
              <Button
                variant={deliveryMode() === "steer" ? "warning" : "ghost"}
                size="sm"
                pill={true}
                tooltip="Toggle Steer vs Queue delivery"
                label={`${deliveryMode() === "steer" ? "Steer" : "Queue"} ⇄`}
                onPress={() =>
                  setPikeDeliveryMode(deliveryMode() === "steer" ? "follow_up" : "steer")
                }
              />
            </If>

            <If when={canResume() && !isStreaming() && isPike()}>
              <Button
                variant="soft"
                size="sm"
                pill={true}
                label="Resume"
                onPress={() => void resumePikeRun()}
              />
            </If>

            <If when={canSubmit() || !isStreaming()}>
              <Button
                variant="primary"
                size="sm"
                pill={true}
                icon={ICONS.send}
                disabled={!canSubmit()}
                label={
                  isPike() && isStreaming()
                    ? deliveryMode() === "steer"
                      ? "Steer"
                      : "Queue"
                    : "Send"
                }
                onPress={submitCurrent}
                style={{ paddingHorizontal: 13, paddingVertical: 6 }}
              />
            </If>

            <If when={isStreaming()}>
              <Button
                variant="dangerSolid"
                size="sm"
                pill={true}
                icon={ICONS.stop}
                label="Stop"
                tooltip="Stop active run (Esc)"
                onPress={abortActiveStream}
                style={{ paddingHorizontal: 12, paddingVertical: 6 }}
              />
            </If>
          </View>
        </View>
      </View>

      {/* Bare Context Strip below Composer Card (t3code ComposerSurface.ContextStrip) */}
      <View
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          paddingHorizontal: 10,
          paddingTop: 6,
          gap: 10,
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 8, flex: 1, overflow: "hidden" }}>
          <View style={{ flexDirection: "row", alignItems: "center", gap: 4 }}>
            <Icon svg={ICONS.folder} size={11} color={theme().textTertiary} />
            <Text
              numberOfLines={1}
              ellipsizeMode="middle"
              style={{ fontSize: 11, color: theme().textMuted, maxWidth: 180 }}
            >
              {threadWorkspaceCwd(activeThread()) ? basename(threadWorkspaceCwd(activeThread())) : "Scratch"}
            </Text>
          </View>
          <If when={Boolean(activeThread()?.branch)}>
            <View style={{ flexDirection: "row", alignItems: "center", gap: 4 }}>
              <Icon
                svg={activeThread()?.checkoutKind === "worktree" ? ICONS.worktree : ICONS.gitBranch}
                size={11}
                color={activeThread()?.checkoutKind === "worktree" ? theme().accentText : theme().textTertiary}
              />
              <Text
                numberOfLines={1}
                ellipsizeMode="middle"
                style={{
                  fontSize: 11,
                  color: activeThread()?.checkoutKind === "worktree" ? theme().accentText : theme().textMuted,
                  maxWidth: 180,
                }}
              >
                {activeThread()?.branch ?? ""}
              </Text>
            </View>
          </If>
        </View>
        <Text style={{ fontSize: 10.5, color: theme().textTertiary }}>
          Enter send · Shift+Enter newline · Ctrl+J terminal
        </Text>
      </View>
    </View>
  );
}
