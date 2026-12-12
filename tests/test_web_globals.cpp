#include "cppsh/engine/engine.hpp"

#include <doctest/doctest.h>

#include <regex>
#include <string>
#include <unordered_set>
#include <vector>

using namespace cppsh;

namespace {

std::string find_text_output(const TurnResult& turn) {
  std::string out;
  for (const auto& item : turn.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout) {
        out = tl->layout->content.plain_text();
      }
    }
  }
  return out;
}

}  // namespace

TEST_CASE("Web globals: queueMicrotask schedules callbacks on QuickJS job queue") {
  constexpr const char* kModule = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";

const out = signal("");
const events = [];

events.push("sync-1");
queueMicrotask(() => {
  events.push("micro-1");
  queueMicrotask(() => {
    events.push("micro-nested");
    out.set(events.join(","));
  });
});
Promise.resolve().then(() => {
  events.push("promise-1");
});
setTimeout(() => {
  events.push("timer-1");
  out.set(events.join(","));
}, 10);
events.push("sync-2");

let threwTypeError = false;
try {
  queueMicrotask("not-a-function");
} catch (e) {
  threwTypeError = e instanceof TypeError;
}
if (!threwTypeError) throw new Error("expected TypeError for non-function");

mount(() => {
  const t = element("text");
  insert(t, () => out());
  return t;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kModule, "microtask.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(find_text_output(init) == "sync-1,sync-2,micro-1,promise-1,micro-nested");

  auto after_timer = engine.advance_time(10);
  REQUIRE_MESSAGE(after_timer.js.ok, after_timer.js.error);
  CHECK(find_text_output(after_timer) == "sync-1,sync-2,micro-1,promise-1,micro-nested,timer-1");
}

TEST_CASE("Web globals: crypto.randomUUID produces unique RFC 4122 v4 UUIDs") {
  constexpr const char* kModule = R"js(
import { mount } from "cppsh";
import { element, text, append } from "cppsh:rt";

const ids = [];
for (let i = 0; i < 32; ++i) {
  ids.push(crypto.randomUUID());
}

mount(() => {
  const t = element("text");
  append(t, text(ids.join("\n")));
  return t;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kModule, "uuid.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::string raw = find_text_output(init);
  REQUIRE_FALSE(raw.empty());

  const std::regex uuid_v4_re("^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$");
  std::unordered_set<std::string> seen;
  size_t pos = 0;
  while (pos < raw.size()) {
    size_t nl = raw.find('\n', pos);
    std::string id = (nl == std::string::npos) ? raw.substr(pos) : raw.substr(pos, nl - pos);
    CHECK_MESSAGE(std::regex_match(id, uuid_v4_re), "invalid UUID v4: " << id);
    seen.insert(id);
    if (nl == std::string::npos) break;
    pos = nl + 1;
  }
  CHECK(seen.size() == 32);
}

TEST_CASE("Web globals: TextEncoder encodes UTF-8 including multi-byte and lone surrogates") {
  constexpr const char* kModule = R"js(
import { mount } from "cppsh";
import { element, text, append } from "cppsh:rt";

const enc = new TextEncoder();
if (enc.encoding !== "utf-8") throw new Error("bad encoding: " + enc.encoding);

const eq = (a, b) => {
  if (!(a instanceof Uint8Array)) return false;
  if (a.length !== b.length) return false;
  for (let i = 0; i < b.length; ++i) if (a[i] !== b[i]) return false;
  return true;
};

if (!eq(enc.encode(), [])) throw new Error("empty undefined failed");
if (!eq(enc.encode(""), [])) throw new Error("empty string failed");
if (!eq(enc.encode("hello"), [104, 101, 108, 108, 111])) throw new Error("ascii failed");
// 2-byte 'é' (U+00E9), 3-byte '中' (U+4E2D), 4-byte '🚀' (U+1F680)
if (!eq(enc.encode("é"), [0xC3, 0xA9])) throw new Error("2-byte failed");
if (!eq(enc.encode("中"), [0xE4, 0xB8, 0xAD])) throw new Error("3-byte failed");
if (!eq(enc.encode("🚀"), [0xF0, 0x9F, 0x9A, 0x80])) throw new Error("4-byte failed");

// Lone surrogates must become U+FFFD (EF BF BD)
if (!eq(enc.encode("a\uD800b"), [0x61, 0xEF, 0xBF, 0xBD, 0x62])) throw new Error("lone high surrogate failed");
if (!eq(enc.encode("\uDC00"), [0xEF, 0xBF, 0xBD])) throw new Error("lone low surrogate failed");

// encodeInto respects buffer capacity without splitting multi-byte chars
const buf = new Uint8Array(5);
const r1 = enc.encodeInto("a🚀b", buf);
// 'a' is 1 byte (1 UTF-16 unit), '🚀' is 4 bytes (2 UTF-16 units) -> fits in 5 bytes!
if (r1.read !== 3 || r1.written !== 5) throw new Error("encodeInto exact failed: " + JSON.stringify(r1));
if (!eq(buf, [0x61, 0xF0, 0x9F, 0x9A, 0x80])) throw new Error("encodeInto bytes failed");

const small = new Uint8Array(4);
const r2 = enc.encodeInto("a🚀", small);
// Only 'a' fits; '🚀' needs 4 bytes so only 3 bytes remain.
if (r2.read !== 1 || r2.written !== 1 || small[0] !== 0x61) {
  throw new Error("encodeInto partial failed: " + JSON.stringify(r2));
}

mount(() => {
  const t = element("text");
  append(t, text("encoder-ok"));
  return t;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kModule, "text_encoder.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(find_text_output(init) == "encoder-ok");
}

TEST_CASE("Web globals: TextDecoder decodes UTF-8 with BOM, fatal, and streaming support") {
  constexpr const char* kModule = R"js(
import { mount } from "cppsh";
import { element, text, append } from "cppsh:rt";

const dec = new TextDecoder();
if (dec.encoding !== "utf-8" || dec.fatal !== false || dec.ignoreBOM !== false) {
  throw new Error("default decoder props wrong");
}

// Case-insensitive UTF-8 labels
for (const lbl of ["utf-8", "UTF-8", "utf8", "  unicode-1-1-utf-8  "]) {
  const d = new TextDecoder(lbl);
  if (d.encoding !== "utf-8") throw new Error("label failed: " + lbl);
}

// Unsupported label throws RangeError
let badLabelErr = false;
try {
  new TextDecoder("utf-16le");
} catch (e) {
  badLabelErr = e instanceof RangeError;
}
if (!badLabelErr) throw new Error("expected RangeError for unsupported label");

// Empty & undefined input
if (dec.decode() !== "" || dec.decode(undefined) !== "") throw new Error("empty decode failed");

// Roundtrip multi-byte Unicode + ArrayBuffer + subarray + DataView
const sample = "Hello é 中 🚀!";
const encoded = new TextEncoder().encode(sample);
if (dec.decode(encoded) !== sample) throw new Error("Uint8Array decode failed");
if (dec.decode(encoded.buffer) !== sample) throw new Error("ArrayBuffer decode failed");

const padded = new Uint8Array(encoded.length + 4);
padded.set(encoded, 2);
const sub = padded.subarray(2, 2 + encoded.length);
if (dec.decode(sub) !== sample) throw new Error("subarray decode failed");
const dv = new DataView(padded.buffer, 2, encoded.length);
if (dec.decode(dv) !== sample) throw new Error("DataView decode failed");

// BOM handling
const withBom = new Uint8Array([0xEF, 0xBB, 0xBF, 0x61, 0x62]);
if (dec.decode(withBom) !== "ab") throw new Error("default BOM strip failed");
const keepBom = new TextDecoder("utf-8", { ignoreBOM: true });
if (keepBom.ignoreBOM !== true) throw new Error("ignoreBOM prop wrong");
if (keepBom.decode(withBom) !== "\uFEFFab") throw new Error("ignoreBOM preserve failed");

// Invalid UTF-8 replacement when fatal: false
if (dec.decode(new Uint8Array([0x80])) !== "\uFFFD") throw new Error("lone continuation failed");
if (dec.decode(new Uint8Array([0xC0, 0xAF])) !== "\uFFFD\uFFFD") throw new Error("overlong 2-byte failed");
if (dec.decode(new Uint8Array([0xE0, 0x80, 0xAF])) !== "\uFFFD\uFFFD\uFFFD") throw new Error("overlong 3-byte failed");
if (dec.decode(new Uint8Array([0xED, 0xA0, 0x80])) !== "\uFFFD\uFFFD\uFFFD") throw new Error("surrogate bytes failed");
if (dec.decode(new Uint8Array([0xF4, 0x90, 0x80, 0x80])) !== "\uFFFD\uFFFD\uFFFD\uFFFD") throw new Error(">10FFFF failed");
if (dec.decode(new Uint8Array([0x61, 0xE4, 0xB8])) !== "a\uFFFD") throw new Error("truncated failed");

// fatal: true throws TypeError on invalid/truncated UTF-8
const fatalDec = new TextDecoder("utf-8", { fatal: true });
if (fatalDec.fatal !== true) throw new Error("fatal prop wrong");
for (const bad of [
  [0x80],
  [0xC0, 0xAF],
  [0xED, 0xA0, 0x80],
  [0xF4, 0x90, 0x80, 0x80],
  [0xE4, 0xB8],
]) {
  let threw = false;
  try {
    fatalDec.decode(new Uint8Array(bad));
  } catch (e) {
    threw = e instanceof TypeError;
  }
  if (!threw) throw new Error("fatal did not throw TypeError for " + JSON.stringify(bad));
}

// Streaming byte-by-byte across multi-byte sequences and BOM
const streamDec = new TextDecoder();
const bomPlusMulti = new Uint8Array([0xEF, 0xBB, 0xBF, 0xE4, 0xB8, 0xAD, 0xF0, 0x9F, 0x9A, 0x80]);
let streamed = "";
for (let i = 0; i < bomPlusMulti.length; ++i) {
  streamed += streamDec.decode(bomPlusMulti.subarray(i, i + 1), { stream: true });
}
streamed += streamDec.decode();
if (streamed !== "中🚀") throw new Error("streaming decode failed: " + JSON.stringify(streamed));

// Streaming incomplete trailing sequence flushes to U+FFFD on final decode() and resets state
const s1 = streamDec.decode(new Uint8Array([0xE4, 0xB8]), { stream: true });
const s2 = streamDec.decode();
const s3 = streamDec.decode(new Uint8Array([0x61]));
if (s1 !== "" || s2 !== "\uFFFD" || s3 !== "a") {
  throw new Error("stream flush/reset failed: " + JSON.stringify([s1, s2, s3]));
}

// Fatal streaming throws on final flush if truncated
const fatalStream = new TextDecoder("utf-8", { fatal: true });
if (fatalStream.decode(new Uint8Array([0xF0, 0x9F]), { stream: true }) !== "") {
  throw new Error("fatal stream partial should return empty string");
}
let fatalFlushThrew = false;
try {
  fatalStream.decode();
} catch (e) {
  fatalFlushThrew = e instanceof TypeError;
}
if (!fatalFlushThrew) throw new Error("fatal stream flush did not throw TypeError");
// After fatal error, decoder state is reset and usable again
if (fatalStream.decode(new Uint8Array([0x6F, 0x6B])) !== "ok") {
  throw new Error("fatal stream reset after throw failed");
}

mount(() => {
  const t = element("text");
  append(t, text("decoder-ok"));
  return t;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kModule, "text_decoder.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(find_text_output(init) == "decoder-ok");
}

TEST_CASE("Web globals: URLSearchParams parses, mutates, iterates, and serializes") {
  constexpr const char* kModule = R"js(
import { mount } from "cppsh";
import { element, text, append } from "cppsh:rt";

const p1 = new URLSearchParams("?a=1&b=hello+world&a=2&empty");
if (p1.size !== 4) throw new Error("size wrong: " + p1.size);
if (p1.get("a") !== "1") throw new Error("get(a) wrong: " + p1.get("a"));
if (p1.get("b") !== "hello world") throw new Error("get(b) wrong: " + p1.get("b"));
if (p1.get("empty") !== "") throw new Error("get(empty) wrong");
if (p1.get("missing") !== null) throw new Error("get(missing) wrong");
if (JSON.stringify(p1.getAll("a")) !== '["1","2"]') throw new Error("getAll wrong");
if (!p1.has("a") || !p1.has("a", "2") || p1.has("a", "3")) throw new Error("has wrong");

p1.set("a", "10");
if (JSON.stringify(p1.getAll("a")) !== '["10"]') throw new Error("set dedupe wrong");
p1.append("a", "20");
p1.append("a", "30");
p1.delete("a", "20");
if (JSON.stringify(p1.getAll("a")) !== '["10","30"]') throw new Error("delete(name, value) wrong");
p1.delete("empty");
if (p1.has("empty")) throw new Error("delete(name) wrong");

// Encoding + Unicode + sort
const p2 = new URLSearchParams({ z: "1", m: "a b&c=d", u: "中" });
p2.sort();
if (p2.toString() !== "m=a+b%26c%3Dd&u=%E4%B8%AD&z=1") {
  throw new Error("sorted toString wrong: " + p2.toString());
}

// Sequence init & copy constructor
const p3 = new URLSearchParams([["k", "1"], ["k", "2"]]);
const p4 = new URLSearchParams(p3);
p4.append("k", "3");
if (p3.size !== 2 || p4.size !== 3) throw new Error("copy constructor aliased");

// Iterators and forEach
const pairs = [];
for (const [k, v] of p3) pairs.push(k + "=" + v);
if (pairs.join(",") !== "k=1,k=2") throw new Error("Symbol.iterator wrong: " + pairs.join(","));
if ([...p3.keys()].join(",") !== "k,k") throw new Error("keys() wrong");
if ([...p3.values()].join(",") !== "1,2") throw new Error("values() wrong");
if ([...p3.entries()].map(([k, v]) => k + ":" + v).join(",") !== "k:1,k:2") throw new Error("entries() wrong");

const seen = [];
p3.forEach((v, k, self) => {
  if (self !== p3) throw new Error("forEach 3rd arg wrong");
  seen.push(k + "=" + v);
});
if (seen.join(",") !== "k=1,k=2") throw new Error("forEach wrong");

mount(() => {
  const t = element("text");
  append(t, text("usp-ok"));
  return t;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kModule, "url_search_params.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(find_text_output(init) == "usp-ok");
}

TEST_CASE("Web globals: URL parses, resolves, mutates, and syncs searchParams across schemes") {
  constexpr const char* kModule = R"js(
import { mount } from "cppsh";
import { element, text, append } from "cppsh:rt";

// Full HTTPS URL with auth, port, dot-segments, query, hash
const u1 = new URL("HTTPS://user:p%40ss@Example.COM:8443/a/b/../c/./d?x=1&y=2#frag");
if (u1.protocol !== "https:") throw new Error("protocol: " + u1.protocol);
if (u1.username !== "user") throw new Error("username: " + u1.username);
if (u1.password !== "p%40ss") throw new Error("password: " + u1.password);
if (u1.hostname !== "example.com") throw new Error("hostname: " + u1.hostname);
if (u1.port !== "8443") throw new Error("port: " + u1.port);
if (u1.host !== "example.com:8443") throw new Error("host: " + u1.host);
if (u1.origin !== "https://example.com:8443") throw new Error("origin: " + u1.origin);
if (u1.pathname !== "/a/c/d") throw new Error("pathname: " + u1.pathname);
if (u1.search !== "?x=1&y=2") throw new Error("search: " + u1.search);
if (u1.hash !== "#frag") throw new Error("hash: " + u1.hash);
if (u1.href !== "https://user:p%40ss@example.com:8443/a/c/d?x=1&y=2#frag") {
  throw new Error("href: " + u1.href);
}
if (u1.toString() !== u1.href || u1.toJSON() !== u1.href) throw new Error("toString/toJSON mismatch");

// Default port stripping for http, https, ws, wss
if (new URL("http://example.com:80/foo").href !== "http://example.com/foo") throw new Error("http:80 strip failed");
if (new URL("https://example.com:443").href !== "https://example.com/") throw new Error("https:443 strip failed");
if (new URL("ws://localhost:80/rpc").href !== "ws://localhost/rpc") throw new Error("ws:80 strip failed");
if (new URL("wss://localhost:443/rpc").href !== "wss://localhost/rpc") throw new Error("wss:443 strip failed");

// IPv6 + ws/wss
const ws = new URL("wss://[::1]:9443/events?token=abc");
if (ws.protocol !== "wss:" || ws.hostname !== "[::1]" || ws.port !== "9443" || ws.host !== "[::1]:9443") {
  throw new Error("ws ipv6 failed: " + ws.href);
}
if (ws.origin !== "wss://[::1]:9443") throw new Error("ws origin failed: " + ws.origin);

// file: scheme
const f1 = new URL("file:///home/user/my%20doc.md");
if (f1.protocol !== "file:" || f1.hostname !== "" || f1.host !== "" || f1.origin !== "null") {
  throw new Error("file props failed: " + JSON.stringify([f1.protocol, f1.hostname, f1.origin]));
}
if (f1.pathname !== "/home/user/my%20doc.md" || f1.href !== "file:///home/user/my%20doc.md") {
  throw new Error("file href failed: " + f1.href);
}
const f2 = new URL("file://localhost/tmp/test.txt");
if (f2.hostname !== "" || f2.pathname !== "/tmp/test.txt" || f2.href !== "file:///tmp/test.txt") {
  throw new Error("file localhost normalization failed: " + f2.href);
}

// Relative resolution against base URL string and URL object
const base = new URL("https://api.example.com/v1/threads/123?old=1#old");
if (new URL("../v2/chat?stream=1", base).href !== "https://api.example.com/v1/v2/chat?stream=1") {
  throw new Error("rel ../ failed: " + new URL("../v2/chat?stream=1", base).href);
}
if (new URL("/root", base).href !== "https://api.example.com/root") throw new Error("rel /root failed");
if (new URL("?q=hi", base).href !== "https://api.example.com/v1/threads/123?q=hi") throw new Error("rel ?q failed");
if (new URL("#sec", base).href !== "https://api.example.com/v1/threads/123?old=1#sec") throw new Error("rel #sec failed");
if (new URL("//other.host/p", base).href !== "https://other.host/p") throw new Error("rel //host failed");
if (new URL("sub/file.txt", "file:///home/user/dir/index.html").href !== "file:///home/user/dir/sub/file.txt") {
  throw new Error("file rel failed");
}

// Live bidirectional sync between URL and url.searchParams
const live = new URL("https://example.com/api?a=1");
live.searchParams.set("b", "two words");
if (live.search !== "?a=1&b=two+words") throw new Error("params->url sync failed: " + live.search);
if (live.href !== "https://example.com/api?a=1&b=two+words") throw new Error("params->href sync failed");

live.search = "?k=9&k=10";
if (JSON.stringify(live.searchParams.getAll("k")) !== '["9","10"]') {
  throw new Error("url.search->params sync failed");
}
live.searchParams.delete("k");
if (live.search !== "" || live.href !== "https://example.com/api") {
  throw new Error("params delete->empty search failed: " + live.href);
}

// Mutating URL properties
live.protocol = "ws:";
live.hostname = "127.0.0.1";
live.port = "3000";
live.pathname = "/ws/v1";
live.hash = "live";
if (live.href !== "ws://127.0.0.1:3000/ws/v1#live") throw new Error("mutations failed: " + live.href);
live.href = "https://new.example.org/x?p=1";
if (live.hostname !== "new.example.org" || live.searchParams.get("p") !== "1") {
  throw new Error("href setter failed: " + live.href);
}

// URL.canParse & URL.parse & TypeError on invalid URLs
if (!URL.canParse("https://example.com") || URL.canParse("not a url")) {
  throw new Error("URL.canParse failed");
}
if (!URL.canParse("/rel", "https://example.com") || URL.parse("not a url") !== null) {
  throw new Error("URL.parse/canParse failed");
}
const parsed = URL.parse("/ok", "https://example.com");
if (!parsed || parsed.href !== "https://example.com/ok") throw new Error("URL.parse valid failed");

for (const bad of ["not-a-url", "http://", "https://example.com:99999/", "ws://example.com:abc/"]) {
  let threw = false;
  try {
    new URL(bad);
  } catch (e) {
    threw = e instanceof TypeError;
  }
  if (!threw) throw new Error("expected TypeError for invalid URL: " + bad);
}

mount(() => {
  const t = element("text");
  append(t, text("url-ok"));
  return t;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kModule, "url.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(find_text_output(init) == "url-ok");
}

TEST_CASE("Web globals: AbortController and AbortSignal lifecycle, listeners, and static helpers") {
  constexpr const char* kModule = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";

const out = signal("");

// Direct AbortSignal construction must throw TypeError
let ctorThrew = false;
try {
  new AbortSignal();
} catch (e) {
  ctorThrew = e instanceof TypeError;
}
if (!ctorThrew) throw new Error("new AbortSignal() should throw TypeError");

// Basic controller & signal
const ac = new AbortController();
const sig = ac.signal;
if (!(sig instanceof AbortSignal)) throw new Error("signal not instanceof AbortSignal");
if (sig.aborted !== false || sig.reason !== undefined || sig.onabort !== null) {
  throw new Error("initial AbortSignal state wrong");
}
sig.throwIfAborted(); // should not throw

const calls = [];
const listenerA = (ev) => {
  if (!ev || ev.type !== "abort" || ev.target !== sig || ev.currentTarget !== sig) {
    throw new Error("bad abort event object");
  }
  calls.push("A");
};
const listenerRemoved = () => calls.push("REMOVED");
const listenerOnce = () => calls.push("ONCE");

sig.addEventListener("abort", listenerA);
sig.addEventListener("abort", listenerA); // duplicate ignored
sig.addEventListener("abort", listenerRemoved);
sig.addEventListener("abort", listenerOnce, { once: true });
sig.removeEventListener("abort", listenerRemoved);
sig.onabort = () => calls.push("ONABORT");

ac.abort();
if (sig.aborted !== true) throw new Error("aborted should be true");
if (!(sig.reason instanceof DOMException) || sig.reason.name !== "AbortError") {
  throw new Error("default reason should be DOMException(AbortError), got: " + String(sig.reason));
}
if (calls.join(",") !== "ONABORT,A,ONCE" && calls.join(",") !== "A,ONCE,ONABORT") {
  throw new Error("unexpected listener calls: " + calls.join(","));
}

// Second abort is idempotent
const firstReason = sig.reason;
ac.abort("should-be-ignored");
if (sig.reason !== firstReason) throw new Error("second abort overwrote reason");
if (calls.length !== 3) throw new Error("second abort re-fired listeners");

// throwIfAborted throws the exact reason
let caughtReason = null;
try {
  sig.throwIfAborted();
} catch (e) {
  caughtReason = e;
}
if (caughtReason !== firstReason) throw new Error("throwIfAborted threw wrong reason");

// Custom abort reason
const ac2 = new AbortController();
const custom = { code: 499 };
ac2.abort(custom);
if (ac2.signal.aborted !== true || ac2.signal.reason !== custom) {
  throw new Error("custom abort reason failed");
}

// AbortSignal.abort() static factory
const pre1 = AbortSignal.abort();
if (!pre1.aborted || !(pre1.reason instanceof DOMException) || pre1.reason.name !== "AbortError") {
  throw new Error("AbortSignal.abort() default failed");
}
const pre2 = AbortSignal.abort("cancelled");
if (!pre2.aborted || pre2.reason !== "cancelled") {
  throw new Error("AbortSignal.abort(reason) failed");
}

// AbortSignal.timeout(ms)
const timed = AbortSignal.timeout(50);
if (timed.aborted !== false || timed.reason !== undefined) {
  throw new Error("timeout signal should start non-aborted");
}
timed.addEventListener("abort", () => {
  const ok = timed.aborted === true &&
             timed.reason instanceof DOMException &&
             timed.reason.name === "TimeoutError";
  out.set(ok ? "timeout-fired" : "timeout-bad");
});

// Invalid negative timeout throws TypeError
let negThrew = false;
try {
  AbortSignal.timeout(-5);
} catch (e) {
  negThrew = e instanceof TypeError;
}
if (!negThrew) throw new Error("negative timeout should throw TypeError");

out.set("init-ok");

mount(() => {
  const t = element("text");
  insert(t, () => out());
  return t;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kModule, "abort.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(find_text_output(init) == "init-ok");

  // 49 ms: timeout must not have fired yet
  auto t1 = engine.advance_time(49);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK(t1.batch.empty());

  // +1 ms (50 ms total): timeout fires with TimeoutError
  auto t2 = engine.advance_time(1);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(find_text_output(t2) == "timeout-fired");
}

TEST_CASE("Web globals: hot reload and teardown with cycles and pending timers leak nothing") {
  constexpr const char* kCycleModule = R"js(
import { mount, signal } from "cppsh";
import { element, text, append } from "cppsh:rt";

// Create cyclic references across AbortController, AbortSignal, listeners, URL, TextDecoder, microtasks
const ac = new AbortController();
const sig = ac.signal;
sig.addEventListener("abort", () => {
  void ac;
  void sig;
});
sig.onabort = () => {
  void ac;
  void sig;
};

// Pending timeout that will NOT fire before reload/teardown
const pendingTimeout = AbortSignal.timeout(60000);
pendingTimeout.addEventListener("abort", () => {
  void pendingTimeout;
});

const u = new URL("https://example.com/a?x=1");
const sp = u.searchParams;
sp.set("id", crypto.randomUUID());

const enc = new TextEncoder();
const dec = new TextDecoder();
const bytes = enc.encode(u.href);
// Leave decoder in mid-stream partial UTF-8 state before teardown
dec.decode(new Uint8Array([0xF0, 0x9F]), { stream: true });

queueMicrotask(() => {
  void bytes;
});

mount(() => {
  const t = element("text");
  append(t, text(u.hostname));
  return t;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kCycleModule, "reload_stress.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(find_text_output(init) == "example.com");

  for (int i = 0; i < 20; ++i) {
    auto r = engine.reload_module(kCycleModule, "reload_stress.js");
    REQUIRE_MESSAGE(r.js.ok, r.js.error);
    CHECK(find_text_output(r) == "example.com");
  }
}
