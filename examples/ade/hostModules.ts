import { saveFileDialog } from "cppsh/desktop";
import type { MessageAttachment, Thread } from "./types";

export type GitHostModule = typeof import("host/git");
export type FsHostModule = typeof import("host/fs");
export type TerminalHostModule = typeof import("host/terminal");

let gitHostPromise: Promise<GitHostModule | null> | null = null;
let fsHostPromise: Promise<FsHostModule | null> | null = null;
let terminalHostPromise: Promise<TerminalHostModule | null> | null = null;

/** Dynamically loads host/git; returns null under plain cppsh-host. */
export function loadGitHost(): Promise<GitHostModule | null> {
  if (!gitHostPromise) {
    gitHostPromise = import("host/git")
      .then((mod) => {
        const m = mod as unknown as GitHostModule;
        return typeof m?.status === "function" && typeof m?.diff === "function" ? m : null;
      })
      .catch(() => null);
  }
  return gitHostPromise;
}

/** Dynamically loads host/fs; returns null under plain cppsh-host. */
export function loadFsHost(): Promise<FsHostModule | null> {
  if (!fsHostPromise) {
    fsHostPromise = import("host/fs")
      .then((mod) => {
        const m = mod as unknown as FsHostModule;
        return typeof m?.readFileText === "function" ? m : null;
      })
      .catch(() => null);
  }
  return fsHostPromise;
}

/** Dynamically loads host/terminal; returns null under plain cppsh-host. */
export function loadTerminalHost(): Promise<TerminalHostModule | null> {
  if (!terminalHostPromise) {
    terminalHostPromise = import("host/terminal")
      .then((mod) => {
        const m = mod as unknown as TerminalHostModule;
        return typeof m?.available === "function" && m.available() ? m : null;
      })
      .catch(() => null);
  }
  return terminalHostPromise;
}

export function basename(path: string): string {
  const trimmed = path.replace(/\/+$/, "");
  const idx = trimmed.lastIndexOf("/");
  return idx >= 0 ? trimmed.slice(idx + 1) : trimmed || path;
}

export function isImagePath(path: string): boolean {
  return /\.(png|jpe?g|gif|webp|svg|bmp|avif|ico)$/i.test(path);
}

/** Encodes an OS file path into an image attachment chip when host/fs is available. */
export async function buildFileAttachment(path: string): Promise<MessageAttachment> {
  const name = basename(path);
  if (isImagePath(path)) {
    const fsHost = await loadFsHost();
    if (fsHost) {
      const encoded = await fsHost.readFileBase64({ path, maxBytes: 10 * 1024 * 1024 });
      return {
        id: crypto.randomUUID(),
        kind: "image",
        name,
        detail: `${formatByteSize(encoded.sizeBytes)} · ${encoded.mimeType}`,
        base64: encoded.base64,
        mimeType: encoded.mimeType,
      };
    }
  }
  return {
    id: crypto.randomUUID(),
    kind: "file",
    name,
    detail: path,
  };
}

export function formatByteSize(bytes: number): string {
  if (bytes >= 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MiB`;
  if (bytes >= 1024) return `${(bytes / 1024).toFixed(1)} KiB`;
  return `${bytes} B`;
}

function mdFence(body: string, lang = ""): string[] {
  let longest = 0;
  for (const m of body.matchAll(/`+/g)) longest = Math.max(longest, m[0].length);
  const fence = "`".repeat(Math.max(3, longest + 1));
  return [`${fence}${lang}`, body, fence];
}

/** Renders a clean Markdown transcript of a thread and writes it via `host/fs.writeExportFile`. */
export async function exportThreadTranscript(thread: Thread): Promise<string | null> {
  const targetPath = await saveFileDialog({
    title: "Export ADE Transcript",
    defaultName: `${thread.title.replace(/[^\w.-]+/g, "-").slice(0, 48) || thread.id}-transcript.md`,
    filters: [{ name: "Markdown", extensions: ["md"] }],
  });
  if (!targetPath) return null;

  const exportedAt = new Date().toISOString();
  const lines: string[] = [
    `# ${thread.title.replace(/\n+/g, " ")}`,
    "",
    `- **Thread:** \`${thread.id}\``,
    `- **Exported:** ${exportedAt}`,
    `- **Status:** ${thread.status}${thread.settled ? " (settled)" : ""}`,
    `- **Checkout:** ${thread.checkoutKind ?? "shared"} (\`${thread.cwd ?? thread.projectPath ?? "scratch"}\`)`,
    `- **Branch:** \`${thread.branch}\``,
    `- **Model:** \`${thread.modelId}\``,
  ];
  if (thread.telemetry) {
    const tel = thread.telemetry;
    const cost = tel.hasKnownCost ? ` · $${tel.totalCostUsd.toFixed(5)}` : "";
    lines.push(`- **Context:** ${tel.usedTokens.toLocaleString()} / ${tel.maxTokens?.toLocaleString() ?? "?"} tokens${cost}`);
  }
  lines.push("", "---", "");

  for (const m of thread.messages) {
    if (m.kind === "status") {
      lines.push(`> **${m.author}:** ${m.content}${m.statusDetail ? ` — ${m.statusDetail}` : ""}`, "");
      continue;
    }

    lines.push(`## ${m.author} · ${m.timestamp}${m.streaming ? " _(streaming)_" : ""}${m.aborted ? " _(aborted)_" : ""}`, "");

    if ((m.attachments?.length ?? 0) > 0) {
      for (const a of m.attachments ?? []) {
        lines.push(`- Attachment: **${a.name}** (${a.kind} · ${a.detail})`);
      }
      lines.push("");
    }

    if (m.kind === "user_bash" && m.userBash) {
      lines.push(...mdFence(`$ ${m.userBash.command}`, "bash"), "");
      if (m.userBash.stdout) lines.push("**stdout**", "", ...mdFence(m.userBash.stdout, "text"), "");
      if (m.userBash.stderr) lines.push("**stderr**", "", ...mdFence(m.userBash.stderr, "text"), "");
      if (!m.userBash.running) {
        lines.push(`_Exit: ${m.userBash.exitCode ?? m.userBash.signal ?? m.userBash.error ?? "done"}_`, "");
      }
    }

    if (m.reasoning) {
      lines.push("<details><summary>Thinking / Reasoning</summary>", "", m.reasoning, "", "</details>", "");
    }

    if (m.content) {
      lines.push(m.content, "");
    }

    if (m.kind === "plan") {
      if (m.todoExplanation) lines.push(m.todoExplanation, "");
      if ((m.todoList?.length ?? 0) > 0) {
        for (const item of m.todoList ?? []) {
          const mark = item.status === "completed" ? "x" : " ";
          const suffix = item.status === "in_progress" ? " _(in progress)_" : "";
          lines.push(`- [${mark}] ${item.text}${suffix}`);
        }
        lines.push("");
      }
      if (m.proposedPlan?.markdown) {
        lines.push(`### ${m.proposedPlan.title || "Proposed Plan"}`, "", m.proposedPlan.markdown, "");
      }
    }

    for (const tc of m.toolCalls ?? []) {
      const dur = tc.durationMs > 0 ? ` · ${tc.durationMs} ms` : "";
      lines.push(`<details><summary>Tool: <code>${tc.name}</code> (${tc.status}${dur})</summary>`, "");
      if (tc.args) lines.push(...mdFence(tc.args, "text"), "");
      if (tc.output) lines.push("**Output**", "", ...mdFence(tc.output, "text"), "");
      if (tc.stderr) lines.push("**stderr**", "", ...mdFence(tc.stderr, "text"), "");
      lines.push("</details>", "");
    }

    if (m.codeBlock) {
      lines.push(...mdFence(m.codeBlock.code, m.codeBlock.language || "text"), "");
    }

    if (m.diff) {
      lines.push(`**Diff:** \`${m.diff.path}\` (+${m.diff.additions} / -${m.diff.deletions})`, "");
      lines.push(...mdFence(m.diff.lines.join("\n"), "diff"), "");
    }
  }

  const fsHost = await loadFsHost();
  if (!fsHost) {
    throw new Error("host/fs is unavailable in this runtime (launch via cppsh-ade to export)");
  }
  await fsHost.writeExportFile(targetPath, lines.join("\n").replace(/\n{4,}/g, "\n\n\n") + "\n");
  return targetPath;
}

/**
 * Subsequence fuzzy match with consecutive-character, word-boundary, and basename bonuses.
 * Returns a score >= 0 on match, or -1 when `query` is not a subsequence of `candidate`.
 */
export function fuzzyScore(candidate: string, query: string): number {
  const q = query.trim().toLowerCase();
  if (!q) return 0;
  const c = candidate.toLowerCase();
  let score = 0;
  let ci = 0;
  let prevMatch = -2;
  const slashIdx = c.lastIndexOf("/");
  for (let qi = 0; qi < q.length; qi++) {
    const ch = q[qi];
    let found = -1;
    while (ci < c.length) {
      if (c[ci] === ch) {
        found = ci;
        ci++;
        break;
      }
      ci++;
    }
    if (found < 0) return -1;
    score += 1;
    if (found === prevMatch + 1) score += 3;
    if (found === 0 || c[found - 1] === "/" || c[found - 1] === "_" || c[found - 1] === "-" || c[found - 1] === ".") {
      score += 4;
    }
    if (found > slashIdx) score += 2;
    prevMatch = found;
  }
  // Prefer shorter paths when scores are otherwise close.
  return score - Math.floor(c.length / 24);
}

export function fuzzyFilter<T>(
  items: readonly T[],
  query: string,
  keyOf: (item: T) => string,
  limit = 8
): T[] {
  const q = query.trim();
  if (!q) return items.slice(0, limit);
  const scored: Array<{ item: T; score: number; idx: number }> = [];
  for (let i = 0; i < items.length; i++) {
    const s = fuzzyScore(keyOf(items[i]), q);
    if (s >= 0) scored.push({ item: items[i], score: s, idx: i });
  }
  scored.sort((a, b) => b.score - a.score || a.idx - b.idx);
  return scored.slice(0, limit).map((s) => s.item);
}
