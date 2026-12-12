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
} from "cppsh";
import { openFileDialog } from "cppsh/desktop";
import { ICONS } from "../icons";
import {
  activeThread,
  composerText,
  isStreaming,
  MODEL_OPTIONS,
  pendingAttachments,
  pushLog,
  SAMPLE_PNG_BYTES,
  setThreadModel,
  showToast,
  SLASH_COMMANDS,
  theme,
  WORKSPACE_FILES,
} from "../store";
import { abortActiveStream, sendPrompt } from "../transport";
import type { CompletionItem } from "../types";

function extractCompletionQuery(text: string): { trigger: "@" | "/"; query: string; start: number } | null {
  const match = /(?:^|\s)([@/])([^\s]*)$/.exec(text);
  if (!match) return null;
  const trigger = match[1] as "@" | "/";
  const query = match[2];
  const start = text.length - query.length - 1;
  return { trigger, query, start };
}

export function Composer(props: { onRegisterFocus?: (fn: () => void) => void }) {
  const inputRef: { current: ElementHandle | null } = { current: null };
  const selectedCompletionIdx = signal(0);
  const caretRect = signal<CaretRect | null>(null);

  if (props.onRegisterFocus) {
    props.onRegisterFocus(() => {
      inputRef.current?.focus();
    });
  }

  const activeQuery = computed(() => extractCompletionQuery(composerText()));

  const completions = computed<CompletionItem[]>(() => {
    const q = activeQuery();
    if (!q) return [];
    const lower = q.query.toLowerCase();
    if (q.trigger === "@") {
      return WORKSPACE_FILES.filter((f) => f.toLowerCase().includes(lower))
        .slice(0, 5)
        .map((f) => ({
          id: `file-${f}`,
          trigger: "@",
          label: f,
          description: "Workspace file",
          insertText: `@${f} `,
        }));
    }
    return SLASH_COMMANDS.filter((c) => c.label.toLowerCase().includes(`/${lower}`)).map((c) => ({
      id: `cmd-${c.id}`,
      trigger: "/",
      label: c.label,
      description: c.description,
      insertText: `${c.label} `,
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
    if (!text.trim()) return;
    composerText.set("");
    void sendPrompt(text);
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
      title: "Attach Files to Prompt",
      multiple: true,
    })
      .then((paths) => {
        if (!paths || paths.length === 0) return;
        const added = paths.map((p) => {
          const name = p.slice(p.lastIndexOf("/") + 1);
          return {
            id: crypto.randomUUID(),
            kind: "file" as const,
            name,
            detail: p,
          };
        });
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
          },
        ]);
        pushLog("desktop", `Read clipboard image (${img.width}x${img.height}, ${img.mimeType})`);
        showToast(`Attached clipboard image (${img.width}x${img.height})`);
      })
      .catch((err: unknown) => showToast(`Clipboard image error: ${String(err)}`));
  };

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
            {activeQuery()?.trigger === "@" ? "ATTACH FILE (@)" : "SLASH COMMAND (/)"} · Tab/Enter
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
                  <Text style={{ fontSize: 10, color: theme().textMuted }}>× </Text>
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
          placeholder="Ask an agent... (@ for files, / for commands, Shift+Enter for newline, Enter to send)"
          placeholderTextColor={theme().textMuted}
          selectionColor={theme().selection}
          caretColor={theme().caret}
          onChangeText={handleTextChange}
          onKeyDown={handleKeyDown}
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
          }}
        >
          {/* Left: Model Chips + Attachment Buttons */}
          <View style={{ flexDirection: "row", alignItems: "center", gap: 6, flexWrap: "wrap" }}>
            <Each of={MODEL_OPTIONS} key={(m) => m.id}>
              {(opt) => {
                const selected = () => activeThread()?.modelId === opt().id;
                return (
                  <View
                    onPress={() => {
                      const t = activeThread();
                      if (t) setThreadModel(t.id, opt().id);
                    }}
                    style={{
                      paddingHorizontal: 8,
                      paddingVertical: 4,
                      borderRadius: 6,
                      backgroundColor: selected() ? theme().accentSoft : theme().bgCardAlt,
                      borderWidth: 1,
                      borderColor: selected() ? theme().accent : theme().borderSubtle,
                      cursor: "pointer",
                    }}
                  >
                    <Text
                      style={{
                        fontSize: 11,
                        fontWeight: selected() ? 600 : 400,
                        color: selected() ? theme().accentText : theme().textMuted,
                      }}
                    >
                      {opt().label}
                    </Text>
                  </View>
                );
              }}
            </Each>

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

            <View
              onPress={copySamplePng}
              style={{
                paddingHorizontal: 7,
                paddingVertical: 4,
                borderRadius: 6,
                backgroundColor: theme().bgCardAlt,
                borderWidth: 1,
                borderColor: theme().borderSubtle,
                cursor: "pointer",
              }}
            >
              <Text style={{ fontSize: 10, color: theme().textMuted }}>Sample PNG</Text>
            </View>
          </View>

          {/* Right: Stop / Send */}
          <If
            when={isStreaming()}
            else={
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
                <Text style={{ fontSize: 12, fontWeight: 600, color: "#ffffff" }}>Send</Text>
              </View>
            }
          >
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
  );
}
