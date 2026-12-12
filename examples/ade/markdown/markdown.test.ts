/**
 * Unit tests + 60 Hz streaming throughput gate for ADE Markdown, syntax highlighting, and diff parsing.
 *
 * Run: bun run examples/ade/markdown/markdown.test.ts
 */

import {
  FileHighlightSession,
  highlightCode,
  highlightCodeIncremental,
  inferLanguage,
  type HighlightResult,
} from "./highlight";
import {
  collectInlineLinks,
  createMarkdownStream,
  parseInline,
  parseMarkdown,
  parseWorkspaceFileRef,
  splitTableRow,
  type MarkdownBlock,
} from "./parser";
import { parseUnifiedDiff } from "./diff";

let passed = 0;

function assert(cond: unknown, msg: string): asserts cond {
  if (!cond) throw new Error(`Assertion failed: ${msg}`);
}

function assertEq<T>(actual: T, expected: T, msg: string): void {
  if (!Object.is(actual, expected)) {
    throw new Error(`Assertion failed: ${msg} (expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)})`);
  }
}

function test(name: string, fn: () => void): void {
  const t0 = performance.now();
  fn();
  passed++;
  const ms = (performance.now() - t0).toFixed(2);
  console.log(`  ✓ ${name} (${ms} ms)`);
}

console.log("== Markdown Parser: Blocks ==");

test("headings #..#### and setext headings", () => {
  const doc = parseMarkdown("# H1\n## H2\n### H3 ###\n#### H4\n##### Not a heading\n\nTitle\n===\nSub\n---\n");
  assertEq(doc.blocks[0].type, "heading", "b0 heading");
  if (doc.blocks[0].type === "heading") {
    assertEq(doc.blocks[0].level, 1, "h1 level");
    assertEq(doc.blocks[0].text, "H1", "h1 text");
  }
  if (doc.blocks[2].type === "heading") assertEq(doc.blocks[2].text, "H3", "closing hashes stripped");
  assertEq(doc.blocks[4].type, "paragraph", "h5 falls back to paragraph");
  assertEq(doc.blocks[5].type, "heading", "setext h1");
  if (doc.blocks[5].type === "heading") assertEq(doc.blocks[5].level, 1, "setext level 1");
  assertEq(doc.blocks[6].type, "heading", "setext h2");
  if (doc.blocks[6].type === "heading") assertEq(doc.blocks[6].level, 2, "setext level 2");
});

test("paragraphs and thematic breaks", () => {
  const doc = parseMarkdown("First line\nsecond line\n\n---\n\n***\n\nAfter rule\n");
  assertEq(doc.blocks.length, 4, "4 blocks");
  assertEq(doc.blocks[0].type, "paragraph", "paragraph");
  if (doc.blocks[0].type === "paragraph") assertEq(doc.blocks[0].text, "First line\nsecond line", "soft break preserved");
  assertEq(doc.blocks[1].type, "hr", "hr");
  assertEq(doc.blocks[2].type, "hr", "*** hr");
  assertEq(doc.blocks[3].type, "paragraph", "after paragraph");
});

test("fenced code blocks with language and streaming unclosed-fence repair", () => {
  const closed = parseMarkdown("```ts\nconst x: number = 1;\n```\n\nNext\n");
  assertEq(closed.blocks[0].type, "code", "code block");
  if (closed.blocks[0].type === "code") {
    assertEq(closed.blocks[0].language, "ts", "language");
    assertEq(closed.blocks[0].code, "const x: number = 1;", "code body");
    assertEq(closed.blocks[0].closed, true, "closed");
    assertEq(closed.blocks[0].complete, true, "complete");
  }
  assertEq(closed.completeCount, 1, "code block finalized; trailing paragraph awaits blank line");
  assertEq(parseMarkdown("```ts\nconst x = 1;\n```\n\nNext\n\n").completeCount, 2, "blank line finalizes trailing paragraph");

  const unclosed = parseMarkdown("Before\n\n```cpp\nint main() {\n  return 0;\n");
  const last = unclosed.blocks[1];
  assertEq(last.type, "code", "unclosed code block");
  if (last.type === "code") {
    assertEq(last.language, "cpp", "unclosed language");
    assertEq(last.code, "int main() {\n  return 0;", "unclosed body");
    assertEq(last.closed, false, "closed=false");
    assertEq(last.complete, false, "complete=false");
  }
  assertEq(unclosed.completeCount, 1, "only paragraph finalized");
});

test("blockquotes with nested formatting", () => {
  const doc = parseMarkdown("> **Note:** check `src/foo.ts:12`\n> second line\n\nAfter\n");
  assertEq(doc.blocks[0].type, "blockquote", "blockquote");
  if (doc.blocks[0].type === "blockquote") {
    assertEq(doc.blocks[0].text, "**Note:** check `src/foo.ts:12`\nsecond line", "quote text");
    assertEq(doc.blocks[0].complete, true, "quote complete");
  }
});

test("unordered, ordered, nested, and GFM task lists", () => {
  const src = [
    "- [ ] Todo one",
    "- [x] Done **two**",
    "  - nested child",
    "  1. nested ordered",
    "- plain `item`",
    "",
    "3. Third",
    "4. Fourth",
    "",
  ].join("\n");
  const doc = parseMarkdown(src);
  assertEq(doc.blocks[0].type, "list", "list 0");
  const ul = doc.blocks[0];
  if (ul.type === "list") {
    assertEq(ul.ordered, false, "unordered");
    assertEq(ul.items.length, 5, "5 items (incl. nested)");
    assertEq(ul.items[0].checked, false, "unchecked task");
    assertEq(ul.items[1].checked, true, "checked task");
    assertEq(ul.items[2].depth, 1, "nested bullet depth");
    assertEq(ul.items[2].text, "nested child", "nested text");
    assertEq(ul.items[3].ordered, true, "nested ordered");
  }
  assertEq(doc.blocks[1].type, "list", "ordered list");
  const ol = doc.blocks[1];
  if (ol.type === "list") {
    assertEq(ol.ordered, true, "ordered");
    assertEq(ol.start, 3, "start number");
    assertEq(ol.items.length, 2, "2 ordered items");
    assertEq(ol.items[0].number, 3, "first number 3");
  }
});

test("GFM pipe tables with alignments, escaped pipes, and code pipes", () => {
  const src = [
    "| Name | Value | Note |",
    "| :--- | ---: | :---: |",
    "| alpha | 42 | `a|b` |",
    "| beta \\| gamma | 7 | plain |",
    "",
  ].join("\n");
  const doc = parseMarkdown(src);
  const t = doc.blocks[0];
  assertEq(t.type, "table", "table block");
  if (t.type === "table") {
    assertEq(t.headerText.length, 3, "3 columns");
    assertEq(t.aligns.join(","), "left,right,center", "alignments");
    assertEq(t.rows.length, 2, "2 rows");
    assertEq(t.rowText[0][2], "`a|b`", "pipe inside code span");
    assertEq(t.rowText[1][0], "beta | gamma", "escaped pipe");
  }
  assertEq(splitTableRow("a | b |").join(","), "a,b", "no leading pipe");
});

console.log("\n== Markdown Parser: Inline ==");

test("bold, italic, strike, inline code, nesting, escapes, and intraword underscores", () => {
  const spans = parseInline("**bold** and *it* and __b2__ and _i2_ and ~~gone~~ and `code` and **bold *nested* `c`** and snake_case and \\*lit\\*");
  const kinds = spans.filter((s) => s.kind !== "text").map((s) => s.kind);
  assertEq(kinds.join(","), "bold,italic,bold,italic,strike,code,bold", "inline kinds");
  const nested = spans.find((s) => s.kind === "bold" && s.text.includes("nested"))!;
  assert(nested, "found nested bold span");
  assert(nested.children?.some((c) => c.kind === "italic"), "nested italic inside bold");
  assert(nested.children?.some((c) => c.kind === "code"), "nested code inside bold");
  assert(spans.some((s) => s.kind === "text" && s.text.includes("snake_case")), "intraword underscore literal");
  assert(spans.some((s) => s.kind === "text" && s.text.includes("*lit*")), "escaped stars literal");
});

test("external links, file links, inline file refs, and bare URLs", () => {
  const spans = parseInline(
    "See [docs](https://example.com/a?b=1), [local](file:///home/u/proj/src/a.ts#L9), [rel](src/b.ts:42), `src/c.ts:7:2`, and https://cppsh.dev."
  );
  const links = collectInlineLinks(spans);
  assertEq(links.length, 5, "5 links collected");
  assertEq(links[0].href, "https://example.com/a?b=1", "external href");
  assertEq(links[1].path, "/home/u/proj/src/a.ts", "file:// path");
  assertEq(links[1].line, 9, "file:// #L9 line");
  assertEq(links[2].path, "src/b.ts", "relative file path");
  assertEq(links[2].line, 42, "relative line");
  assertEq(links[3].path, "src/c.ts", "inline code file path");
  assertEq(links[3].line, 7, "inline code line");
  assertEq(links[4].href, "https://cppsh.dev", "bare URL trimmed of period");
  assertEq(parseWorkspaceFileRef("v1.2"), null, "version string v1.2 is not a file ref");
  assertEq(parseWorkspaceFileRef("3.14")?.path, undefined, "decimal 3.14 is not a file ref");
  assertEq(parseWorkspaceFileRef("CMakeLists.txt")?.path, "CMakeLists.txt", "extensionless stem with .txt");
});

test("unsafe link schemes are not clickable", () => {
  const spans = parseInline("[x](javascript:alert(1))");
  assert(!spans.some((s) => s.href), "javascript: stripped");
});

console.log("\n== Incremental Streaming Cache ==");

test("streaming appends reuse finalized blocks by reference and match one-shot parse", () => {
  const full = [
    "# Streaming Report",
    "",
    "Intro paragraph with **bold**, `code`, and [link](https://example.com).",
    "",
    "- [ ] First task",
    "- [x] Second task",
    "",
    "> A quoted insight",
    "",
    "| Col A | Col B |",
    "| --- | ---: |",
    "| 1 | 2 |",
    "",
    "```ts",
    "export function hello(name: string): string {",
    "  return `Hi ${name}`;",
    "}",
    "```",
    "",
    "Trailing paragraph.",
  ].join("\n");

  const stream = createMarkdownStream();
  let prev = stream.update("");
  let sawStablePrefix = false;
  for (let i = 1; i <= full.length; i++) {
    const doc = stream.update(full.slice(0, i));
    // Same-input fast path
    assert(stream.update(full.slice(0, i)) === doc, "same input returns cached document");
    for (let k = 0; k < prev.completeCount; k++) {
      assert(doc.blocks[k] === prev.blocks[k], `finalized block ${k} reused at char ${i}`);
    }
    if (doc.completeCount >= 5) sawStablePrefix = true;
    prev = doc;
  }
  assert(sawStablePrefix, "most blocks finalized before EOF");

  const oneShot = parseMarkdown(full);
  assertEq(prev.blocks.length, oneShot.blocks.length, "same block count as one-shot");
  for (let i = 0; i < oneShot.blocks.length; i++) {
    assertEq(prev.blocks[i].type, oneShot.blocks[i].type, `block ${i} type`);
    assertEq(JSON.stringify({ ...prev.blocks[i], id: "" }), JSON.stringify({ ...oneShot.blocks[i], id: "" }), `block ${i} content`);
  }

  // Non-append edit resets safely.
  const edited = stream.update("# Replaced branch\n\nNew content");
  assertEq(edited.blocks[0].type, "heading", "edited heading");
  assertEq(edited.reusedBlocks, 0, "non-append edit reparses");
});

console.log("\n== Lexical Syntax Highlighter ==");

test("language inference from fence names and file extensions", () => {
  assertEq(inferLanguage("tsx"), "ts", "tsx -> ts");
  assertEq(inferLanguage("c++"), "cpp", "c++ -> cpp");
  assertEq(inferLanguage("src/main.rs"), "rust", "rs path");
  assertEq(inferLanguage("scripts/build.sh"), "shell", "sh path");
  assertEq(inferLanguage("py"), "python", "py alias");
  assertEq(inferLanguage("unknown.xyz"), "plain", "unknown -> plain");
});

test("TypeScript/JavaScript tokens", () => {
  const code = [
    "// line comment",
    "/* multi",
    "   line */",
    "export async function fetchUser(id: number): Promise<User> {",
    "  const url = `https://api.example.com/${id}`;",
    '  const raw = "str\\"ing";',
    "  const n = 0xFF + 1_000 * 3.14e-2;",
    "  return await api.get(url); // trailing",
    "}",
  ].join("\n");
  const res = highlightCode(code, "tsx");
  assertEq(res.language, "ts", "ts lang");
  assertEq(res.lines[0][0].kind, "comment", "line comment");
  assertEq(res.lines[1][0].kind, "comment", "block comment start");
  assertEq(res.lines[2][0].kind, "comment", "block comment end");
  const fnLine = res.lines[3];
  assert(fnLine.some((t) => t.kind === "keyword" && t.text.includes("export")), "export keyword");
  assert(fnLine.some((t) => t.kind === "function" && t.text.includes("fetchUser")), "function name");
  assert(fnLine.some((t) => t.kind === "type" && t.text.includes("Promise")), "Promise type");
  const strLine = res.lines[4];
  assert(strLine.some((t) => t.kind === "string" && t.text.includes("https://api.example.com/${id}")), "template literal");
  assert(res.lines[5].some((t) => t.kind === "string" && t.text.includes('str\\"ing')), "escaped quote in string");
  assert(res.lines[6].some((t) => t.kind === "number" && t.text.includes("0xFF")), "hex number");
});

test("C/C++, Rust, Python, Go, Shell, JSON, YAML, TOML, SQL, and Diff", () => {
  const cpp = highlightCode('#include <vector>\n// c\nstd::vector<int> v = {1, 2}; // init\nauto s = R"(raw)";', "cpp");
  assert(cpp.lines[0].some((t) => t.kind === "keyword" && t.text.includes("#include")), "cpp include directive");
  assert(cpp.lines[0].some((t) => t.kind === "string" && t.text === "<vector>"), "cpp include path");
  assert(cpp.lines[2].some((t) => t.kind === "type" && t.text === "vector"), "cpp vector type");
  assert(cpp.lines[2].some((t) => t.kind === "type" && t.text === "int"), "cpp int type");
  assert(cpp.lines[3].some((t) => t.kind === "string" && t.text.includes('R"(raw)"')), "cpp raw string");

  const rs = highlightCode('#[derive(Debug)]\nfn main() {\n  let x: Vec<String> = vec!["a", "b"];\n  let r = r#"raw"#;\n}', "rust");
  assert(rs.lines[0].some((t) => t.kind === "type"), "rust attribute");
  assert(rs.lines[1].some((t) => t.kind === "keyword" && t.text.includes("fn")), "rust fn");
  assert(rs.lines[2].some((t) => t.kind === "type" && t.text.includes("Vec")), "rust Vec type");
  assert(rs.lines[3].some((t) => t.kind === "string" && t.text.includes('r#"raw"#')), "rust raw string");

  const py = highlightCode('"""Module doc\nline 2"""\n@decorator\ndef hello(name: str) -> None:\n    # comment\n    print(f"hi {name}")  # trailing', "python");
  assertEq(py.lines[0][0].kind, "string", "py docstring start");
  assertEq(py.lines[1][0].kind, "string", "py docstring end");
  assert(py.lines[3].some((t) => t.kind === "keyword" && t.text.includes("def")), "py def");
  assert(py.lines[5].some((t) => t.kind === "comment"), "py trailing comment");

  const go = highlightCode('package main\n// hi\nfunc main() {\n  s := `raw`\n  var n int = 42 // ok\n}', "go");
  assert(go.lines[3].some((t) => t.kind === "string" && t.text === "`raw`"), "go raw string");
  assert(go.lines[4].some((t) => t.kind === "type" && t.text.includes("int")), "go int type");

  const sh = highlightCode('#!/usr/bin/env bash\n# comment\nNAME="world"\necho "hello $NAME ${USER}" | grep hi', "bash");
  assert(sh.lines[1].some((t) => t.kind === "comment"), "sh comment");
  assert(sh.lines[3].some((t) => t.kind === "function" && t.text.includes("echo")), "sh command");
  assert(sh.lines[3].some((t) => t.kind === "number" && t.text.includes("$NAME")), "sh $VAR");
  assert(sh.lines[3].some((t) => t.kind === "number" && t.text.includes("${USER}")), "sh ${VAR}");

  const js = highlightCode('{"name": "ade", "count": 3, "ok": true, "none": null}', "json");
  assert(js.lines[0].some((t) => t.kind === "type" && t.text === '"name"'), "json key");
  assert(js.lines[0].some((t) => t.kind === "string" && t.text === '"ade"'), "json string value");
  assert(js.lines[0].some((t) => t.kind === "number" && t.text === "3"), "json number");

  const yml = highlightCode("# cfg\nname: cppsh\nenabled: true\nitems:\n  - one\n  - two", "yaml");
  assert(yml.lines[1].some((t) => t.kind === "type" && t.text.includes("name")), "yaml key");
  assert(yml.lines[2].some((t) => t.kind === "number" && t.text.includes("true")), "yaml bool");

  const toml = highlightCode("# cfg\n[package]\nname = \"cppsh\"\nversion = \"0.1.0\"", "toml");
  assert(toml.lines[1].some((t) => t.kind === "type" && t.text === "[package]"), "toml section");
  assert(toml.lines[2].some((t) => t.kind === "type" && t.text.includes("name")), "toml key");

  const sql = highlightCode("SELECT id, name\nFROM users\nWHERE active = true; -- filter", "sql");
  assert(sql.lines[0].some((t) => t.kind === "keyword" && t.text === "SELECT"), "sql SELECT");
  assert(sql.lines[1].some((t) => t.kind === "keyword" && t.text === "FROM"), "sql FROM");
  assert(sql.lines[2].some((t) => t.kind === "comment"), "sql -- comment");

  const df = highlightCode("@@ -1,2 +1,3 @@ fn main\n-old\n+new\n ctx", "diff");
  assertEq(df.lines[0][0].kind, "function", "diff hunk");
  assertEq(df.lines[1][0].kind, "keyword", "diff del");
  assertEq(df.lines[2][0].kind, "string", "diff add");
});

test("incremental highlighting preserves multiline state across boundary", () => {
  const part1 = "/* start\n * middle\n";
  const part2 = " * end */\nconst x: string = \"ok\";\n";
  const full = part1 + part2;
  const r1 = highlightCode(part1, "ts");
  const inc = highlightCodeIncremental(full, "ts", { code: part1, result: r1 });
  const oneShot = highlightCode(full, "ts");
  assertEq(JSON.stringify(inc.lines), JSON.stringify(oneShot.lines), "incremental matches one-shot");
  assert(inc.lines[0] === r1.lines[0], "line 0 reused by reference");
  assert(inc.lines[1] === r1.lines[1], "line 1 reused by reference");
  assert(inc.lines[2][0].kind === "comment", "block comment state carried across boundary");
});

test("FileHighlightSession lazy windowing matches full highlight across checkpoints and jumps", () => {
  const src: string[] = [];
  for (let i = 0; i < 650; i++) {
    if (i === 150) src.push("/* block comment start");
    else if (i === 265) src.push("   block comment end */ const after = 1;");
    else if (i >= 150 && i < 265) src.push(`   * comment line ${i} with "quotes" and ${i}`);
    else if (i === 410) src.push("const tpl = `start");
    else if (i === 425) src.push("end`; const x: number = 0x1F;");
    else if (i > 410 && i < 425) src.push(`template line ${i} value`);
    else src.push(`export function fn${i}(a: string): number { return a.length + ${i}; }`);
  }
  const full = src.join("\n");
  const expected = highlightCode(full, "ts").lines;
  const session = new FileHighlightSession(full, "core.cpp.ts");
  session.warm(120);

  // Sequential scroll through the block comment + checkpoint 200.
  for (let i = 120; i < 280; i++) {
    assertEq(JSON.stringify(session.getLine(i)), JSON.stringify(expected[i]), `sequential line ${i}`);
  }
  // Random jump past template literal checkpoint 400.
  for (const i of [649, 500, 424, 418, 409, 50, 300, 199, 200, 201]) {
    assertEq(JSON.stringify(session.getLine(i)), JSON.stringify(expected[i]), `jump line ${i}`);
  }
  assertEq(session.getLine(-1).length, 0, "negative index safe");
  assertEq(session.getLine(9999).length, 0, "out-of-range safe");
});

test("FileHighlightSession checkpoints match full scan for raw strings, docstrings, and Go backticks", () => {
  const cases: Array<{ lang: string; open: string; mid: string; close: string; plain: string }> = [
    { lang: "cpp", open: "auto s = R\"tag(raw", mid: "line with \"quotes\" and )not-tag", close: ")tag\"; int x = 1;", plain: "int y = 2;" },
    { lang: "rust", open: "let s = r##\"raw", mid: "line with \"# inside", close: "\"##; let y = 2;", plain: "let z = 3;" },
    { lang: "python", open: "s = \"\"\"doc", mid: "doc line with 'quotes'", close: "end\"\"\"; x = 1", plain: "y = 2" },
    { lang: "go", open: "s := `raw", mid: "raw line with \"quotes\"", close: "end`; x := 1", plain: "y := 2" },
  ];
  for (const c of cases) {
    const lines: string[] = [];
    for (let i = 0; i < 450; i++) {
      if (i === 195) lines.push(c.open);
      else if (i === 208) lines.push(c.close);
      else if (i > 195 && i < 208) lines.push(c.mid);
      else lines.push(`${c.plain} // line ${i}`);
    }
    const src = lines.join("\n");
    const expected = highlightCode(src, c.lang).lines;
    const sess = new FileHighlightSession(src, c.lang);
    for (const idx of [449, 210, 205, 200, 196, 195, 194]) {
      assertEq(JSON.stringify(sess.getLine(idx)), JSON.stringify(expected[idx]), `${c.lang} line ${idx}`);
    }
  }
});

console.log("\n== Unified Diff Parser ==");

test("multi-file git diff with line numbers, new/deleted/renamed/binary files", () => {
  const patch = [
    "diff --git a/src/a.ts b/src/a.ts",
    "index 1111111..2222222 100644",
    "--- a/src/a.ts",
    "+++ b/src/a.ts",
    "@@ -10,3 +10,4 @@ function foo() {",
    "   const a = 1;",
    "-  const b = 2;",
    "+  const b = 3;",
    "+  const c = 4;",
    "   return a + b;",
    "@@ -30 +31 @@",
    "-old",
    "+new",
    "\\ No newline at end of file",
    "diff --git a/src/new.ts b/src/new.ts",
    "new file mode 100644",
    "--- /dev/null",
    "+++ b/src/new.ts",
    "@@ -0,0 +1,2 @@",
    "+line1",
    "+line2",
    "diff --git a/src/old.ts b/src/old.ts",
    "deleted file mode 100644",
    "--- a/src/old.ts",
    "+++ /dev/null",
    "@@ -1 +0,0 @@",
    "-gone",
    "diff --git a/before.ts b/after.ts",
    "similarity index 95%",
    "rename from before.ts",
    "rename to after.ts",
    "diff --git a/img.png b/img.png",
    "Binary files a/img.png and b/img.png differ",
    "",
  ].join("\n");

  const res = parseUnifiedDiff(patch);
  assertEq(res.files.length, 5, "5 file sections");
  assertEq(res.totalAdditions, 5, "total additions");
  assertEq(res.totalDeletions, 3, "total deletions");

  const f0 = res.files[0];
  assertEq(f0.path, "src/a.ts", "file 0 path");
  assertEq(f0.hunks.length, 2, "file 0 has 2 hunks");
  const h0 = f0.hunks[0];
  assertEq(h0.oldStart, 10, "hunk oldStart");
  assertEq(h0.oldCount, 3, "hunk oldCount");
  assertEq(h0.newStart, 10, "hunk newStart");
  assertEq(h0.newCount, 4, "hunk newCount");
  assertEq(h0.context, "function foo() {", "hunk context");
  assertEq(h0.lines[0].oldLine, 10, "ctx oldLine");
  assertEq(h0.lines[0].newLine, 10, "ctx newLine");
  assertEq(h0.lines[1].kind, "del", "del kind");
  assertEq(h0.lines[1].oldLine, 11, "del oldLine");
  assertEq(h0.lines[2].kind, "add", "add kind");
  assertEq(h0.lines[2].newLine, 11, "add newLine");
  assertEq(h0.lines[3].newLine, 12, "second add newLine");
  assertEq(h0.lines[4].oldLine, 12, "trailing ctx oldLine");
  assertEq(h0.lines[4].newLine, 13, "trailing ctx newLine");
  assertEq(f0.hunks[1].lines[2].kind, "meta", "no-newline marker");

  assertEq(res.files[1].status, "added", "new file status");
  assertEq(res.files[1].path, "src/new.ts", "new file path");
  assertEq(res.files[2].status, "deleted", "deleted status");
  assertEq(res.files[2].path, "src/old.ts", "deleted path");
  assertEq(res.files[3].status, "renamed", "renamed status");
  assertEq(res.files[3].path, "after.ts", "renamed path");
  assertEq(res.files[4].isBinary, true, "binary flag");
});

test("plain unified diff without diff --git header", () => {
  const res = parseUnifiedDiff("--- a/x.cpp\n+++ b/x.cpp\n@@ -1 +1 @@\n-int a;\n+int b;\n");
  assertEq(res.files.length, 1, "1 file");
  assertEq(res.files[0].path, "x.cpp", "plain path");
  assertEq(res.files[0].additions, 1, "1 add");
  assertEq(res.files[0].deletions, 1, "1 del");
});

console.log("\n== 60 Hz Streaming Throughput Gate ==");

test("60 Hz streaming Markdown + syntax highlighting stays well under 1 ms/frame", () => {
  const codeSample = [
    "export interface StreamState {",
    "  revision: number;",
    "  blocks: string[];",
    "  active: boolean;",
    "}",
    "",
    "export function reduce(state: StreamState, delta: string): StreamState {",
    "  // Append delta to the active tail without touching finalized blocks.",
    "  const next = state.blocks.slice();",
    "  next[next.length - 1] = (next[next.length - 1] ?? '') + delta;",
    "  return { ...state, revision: state.revision + 1, blocks: next };",
    "}",
  ].join("\n");

  const sections: string[] = ["# Pike Streaming Architecture\n\n"];
  for (let s = 0; s < 8; s++) {
    sections.push(
      `## Section ${s + 1}: Incremental Pipeline\n\n` +
        `The runtime routes **color-only** updates through \`TextEngine::recolor()\` in ~1.1 µs, bypassing Yoga and Pango shaping entirely. ` +
        `See [benchmarks](https://example.com/bench) and \`libs/core/src/core.cpp:410\` for details.\n\n` +
        `- [x] Single-pass shaping on Engine thread\n` +
        `- [ ] Verify 60 Hz tail updates\n` +
        `  - nested item with *italic* and ~~strikethrough~~\n\n` +
        `> **Invariant:** GTK main thread never runs Pango layout.\n\n` +
        `| Metric | Headless | Warm Pango |\n| --- | ---: | ---: |\n| Stream tail | 37 µs | 288 µs |\n| Scroll 1-row | 81 µs | 341 µs |\n\n`
    );
    if (s === 2 || s === 5) {
      sections.push("```ts\n");
      for (let r = 0; r < 10; r++) sections.push(codeSample + "\n");
      sections.push("```\n\n");
    }
  }
  sections.push("Final summary paragraph with `inline_code` and **bold text**.\n");
  const full = sections.join("");

  const stream = createMarkdownStream();
  let hlCache: { code: string; result: HighlightResult } | null = null;
  let totalBlocks = 0;
  let reusedSum = 0;
  let frames = 0;
  const frameTimes: number[] = [];

  // Warm up JIT with a smaller stream first so steady-state numbers exclude tier-up noise.
  const warm = createMarkdownStream();
  for (let pos = 0; pos < 2048; pos += 12) warm.update(full.slice(0, pos));

  // Stream in ~12-byte token chunks (~16.67 ms per tick simulated).
  for (let pos = 0; pos < full.length; pos += 12) {
    const slice = full.slice(0, Math.min(full.length, pos + 12));
    const t0 = performance.now();
    const doc = stream.update(slice);
    // Mirror MarkdownView: highlight fenced code blocks (using incremental cache for active tail).
    for (const b of doc.blocks) {
      if (b.type === "code") {
        if (b.complete && hlCache?.code === b.code) continue;
        const res = highlightCodeIncremental(b.code, b.language, hlCache);
        if (!b.complete) hlCache = { code: b.code, result: res };
      }
    }
    const dt = performance.now() - t0;
    frameTimes.push(dt);
    totalBlocks = doc.blocks.length;
    reusedSum += doc.reusedBlocks;
    frames++;
  }

  frameTimes.sort((a, b) => a - b);
  const sum = frameTimes.reduce((a, b) => a + b, 0);
  const avg = sum / frames;
  const p50 = frameTimes[Math.floor(frames * 0.5)];
  const p95 = frameTimes[Math.floor(frames * 0.95)];
  const max = frameTimes[frames - 1];
  const bytesPerSec = (full.length / (sum / 1000)) / (1024 * 1024);

  console.log(
    `    ${frames} frames, ${(full.length / 1024).toFixed(1)} KiB doc, ${totalBlocks} blocks | ` +
      `avg=${avg.toFixed(4)} ms  p50=${p50.toFixed(4)} ms  p95=${p95.toFixed(4)} ms  max=${max.toFixed(4)} ms | ` +
      `${bytesPerSec.toFixed(1)} MiB/s | avg reused blocks/frame=${(reusedSum / frames).toFixed(1)}`
  );

  assert(frames > 500, "realistic frame count");
  assert(avg < 0.5, `avg frame ${avg.toFixed(4)} ms < 0.5 ms`);
  assert(p95 < 1.0, `p95 frame ${p95.toFixed(4)} ms < 1.0 ms`);
});

console.log(`\nOK: ${passed} markdown/highlight/diff tests passed.`);
