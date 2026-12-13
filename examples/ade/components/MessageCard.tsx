import { Clipboard, Icon, Selection, signal, Text, View } from "cppsh";
import { popupMenu, type MenuItem } from "cppsh/desktop";
import { CodeBlock, MarkdownView } from "./MarkdownView";
import { ICONS } from "../icons";
import { switchPikeBranch } from "../pike/controller";
import {
  activeStreamingElapsed,
  activeThread,
  composerText,
  openFilePreview,
  showToast,
  theme,
  threadWorkspaceCwd,
  transportMode,
} from "../store";
import type { ChatMessage, ToolCallItem } from "../types";
import { IconButton } from "../ui/primitives";

const CHAT_LANE_STYLE = {
  width: "100%" as const,
  maxWidth: 740,
  alignSelf: "center" as const,
  paddingHorizontal: 20,
};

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
    <View style={{ gap: 4 }}>
      <View
        onPress={() => expanded.update((v) => !v)}
        hoverStyle={{ backgroundColor: theme().bgHover }}
        activeStyle={{ backgroundColor: theme().bgPressed }}
        style={{
          flexDirection: "row",
          alignItems: "center",
          gap: 6,
          paddingHorizontal: 6,
          paddingVertical: 4,
          borderRadius: 6,
          cursor: "pointer",
          transition: "background-color 110ms ease-out",
        }}
      >
        <Icon
          svg={expanded() || Boolean(props.streaming) ? ICONS.chevronDown : ICONS.chevronRight}
          size={11}
          color={theme().textMuted}
        />
        <Icon svg={ICONS.spark} size={11} color={props.streaming ? theme().accent : theme().textMuted} />
        <Text
          style={{
            fontSize: 12,
            fontWeight: 500,
            color: props.streaming ? theme().accentText : theme().textMuted,
          }}
        >
          {props.streaming ? "Thinking…" : "Thought process"}
        </Text>
        <Text style={{ fontSize: 10.5, fontVariant: "tabular-nums", color: theme().textTertiary }}>
          {props.reasoning.length} chars
        </Text>
      </View>
      <If when={expanded() || Boolean(props.streaming)}>
        <View
          style={{
            marginLeft: 12,
            paddingLeft: 12,
            paddingVertical: 3,
            borderLeftWidth: 2,
            borderLeftColor: theme().border,
          }}
        >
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
        </View>
      </If>
    </View>
  );
}

function ToolCallRow(props: { tool: ToolCallItem }) {
  const expanded = signal(props.tool.status === "running" || props.tool.status === "awaiting_approval");
  const hasOutput = () =>
    Boolean(props.tool.output || props.tool.stderr || props.tool.progress);

  return (
    <View style={{ gap: 4 }}>
      <View
        onPress={() => expanded.update((v) => !v)}
        hoverStyle={{ backgroundColor: theme().bgHover }}
        activeStyle={{ backgroundColor: theme().bgPressed }}
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          gap: 8,
          paddingHorizontal: 6,
          paddingVertical: 4,
          borderRadius: 6,
          backgroundColor:
            props.tool.status === "awaiting_approval" ? theme().warningSoft : "transparent",
          cursor: "pointer",
          transition: "background-color 110ms ease-out",
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 6, flex: 1, overflow: "hidden" }}>
          <Icon
            svg={expanded() ? ICONS.chevronDown : ICONS.chevronRight}
            size={11}
            color={theme().textTertiary}
          />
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
          <Text style={{ fontSize: 12, fontWeight: 500, color: theme().textSecondary }}>
            {props.tool.name}
          </Text>
          <Text
            numberOfLines={1}
            ellipsizeMode="tail"
            style={{ fontSize: 11.5, fontFamily: "monospace", color: theme().textMuted, flex: 1 }}
          >
            {props.tool.args}
          </Text>
        </View>
        <Text
          style={{
            fontSize: 10.5,
            fontVariant: "tabular-nums",
            color: props.tool.status === "awaiting_approval" ? theme().warning : theme().textTertiary,
          }}
        >
          {props.tool.status === "awaiting_approval"
            ? "approval"
            : props.tool.status === "running"
              ? "running…"
              : `${props.tool.durationMs}ms`}
        </Text>
      </View>

      <If when={expanded() && hasOutput()}>
        <View
          style={{
            marginLeft: 18,
            paddingLeft: 10,
            borderLeftWidth: 2,
            borderLeftColor: theme().borderSubtle,
            gap: 4,
          }}
        >
          <If when={Boolean(props.tool.progress)}>
            <Text style={{ fontSize: 10.5, color: theme().accentText }}>{props.tool.progress}</Text>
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
                borderWidth: 1,
                borderColor: theme().borderSubtle,
                padding: 8,
                borderRadius: 7,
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
                borderRadius: 7,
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

/**
 * t3code-style WorkLog group: collapses >= 3 completed tool calls behind a
 * single scannable summary row ("Completed 4 steps · 840ms"), while staying
 * expanded whenever any tool is actively running or awaiting approval.
 */
function ToolCallsGroup(props: { tools: () => ToolCallItem[] }) {
  const groupOpen = signal(false);
  const hasActive = () =>
    props.tools().some((tc) => tc.status === "running" || tc.status === "awaiting_approval");
  const shouldGroup = () => props.tools().length >= 3 && !hasActive();
  const totalMs = () =>
    props.tools().reduce((acc, tc) => acc + (typeof tc.durationMs === "number" ? tc.durationMs : 0), 0);
  const errorCount = () => props.tools().filter((tc) => tc.status === "error").length;

  return (
    <View style={{ gap: 2 }}>
      <If when={shouldGroup()}>
        <View
          onPress={() => groupOpen.update((v) => !v)}
          hoverStyle={{ backgroundColor: theme().bgHover }}
          activeStyle={{ backgroundColor: theme().bgPressed }}
          style={{
            flexDirection: "row",
            alignItems: "center",
            justifyContent: "space-between",
            gap: 8,
            paddingHorizontal: 6,
            paddingVertical: 4,
            borderRadius: 6,
            cursor: "pointer",
            transition: "background-color 110ms ease-out",
          }}
        >
          <View style={{ flexDirection: "row", alignItems: "center", gap: 6, flex: 1 }}>
            <Icon
              svg={groupOpen() ? ICONS.chevronDown : ICONS.chevronRight}
              size={11}
              color={theme().textTertiary}
            />
            <Icon
              svg={errorCount() > 0 ? ICONS.alert : ICONS.check}
              size={12}
              color={errorCount() > 0 ? theme().danger : theme().success}
            />
            <Text style={{ fontSize: 12, fontWeight: 500, color: theme().textSecondary }}>
              Completed {props.tools().length} steps
              {errorCount() > 0 ? ` (${errorCount()} error${errorCount() > 1 ? "s" : ""})` : ""}
            </Text>
          </View>
          <Text style={{ fontSize: 10.5, fontVariant: "tabular-nums", color: theme().textTertiary }}>
            {totalMs() >= 1000 ? `${(totalMs() / 1000).toFixed(1)}s` : `${totalMs()}ms`}
          </Text>
        </View>
      </If>

      <If when={!shouldGroup() || groupOpen()}>
        <View style={shouldGroup() ? { marginLeft: 14, gap: 2 } : { gap: 2 }}>
          <Each of={props.tools()} key={(tc) => tc.id}>
            {(tc) => <ToolCallRow tool={tc()} />}
          </Each>
        </View>
      </If>
    </View>
  );
}

function UserBashCard(props: { message: ChatMessage }) {
  const bash = () => props.message.userBash;
  return (
    <View style={[CHAT_LANE_STYLE, { paddingVertical: 5 }]}>
      <View
        style={{
          padding: 12,
          borderRadius: 10,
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
        <Text style={{ fontSize: 10, fontVariant: "tabular-nums", color: theme().textMuted }}>
          {bash()?.running
            ? "running…"
            : bash()?.exitCode !== undefined
              ? `exit ${bash()?.exitCode}`
              : (bash()?.error ?? "finished")}
        </Text>
      </View>
    </View>
  );
}

function PlanCard(props: { message: ChatMessage }) {
  const m = () => props.message;
  return (
    <View style={[CHAT_LANE_STYLE, { paddingVertical: 6 }]}>
      <View
        style={{
          padding: 14,
          borderRadius: 12,
          backgroundColor: theme().bgCard,
          borderWidth: 1,
          borderColor: theme().border,
          gap: 8,
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
          <Icon svg={ICONS.check} size={13} color={theme().accent} />
          <Text style={{ fontSize: 12.5, fontWeight: 600, color: theme().text }}>
            {m().proposedPlan?.title || "Plan & Task Checklist"}
          </Text>
          <If when={Boolean(m().proposedPlan?.streaming)}>
            <Text style={{ fontSize: 10.5, fontStyle: "italic", color: theme().accent }}>streaming…</Text>
          </If>
        </View>
        <If when={(m().todoList?.length ?? 0) > 0}>
          <View style={{ gap: 4 }}>
            <If when={Boolean(m().todoExplanation)}>
              <Text style={{ fontSize: 11.5, color: theme().textSecondary }}>{m().todoExplanation}</Text>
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
              borderRadius: 8,
              borderWidth: 1,
              borderColor: theme().borderSubtle,
            }}
          >
            <MarkdownView source={() => m().proposedPlan?.markdown ?? ""} fontSize={12} />
          </View>
        </If>
      </View>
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
    <View style={[CHAT_LANE_STYLE, { paddingVertical: 4 }]}>
      <View
        style={{
          paddingHorizontal: 12,
          paddingVertical: 8,
          borderRadius: 8,
          backgroundColor: theme().bgCard,
          borderWidth: 1,
          borderColor: theme().borderSubtle,
          borderLeftWidth: 3,
          borderLeftColor: color(),
          gap: 3,
        }}
      >
        <Text style={{ fontSize: 11.5, fontWeight: 600, color: color() }}>
          {m().author} · {m().content}
        </Text>
        <If when={Boolean(m().statusDetail)}>
          <Text selectable={true} selectionColor={theme().selection} style={{ fontSize: 11, color: theme().textSecondary }}>
            {m().statusDetail}
          </Text>
        </If>
      </View>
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

  // t3code-style User Message: right-aligned quiet neutral pill bubble
  if (isUser()) {
    return (
      <View
        onContextMenu={(ev) => openMessageMenu(ev.clientX, ev.clientY)}
        style={[
          CHAT_LANE_STYLE,
          {
            paddingTop: 10,
            paddingBottom: 6,
            alignItems: "flex-end",
            gap: 4,
          },
        ]}
      >
        <View
          style={{
            maxWidth: "82%",
            paddingHorizontal: 14,
            paddingVertical: 10,
            borderTopLeftRadius: 16,
            borderTopRightRadius: 16,
            borderBottomLeftRadius: 16,
            borderBottomRightRadius: 6,
            backgroundColor: theme().bgMessageUser,
            gap: 8,
          }}
        >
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
                      borderRadius: 7,
                      backgroundColor: theme().bgCard,
                      borderWidth: 1,
                      borderColor: theme().borderSubtle,
                    }}
                  >
                    <Icon
                      svg={att().kind === "image" ? ICONS.image : ICONS.paperclip}
                      size={11}
                      color={theme().accentText}
                    />
                    <Text style={{ fontSize: 11, color: theme().text }}>{att().name}</Text>
                    <Text style={{ fontSize: 10, color: theme().textMuted }}>{att().detail}</Text>
                  </View>
                )}
              </Each>
            </View>
          </If>

          <If when={m().content.length > 0}>
            <MarkdownView source={() => m().content} onOpenFile={previewFile} />
          </If>
        </View>

        {/* Quiet User Meta Row */}
        <View style={{ flexDirection: "row", alignItems: "center", gap: 4, paddingRight: 4 }}>
          <Text style={{ fontSize: 10.5, fontVariant: "tabular-nums", color: theme().textTertiary }}>
            {m().timestamp}
          </Text>
          <If when={canBranchFrom(m())}>
            <IconButton
              svg={ICONS.gitBranch}
              size="xs"
              variant="ghost"
              tooltip="Branch from here"
              onPress={branchFromHere}
            />
          </If>
          <IconButton
            svg={ICONS.copy}
            size="xs"
            variant="ghost"
            tooltip="Copy message"
            onPress={copyWholeMessage}
          />
        </View>
      </View>
    );
  }

  // t3code-style Assistant / System Message: clean cardless editorial prose in centered lane
  return (
    <View
      onContextMenu={(ev) => openMessageMenu(ev.clientX, ev.clientY)}
      style={[
        CHAT_LANE_STYLE,
        {
          paddingTop: 8,
          paddingBottom: 12,
          gap: 8,
        },
      ]}
    >
      <If when={isSystem()}>
        <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
          <View style={{ width: 6, height: 6, borderRadius: 3, backgroundColor: theme().warning }} />
          <Text style={{ fontSize: 11, fontWeight: 600, color: theme().textMuted }}>
            {m().author}
          </Text>
        </View>
      </If>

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
                  borderRadius: 7,
                  backgroundColor: theme().bgCard,
                  borderWidth: 1,
                  borderColor: theme().borderSubtle,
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

      {/* Inline WorkLog: Thinking / Reasoning */}
      <If when={Boolean(m().reasoning)}>
        <ThinkingBlock reasoning={m().reasoning ?? ""} streaming={m().reasoningStreaming} />
      </If>

      {/* Inline WorkLog: Tool Calls (auto-grouped when >= 3 completed steps) */}
      <If when={(m().toolCalls?.length ?? 0) > 0}>
        <ToolCallsGroup tools={() => m().toolCalls ?? []} />
      </If>

      {/* Cardless Streaming Markdown Prose */}
      <If when={m().content.length > 0}>
        <View style={{ paddingHorizontal: 2 }}>
          <MarkdownView source={() => m().content} onOpenFile={previewFile} />
        </View>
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
                }}
                activeStyle={{
                  backgroundColor: theme().bgActiveHover,
                }}
                style={{
                  flexDirection: "row",
                  alignItems: "center",
                  gap: 4,
                  paddingHorizontal: 8,
                  paddingVertical: 3,
                  borderRadius: 999,
                  backgroundColor: theme().inlinePillBg,
                  cursor: "pointer",
                  transition: "background-color 110ms ease-out",
                }}
              >
                <Icon svg={ICONS.file} size={10} color={theme().accentText} />
                <Text style={{ fontSize: 10.5, fontFamily: "monospace", color: theme().accentText }}>
                  {f().path}{f().line ? `:${f().line}` : ""}
                </Text>
              </View>
            )}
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

      {/* Diff Block */}
      <If when={Boolean(m().diff)}>
        <View
          style={{
            backgroundColor: theme().bgCode,
            borderRadius: 10,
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
              <Text style={{ fontSize: 11, fontWeight: 600, fontVariant: "tabular-nums", color: theme().success }}>
                +{m().diff?.additions ?? 0}
              </Text>
              <Text style={{ fontSize: 11, fontWeight: 600, fontVariant: "tabular-nums", color: theme().danger }}>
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

      {/* Quiet Assistant Footer Meta Row (t3code AssistantMessageMeta) */}
      <View
        style={{
          flexDirection: "row",
          alignItems: "center",
          gap: 6,
          paddingHorizontal: 2,
          paddingTop: 2,
        }}
      >
        <IconButton
          svg={ICONS.copy}
          size="xs"
          variant="ghost"
          tooltip="Copy response"
          onPress={copyWholeMessage}
        />
        <If when={canBranchFrom(m())}>
          <IconButton
            svg={ICONS.gitBranch}
            size="xs"
            variant="ghost"
            tooltip="Fork from this response"
            onPress={branchFromHere}
          />
        </If>
        <Text style={{ fontSize: 10.5, fontVariant: "tabular-nums", color: theme().textTertiary }}>
          {m().timestamp}
        </Text>
        <If when={Boolean(m().streaming)}>
          <Text
            style={{
              fontSize: 10.5,
              fontStyle: "italic",
              fontVariant: "tabular-nums",
              color: theme().accentText,
            }}
          >
            {activeStreamingElapsed() ? `Working · ${activeStreamingElapsed()}` : "Working…"}
          </Text>
        </If>
        <If when={Boolean(m().aborted)}>
          <Text style={{ fontSize: 10.5, color: theme().warning }}>stopped</Text>
        </If>
      </View>
    </View>
  );
}
