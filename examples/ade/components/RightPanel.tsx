import {
  Clipboard,
  computed,
  effect,
  Icon,
  Input,
  List,
  Scroll,
  Selection,
  signal,
  Span,
  Text,
  View,
  type ElementHandle,
} from "cppsh";
import { notify } from "cppsh/desktop";
import { exportThreadTranscript, formatByteSize, loadFsHost, loadGitHost } from "../hostModules";
import { parseUnifiedDiff, type DiffFileSection, type DiffHunkSection, type DiffLine, type UnifiedDiffResult } from "../markdown/diff";
import { FileHighlightSession, inferLanguage, type SyntaxTokenKind } from "../markdown/highlight";
import { ICONS } from "../icons";
import { compactPikeSession, hydratePikeHistory } from "../pike/controller";
import {
  activeThread,
  activeThreadId,
  filePreview,
  gitBaseBranch,
  gitDiffMode,
  gitDiffRefreshNonce,
  insertCodeReviewReference,
  inspectorWidth,
  openFilePreview,
  openRightPanel,
  persistPrefs,
  pushLog,
  requestGitDiffRefresh,
  rightPanelTab,
  showToast,
  theme,
  threadWorkspaceCwd,
  transportLogs,
  transportMode,
} from "../store";
import type { GitChangedFile, GitDiffMode, RightPanelTab } from "../types";
import { Button, IconButton, MenuRow, PopoverSurface, SectionLabel } from "../ui/primitives";

function channelColor(ch: "ws" | "sse" | "sim" | "desktop" | "pike"): string {
  const t = theme();
  if (ch === "ws" || ch === "pike") return t.success;
  if (ch === "sse") return t.accent;
  if (ch === "desktop") return t.warning;
  return t.textMuted;
}

function fmtTokens(n?: number): string {
  if (n === undefined) return "—";
  if (n >= 1_000_000) return `${(n / 1_000_000).toFixed(2)}M`;
  if (n >= 1_000) return `${(n / 1_000).toFixed(1)}k`;
  return String(n);
}

function statusBadgeLabel(code: string): string {
  if (code === "?") return "U";
  if (code === " ") return "·";
  return code;
}

function statusBadgeColor(code: string): string {
  const t = theme();
  if (code === "A" || code === "?") return t.success;
  if (code === "D") return t.danger;
  if (code === "R" || code === "C") return t.accent;
  return t.warning;
}

function diffFileStatusBadge(status: DiffFileSection["status"]): string {
  if (status === "added") return "A";
  if (status === "deleted") return "D";
  if (status === "renamed") return "R";
  if (status === "binary") return "B";
  return "M";
}

function previewFile(path: string): void {
  const dir = threadWorkspaceCwd(activeThread());
  if (dir) void openFilePreview(dir, path);
}

async function openPathInEditor(path: string): Promise<void> {
  const dir = threadWorkspaceCwd(activeThread());
  const abs = path.startsWith("/") ? path : `${dir.replace(/\/+$/, "")}/${path}`;
  try {
    const fs = await loadFsHost();
    if (!fs) throw new Error("host/fs unavailable");
    await fs.openInEditor({ path: abs });
    showToast(`Opened ${path} in editor`);
  } catch (err) {
    showToast(`Open in editor failed: ${err instanceof Error ? err.message : String(err)}`);
  }
}

function DiffRow(props: { line: () => DiffLine; filePath: () => string }) {
  const l = () => props.line();
  const isAdd = () => l().kind === "add";
  const isDel = () => l().kind === "del";
  const isMeta = () => l().kind === "meta";
  const fg = () =>
    isAdd() ? theme().success : isDel() ? theme().danger : isMeta() ? theme().textMuted : theme().textSecondary;
  const citeLine = () => {
    const cur = l();
    if (cur.kind === "meta") return;
    insertCodeReviewReference(props.filePath(), cur.newLine ?? cur.oldLine, cur.content);
  };

  return (
    <View
      style={{
        flexDirection: "row",
        alignItems: "flex-start",
        backgroundColor: isAdd() ? theme().diffAddBg : isDel() ? theme().diffDelBg : "transparent",
        borderLeftWidth: 2,
        borderLeftColor: isAdd() ? theme().diffAddBorder : isDel() ? theme().diffDelBorder : "transparent",
      }}
    >
      <View
        onPress={citeLine}
        tooltip={{ content: "Comment / Ask about this line", placement: "left" }}
        hoverStyle={{ backgroundColor: theme().accentSoft }}
        style={{
          flexDirection: "row",
          cursor: isMeta() ? "default" : "pointer",
          borderRadius: 3,
        }}
      >
        <Text
          style={{
            width: 36,
            paddingRight: 6,
            fontSize: 10,
            lineHeight: 16,
            fontFamily: "monospace",
            fontVariant: "tabular-nums",
            color: theme().textMuted,
            textAlign: "right",
          }}
        >
          {l().oldLine !== undefined ? String(l().oldLine) : ""}
        </Text>
        <Text
          style={{
            width: 36,
            paddingRight: 6,
            fontSize: 10,
            lineHeight: 16,
            fontFamily: "monospace",
            fontVariant: "tabular-nums",
            color: theme().textMuted,
            textAlign: "right",
          }}
        >
          {l().newLine !== undefined ? String(l().newLine) : ""}
        </Text>
      </View>
      <Text
        style={{
          width: 14,
          fontSize: 10,
          lineHeight: 16,
          fontFamily: "monospace",
          fontWeight: "bold",
          color: fg(),
          textAlign: "center",
        }}
      >
        {isAdd() ? "+" : isDel() ? "-" : " "}
      </Text>
      <Text
        selectable={true}
        selectionColor={theme().selection}
        style={{
          flex: 1,
          fontSize: 11,
          lineHeight: 16,
          fontFamily: "monospace",
          fontStyle: isMeta() ? "italic" : "normal",
          color: fg(),
          paddingRight: 8,
        }}
      >
        {l().content.length > 0 ? l().content : " "}
      </Text>
    </View>
  );
}

function DiffFileHeaderRow(props: {
  file: () => DiffFileSection;
  collapsed: () => boolean;
  onToggle: () => void;
}) {
  const f = () => props.file();
  const badge = () => diffFileStatusBadge(f().status);

  return (
    <View
      onPress={props.onToggle}
      hoverStyle={{ backgroundColor: theme().bgCardAlt }}
      activeStyle={{ backgroundColor: theme().bgPressed }}
      style={{
        flexDirection: "row",
        alignItems: "center",
        gap: 6,
        paddingHorizontal: 10,
        paddingVertical: 6,
        marginTop: 4,
        backgroundColor: theme().bgCard,
        borderTopWidth: 1,
        borderBottomWidth: 1,
        borderTopColor: theme().borderSubtle,
        borderBottomColor: theme().borderSubtle,
        cursor: "pointer",
        transition: "background-color 110ms ease-out",
      }}
    >
      <Icon
        svg={props.collapsed() ? ICONS.chevronRight : ICONS.chevronDown}
        size={11}
        color={theme().textMuted}
      />
      <Text
        style={{
          width: 14,
          fontSize: 10,
          fontWeight: 700,
          fontFamily: "monospace",
          color: statusBadgeColor(badge()),
        }}
      >
        {badge()}
      </Text>
      <Text
        numberOfLines={1}
        ellipsizeMode="middle"
        style={{ flex: 1, fontSize: 11, fontWeight: 600, fontFamily: "monospace", color: theme().text }}
      >
        {f().status === "renamed" ? `${f().oldPath} → ${f().newPath}` : f().path}
      </Text>
      <Text style={{ fontSize: 10.5, fontWeight: 600, fontVariant: "tabular-nums", color: theme().success }}>
        +{f().additions}
      </Text>
      <Text style={{ fontSize: 10.5, fontWeight: 600, fontVariant: "tabular-nums", color: theme().danger }}>
        -{f().deletions}
      </Text>
      <If when={f().path !== "/dev/null" && f().status !== "deleted"}>
        <IconButton
          svg={ICONS.file}
          size="xs"
          variant="ghost"
          tooltip="Open in Preview"
          onPress={() => previewFile(f().path)}
        />
        <Button
          variant="soft"
          size="xs"
          icon={ICONS.externalLink}
          label="Editor"
          onPress={() => void openPathInEditor(f().path)}
          style={{ paddingHorizontal: 5, paddingVertical: 2 }}
        />
      </If>
    </View>
  );
}

function DiffHunkRow(props: { hunk: () => DiffHunkSection }) {
  const h = () => props.hunk();
  return (
    <View
      style={{
        flexDirection: "row",
        alignItems: "center",
        gap: 8,
        paddingHorizontal: 8,
        paddingVertical: 3,
        marginTop: 2,
        backgroundColor: theme().accentSoft,
      }}
    >
      <Text style={{ fontSize: 10, fontFamily: "monospace", fontWeight: 600, color: theme().accentText }}>
        {`@@ -${h().oldStart},${h().oldCount} +${h().newStart},${h().newCount} @@`}
      </Text>
      <If when={Boolean(h().context)}>
        <Text
          numberOfLines={1}
          ellipsizeMode="tail"
          style={{ flex: 1, fontSize: 10, fontFamily: "monospace", color: theme().textSecondary }}
        >
          {h().context}
        </Text>
      </If>
    </View>
  );
}

function DiffNoteRow(props: { text: () => string }) {
  return (
    <Text style={{ fontSize: 11, fontStyle: "italic", color: theme().textMuted, padding: 8 }}>
      {props.text()}
    </Text>
  );
}

/**
 * Flattened, virtualized diff rows.
 *
 * The right panel used to render every hunk line of every changed file at once
 * (up to 2,000 lines x ~5 text nodes), which made live pane resizing re-shape
 * thousands of Pango layouts per frame (~250-330 ms per step). A `<List>` keeps
 * only the visible window mounted, so drag-resize stays cheap and long diffs
 * open instantly.
 */
type DiffRowView =
  | { kind: "file"; key: string; file: DiffFileSection }
  | { kind: "note"; key: string; text: string }
  | { kind: "hunk"; key: string; hunk: DiffHunkSection }
  | { kind: "line"; key: string; filePath: string; line: DiffLine }
  | { kind: "truncated"; key: string };

function DiffListRow(props: {
  row: () => DiffRowView;
  collapsedPaths: () => ReadonlySet<string>;
  onToggle: (path: string) => void;
}) {
  // <List> recycles slots by index rather than by key, so the row kind itself
  // must be evaluated reactively: the same slot can show a different row later.
  const kind = () => props.row().kind;
  const file = () => (props.row() as Extract<DiffRowView, { kind: "file" }>).file;

  return (
    <View>
      <If when={kind() === "file"}>
        <DiffFileHeaderRow
          file={file}
          collapsed={() => props.collapsedPaths().has(file().path)}
          onToggle={() => {
            const r = props.row();
            if (r.kind === "file") props.onToggle(r.file.path);
          }}
        />
      </If>
      <If when={kind() === "hunk"}>
        <DiffHunkRow hunk={() => (props.row() as Extract<DiffRowView, { kind: "hunk" }>).hunk} />
      </If>
      <If when={kind() === "line"}>
        <DiffRow
          line={() => (props.row() as Extract<DiffRowView, { kind: "line" }>).line}
          filePath={() => (props.row() as Extract<DiffRowView, { kind: "line" }>).filePath}
        />
      </If>
      <If when={kind() === "note"}>
        <DiffNoteRow text={() => (props.row() as Extract<DiffRowView, { kind: "note" }>).text} />
      </If>
      <If when={kind() === "truncated"}>
        <Text style={{ fontSize: 10, color: theme().warning, padding: 6 }}>
          Diff truncated at 2,000 lines. Select an individual file or use Open in Editor for full context.
        </Text>
      </If>
    </View>
  );
}

function parseDiffStats(diffText: string): Map<string, { additions: number; deletions: number }> {
  const map = new Map<string, { additions: number; deletions: number }>();
  let current = "";
  for (const line of diffText.split("\n")) {
    if (line.startsWith("diff --git ")) {
      const m = / b\/(.+)$/.exec(line);
      current = m ? m[1] : "";
      if (current && !map.has(current)) map.set(current, { additions: 0, deletions: 0 });
    } else if (current && line.startsWith("+") && !line.startsWith("+++")) {
      map.get(current)!.additions += 1;
    } else if (current && line.startsWith("-") && !line.startsWith("---")) {
      map.get(current)!.deletions += 1;
    }
  }
  return map;
}

function PanelTabButton(props: { tab: RightPanelTab; label: string }) {
  const active = () => rightPanelTab() === props.tab;
  return (
    <View
      onPress={() => openRightPanel(props.tab)}
      hoverStyle={{
        backgroundColor: active() ? theme().bgCard : theme().bgHover,
      }}
      activeStyle={{
        backgroundColor: active() ? theme().bgCard : theme().bgPressed,
      }}
      focusVisibleStyle={{
        outlineWidth: 2,
        outlineColor: theme().borderFocus,
        outlineOffset: 1,
      }}
      style={{
        flex: 1,
        alignItems: "center",
        paddingVertical: 5,
        borderRadius: 7,
        backgroundColor: active() ? theme().bgCard : "transparent",
        borderWidth: active() ? 1 : 0,
        borderColor: theme().border,
        transition: "background-color 110ms ease-out, border-color 110ms ease-out",
        focusable: true,
        cursor: "pointer",
      }}
    >
      <Text
        style={{
          fontSize: 11.5,
          fontWeight: active() ? 600 : 500,
          color: active() ? theme().text : theme().textMuted,
        }}
      >
        {props.label}
      </Text>
    </View>
  );
}

function GitDiffTab() {
  const loading = signal(false);
  const error = signal("");
  const repoAvailable = signal(true);
  const gitPresent = signal(true);
  const branches = signal<string[]>([]);
  const basePickerOpen = signal(false);
  const baseBtnRef = signal<ElementHandle | null>(null);
  const diffListRef = signal<ElementHandle | null>(null);
  const files = signal<GitChangedFile[]>([]);
  const parsedDiff = signal<UnifiedDiffResult>({ files: [], totalAdditions: 0, totalDeletions: 0 });
  const selectedPath = signal<string | null>(null);
  const diffTruncated = signal(false);
  const collapsedFiles = signal<ReadonlySet<string>>(new Set<string>());
  let generation = 0;

  const toggleCollapsed = (path: string) => {
    collapsedFiles.update((prev) => {
      const next = new Set(prev);
      if (next.has(path)) next.delete(path);
      else next.add(path);
      return next;
    });
  };

  const diffRows = computed<DiffRowView[]>(() => {
    const rows: DiffRowView[] = [];
    const collapsed = collapsedFiles();
    for (const file of parsedDiff().files) {
      rows.push({ kind: "file", key: `f:${file.path}`, file });
      if (collapsed.has(file.path)) continue;
      if (file.isBinary) {
        rows.push({
          kind: "note",
          key: `n:${file.path}`,
          text: "Binary file changed — open in editor or preview to inspect.",
        });
        continue;
      }
      if (file.hunks.length === 0) {
        rows.push({
          kind: "note",
          key: `n:${file.path}`,
          text:
            file.notes.length > 0
              ? file.notes.join(" · ")
              : "No textual hunks (mode/rename change or untracked file).",
        });
        continue;
      }
      for (const hunk of file.hunks) {
        rows.push({ kind: "hunk", key: `h:${hunk.id}`, hunk });
        for (let i = 0; i < hunk.lines.length; i++) {
          rows.push({ kind: "line", key: `l:${hunk.id}:${i}`, filePath: file.path, line: hunk.lines[i] });
        }
      }
    }
    if (diffTruncated()) rows.push({ kind: "truncated", key: "truncated" });
    return rows;
  });

  const diffStickyIndices = computed<number[]>(() => {
    const rows = diffRows();
    const indices: number[] = [];
    for (let i = 0; i < rows.length; i++) {
      if (rows[i].kind === "file") indices.push(i);
    }
    return indices;
  });

  const cwd = () => threadWorkspaceCwd(activeThread());
  const mode = () => gitDiffMode();

  const refresh = async () => {
    const gen = ++generation;
    const dir = cwd();
    const m = mode();
    const base = gitBaseBranch();
    const sel = selectedPath();
    loading.set(true);
    error.set("");
    const git = await loadGitHost();
    if (gen !== generation) return;
    if (!git) {
      gitPresent.set(false);
      repoAvailable.set(false);
      const fallback = activeThread()?.changedFiles ?? [];
      files.set(
        fallback.map((f) => ({
          path: f.path,
          status: "M",
          additions: f.additions,
          deletions: f.deletions,
        }))
      );
      const chosen = sel ? fallback.find((f) => f.path === sel) ?? fallback[0] : undefined;
      const raw = (chosen ? [chosen] : fallback)
        .flatMap((f) => [`diff --git a/${f.path} b/${f.path}`, ...f.lines])
        .join("\n");
      parsedDiff.set(parseUnifiedDiff(raw));
      diffTruncated.set(false);
      loading.set(false);
      return;
    }
    gitPresent.set(true);
    try {
      const isRepo = dir ? await git.isRepo(dir) : false;
      if (gen !== generation) return;
      repoAvailable.set(isRepo);
      if (!isRepo) {
        files.set([]);
        parsedDiff.set({ files: [], totalAdditions: 0, totalDeletions: 0 });
        loading.set(false);
        return;
      }
      if (branches().length === 0) {
        const b = await git.listBranches(dir).catch(() => [] as string[]);
        if (gen !== generation) return;
        branches.set(b);
      }
      const [status, rawDiff] = await Promise.all([
        git.status(dir),
        git.diff({
          cwd: dir,
          mode: m,
          ...(base ? { baseBranch: base } : {}),
          ...(sel ? { path: sel } : {}),
        }),
      ]);
      if (gen !== generation) return;
      const stats = parseDiffStats(rawDiff);
      const merged: GitChangedFile[] = status.map((s) => {
        const st = stats.get(s.path);
        const untracked = s.indexStatus === "?";
        return {
          path: s.path,
          status: untracked ? "?" : s.indexStatus !== " " ? s.indexStatus : s.workTreeStatus,
          additions: s.additions ?? st?.additions,
          deletions: s.deletions ?? st?.deletions,
          untracked,
        };
      });
      // Include any diffed files that were not in status (e.g. committed branch changes).
      for (const [path, st] of stats) {
        if (!merged.some((f) => f.path === path)) {
          merged.push({ path, status: "M", additions: st.additions, deletions: st.deletions });
        }
      }
      files.set(merged);
      const allLines = rawDiff.split("\n");
      if (allLines.length > 0 && allLines[allLines.length - 1] === "") allLines.pop();
      const truncated = allLines.length > 2000;
      diffTruncated.set(truncated);
      parsedDiff.set(parseUnifiedDiff(truncated ? allLines.slice(0, 2000).join("\n") : rawDiff));
      loading.set(false);
    } catch (err) {
      if (gen !== generation) return;
      error.set(err instanceof Error ? err.message : String(err));
      loading.set(false);
    }
  };

  effect(() => {
    // Track workspace, mode, base branch, thread switch, and turn-completion refresh nonce.
    cwd();
    mode();
    gitBaseBranch();
    activeThreadId();
    gitDiffRefreshNonce();
    selectedPath();
    void refresh();
  });

  const totalAdds = () => files().reduce((sum, f) => sum + (f.additions ?? 0), 0);
  const totalDels = () => files().reduce((sum, f) => sum + (f.deletions ?? 0), 0);

  const setMode = (m: GitDiffMode) => {
    gitDiffMode.set(m);
    persistPrefs();
  };

  return (
    <View style={{ flex: 1, flexDirection: "column", gap: 8, padding: 10 }}>
      {/* Toolbar */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 5, flexWrap: "wrap" }}>
        <Button
          variant={mode() === "uncommitted" ? "soft" : "surface"}
          size="xs"
          label="Uncommitted"
          onPress={() => setMode("uncommitted")}
        />
        <Button
          variant={mode() === "branch" ? "soft" : "surface"}
          size="xs"
          label="Branch vs Base"
          onPress={() => setMode("branch")}
        />
        <If when={mode() === "branch"}>
          <Button
            ref={baseBtnRef}
            variant="surface"
            size="xs"
            active={basePickerOpen()}
            label={gitBaseBranch() || "auto-base"}
            trailingText="▾"
            onPress={() => basePickerOpen.update((v) => !v)}
          />
        </If>
        <View style={{ flex: 1 }} />
        <IconButton
          svg={ICONS.refresh}
          size="xs"
          variant="ghost"
          onPress={() => requestGitDiffRefresh()}
        />
      </View>

      <If when={basePickerOpen() && mode() === "branch"}>
        <PopoverSurface
          anchor={baseBtnRef()}
          placement="bottom-start"
          offset={5}
          onDismiss={() => basePickerOpen.set(false)}
          style={{ width: 230 }}
        >
          <SectionLabel label="BASE BRANCH" />
          <Scroll style={{ maxHeight: 220, gap: 2 }}>
            <MenuRow
              label="Auto-detect base"
              description="origin/HEAD or main"
              selected={!gitBaseBranch()}
              onPress={() => {
                gitBaseBranch.set("");
                basePickerOpen.set(false);
                persistPrefs();
              }}
            />
            <Each of={branches()} key={(b) => b}>
              {(b) => (
                <MenuRow
                  label={b()}
                  selected={gitBaseBranch() === b()}
                  onPress={() => {
                    gitBaseBranch.set(b());
                    basePickerOpen.set(false);
                    persistPrefs();
                  }}
                />
              )}
            </Each>
          </Scroll>
        </PopoverSurface>
      </If>

      <If when={Boolean(error())}>
        <Text selectable={true} style={{ fontSize: 10, color: theme().danger }}>{error()}</Text>
      </If>

      <If when={!gitPresent()}>
        <Text style={{ fontSize: 10, fontStyle: "italic", color: theme().textMuted }}>
          host/git unavailable — showing thread diff snapshots (Simulator fallback).
        </Text>
      </If>
      <If when={gitPresent() && repoAvailable() && files().some((f) => f.untracked)}>
        <Text style={{ fontSize: 10, color: theme().textMuted }}>
          Untracked files (U) have no git diff yet — click a file icon to preview its contents.
        </Text>
      </If>
      <If when={gitPresent() && !repoAvailable() && !loading()}>
        <Text style={{ fontSize: 11, fontStyle: "italic", color: theme().textMuted }}>
          Not a git repository: {cwd() || "(no workspace)"}
        </Text>
      </If>

      {/* Summary + Changed Files List */}
      <View style={{ gap: 5 }}>
        <View style={{ flexDirection: "row", alignItems: "center", justifyContent: "space-between" }}>
          <Text
            onPress={() => selectedPath.set(null)}
            style={{
              fontSize: 10,
              fontWeight: "bold",
              color: selectedPath() === null ? theme().accentText : theme().textSecondary,
              cursor: "pointer",
            }}
          >
            CHANGED FILES ({files().length}) {loading() ? "· loading..." : ""}
          </Text>
          <View style={{ flexDirection: "row", gap: 6 }}>
            <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().success }}>+{totalAdds()}</Text>
            <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().danger }}>-{totalDels()}</Text>
          </View>
        </View>

        <If when={files().length === 0 && !loading() && (repoAvailable() || !gitPresent())}>
          <Text style={{ fontSize: 11, fontStyle: "italic", color: theme().textMuted }}>
            Working tree clean — no changes {mode() === "branch" ? "vs base" : ""}.
          </Text>
        </If>

        <Scroll style={{ maxHeight: 150, flexShrink: 0, gap: 2 }}>
          <Each of={files()} key={(f) => f.path}>
            {(f) => {
              const selected = () => selectedPath() === f().path;
              const jumpOrSelectFile = () => {
                const path = f().path;
                const rows = diffRows();
                const rowIdx = rows.findIndex((r) => r.kind === "file" && r.file.path === path);
                if (rowIdx >= 0 && selectedPath() === null) {
                  if (collapsedFiles().has(path)) toggleCollapsed(path);
                  diffListRef()?.scrollToIndex({ index: rowIdx, align: "start", animated: true });
                  return;
                }
                selectedPath.update((cur) => (cur === path ? null : path));
              };
              return (
                <View
                  onPress={jumpOrSelectFile}
                  hoverStyle={{
                    backgroundColor: selected() ? theme().bgActiveHover : theme().bgHover,
                  }}
                  activeStyle={{
                    backgroundColor: selected() ? theme().bgActiveHover : theme().bgPressed,
                  }}
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    gap: 6,
                    paddingHorizontal: 6,
                    paddingVertical: 4,
                    borderRadius: 5,
                    backgroundColor: selected() ? theme().bgActive : "transparent",
                    cursor: "pointer",
                  }}
                >
                  <Text
                    style={{
                      width: 16,
                      fontSize: 10,
                      fontWeight: "bold",
                      color: statusBadgeColor(f().status),
                    }}
                  >
                    {statusBadgeLabel(f().status)}
                  </Text>
                  <Text
                    numberOfLines={1}
                    ellipsizeMode="middle"
                    style={{ flex: 1, fontSize: 11, fontFamily: "monospace", color: theme().text }}
                  >
                    {f().path}
                  </Text>
                  <If when={f().additions !== undefined}>
                    <Text style={{ fontSize: 10.5, fontWeight: 600, fontVariant: "tabular-nums", color: theme().success }}>
                      +{f().additions ?? 0}
                    </Text>
                  </If>
                  <If when={f().deletions !== undefined}>
                    <Text style={{ fontSize: 10.5, fontWeight: 600, fontVariant: "tabular-nums", color: theme().danger }}>
                      -{f().deletions ?? 0}
                    </Text>
                  </If>
                  <IconButton
                    svg={ICONS.file}
                    size="xs"
                    variant="ghost"
                    tooltip="Open in Preview"
                    onPress={() => {
                      const dir = cwd();
                      if (dir) void openFilePreview(dir, f().path);
                    }}
                  />
                </View>
              );
            }}
          </Each>
        </Scroll>
      </View>

      {/* Unified Diff View: virtualized flat list of file headers, hunks and lines */}
      <If when={parsedDiff().files.length === 0 && !loading()}>
        <Text style={{ fontSize: 11, fontStyle: "italic", color: theme().textMuted, padding: 6 }}>
          {selectedPath()
            ? files().find((f) => f.path === selectedPath())?.untracked
              ? "Untracked file — click the file icon above to inspect its contents in Preview."
              : "No diff for selected file."
            : "No textual diff to display. Select a changed file above or refresh."}
        </Text>
      </If>
      <List
        ref={diffListRef}
        data={diffRows()}
        estimatedItemHeight={17}
        stickyHeaderIndices={diffStickyIndices()}
        overscan={12}
        key={(r) => r.key}
        style={{ flex: 1 }}
      >
        {(row) => (
          <DiffListRow
            row={row}
            collapsedPaths={() => collapsedFiles()}
            onToggle={toggleCollapsed}
          />
        )}
      </List>
    </View>
  );
}

interface PreviewLine {
  n: number;
}

function syntaxTokenColor(kind: SyntaxTokenKind): string {
  return theme().syntax[kind] ?? theme().syntax.plain;
}

function FilePreviewTab() {
  const pathInput = signal("");
  const openingEditor = signal(false);
  const previewListRef = signal<ElementHandle | null>(null);
  // Lazy windowed highlighting: opening a 1 MiB file only tokenizes the first screen;
  // recycled <List> rows tokenize newly visible lines on demand (<= 200 lines per jump).
  const session = computed<FileHighlightSession | null>(() => {
    const p = filePreview();
    if (!p || !p.content) return null;
    const s = new FileHighlightSession(p.content, inferLanguage(p.path));
    s.warm(120);
    return s;
  });
  const lines = computed<PreviewLine[]>(() => {
    const total = session()?.totalLines ?? 0;
    const out: PreviewLine[] = new Array(total);
    for (let i = 0; i < total; i++) out[i] = { n: i + 1 };
    return out;
  });

  // Jump cleanly to the requested line whenever File Preview opens a file with a line target.
  effect(() => {
    const p = filePreview();
    const total = lines().length;
    if (!p || p.loading || p.error || !p.line || total === 0) return;
    const targetIdx = Math.max(0, Math.min(total - 1, p.line - 1));
    queueMicrotask(() => {
      previewListRef()?.scrollToIndex({ index: targetIdx, align: "center", animated: true });
    });
  });

  const openTypedPath = () => {
    const t = activeThread();
    const dir = threadWorkspaceCwd(t);
    const p = pathInput().trim();
    if (!dir || !p) return;
    void openFilePreview(dir, p);
  };

  const openInEditor = () => {
    const p = filePreview();
    if (!p || openingEditor()) return;
    openingEditor.set(true);
    void import("host/fs")
      .then((fs) => fs.openInEditor({ path: p.absPath, ...(p.line ? { line: p.line } : {}) }))
      .then(() => showToast(`Opened ${p.path} in editor`))
      .catch((err: unknown) => showToast(`Open in editor failed: ${err instanceof Error ? err.message : String(err)}`))
      .finally(() => openingEditor.set(false));
  };

  return (
    <View style={{ flex: 1, flexDirection: "column", padding: 10, gap: 8 }}>
      <View style={{ flexDirection: "row", gap: 5, alignItems: "center" }}>
        <Input
          value={pathInput()}
          placeholder="Workspace path (e.g. src/main.ts)"
          placeholderTextColor={theme().textMuted}
          caretColor={theme().caret}
          onChangeText={pathInput.set}
          onSubmit={openTypedPath}
          style={{
            flex: 1,
            fontSize: 11,
            fontFamily: "monospace",
            color: theme().text,
            backgroundColor: theme().bgCardAlt,
            paddingHorizontal: 7,
            paddingVertical: 5,
            borderRadius: 5,
            borderWidth: 1,
            borderColor: theme().borderSubtle,
          }}
        />
        <Button
          variant="soft"
          size="xs"
          icon={ICONS.externalLink}
          disabled={!filePreview() || openingEditor()}
          label={openingEditor() ? "Opening..." : "Open in Editor"}
          onPress={openInEditor}
        />
      </View>

      <If when={filePreview() === null}>
        <View style={{ flex: 1, alignItems: "center", justifyContent: "center", padding: 16, gap: 6 }}>
          <Icon svg={ICONS.file} size={24} color={theme().textMuted} />
          <Text style={{ fontSize: 12, fontWeight: 600, color: theme().textSecondary }}>
            No file selected
          </Text>
          <Text style={{ fontSize: 11, color: theme().textMuted, textAlign: "center" }}>
            Click a changed file in Diff or a file reference in the timeline, or type a workspace path above.
          </Text>
        </View>
      </If>

      <If when={filePreview() !== null}>
        <View style={{ gap: 4 }}>
          <View style={{ flexDirection: "row", alignItems: "center", justifyContent: "space-between", gap: 6 }}>
            <Text numberOfLines={1} ellipsizeMode="middle" style={{ flex: 1, fontSize: 11, fontFamily: "monospace", color: theme().accentText }}>
              {filePreview()?.path}
            </Text>
            <View
              style={{
                paddingHorizontal: 6,
                paddingVertical: 1,
                borderRadius: 4,
                backgroundColor: theme().bgCardAlt,
                borderWidth: 1,
                borderColor: theme().borderSubtle,
              }}
            >
              <Text style={{ fontSize: 9, fontWeight: 600, fontFamily: "monospace", color: theme().textSecondary }}>
                {session()?.language ?? "plain"}
              </Text>
            </View>
            <Text style={{ fontSize: 10, color: theme().textMuted }}>
              {formatByteSize(filePreview()?.sizeBytes ?? 0)}
            </Text>
          </View>
          <If when={Boolean(filePreview()?.truncated)}>
            <View style={{ paddingHorizontal: 7, paddingVertical: 4, borderRadius: 4, backgroundColor: theme().warningSoft }}>
              <Text style={{ fontSize: 10, color: theme().warning }}>
                Preview capped at 1 MiB ({formatByteSize(filePreview()?.sizeBytes ?? 0)} total). Open in Editor for the full file.
              </Text>
            </View>
          </If>
          <If when={Boolean(filePreview()?.error)}>
            <Text selectable={true} style={{ fontSize: 11, color: theme().danger }}>
              {filePreview()?.error}
            </Text>
          </If>
          <If when={Boolean(filePreview()?.loading)}>
            <Text style={{ fontSize: 11, fontStyle: "italic", color: theme().textMuted }}>Loading file...</Text>
          </If>
        </View>

        <If when={!filePreview()?.loading && !filePreview()?.error}>
          <View
            style={{
              flex: 1,
              borderRadius: 7,
              borderWidth: 1,
              borderColor: theme().borderSubtle,
              backgroundColor: theme().bgCode,
              overflow: "hidden",
            }}
          >
            <List
              ref={previewListRef}
              data={lines()}
              itemHeight={17}
              overscan={12}
              key={(l) => l.n}
              style={{ flex: 1 }}
            >
              {(line) => (
                <View style={{ flexDirection: "row", height: 17, paddingRight: 8 }}>
                  <View
                    onPress={() => {
                      const fp = filePreview();
                      if (!fp) return;
                      const toks = session()?.getLine(line().n - 1) ?? [];
                      const text = toks.map((t) => t.text).join("");
                      insertCodeReviewReference(fp.path, line().n, text);
                    }}
                    tooltip={{ content: "Comment / Ask about this line", placement: "left" }}
                    hoverStyle={{ backgroundColor: theme().accentSoft }}
                    style={{
                      width: 42,
                      paddingRight: 8,
                      justifyContent: "center",
                      backgroundColor: filePreview()?.line === line().n ? theme().accentSoft : "transparent",
                      cursor: "pointer",
                    }}
                  >
                    <Text
                      style={{
                        fontSize: 10,
                        lineHeight: 17,
                        fontFamily: "monospace",
                        fontVariant: "tabular-nums",
                        color: filePreview()?.line === line().n ? theme().accentText : theme().textMuted,
                        textAlign: "right",
                      }}
                    >
                      {String(line().n)}
                    </Text>
                  </View>
                  {(() => {
                    const tokens = () => session()?.getLine(line().n - 1) ?? [];
                    return (
                      <Text
                        selectable={true}
                        selectionColor={theme().selection}
                        numberOfLines={1}
                        style={{
                          flex: 1,
                          fontSize: 11,
                          lineHeight: 17,
                          fontFamily: "monospace",
                          color: theme().syntax.plain,
                        }}
                      >
                        <If when={tokens().length > 0} else={<Span>{" "}</Span>}>
                          <Each of={tokens()}>
                            {(tok) => <Span style={{ color: syntaxTokenColor(tok().kind) }}>{tok().text}</Span>}
                          </Each>
                        </If>
                      </Text>
                    );
                  })()}
                </View>
              )}
            </List>
          </View>
        </If>
      </If>
    </View>
  );
}

function DetailsTab() {
  const t = () => activeThread();
  const tel = () => t()?.telemetry;
  const pct = () => {
    const v = tel();
    if (!v?.maxTokens || v.maxTokens <= 0) return 0;
    return Math.max(0, Math.min(100, Math.round((v.usedTokens / v.maxTokens) * 100)));
  };

  return (
    <Scroll style={{ flex: 1, padding: 12, gap: 14 }}>
      <View style={{ gap: 7 }}>
        <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().textSecondary }}>
          Context & Cost Telemetry
        </Text>
        <If
          when={Boolean(tel())}
          else={
            <Text style={{ fontSize: 11, fontStyle: "italic", color: theme().textMuted }}>
              No telemetry yet — send a prompt to measure context occupancy and billed cost.
            </Text>
          }
        >
          <View style={{ padding: 9, borderRadius: 8, backgroundColor: theme().bgCard, borderWidth: 1, borderColor: theme().borderSubtle, gap: 6 }}>
            <View style={{ flexDirection: "row", justifyContent: "space-between", alignItems: "center" }}>
              <Text style={{ fontSize: 11, color: theme().textSecondary }}>Context Window</Text>
              <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().accentText }}>
                {fmtTokens(tel()?.usedTokens)} / {fmtTokens(tel()?.maxTokens)} ({pct()}%)
              </Text>
            </View>
            <View style={{ height: 6, borderRadius: 3, backgroundColor: theme().bgCode, overflow: "hidden" }}>
              <View style={{ width: `${pct()}%`, height: 6, backgroundColor: pct() > 85 ? theme().warning : theme().accent }} />
            </View>
            <View style={{ flexDirection: "row", justifyContent: "space-between" }}>
              <Text style={{ fontSize: 10, color: theme().textMuted }}>
                In {fmtTokens(tel()?.inputTokens)} · Out {fmtTokens(tel()?.outputTokens)}
              </Text>
              <Text style={{ fontSize: 10, color: theme().textMuted }}>
                Cache R {fmtTokens(tel()?.cacheReadTokens)} · W {fmtTokens(tel()?.cacheWriteTokens)}
              </Text>
            </View>
            <View style={{ flexDirection: "row", justifyContent: "space-between", paddingTop: 5, borderTopWidth: 1, borderTopColor: theme().borderSubtle }}>
              <Text style={{ fontSize: 11, color: theme().textSecondary }}>Session Cost</Text>
              <Text style={{ fontSize: 12, fontWeight: "bold", color: theme().success }}>
                {tel()?.hasKnownCost ? `$${(tel()?.totalCostUsd ?? 0).toFixed(5)}` : "unknown / free"}
              </Text>
            </View>
          </View>
        </If>

        <If when={transportMode() === "pike"}>
          <View style={{ flexDirection: "row", gap: 6, flexWrap: "wrap" }}>
            <Button
              variant="surface"
              size="xs"
              label="Hydrate Full History"
              onPress={() => void hydratePikeHistory()}
            />
            <Button
              variant="surface"
              size="xs"
              label="Compact Context"
              onPress={() => void compactPikeSession()}
            />
          </View>
        </If>
      </View>

      <View style={{ gap: 6 }}>
        <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().textSecondary }}>Desktop Actions</Text>
        <View
          onPress={() => {
            const sel = Selection.getText();
            if (!sel) {
              showToast("Drag across message text first to select");
              return;
            }
            void Selection.copy().then(() => showToast(`Copied ${sel.length} chars`));
          }}
          hoverStyle={{ backgroundColor: theme().bgHover, borderColor: theme().borderHover }}
          activeStyle={{ backgroundColor: theme().bgPressed }}
          style={{ flexDirection: "row", alignItems: "center", gap: 8, paddingHorizontal: 10, paddingVertical: 7, borderRadius: 7, backgroundColor: theme().bgCard, borderWidth: 1, borderColor: theme().borderSubtle, cursor: "pointer" }}
        >
          <Icon svg={ICONS.copy} size={13} color={theme().accent} />
          <Text style={{ fontSize: 12, color: theme().text }}>Copy Active Selection</Text>
        </View>
        <View
          onPress={() => {
            void notify({
              title: "cppsh ADE Workbench",
              body: `Active thread: ${activeThread()?.title ?? "None"}`,
              priority: "normal",
            }).catch((err: unknown) => showToast(`Notify failed: ${String(err)}`));
          }}
          hoverStyle={{ backgroundColor: theme().bgHover, borderColor: theme().borderHover }}
          activeStyle={{ backgroundColor: theme().bgPressed }}
          style={{ flexDirection: "row", alignItems: "center", gap: 8, paddingHorizontal: 10, paddingVertical: 7, borderRadius: 7, backgroundColor: theme().bgCard, borderWidth: 1, borderColor: theme().borderSubtle, cursor: "pointer" }}
        >
          <Icon svg={ICONS.bell} size={13} color={theme().warning} />
          <Text style={{ fontSize: 12, color: theme().text }}>Send Desktop Notification</Text>
        </View>
      </View>

      <View style={{ gap: 6 }}>
        <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().textSecondary }}>
          Transport & Event Log
        </Text>
        <View style={{ gap: 5 }}>
          <Each of={transportLogs()} key={(e) => e.id}>
            {(entry) => (
              <View
                style={{
                  paddingHorizontal: 8,
                  paddingVertical: 6,
                  borderRadius: 6,
                  backgroundColor: theme().bgCode,
                  borderLeftWidth: 2,
                  borderLeftColor: channelColor(entry().channel),
                  gap: 2,
                }}
              >
                <View style={{ flexDirection: "row", justifyContent: "space-between", gap: 6 }}>
                  <Text style={{ fontSize: 10, fontWeight: "bold", color: channelColor(entry().channel) }}>
                    {entry().channel.toUpperCase()}
                  </Text>
                  <Text style={{ fontSize: 10, color: theme().textMuted }}>{entry().time}</Text>
                </View>
                <Text numberOfLines={2} ellipsizeMode="tail" style={{ fontSize: 11, color: theme().textSecondary }}>
                  {entry().summary}
                </Text>
              </View>
            )}
          </Each>
        </View>
      </View>
    </Scroll>
  );
}

export function RightPanel() {
  const exporting = signal(false);
  const tel = () => activeThread()?.telemetry;
  const pct = () => {
    const v = tel();
    if (!v?.maxTokens || v.maxTokens <= 0) return null;
    return Math.round((v.usedTokens / v.maxTokens) * 100);
  };

  const doExport = () => {
    const t = activeThread();
    if (!t || exporting()) return;
    exporting.set(true);
    void exportThreadTranscript(t)
      .then((target) => {
        if (target) {
          pushLog("desktop", `Exported transcript to ${target}`);
          showToast(`Exported ${target.slice(target.lastIndexOf("/") + 1)}`);
        }
      })
      .catch((err: unknown) => showToast(`Export failed: ${err instanceof Error ? err.message : String(err)}`))
      .finally(() => exporting.set(false));
  };

  return (
    <View
      style={{
        width: inspectorWidth(),
        backgroundColor: theme().bgInspector,
        borderLeftWidth: 1,
        borderLeftColor: theme().borderSubtle,
        flexDirection: "column",
      }}
    >
      {/* Segmented Pill Tabs Header (t3code style) */}
      <View
        style={{
          paddingHorizontal: 8,
          paddingVertical: 7,
          borderBottomWidth: 1,
          borderBottomColor: theme().borderSubtle,
        }}
      >
        <View
          style={{
            flexDirection: "row",
            gap: 2,
            padding: 3,
            borderRadius: 9,
            backgroundColor: theme().bgCode,
          }}
        >
          <PanelTabButton tab="diff" label="Changes" />
          <PanelTabButton tab="preview" label="Preview" />
          <PanelTabButton tab="details" label="Details" />
        </View>
      </View>

      {/* Active Tab Body */}
      <If when={rightPanelTab() === "diff"}>
        <GitDiffTab />
      </If>
      <If when={rightPanelTab() === "preview"}>
        <FilePreviewTab />
      </If>
      <If when={rightPanelTab() === "details"}>
        <DetailsTab />
      </If>

      {/* Persistent Telemetry & Export Footer */}
      <View
        style={{
          paddingHorizontal: 10,
          paddingVertical: 7,
          borderTopWidth: 1,
          borderTopColor: theme().borderSubtle,
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          gap: 8,
        }}
      >
        <View style={{ flex: 1, gap: 1 }}>
          <Text numberOfLines={1} style={{ fontSize: 10.5, fontWeight: 500, fontVariant: "tabular-nums", color: theme().textSecondary }}>
            {tel()
              ? `ctx ${fmtTokens(tel()?.usedTokens)}/${fmtTokens(tel()?.maxTokens)}${pct() !== null ? ` (${pct()}%)` : ""}`
              : "ctx —"}
          </Text>
          <Text numberOfLines={1} style={{ fontSize: 10, fontVariant: "tabular-nums", color: theme().textMuted }}>
            {tel()?.hasKnownCost ? `$${(tel()?.totalCostUsd ?? 0).toFixed(4)} session` : "cost unknown"}
          </Text>
        </View>
        <Button
          variant="surface"
          size="xs"
          icon={ICONS.download}
          iconColor={theme().success}
          disabled={!activeThread() || exporting()}
          label={exporting() ? "Exporting..." : "Export"}
          onPress={doExport}
        />
      </View>
    </View>
  );
}
