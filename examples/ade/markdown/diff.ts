/**
 * Unified `git diff` parser for cppsh ADE's Right Panel diff viewer.
 *
 * Parses multi-file patches (including plain `---`/`+++` unified diffs, renames,
 * binary files, mode changes, and `\ No newline at end of file` markers) into
 * structured file sections -> hunks -> numbered lines.
 */

export type DiffLineKind = "add" | "del" | "context" | "meta";

export interface DiffLine {
  kind: DiffLineKind;
  oldLine?: number;
  newLine?: number;
  /** Line body without the leading `+`, `-`, or space marker. */
  content: string;
  /** Original line including its marker. */
  raw: string;
}

export interface DiffHunkSection {
  id: string;
  header: string;
  oldStart: number;
  oldCount: number;
  newStart: number;
  newCount: number;
  context: string;
  lines: DiffLine[];
}

export type DiffFileStatus = "modified" | "added" | "deleted" | "renamed" | "binary" | "untracked";

export interface DiffFileSection {
  id: string;
  oldPath: string;
  newPath: string;
  path: string;
  status: DiffFileStatus;
  additions: number;
  deletions: number;
  isBinary: boolean;
  hunks: DiffHunkSection[];
  notes: string[];
}

export interface UnifiedDiffResult {
  files: DiffFileSection[];
  totalAdditions: number;
  totalDeletions: number;
}

const HUNK_RE = /^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@(?:[ \t](.*))?$/;

function unquoteGitPath(p: string): string {
  let s = p.trim();
  if (s.startsWith('"') && s.endsWith('"') && s.length >= 2) {
    try {
      s = JSON.parse(s) as string;
    } catch {
      s = s.slice(1, -1);
    }
  }
  return s;
}

function stripPrefix(p: string): string {
  const s = unquoteGitPath(p);
  if (s === "/dev/null") return "/dev/null";
  if (s.startsWith("a/") || s.startsWith("b/")) return s.slice(2);
  return s;
}

function parseDiffGitHeader(line: string): { oldPath: string; newPath: string } | null {
  const rest = line.slice("diff --git ".length).trim();
  if (rest.startsWith('"')) {
    // Quoted paths: "a/foo bar" "b/foo bar"
    const m = /^("(?:[^"\\]|\\.)*")[ \t]+("(?:[^"\\]|\\.)*")$/.exec(rest);
    if (m) return { oldPath: stripPrefix(m[1]), newPath: stripPrefix(m[2]) };
  }
  const idx = rest.indexOf(" b/");
  if (idx > 0) {
    return {
      oldPath: stripPrefix(rest.slice(0, idx)),
      newPath: stripPrefix(rest.slice(idx + 1)),
    };
  }
  const parts = rest.split(/\s+/);
  if (parts.length >= 2) {
    return { oldPath: stripPrefix(parts[0]), newPath: stripPrefix(parts[1]) };
  }
  return null;
}

function cleanPatchPath(raw: string): string {
  // Strip trailing timestamp after TAB in `--- a/foo\t2024-01-01 ...`
  const tab = raw.indexOf("\t");
  const p = tab >= 0 ? raw.slice(0, tab) : raw;
  return stripPrefix(p.trim());
}

export function parseUnifiedDiff(raw: string, fallbackPath = "changes"): UnifiedDiffResult {
  const files: DiffFileSection[] = [];
  if (!raw.trim()) return { files, totalAdditions: 0, totalDeletions: 0 };

  const lines = raw.split("\n");
  let current: DiffFileSection | null = null;
  let hunk: DiffHunkSection | null = null;
  let oldNo = 0;
  let newNo = 0;
  let oldRemaining = 0;
  let newRemaining = 0;
  let totalAdditions = 0;
  let totalDeletions = 0;
  let sawGitHeader = false;

  const finishHunk = () => {
    if (current && hunk) {
      current.hunks.push(hunk);
    }
    hunk = null;
  };

  const ensureFile = (): DiffFileSection => {
    if (!current) {
      current = {
        id: `df${files.length}`,
        oldPath: fallbackPath,
        newPath: fallbackPath,
        path: fallbackPath,
        status: "modified",
        additions: 0,
        deletions: 0,
        isBinary: false,
        hunks: [],
        notes: [],
      };
      files.push(current);
    }
    return current;
  };

  for (let i = 0; i < lines.length; i++) {
    let line = lines[i];
    if (line.endsWith("\r")) line = line.slice(0, -1);

    if (line.startsWith("diff --git ")) {
      finishHunk();
      const paths = parseDiffGitHeader(line);
      current = {
        id: `df${files.length}`,
        oldPath: paths?.oldPath ?? fallbackPath,
        newPath: paths?.newPath ?? fallbackPath,
        path: paths?.newPath ?? paths?.oldPath ?? fallbackPath,
        status: "modified",
        additions: 0,
        deletions: 0,
        isBinary: false,
        hunks: [],
        notes: [],
      };
      files.push(current);
      sawGitHeader = true;
      continue;
    }

    const hm = HUNK_RE.exec(line);
    if (hm) {
      const f = ensureFile();
      finishHunk();
      const oldStart = Number(hm[1]);
      const oldCount = hm[2] !== undefined ? Number(hm[2]) : 1;
      const newStart = Number(hm[3]);
      const newCount = hm[4] !== undefined ? Number(hm[4]) : 1;
      oldNo = oldStart;
      newNo = newStart;
      oldRemaining = oldCount;
      newRemaining = newCount;
      hunk = {
        id: `${f.id}-h${f.hunks.length}`,
        header: line,
        oldStart,
        oldCount,
        newStart,
        newCount,
        context: hm[5] ?? "",
        lines: [],
      };
      continue;
    }

    if (hunk) {
      // Inside a hunk: `+`, `-`, ` `, `\ No newline...`, or blank context lines stripped by tools.
      if (line.startsWith("+")) {
        hunk.lines.push({ kind: "add", newLine: newNo++, content: line.slice(1), raw: line });
        if (current) {
          current.additions++;
          totalAdditions++;
        }
        newRemaining--;
        continue;
      }
      if (line.startsWith("-")) {
        hunk.lines.push({ kind: "del", oldLine: oldNo++, content: line.slice(1), raw: line });
        if (current) {
          current.deletions++;
          totalDeletions++;
        }
        oldRemaining--;
        continue;
      }
      if (line.startsWith("\\")) {
        hunk.lines.push({ kind: "meta", content: line, raw: line });
        continue;
      }
      if (line.startsWith(" ") || (line === "" && i < lines.length - 1 && oldRemaining > 0 && newRemaining > 0)) {
        const body = line.startsWith(" ") ? line.slice(1) : "";
        hunk.lines.push({ kind: "context", oldLine: oldNo++, newLine: newNo++, content: body, raw: line });
        oldRemaining--;
        newRemaining--;
        continue;
      }
      // Any other line ends the hunk and is re-processed as a header below.
      finishHunk();
    }

    if (line.startsWith("--- ")) {
      const oldP = cleanPatchPath(line.slice(4));
      if (!current || (sawGitHeader && current.hunks.length > 0) || (!sawGitHeader && current.hunks.length > 0)) {
        finishHunk();
        current = {
          id: `df${files.length}`,
          oldPath: oldP,
          newPath: oldP,
          path: oldP,
          status: oldP === "/dev/null" ? "added" : "modified",
          additions: 0,
          deletions: 0,
          isBinary: false,
          hunks: [],
          notes: [],
        };
        files.push(current);
      } else {
        const f = ensureFile();
        f.oldPath = oldP;
        if (oldP === "/dev/null") f.status = "added";
      }
      continue;
    }

    if (line.startsWith("+++ ")) {
      const f = ensureFile();
      const newP = cleanPatchPath(line.slice(4));
      f.newPath = newP;
      if (newP === "/dev/null") {
        f.status = "deleted";
        f.path = f.oldPath;
      } else {
        f.path = newP;
        if (f.oldPath === "/dev/null") f.status = "added";
      }
      continue;
    }

    if (!current) continue;

    if (line.startsWith("new file mode")) {
      current.status = "added";
      continue;
    }
    if (line.startsWith("deleted file mode")) {
      current.status = "deleted";
      continue;
    }
    if (line.startsWith("rename from ")) {
      current.status = "renamed";
      current.oldPath = unquoteGitPath(line.slice("rename from ".length));
      continue;
    }
    if (line.startsWith("rename to ")) {
      current.status = "renamed";
      current.newPath = unquoteGitPath(line.slice("rename to ".length));
      current.path = current.newPath;
      continue;
    }
    if (line.startsWith("Binary files ") || line.startsWith("GIT binary patch")) {
      current.isBinary = true;
      if (current.status === "modified") current.status = "binary";
      continue;
    }
    if (
      line.startsWith("index ") ||
      line.startsWith("old mode ") ||
      line.startsWith("new mode ") ||
      line.startsWith("similarity index ") ||
      line.startsWith("dissimilarity index ")
    ) {
      if (line.startsWith("old mode ") || line.startsWith("new mode ") || line.startsWith("similarity index ")) {
        current.notes.push(line);
      }
      continue;
    }
  }

  finishHunk();
  return { files, totalAdditions, totalDeletions };
}

/** Formats a compact hunk range label like `-214,6 +214,20`. */
export function formatHunkRange(h: DiffHunkSection): string {
  return `-${h.oldStart},${h.oldCount} +${h.newStart},${h.newCount}`;
}
