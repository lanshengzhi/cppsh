import { Clipboard, computed, Icon, Scroll, Selectable, signal, Span, Text, View } from "cppsh";
import { openExternal } from "cppsh/desktop";
import {
  highlightCodeIncremental,
  type HighlightedLine,
  type HighlightResult,
  type SyntaxTokenKind,
} from "../markdown/highlight";
import {
  createMarkdownStream,
  type InlineSpan,
  type MarkdownBlock,
  type MarkdownListItem,
  type TableAlign,
} from "../markdown/parser";
import { ICONS } from "../icons";
import { showToast, theme } from "../store";
import { Button } from "../ui/primitives";
import { runCommandInTerminal } from "./TerminalDrawer";

export interface MarkdownFileTarget {
  path: string;
  line?: number;
}

function syntaxColor(kind: SyntaxTokenKind): string {
  return theme().syntax[kind] ?? theme().syntax.plain;
}

function openInlineTarget(
  span: InlineSpan,
  onOpenFile?: (path: string, line?: number) => void
): void {
  if (span.filePath) {
    if (onOpenFile) {
      onOpenFile(span.filePath, span.line);
    } else {
      showToast("No workspace available to open file");
    }
    return;
  }
  if (span.href && /^(https?:|mailto:)/i.test(span.href)) {
    void openExternal(span.href).catch((err: unknown) =>
      showToast(`Open link failed: ${err instanceof Error ? err.message : String(err)}`)
    );
  }
}

/** Recursive inline `<Span>` renderer with native `<Span onPress>` pills and hover states. */
function InlineNodes(props: {
  spans: () => InlineSpan[];
  color: () => string;
  fontSize: () => number;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  return (
    <Each of={props.spans()}>
      {(s) => {
        const kind = () => s().kind;
        if (kind() === "bold") {
          return (
            <Span style={{ fontWeight: "bold", color: props.color() }}>
              <InlineNodes
                spans={() => s().children ?? [{ kind: "text", text: s().text }]}
                color={props.color}
                fontSize={props.fontSize}
                onOpenFile={props.onOpenFile}
              />
            </Span>
          );
        }
        if (kind() === "italic") {
          return (
            <Span style={{ fontStyle: "italic", color: props.color() }}>
              <InlineNodes
                spans={() => s().children ?? [{ kind: "text", text: s().text }]}
                color={props.color}
                fontSize={props.fontSize}
                onOpenFile={props.onOpenFile}
              />
            </Span>
          );
        }
        if (kind() === "strike") {
          return (
            <Span style={{ textDecorationLine: "line-through", color: theme().textMuted }}>
              <InlineNodes
                spans={() => s().children ?? [{ kind: "text", text: s().text }]}
                color={props.color}
                fontSize={props.fontSize}
                onOpenFile={props.onOpenFile}
              />
            </Span>
          );
        }
        if (kind() === "code") {
          const isFile = () => Boolean(s().filePath);
          if (isFile()) {
            return (
              <Span
                onPress={() => openInlineTarget(s(), props.onOpenFile)}
                hoverStyle={{
                  backgroundColor: theme().inlinePillHoverBg,
                  color: theme().text,
                }}
                style={{
                  fontFamily: "monospace",
                  fontSize: Math.max(10, props.fontSize() - 1),
                  color: theme().accentText,
                  backgroundColor: theme().inlinePillBg,
                  borderRadius: 4,
                  paddingHorizontal: 5,
                  cursor: "pointer",
                }}
              >
                {s().text}
              </Span>
            );
          }
          return (
            <Span
              style={{
                fontFamily: "monospace",
                fontSize: Math.max(10, props.fontSize() - 1),
                color: theme().text,
                backgroundColor: theme().inlineCodeBg,
                borderRadius: 4,
                paddingHorizontal: 4,
              }}
            >
              {s().text}
            </Span>
          );
        }
        if (kind() === "link") {
          const isFile = () => Boolean(s().filePath);
          return (
            <Span
              onPress={() => openInlineTarget(s(), props.onOpenFile)}
              hoverStyle={{
                color: theme().text,
                backgroundColor: theme().inlinePillHoverBg,
              }}
              style={{
                color: theme().accentText,
                textDecorationLine: isFile() ? "none" : "underline",
                backgroundColor: isFile() ? theme().inlinePillBg : "transparent",
                borderRadius: 4,
                paddingHorizontal: isFile() ? 5 : 2,
                cursor: "pointer",
              }}
            >
              <InlineNodes
                spans={() => s().children ?? [{ kind: "text", text: s().text }]}
                color={() => theme().accentText}
                fontSize={props.fontSize}
                onOpenFile={props.onOpenFile}
              />
            </Span>
          );
        }
        return <Span style={{ color: props.color() }}>{s().text}</Span>;
      }}
    </Each>
  );
}

function InlineParagraph(props: {
  spans: () => InlineSpan[];
  color?: () => string;
  fontSize?: () => number;
  lineHeight?: () => number;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  const fs = () => props.fontSize?.() ?? 13;
  const lh = () => props.lineHeight?.() ?? Math.round(fs() * 1.54);
  const col = () => props.color?.() ?? theme().text;
  return (
    <Text
      style={{
        fontSize: fs(),
        lineHeight: lh(),
        color: col(),
      }}
    >
      <InlineNodes
        spans={props.spans}
        color={col}
        fontSize={fs}
        onOpenFile={props.onOpenFile}
      />
    </Text>
  );
}

const CODE_CHUNK_LINES = 200;

function chunkLines(lines: HighlightedLine[]): HighlightedLine[][] {
  if (lines.length <= CODE_CHUNK_LINES) return [lines];
  const out: HighlightedLine[][] = [];
  for (let i = 0; i < lines.length; i += CODE_CHUNK_LINES) {
    out.push(lines.slice(i, i + CODE_CHUNK_LINES));
  }
  return out;
}

const SHELL_LANGUAGES = new Set([
  "sh",
  "bash",
  "zsh",
  "shell",
  "fish",
  "console",
  "shellsession",
]);

function isRunnableShellLanguage(lang: string): boolean {
  return SHELL_LANGUAGES.has(lang.trim().toLowerCase());
}

function CodeBlockView(props: {
  block: () => Extract<MarkdownBlock, { type: "code" }>;
  getCached: (id: string) => { code: string; result: HighlightResult } | undefined;
  setCached: (id: string, v: { code: string; result: HighlightResult }) => void;
}) {
  const b = () => props.block();
  const copied = signal(false);
  const wrapLines = signal(false);
  let copyResetTimer: ReturnType<typeof setTimeout> | null = null;

  const highlighted = computed(() => {
    const blk = b();
    const prev = props.getCached(blk.id);
    if (prev && prev.code === blk.code) return prev.result;
    const result = highlightCodeIncremental(blk.code, blk.language, prev);
    props.setCached(blk.id, { code: blk.code, result });
    return result;
  });
  const chunks = computed(() => chunkLines(highlighted().lines));

  const copyCode = () => {
    void Clipboard.writeText(b().code).then(() => {
      copied.set(true);
      if (copyResetTimer !== null) clearTimeout(copyResetTimer);
      copyResetTimer = setTimeout(() => {
        copyResetTimer = null;
        copied.set(false);
      }, 1500);
    });
  };

  return (
    <View
      style={{
        backgroundColor: theme().bgCode,
        borderRadius: 10,
        borderWidth: 1,
        borderColor: theme().border,
        overflow: "hidden",
      }}
    >
      {/* Header bar: language + Run in Terminal (shell) + Wrap + Copy */}
      <View
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          paddingHorizontal: 10,
          paddingVertical: 5,
          borderBottomWidth: 1,
          borderBottomColor: theme().borderSubtle,
          backgroundColor: theme().bgCard,
        }}
      >
        <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
          <Text style={{ fontSize: 10.5, fontWeight: 600, fontFamily: "monospace", color: theme().textMuted }}>
            {b().language || "text"}
          </Text>
          <If when={!b().closed}>
            <Text style={{ fontSize: 10, fontStyle: "italic", color: theme().textMuted }}>
              streaming…
            </Text>
          </If>
        </View>
        <View style={{ flexDirection: "row", alignItems: "center", gap: 3 }}>
          <If when={isRunnableShellLanguage(b().language) && b().closed}>
            <Button
              variant="ghost"
              size="xs"
              icon={ICONS.play}
              iconColor={theme().success}
              label="Run"
              tooltip="Run in embedded terminal"
              onPress={() => runCommandInTerminal(b().code)}
            />
          </If>
          <Button
            variant="ghost"
            size="xs"
            active={wrapLines()}
            label={wrapLines() ? "Wrapped" : "Wrap"}
            tooltip="Toggle line wrap"
            onPress={() => wrapLines.update((v) => !v)}
          />
          <Button
            variant={copied() ? "success" : "ghost"}
            size="xs"
            icon={copied() ? ICONS.check : ICONS.copy}
            iconColor={copied() ? theme().success : theme().textMuted}
            label={copied() ? "Copied" : "Copy"}
            onPress={copyCode}
          />
        </View>
      </View>

      {/* Highlighted code (horizontally scrollable unless Wrap is enabled) */}
      <If when={!wrapLines()}>
        <Scroll horizontal showsIndicator={false}>
          <Selectable selectionColor={theme().selection} style={{ flexDirection: "column" }}>
            <View style={{ flexDirection: "column", padding: 10 }}>
              <Each of={chunks()}>
                {(chunk) => (
                  <Text
                    style={{
                      fontFamily: "monospace",
                      fontSize: 12,
                      lineHeight: 18,
                      color: theme().syntax.plain,
                    }}
                  >
                    <Each of={chunk()}>
                      {(line, lineIdx) => (
                        <>
                          <Each of={line()}>
                            {(tok) => <Span style={{ color: syntaxColor(tok().kind) }}>{tok().text}</Span>}
                          </Each>
                          {lineIdx() < chunk().length - 1 ? "\n" : ""}
                        </>
                      )}
                    </Each>
                  </Text>
                )}
              </Each>
            </View>
          </Selectable>
        </Scroll>
      </If>
      <If when={wrapLines()}>
        <Selectable selectionColor={theme().selection} style={{ flexDirection: "column" }}>
          <View style={{ flexDirection: "column", padding: 10 }}>
            <Each of={chunks()}>
              {(chunk) => (
                <Text
                  style={{
                    fontFamily: "monospace",
                    fontSize: 12,
                    lineHeight: 18,
                    color: theme().syntax.plain,
                  }}
                >
                  <Each of={chunk()}>
                    {(line, lineIdx) => (
                      <>
                        <Each of={line()}>
                          {(tok) => <Span style={{ color: syntaxColor(tok().kind) }}>{tok().text}</Span>}
                        </Each>
                        {lineIdx() < chunk().length - 1 ? "\n" : ""}
                      </>
                    )}
                  </Each>
                </Text>
              )}
            </Each>
          </View>
        </Selectable>
      </If>
    </View>
  );
}

function TaskCheckbox(props: { checked: () => boolean }) {
  return (
    <View
      style={{
        width: 13,
        height: 13,
        marginTop: 3,
        borderRadius: 3,
        borderWidth: 1,
        borderColor: props.checked() ? theme().success : theme().textMuted,
        backgroundColor: props.checked() ? theme().successSoft : "transparent",
        alignItems: "center",
        justifyContent: "center",
      }}
    >
      <If when={props.checked()}>
        <Icon svg={ICONS.check} size={9} color={theme().success} />
      </If>
    </View>
  );
}

function ListItemRow(props: {
  item: () => MarkdownListItem;
  fontSize: () => number;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  const it = () => props.item();
  const bullet = () => (it().depth % 3 === 0 ? "•" : it().depth % 3 === 1 ? "◦" : "▪");
  const done = () => it().checked === true;
  return (
    <View
      style={{
        flexDirection: "row",
        alignItems: "flex-start",
        gap: 7,
        paddingLeft: it().depth * 14,
      }}
    >
      <If
        when={it().checked !== undefined}
        else={
          <View style={{ width: 15, alignItems: "center" }}>
            <Text
              style={{
                fontSize: props.fontSize(),
                lineHeight: Math.round(props.fontSize() * 1.54),
                color: theme().textMuted,
              }}
            >
              {it().ordered ? `${it().number ?? 1}.` : bullet()}
            </Text>
          </View>
        }
      >
        <View style={{ width: 15, alignItems: "center" }}>
          <TaskCheckbox checked={done} />
        </View>
      </If>
      <View style={{ flex: 1 }}>
        <InlineParagraph
          spans={() => it().spans}
          color={() => (done() ? theme().textMuted : theme().text)}
          fontSize={props.fontSize}
          onOpenFile={props.onOpenFile}
        />
      </View>
    </View>
  );
}

function cellTextAlign(align: TableAlign): "left" | "center" | "right" {
  return align;
}

function TableView(props: {
  block: () => Extract<MarkdownBlock, { type: "table" }>;
  fontSize: () => number;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  const b = () => props.block();
  return (
    <View
      style={{
        borderWidth: 1,
        borderColor: theme().borderSubtle,
        borderRadius: 6,
        overflow: "hidden",
      }}
    >
      <Scroll horizontal showsIndicator={false}>
        <View style={{ flexDirection: "column" }}>
          {/* Header */}
          <View
            style={{
              flexDirection: "row",
              backgroundColor: theme().bgCardAlt,
              borderBottomWidth: 1,
              borderBottomColor: theme().border,
            }}
          >
            <Each of={b().headers}>
              {(cell, idx) => (
                <View
                  style={{
                    minWidth: 92,
                    maxWidth: 280,
                    paddingHorizontal: 9,
                    paddingVertical: 6,
                    borderRightWidth: idx() < b().headers.length - 1 ? 1 : 0,
                    borderRightColor: theme().borderSubtle,
                  }}
                >
                  <Text
                    style={{
                      fontSize: props.fontSize() - 1,
                      lineHeight: 17,
                      fontWeight: 600,
                      color: theme().text,
                      textAlign: cellTextAlign(b().aligns[idx()] ?? "left"),
                    }}
                  >
                    <InlineNodes
                      spans={() => cell()}
                      color={() => theme().text}
                      fontSize={() => props.fontSize() - 1}
                      onOpenFile={props.onOpenFile}
                    />
                  </Text>
                </View>
              )}
            </Each>
          </View>

          {/* Body rows */}
          <Each of={b().rows}>
            {(row, rIdx) => (
              <View
                style={{
                  flexDirection: "row",
                  backgroundColor: rIdx() % 2 === 1 ? theme().bgCardAlt : "transparent",
                  borderBottomWidth: rIdx() < b().rows.length - 1 ? 1 : 0,
                  borderBottomColor: theme().borderSubtle,
                }}
              >
                <Each of={row()}>
                  {(cell, cIdx) => (
                    <View
                      style={{
                        minWidth: 92,
                        maxWidth: 280,
                        paddingHorizontal: 9,
                        paddingVertical: 5,
                        borderRightWidth: cIdx() < b().headerText.length - 1 ? 1 : 0,
                        borderRightColor: theme().borderSubtle,
                      }}
                    >
                      <Text
                        style={{
                          fontSize: props.fontSize() - 1,
                          lineHeight: 17,
                          color: theme().textSecondary,
                          textAlign: cellTextAlign(b().aligns[cIdx()] ?? "left"),
                        }}
                      >
                        <InlineNodes
                          spans={() => cell()}
                          color={() => theme().textSecondary}
                          fontSize={() => props.fontSize() - 1}
                          onOpenFile={props.onOpenFile}
                        />
                      </Text>
                    </View>
                  )}
                </Each>
              </View>
            )}
          </Each>
        </View>
      </Scroll>
    </View>
  );
}

function headingSize(level: 1 | 2 | 3 | 4, base: number): number {
  if (level === 1) return base + 6;
  if (level === 2) return base + 3;
  if (level === 3) return base + 1;
  return base;
}

function HeadingView(props: {
  block: () => Extract<MarkdownBlock, { type: "heading" }>;
  fontSize: () => number;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  const b = () => props.block();
  const size = () => headingSize(b().level, props.fontSize());
  const col = () => (b().level === 4 ? theme().textSecondary : theme().text);
  return (
    <View
      style={{
        gap: 3,
        marginTop: b().level <= 2 ? 3 : 1,
        paddingBottom: b().level <= 2 ? 4 : 0,
        borderBottomWidth: b().level <= 2 ? 1 : 0,
        borderBottomColor: theme().borderSubtle,
      }}
    >
      <Text
        style={{
          fontSize: size(),
          lineHeight: Math.round(size() * 1.35),
          fontWeight: "bold",
          color: col(),
        }}
      >
        <InlineNodes
          spans={() => b().spans}
          color={col}
          fontSize={size}
          onOpenFile={props.onOpenFile}
        />
      </Text>
    </View>
  );
}

function BlockquoteView(props: {
  block: () => Extract<MarkdownBlock, { type: "blockquote" }>;
  fontSize: () => number;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  return (
    <View
      style={{
        borderLeftWidth: 3,
        borderLeftColor: theme().accent,
        backgroundColor: theme().bgCardAlt,
        paddingHorizontal: 10,
        paddingVertical: 7,
        borderTopRightRadius: 6,
        borderBottomRightRadius: 6,
      }}
    >
      <InlineParagraph
        spans={() => props.block().spans}
        color={() => theme().textSecondary}
        fontSize={() => props.fontSize() - 0.5}
        onOpenFile={props.onOpenFile}
      />
    </View>
  );
}

function ListView(props: {
  block: () => Extract<MarkdownBlock, { type: "list" }>;
  fontSize: () => number;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  return (
    <View style={{ gap: 4 }}>
      <Each of={props.block().items} key={(item, idx) => `${idx}:${item.depth}:${item.ordered}`}>
        {(item) => <ListItemRow item={item} fontSize={props.fontSize} onOpenFile={props.onOpenFile} />}
      </Each>
    </View>
  );
}

function BlockView(props: {
  block: () => MarkdownBlock;
  fontSize: () => number;
  textColor?: () => string;
  getCached: (id: string) => { code: string; result: HighlightResult } | undefined;
  setCached: (id: string, v: { code: string; result: HighlightResult }) => void;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  const b = () => props.block();
  const fs = () => props.fontSize();
  const color = () => props.textColor?.() ?? theme().text;

  return (
    <>
      <If when={b().type === "paragraph"}>
        <InlineParagraph
          spans={() => (b() as Extract<MarkdownBlock, { type: "paragraph" }>).spans}
          color={color}
          fontSize={fs}
          onOpenFile={props.onOpenFile}
        />
      </If>
      <If when={b().type === "heading"}>
        <HeadingView
          block={() => b() as Extract<MarkdownBlock, { type: "heading" }>}
          fontSize={fs}
          onOpenFile={props.onOpenFile}
        />
      </If>
      <If when={b().type === "code"}>
        <CodeBlockView
          block={() => b() as Extract<MarkdownBlock, { type: "code" }>}
          getCached={props.getCached}
          setCached={props.setCached}
        />
      </If>
      <If when={b().type === "blockquote"}>
        <BlockquoteView
          block={() => b() as Extract<MarkdownBlock, { type: "blockquote" }>}
          fontSize={fs}
          onOpenFile={props.onOpenFile}
        />
      </If>
      <If when={b().type === "list"}>
        <ListView
          block={() => b() as Extract<MarkdownBlock, { type: "list" }>}
          fontSize={fs}
          onOpenFile={props.onOpenFile}
        />
      </If>
      <If when={b().type === "table"}>
        <TableView
          block={() => b() as Extract<MarkdownBlock, { type: "table" }>}
          fontSize={fs}
          onOpenFile={props.onOpenFile}
        />
      </If>
      <If when={b().type === "hr"}>
        <View style={{ height: 1, backgroundColor: theme().border, marginVertical: 4 }} />
      </If>
    </>
  );
}

/** Standalone syntax-highlighted fenced code block (used by legacy `message.codeBlock`). */
export function CodeBlock(props: { language: () => string; code: () => string }) {
  let cached: { code: string; result: HighlightResult } | undefined;
  const block = computed<Extract<MarkdownBlock, { type: "code" }>>(() => ({
    id: "standalone-code",
    type: "code",
    language: props.language(),
    code: props.code(),
    closed: true,
    complete: true,
  }));
  return (
    <CodeBlockView
      block={block}
      getCached={() => cached}
      setCached={(_id, v) => {
        cached = v;
      }}
    />
  );
}

/**
 * Incremental streaming Markdown renderer.
 * Completed blocks retain object identity across `source` appends, so `<Each>` never
 * re-renders or re-shapes earlier blocks in the same message.
 */
export function MarkdownView(props: {
  source: string | (() => string);
  fontSize?: number;
  textColor?: string;
  onOpenFile?: (path: string, line?: number) => void;
}) {
  const stream = createMarkdownStream();
  const codeCache = new Map<string, { code: string; result: HighlightResult }>();
  const fs = () => props.fontSize ?? 13;

  const doc = computed(() => {
    const src = typeof props.source === "function" ? props.source() : props.source;
    const next = stream.update(src);
    const liveIds = new Set(next.blocks.map((b) => b.id));
    for (const id of codeCache.keys()) {
      if (!liveIds.has(id)) codeCache.delete(id);
    }
    return next;
  });

  return (
    <View style={{ flexDirection: "column", gap: 7 }}>
      <Each of={doc().blocks} key={(b) => b.id}>
        {(block) => (
          <BlockView
            block={block}
            fontSize={fs}
            textColor={props.textColor ? () => props.textColor! : undefined}
            getCached={(id) => codeCache.get(id)}
            setCached={(id, v) => codeCache.set(id, v)}
            onOpenFile={props.onOpenFile}
          />
        )}
      </Each>
    </View>
  );
}
