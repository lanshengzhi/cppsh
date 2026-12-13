import { Clipboard, Icon, Selection, signal, Text, View } from "cppsh";
import { popupMenu, type MenuItem } from "cppsh/desktop";
import { CodeBlock, MarkdownView } from "./MarkdownView";
import { ICONS } from "../icons";
import { switchPikeBranch } from "../pike/controller";
import {
  activeThread,
  composerText,
  openFilePreview,
  showToast,
  theme,
  threadWorkspaceCwd,
  transportMode,
} from "../store";
import type { ChatMessage, ToolCallItem } from "../types";
import { Button } from "../ui/primitives";

function looksLikeWorkspacePath(raw: string): string | null {
  const trimmed = raw.trim().replace(/^@/, "").replace(/[),.;]+$/, "");
  if (!trimmed || trimmed.length > 240 || trimmed.includes(" ")) return null;
  if (/^(https?:|mailto:|data:|#|\/dev\/)/.test(trimmed)) return null;
  const m = /^(.*?):(\d+)(?::\d+)?$/.exec(trimmed);
  const pathPart = m ? m[1] : trimmed;
  if (/\.[a-zA-Z0-9]{1,8}$/.test(pathPart) && !pathPart.startsWith("/") && !pathPart.startsWith("~")) {
    return m ? `${pathPart}:${m[2]}` : pathPart;
  }
  return null;
}

function extractReferencedFiles(msg: ChatMessage): Array<{ path: string; line?: number }> {
  const out: Array<{ path: string; line?: number }> = [];
  const seen = new Set<string>();
  const add = (raw: string) => {
    const hit = looksLikeWorkspacePath(raw);
    if (!hit) return;
    const m = /^(.*?):(\d+)$/.exec(hit);
    const path = m ? m[1] : hit;
    const line = m ? Number(m[2]) : undefined;
    if (seen.has(path)) return;
    seen.add(path);
    out.push({ path, ...(line ? { line } : {}) });
  };
  for (const tc of msg.toolCalls ?? []) {
    if (["read", "write", "edit", "edit_many", "glob", "grep"].includes(tc.name)) add(tc.args);
  }
  // Inline code paths and Markdown file links inside `content` already render as clickable
  // chips inside <MarkdownView>; here we only surface @file mentions and tool-call paths.
  const content = msg.content ?? "";
  for (const m of content.matchAll(/(?:^|\s)@([\w./-]+\.[a-zA-Z0-9]{1,8})/g)) add(m[1]);
  return out.slice(0, 6);
}

function canBranchFrom(msg: ChatMessage): boolean {
  if (transportMode() !== "pike" || msg.streaming) return false;
  if (msg.role !== "user" && msg.role !== "assistant") return false;
  return !/^(live-|plan-|recovery-|compacting-|stress-)/.test(msg.id);
}

function ThinkingBlock(props: { reasoning: string; streaming?: boolean }) {
  const expanded = signal(Boolean(props.streaming));
  return (
    <View
      style={{
        backgroundColor: theme().bgCardAlt,
        borderRadius: 7,
        borderWidth: 1,
        borderColor: theme().borderSubtle,
        borderLeftWidth: 3,
        borderLeftColor: theme().accent,
        paddingHorizontal: 10,
        paddingVertical: 6,
        gap: 5,
      }}
    >
      <View
        onPress={() => expanded.update((v) => !v)}
        hoverStyle={{ backgroundColor: theme().bgHover }}
        activeStyle={{ backgroundColor: theme().bgPressed }}
        style={{
          flexDirection: "row",
          alignItems: "center",
          gap: 6,
          paddingHorizontal: 4,
          paddingVertical: 2,
          borderRadius: 5,
          cursor: "pointer",
        }}
      >
        <Icon svg={ICONS.spark} size={12} color={theme().accent} />
        <Text style={{ fontSize: 11, fontWeight: 600, color: theme().accentText }}>
          {props.streaming ? "Thinking..." : "Thinking / Reasoning"}
        </Text>
        <Text style={{ fontSize: 10, color: theme().textMuted, flex: 1 }}>
          {expanded() ? "▾" : "▸"} {props.reasoning.length} chars
        </Text>
      </View>
      <If when={expanded() || Boolean(props.streaming)}>
        <Text
          selectable={true}
          selectionColor={theme().selection}
          style={{
            fontSize: 12,
            fontStyle: "italic",
            lineHeight: 18,
            color: theme().textSecondary,
          }}
        >
          {props.reasoning}
        </Text>
      </If>
    </View>
  );
}

function ToolCallRow(props: { tool: ToolCallItem }) {
  const expanded = signal(props.tool.status === "running" || props.tool.status === "awaiting_approval");
  const hasOutput = () =>
    Boolean(props.tool.output || props.tool.stderr || props.tool.progress);

  return (
    <View
      style={{
        backgroundColor: theme().bgCardAlt,
        borderRadius: 7,
        borderWidth: 1,
        borderColor:
          props.tool.status === "awaiting_approval" ? theme().warning : theme().borderSubtle,
        paddingHorizontal: 10,
        paddingVertical: 7,
        gap: 6,
      }}
    >
      <View
        onPress={() => expanded.update((v) => !v)}
        hoverStyle={{ backgroundColor: theme().bgHover }}
        activeStyle={{ backgroundColor: theme().bgPressed }}
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          gap: 8,
          paddingHorizontal: 4,
          paddingVertical: 2,
          borderRadius: 5,
          cursor: "pointer",
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 6, flex: 1 }}>
          <Icon
            svg={
              props.tool.status === "done"
                ? ICONS.check
                : props.tool.status === "error" || props.tool.status === "awaiting_approval"
                  ? ICONS.alert
                  : ICONS.terminal
            }
            size={12}
            color={
              props.tool.status === "done"
                ? theme().success
                : props.tool.status === "error"
                  ? theme().danger
                  : props.tool.status === "awaiting_approval"
                    ? theme().warning
                    : theme().accent
            }
          />
          <Text style={{ fontSize: 12, fontWeight: 600, color: theme().text }}>
            {props.tool.name}
          </Text>
          <Text
            numberOfLines={1}
            ellipsizeMode="tail"
            style={{ fontSize: 11, color: theme().textMuted, flex: 1 }}
          >
            {props.tool.args}
          </Text>
        </View>
        <Text
          style={{
            fontSize: 10,
            color: props.tool.status === "awaiting_approval" ? theme().warning : theme().textMuted,
          }}
        >
          {props.tool.status === "awaiting_approval"
            ? "awaiting approval"
            : props.tool.status === "running"
              ? "running..."
              : `${props.tool.durationMs}ms`}
        </Text>
      </View>

      <If when={!expanded() && Boolean(props.tool.output)}>
        <Text
          numberOfLines={1}
          ellipsizeMode="tail"
          style={{ fontSize: 10, fontFamily: "monospace", color: theme().textMuted }}
        >
          {props.tool.output.trim().split("\n").pop() ?? ""}
        </Text>
      </If>

      <If when={expanded() && hasOutput()}>
        <View style={{ gap: 4 }}>
          <If when={Boolean(props.tool.progress)}>
            <Text style={{ fontSize: 10, color: theme().accentText }}>{props.tool.progress}</Text>
          </If>
          <If when={Boolean(props.tool.output)}>
            <Text
              selectable={true}
              selectionColor={theme().selection}
              style={{
                fontSize: 11,
                fontFamily: "monospace",
                lineHeight: 16,
                color: theme().textSecondary,
                backgroundColor: theme().bgCode,
                padding: 8,
                borderRadius: 5,
              }}
            >
              {props.tool.output}
            </Text>
          </If>
          <If when={Boolean(props.tool.stderr)}>
            <Text
              selectable={true}
              selectionColor={theme().selection}
              style={{
                fontSize: 11,
                fontFamily: "monospace",
                lineHeight: 16,
                color: theme().danger,
                backgroundColor: theme().dangerSoft,
                padding: 8,
                borderRadius: 5,
              }}
            >
              {props.tool.stderr}
            </Text>
          </If>
        </View>
      </If>
    </View>
  );
}

function UserBashCard(props: { message: ChatMessage }) {
  const bash = () => props.message.userBash;
  return (
    <View
      style={{
        marginHorizontal: 16,
        marginVertical: 5,
        padding: 11,
        borderRadius: 8,
        backgroundColor: theme().bgCode,
        borderWidth: 1,
        borderColor: theme().border,
        gap: 6,
      }}
    >
      <Text selectable={true} selectionColor={theme().selection} style={{ fontFamily: "monospace", fontSize: 12, color: theme().accentText }}>
        $ {bash()?.command ?? ""}
      </Text>
      <If when={Boolean(bash()?.stdout)}>
        <Text selectable={true} selectionColor={theme().selection} style={{ fontFamily: "monospace", fontSize: 11, color: theme().textSecondary }}>
          {bash()?.stdout}
        </Text>
      </If>
      <If when={Boolean(bash()?.stderr)}>
        <Text selectable={true} selectionColor={theme().selection} style={{ fontFamily: "monospace", fontSize: 11, color: theme().danger }}>
          {bash()?.stderr}
        </Text>
      </If>
      <Text style={{ fontSize: 10, color: theme().textMuted }}>
        {bash()?.running
          ? "running..."
          : bash()?.exitCode !== undefined
            ? `exit ${bash()?.exitCode}`
            : (bash()?.error ?? "finished")}
      </Text>
    </View>
  );
}

function PlanCard(props: { message: ChatMessage }) {
  const m = () => props.message;
  return (
    <View
      style={{
        marginHorizontal: 16,
        marginVertical: 5,
        padding: 12,
        borderRadius: 9,
        backgroundColor: theme().bgCard,
        borderWidth: 1,
        borderColor: theme().accent,
        gap: 8,
      }}
    >
      <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
        <Icon svg={ICONS.check} size={13} color={theme().accent} />
        <Text style={{ fontSize: 12, fontWeight: "bold", color: theme().accentText }}>
          {m().proposedPlan?.title || "Plan & Task Checklist"}
        </Text>
        <If when={Boolean(m().proposedPlan?.streaming)}>
          <Text style={{ fontSize: 10, fontStyle: "italic", color: theme().accent }}>streaming...</Text>
        </If>
      </View>
      <If when={(m().todoList?.length ?? 0) > 0}>
        <View style={{ gap: 4 }}>
          <If when={Boolean(m().todoExplanation)}>
            <Text style={{ fontSize: 11, color: theme().textSecondary }}>{m().todoExplanation}</Text>
          </If>
          <Each of={m().todoList ?? []} key={(item, idx) => item.id ?? `todo-${idx}`}>
            {(item) => (
              <View style={{ flexDirection: "row", alignItems: "center", gap: 7 }}>
                <Text
                  style={{
                    fontSize: 12,
                    color:
                      item().status === "completed"
                        ? theme().success
                        : item().status === "in_progress"
                          ? theme().accent
                          : theme().textMuted,
                  }}
                >
                  {item().status === "completed" ? "☑" : item().status === "in_progress" ? "◐" : "☐"}
                </Text>
                <Text
                  style={{
                    fontSize: 12,
                    color: item().status === "completed" ? theme().textMuted : theme().text,
                    textDecorationLine: item().status === "completed" ? "line-through" : "none",
                    flex: 1,
                  }}
                >
                  {item().text}
                </Text>
              </View>
            )}
          </Each>
        </View>
      </If>
      <If when={Boolean(m().proposedPlan?.markdown)}>
        <View
          style={{
            backgroundColor: theme().bgCode,
            padding: 10,
            borderRadius: 6,
          }}
        >
          <MarkdownView source={() => m().proposedPlan?.markdown ?? ""} fontSize={12} />
        </View>
      </If>
    </View>
  );
}

function StatusCard(props: { message: ChatMessage }) {
  const m = () => props.message;
  const color = () =>
    m().statusKind === "recovery"
      ? theme().warning
      : m().statusKind === "error"
        ? theme().danger
        : theme().accent;
  return (
    <View
      style={{
        marginHorizontal: 16,
        marginVertical: 4,
        paddingHorizontal: 11,
        paddingVertical: 7,
        borderRadius: 7,
        backgroundColor: theme().bgCardAlt,
        borderLeftWidth: 3,
        borderLeftColor: color(),
        gap: 3,
      }}
    >
      <Text style={{ fontSize: 11, fontWeight: 600, color: color() }}>
        {m().author} · {m().content}
      </Text>
      <If when={Boolean(m().statusDetail)}>
        <Text selectable={true} selectionColor={theme().selection} style={{ fontSize: 11, color: theme().textSecondary }}>
          {m().statusDetail}
        </Text>
      </If>
    </View>
  );
}

export function MessageCard(props: { message: () => ChatMessage }) {
  const m = () => props.message();
  const isUser = () => m().role === "user";
  const isSystem = () => m().role === "system";

  if (m().kind === "user_bash") return <UserBashCard message={m()} />;
  if (m().kind === "plan") return <PlanCard message={m()} />;
  if (m().kind === "status") return <StatusCard message={m()} />;

  const copyWholeMessage = () => {
    void Clipboard.writeText(m().content).then(() => showToast("Copied message to clipboard"));
  };

  const branchFromHere = () => {
    if (!canBranchFrom(m())) return;
    void switchPikeBranch({ recordId: m().id });
  };

  const rollbackBeforeTurn = () => {
    const t = activeThread();
    if (!t) return;
    const idx = t.messages.findIndex((x) => x.id === m().id);
    let prevRecordId: string | null = null;
    for (let i = idx - 1; i >= 0; i--) {
      const cand = t.messages[i];
      if ((cand.role === "user" || cand.role === "assistant") && !/^(live-|plan-|recovery-|compacting-|stress-)/.test(cand.id)) {
        prevRecordId = cand.id;
        break;
      }
    }
    void switchPikeBranch({ recordId: prevRecordId });
  };

  const quoteIntoComposer = (snippet: string) => {
    const clean = snippet.trim();
    if (!clean) return;
    const quoted = clean
      .split("\n")
      .map((l) => `> ${l}`)
      .join("\n");
    composerText.update((prev) => (prev.trim().length > 0 ? `${prev.trimEnd()}\n\n${quoted}\n\n` : `${quoted}\n\n`));
    showToast("Quoted into composer");
  };

  const openMessageMenu = (x: number, y: number) => {
    const branchable = canBranchFrom(m());
    const sel = Selection.getText().trim();
    const items: MenuItem[] = [
      {
        id: "copy-msg",
        label: "Copy Full Message",
        onSelect: copyWholeMessage,
      },
      {
        id: "copy-sel",
        label: sel.length > 0 ? `Copy Selection (${sel.length} chars)` : "Copy Current Selection",
        enabled: sel.length > 0,
        onSelect: () => {
          void Selection.copy().then(() => showToast(`Copied ${sel.length} selected chars`));
        },
      },
      {
        id: "quote-msg",
        label: sel.length > 0 ? "Quote Selection to Composer" : "Quote Message to Composer",
        onSelect: () => quoteIntoComposer(sel.length > 0 ? sel : m().content),
      },
    ];
    if (branchable) {
      items.push({ type: "separator" });
      items.push({
        id: "branch-here",
        label: "Branch from Here",
        onSelect: branchFromHere,
      });
      if (m().role === "user") {
        items.push({
          id: "branch-before",
          label: "Rollback to Before This Message",
          onSelect: rollbackBeforeTurn,
        });
      }
    }
    popupMenu({ x, y, items });
  };

  const referencedFiles = () => extractReferencedFiles(m());
  const previewFile = (path: string, line?: number) => {
    const dir = threadWorkspaceCwd(activeThread());
    if (!dir) {
      showToast("No workspace directory for this thread");
      return;
    }
    void openFilePreview(dir, path, line);
  };

  return (
    <View
      onContextMenu={(ev) => openMessageMenu(ev.clientX, ev.clientY)}
      style={{
        marginHorizontal: 16,
        marginVertical: 6,
        padding: 13,
        borderTopLeftRadius: isUser() ? 12 : 4,
        borderTopRightRadius: 12,
        borderBottomRightRadius: 12,
        borderBottomLeftRadius: 12,
        backgroundColor: isUser()
          ? theme().accentSoft
          : isSystem()
            ? theme().bgCardAlt
            : theme().bgCard,
        borderWidth: 1,
        borderColor: isUser() ? theme().accent : theme().borderSubtle,
        borderLeftWidth: isUser() ? 1 : 3,
        borderLeftColor: isUser()
          ? theme().accent
          : isSystem()
            ? theme().warning
            : theme().accent,
        gap: 8,
      }}
    >
      {/* Header Row */}
      <View
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          gap: 8,
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
          <Text
            style={{
              fontSize: 12,
              fontWeight: "bold",
              color: isUser() ? theme().accentText : theme().text,
            }}
          >
            {m().author}
          </Text>
          <Text style={{ fontSize: 11, color: theme().textMuted }}>{m().timestamp}</Text>
          <If when={Boolean(m().streaming)}>
            <Text style={{ fontSize: 11, fontStyle: "italic", color: theme().accent }}>
              streaming...
            </Text>
          </If>
          <If when={Boolean(m().aborted)}>
            <Text style={{ fontSize: 11, color: theme().warning }}>aborted</Text>
          </If>
        </View>

        <View style={{ flexDirection: "row", alignItems: "center", gap: 4 }}>
          <If when={canBranchFrom(m())}>
            <Button
              variant="ghost"
              size="xs"
              icon={ICONS.gitBranch}
              iconColor={theme().accentText}
              label="Branch"
              onPress={branchFromHere}
            />
          </If>
          <Button
            variant="ghost"
            size="xs"
            icon={ICONS.copy}
            iconColor={theme().textMuted}
            label="Copy"
            onPress={copyWholeMessage}
          />
        </View>
      </View>

      {/* Attachments */}
      <If when={(m().attachments?.length ?? 0) > 0}>
        <View style={{ flexDirection: "row", flexWrap: "wrap", gap: 6 }}>
          <Each of={m().attachments ?? []} key={(a) => a.id}>
            {(att) => (
              <View
                style={{
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 5,
                  paddingHorizontal: 8,
                  paddingVertical: 3,
                  borderRadius: 6,
                  backgroundColor: theme().bgCode,
                  borderWidth: 1,
                  borderColor: theme().border,
                }}
              >
                <Icon
                  svg={att().kind === "image" ? ICONS.image : ICONS.paperclip}
                  size={11}
                  color={theme().accent}
                />
                <Text style={{ fontSize: 11, color: theme().textSecondary }}>{att().name}</Text>
                <Text style={{ fontSize: 10, color: theme().textMuted }}>{att().detail}</Text>
              </View>
            )}
          </Each>
        </View>
      </If>

      {/* Collapsible Thinking / Reasoning Block */}
      <If when={Boolean(m().reasoning)}>
        <ThinkingBlock reasoning={m().reasoning ?? ""} streaming={m().reasoningStreaming} />
      </If>

      {/* Incremental Block-Level Streaming Markdown (inside timeline <Selectable>) */}
      <If when={m().content.length > 0}>
        <MarkdownView source={() => m().content} onOpenFile={previewFile} />
      </If>

      {/* Clickable Workspace File References */}
      <If when={referencedFiles().length > 0}>
        <View style={{ flexDirection: "row", flexWrap: "wrap", gap: 5 }}>
          <Each of={referencedFiles()} key={(f) => f.path}>
            {(f) => (
              <View
                onPress={() => previewFile(f().path, f().line)}
                hoverStyle={{
                  backgroundColor: theme().inlinePillHoverBg,
                  borderColor: theme().accent,
                }}
                activeStyle={{
                  backgroundColor: theme().bgActiveHover,
                }}
                style={{
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 4,
                  paddingHorizontal: 7,
                  paddingVertical: 3,
                  borderRadius: 5,
                  backgroundColor: theme().bgCode,
                  borderWidth: 1,
                  borderColor: theme().borderSubtle,
                  cursor: "pointer",
                }}
              >
                <Icon svg={ICONS.file} size={10} color={theme().accentText} />
                <Text style={{ fontSize: 10, fontFamily: "monospace", color: theme().accentText }}>
                  {f().path}{f().line ? `:${f().line}` : ""}
                </Text>
              </View>
            )}
          </Each>
        </View>
      </If>

      {/* Tool Calls */}
      <If when={(m().toolCalls?.length ?? 0) > 0}>
        <View style={{ gap: 6 }}>
          <Each of={m().toolCalls ?? []} key={(tc) => tc.id}>
            {(tc) => <ToolCallRow tool={tc()} />}
          </Each>
        </View>
      </If>

      {/* Code Block */}
      <If when={Boolean(m().codeBlock)}>
        <CodeBlock
          language={() => m().codeBlock?.language ?? "code"}
          code={() => m().codeBlock?.code ?? ""}
        />
      </If>

      {/* Diff Block with per-side left accent borders */}
      <If when={Boolean(m().diff)}>
        <View
          style={{
            backgroundColor: theme().bgCode,
            borderRadius: 8,
            borderWidth: 1,
            borderColor: theme().border,
            overflow: "hidden",
          }}
        >
          <View
            style={{
              flexDirection: "row",
              alignItems: "center",
              justifyContent: "space-between",
              paddingHorizontal: 10,
              paddingVertical: 6,
              borderBottomWidth: 1,
              borderBottomColor: theme().borderSubtle,
            }}
          >
            <Text
              numberOfLines={1}
              ellipsizeMode="middle"
              style={{ fontSize: 11, fontFamily: "monospace", color: theme().text, flex: 1 }}
            >
              {m().diff?.path ?? ""}
            </Text>
            <View style={{ flexDirection: "row", gap: 6 }}>
              <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().success }}>
                +{m().diff?.additions ?? 0}
              </Text>
              <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().danger }}>
                -{m().diff?.deletions ?? 0}
              </Text>
            </View>
          </View>
          <View style={{ paddingVertical: 4 }}>
            <Each of={m().diff?.lines ?? []}>
              {(line) => {
                const isAdd = line().startsWith("+");
                const isDel = line().startsWith("-");
                return (
                  <View
                    style={{
                      paddingHorizontal: 10,
                      paddingVertical: 1,
                      backgroundColor: isAdd
                        ? theme().diffAddBg
                        : isDel
                          ? theme().diffDelBg
                          : "transparent",
                      borderLeftWidth: isAdd || isDel ? 3 : 0,
                      borderLeftColor: isAdd ? theme().diffAddBorder : theme().diffDelBorder,
                    }}
                  >
                    <Text
                      selectable={true}
                      selectionColor={theme().selection}
                      style={{
                        fontFamily: "monospace",
                        fontSize: 11,
                        lineHeight: 16,
                        color: isAdd
                          ? theme().success
                          : isDel
                            ? theme().danger
                            : theme().textSecondary,
                      }}
                    >
                      {line()}
                    </Text>
                  </View>
                );
              }}
            </Each>
          </View>
        </View>
      </If>
    </View>
  );
}
