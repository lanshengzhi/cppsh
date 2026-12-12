#include "runtime_impl.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <sys/random.h>
#include <unistd.h>

namespace cppsh {

namespace {

// ============================================================================
// crypto.randomUUID & queueMicrotask helpers
// ============================================================================

bool fill_crypto_random(uint8_t* buf, size_t len) noexcept {
  size_t filled = 0;
  while (filled < len) {
    ssize_t n = ::getrandom(buf + filled, len - filled, 0);
    if (n > 0) {
      filled += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    break;
  }
  if (filled == len) return true;

  int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  while (filled < len) {
    ssize_t n = ::read(fd, buf + filled, len - filled);
    if (n > 0) {
      filled += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    ::close(fd);
    return false;
  }
  ::close(fd);
  return true;
}

JSValue js_microtask_fallback_job(JSContext* ctx, int argc, JSValueConst* argv) {
  if (argc < 1) return JS_UNDEFINED;
  JSValue res = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, nullptr);
  if (JS_IsException(res)) return JS_EXCEPTION;
  JS_FreeValue(ctx, res);
  return JS_UNDEFINED;
}

JSValue js_queue_microtask_fallback(JSContext* ctx,
                                    JSValueConst /*this_val*/,
                                    int argc,
                                    JSValueConst* argv) {
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "queueMicrotask expects a callback function");
  }
  if (JS_EnqueueJob(ctx, &js_microtask_fallback_job, 1, argv) < 0) {
    return JS_EXCEPTION;
  }
  return JS_UNDEFINED;
}

JSValue js_crypto_random_uuid(JSContext* ctx,
                              JSValueConst /*this_val*/,
                              int /*argc*/,
                              JSValueConst* /*argv*/) {
  uint8_t bytes[16];
  if (!fill_crypto_random(bytes, sizeof(bytes))) {
    return JS_ThrowInternalError(ctx, "crypto.randomUUID: failed to obtain random bytes");
  }

  bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0Fu) | 0x40u);
  bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3Fu) | 0x80u);

  char out[37];
  std::snprintf(out,
                sizeof(out),
                "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                bytes[0],
                bytes[1],
                bytes[2],
                bytes[3],
                bytes[4],
                bytes[5],
                bytes[6],
                bytes[7],
                bytes[8],
                bytes[9],
                bytes[10],
                bytes[11],
                bytes[12],
                bytes[13],
                bytes[14],
                bytes[15]);
  return JS_NewStringLen(ctx, out, 36);
}

// ============================================================================
// TextEncoder / TextDecoder helpers
// ============================================================================

inline size_t encode_utf8_scalar(uint32_t cp, uint8_t out[4]) noexcept {
  if (cp < 0x80u) {
    out[0] = static_cast<uint8_t>(cp);
    return 1;
  }
  if (cp < 0x800u) {
    out[0] = static_cast<uint8_t>(0xC0u | (cp >> 6));
    out[1] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
    return 2;
  }
  if (cp < 0x10000u) {
    out[0] = static_cast<uint8_t>(0xE0u | (cp >> 12));
    out[1] = static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
    out[2] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
    return 3;
  }
  out[0] = static_cast<uint8_t>(0xF0u | (cp >> 18));
  out[1] = static_cast<uint8_t>(0x80u | ((cp >> 12) & 0x3Fu));
  out[2] = static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
  out[3] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
  return 4;
}

bool is_supported_utf8_label(std::string_view raw) {
  auto is_ascii_ws = [](char c) {
    return c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == ' ';
  };
  while (!raw.empty() && is_ascii_ws(raw.front())) raw.remove_prefix(1);
  while (!raw.empty() && is_ascii_ws(raw.back())) raw.remove_suffix(1);
  std::string lower;
  lower.reserve(raw.size());
  for (unsigned char c : raw) {
    lower.push_back(static_cast<char>(std::tolower(c)));
  }
  return lower == "utf-8" || lower == "utf8" || lower == "unicode-1-1-utf-8";
}

struct TextDecoderState {
  bool fatal = false;
  bool ignore_bom = false;
  bool do_not_flush = false;
  bool bom_seen = false;
  uint32_t code_point = 0;
  uint8_t bytes_seen = 0;
  uint8_t bytes_needed = 0;
  uint8_t lower_boundary = 0x80;
  uint8_t upper_boundary = 0xBF;

  void reset_stream() noexcept {
    code_point = 0;
    bytes_seen = 0;
    bytes_needed = 0;
    lower_boundary = 0x80;
    upper_boundary = 0xBF;
    bom_seen = false;
    do_not_flush = false;
  }
};

void text_decoder_finalizer(JSRuntime* /*rt*/, JSValue val) {
  auto* st = static_cast<TextDecoderState*>(JS_GetOpaque(val, JS_GetClassID(val)));
  delete st;
}

struct BufferViewSlice {
  const uint8_t* data = nullptr;
  size_t length = 0;
  JSValue owner_ab = JS_UNDEFINED;
  bool ok = true;
};

BufferViewSlice extract_buffer_source(JSContext* ctx, JSValueConst input) {
  BufferViewSlice out;
  if (JS_IsUndefined(input)) return out;

  if (JS_IsArrayBuffer(input)) {
    size_t sz = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &sz, input);
    if (!p && sz == 0) {
      JSValue exc = JS_GetException(ctx);
      if (!JS_IsNull(exc) && !JS_IsUndefined(exc)) {
        JS_Throw(ctx, exc);
        out.ok = false;
        return out;
      }
      JS_FreeValue(ctx, exc);
    }
    out.data = p;
    out.length = sz;
    return out;
  }

  if (JS_GetTypedArrayType(input) >= 0) {
    size_t byte_offset = 0;
    size_t byte_length = 0;
    size_t bpe = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, input, &byte_offset, &byte_length, &bpe);
    if (JS_IsException(ab)) {
      out.ok = false;
      return out;
    }
    size_t ab_size = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &ab_size, ab);
    if ((!p && byte_length > 0) || byte_offset + byte_length > ab_size) {
      JS_FreeValue(ctx, ab);
      JS_ThrowTypeError(ctx, "TextDecoder: detached or invalid ArrayBufferView");
      out.ok = false;
      return out;
    }
    out.owner_ab = ab;
    out.data = p ? (p + byte_offset) : nullptr;
    out.length = byte_length;
    return out;
  }

  if (JS_IsDataView(input)) {
    JSValue ab = JS_GetPropertyStr(ctx, input, "buffer");
    if (JS_IsException(ab)) {
      out.ok = false;
      return out;
    }
    JSValue off_v = JS_GetPropertyStr(ctx, input, "byteOffset");
    JSValue len_v = JS_GetPropertyStr(ctx, input, "byteLength");
    int64_t offset = 0;
    int64_t byte_length = 0;
    bool err = JS_IsException(off_v) || JS_IsException(len_v) ||
               JS_ToInt64(ctx, &offset, off_v) < 0 ||
               JS_ToInt64(ctx, &byte_length, len_v) < 0;
    JS_FreeValue(ctx, off_v);
    JS_FreeValue(ctx, len_v);
    if (err || offset < 0 || byte_length < 0) {
      JS_FreeValue(ctx, ab);
      out.ok = false;
      return out;
    }
    size_t ab_size = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &ab_size, ab);
    if ((!p && byte_length > 0) ||
        static_cast<size_t>(offset) + static_cast<size_t>(byte_length) > ab_size) {
      JS_FreeValue(ctx, ab);
      JS_ThrowTypeError(ctx, "TextDecoder: detached or invalid DataView");
      out.ok = false;
      return out;
    }
    out.owner_ab = ab;
    out.data = p ? (p + static_cast<size_t>(offset)) : nullptr;
    out.length = static_cast<size_t>(byte_length);
    return out;
  }

  JS_ThrowTypeError(ctx, "TextDecoder.decode expects an ArrayBuffer or ArrayBufferView");
  out.ok = false;
  return out;
}

// ============================================================================
// URL & URLSearchParams core data & parser
// ============================================================================

using QueryParamList = std::vector<std::pair<std::string, std::string>>;

inline int hex_digit(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

std::string form_url_decode(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size(); ++i) {
    char c = input[i];
    if (c == '+') {
      out.push_back(' ');
    } else if (c == '%' && i + 2 < input.size()) {
      int hi = hex_digit(input[i + 1]);
      int lo = hex_digit(input[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
      out.push_back('%');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string form_url_encode(std::string_view input) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(input.size());
  for (unsigned char c : input) {
    if (c == ' ') {
      out.push_back('+');
    } else if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               c == '*' || c == '-' || c == '.' || c == '_') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0Fu]);
    }
  }
  return out;
}

QueryParamList parse_query_params(std::string_view query) {
  if (!query.empty() && query.front() == '?') query.remove_prefix(1);
  QueryParamList out;
  size_t pos = 0;
  while (pos < query.size()) {
    size_t amp = query.find('&', pos);
    std::string_view part =
        (amp == std::string_view::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
    if (!part.empty()) {
      size_t eq = part.find('=');
      if (eq == std::string_view::npos) {
        out.emplace_back(form_url_decode(part), std::string{});
      } else {
        out.emplace_back(form_url_decode(part.substr(0, eq)),
                         form_url_decode(part.substr(eq + 1)));
      }
    }
    if (amp == std::string_view::npos) break;
    pos = amp + 1;
  }
  return out;
}

std::string serialize_query_params(const QueryParamList& list) {
  std::string out;
  for (size_t i = 0; i < list.size(); ++i) {
    if (i > 0) out.push_back('&');
    out += form_url_encode(list[i].first);
    out.push_back('=');
    out += form_url_encode(list[i].second);
  }
  return out;
}

bool is_special_scheme(std::string_view scheme) noexcept {
  return scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss" ||
         scheme == "ftp" || scheme == "file";
}

std::optional<uint16_t> default_port_for_scheme(std::string_view scheme) noexcept {
  if (scheme == "http" || scheme == "ws") return 80;
  if (scheme == "https" || scheme == "wss") return 443;
  if (scheme == "ftp") return 21;
  return std::nullopt;
}

bool is_valid_scheme(std::string_view s) noexcept {
  if (s.empty() || !std::isalpha(static_cast<unsigned char>(s[0]))) return false;
  for (size_t i = 1; i < s.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!std::isalnum(c) && c != '+' && c != '-' && c != '.') return false;
  }
  return true;
}

std::string to_ascii_lower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool parse_port_str(std::string_view s, uint16_t& out) noexcept {
  if (s.empty()) return false;
  uint32_t val = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
    val = val * 10u + static_cast<uint32_t>(c - '0');
    if (val > 65535u) return false;
  }
  out = static_cast<uint16_t>(val);
  return true;
}

bool is_valid_host(std::string_view host) noexcept {
  if (host.empty()) return false;
  if (host.front() == '[') {
    if (host.size() < 3 || host.back() != ']') return false;
    for (size_t i = 1; i + 1 < host.size(); ++i) {
      unsigned char c = static_cast<unsigned char>(host[i]);
      if (!std::isxdigit(c) && c != ':' && c != '.') return false;
    }
    return true;
  }
  for (unsigned char c : host) {
    if (c <= 0x20 || c == '#' || c == '/' || c == ':' || c == '<' || c == '>' || c == '?' ||
        c == '@' || c == '[' || c == '\\' || c == ']' || c == '^' || c == '|') {
      return false;
    }
  }
  return true;
}

std::string normalize_path(std::string_view raw) {
  bool trailing_slash = false;
  std::vector<std::string_view> segs;

  size_t pos = 0;
  if (!raw.empty() && raw.front() == '/') pos = 1;
  while (pos <= raw.size()) {
    size_t slash = raw.find('/', pos);
    bool is_last = (slash == std::string_view::npos);
    std::string_view seg = is_last ? raw.substr(pos) : raw.substr(pos, slash - pos);

    auto is_dot = [](std::string_view x) {
      return x == "." || x == "%2e" || x == "%2E";
    };
    auto is_dotdot = [](std::string_view x) {
      if (x == "..") return true;
      if (x.size() == 4) {
        return (x[0] == '.' && (x.substr(1) == "%2e" || x.substr(1) == "%2E")) ||
               ((x.substr(0, 3) == "%2e" || x.substr(0, 3) == "%2E") && x[3] == '.');
      }
      if (x.size() == 6) {
        std::string_view a = x.substr(0, 3);
        std::string_view b = x.substr(3, 3);
        return (a == "%2e" || a == "%2E") && (b == "%2e" || b == "%2E");
      }
      return false;
    };

    if (is_dot(seg)) {
      if (is_last) trailing_slash = true;
    } else if (is_dotdot(seg)) {
      if (!segs.empty()) segs.pop_back();
      if (is_last) trailing_slash = true;
    } else if (!seg.empty()) {
      segs.push_back(seg);
      trailing_slash = false;
    } else {
      if (is_last) {
        trailing_slash = true;
      } else {
        segs.push_back(seg);
      }
    }

    if (is_last) break;
    pos = slash + 1;
  }

  std::string out = "/";
  for (size_t i = 0; i < segs.size(); ++i) {
    if (i > 0) out.push_back('/');
    out.append(segs[i].data(), segs[i].size());
  }
  if (trailing_slash && out.size() > 1 && out.back() != '/') {
    out.push_back('/');
  }
  return out;
}

std::string percent_encode_userinfo(std::string_view s) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    bool encode = (c <= 0x20 || c >= 0x7F || c == '"' || c == '#' || c == '<' || c == '>' ||
                   c == '?' || c == '`' || c == '{' || c == '}' || c == '/' || c == ':' ||
                   c == ';' || c == '=' || c == '@' || c == '[' || c == '\\' || c == ']' ||
                   c == '^' || c == '|');
    if (encode) {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0Fu]);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

struct UrlData {
  std::string scheme;
  std::string username;
  std::string password;
  std::string host;
  std::optional<uint16_t> port;
  bool has_authority = false;
  std::string pathname = "/";
  std::optional<std::string> query;
  std::optional<std::string> fragment;
  QueryParamList params;

  void sync_query_from_params() {
    if (params.empty()) {
      query.reset();
    } else {
      query = serialize_query_params(params);
    }
  }

  void sync_params_from_query() {
    if (!query.has_value() || query->empty()) {
      params.clear();
    } else {
      params = parse_query_params(*query);
    }
  }

  std::string host_with_port() const {
    if (!port.has_value()) return host;
    return host + ":" + std::to_string(*port);
  }

  std::string origin() const {
    if (scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss" ||
        scheme == "ftp") {
      return scheme + "://" + host_with_port();
    }
    return "null";
  }

  std::string href() const {
    std::string out = scheme;
    out.push_back(':');
    if (has_authority || is_special_scheme(scheme)) {
      out += "//";
      if (!username.empty() || !password.empty()) {
        out += username;
        if (!password.empty()) {
          out.push_back(':');
          out += password;
        }
        out.push_back('@');
      }
      out += host_with_port();
    }
    out += pathname;
    if (query.has_value()) {
      out.push_back('?');
      out += *query;
    }
    if (fragment.has_value()) {
      out.push_back('#');
      out += *fragment;
    }
    return out;
  }
};

std::string preprocess_url_input(std::string_view raw) {
  while (!raw.empty() && static_cast<unsigned char>(raw.front()) <= 0x20) raw.remove_prefix(1);
  while (!raw.empty() && static_cast<unsigned char>(raw.back()) <= 0x20) raw.remove_suffix(1);
  std::string cleaned;
  cleaned.reserve(raw.size());
  for (char c : raw) {
    if (c == '\t' || c == '\r' || c == '\n') continue;
    cleaned.push_back(c);
  }
  return cleaned;
}

bool parse_authority(std::string_view auth,
                     std::string_view scheme,
                     std::string& username,
                     std::string& password,
                     std::string& host,
                     std::optional<uint16_t>& port) {
  username.clear();
  password.clear();
  host.clear();
  port.reset();

  std::string_view hostport = auth;
  size_t at = auth.rfind('@');
  if (at != std::string_view::npos) {
    std::string_view userinfo = auth.substr(0, at);
    hostport = auth.substr(at + 1);
    size_t colon = userinfo.find(':');
    if (colon == std::string_view::npos) {
      username = std::string(userinfo);
    } else {
      username = std::string(userinfo.substr(0, colon));
      password = std::string(userinfo.substr(colon + 1));
    }
  }

  std::string_view h;
  std::string_view p;
  if (!hostport.empty() && hostport.front() == '[') {
    size_t close = hostport.find(']');
    if (close == std::string_view::npos) return false;
    h = hostport.substr(0, close + 1);
    std::string_view rest = hostport.substr(close + 1);
    if (!rest.empty()) {
      if (rest.front() != ':') return false;
      p = rest.substr(1);
    }
  } else {
    size_t colon = hostport.find(':');
    if (colon == std::string_view::npos) {
      h = hostport;
    } else {
      h = hostport.substr(0, colon);
      p = hostport.substr(colon + 1);
    }
  }

  if (scheme == "file") {
    if (!p.empty()) return false;
    std::string lh = to_ascii_lower(h);
    if (lh == "localhost") {
      host.clear();
    } else if (!lh.empty()) {
      if (!is_valid_host(lh)) return false;
      host = std::move(lh);
    }
    return true;
  }

  std::string lh = to_ascii_lower(h);
  if (!is_valid_host(lh)) return false;
  host = std::move(lh);

  if (!p.empty()) {
    uint16_t pv = 0;
    if (!parse_port_str(p, pv)) return false;
    auto def = default_port_for_scheme(scheme);
    if (!def.has_value() || *def != pv) {
      port = pv;
    }
  }
  return true;
}

bool parse_url(std::string_view raw_input, const UrlData* base, UrlData& out) {
  std::string cleaned = preprocess_url_input(raw_input);
  std::string_view s = cleaned;

  // Check for explicit scheme
  std::string explicit_scheme;
  size_t after_scheme = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == ':') {
      if (i > 0 && is_valid_scheme(s.substr(0, i))) {
        explicit_scheme = to_ascii_lower(s.substr(0, i));
        after_scheme = i + 1;
      }
      break;
    }
    if (c == '/' || c == '?' || c == '#') break;
  }

  auto split_path_query_frag = [](std::string_view rest,
                                  std::string_view& path_part,
                                  std::optional<std::string>& q,
                                  std::optional<std::string>& f) {
    q.reset();
    f.reset();
    size_t hash = rest.find('#');
    if (hash != std::string_view::npos) {
      f = std::string(rest.substr(hash + 1));
      rest = rest.substr(0, hash);
    }
    size_t qmark = rest.find('?');
    if (qmark != std::string_view::npos) {
      q = std::string(rest.substr(qmark + 1));
      rest = rest.substr(0, qmark);
    }
    path_part = rest;
  };

  if (!explicit_scheme.empty()) {
    UrlData parsed;
    parsed.scheme = explicit_scheme;
    std::string_view rest = s.substr(after_scheme);

    if (parsed.scheme == "file") {
      parsed.has_authority = true;
      if (rest.starts_with("//")) {
        rest.remove_prefix(2);
        size_t delim = rest.find_first_of("/?#");
        std::string_view auth = (delim == std::string_view::npos) ? rest : rest.substr(0, delim);
        rest = (delim == std::string_view::npos) ? std::string_view{} : rest.substr(delim);
        if (!auth.empty()) {
          if (!parse_authority(auth, "file", parsed.username, parsed.password, parsed.host, parsed.port)) {
            return false;
          }
        }
      }
      std::string_view path_part;
      split_path_query_frag(rest, path_part, parsed.query, parsed.fragment);
      parsed.pathname = path_part.empty() ? "/" : normalize_path(path_part);
      parsed.sync_params_from_query();
      out = std::move(parsed);
      return true;
    }

    if (is_special_scheme(parsed.scheme)) {
      if (!rest.starts_with("//")) return false;
      rest.remove_prefix(2);
      parsed.has_authority = true;
      size_t delim = rest.find_first_of("/?#");
      std::string_view auth = (delim == std::string_view::npos) ? rest : rest.substr(0, delim);
      rest = (delim == std::string_view::npos) ? std::string_view{} : rest.substr(delim);
      if (!parse_authority(
              auth, parsed.scheme, parsed.username, parsed.password, parsed.host, parsed.port)) {
        return false;
      }
      std::string_view path_part;
      split_path_query_frag(rest, path_part, parsed.query, parsed.fragment);
      parsed.pathname = path_part.empty() ? "/" : normalize_path(path_part);
      parsed.sync_params_from_query();
      out = std::move(parsed);
      return true;
    }

    // Generic non-special scheme
    if (rest.starts_with("//")) {
      rest.remove_prefix(2);
      parsed.has_authority = true;
      size_t delim = rest.find_first_of("/?#");
      std::string_view auth = (delim == std::string_view::npos) ? rest : rest.substr(0, delim);
      rest = (delim == std::string_view::npos) ? std::string_view{} : rest.substr(delim);
      if (!auth.empty()) {
        if (!parse_authority(
                auth, parsed.scheme, parsed.username, parsed.password, parsed.host, parsed.port)) {
          return false;
        }
      }
      std::string_view path_part;
      split_path_query_frag(rest, path_part, parsed.query, parsed.fragment);
      parsed.pathname = path_part.empty() ? "" : normalize_path(path_part);
    } else {
      std::string_view path_part;
      split_path_query_frag(rest, path_part, parsed.query, parsed.fragment);
      parsed.pathname = std::string(path_part);
    }
    parsed.sync_params_from_query();
    out = std::move(parsed);
    return true;
  }

  // Relative URL requires a valid base
  if (!base) return false;
  UrlData parsed = *base;
  parsed.fragment.reset();

  if (s.empty()) {
    out = std::move(parsed);
    return true;
  }
  if (s.front() == '#') {
    parsed.fragment = std::string(s.substr(1));
    out = std::move(parsed);
    return true;
  }
  if (s.front() == '?') {
    std::string_view path_part;
    split_path_query_frag(s, path_part, parsed.query, parsed.fragment);
    parsed.sync_params_from_query();
    out = std::move(parsed);
    return true;
  }
  if (s.starts_with("//")) {
    std::string_view rest = s.substr(2);
    parsed.has_authority = true;
    size_t delim = rest.find_first_of("/?#");
    std::string_view auth = (delim == std::string_view::npos) ? rest : rest.substr(0, delim);
    rest = (delim == std::string_view::npos) ? std::string_view{} : rest.substr(delim);
    if (!parse_authority(
            auth, parsed.scheme, parsed.username, parsed.password, parsed.host, parsed.port)) {
      return false;
    }
    std::string_view path_part;
    split_path_query_frag(rest, path_part, parsed.query, parsed.fragment);
    parsed.pathname = path_part.empty() ? "/" : normalize_path(path_part);
    parsed.sync_params_from_query();
    out = std::move(parsed);
    return true;
  }

  std::string_view path_part;
  split_path_query_frag(s, path_part, parsed.query, parsed.fragment);
  if (!path_part.empty() && path_part.front() == '/') {
    parsed.pathname = normalize_path(path_part);
  } else {
    // Merge with base directory
    size_t last_slash = base->pathname.rfind('/');
    std::string merged =
        (last_slash == std::string::npos) ? "/" : base->pathname.substr(0, last_slash + 1);
    merged.append(path_part.data(), path_part.size());
    parsed.pathname = normalize_path(merged);
  }
  parsed.sync_params_from_query();
  out = std::move(parsed);
  return true;
}

struct UrlSearchParamsState {
  std::shared_ptr<UrlData> url_owner;
  QueryParamList standalone;

  QueryParamList& entries() noexcept { return url_owner ? url_owner->params : standalone; }
  const QueryParamList& entries() const noexcept { return url_owner ? url_owner->params : standalone; }
  void notify_mutated() {
    if (url_owner) url_owner->sync_query_from_params();
  }
};

struct UrlState {
  std::shared_ptr<UrlData> data;
  JSValue cached_search_params = JS_UNDEFINED;
};

void url_search_params_finalizer(JSRuntime* /*rt*/, JSValue val) {
  auto* st = static_cast<UrlSearchParamsState*>(JS_GetOpaque(val, JS_GetClassID(val)));
  delete st;
}

void url_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
  auto* st = static_cast<UrlState*>(JS_GetOpaque(val, JS_GetClassID(val)));
  if (st && !JS_IsUndefined(st->cached_search_params)) {
    JS_MarkValue(rt, st->cached_search_params, mark_func);
  }
}

void url_finalizer(JSRuntime* rt, JSValue val) {
  auto* st = static_cast<UrlState*>(JS_GetOpaque(val, JS_GetClassID(val)));
  if (st) {
    JS_FreeValueRT(rt, st->cached_search_params);
    delete st;
  }
}

JSValue array_to_iterator(JSContext* ctx, JSValue arr) {
  if (JS_IsException(arr)) return arr;
  JSAtom values_atom = JS_NewAtom(ctx, "values");
  JSValue iter = JS_Invoke(ctx, arr, values_atom, 0, nullptr);
  JS_FreeAtom(ctx, values_atom);
  JS_FreeValue(ctx, arr);
  return iter;
}

// ============================================================================
// AbortController & AbortSignal state & GC hooks
// ============================================================================

struct AbortListener {
  JSValue fn = JS_UNDEFINED;
  bool once = false;
};

struct NativeAbortCallback {
  uint64_t id = 0;
  std::function<void()> cb;
};

struct AbortSignalState {
  bool aborted = false;
  JSValue reason = JS_UNDEFINED;
  JSValue onabort = JS_NULL;
  std::vector<AbortListener> listeners;
  uint64_t next_native_cb_id = 1;
  std::vector<NativeAbortCallback> native_callbacks;
};

struct AbortControllerState {
  JSValue signal = JS_UNDEFINED;
};

void abort_signal_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
  auto* st = static_cast<AbortSignalState*>(JS_GetOpaque(val, JS_GetClassID(val)));
  if (!st) return;
  if (!JS_IsUndefined(st->reason)) JS_MarkValue(rt, st->reason, mark_func);
  if (!JS_IsUndefined(st->onabort) && !JS_IsNull(st->onabort)) {
    JS_MarkValue(rt, st->onabort, mark_func);
  }
  for (const auto& l : st->listeners) {
    if (!JS_IsUndefined(l.fn)) JS_MarkValue(rt, l.fn, mark_func);
  }
}

void abort_signal_finalizer(JSRuntime* rt, JSValue val) {
  auto* st = static_cast<AbortSignalState*>(JS_GetOpaque(val, JS_GetClassID(val)));
  if (!st) return;
  JS_FreeValueRT(rt, st->reason);
  JS_FreeValueRT(rt, st->onabort);
  for (auto& l : st->listeners) {
    JS_FreeValueRT(rt, l.fn);
  }
  delete st;
}

void abort_controller_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
  auto* st = static_cast<AbortControllerState*>(JS_GetOpaque(val, JS_GetClassID(val)));
  if (st && !JS_IsUndefined(st->signal)) {
    JS_MarkValue(rt, st->signal, mark_func);
  }
}

void abort_controller_finalizer(JSRuntime* rt, JSValue val) {
  auto* st = static_cast<AbortControllerState*>(JS_GetOpaque(val, JS_GetClassID(val)));
  if (!st) return;
  JS_FreeValueRT(rt, st->signal);
  delete st;
}

JSValue make_dom_exception(JSContext* ctx, const char* message, const char* name) {
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue ctor = JS_GetPropertyStr(ctx, global, "DOMException");
  JS_FreeValue(ctx, global);
  if (JS_IsConstructor(ctx, ctor)) {
    JSValue args[2] = {JS_NewString(ctx, message), JS_NewString(ctx, name)};
    JSValue exc = JS_CallConstructor(ctx, ctor, 2, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, ctor);
    return exc;
  }
  JS_FreeValue(ctx, ctor);

  JSValue err = JS_NewError(ctx);
  JS_SetPropertyStr(ctx, err, "name", JS_NewString(ctx, name));
  JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, message));
  return err;
}

JSValue js_noop_event_method(JSContext* /*ctx*/,
                             JSValueConst /*this_val*/,
                             int /*argc*/,
                             JSValueConst* /*argv*/) {
  return JS_UNDEFINED;
}

}  // namespace

struct JsRuntime::Impl::WebGlobalsState {
  JSClassID text_encoder_class_id = 0;
  JSClassID text_decoder_class_id = 0;
  JSClassID url_search_params_class_id = 0;
  JSClassID url_class_id = 0;
  JSClassID abort_controller_class_id = 0;
  JSClassID abort_signal_class_id = 0;

  static WebGlobalsState* from(JSContext* ctx) noexcept {
    auto* self = JsRuntime::Impl::from_ctx(ctx);
    return self ? self->web_globals.get() : nullptr;
  }

  // ---- TextEncoder ----
  static JSValue js_text_encoder_ctor(JSContext* ctx,
                                      JSValueConst new_target,
                                      int /*argc*/,
                                      JSValueConst* /*argv*/) {
    if (JS_IsUndefined(new_target)) {
      return JS_ThrowTypeError(ctx, "TextEncoder constructor requires 'new'");
    }
    auto* wg = from(ctx);
    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) return proto;
    if (!JS_IsObject(proto)) {
      JS_FreeValue(ctx, proto);
      proto = JS_GetClassProto(ctx, wg->text_encoder_class_id);
    }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, wg->text_encoder_class_id);
    JS_FreeValue(ctx, proto);
    return obj;
  }

  static JSValue js_text_encoder_encoding(JSContext* ctx, JSValueConst this_val) {
    auto* wg = from(ctx);
    if (JS_GetClassID(this_val) != wg->text_encoder_class_id) {
      return JS_ThrowTypeError(ctx, "Illegal invocation");
    }
    return JS_NewStringLen(ctx, "utf-8", 5);
  }

  static JSValue js_text_encoder_encode(JSContext* ctx,
                                        JSValueConst this_val,
                                        int argc,
                                        JSValueConst* argv) {
    auto* wg = from(ctx);
    if (JS_GetClassID(this_val) != wg->text_encoder_class_id) {
      return JS_ThrowTypeError(ctx, "Illegal invocation");
    }
    if (argc == 0 || JS_IsUndefined(argv[0])) {
      return JS_NewUint8ArrayCopy(ctx, nullptr, 0);
    }
    size_t u16_len = 0;
    const uint16_t* u16 = JS_ToCStringLenUTF16(ctx, &u16_len, argv[0]);
    if (!u16) return JS_EXCEPTION;

    std::vector<uint8_t> out;
    out.reserve(u16_len);
    for (size_t i = 0; i < u16_len; ++i) {
      uint32_t cp = u16[i];
      if (cp >= 0xD800u && cp <= 0xDBFFu) {
        if (i + 1 < u16_len && u16[i + 1] >= 0xDC00u && u16[i + 1] <= 0xDFFFu) {
          cp = 0x10000u + ((cp - 0xD800u) << 10) + (static_cast<uint32_t>(u16[i + 1]) - 0xDC00u);
          ++i;
        } else {
          cp = 0xFFFDu;
        }
      } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
        cp = 0xFFFDu;
      }
      uint8_t tmp[4];
      size_t n = encode_utf8_scalar(cp, tmp);
      out.insert(out.end(), tmp, tmp + n);
    }
    JS_FreeCStringUTF16(ctx, u16);
    return JS_NewUint8ArrayCopy(ctx, out.data(), out.size());
  }

  static JSValue js_text_encoder_encode_into(JSContext* ctx,
                                             JSValueConst this_val,
                                             int argc,
                                             JSValueConst* argv) {
    auto* wg = from(ctx);
    if (JS_GetClassID(this_val) != wg->text_encoder_class_id) {
      return JS_ThrowTypeError(ctx, "Illegal invocation");
    }
    if (argc < 2 || JS_GetTypedArrayType(argv[1]) != JS_TYPED_ARRAY_UINT8) {
      return JS_ThrowTypeError(ctx, "TextEncoder.encodeInto expects a Uint8Array destination");
    }
    size_t dest_len = 0;
    uint8_t* dest = JS_GetUint8Array(ctx, &dest_len, argv[1]);
    if (!dest && dest_len > 0) {
      return JS_EXCEPTION;
    }

    size_t read = 0;
    size_t written = 0;
    if (!JS_IsUndefined(argv[0])) {
      size_t u16_len = 0;
      const uint16_t* u16 = JS_ToCStringLenUTF16(ctx, &u16_len, argv[0]);
      if (!u16) return JS_EXCEPTION;

      for (size_t i = 0; i < u16_len;) {
        uint32_t cp = u16[i];
        size_t u16_step = 1;
        if (cp >= 0xD800u && cp <= 0xDBFFu) {
          if (i + 1 < u16_len && u16[i + 1] >= 0xDC00u && u16[i + 1] <= 0xDFFFu) {
            cp = 0x10000u + ((cp - 0xD800u) << 10) + (static_cast<uint32_t>(u16[i + 1]) - 0xDC00u);
            u16_step = 2;
          } else {
            cp = 0xFFFDu;
          }
        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
          cp = 0xFFFDu;
        }

        uint8_t tmp[4];
        size_t n = encode_utf8_scalar(cp, tmp);
        if (written + n > dest_len) break;
        std::memcpy(dest + written, tmp, n);
        written += n;
        read += u16_step;
        i += u16_step;
      }
      JS_FreeCStringUTF16(ctx, u16);
    }

    JSValue res = JS_NewObject(ctx);
    JS_DefinePropertyValueStr(
        ctx, res, "read", JS_NewInt64(ctx, static_cast<int64_t>(read)), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        ctx, res, "written", JS_NewInt64(ctx, static_cast<int64_t>(written)), JS_PROP_C_W_E);
    return res;
  }

  // ---- TextDecoder ----
  static TextDecoderState* get_decoder_state(JSContext* ctx, JSValueConst this_val) {
    auto* wg = from(ctx);
    return static_cast<TextDecoderState*>(
        JS_GetOpaque2(ctx, this_val, wg->text_decoder_class_id));
  }

  static JSValue js_text_decoder_ctor(JSContext* ctx,
                                      JSValueConst new_target,
                                      int argc,
                                      JSValueConst* argv) {
    if (JS_IsUndefined(new_target)) {
      return JS_ThrowTypeError(ctx, "TextDecoder constructor requires 'new'");
    }
    auto* wg = from(ctx);

    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
      std::string label = js_to_std_string(ctx, argv[0]);
      if (!is_supported_utf8_label(label)) {
        return JS_ThrowRangeError(ctx, "TextDecoder: unsupported encoding '%s'", label.c_str());
      }
    }

    bool fatal = false;
    bool ignore_bom = false;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
      if (!JS_IsObject(argv[1])) {
        return JS_ThrowTypeError(ctx, "TextDecoder options must be an object");
      }
      JSValue fv = JS_GetPropertyStr(ctx, argv[1], "fatal");
      if (JS_IsException(fv)) return JS_EXCEPTION;
      fatal = JS_ToBool(ctx, fv) > 0;
      JS_FreeValue(ctx, fv);

      JSValue bv = JS_GetPropertyStr(ctx, argv[1], "ignoreBOM");
      if (JS_IsException(bv)) return JS_EXCEPTION;
      ignore_bom = JS_ToBool(ctx, bv) > 0;
      JS_FreeValue(ctx, bv);
    }

    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) return proto;
    if (!JS_IsObject(proto)) {
      JS_FreeValue(ctx, proto);
      proto = JS_GetClassProto(ctx, wg->text_decoder_class_id);
    }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, wg->text_decoder_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;

    auto* st = new TextDecoderState();
    st->fatal = fatal;
    st->ignore_bom = ignore_bom;
    JS_SetOpaque(obj, st);
    return obj;
  }

  static JSValue js_text_decoder_encoding(JSContext* ctx, JSValueConst this_val) {
    if (!get_decoder_state(ctx, this_val)) return JS_EXCEPTION;
    return JS_NewStringLen(ctx, "utf-8", 5);
  }

  static JSValue js_text_decoder_fatal(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_decoder_state(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_NewBool(ctx, st->fatal ? 1 : 0);
  }

  static JSValue js_text_decoder_ignore_bom(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_decoder_state(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_NewBool(ctx, st->ignore_bom ? 1 : 0);
  }

  static JSValue js_text_decoder_decode(JSContext* ctx,
                                        JSValueConst this_val,
                                        int argc,
                                        JSValueConst* argv) {
    auto* st = get_decoder_state(ctx, this_val);
    if (!st) return JS_EXCEPTION;

    if (!st->do_not_flush) {
      st->reset_stream();
    }

    bool stream = false;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
      if (!JS_IsObject(argv[1])) {
        return JS_ThrowTypeError(ctx, "TextDecoder.decode options must be an object");
      }
      JSValue sv = JS_GetPropertyStr(ctx, argv[1], "stream");
      if (JS_IsException(sv)) return JS_EXCEPTION;
      stream = JS_ToBool(ctx, sv) > 0;
      JS_FreeValue(ctx, sv);
    }
    st->do_not_flush = stream;

    BufferViewSlice view;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
      view = extract_buffer_source(ctx, argv[0]);
      if (!view.ok) return JS_EXCEPTION;
    }

    std::vector<uint16_t> out;
    out.reserve(view.length);

    auto emit_cp = [&](uint32_t cp) {
      if (!st->ignore_bom && !st->bom_seen) {
        st->bom_seen = true;
        if (cp == 0xFEFFu) return;
      }
      st->bom_seen = true;
      if (cp <= 0xFFFFu) {
        out.push_back(static_cast<uint16_t>(cp));
      } else {
        uint32_t v = cp - 0x10000u;
        out.push_back(static_cast<uint16_t>(0xD800u + (v >> 10)));
        out.push_back(static_cast<uint16_t>(0xDC00u + (v & 0x3FFu)));
      }
    };

    for (size_t i = 0; i < view.length; ++i) {
      uint8_t b = view.data[i];
      if (st->bytes_needed == 0) {
        if (b <= 0x7Fu) {
          emit_cp(b);
        } else if (b >= 0xC2u && b <= 0xDFu) {
          st->bytes_needed = 1;
          st->code_point = b & 0x1Fu;
        } else if (b >= 0xE0u && b <= 0xEFu) {
          if (b == 0xE0u) st->lower_boundary = 0xA0u;
          if (b == 0xEDu) st->upper_boundary = 0x9Fu;
          st->bytes_needed = 2;
          st->code_point = b & 0x0Fu;
        } else if (b >= 0xF0u && b <= 0xF4u) {
          if (b == 0xF0u) st->lower_boundary = 0x90u;
          if (b == 0xF4u) st->upper_boundary = 0x8Fu;
          st->bytes_needed = 3;
          st->code_point = b & 0x07u;
        } else {
          if (st->fatal) {
            st->reset_stream();
            JS_FreeValue(ctx, view.owner_ab);
            return JS_ThrowTypeError(ctx, "TextDecoder: invalid UTF-8 byte sequence");
          }
          emit_cp(0xFFFDu);
        }
      } else {
        if (b < st->lower_boundary || b > st->upper_boundary) {
          st->code_point = 0;
          st->bytes_needed = 0;
          st->bytes_seen = 0;
          st->lower_boundary = 0x80u;
          st->upper_boundary = 0xBFu;
          --i;
          if (st->fatal) {
            st->reset_stream();
            JS_FreeValue(ctx, view.owner_ab);
            return JS_ThrowTypeError(ctx, "TextDecoder: invalid UTF-8 byte sequence");
          }
          emit_cp(0xFFFDu);
        } else {
          st->lower_boundary = 0x80u;
          st->upper_boundary = 0xBFu;
          st->code_point = (st->code_point << 6) | (b & 0x3Fu);
          ++st->bytes_seen;
          if (st->bytes_seen == st->bytes_needed) {
            uint32_t cp = st->code_point;
            st->code_point = 0;
            st->bytes_needed = 0;
            st->bytes_seen = 0;
            emit_cp(cp);
          }
        }
      }
    }

    JS_FreeValue(ctx, view.owner_ab);

    if (!stream) {
      if (st->bytes_needed != 0) {
        st->reset_stream();
        if (st->fatal) {
          return JS_ThrowTypeError(ctx, "TextDecoder: incomplete UTF-8 byte sequence");
        }
        emit_cp(0xFFFDu);
      }
      st->reset_stream();
    }

    return JS_NewStringUTF16(ctx, out.data(), out.size());
  }

  // ---- URLSearchParams ----
  static UrlSearchParamsState* get_usp(JSContext* ctx, JSValueConst this_val) {
    auto* wg = from(ctx);
    return static_cast<UrlSearchParamsState*>(
        JS_GetOpaque2(ctx, this_val, wg->url_search_params_class_id));
  }

  static JSValue create_bound_usp(JSContext* ctx, std::shared_ptr<UrlData> owner) {
    auto* wg = from(ctx);
    JSValue proto = JS_GetClassProto(ctx, wg->url_search_params_class_id);
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, wg->url_search_params_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;
    auto* st = new UrlSearchParamsState();
    st->url_owner = std::move(owner);
    JS_SetOpaque(obj, st);
    return obj;
  }

  static JSValue js_usp_ctor(JSContext* ctx,
                             JSValueConst new_target,
                             int argc,
                             JSValueConst* argv) {
    if (JS_IsUndefined(new_target)) {
      return JS_ThrowTypeError(ctx, "URLSearchParams constructor requires 'new'");
    }
    auto* wg = from(ctx);
    QueryParamList list;

    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
      JSValueConst init = argv[0];
      if (JS_GetClassID(init) == wg->url_search_params_class_id) {
        auto* other = static_cast<UrlSearchParamsState*>(
            JS_GetOpaque(init, wg->url_search_params_class_id));
        if (other) list = other->entries();
      } else if (JS_IsArray(init)) {
        JSValue len_v = JS_GetPropertyStr(ctx, init, "length");
        uint32_t len = 0;
        JS_ToUint32(ctx, &len, len_v);
        JS_FreeValue(ctx, len_v);
        for (uint32_t i = 0; i < len; ++i) {
          JSValue pair = JS_GetPropertyUint32(ctx, init, i);
          if (JS_IsException(pair)) return JS_EXCEPTION;
          if (!JS_IsArray(pair)) {
            JS_FreeValue(ctx, pair);
            return JS_ThrowTypeError(ctx, "URLSearchParams sequence entries must be [key, value] pairs");
          }
          JSValue plen_v = JS_GetPropertyStr(ctx, pair, "length");
          uint32_t plen = 0;
          JS_ToUint32(ctx, &plen, plen_v);
          JS_FreeValue(ctx, plen_v);
          if (plen != 2) {
            JS_FreeValue(ctx, pair);
            return JS_ThrowTypeError(ctx, "URLSearchParams sequence pair must have length 2");
          }
          JSValue kv = JS_GetPropertyUint32(ctx, pair, 0);
          JSValue vv = JS_GetPropertyUint32(ctx, pair, 1);
          list.emplace_back(js_to_std_string(ctx, kv), js_to_std_string(ctx, vv));
          JS_FreeValue(ctx, kv);
          JS_FreeValue(ctx, vv);
          JS_FreeValue(ctx, pair);
        }
      } else if (JS_IsObject(init)) {
        JSPropertyEnum* props = nullptr;
        uint32_t cnt = 0;
        if (JS_GetOwnPropertyNames(ctx, &props, &cnt, init, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) ==
            0) {
          for (uint32_t i = 0; i < cnt; ++i) {
            const char* k = JS_AtomToCString(ctx, props[i].atom);
            JSValue v = JS_GetProperty(ctx, init, props[i].atom);
            if (k && !JS_IsException(v)) {
              list.emplace_back(std::string(k), js_to_std_string(ctx, v));
            }
            JS_FreeCString(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreeAtom(ctx, props[i].atom);
          }
          js_free(ctx, props);
        }
      } else {
        std::string s = js_to_std_string(ctx, init);
        list = parse_query_params(s);
      }
    }

    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) return proto;
    if (!JS_IsObject(proto)) {
      JS_FreeValue(ctx, proto);
      proto = JS_GetClassProto(ctx, wg->url_search_params_class_id);
    }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, wg->url_search_params_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;

    auto* st = new UrlSearchParamsState();
    st->standalone = std::move(list);
    JS_SetOpaque(obj, st);
    return obj;
  }

  static JSValue js_usp_size(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_NewInt64(ctx, static_cast<int64_t>(st->entries().size()));
  }

  static JSValue js_usp_append(JSContext* ctx,
                               JSValueConst this_val,
                               int argc,
                               JSValueConst* argv) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 2) return JS_ThrowTypeError(ctx, "URLSearchParams.append requires 2 arguments");
    st->entries().emplace_back(js_to_std_string(ctx, argv[0]), js_to_std_string(ctx, argv[1]));
    st->notify_mutated();
    return JS_UNDEFINED;
  }

  static JSValue js_usp_delete(JSContext* ctx,
                               JSValueConst this_val,
                               int argc,
                               JSValueConst* argv) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "URLSearchParams.delete requires at least 1 argument");
    std::string name = js_to_std_string(ctx, argv[0]);
    bool has_val = (argc >= 2 && !JS_IsUndefined(argv[1]));
    std::string val = has_val ? js_to_std_string(ctx, argv[1]) : std::string{};
    auto& list = st->entries();
    list.erase(std::remove_if(list.begin(),
                              list.end(),
                              [&](const auto& p) {
                                return p.first == name && (!has_val || p.second == val);
                              }),
               list.end());
    st->notify_mutated();
    return JS_UNDEFINED;
  }

  static JSValue js_usp_get(JSContext* ctx,
                            JSValueConst this_val,
                            int argc,
                            JSValueConst* argv) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "URLSearchParams.get requires 1 argument");
    std::string name = js_to_std_string(ctx, argv[0]);
    for (const auto& [k, v] : st->entries()) {
      if (k == name) return JS_NewStringLen(ctx, v.data(), v.size());
    }
    return JS_NULL;
  }

  static JSValue js_usp_get_all(JSContext* ctx,
                                JSValueConst this_val,
                                int argc,
                                JSValueConst* argv) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "URLSearchParams.getAll requires 1 argument");
    std::string name = js_to_std_string(ctx, argv[0]);
    JSValue arr = JS_NewArray(ctx);
    uint32_t idx = 0;
    for (const auto& [k, v] : st->entries()) {
      if (k == name) {
        JS_SetPropertyUint32(ctx, arr, idx++, JS_NewStringLen(ctx, v.data(), v.size()));
      }
    }
    return arr;
  }

  static JSValue js_usp_has(JSContext* ctx,
                            JSValueConst this_val,
                            int argc,
                            JSValueConst* argv) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "URLSearchParams.has requires at least 1 argument");
    std::string name = js_to_std_string(ctx, argv[0]);
    bool has_val = (argc >= 2 && !JS_IsUndefined(argv[1]));
    std::string val = has_val ? js_to_std_string(ctx, argv[1]) : std::string{};
    for (const auto& [k, v] : st->entries()) {
      if (k == name && (!has_val || v == val)) return JS_TRUE;
    }
    return JS_FALSE;
  }

  static JSValue js_usp_set(JSContext* ctx,
                            JSValueConst this_val,
                            int argc,
                            JSValueConst* argv) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 2) return JS_ThrowTypeError(ctx, "URLSearchParams.set requires 2 arguments");
    std::string name = js_to_std_string(ctx, argv[0]);
    std::string val = js_to_std_string(ctx, argv[1]);
    auto& list = st->entries();
    bool found = false;
    QueryParamList next;
    next.reserve(list.size() + 1);
    for (auto& p : list) {
      if (p.first == name) {
        if (!found) {
          next.emplace_back(name, val);
          found = true;
        }
      } else {
        next.push_back(std::move(p));
      }
    }
    if (!found) next.emplace_back(std::move(name), std::move(val));
    list = std::move(next);
    st->notify_mutated();
    return JS_UNDEFINED;
  }

  static JSValue js_usp_sort(JSContext* ctx,
                             JSValueConst this_val,
                             int /*argc*/,
                             JSValueConst* /*argv*/) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    auto& list = st->entries();
    std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
      return a.first < b.first;
    });
    st->notify_mutated();
    return JS_UNDEFINED;
  }

  static JSValue js_usp_to_string(JSContext* ctx,
                                  JSValueConst this_val,
                                  int /*argc*/,
                                  JSValueConst* /*argv*/) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string s = serialize_query_params(st->entries());
    return JS_NewStringLen(ctx, s.data(), s.size());
  }

  static JSValue js_usp_entries(JSContext* ctx,
                                JSValueConst this_val,
                                int /*argc*/,
                                JSValueConst* /*argv*/) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    const auto& list = st->entries();
    for (uint32_t i = 0; i < list.size(); ++i) {
      JSValue pair = JS_NewArray(ctx);
      JS_SetPropertyUint32(
          ctx, pair, 0, JS_NewStringLen(ctx, list[i].first.data(), list[i].first.size()));
      JS_SetPropertyUint32(
          ctx, pair, 1, JS_NewStringLen(ctx, list[i].second.data(), list[i].second.size()));
      JS_SetPropertyUint32(ctx, arr, i, pair);
    }
    return array_to_iterator(ctx, arr);
  }

  static JSValue js_usp_keys(JSContext* ctx,
                             JSValueConst this_val,
                             int /*argc*/,
                             JSValueConst* /*argv*/) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    const auto& list = st->entries();
    for (uint32_t i = 0; i < list.size(); ++i) {
      JS_SetPropertyUint32(
          ctx, arr, i, JS_NewStringLen(ctx, list[i].first.data(), list[i].first.size()));
    }
    return array_to_iterator(ctx, arr);
  }

  static JSValue js_usp_values(JSContext* ctx,
                               JSValueConst this_val,
                               int /*argc*/,
                               JSValueConst* /*argv*/) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    const auto& list = st->entries();
    for (uint32_t i = 0; i < list.size(); ++i) {
      JS_SetPropertyUint32(
          ctx, arr, i, JS_NewStringLen(ctx, list[i].second.data(), list[i].second.size()));
    }
    return array_to_iterator(ctx, arr);
  }

  static JSValue js_usp_for_each(JSContext* ctx,
                                 JSValueConst this_val,
                                 int argc,
                                 JSValueConst* argv) {
    auto* st = get_usp(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
      return JS_ThrowTypeError(ctx, "URLSearchParams.forEach expects a callback function");
    }
    JSValueConst this_arg = (argc >= 2) ? argv[1] : JS_UNDEFINED;
    // Snapshot entries so callback mutations don't invalidate iteration.
    QueryParamList snapshot = st->entries();
    for (const auto& [k, v] : snapshot) {
      JSValue args[3] = {
          JS_NewStringLen(ctx, v.data(), v.size()),
          JS_NewStringLen(ctx, k.data(), k.size()),
          JS_DupValue(ctx, this_val),
      };
      JSValue r = JS_Call(ctx, argv[0], this_arg, 3, args);
      JS_FreeValue(ctx, args[0]);
      JS_FreeValue(ctx, args[1]);
      JS_FreeValue(ctx, args[2]);
      if (JS_IsException(r)) return JS_EXCEPTION;
      JS_FreeValue(ctx, r);
    }
    return JS_UNDEFINED;
  }

  // ---- URL ----
  static UrlState* get_url(JSContext* ctx, JSValueConst this_val) {
    auto* wg = from(ctx);
    return static_cast<UrlState*>(JS_GetOpaque2(ctx, this_val, wg->url_class_id));
  }

  static bool resolve_url_args(JSContext* ctx, int argc, JSValueConst* argv, UrlData& out) {
    if (argc < 1) return false;
    std::string input = js_to_std_string(ctx, argv[0]);
    UrlData base_data;
    const UrlData* base_ptr = nullptr;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
      auto* wg = from(ctx);
      if (JS_GetClassID(argv[1]) == wg->url_class_id) {
        auto* bs = static_cast<UrlState*>(JS_GetOpaque(argv[1], wg->url_class_id));
        if (!bs || !bs->data) return false;
        base_ptr = bs->data.get();
      } else {
        std::string base_str = js_to_std_string(ctx, argv[1]);
        if (!parse_url(base_str, nullptr, base_data)) return false;
        base_ptr = &base_data;
      }
    }
    return parse_url(input, base_ptr, out);
  }

  static JSValue make_url_object(JSContext* ctx, JSValueConst proto, UrlData data) {
    auto* wg = from(ctx);
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, wg->url_class_id);
    if (JS_IsException(obj)) return obj;
    auto* st = new UrlState();
    st->data = std::make_shared<UrlData>(std::move(data));
    JS_SetOpaque(obj, st);
    return obj;
  }

  static JSValue js_url_ctor(JSContext* ctx,
                             JSValueConst new_target,
                             int argc,
                             JSValueConst* argv) {
    if (JS_IsUndefined(new_target)) {
      return JS_ThrowTypeError(ctx, "URL constructor requires 'new'");
    }
    if (argc < 1) {
      return JS_ThrowTypeError(ctx, "URL constructor requires at least 1 argument");
    }
    UrlData parsed;
    if (!resolve_url_args(ctx, argc, argv, parsed)) {
      return JS_ThrowTypeError(ctx, "Invalid URL");
    }
    auto* wg = from(ctx);
    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) return proto;
    if (!JS_IsObject(proto)) {
      JS_FreeValue(ctx, proto);
      proto = JS_GetClassProto(ctx, wg->url_class_id);
    }
    JSValue obj = make_url_object(ctx, proto, std::move(parsed));
    JS_FreeValue(ctx, proto);
    return obj;
  }

  static JSValue js_url_can_parse(JSContext* ctx,
                                  JSValueConst /*this_val*/,
                                  int argc,
                                  JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    UrlData parsed;
    return JS_NewBool(ctx, resolve_url_args(ctx, argc, argv, parsed) ? 1 : 0);
  }

  static JSValue js_url_parse(JSContext* ctx,
                              JSValueConst /*this_val*/,
                              int argc,
                              JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    UrlData parsed;
    if (!resolve_url_args(ctx, argc, argv, parsed)) return JS_NULL;
    auto* wg = from(ctx);
    JSValue proto = JS_GetClassProto(ctx, wg->url_class_id);
    JSValue obj = make_url_object(ctx, proto, std::move(parsed));
    JS_FreeValue(ctx, proto);
    return obj;
  }

  static JSValue js_url_get_href(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string h = st->data->href();
    return JS_NewStringLen(ctx, h.data(), h.size());
  }

  static JSValue js_url_set_href(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string s = js_to_std_string(ctx, val);
    UrlData parsed;
    if (!parse_url(s, nullptr, parsed)) {
      return JS_ThrowTypeError(ctx, "Invalid URL");
    }
    *st->data = std::move(parsed);
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_origin(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string o = st->data->origin();
    return JS_NewStringLen(ctx, o.data(), o.size());
  }

  static JSValue js_url_get_protocol(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string p = st->data->scheme + ":";
    return JS_NewStringLen(ctx, p.data(), p.size());
  }

  static JSValue js_url_set_protocol(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string s = js_to_std_string(ctx, val);
    size_t colon = s.find(':');
    if (colon != std::string::npos) s.resize(colon);
    if (is_valid_scheme(s)) {
      std::string next = to_ascii_lower(s);
      // Do not allow switching between special and non-special schemes per WHATWG URL spec
      if (is_special_scheme(st->data->scheme) == is_special_scheme(next)) {
        st->data->scheme = std::move(next);
        auto def = default_port_for_scheme(st->data->scheme);
        if (def.has_value() && st->data->port.has_value() && *def == *st->data->port) {
          st->data->port.reset();
        }
      }
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_username(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_NewStringLen(ctx, st->data->username.data(), st->data->username.size());
  }

  static JSValue js_url_set_username(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (st->data->scheme != "file" && !st->data->host.empty()) {
      st->data->username = percent_encode_userinfo(js_to_std_string(ctx, val));
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_password(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_NewStringLen(ctx, st->data->password.data(), st->data->password.size());
  }

  static JSValue js_url_set_password(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (st->data->scheme != "file" && !st->data->host.empty()) {
      st->data->password = percent_encode_userinfo(js_to_std_string(ctx, val));
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_host(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string hp = st->data->host_with_port();
    return JS_NewStringLen(ctx, hp.data(), hp.size());
  }

  static JSValue js_url_set_host(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string s = preprocess_url_input(js_to_std_string(ctx, val));
    std::string u = st->data->username;
    std::string pw = st->data->password;
    std::string h;
    std::optional<uint16_t> p;
    if (parse_authority(s, st->data->scheme, u, pw, h, p)) {
      st->data->host = std::move(h);
      st->data->port = p;
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_hostname(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_NewStringLen(ctx, st->data->host.data(), st->data->host.size());
  }

  static JSValue js_url_set_hostname(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string lh = to_ascii_lower(preprocess_url_input(js_to_std_string(ctx, val)));
    if (st->data->scheme == "file") {
      if (lh.empty() || lh == "localhost") {
        st->data->host.clear();
      } else if (is_valid_host(lh)) {
        st->data->host = std::move(lh);
      }
    } else if (is_valid_host(lh)) {
      st->data->host = std::move(lh);
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_port(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (!st->data->port.has_value()) return JS_NewStringLen(ctx, "", 0);
    std::string s = std::to_string(*st->data->port);
    return JS_NewStringLen(ctx, s.data(), s.size());
  }

  static JSValue js_url_set_port(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (st->data->scheme == "file" || st->data->host.empty()) return JS_UNDEFINED;
    std::string s = preprocess_url_input(js_to_std_string(ctx, val));
    if (s.empty()) {
      st->data->port.reset();
      return JS_UNDEFINED;
    }
    uint16_t pv = 0;
    if (parse_port_str(s, pv)) {
      auto def = default_port_for_scheme(st->data->scheme);
      if (def.has_value() && *def == pv) {
        st->data->port.reset();
      } else {
        st->data->port = pv;
      }
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_pathname(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_NewStringLen(ctx, st->data->pathname.data(), st->data->pathname.size());
  }

  static JSValue js_url_set_pathname(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string s = js_to_std_string(ctx, val);
    if (is_special_scheme(st->data->scheme)) {
      st->data->pathname = s.empty() ? "/" : normalize_path(s);
    } else {
      st->data->pathname = std::move(s);
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_search(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (!st->data->query.has_value() || st->data->query->empty()) {
      return JS_NewStringLen(ctx, "", 0);
    }
    std::string s = "?" + *st->data->query;
    return JS_NewStringLen(ctx, s.data(), s.size());
  }

  static JSValue js_url_set_search(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string s = js_to_std_string(ctx, val);
    if (s.empty()) {
      st->data->query.reset();
      st->data->params.clear();
    } else {
      if (s.front() == '?') s.erase(0, 1);
      st->data->query = std::move(s);
      st->data->sync_params_from_query();
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_get_search_params(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (JS_IsUndefined(st->cached_search_params)) {
      st->cached_search_params = create_bound_usp(ctx, st->data);
      if (JS_IsException(st->cached_search_params)) {
        st->cached_search_params = JS_UNDEFINED;
        return JS_EXCEPTION;
      }
    }
    return JS_DupValue(ctx, st->cached_search_params);
  }

  static JSValue js_url_get_hash(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (!st->data->fragment.has_value() || st->data->fragment->empty()) {
      return JS_NewStringLen(ctx, "", 0);
    }
    std::string s = "#" + *st->data->fragment;
    return JS_NewStringLen(ctx, s.data(), s.size());
  }

  static JSValue js_url_set_hash(JSContext* ctx, JSValueConst this_val, JSValueConst val) {
    auto* st = get_url(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    std::string s = js_to_std_string(ctx, val);
    if (s.empty()) {
      st->data->fragment.reset();
    } else {
      if (s.front() == '#') s.erase(0, 1);
      st->data->fragment = std::move(s);
    }
    return JS_UNDEFINED;
  }

  static JSValue js_url_to_string(JSContext* ctx,
                                  JSValueConst this_val,
                                  int /*argc*/,
                                  JSValueConst* /*argv*/) {
    return js_url_get_href(ctx, this_val);
  }

  // ---- AbortSignal & AbortController ----
  static AbortSignalState* get_abort_signal(JSContext* ctx, JSValueConst this_val) {
    auto* wg = from(ctx);
    return static_cast<AbortSignalState*>(
        JS_GetOpaque2(ctx, this_val, wg->abort_signal_class_id));
  }

  static AbortControllerState* get_abort_controller(JSContext* ctx, JSValueConst this_val) {
    auto* wg = from(ctx);
    return static_cast<AbortControllerState*>(
        JS_GetOpaque2(ctx, this_val, wg->abort_controller_class_id));
  }

  static JSValue create_abort_signal(JSContext* ctx) {
    auto* wg = from(ctx);
    JSValue proto = JS_GetClassProto(ctx, wg->abort_signal_class_id);
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, wg->abort_signal_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;
    auto* st = new AbortSignalState();
    JS_SetOpaque(obj, st);
    return obj;
  }

  static JSValue trigger_abort(JSContext* ctx, JSValueConst signal_val, JSValueConst reason_val) {
    auto* wg = from(ctx);
    auto* st = static_cast<AbortSignalState*>(
        JS_GetOpaque(signal_val, wg->abort_signal_class_id));
    if (!st || st->aborted) return JS_UNDEFINED;

    st->aborted = true;
    JS_FreeValue(ctx, st->reason);
    if (JS_IsUndefined(reason_val)) {
      st->reason = make_dom_exception(ctx, "The operation was aborted.", "AbortError");
    } else {
      st->reason = JS_DupValue(ctx, reason_val);
    }

    // Fire native C++ callbacks first (e.g. fetch cancellation).
    auto native_cbs = std::move(st->native_callbacks);
    st->native_callbacks.clear();
    for (auto& entry : native_cbs) {
      if (entry.cb) entry.cb();
    }

    // Snapshot JS listeners and prune { once: true } entries before calling.
    JSValue onabort_fn = JS_IsFunction(ctx, st->onabort) ? JS_DupValue(ctx, st->onabort) : JS_UNDEFINED;
    std::vector<JSValue> call_list;
    call_list.reserve(st->listeners.size());
    std::vector<AbortListener> remaining;
    remaining.reserve(st->listeners.size());
    for (auto& l : st->listeners) {
      call_list.push_back(JS_DupValue(ctx, l.fn));
      if (l.once) {
        JS_FreeValue(ctx, l.fn);
      } else {
        remaining.push_back(l);
      }
    }
    st->listeners = std::move(remaining);

    if (JS_IsUndefined(onabort_fn) && call_list.empty()) {
      return JS_UNDEFINED;
    }

    JSValue ev = JS_NewObject(ctx);
    JS_DefinePropertyValueStr(ctx, ev, "type", JS_NewStringLen(ctx, "abort", 5), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, ev, "target", JS_DupValue(ctx, signal_val), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, ev, "currentTarget", JS_DupValue(ctx, signal_val), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, ev, "bubbles", JS_FALSE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, ev, "cancelable", JS_FALSE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, ev, "defaultPrevented", JS_FALSE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        ctx,
        ev,
        "stopPropagation",
        JS_NewCFunction(ctx, &js_noop_event_method, "stopPropagation", 0),
        JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        ctx,
        ev,
        "preventDefault",
        JS_NewCFunction(ctx, &js_noop_event_method, "preventDefault", 0),
        JS_PROP_C_W_E);

    auto invoke_listener = [&](JSValueConst listener) -> bool {
      JSValue res = JS_UNDEFINED;
      if (JS_IsFunction(ctx, listener)) {
        res = JS_Call(ctx, listener, signal_val, 1, &ev);
      } else if (JS_IsObject(listener)) {
        JSValue handle_ev = JS_GetPropertyStr(ctx, listener, "handleEvent");
        if (JS_IsException(handle_ev)) return false;
        if (JS_IsFunction(ctx, handle_ev)) {
          res = JS_Call(ctx, handle_ev, listener, 1, &ev);
        }
        JS_FreeValue(ctx, handle_ev);
      }
      if (JS_IsException(res)) return false;
      JS_FreeValue(ctx, res);
      return true;
    };

    bool ok = true;
    if (!JS_IsUndefined(onabort_fn)) {
      ok = invoke_listener(onabort_fn);
    }
    for (size_t i = 0; i < call_list.size(); ++i) {
      if (ok) {
        ok = invoke_listener(call_list[i]);
      }
      JS_FreeValue(ctx, call_list[i]);
    }
    JS_FreeValue(ctx, onabort_fn);
    JS_FreeValue(ctx, ev);
    return ok ? JS_UNDEFINED : JS_EXCEPTION;
  }

  static JSValue js_abort_signal_ctor(JSContext* ctx,
                                      JSValueConst /*new_target*/,
                                      int /*argc*/,
                                      JSValueConst* /*argv*/) {
    return JS_ThrowTypeError(ctx, "Illegal constructor");
  }

  static JSValue js_abort_signal_aborted(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_abort_signal(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_NewBool(ctx, st->aborted ? 1 : 0);
  }

  static JSValue js_abort_signal_reason(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_abort_signal(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_DupValue(ctx, st->reason);
  }

  static JSValue js_abort_signal_get_onabort(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_abort_signal(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_DupValue(ctx, st->onabort);
  }

  static JSValue js_abort_signal_set_onabort(JSContext* ctx,
                                             JSValueConst this_val,
                                             JSValueConst val) {
    auto* st = get_abort_signal(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    JS_FreeValue(ctx, st->onabort);
    if (JS_IsFunction(ctx, val)) {
      st->onabort = JS_DupValue(ctx, val);
    } else {
      st->onabort = JS_NULL;
    }
    return JS_UNDEFINED;
  }

  static JSValue js_abort_signal_throw_if_aborted(JSContext* ctx,
                                                  JSValueConst this_val,
                                                  int /*argc*/,
                                                  JSValueConst* /*argv*/) {
    auto* st = get_abort_signal(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (st->aborted) {
      return JS_Throw(ctx, JS_DupValue(ctx, st->reason));
    }
    return JS_UNDEFINED;
  }

  static JSValue js_abort_signal_add_event_listener(JSContext* ctx,
                                                    JSValueConst this_val,
                                                    int argc,
                                                    JSValueConst* argv) {
    auto* st = get_abort_signal(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 2) {
      return JS_ThrowTypeError(ctx, "addEventListener requires at least 2 arguments");
    }
    std::string type = js_to_std_string(ctx, argv[0]);
    if (type != "abort") return JS_UNDEFINED;
    if (JS_IsNull(argv[1]) || JS_IsUndefined(argv[1])) return JS_UNDEFINED;
    if (!JS_IsFunction(ctx, argv[1]) && !JS_IsObject(argv[1])) {
      return JS_ThrowTypeError(ctx, "addEventListener listener must be a function or object");
    }

    bool once = false;
    if (argc >= 3 && JS_IsObject(argv[2]) && !JS_IsNull(argv[2])) {
      JSValue ov = JS_GetPropertyStr(ctx, argv[2], "once");
      if (JS_IsException(ov)) return JS_EXCEPTION;
      once = JS_ToBool(ctx, ov) > 0;
      JS_FreeValue(ctx, ov);
    }

    for (const auto& existing : st->listeners) {
      if (js_strict_equal(ctx, existing.fn, argv[1])) {
        return JS_UNDEFINED;
      }
    }
    st->listeners.push_back(AbortListener{JS_DupValue(ctx, argv[1]), once});
    return JS_UNDEFINED;
  }

  static JSValue js_abort_signal_remove_event_listener(JSContext* ctx,
                                                       JSValueConst this_val,
                                                       int argc,
                                                       JSValueConst* argv) {
    auto* st = get_abort_signal(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    if (argc < 2) return JS_UNDEFINED;
    std::string type = js_to_std_string(ctx, argv[0]);
    if (type != "abort") return JS_UNDEFINED;

    for (auto it = st->listeners.begin(); it != st->listeners.end(); ++it) {
      if (js_strict_equal(ctx, it->fn, argv[1])) {
        JS_FreeValue(ctx, it->fn);
        st->listeners.erase(it);
        break;
      }
    }
    return JS_UNDEFINED;
  }

  static JSValue js_abort_signal_static_abort(JSContext* ctx,
                                              JSValueConst /*this_val*/,
                                              int argc,
                                              JSValueConst* argv) {
    JSValue sig = create_abort_signal(ctx);
    if (JS_IsException(sig)) return sig;
    JSValueConst reason = (argc >= 1) ? argv[0] : JS_UNDEFINED;
    JSValue res = trigger_abort(ctx, sig, reason);
    if (JS_IsException(res)) {
      JS_FreeValue(ctx, sig);
      return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, res);
    return sig;
  }

  static JSValue js_abort_timeout_fire(JSContext* ctx,
                                       JSValueConst /*this_val*/,
                                       int /*argc*/,
                                       JSValueConst* /*argv*/,
                                       int /*magic*/,
                                       JSValue* data) {
    JSValue reason = make_dom_exception(ctx, "The operation timed out.", "TimeoutError");
    JSValue res = trigger_abort(ctx, data[0], reason);
    JS_FreeValue(ctx, reason);
    return res;
  }

  static JSValue js_abort_signal_static_timeout(JSContext* ctx,
                                                JSValueConst /*this_val*/,
                                                int argc,
                                                JSValueConst* argv) {
    if (argc < 1) {
      return JS_ThrowTypeError(ctx, "AbortSignal.timeout requires 1 argument");
    }
    double ms = 0.0;
    if (JS_ToFloat64(ctx, &ms, argv[0]) < 0) return JS_EXCEPTION;
    if (std::isnan(ms) || std::isinf(ms) || ms < 0.0 || ms > 9007199254740991.0) {
      return JS_ThrowTypeError(
          ctx, "AbortSignal.timeout: milliseconds must be a non-negative finite number");
    }

    JSValue sig = create_abort_signal(ctx);
    if (JS_IsException(sig)) return sig;

    auto* self = JsRuntime::Impl::from_ctx(ctx);
    JSValue cb = JS_NewCFunctionData(ctx, &js_abort_timeout_fire, 0, 0, 1, &sig);
    if (JS_IsException(cb)) {
      JS_FreeValue(ctx, sig);
      return JS_EXCEPTION;
    }
    uint32_t id = self->next_timer_id++;
    self->timers[id] = JsRuntime::Impl::TimerEntry{self->retain(cb), false};
    JS_FreeValue(ctx, cb);
    if (self->services.schedule_timer) {
      self->services.schedule_timer(id, static_cast<uint64_t>(ms), false);
    }
    return sig;
  }

  static JSValue js_abort_controller_ctor(JSContext* ctx,
                                          JSValueConst new_target,
                                          int /*argc*/,
                                          JSValueConst* /*argv*/) {
    if (JS_IsUndefined(new_target)) {
      return JS_ThrowTypeError(ctx, "AbortController constructor requires 'new'");
    }
    auto* wg = from(ctx);
    JSValue sig = create_abort_signal(ctx);
    if (JS_IsException(sig)) return sig;

    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) {
      JS_FreeValue(ctx, sig);
      return proto;
    }
    if (!JS_IsObject(proto)) {
      JS_FreeValue(ctx, proto);
      proto = JS_GetClassProto(ctx, wg->abort_controller_class_id);
    }
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, wg->abort_controller_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) {
      JS_FreeValue(ctx, sig);
      return obj;
    }
    auto* st = new AbortControllerState();
    st->signal = sig;
    JS_SetOpaque(obj, st);
    return obj;
  }

  static JSValue js_abort_controller_signal(JSContext* ctx, JSValueConst this_val) {
    auto* st = get_abort_controller(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    return JS_DupValue(ctx, st->signal);
  }

  static JSValue js_abort_controller_abort(JSContext* ctx,
                                           JSValueConst this_val,
                                           int argc,
                                           JSValueConst* argv) {
    auto* st = get_abort_controller(ctx, this_val);
    if (!st) return JS_EXCEPTION;
    JSValueConst reason = (argc >= 1) ? argv[0] : JS_UNDEFINED;
    return trigger_abort(ctx, st->signal, reason);
  }
};

void JsRuntime::Impl::WebGlobalsDeleter::operator()(WebGlobalsState* p) const noexcept {
  delete p;
}

void JsRuntime::Impl::init_web_globals(JSValueConst global) {
  web_globals.reset(new WebGlobalsState());

  // queueMicrotask
  JSValue existing_qm = JS_GetPropertyStr(ctx, global, "queueMicrotask");
  if (!JS_IsFunction(ctx, existing_qm)) {
    JS_DefinePropertyValueStr(
        ctx,
        global,
        "queueMicrotask",
        JS_NewCFunction(ctx, &js_queue_microtask_fallback, "queueMicrotask", 1),
        JS_PROP_C_W_E);
  }
  JS_FreeValue(ctx, existing_qm);

  // crypto.randomUUID()
  JSValue crypto_obj = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(
      ctx,
      crypto_obj,
      "randomUUID",
      JS_NewCFunction(ctx, &js_crypto_random_uuid, "randomUUID", 0),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, global, "crypto", crypto_obj, JS_PROP_C_W_E);

  // TextEncoder
  JS_NewClassID(rt, &web_globals->text_encoder_class_id);
  JSClassDef te_def{};
  te_def.class_name = "TextEncoder";
  JS_NewClass(rt, web_globals->text_encoder_class_id, &te_def);

  JSValue te_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry te_proto_funcs[] = {
      JS_CGETSET_DEF("encoding", WebGlobalsState::js_text_encoder_encoding, nullptr),
      JS_CFUNC_DEF("encode", 1, WebGlobalsState::js_text_encoder_encode),
      JS_CFUNC_DEF("encodeInto", 2, WebGlobalsState::js_text_encoder_encode_into),
      JS_PROP_STRING_DEF("[Symbol.toStringTag]", "TextEncoder", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, te_proto, te_proto_funcs, static_cast<int>(std::size(te_proto_funcs)));
  JSValue te_ctor = JS_NewCFunction2(
      ctx, &WebGlobalsState::js_text_encoder_ctor, "TextEncoder", 0, JS_CFUNC_constructor, 0);
  JS_SetConstructor(ctx, te_ctor, te_proto);
  JS_SetClassProto(ctx, web_globals->text_encoder_class_id, te_proto);
  JS_DefinePropertyValueStr(ctx, global, "TextEncoder", te_ctor, JS_PROP_C_W_E);

  // TextDecoder
  JS_NewClassID(rt, &web_globals->text_decoder_class_id);
  JSClassDef td_def{};
  td_def.class_name = "TextDecoder";
  td_def.finalizer = &text_decoder_finalizer;
  JS_NewClass(rt, web_globals->text_decoder_class_id, &td_def);

  JSValue td_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry td_proto_funcs[] = {
      JS_CGETSET_DEF("encoding", WebGlobalsState::js_text_decoder_encoding, nullptr),
      JS_CGETSET_DEF("fatal", WebGlobalsState::js_text_decoder_fatal, nullptr),
      JS_CGETSET_DEF("ignoreBOM", WebGlobalsState::js_text_decoder_ignore_bom, nullptr),
      JS_CFUNC_DEF("decode", 2, WebGlobalsState::js_text_decoder_decode),
      JS_PROP_STRING_DEF("[Symbol.toStringTag]", "TextDecoder", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, td_proto, td_proto_funcs, static_cast<int>(std::size(td_proto_funcs)));
  JSValue td_ctor = JS_NewCFunction2(
      ctx, &WebGlobalsState::js_text_decoder_ctor, "TextDecoder", 0, JS_CFUNC_constructor, 0);
  JS_SetConstructor(ctx, td_ctor, td_proto);
  JS_SetClassProto(ctx, web_globals->text_decoder_class_id, td_proto);
  JS_DefinePropertyValueStr(ctx, global, "TextDecoder", td_ctor, JS_PROP_C_W_E);

  // URLSearchParams
  JS_NewClassID(rt, &web_globals->url_search_params_class_id);
  JSClassDef usp_def{};
  usp_def.class_name = "URLSearchParams";
  usp_def.finalizer = &url_search_params_finalizer;
  JS_NewClass(rt, web_globals->url_search_params_class_id, &usp_def);

  JSValue usp_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry usp_proto_funcs[] = {
      JS_CGETSET_DEF("size", WebGlobalsState::js_usp_size, nullptr),
      JS_CFUNC_DEF("append", 2, WebGlobalsState::js_usp_append),
      JS_CFUNC_DEF("delete", 2, WebGlobalsState::js_usp_delete),
      JS_CFUNC_DEF("get", 1, WebGlobalsState::js_usp_get),
      JS_CFUNC_DEF("getAll", 1, WebGlobalsState::js_usp_get_all),
      JS_CFUNC_DEF("has", 2, WebGlobalsState::js_usp_has),
      JS_CFUNC_DEF("set", 2, WebGlobalsState::js_usp_set),
      JS_CFUNC_DEF("sort", 0, WebGlobalsState::js_usp_sort),
      JS_CFUNC_DEF("toString", 0, WebGlobalsState::js_usp_to_string),
      JS_CFUNC_DEF("entries", 0, WebGlobalsState::js_usp_entries),
      JS_CFUNC_DEF("keys", 0, WebGlobalsState::js_usp_keys),
      JS_CFUNC_DEF("values", 0, WebGlobalsState::js_usp_values),
      JS_CFUNC_DEF("forEach", 2, WebGlobalsState::js_usp_for_each),
      JS_PROP_STRING_DEF("[Symbol.toStringTag]", "URLSearchParams", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, usp_proto, usp_proto_funcs, static_cast<int>(std::size(usp_proto_funcs)));
  // Bind [Symbol.iterator] = entries
  {
    JSValue sym_ctor = JS_GetPropertyStr(ctx, global, "Symbol");
    JSValue sym_iter = JS_GetPropertyStr(ctx, sym_ctor, "iterator");
    JSAtom iter_atom = JS_ValueToAtom(ctx, sym_iter);
    JSValue entries_fn = JS_GetPropertyStr(ctx, usp_proto, "entries");
    JS_DefinePropertyValue(ctx, usp_proto, iter_atom, entries_fn, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeAtom(ctx, iter_atom);
    JS_FreeValue(ctx, sym_iter);
    JS_FreeValue(ctx, sym_ctor);
  }
  JSValue usp_ctor = JS_NewCFunction2(
      ctx, &WebGlobalsState::js_usp_ctor, "URLSearchParams", 0, JS_CFUNC_constructor, 0);
  JS_SetConstructor(ctx, usp_ctor, usp_proto);
  JS_SetClassProto(ctx, web_globals->url_search_params_class_id, usp_proto);
  JS_DefinePropertyValueStr(ctx, global, "URLSearchParams", usp_ctor, JS_PROP_C_W_E);

  // URL
  JS_NewClassID(rt, &web_globals->url_class_id);
  JSClassDef url_def{};
  url_def.class_name = "URL";
  url_def.finalizer = &url_finalizer;
  url_def.gc_mark = &url_gc_mark;
  JS_NewClass(rt, web_globals->url_class_id, &url_def);

  JSValue url_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry url_proto_funcs[] = {
      JS_CGETSET_DEF("href", WebGlobalsState::js_url_get_href, WebGlobalsState::js_url_set_href),
      JS_CGETSET_DEF("origin", WebGlobalsState::js_url_get_origin, nullptr),
      JS_CGETSET_DEF(
          "protocol", WebGlobalsState::js_url_get_protocol, WebGlobalsState::js_url_set_protocol),
      JS_CGETSET_DEF(
          "username", WebGlobalsState::js_url_get_username, WebGlobalsState::js_url_set_username),
      JS_CGETSET_DEF(
          "password", WebGlobalsState::js_url_get_password, WebGlobalsState::js_url_set_password),
      JS_CGETSET_DEF("host", WebGlobalsState::js_url_get_host, WebGlobalsState::js_url_set_host),
      JS_CGETSET_DEF(
          "hostname", WebGlobalsState::js_url_get_hostname, WebGlobalsState::js_url_set_hostname),
      JS_CGETSET_DEF("port", WebGlobalsState::js_url_get_port, WebGlobalsState::js_url_set_port),
      JS_CGETSET_DEF(
          "pathname", WebGlobalsState::js_url_get_pathname, WebGlobalsState::js_url_set_pathname),
      JS_CGETSET_DEF(
          "search", WebGlobalsState::js_url_get_search, WebGlobalsState::js_url_set_search),
      JS_CGETSET_DEF("searchParams", WebGlobalsState::js_url_get_search_params, nullptr),
      JS_CGETSET_DEF("hash", WebGlobalsState::js_url_get_hash, WebGlobalsState::js_url_set_hash),
      JS_CFUNC_DEF("toString", 0, WebGlobalsState::js_url_to_string),
      JS_CFUNC_DEF("toJSON", 0, WebGlobalsState::js_url_to_string),
      JS_PROP_STRING_DEF("[Symbol.toStringTag]", "URL", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, url_proto, url_proto_funcs, static_cast<int>(std::size(url_proto_funcs)));
  JSValue url_ctor =
      JS_NewCFunction2(ctx, &WebGlobalsState::js_url_ctor, "URL", 1, JS_CFUNC_constructor, 0);
  JS_DefinePropertyValueStr(ctx,
                            url_ctor,
                            "canParse",
                            JS_NewCFunction(ctx, &WebGlobalsState::js_url_can_parse, "canParse", 1),
                            JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx,
                            url_ctor,
                            "parse",
                            JS_NewCFunction(ctx, &WebGlobalsState::js_url_parse, "parse", 1),
                            JS_PROP_C_W_E);
  JS_SetConstructor(ctx, url_ctor, url_proto);
  JS_SetClassProto(ctx, web_globals->url_class_id, url_proto);
  JS_DefinePropertyValueStr(ctx, global, "URL", url_ctor, JS_PROP_C_W_E);

  // AbortSignal
  JS_NewClassID(rt, &web_globals->abort_signal_class_id);
  JSClassDef as_def{};
  as_def.class_name = "AbortSignal";
  as_def.finalizer = &abort_signal_finalizer;
  as_def.gc_mark = &abort_signal_gc_mark;
  JS_NewClass(rt, web_globals->abort_signal_class_id, &as_def);

  JSValue as_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry as_proto_funcs[] = {
      JS_CGETSET_DEF("aborted", WebGlobalsState::js_abort_signal_aborted, nullptr),
      JS_CGETSET_DEF("reason", WebGlobalsState::js_abort_signal_reason, nullptr),
      JS_CGETSET_DEF("onabort",
                     WebGlobalsState::js_abort_signal_get_onabort,
                     WebGlobalsState::js_abort_signal_set_onabort),
      JS_CFUNC_DEF("throwIfAborted", 0, WebGlobalsState::js_abort_signal_throw_if_aborted),
      JS_CFUNC_DEF("addEventListener", 2, WebGlobalsState::js_abort_signal_add_event_listener),
      JS_CFUNC_DEF(
          "removeEventListener", 2, WebGlobalsState::js_abort_signal_remove_event_listener),
      JS_PROP_STRING_DEF("[Symbol.toStringTag]", "AbortSignal", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, as_proto, as_proto_funcs, static_cast<int>(std::size(as_proto_funcs)));
  JSValue as_ctor = JS_NewCFunction2(
      ctx, &WebGlobalsState::js_abort_signal_ctor, "AbortSignal", 0, JS_CFUNC_constructor, 0);
  JS_DefinePropertyValueStr(
      ctx,
      as_ctor,
      "abort",
      JS_NewCFunction(ctx, &WebGlobalsState::js_abort_signal_static_abort, "abort", 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      as_ctor,
      "timeout",
      JS_NewCFunction(ctx, &WebGlobalsState::js_abort_signal_static_timeout, "timeout", 1),
      JS_PROP_C_W_E);
  JS_SetConstructor(ctx, as_ctor, as_proto);
  JS_SetClassProto(ctx, web_globals->abort_signal_class_id, as_proto);
  JS_DefinePropertyValueStr(ctx, global, "AbortSignal", as_ctor, JS_PROP_C_W_E);

  // AbortController
  JS_NewClassID(rt, &web_globals->abort_controller_class_id);
  JSClassDef ac_def{};
  ac_def.class_name = "AbortController";
  ac_def.finalizer = &abort_controller_finalizer;
  ac_def.gc_mark = &abort_controller_gc_mark;
  JS_NewClass(rt, web_globals->abort_controller_class_id, &ac_def);

  JSValue ac_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry ac_proto_funcs[] = {
      JS_CGETSET_DEF("signal", WebGlobalsState::js_abort_controller_signal, nullptr),
      JS_CFUNC_DEF("abort", 1, WebGlobalsState::js_abort_controller_abort),
      JS_PROP_STRING_DEF("[Symbol.toStringTag]", "AbortController", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, ac_proto, ac_proto_funcs, static_cast<int>(std::size(ac_proto_funcs)));
  JSValue ac_ctor = JS_NewCFunction2(ctx,
                                     &WebGlobalsState::js_abort_controller_ctor,
                                     "AbortController",
                                     0,
                                     JS_CFUNC_constructor,
                                     0);
  JS_SetConstructor(ctx, ac_ctor, ac_proto);
  JS_SetClassProto(ctx, web_globals->abort_controller_class_id, ac_proto);
  JS_DefinePropertyValueStr(ctx, global, "AbortController", ac_ctor, JS_PROP_C_W_E);
}

bool JsRuntime::Impl::is_abort_signal(JSValueConst val) const noexcept {
  return web_globals && JS_IsObject(val) &&
         JS_GetClassID(val) == web_globals->abort_signal_class_id;
}

bool JsRuntime::Impl::abort_signal_is_aborted(JSValueConst val) const noexcept {
  if (!is_abort_signal(val)) return false;
  auto* st = static_cast<AbortSignalState*>(
      JS_GetOpaque(val, web_globals->abort_signal_class_id));
  return st && st->aborted;
}

JSValue JsRuntime::Impl::abort_signal_reason(JSValueConst val) const {
  if (!is_abort_signal(val)) return JS_UNDEFINED;
  auto* st = static_cast<AbortSignalState*>(
      JS_GetOpaque(val, web_globals->abort_signal_class_id));
  return st ? JS_DupValue(ctx, st->reason) : JS_UNDEFINED;
}

uint64_t JsRuntime::Impl::attach_abort_callback(JSValueConst val, std::function<void()> cb) {
  if (!is_abort_signal(val) || !cb) return 0;
  auto* st = static_cast<AbortSignalState*>(
      JS_GetOpaque(val, web_globals->abort_signal_class_id));
  if (!st) return 0;
  if (st->aborted) {
    cb();
    return 0;
  }
  uint64_t id = st->next_native_cb_id++;
  st->native_callbacks.push_back(NativeAbortCallback{id, std::move(cb)});
  return id;
}

void JsRuntime::Impl::detach_abort_callback(JSValueConst val, uint64_t id) {
  if (id == 0 || !is_abort_signal(val)) return;
  auto* st = static_cast<AbortSignalState*>(
      JS_GetOpaque(val, web_globals->abort_signal_class_id));
  if (!st) return;
  auto& cbs = st->native_callbacks;
  cbs.erase(std::remove_if(cbs.begin(), cbs.end(), [id](const auto& e) { return e.id == id; }),
            cbs.end());
}

}  // namespace cppsh
