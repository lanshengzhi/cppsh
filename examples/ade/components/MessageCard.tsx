import { Clipboard, Icon, Selection, signal, Span, Text, View } from "cppsh";
import { ICONS } from "../icons";
import { contextMenu, showToast, theme } from "../store";
import type { ChatMessage, ToolCallItem } from "../types";

interface RichToken {
  kind: "plain" | "bold" | "italic" | "code" | "strike";
  text: string;
}

function parseInlineMarkdown(src: string): RichToken[] {
  const out: RichToken[] = [];
  const regex = /(\*\*[^*]+\*\*|`[^`]+`|~~[^~]+~~|\*[^*]+\*)/g;
  let lastIdx = 0;
  let match: RegExpExecArray | null = regex.exec(src);
  while (match !== null) {
    if (match.index > lastIdx) {
      out.push({ kind: "plain", text: src.slice(lastIdx, match.index) });
    }
    const raw = match[0];
    if (raw.startsWith("**") && raw.endsWith("**")) {
      out.push({ kind: "bold", text: raw.slice(2, -2) });
    } else if (raw.startsWith("`") && raw.endsWith("`")) {
      out.push({ kind: "code", text: raw.slice(1, -1) });
    } else if (raw.startsWith("~~") && raw.endsWith("~~")) {
      out.push({ kind: "strike", text: raw.slice(2, -2) });
    } else if (raw.startsWith("*") && raw.endsWith("*")) {
      out.push({ kind: "italic", text: raw.slice(1, -1) });
    }
    lastIdx = match.index + raw.length;
    match = regex.exec(src);
  }
  if (lastIdx < src.length) {
    out.push({ kind: "plain", text: src.slice(lastIdx) });
  }
  return out.length > 0 ? out : [{ kind: "plain", text: src }];
}

function ToolCallRow(props: { tool: ToolCallItem }) {
  const expanded = signal(false);

  return (
    <View
      style={{
        backgroundColor: theme().bgCardAlt,
        borderRadius: 7,
        borderWidth: 1,
        borderColor: theme().borderSubtle,
        paddingHorizontal: 10,
        paddingVertical: 7,
        gap: 6,
      }}
    >
      <View
        onPress={() => expanded.update((v) => !v)}
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          gap: 8,
          cursor: "pointer",
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 6, flex: 1 }}>
          <Icon
            svg={
              props.tool.status === "done"
                ? ICONS.check
                : props.tool.status === "error"
                  ? ICONS.alert
                  : ICONS.terminal
            }
            size={12}
            color={
              props.tool.status === "done"
                ? theme().success
                : props.tool.status === "error"
                  ? theme().danger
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
        <Text style={{ fontSize: 10, color: theme().textMuted }}>
          {props.tool.status === "running" ? "running..." : `${props.tool.durationMs}ms`}
        </Text>
      </View>

      <If when={expanded()}>
        <Text
          selectable={true}
          selectionColor={theme().selection}
          style={{
            fontSize: 11,
            fontFamily: "monospace",
            color: theme().textSecondary,
            backgroundColor: theme().bgCode,
            padding: 8,
            borderRadius: 5,
          }}
        >
          {props.tool.output}
        </Text>
      </If>
    </View>
  );
}

export function MessageCard(props: { message: () => ChatMessage }) {
  const m = () => props.message();
  const isUser = () => m().role === "user";
  const isSystem = () => m().role === "system";

  const copyWholeMessage = () => {
    void Clipboard.writeText(m().content).then(() => showToast("Copied message to clipboard"));
  };

  const openMessageMenu = (x: number, y: number) => {
    contextMenu.set({
      x,
      y,
      title: `${m().author} · ${m().timestamp}`,
      actions: [
        {
          id: "copy-msg",
          label: "Copy Full Message",
          onSelect: copyWholeMessage,
        },
        {
          id: "copy-sel",
          label: "Copy Current Selection",
          onSelect: () => {
            const sel = Selection.getText();
            if (sel.length > 0) {
              void Selection.copy().then(() => showToast(`Copied ${sel.length} selected chars`));
            } else {
              showToast("Drag across text first to select");
            }
          },
        },
      ],
    });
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

        <View
          onPress={copyWholeMessage}
          style={{
            flexDirection: "row",
            alignItems: "center",
            gap: 4,
            paddingHorizontal: 6,
            paddingVertical: 2,
            borderRadius: 4,
            cursor: "pointer",
          }}
        >
          <Icon svg={ICONS.copy} size={11} color={theme().textMuted} />
          <Text style={{ fontSize: 10, color: theme().textMuted }}>Copy</Text>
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

      {/* Rich Inline Body (<Text selectable> + <Span>) */}
      <If when={m().content.length > 0}>
        <Text
          selectable={true}
          selectionColor={theme().selection}
          style={{
            fontSize: 13,
            lineHeight: 20,
            color: theme().text,
          }}
        >
          <Each of={parseInlineMarkdown(m().content)}>
            {(tok) => {
              const k = tok().kind;
              if (k === "bold") {
                return <Span style={{ fontWeight: "bold", color: theme().text }}>{tok().text}</Span>;
              }
              if (k === "italic") {
                return (
                  <Span style={{ fontStyle: "italic", color: theme().textSecondary }}>
                    {tok().text}
                  </Span>
                );
              }
              if (k === "strike") {
                return (
                  <Span style={{ textDecorationLine: "line-through", color: theme().textMuted }}>
                    {tok().text}
                  </Span>
                );
              }
              if (k === "code") {
                return (
                  <Span
                    style={{
                      fontFamily: "monospace",
                      fontSize: 12,
                      color: theme().accentText,
                      backgroundColor: theme().inlineCodeBg,
                    }}
                  >
                    {` ${tok().text} `}
                  </Span>
                );
              }
              return <Span>{tok().text}</Span>;
            }}
          </Each>
        </Text>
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
              paddingVertical: 5,
              borderBottomWidth: 1,
              borderBottomColor: theme().borderSubtle,
            }}
          >
            <Text style={{ fontSize: 10, fontFamily: "monospace", color: theme().textMuted }}>
              {m().codeBlock?.language ?? "code"}
            </Text>
            <View
              onPress={() => {
                const code = m().codeBlock?.code ?? "";
                void Clipboard.writeText(code).then(() => showToast("Code copied"));
              }}
              style={{ cursor: "pointer" }}
            >
              <Text style={{ fontSize: 10, color: theme().accentText }}>Copy code</Text>
            </View>
          </View>
          <Text
            selectable={true}
            selectionColor={theme().selection}
            style={{
              fontFamily: "monospace",
              fontSize: 12,
              lineHeight: 18,
              color: theme().textSecondary,
              padding: 10,
            }}
          >
            {m().codeBlock?.code ?? ""}
          </Text>
        </View>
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
