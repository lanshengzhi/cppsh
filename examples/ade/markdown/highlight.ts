/**
 * Lightweight single-pass lexical syntax highlighter for cppsh ADE.
 *
 * Zero dependencies, no backtracking regexes: scans each line once by char code,
 * carries a tiny explicit state across lines for block comments / multiline strings,
 * and merges adjacent tokens of the same kind to minimize `<Span>` count.
 */

export type SyntaxTokenKind =
  | "keyword"
  | "string"
  | "comment"
  | "number"
  | "type"
  | "function"
  | "operator"
  | "punctuation"
  | "plain";

export interface SyntaxToken {
  kind: SyntaxTokenKind;
  text: string;
}

export type HighlightedLine = SyntaxToken[];

export interface HighlightResult {
  language: string;
  lines: HighlightedLine[];
  /** Lexical state at the start of each line (enables exact O(tail) incremental re-highlighting). */
  states?: ScanState[];
}

interface ScanState {
  /** 0 = normal, 1 = block comment, 2 = multiline string/template/heredoc/raw */
  mode: 0 | 1 | 2;
  /** Closing delimiter when mode !== 0 (e.g. "*\/", "\"\"\"", "\nEOF"). */
  end: string;
}

interface LangSpec {
  id: string;
  lineComments: readonly string[];
  blockComment?: readonly [string, string];
  singleQuote: boolean;
  doubleQuote: boolean;
  backtick: boolean;
  tripleQuote: boolean;
  rawStrings: boolean;
  hashPreprocessor: boolean;
  rustAttributes: boolean;
  shellVars: boolean;
  caseInsensitive: boolean;
  keyValueKeys: boolean;
  pascalCaseTypes: boolean;
  keywords: ReadonlySet<string>;
  types: ReadonlySet<string>;
  constants: ReadonlySet<string>;
}

function setOf(words: readonly string[] = []): ReadonlySet<string> {
  return new Set(words);
}

const C_KEYWORDS = setOf([
  "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "break",
  "case", "catch", "class", "co_await", "co_return", "co_yield", "compl", "concept",
  "const", "consteval", "constexpr", "constinit", "continue", "decltype", "default",
  "delete", "do", "else", "enum", "explicit", "export", "extern", "false", "for",
  "friend", "goto", "if", "inline", "mutable", "namespace", "new", "noexcept", "not",
  "not_eq", "nullptr", "operator", "or", "or_eq", "private", "protected", "public",
  "register", "requires", "return", "sizeof", "static", "static_assert", "static_cast",
  "struct", "switch", "template", "this", "thread_local", "throw", "true", "try",
  "typedef", "typeid", "typename", "union", "using", "virtual", "void", "volatile",
  "while", "xor", "xor_eq",
]);

const C_TYPES = setOf([
  "bool", "char", "char8_t", "char16_t", "char32_t", "double", "float", "int", "long",
  "short", "signed", "unsigned", "wchar_t", "size_t", "ssize_t", "ptrdiff_t", "intptr_t",
  "uintptr_t", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t",
  "uint32_t", "uint64_t", "string", "wstring", "vector", "array", "map", "unordered_map",
  "set", "unordered_set", "optional", "variant", "tuple", "pair", "shared_ptr",
  "unique_ptr", "weak_ptr", "function", "atomic", "thread", "mutex", "string_view",
]);

const JS_KEYWORDS = setOf([
  "abstract", "any", "as", "asserts", "async", "await", "break", "case", "catch",
  "class", "const", "continue", "debugger", "declare", "default", "delete", "do",
  "else", "enum", "export", "extends", "false", "finally", "for", "from", "function",
  "get", "if", "implements", "import", "in", "infer", "instanceof", "interface", "is",
  "keyof", "let", "module", "namespace", "never", "new", "null", "of", "override",
  "private", "protected", "public", "readonly", "require", "return", "satisfies",
  "set", "static", "super", "switch", "this", "throw", "true", "try", "type",
  "typeof", "undefined", "unique", "unknown", "using", "var", "void", "while", "yield",
]);

const JS_TYPES = setOf([
  "Array", "Boolean", "Date", "Error", "Function", "Map", "Math", "Number", "Object",
  "Promise", "Record", "RegExp", "Set", "String", "Symbol", "WeakMap", "WeakSet",
  "Partial", "Required", "Readonly", "Pick", "Omit", "Exclude", "Extract", "ReturnType",
  "Parameters", "Uint8Array", "Uint16Array", "Uint32Array", "Int8Array", "Int16Array",
  "Int32Array", "Float32Array", "Float64Array", "ArrayBuffer", "DataView", "JSON",
  "console", "window", "document", "globalThis",
]);

const RUST_KEYWORDS = setOf([
  "as", "async", "await", "break", "const", "continue", "crate", "dyn", "else", "enum",
  "extern", "false", "fn", "for", "if", "impl", "in", "let", "loop", "match", "mod",
  "move", "mut", "pub", "ref", "return", "static", "struct", "super", "trait", "true",
  "type", "unsafe", "use", "where", "while", "yield",
]);

const RUST_TYPES = setOf([
  "bool", "char", "str", "String", "u8", "u16", "u32", "u64", "u128", "usize", "i8",
  "i16", "i32", "i64", "i128", "isize", "f32", "f64", "Vec", "Option", "Some", "None",
  "Result", "Ok", "Err", "Box", "Rc", "Arc", "Cell", "RefCell", "HashMap", "HashSet",
  "BTreeMap", "BTreeSet", "Self", "self", "Copy", "Clone", "Debug", "Default", "Send", "Sync",
]);

const PY_KEYWORDS = setOf([
  "and", "as", "assert", "async", "await", "break", "case", "class", "continue",
  "def", "del", "elif", "else", "except", "finally", "for", "from", "global", "if",
  "import", "in", "is", "lambda", "match", "nonlocal", "not", "or", "pass", "raise",
  "return", "try", "while", "with", "yield",
]);

const PY_TYPES = setOf([
  "int", "float", "str", "bool", "bytes", "bytearray", "list", "tuple", "dict", "set",
  "frozenset", "object", "type", "complex", "memoryview", "range", "slice", "property",
  "staticmethod", "classmethod", "super", "self", "cls", "Exception", "ValueError",
  "TypeError", "KeyError", "IndexError", "RuntimeError", "NotImplementedError",
]);

const GO_KEYWORDS = setOf([
  "break", "case", "chan", "const", "continue", "default", "defer", "else", "fallthrough",
  "for", "func", "go", "goto", "if", "import", "interface", "map", "package", "range",
  "return", "select", "struct", "switch", "type", "var",
]);

const GO_TYPES = setOf([
  "bool", "byte", "complex64", "complex128", "error", "float32", "float64", "int",
  "int8", "int16", "int32", "int64", "rune", "string", "uint", "uint8", "uint16",
  "uint32", "uint64", "uintptr", "any", "comparable",
]);

const SHELL_KEYWORDS = setOf([
  "if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case",
  "esac", "in", "function", "select", "time", "coproc", "return", "break", "continue",
  "local", "export", "readonly", "declare", "typeset",
]);

const JSON_KEYWORDS = setOf(["true", "false", "null"]);

const YAML_KEYWORDS = setOf([
  "true", "false", "null", "yes", "no", "on", "off", "True", "False", "Null", "NULL",
  "Yes", "No", "On", "Off", "~",
]);

const SQL_KEYWORDS = setOf([
  "select", "from", "where", "insert", "into", "values", "update", "set", "delete",
  "create", "table", "alter", "drop", "index", "view", "join", "left", "right", "inner",
  "outer", "cross", "full", "on", "and", "or", "not", "null", "as", "group", "order",
  "by", "limit", "offset", "having", "distinct", "union", "all", "with", "case", "when",
  "then", "else", "end", "exists", "in", "is", "like", "ilike", "between", "asc", "desc",
  "primary", "key", "foreign", "references", "unique", "constraint", "default", "check",
  "begin", "commit", "rollback", "transaction", "grant", "revoke", "explain", "analyze",
]);

const SQL_TYPES = setOf([
  "int", "integer", "bigint", "smallint", "serial", "bigserial", "varchar", "char",
  "text", "boolean", "bool", "date", "timestamp", "timestamptz", "datetime", "json",
  "jsonb", "uuid", "numeric", "decimal", "real", "double", "precision", "float", "blob",
]);

const LANGS: Record<string, LangSpec> = {
  c: {
    id: "c",
    lineComments: ["//"],
    blockComment: ["/*", "*/"],
    singleQuote: true,
    doubleQuote: true,
    backtick: false,
    tripleQuote: false,
    rawStrings: false,
    hashPreprocessor: true,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: false,
    pascalCaseTypes: true,
    keywords: C_KEYWORDS,
    types: C_TYPES,
    constants: setOf(["NULL", "true", "false", "nullptr"]),
  },
  cpp: {
    id: "cpp",
    lineComments: ["//"],
    blockComment: ["/*", "*/"],
    singleQuote: true,
    doubleQuote: true,
    backtick: false,
    tripleQuote: false,
    rawStrings: true,
    hashPreprocessor: true,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: false,
    pascalCaseTypes: true,
    keywords: C_KEYWORDS,
    types: C_TYPES,
    constants: setOf(["NULL", "true", "false", "nullptr"]),
  },
  ts: {
    id: "ts",
    lineComments: ["//"],
    blockComment: ["/*", "*/"],
    singleQuote: true,
    doubleQuote: true,
    backtick: true,
    tripleQuote: false,
    rawStrings: false,
    hashPreprocessor: false,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: true,
    pascalCaseTypes: true,
    keywords: JS_KEYWORDS,
    types: JS_TYPES,
    constants: setOf(["true", "false", "null", "undefined", "NaN", "Infinity"]),
  },
  rust: {
    id: "rust",
    lineComments: ["//"],
    blockComment: ["/*", "*/"],
    singleQuote: true,
    doubleQuote: true,
    backtick: false,
    tripleQuote: false,
    rawStrings: true,
    hashPreprocessor: false,
    rustAttributes: true,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: false,
    pascalCaseTypes: true,
    keywords: RUST_KEYWORDS,
    types: RUST_TYPES,
    constants: setOf(["true", "false", "None", "Some", "Ok", "Err"]),
  },
  python: {
    id: "python",
    lineComments: ["#"],
    singleQuote: true,
    doubleQuote: true,
    backtick: false,
    tripleQuote: true,
    rawStrings: true,
    hashPreprocessor: false,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: false,
    pascalCaseTypes: true,
    keywords: PY_KEYWORDS,
    types: PY_TYPES,
    constants: setOf(["True", "False", "None", "NotImplemented", "Ellipsis"]),
  },
  go: {
    id: "go",
    lineComments: ["//"],
    blockComment: ["/*", "*/"],
    singleQuote: true,
    doubleQuote: true,
    backtick: true,
    tripleQuote: false,
    rawStrings: false,
    hashPreprocessor: false,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: false,
    pascalCaseTypes: true,
    keywords: GO_KEYWORDS,
    types: GO_TYPES,
    constants: setOf(["true", "false", "nil", "iota"]),
  },
  shell: {
    id: "shell",
    lineComments: ["#"],
    singleQuote: true,
    doubleQuote: true,
    backtick: true,
    tripleQuote: false,
    rawStrings: false,
    hashPreprocessor: false,
    rustAttributes: false,
    shellVars: true,
    caseInsensitive: false,
    keyValueKeys: false,
    pascalCaseTypes: false,
    keywords: SHELL_KEYWORDS,
    types: setOf(["PATH", "HOME", "USER", "PWD", "SHELL", "LANG", "LD_LIBRARY_PATH"]),
    constants: setOf(["true", "false"]),
  },
  json: {
    id: "json",
    lineComments: ["//"],
    blockComment: ["/*", "*/"],
    singleQuote: false,
    doubleQuote: true,
    backtick: false,
    tripleQuote: false,
    rawStrings: false,
    hashPreprocessor: false,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: true,
    pascalCaseTypes: false,
    keywords: JSON_KEYWORDS,
    types: setOf(),
    constants: setOf(["true", "false", "null"]),
  },
  yaml: {
    id: "yaml",
    lineComments: ["#"],
    singleQuote: true,
    doubleQuote: true,
    backtick: false,
    tripleQuote: false,
    rawStrings: false,
    hashPreprocessor: false,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: true,
    pascalCaseTypes: false,
    keywords: YAML_KEYWORDS,
    types: setOf(["!!str", "!!int", "!!bool", "!!map", "!!seq", "!!null"]),
    constants: setOf(["true", "false", "null", "yes", "no", "on", "off", "~"]),
  },
  toml: {
    id: "toml",
    lineComments: ["#"],
    singleQuote: true,
    doubleQuote: true,
    backtick: false,
    tripleQuote: true,
    rawStrings: false,
    hashPreprocessor: false,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: false,
    keyValueKeys: true,
    pascalCaseTypes: false,
    keywords: setOf(["true", "false"]),
    types: setOf(),
    constants: setOf(["true", "false"]),
  },
  sql: {
    id: "sql",
    lineComments: ["--"],
    blockComment: ["/*", "*/"],
    singleQuote: true,
    doubleQuote: true,
    backtick: true,
    tripleQuote: false,
    rawStrings: false,
    hashPreprocessor: false,
    rustAttributes: false,
    shellVars: false,
    caseInsensitive: true,
    keyValueKeys: false,
    pascalCaseTypes: false,
    keywords: SQL_KEYWORDS,
    types: SQL_TYPES,
    constants: setOf(["null", "true", "false"]),
  },
};

const ALIASES: Record<string, string> = {
  c: "c",
  h: "c",
  cpp: "cpp",
  cc: "cpp",
  cxx: "cpp",
  cxxm: "cpp",
  hpp: "cpp",
  hh: "cpp",
  hxx: "cpp",
  "c++": "cpp",
  "objective-c": "c",
  objc: "c",
  mm: "cpp",
  js: "ts",
  jsx: "ts",
  mjs: "ts",
  cjs: "ts",
  ts: "ts",
  tsx: "ts",
  mts: "ts",
  cts: "ts",
  javascript: "ts",
  typescript: "ts",
  node: "ts",
  rust: "rust",
  rs: "rust",
  python: "python",
  py: "python",
  pyw: "python",
  pyi: "python",
  go: "go",
  golang: "go",
  sh: "shell",
  bash: "shell",
  zsh: "shell",
  shell: "shell",
  console: "shell",
  terminal: "shell",
  fish: "shell",
  json: "json",
  jsonc: "json",
  json5: "json",
  yaml: "yaml",
  yml: "yaml",
  toml: "toml",
  sql: "sql",
  mysql: "sql",
  postgres: "sql",
  postgresql: "sql",
  sqlite: "sql",
  diff: "diff",
  patch: "diff",
  text: "plain",
  txt: "plain",
  plain: "plain",
  plaintext: "plain",
  markdown: "plain",
  md: "plain",
  html: "plain",
  css: "plain",
  xml: "plain",
};

const EXT_TO_LANG: Record<string, string> = {
  c: "c",
  h: "c",
  cpp: "cpp",
  cc: "cpp",
  cxx: "cpp",
  hpp: "cpp",
  hh: "cpp",
  hxx: "cpp",
  ipp: "cpp",
  m: "c",
  mm: "cpp",
  ts: "ts",
  tsx: "ts",
  mts: "ts",
  cts: "ts",
  js: "ts",
  jsx: "ts",
  mjs: "ts",
  cjs: "ts",
  rs: "rust",
  py: "python",
  pyi: "python",
  pyw: "python",
  go: "go",
  sh: "shell",
  bash: "shell",
  zsh: "shell",
  json: "json",
  jsonc: "json",
  yaml: "yaml",
  yml: "yaml",
  toml: "toml",
  sql: "sql",
  diff: "diff",
  patch: "diff",
  md: "plain",
  txt: "plain",
};

/** Normalizes a fence info string or file path into a canonical highlighter language id. */
export function inferLanguage(langOrPath: string | undefined | null): string {
  if (!langOrPath) return "plain";
  let s = langOrPath.trim().toLowerCase();
  if (!s) return "plain";
  // Strip fence metadata like "ts title=foo.ts" or "{.tsx}" or "language-cpp".
  s = s.split(/[\s,{]/)[0].replace(/^\./, "").replace(/^language-/, "");
  if (ALIASES[s]) return ALIASES[s];
  const base = s.slice(s.lastIndexOf("/") + 1);
  if (base === "dockerfile" || base === "makefile" || base === "cmake") return "shell";
  const dot = base.lastIndexOf(".");
  if (dot >= 0) {
    const ext = base.slice(dot + 1);
    if (EXT_TO_LANG[ext]) return EXT_TO_LANG[ext];
  }
  return ALIASES[s] ?? "plain";
}

function isDigit(code: number): boolean {
  return code >= 48 && code <= 57;
}

function isHexDigit(code: number): boolean {
  return isDigit(code) || (code >= 97 && code <= 102) || (code >= 65 && code <= 70);
}

function isIdentStart(code: number): boolean {
  return (
    (code >= 97 && code <= 122) ||
    (code >= 65 && code <= 90) ||
    code === 95 ||
    code === 36 || // $
    code >= 128
  );
}

function isIdentPart(code: number): boolean {
  return isIdentStart(code) || isDigit(code);
}

function isOperatorChar(code: number): boolean {
  return (
    code === 43 || // +
    code === 45 || // -
    code === 42 || // *
    code === 47 || // /
    code === 37 || // %
    code === 61 || // =
    code === 33 || // !
    code === 60 || // <
    code === 62 || // >
    code === 38 || // &
    code === 124 || // |
    code === 94 || // ^
    code === 126 || // ~
    code === 63 || // ?
    code === 58 // :
  );
}

function isPunctChar(code: number): boolean {
  return (
    code === 40 || // (
    code === 41 || // )
    code === 91 || // [
    code === 93 || // ]
    code === 123 || // {
    code === 125 || // }
    code === 46 || // .
    code === 44 || // ,
    code === 59 // ;
  );
}

function pushToken(out: SyntaxToken[], kind: SyntaxTokenKind, text: string): void {
  if (!text) return;
  const last = out[out.length - 1];
  if (last && last.kind === kind) {
    last.text += text;
  } else {
    out.push({ kind, text });
  }
}

function startsWithAt(line: string, idx: number, needle: string): boolean {
  return line.startsWith(needle, idx);
}

/** Scans a shell double-quoted string, highlighting `$VAR` / `${VAR}` / `$(...)` interpolations. */
function scanShellDoubleQuoted(line: string, start: number, out: HighlightedLine): number {
  const n = line.length;
  let segStart = start;
  let i = start + 1;
  pushToken(out, "string", '"');
  while (i < n) {
    const c = line[i];
    if (c === "\\" && i + 1 < n) {
      i += 2;
      continue;
    }
    if (c === '"') {
      pushToken(out, "string", line.slice(segStart, i + 1));
      return i + 1;
    }
    if (c === "$" && i + 1 < n) {
      if (i > segStart) pushToken(out, "string", line.slice(segStart, i));
      const next = line[i + 1];
      if (next === "{") {
        const close = line.indexOf("}", i + 2);
        const stop = close >= 0 ? close + 1 : n;
        pushToken(out, "number", line.slice(i, stop));
        i = stop;
      } else if (next === "(") {
        const close = line.indexOf(")", i + 2);
        const stop = close >= 0 ? close + 1 : n;
        pushToken(out, "number", line.slice(i, stop));
        i = stop;
      } else if (/[A-Za-z0-9_?@#*!$-]/.test(next)) {
        let j = i + 2;
        if (/[A-Za-z_]/.test(next)) {
          while (j < n && /[A-Za-z0-9_]/.test(line[j])) j++;
        }
        pushToken(out, "number", line.slice(i, j));
        i = j;
      } else {
        pushToken(out, "string", "$");
        i++;
      }
      segStart = i;
      continue;
    }
    i++;
  }
  pushToken(out, "string", line.slice(segStart));
  return n;
}

/** Matches a quoted string starting at `start` (where line[start] === quote). Returns end index (exclusive) or -1 if unclosed. */
function scanQuoted(line: string, start: number, quote: string, allowEscape = true): number {
  const n = line.length;
  let i = start + 1;
  while (i < n) {
    const c = line[i];
    if (allowEscape && c === "\\") {
      i += 2;
      continue;
    }
    if (c === quote) return i + 1;
    i++;
  }
  return -1;
}

function scanLine(
  line: string,
  spec: LangSpec | null,
  state: ScanState
): HighlightedLine {
  const out: HighlightedLine = [];
  const n = line.length;
  let i = 0;

  if (!spec) {
    return [{ kind: "plain", text: line }];
  }

  // 1. Continue multiline construct from a previous line.
  if (state.mode !== 0) {
    const idx = line.indexOf(state.end);
    if (idx < 0) {
      return [{ kind: state.mode === 1 ? "comment" : "string", text: line }];
    }
    const stop = idx + state.end.length;
    pushToken(out, state.mode === 1 ? "comment" : "string", line.slice(0, stop));
    state.mode = 0;
    state.end = "";
    i = stop;
  }

  let atLineStart = i === 0;
  let expectShellCommand = spec.id === "shell";
  let afterInclude = false;

  while (i < n) {
    const code = line.charCodeAt(i);
    const ch = line[i];

    // Whitespace
    if (code === 32 || code === 9 || code === 13) {
      const start = i;
      while (i < n) {
        const c = line.charCodeAt(i);
        if (c !== 32 && c !== 9 && c !== 13) break;
        i++;
      }
      pushToken(out, "plain", line.slice(start, i));
      continue;
    }

    // C/C++ preprocessor directive at start of line
    if (spec.hashPreprocessor && ch === "#" && atLineStart) {
      const m = /^#\s*[A-Za-z_]+/.exec(line.slice(i));
      if (m) {
        pushToken(out, "keyword", m[0]);
        i += m[0].length;
        afterInclude = /#\s*include\b/.test(m[0]);
        atLineStart = false;
        continue;
      }
    }

    // Rust attributes #[...] / #![...]
    if (spec.rustAttributes && ch === "#" && line[i + 1] === "[") {
      const close = line.indexOf("]", i + 2);
      const end = close >= 0 ? close + 1 : n;
      pushToken(out, "type", line.slice(i, end));
      i = end;
      atLineStart = false;
      continue;
    }

    // Line comments
    let matchedLineComment = false;
    for (const lc of spec.lineComments) {
      if (startsWithAt(line, i, lc)) {
        // In YAML/TOML/Shell, `#` inside an unquoted word is not a comment unless preceded by whitespace.
        if (lc === "#" && i > 0 && !/\s/.test(line[i - 1]) && spec.id !== "python") {
          continue;
        }
        pushToken(out, "comment", line.slice(i));
        i = n;
        matchedLineComment = true;
        break;
      }
    }
    if (matchedLineComment) break;

    // Block comments
    if (spec.blockComment && startsWithAt(line, i, spec.blockComment[0])) {
      const [open, close] = spec.blockComment;
      const endIdx = line.indexOf(close, i + open.length);
      if (endIdx < 0) {
        pushToken(out, "comment", line.slice(i));
        state.mode = 1;
        state.end = close;
        i = n;
      } else {
        const stop = endIdx + close.length;
        pushToken(out, "comment", line.slice(i, stop));
        i = stop;
      }
      atLineStart = false;
      continue;
    }

    // C++ include <...>
    if (afterInclude && ch === "<") {
      const close = line.indexOf(">", i + 1);
      const stop = close >= 0 ? close + 1 : n;
      pushToken(out, "string", line.slice(i, stop));
      i = stop;
      afterInclude = false;
      continue;
    }

    // Shell variables ($FOO, ${FOO}, $1, $?)
    if (spec.shellVars && ch === "$" && i + 1 < n) {
      const next = line[i + 1];
      if (next === "{") {
        const close = line.indexOf("}", i + 2);
        const stop = close >= 0 ? close + 1 : n;
        pushToken(out, "number", line.slice(i, stop));
        i = stop;
        continue;
      }
      if (/[A-Za-z0-9_?@#*!$-]/.test(next)) {
        let j = i + 2;
        if (/[A-Za-z_]/.test(next)) {
          while (j < n && /[A-Za-z0-9_]/.test(line[j])) j++;
        }
        pushToken(out, "number", line.slice(i, j));
        i = j;
        continue;
      }
    }

    // Strings
    const isQuote =
      (ch === '"' && spec.doubleQuote) ||
      (ch === "'" && spec.singleQuote) ||
      (ch === "`" && spec.backtick);

    if (isQuote) {
      // Rust lifetime 'a (not a char literal)
      if (spec.id === "rust" && ch === "'") {
        const rest = line.slice(i + 1);
        const lm = /^[A-Za-z_][A-Za-z0-9_]*/.exec(rest);
        if (lm && rest[lm[0].length] !== "'") {
          pushToken(out, "type", "'" + lm[0]);
          i += 1 + lm[0].length;
          continue;
        }
      }

      // Triple-quoted strings ("""...""" / '''...''')
      if (spec.tripleQuote && startsWithAt(line, i, ch.repeat(3))) {
        const triple = ch.repeat(3);
        const close = line.indexOf(triple, i + 3);
        if (close < 0) {
          pushToken(out, "string", line.slice(i));
          state.mode = 2;
          state.end = triple;
          i = n;
        } else {
          const stop = close + 3;
          pushToken(out, spec.keyValueKeys && /^\s*:/.test(line.slice(stop)) ? "type" : "string", line.slice(i, stop));
          i = stop;
        }
        atLineStart = false;
        continue;
      }

      if (spec.shellVars && ch === '"') {
        i = scanShellDoubleQuoted(line, i, out);
        atLineStart = false;
        expectShellCommand = false;
        continue;
      }

      const end = scanQuoted(line, i, ch);
      if (end < 0) {
        // Unclosed single/double/backtick string: if backtick in JS/Go, carry across lines.
        pushToken(out, "string", line.slice(i));
        if (ch === "`" && (spec.id === "ts" || spec.id === "go")) {
          state.mode = 2;
          state.end = "`";
        }
        i = n;
      } else {
        const isKey = spec.keyValueKeys && /^\s*:/.test(line.slice(end));
        pushToken(out, isKey ? "type" : "string", line.slice(i, end));
        i = end;
      }
      atLineStart = false;
      expectShellCommand = false;
      continue;
    }

    // Rust raw strings r"..." / r#"..."# / br#"..."#
    if (spec.rawStrings && (ch === "r" || ch === "b") && /[r#"]/.test(line[i + 1] ?? "")) {
      const m = /^(?:b?r)(#*)"/.exec(line.slice(i));
      if (m) {
        const closeDelim = '"' + m[1];
        const contentStart = i + m[0].length;
        const closeIdx = line.indexOf(closeDelim, contentStart);
        if (closeIdx < 0) {
          pushToken(out, "string", line.slice(i));
          state.mode = 2;
          state.end = closeDelim;
          i = n;
        } else {
          const stop = closeIdx + closeDelim.length;
          pushToken(out, "string", line.slice(i, stop));
          i = stop;
        }
        atLineStart = false;
        continue;
      }
    }

    // C++ raw string R"(...)" / R"delim(...)delim"
    if (spec.rawStrings && ch === "R" && line[i + 1] === '"') {
      const paren = line.indexOf("(", i + 2);
      if (paren > 0 && paren - i <= 18) {
        const delim = line.slice(i + 2, paren);
        const closeDelim = ")" + delim + '"';
        const closeIdx = line.indexOf(closeDelim, paren + 1);
        if (closeIdx < 0) {
          pushToken(out, "string", line.slice(i));
          state.mode = 2;
          state.end = closeDelim;
          i = n;
        } else {
          const stop = closeIdx + closeDelim.length;
          pushToken(out, "string", line.slice(i, stop));
          i = stop;
        }
        atLineStart = false;
        continue;
      }
    }

    // Numbers
    if (isDigit(code) || (ch === "." && i + 1 < n && isDigit(line.charCodeAt(i + 1)))) {
      const start = i;
      if (ch === "0" && (line[i + 1] === "x" || line[i + 1] === "X")) {
        i += 2;
        while (i < n && (isHexDigit(line.charCodeAt(i)) || line[i] === "_")) i++;
      } else if (ch === "0" && (line[i + 1] === "b" || line[i + 1] === "B")) {
        i += 2;
        while (i < n && (line[i] === "0" || line[i] === "1" || line[i] === "_")) i++;
      } else if (ch === "0" && (line[i + 1] === "o" || line[i + 1] === "O")) {
        i += 2;
        while (i < n && ((line[i] >= "0" && line[i] <= "7") || line[i] === "_")) i++;
      } else {
        while (i < n && (isDigit(line.charCodeAt(i)) || line[i] === "_")) i++;
        if (i < n && line[i] === "." && i + 1 < n && isDigit(line.charCodeAt(i + 1))) {
          i++;
          while (i < n && (isDigit(line.charCodeAt(i)) || line[i] === "_")) i++;
        }
        if (i < n && (line[i] === "e" || line[i] === "E")) {
          let j = i + 1;
          if (j < n && (line[j] === "+" || line[j] === "-")) j++;
          if (j < n && isDigit(line.charCodeAt(j))) {
            i = j + 1;
            while (i < n && isDigit(line.charCodeAt(i))) i++;
          }
        }
      }
      // Numeric suffixes: u64, i32, usize, f32, L, ULL, n, ms
      const sm = /^(?:u8|u16|u32|u64|u128|usize|i8|i16|i32|i64|i128|isize|f32|f64|ULL|ULL|LL|UL|ul|ull|L|l|n|ms|s)(?![A-Za-z0-9_])/.exec(
        line.slice(i)
      );
      if (sm) i += sm[0].length;
      pushToken(out, "number", line.slice(start, i));
      atLineStart = false;
      expectShellCommand = false;
      continue;
    }

    // YAML/TOML section headers [table] / [[array]]
    if ((spec.id === "toml" || spec.id === "yaml") && ch === "[" && atLineStart) {
      const close = line.indexOf("]", i + 1);
      const stop = close >= 0 ? close + 1 : n;
      pushToken(out, "type", line.slice(i, stop));
      i = stop;
      atLineStart = false;
      continue;
    }

    // Identifiers / keywords / types / function calls
    if (isIdentStart(code)) {
      const start = i;
      i++;
      while (i < n && isIdentPart(line.charCodeAt(i))) i++;
      const word = line.slice(start, i);
      const lookup = spec.caseInsensitive ? word.toLowerCase() : word;

      // Python / JS decorators
      if (start > 0 && line[start - 1] === "@" && !spec.shellVars) {
        pushToken(out, "function", word);
      } else if (spec.constants.has(lookup)) {
        pushToken(out, "number", word);
      } else if (spec.keywords.has(lookup)) {
        pushToken(out, "keyword", word);
        if (spec.id === "shell" && (lookup === "then" || lookup === "do" || lookup === "else" || lookup === "elif" || lookup === "in")) {
          expectShellCommand = true;
        }
      } else if (spec.types.has(lookup)) {
        pushToken(out, "type", word);
      } else {
        let j = i;
        while (j < n && (line[j] === " " || line[j] === "\t")) j++;
        const next = line[j];
        const isKv =
          spec.keyValueKeys &&
          ((next === ":" && line[j + 1] !== ":") || (spec.id === "toml" && next === "="));
        const isCall = next === "(" || isKv;
        const isPascal = spec.pascalCaseTypes && code >= 65 && code <= 90 && word.length > 1;
        if (spec.id === "shell" && expectShellCommand && /^[a-zA-Z_][a-zA-Z0-9_-]*$/.test(word)) {
          // Skip VAR=value assignments at command position.
          if (next === "=") {
            pushToken(out, "plain", word);
          } else {
            pushToken(out, "function", word);
            expectShellCommand = false;
          }
        } else if (isPascal && !isKv) {
          pushToken(out, "type", word);
        } else if (isCall) {
          pushToken(out, isKv ? "type" : "function", word);
        } else {
          pushToken(out, "plain", word);
        }
      }
      atLineStart = false;
      continue;
    }

    // Operators
    if (isOperatorChar(code)) {
      const start = i;
      i++;
      // Keep `::` and `->` as punctuation-ish operator units; group other runs.
      if (ch === ":" && line[i] === ":") {
        i++;
      } else if (ch === "-" && line[i] === ">") {
        i++;
      } else if (!(ch === "-" && spec.id === "sql")) {
        while (i < n && isOperatorChar(line.charCodeAt(i)) && !(line[i] === ":" && line[i + 1] === ":")) {
          // Stop before starting a line comment like `a + // comment` or `a / *b` (not a comment)
          if ((line[i] === "/" && line[i + 1] === "/") || (line[i] === "/" && line[i + 1] === "*")) break;
          if (line[i] === "-" && line[i + 1] === "-" && spec.id !== "sql") {
            // `a--` in C is decrement, keep it in operator
          }
          i++;
        }
      }
      const opText = line.slice(start, i);
      pushToken(out, opText === "::" ? "punctuation" : "operator", opText);
      if (spec.id === "shell" && (opText === "|" || opText === "||" || opText === "&&" || opText === ";")) {
        expectShellCommand = true;
      }
      atLineStart = false;
      continue;
    }

    // Punctuation
    if (isPunctChar(code)) {
      pushToken(out, "punctuation", ch);
      if (ch === ";" && spec.id === "shell") expectShellCommand = true;
      i++;
      atLineStart = false;
      continue;
    }

    // Unknown / other char
    pushToken(out, "plain", ch);
    i++;
    atLineStart = false;
  }

  return out;
}

function diffLine(line: string): HighlightedLine {
  if (line.startsWith("diff --git") || line.startsWith("index ") || line.startsWith("new file") || line.startsWith("deleted file") || line.startsWith("rename ") || line.startsWith("similarity ")) {
    return [{ kind: "keyword", text: line }];
  }
  if (line.startsWith("+++") || line.startsWith("---")) {
    return [{ kind: "type", text: line }];
  }
  if (line.startsWith("@@")) {
    const m = /^(@@ -\d+(?:,\d+)? \+\d+(?:,\d+)? @@)(.*)$/.exec(line);
    if (m) {
      const out: HighlightedLine = [{ kind: "function", text: m[1] }];
      if (m[2]) out.push({ kind: "comment", text: m[2] });
      return out;
    }
    return [{ kind: "function", text: line }];
  }
  if (line.startsWith("+")) return [{ kind: "string", text: line }];
  if (line.startsWith("-")) return [{ kind: "keyword", text: line }];
  if (line.startsWith("\\")) return [{ kind: "comment", text: line }];
  return [{ kind: "plain", text: line }];
}

function initialState(): ScanState {
  return { mode: 0, end: "" };
}

/**
 * Highlights source code into per-line syntax tokens.
 * `language` accepts fence names ("tsx", "c++", "rs", ...), aliases, or file paths.
 */
export function highlightCode(code: string, language: string): HighlightResult {
  const lang = inferLanguage(language);
  if (!code) return { language: lang, lines: [[{ kind: "plain", text: "" }]] };
  const rawLines = code.split("\n");
  const lines: HighlightedLine[] = new Array(rawLines.length);

  if (lang === "diff") {
    for (let i = 0; i < rawLines.length; i++) lines[i] = diffLine(rawLines[i]);
    return { language: lang, lines };
  }

  const spec = LANGS[lang] ?? null;
  const state = initialState();
  const states: ScanState[] = new Array(rawLines.length);
  for (let i = 0; i < rawLines.length; i++) {
    states[i] = { mode: state.mode, end: state.end };
    lines[i] = scanLine(rawLines[i], spec, state);
  }
  return { language: lang, lines, states };
}

const CHECKPOINT_STRIDE = 200;

/**
 * Zero-allocation state-only scanner used to precompute 200-line checkpoints.
 * Uses native `indexOf` to jump straight between multiline delimiters instead of
 * stepping through single-line tokens char by char.
 */
function skipLineState(line: string, spec: LangSpec, state: ScanState): void {
  const n = line.length;
  let pos = 0;

  while (pos < n) {
    if (state.mode !== 0) {
      const close = state.end;
      const idx = line.indexOf(close, pos);
      if (idx < 0) return;
      state.mode = 0;
      state.end = "";
      pos = idx + close.length;
      if (pos >= n) return;
    }

    // Find earliest multiline opener on this line.
    let bestIdx = -1;
    let kind = 0; // 1 = block comment, 2 = triple quote, 3 = backtick, 4 = raw string
    let rawClose = "";

    const consider = (idx: number, k: number, close = "") => {
      if (idx >= 0 && (bestIdx < 0 || idx < bestIdx)) {
        bestIdx = idx;
        kind = k;
        rawClose = close;
      }
    };

    if (spec.blockComment) consider(line.indexOf(spec.blockComment[0], pos), 1, spec.blockComment[1]);
    if (spec.tripleQuote) {
      consider(line.indexOf('"""', pos), 2, '"""');
      consider(line.indexOf("'''", pos), 2, "'''");
    }
    if (spec.backtick && (spec.id === "ts" || spec.id === "go")) {
      consider(line.indexOf("`", pos), 3, "`");
    }
    if (spec.rawStrings) {
      // C++ R"delim(... )delim" / Rust & Python r"..." / r#"..."#
      let p = pos;
      while (p < n) {
        const ri = line.indexOf("r", p);
        const Ri = line.indexOf("R\"", p);
        let nextR = -1;
        if (ri >= 0 && line[ri + 1] === "#") {
          let q = ri + 2;
          while (q < n && line[q] === "#") q++;
          if (line[q] === '"') nextR = ri;
        } else if (ri >= 0 && line[ri + 1] === '"') {
          nextR = ri;
        } else if (ri >= 0 && (line[ri + 1] === "\"" || line[ri + 1] === "'")) {
          nextR = ri;
        }
        if (Ri >= 0 && (nextR < 0 || Ri < nextR)) {
          const paren = line.indexOf("(", Ri + 2);
          if (paren > 0 && paren - Ri <= 18) {
            consider(Ri, 4, ")" + line.slice(Ri + 2, paren) + '"');
          }
          p = Ri + 2;
          continue;
        }
        if (nextR >= 0) {
          // Python triple-quoted raw string is already handled by tripleQuote above.
          if (spec.tripleQuote && (line.startsWith('"""', nextR + 1) || line.startsWith("'''", nextR + 1))) {
            p = nextR + 4;
            continue;
          }
          const hashes = /^r(#*)"/.exec(line.slice(nextR));
          if (hashes) {
            consider(nextR, 4, '"' + hashes[1]);
            p = nextR + hashes[0].length;
            continue;
          }
        }
        if (ri >= 0) {
          p = ri + 1;
          continue;
        }
        break;
      }
    }

    if (bestIdx < 0) return;

    if (kind === 1) {
      const closeIdx = line.indexOf(rawClose, bestIdx + 2);
      if (closeIdx < 0) {
        state.mode = 1;
        state.end = rawClose;
        return;
      }
      pos = closeIdx + rawClose.length;
    } else if (kind === 2) {
      const closeIdx = line.indexOf(rawClose, bestIdx + 3);
      if (closeIdx < 0) {
        state.mode = 2;
        state.end = rawClose;
        return;
      }
      pos = closeIdx + 3;
    } else if (kind === 3) {
      // Count unescaped backticks: odd count means template string continues onto next line.
      let count = 0;
      let last = bestIdx;
      for (let i = bestIdx; i < n; i++) {
        if (line[i] === "\\") {
          i++;
          continue;
        }
        if (line[i] === "`") {
          count++;
          last = i;
        }
      }
      if (count % 2 === 1) {
        state.mode = 2;
        state.end = "`";
        return;
      }
      pos = last + 1;
    } else {
      const closeIdx = line.indexOf(rawClose, bestIdx + 2);
      if (closeIdx < 0) {
        state.mode = 2;
        state.end = rawClose;
        return;
      }
      pos = closeIdx + rawClose.length;
    }
  }
}

/**
 * Lazy, windowed highlighter for large read-only file previews inside a virtualized `<List>`.
 *
 * Only lines requested by visible/recycled rows are tokenized. Lexical state checkpoints
 * every 200 lines bound random scrollbar jumps to <= 200 lines, while sequential scrolling
 * resumes from an O(1) frontier state.
 */
export class FileHighlightSession {
  readonly language: string;
  readonly totalLines: number;
  private rawLines: string[];
  private spec: LangSpec | null;
  private isDiff: boolean;
  private cache = new Map<number, HighlightedLine>();
  private checkpoints = new Map<number, ScanState>();
  private scannedUpTo = 0;
  private frontier: ScanState = initialState();
  private lastIndex = -1;
  private lastState: ScanState = initialState();

  constructor(code: string, language: string) {
    this.language = inferLanguage(language);
    this.rawLines = code ? code.split("\n") : [""];
    this.totalLines = this.rawLines.length;
    this.spec = LANGS[this.language] ?? null;
    this.isDiff = this.language === "diff";
    this.checkpoints.set(0, initialState());

    // Precompute lexical state checkpoints every 200 lines via native indexOf jumping
    // so opening a 1 MiB file stays fast and jumping anywhere rescans <= 200 lines.
    if (!this.isDiff && this.spec && this.totalLines > CHECKPOINT_STRIDE) {
      const st = initialState();
      for (let i = 0; i < this.totalLines; i++) {
        if (i > 0 && i % CHECKPOINT_STRIDE === 0) {
          this.checkpoints.set(i, { mode: st.mode, end: st.end });
        }
        skipLineState(this.rawLines[i], this.spec, st);
      }
    }
  }

  /** Pre-tokenizes the first screen of lines so initial mount renders immediately. */
  warm(count = 120): void {
    const end = Math.min(this.totalLines, Math.max(0, count));
    for (let i = 0; i < end; i++) this.getLine(i);
  }

  getLine(index: number): HighlightedLine {
    if (index < 0 || index >= this.totalLines) return [];
    const hit = this.cache.get(index);
    if (hit) return hit;
    const line = this.rawLines[index];
    if (this.isDiff || !this.spec) {
      const toks = this.isDiff ? diffLine(line) : [{ kind: "plain" as const, text: line }];
      this.cache.set(index, toks);
      return toks;
    }

    let start = 0;
    let state: ScanState = initialState();
    if (index === this.lastIndex + 1) {
      start = index;
      state = { mode: this.lastState.mode, end: this.lastState.end };
    } else if (index >= this.scannedUpTo && index - this.scannedUpTo <= CHECKPOINT_STRIDE * 2) {
      start = this.scannedUpTo;
      state = { mode: this.frontier.mode, end: this.frontier.end };
    } else {
      for (let p = Math.floor(index / CHECKPOINT_STRIDE) * CHECKPOINT_STRIDE; p >= 0; p -= CHECKPOINT_STRIDE) {
        const saved = this.checkpoints.get(p);
        if (saved) {
          start = p;
          state = { mode: saved.mode, end: saved.end };
          break;
        }
      }
    }

    let result: HighlightedLine = [];
    for (let i = start; i <= index; i++) {
      const toks = scanLine(this.rawLines[i], this.spec, state);
      this.cache.set(i, toks);
      if (i === this.scannedUpTo) {
        this.frontier = { mode: state.mode, end: state.end };
        this.scannedUpTo++;
      }
      if ((i + 1) % CHECKPOINT_STRIDE === 0 && !this.checkpoints.has(i + 1)) {
        this.checkpoints.set(i + 1, { mode: state.mode, end: state.end });
      }
      if (i === index) result = toks;
    }
    this.lastIndex = index;
    this.lastState = { mode: state.mode, end: state.end };
    return result;
  }
}

/**
 * Incremental variant for streaming code blocks: when `nextCode` extends `prev.code`,
 * reuses already-highlighted lines above the previous last line (the only line that can
 * still change, plus any multiline string/comment transition starting there).
 */
export function highlightCodeIncremental(
  nextCode: string,
  language: string,
  prev?: { code: string; result: HighlightResult } | null
): HighlightResult {
  if (!prev || !nextCode.startsWith(prev.code) || prev.code.length === 0) {
    return highlightCode(nextCode, language);
  }
  const lang = inferLanguage(language);
  if (lang !== prev.result.language) return highlightCode(nextCode, language);

  const prevLines = prev.result.lines;
  if (prevLines.length === 0) return highlightCode(nextCode, language);

  const lastNl = prev.code.lastIndexOf("\n");
  const prefixLineCount = lastNl >= 0 ? prev.code.split("\n").length - 1 : 0;
  const reuseCount = Math.min(prefixLineCount, prevLines.length);

  const rawLines = nextCode.split("\n");
  const out: HighlightedLine[] = new Array(rawLines.length);
  for (let i = 0; i < reuseCount; i++) out[i] = prevLines[i];

  if (lang === "diff") {
    for (let i = reuseCount; i < rawLines.length; i++) out[i] = diffLine(rawLines[i]);
    return { language: lang, lines: out };
  }

  const spec = LANGS[lang] ?? null;
  const saved = prev.result.states?.[reuseCount];
  const state: ScanState = saved ? { mode: saved.mode, end: saved.end } : initialState();
  if (!saved && reuseCount > 0) {
    for (let i = 0; i < reuseCount; i++) scanLine(rawLines[i], spec, state);
  }
  const states: ScanState[] = new Array(rawLines.length);
  for (let i = 0; i < reuseCount; i++) {
    states[i] = prev.result.states?.[i] ?? { mode: 0, end: "" };
  }
  for (let i = reuseCount; i < rawLines.length; i++) {
    states[i] = { mode: state.mode, end: state.end };
    out[i] = scanLine(rawLines[i], spec, state);
  }
  return { language: lang, lines: out, states };
}
