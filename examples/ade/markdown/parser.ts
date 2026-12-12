/**
 * Incremental block-level + inline Markdown parser optimized for streaming AI replies.
 *
 * Key properties:
 * - Splits finalized prefix blocks from the active streaming tail. Appending tokens only
 *   re-parses the tail block; finalized block objects keep reference identity so `<Each>`
 *   skips both DOM recreation and reactive signal notifications for earlier blocks.
 * - Repairs unclosed fenced code blocks at EOF (marks `closed: false`) without swallowing
 *   earlier blocks.
 * - Zero dependencies, single-pass scanners (no catastrophic regex backtracking).
 */

export type InlineKind = "text" | "bold" | "italic" | "strike" | "code" | "link";

export interface InlineSpan {
  kind: InlineKind;
  text: string;
  children?: InlineSpan[];
  href?: string;
  filePath?: string;
  line?: number;
  column?: number;
}

export type TableAlign = "left" | "center" | "right";

export interface MarkdownListItem {
  text: string;
  spans: InlineSpan[];
  checked?: boolean;
  ordered: boolean;
  number?: number;
  depth: number;
}

interface BlockBase {
  id: string;
  complete: boolean;
}

export type MarkdownBlock =
  | (BlockBase & {
      type: "heading";
      level: 1 | 2 | 3 | 4;
      text: string;
      spans: InlineSpan[];
    })
  | (BlockBase & {
      type: "paragraph";
      text: string;
      spans: InlineSpan[];
    })
  | (BlockBase & {
      type: "code";
      language: string;
      code: string;
      /** False when the closing fence has not arrived yet (streaming repair). */
      closed: boolean;
    })
  | (BlockBase & {
      type: "blockquote";
      text: string;
      spans: InlineSpan[];
      blocks: MarkdownBlock[];
    })
  | (BlockBase & {
      type: "list";
      ordered: boolean;
      start: number;
      items: MarkdownListItem[];
    })
  | (BlockBase & {
      type: "table";
      headerText: string[];
      headers: InlineSpan[][];
      aligns: TableAlign[];
      rowText: string[][];
      rows: InlineSpan[][][];
    })
  | (BlockBase & {
      type: "hr";
    });

export interface MarkdownDocument {
  source: string;
  blocks: MarkdownBlock[];
  /** Number of leading blocks that kept reference identity from the previous update. */
  reusedBlocks: number;
  /** Number of leading blocks that are finalized and will never change on append. */
  completeCount: number;
}

export interface BlockParseResult {
  blocks: MarkdownBlock[];
  completeCount: number;
  /** Source offset where the first incomplete block begins (or src.length if all complete). */
  tailOffset: number;
}

const MAX_INLINE_DEPTH = 8;

function isBlank(line: string): boolean {
  for (let i = 0; i < line.length; i++) {
    const c = line.charCodeAt(i);
    if (c !== 32 && c !== 9 && c !== 13) return false;
  }
  return true;
}

function leadingSpaces(line: string): number {
  let n = 0;
  while (n < line.length && line[n] === " ") n++;
  return n;
}

interface LineView {
  text: string;
  start: number;
  end: number;
  next: number;
  hasNewline: boolean;
}

function readLine(src: string, pos: number): LineView {
  const nl = src.indexOf("\n", pos);
  if (nl < 0) {
    return { text: src.slice(pos), start: pos, end: src.length, next: src.length, hasNewline: false };
  }
  const rawEnd = nl > pos && src[nl - 1] === "\r" ? nl - 1 : nl;
  return { text: src.slice(pos, rawEnd), start: pos, end: rawEnd, next: nl + 1, hasNewline: true };
}

const ATX_RE = /^ {0,3}(#{1,4})(?:[ \t]+(.*)|[ \t]*)$/;
const HR_RE = /^ {0,3}(?:(?:-[ \t]*){3,}|(?:\*[ \t]*){3,}|(?:_[ \t]*){3,})$/;
const FENCE_RE = /^ {0,3}(`{3,}|~{3,})[ \t]*(.*)$/;
const QUOTE_RE = /^ {0,3}>[ \t]?(.*)$/;
const UL_RE = /^( *)([-*+])[ \t]+(.*)$/;
const OL_RE = /^( *)(\d{1,9})[.)][ \t]+(.*)$/;
const SETEXT_RE = /^ {0,3}(=+|-+)[ \t]*$/;
const TASK_RE = /^\[([ xX])\][ \t]+([\s\S]*)$/;

interface ListMarker {
  ordered: boolean;
  indent: number;
  markerLen: number;
  number: number;
  content: string;
}

function matchListMarker(line: string): ListMarker | null {
  if (line.length < 2) return null;
  const indent = leadingSpaces(line);
  if (indent >= line.length) return null;
  const ch = line[indent];
  if (ch === "-" || ch === "*" || ch === "+") {
    if (line.length > indent + 1 && line[indent + 1] !== " " && line[indent + 1] !== "\t") return null;
    let p = indent + 1;
    while (p < line.length && (line[p] === " " || line[p] === "\t")) p++;
    if (p >= line.length) return null;
    return { ordered: false, indent, markerLen: p - indent, number: 0, content: line.slice(p) };
  }
  if (ch >= "0" && ch <= "9") {
    let p = indent;
    while (p < line.length && line[p] >= "0" && line[p] <= "9") p++;
    const digits = p - indent;
    if (digits < 1 || digits > 9 || (line[p] !== "." && line[p] !== ")")) return null;
    if (p + 1 < line.length && line[p + 1] !== " " && line[p + 1] !== "\t") return null;
    p++;
    while (p < line.length && (line[p] === " " || line[p] === "\t")) p++;
    if (p >= line.length) return null;
    return {
      ordered: true,
      indent,
      markerLen: p - indent,
      number: Number(line.slice(indent, p - 1)) || 1,
      content: line.slice(p),
    };
  }
  return null;
}

function isInterruptingBlock(line: string): boolean {
  if (isBlank(line)) return true;
  if (ATX_RE.test(line) || HR_RE.test(line) || QUOTE_RE.test(line)) return true;
  const fm = FENCE_RE.exec(line);
  if (fm && !(fm[1][0] === "`" && fm[2].includes("`"))) return true;
  return matchListMarker(line) !== null;
}

function matchClosingFence(line: string, fenceChar: string, minLen: number): boolean {
  let i = 0;
  while (i < line.length && line[i] === " " && i < 4) i++;
  if (i > 3) return false;
  let count = 0;
  while (i < line.length && line[i] === fenceChar) {
    count++;
    i++;
  }
  if (count < minLen) return false;
  while (i < line.length) {
    if (line[i] !== " " && line[i] !== "\t" && line[i] !== "\r") return false;
    i++;
  }
  return true;
}

/**
 * Detects `path/to/file.ext:line[:col]` or `@path/to/file.ext` inside inline code / link text.
 * Returns null for URLs, flags, numbers, or prose.
 */
export function parseWorkspaceFileRef(raw: string): { path: string; line?: number; column?: number } | null {
  let s = raw.trim();
  if (!s || s.length > 260 || /\s/.test(s)) return null;
  if (s.startsWith("@")) s = s.slice(1);
  if (/^(https?:|mailto:|data:|javascript:|#|\/dev\/)/i.test(s)) return null;

  // file:// URI
  if (/^file:\/\//i.test(s)) {
    try {
      const u = new URL(s);
      let p = decodeURIComponent(u.pathname);
      const lm = /^(.*?):(\d+)(?::(\d+))?$/.exec(p);
      if (lm) {
        p = lm[1];
        return { path: p, line: Number(lm[2]), ...(lm[3] ? { column: Number(lm[3]) } : {}) };
      }
      const hashLine = /^#L(\d+)(?:C(\d+))?$/i.exec(u.hash);
      return {
        path: p,
        ...(hashLine ? { line: Number(hashLine[1]), ...(hashLine[2] ? { column: Number(hashLine[2]) } : {}) } : {}),
      };
    } catch {
      return null;
    }
  }

  const m = /^(.*?):(\d+)(?::(\d+))?$/.exec(s);
  const pathPart = m ? m[1] : s;
  if (!/\.[A-Za-z][A-Za-z0-9]{0,9}$/.test(pathPart)) return null;
  if (/^v?\d+(\.\d+)*$/i.test(s)) return null;
  if (pathPart.startsWith("~")) return null;
  return {
    path: pathPart,
    ...(m ? { line: Number(m[2]), ...(m[3] ? { column: Number(m[3]) } : {}) } : {}),
  };
}

function makeFileSpan(text: string, path: string, line?: number, column?: number, href?: string): InlineSpan {
  return {
    kind: "link",
    text,
    filePath: path,
    ...(line !== undefined ? { line } : {}),
    ...(column !== undefined ? { column } : {}),
    ...(href ? { href } : {}),
  };
}

function pushTextSpan(out: InlineSpan[], text: string): void {
  if (!text) return;
  const last = out[out.length - 1];
  if (last && last.kind === "text") last.text += text;
  else out.push({ kind: "text", text });
}

function plainTextOf(spans: InlineSpan[]): string {
  let out = "";
  for (const s of spans) {
    out += s.children ? plainTextOf(s.children) : s.text;
  }
  return out;
}

/**
 * Single-pass inline Markdown parser: `**bold**`, `*italic*` / `_italic_`, `~~strike~~`,
 * `` `code` ``, `[label](url)`, `<https://...>`, and bare `https://...` URLs.
 */
export function parseInline(src: string, depth = 0): InlineSpan[] {
  if (!src) return [];
  if (depth > MAX_INLINE_DEPTH) return [{ kind: "text", text: src }];

  const out: InlineSpan[] = [];
  const n = src.length;
  let i = 0;
  let plainStart = 0;

  const flushPlain = (end: number) => {
    if (end > plainStart) {
      const text = src.slice(plainStart, end);
      const last = out[out.length - 1];
      if (last && last.kind === "text") last.text += text;
      else out.push({ kind: "text", text });
    }
  };

  const findClosing = (delim: string, from: number, singleStar = false): number => {
    let p = from;
    while (p < n) {
      const idx = src.indexOf(delim, p);
      if (idx < 0) return -1;
      if (idx > 0 && src[idx - 1] === "\\") {
        p = idx + delim.length;
        continue;
      }
      if (singleStar) {
        // Must not be part of a ** run, and must be preceded by non-whitespace.
        if (src[idx - 1] === "*" || src[idx + 1] === "*") {
          p = idx + 1;
          continue;
        }
      }
      if (idx === from || /\s/.test(src[idx - 1])) {
        p = idx + delim.length;
        continue;
      }
      return idx;
    }
    return -1;
  };

  while (i < n) {
    const ch = src[i];

    // Backslash escape
    if (ch === "\\" && i + 1 < n && /[\\`*_{}[\]()#+\-.!~|<>]/.test(src[i + 1])) {
      flushPlain(i);
      pushTextSpan(out, src[i + 1]);
      i += 2;
      plainStart = i;
      continue;
    }

    // Inline code span `...` or ``...``
    if (ch === "`") {
      let run = 1;
      while (i + run < n && src[i + run] === "`") run++;
      const marker = "`".repeat(run);
      const close = src.indexOf(marker, i + run);
      flushPlain(i);
      if (close < 0) {
        // Streaming repair: unclosed backtick span renders as inline code up to end of line.
        const nl = src.indexOf("\n", i + run);
        const stop = nl < 0 ? n : nl;
        const body = src.slice(i + run, stop);
        if (body.length > 0) {
          const ref = parseWorkspaceFileRef(body);
          out.push(
            ref
              ? { kind: "code", text: body, filePath: ref.path, ...(ref.line ? { line: ref.line } : {}), ...(ref.column ? { column: ref.column } : {}) }
              : { kind: "code", text: body }
          );
          i = stop;
        } else {
          pushTextSpan(out, marker);
          i += run;
        }
      } else {
        let body = src.slice(i + run, close);
        if (body.length >= 2 && body[0] === " " && body[body.length - 1] === " " && body.trim().length > 0) {
          body = body.slice(1, -1);
        }
        const ref = parseWorkspaceFileRef(body);
        out.push(
          ref
            ? { kind: "code", text: body, filePath: ref.path, ...(ref.line ? { line: ref.line } : {}), ...(ref.column ? { column: ref.column } : {}) }
            : { kind: "code", text: body }
        );
        i = close + run;
      }
      plainStart = i;
      continue;
    }

    // Bold **...** / __...__ and Italic *...* / _..._
    if (ch === "*" || ch === "_") {
      const double = src[i + 1] === ch;
      const triple = double && src[i + 2] === ch;
      const prev = i > 0 ? src[i - 1] : " ";
      // Intraword `_` (e.g. snake_case_name) is literal in GFM.
      if (ch === "_" && /[A-Za-z0-9]/.test(prev) && i + 1 < n && /[A-Za-z0-9]/.test(src[i + 1])) {
        i++;
        continue;
      }
      if (/\s/.test(src[i + 1] ?? " ")) {
        i += double ? 2 : 1;
        continue;
      }
      const delim = ch.repeat(triple ? 3 : double ? 2 : 1);
      const close = findClosing(delim, i + delim.length, !double);
      if (close > i + delim.length) {
        const inner = src.slice(i + delim.length, close);
        flushPlain(i);
        const children = parseInline(inner, depth + 1);
        if (triple) {
          out.push({ kind: "bold", text: inner, children: [{ kind: "italic", text: inner, children }] });
        } else {
          out.push({ kind: double ? "bold" : "italic", text: inner, children });
        }
        i = close + delim.length;
        plainStart = i;
        continue;
      }
      i += delim.length;
      continue;
    }

    // Strikethrough ~~...~~
    if (ch === "~" && src[i + 1] === "~") {
      const close = findClosing("~~", i + 2);
      if (close > i + 2) {
        const inner = src.slice(i + 2, close);
        flushPlain(i);
        out.push({ kind: "strike", text: inner, children: parseInline(inner, depth + 1) });
        i = close + 2;
        plainStart = i;
        continue;
      }
      i += 2;
      continue;
    }

    // Links [label](href) / images ![alt](href) / autolinks <https://...>
    if (ch === "[" || (ch === "!" && src[i + 1] === "[")) {
      const labelStart = ch === "!" ? i + 2 : i + 1;
      let p = labelStart;
      let bracketDepth = 1;
      while (p < n && bracketDepth > 0) {
        if (src[p] === "\\") {
          p += 2;
          continue;
        }
        if (src[p] === "[") bracketDepth++;
        else if (src[p] === "]") bracketDepth--;
        p++;
      }
      if (bracketDepth === 0 && src[p] === "(") {
        let q = p + 1;
        let parenDepth = 1;
        while (q < n && parenDepth > 0) {
          if (src[q] === "\\") {
            q += 2;
            continue;
          }
          if (src[q] === "(") parenDepth++;
          else if (src[q] === ")") parenDepth--;
          q++;
        }
        if (parenDepth === 0) {
          const label = src.slice(labelStart, p - 1);
          let dest = src.slice(p + 1, q - 1).trim();
          // Strip optional title: (url "title") or (url 'title')
          const titleMatch = /^(\S+)(?:\s+["'(][\s\S]*["')])?$/.exec(dest);
          if (titleMatch) dest = titleMatch[1];
          if (dest.startsWith("<") && dest.endsWith(">")) dest = dest.slice(1, -1);
          dest = dest.replace(/\\([()\\])/g, "$1");

          flushPlain(i);
          const children = parseInline(label, depth + 1);
          const labelText = plainTextOf(children) || dest;
          const fileRef = /^file:/i.test(dest)
            ? parseWorkspaceFileRef(dest)
            : !/^[a-z][a-z0-9+.-]*:/i.test(dest) && !dest.startsWith("#")
              ? parseWorkspaceFileRef(dest)
              : null;

          if (fileRef) {
            out.push({
              kind: "link",
              text: labelText,
              children,
              filePath: fileRef.path,
              ...(fileRef.line ? { line: fileRef.line } : {}),
              ...(fileRef.column ? { column: fileRef.column } : {}),
            });
          } else if (/^(https?:|mailto:)/i.test(dest)) {
            out.push({ kind: "link", text: labelText, children, href: dest });
          } else {
            // Unsafe or unsupported scheme: render as styled text without clickable action.
            out.push({ kind: "text", text: labelText, children });
          }
          i = q;
          plainStart = i;
          continue;
        }
      }
    }

    // Autolink <https://...>
    if (ch === "<") {
      const gt = src.indexOf(">", i + 1);
      if (gt > i + 1) {
        const inner = src.slice(i + 1, gt);
        if (/^https?:\/\/[^\s<>]+$/i.test(inner)) {
          flushPlain(i);
          out.push({ kind: "link", text: inner, href: inner });
          i = gt + 1;
          plainStart = i;
          continue;
        }
      }
    }

    // Bare URL https://... / http://...
    if ((ch === "h" && (src.startsWith("https://", i) || src.startsWith("http://", i))) && (i === 0 || /[\s([{"']/.test(src[i - 1]))) {
      let end = i + (src.startsWith("https://", i) ? 8 : 7);
      while (end < n && !/[\s<>"']/.test(src[end])) end++;
      // Trim trailing punctuation commonly adjacent to URLs in prose.
      while (end > i && /[.,;:!?)\]]/.test(src[end - 1])) {
        if (src[end - 1] === ")" && src.slice(i, end).split("(").length === src.slice(i, end).split(")").length) break;
        end--;
      }
      if (end > i + 8) {
        const url = src.slice(i, end);
        flushPlain(i);
        out.push({ kind: "link", text: url, href: url });
        i = end;
        plainStart = i;
        continue;
      }
    }

    i++;
  }

  flushPlain(n);
  return out.length > 0 ? out : [{ kind: "text", text: src }];
}

/** Splits a GFM table row into trimmed cells, honoring `\|` escapes and `` `|` `` code spans. */
export function splitTableRow(row: string): string[] {
  let s = row.trim();
  if (s.startsWith("|")) s = s.slice(1);
  // Remove trailing unescaped pipe.
  let end = s.length;
  while (end > 0 && (s[end - 1] === " " || s[end - 1] === "\t")) end--;
  if (end > 0 && s[end - 1] === "|") {
    let backslashes = 0;
    for (let k = end - 2; k >= 0 && s[k] === "\\"; k--) backslashes++;
    if (backslashes % 2 === 0) {
      end--;
      while (end > 0 && (s[end - 1] === " " || s[end - 1] === "\t")) end--;
    }
  }
  s = s.slice(0, end);

  const cells: string[] = [];
  let cur = "";
  let inCode = false;
  for (let i = 0; i < s.length; i++) {
    const c = s[i];
    if (c === "\\" && s[i + 1] === "|") {
      cur += "|";
      i++;
      continue;
    }
    if (c === "`") {
      inCode = !inCode;
      cur += c;
      continue;
    }
    if (c === "|" && !inCode) {
      cells.push(cur.trim());
      cur = "";
      continue;
    }
    cur += c;
  }
  cells.push(cur.trim());
  return cells;
}

function parseTableDelimiter(line: string): TableAlign[] | null {
  if (!line.includes("-")) return null;
  const cells = splitTableRow(line);
  if (cells.length === 0) return null;
  const aligns: TableAlign[] = [];
  for (const cell of cells) {
    if (!/^:?-{1,}:?$/.test(cell)) return null;
    const left = cell.startsWith(":");
    const right = cell.endsWith(":");
    aligns.push(left && right ? "center" : right ? "right" : "left");
  }
  return aligns;
}

function looksLikeTableRow(line: string): boolean {
  if (isBlank(line) || isInterruptingBlock(line)) return false;
  // Unescaped pipe outside code span
  let inCode = false;
  for (let i = 0; i < line.length; i++) {
    const c = line[i];
    if (c === "\\") {
      i++;
      continue;
    }
    if (c === "`") inCode = !inCode;
    else if (c === "|" && !inCode) return true;
  }
  return false;
}

interface ListParseResult {
  block: Extract<MarkdownBlock, { type: "list" }>;
  endLineStart: number;
  complete: boolean;
  nextPos: number;
}

function parseListBlock(src: string, firstPos: number, firstLine: LineView, firstMarker: ListMarker, id: string): ListParseResult {
  const items: MarkdownListItem[] = [];
  const n = src.length;
  const ordered = firstMarker.ordered;
  const start = firstMarker.number;
  const listIndent = firstMarker.indent;
  let pos = firstPos;
  let lastItemEnd = firstPos;

  while (pos < n) {
    const line = readLine(src, pos);
    if (isBlank(line.text)) {
      // Peek past blank lines: another same-kind list item keeps the list open (loose list).
      let peekPos = line.next;
      while (peekPos < n) {
        const peek = readLine(src, peekPos);
        if (isBlank(peek.text)) {
          if (!peek.hasNewline) break;
          peekPos = peek.next;
          continue;
        }
        const pm = matchListMarker(peek.text);
        if (pm && (pm.ordered === ordered || pm.indent >= listIndent + 2)) {
          pos = peekPos;
          break;
        }
        // List terminated by blank line + non-list content.
        return {
          block: { id, type: "list", ordered, start, items, complete: true },
          endLineStart: line.start,
          complete: true,
          nextPos: peekPos,
        };
      }
      // Trailing blank lines at EOF: list is still active tail (more items may arrive).
      return {
        block: { id, type: "list", ordered, start, items, complete: false },
        endLineStart: lastItemEnd,
        complete: false,
        nextPos: lastItemEnd,
      };
    }

    const marker = matchListMarker(line.text);
    if (!marker || (marker.ordered !== ordered && marker.indent < listIndent + 2)) {
      // A top-level block of another kind (or switching bullet <-> numbered) ends the list.
      return {
        block: { id, type: "list", ordered, start, items, complete: true },
        endLineStart: pos,
        complete: true,
        nextPos: pos,
      };
    }

    const baseIndent = marker.indent + marker.markerLen;
    const task = TASK_RE.exec(marker.content);
    const checked = task ? task[1] !== " " : undefined;
    const depth = Math.min(6, Math.floor(marker.indent / 2));
    const itemLines: string[] = [task ? task[2] : marker.content];
    lastItemEnd = line.hasNewline ? line.next : n;

    // Consume continuation lines belonging to this item (stop at any nested/next list marker).
    let cursor = line.next;
    while (line.hasNewline && cursor < n) {
      const cont = readLine(src, cursor);
      if (isBlank(cont.text)) break;
      if (matchListMarker(cont.text)) break;
      const ind = leadingSpaces(cont.text);
      if (ind < baseIndent && (ATX_RE.test(cont.text) || FENCE_RE.test(cont.text) || QUOTE_RE.test(cont.text) || HR_RE.test(cont.text))) {
        break;
      }
      itemLines.push(ind >= baseIndent ? cont.text.slice(baseIndent) : cont.text);
      lastItemEnd = cont.hasNewline ? cont.next : n;
      cursor = cont.next;
    }

    const content = itemLines.join("\n").trimEnd();
    items.push({
      text: content,
      spans: parseInline(content),
      ...(checked !== undefined ? { checked } : {}),
      ordered: marker.ordered,
      ...(marker.ordered ? { number: marker.number } : {}),
      depth,
    });

    if (cursor >= n) {
      return {
        block: { id, type: "list", ordered, start, items, complete: false },
        endLineStart: pos,
        complete: false,
        nextPos: n,
      };
    }
    pos = cursor;
  }

  return {
    block: { id, type: "list", ordered, start, items, complete: false },
    endLineStart: lastItemEnd,
    complete: false,
    nextPos: n,
  };
}

/**
 * Parses blocks from `src`, assigning sequential IDs `b${startIndex + i}`.
 * Returns `completeCount` (leading blocks guaranteed immutable under append) and
 * `tailOffset` (byte offset where the active tail block starts).
 */
export function parseMarkdownBlocks(src: string, startIndex = 0): BlockParseResult {
  const blocks: MarkdownBlock[] = [];
  let pos = 0;
  let completeCount = 0;
  let tailOffset = 0;
  const n = src.length;

  const pushComplete = (b: MarkdownBlock) => {
    blocks.push(b);
    completeCount = blocks.length;
  };

  while (pos < n) {
    let line = readLine(src, pos);
    if (isBlank(line.text)) {
      if (!line.hasNewline) break;
      pos = line.next;
      continue;
    }

    const blockId = `b${startIndex + blocks.length}`;
    tailOffset = pos;

    // 1. Fenced code block
    const fm = FENCE_RE.exec(line.text);
    if (fm && !(fm[1][0] === "`" && fm[2].includes("`"))) {
      const fenceChar = fm[1][0];
      const fenceLen = fm[1].length;
      const language = fm[2].trim().split(/[\s,]+/)[0] ?? "";
      if (!line.hasNewline) {
        blocks.push({ id: blockId, type: "code", language, code: "", closed: false, complete: false });
        return { blocks, completeCount, tailOffset };
      }
      const codeStart = line.next;
      let cursor = line.next;
      let closed = false;
      let codeEnd = n;
      let afterClose = n;
      let closeHasNewline = false;
      while (cursor < n) {
        const cl = readLine(src, cursor);
        if (matchClosingFence(cl.text, fenceChar, fenceLen)) {
          closed = true;
          codeEnd = cl.start > codeStart && src[cl.start - 1] === "\n" ? cl.start - 1 : cl.start;
          afterClose = cl.next;
          closeHasNewline = cl.hasNewline;
          break;
        }
        if (!cl.hasNewline) {
          cursor = n;
          break;
        }
        cursor = cl.next;
      }
      let code = src.slice(codeStart, codeEnd).replace(/\r\n/g, "\n");
      // Match closed-fence extraction (which excludes the newline before the closing fence).
      if (!closed && code.endsWith("\n")) code = code.slice(0, -1);
      const block: MarkdownBlock = {
        id: blockId,
        type: "code",
        language,
        code,
        closed,
        complete: closed && closeHasNewline,
      };
      blocks.push(block);
      if (block.complete) {
        completeCount = blocks.length;
        pos = afterClose;
        continue;
      }
      return { blocks, completeCount, tailOffset };
    }

    // 2. ATX Heading (# .. ####)
    const hm = ATX_RE.exec(line.text);
    if (hm) {
      let text = (hm[2] ?? "").trim();
      // Strip optional closing sequence of #s preceded by whitespace.
      text = text.replace(/[ \t]+#+[ \t]*$/, "");
      const block: MarkdownBlock = {
        id: blockId,
        type: "heading",
        level: hm[1].length as 1 | 2 | 3 | 4,
        text,
        spans: parseInline(text),
        complete: line.hasNewline,
      };
      blocks.push(block);
      if (block.complete) {
        completeCount = blocks.length;
        pos = line.next;
        continue;
      }
      return { blocks, completeCount, tailOffset };
    }

    // 3. Thematic break
    if (HR_RE.test(line.text)) {
      const block: MarkdownBlock = { id: blockId, type: "hr", complete: line.hasNewline };
      blocks.push(block);
      if (block.complete) {
        completeCount = blocks.length;
        pos = line.next;
        continue;
      }
      return { blocks, completeCount, tailOffset };
    }

    // 4. Blockquote
    const qm = QUOTE_RE.exec(line.text);
    if (qm) {
      const innerLines: string[] = [qm[1]];
      let cursor = line.next;
      let canComplete = false;
      let endPos = line.hasNewline ? line.next : n;
      while (line.hasNewline && cursor < n) {
        const ql = readLine(src, cursor);
        const m = QUOTE_RE.exec(ql.text);
        if (m) {
          innerLines.push(m[1]);
          endPos = ql.hasNewline ? ql.next : n;
          canComplete = false;
          if (!ql.hasNewline) break;
          cursor = ql.next;
          continue;
        }
        // Any non-quote line (blank or paragraph) after a newline finalizes the quote.
        canComplete = true;
        endPos = isBlank(ql.text) && ql.hasNewline ? ql.next : ql.start;
        break;
      }
      const innerSrc = innerLines.join("\n");
      const inner = parseMarkdownBlocks(innerSrc, 0);
      const spans = inner.blocks.length === 1 && (inner.blocks[0].type === "paragraph" || inner.blocks[0].type === "heading")
        ? inner.blocks[0].spans
        : parseInline(innerSrc);
      const block: MarkdownBlock = {
        id: blockId,
        type: "blockquote",
        text: innerSrc,
        spans,
        blocks: inner.blocks,
        complete: canComplete && line.hasNewline,
      };
      blocks.push(block);
      if (block.complete) {
        completeCount = blocks.length;
        pos = endPos;
        continue;
      }
      return { blocks, completeCount, tailOffset };
    }

    // 5. GFM Pipe Table (header row + delimiter row)
    if (looksLikeTableRow(line.text) && line.hasNewline) {
      const nextLine = readLine(src, line.next);
      const aligns = parseTableDelimiter(nextLine.text);
      if (aligns && aligns.length > 0) {
        const headerText = splitTableRow(line.text);
        const colCount = headerText.length;
        const normAligns = aligns.slice(0, colCount);
        while (normAligns.length < colCount) normAligns.push("left");
        const rowText: string[][] = [];
        let cursor = nextLine.next;
        let tableComplete = false;
        let endPos = nextLine.hasNewline ? nextLine.next : n;

        while (nextLine.hasNewline && cursor < n) {
          const rl = readLine(src, cursor);
          if (!looksLikeTableRow(rl.text)) {
            tableComplete = true;
            endPos = rl.hasNewline && isBlank(rl.text) ? rl.next : rl.start;
            break;
          }
          const cells = splitTableRow(rl.text);
          const norm = cells.slice(0, colCount);
          while (norm.length < colCount) norm.push("");
          rowText.push(norm);
          endPos = rl.hasNewline ? rl.next : n;
          if (!rl.hasNewline) break;
          cursor = rl.next;
        }

        const block: MarkdownBlock = {
          id: blockId,
          type: "table",
          headerText,
          headers: headerText.map((h) => parseInline(h)),
          aligns: normAligns,
          rowText,
          rows: rowText.map((r) => r.map((c) => parseInline(c))),
          complete: tableComplete,
        };
        blocks.push(block);
        if (block.complete) {
          completeCount = blocks.length;
          pos = endPos;
          continue;
        }
        return { blocks, completeCount, tailOffset };
      }
    }

    // 6. List (unordered / ordered / task)
    const lm = matchListMarker(line.text);
    if (lm) {
      const res = parseListBlock(src, pos, line, lm, blockId);
      blocks.push(res.block);
      if (res.complete) {
        completeCount = blocks.length;
        pos = res.nextPos;
        continue;
      }
      return { blocks, completeCount, tailOffset };
    }

    // 7. Paragraph (with Setext heading promotion `===` / `---`)
    const paraLines: string[] = [line.text];
    let paraComplete = false;
    let paraEndPos = line.hasNewline ? line.next : n;
    let setextLevel: 1 | 2 | null = null;
    let cursor = line.next;

    while (line.hasNewline && cursor < n) {
      const pl = readLine(src, cursor);
      if (isBlank(pl.text)) {
        paraComplete = true;
        paraEndPos = pl.hasNewline ? pl.next : n;
        break;
      }
      const sm = SETEXT_RE.exec(pl.text);
      if (sm && paraLines.length >= 1) {
        setextLevel = sm[1][0] === "=" ? 1 : 2;
        paraComplete = pl.hasNewline;
        paraEndPos = pl.hasNewline ? pl.next : n;
        break;
      }
      if (isInterruptingBlock(pl.text)) {
        paraComplete = true;
        paraEndPos = pl.start;
        break;
      }
      paraLines.push(pl.text);
      paraEndPos = pl.hasNewline ? pl.next : n;
      if (!pl.hasNewline) break;
      cursor = pl.next;
    }

    const paraText = paraLines.join("\n");
    if (setextLevel !== null) {
      const block: MarkdownBlock = {
        id: blockId,
        type: "heading",
        level: setextLevel,
        text: paraText,
        spans: parseInline(paraText),
        complete: paraComplete,
      };
      blocks.push(block);
    } else {
      const block: MarkdownBlock = {
        id: blockId,
        type: "paragraph",
        text: paraText,
        spans: parseInline(paraText),
        complete: paraComplete,
      };
      blocks.push(block);
    }
    if (paraComplete) {
      completeCount = blocks.length;
      pos = paraEndPos;
      continue;
    }
    return { blocks, completeCount, tailOffset };
  }

  tailOffset = n;
  return { blocks, completeCount, tailOffset };
}

/** One-shot Markdown parse. */
export function parseMarkdown(src: string): MarkdownDocument {
  const res = parseMarkdownBlocks(src, 0);
  return { source: src, blocks: res.blocks, reusedBlocks: 0, completeCount: res.completeCount };
}

/**
 * Stateful incremental Markdown parser for a single streaming message.
 * Reuses finalized prefix blocks by reference across `update()` calls.
 */
export class MarkdownStream {
  private prevSource = "";
  private prevBlocks: MarkdownBlock[] = [];
  private completeCount = 0;
  private tailOffset = 0;
  private lastDoc: MarkdownDocument = { source: "", blocks: [], reusedBlocks: 0, completeCount: 0 };

  reset(): void {
    this.prevSource = "";
    this.prevBlocks = [];
    this.completeCount = 0;
    this.tailOffset = 0;
    this.lastDoc = { source: "", blocks: [], reusedBlocks: 0, completeCount: 0 };
  }

  update(source: string): MarkdownDocument {
    if (source === this.prevSource) return this.lastDoc;

    // Non-append edit (branch switch, history hydration, message rollback): full reparse.
    if (!source.startsWith(this.prevSource) || this.completeCount === 0) {
      const res = parseMarkdownBlocks(source, 0);
      this.prevSource = source;
      this.prevBlocks = res.blocks;
      this.completeCount = res.completeCount;
      this.tailOffset = res.tailOffset;
      this.lastDoc = {
        source,
        blocks: res.blocks,
        reusedBlocks: 0,
        completeCount: res.completeCount,
      };
      return this.lastDoc;
    }

    const reused = this.completeCount;
    const tail = parseMarkdownBlocks(source.slice(this.tailOffset), reused);
    const blocks = this.prevBlocks.slice(0, reused).concat(tail.blocks);
    this.prevSource = source;
    this.prevBlocks = blocks;
    this.completeCount = reused + tail.completeCount;
    this.tailOffset += tail.tailOffset;
    this.lastDoc = {
      source,
      blocks,
      reusedBlocks: reused,
      completeCount: this.completeCount,
    };
    return this.lastDoc;
  }
}

export function createMarkdownStream(): MarkdownStream {
  return new MarkdownStream();
}

/** Collects external links and workspace file references from inline spans (deduplicated). */
export function collectInlineLinks(
  spans: readonly InlineSpan[],
  out: Array<{ label: string; href?: string; path?: string; line?: number }> = [],
  seen: Set<string> = new Set()
): Array<{ label: string; href?: string; path?: string; line?: number }> {
  for (const s of spans) {
    if (s.filePath) {
      const key = `file:${s.filePath}:${s.line ?? 0}`;
      if (!seen.has(key)) {
        seen.add(key);
        out.push({ label: s.line ? `${s.filePath}:${s.line}` : s.filePath, path: s.filePath, ...(s.line ? { line: s.line } : {}) });
      }
    } else if (s.href && /^(https?:|mailto:)/i.test(s.href)) {
      const key = `url:${s.href}`;
      if (!seen.has(key)) {
        seen.add(key);
        out.push({ label: s.text || s.href, href: s.href });
      }
    }
    if (s.children) collectInlineLinks(s.children, out, seen);
  }
  return out;
}
