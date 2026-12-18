#include "cppsh/engine/bundle.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <fstream>

#ifdef __linux__
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cppsh {

namespace {

// ---- Minimal self-contained SHA-256 (for Bundle payload integrity) ----
class Sha256 {
 public:
  Sha256() { reset(); }

  void reset() noexcept {
    state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    bit_len_ = 0;
    buf_len_ = 0;
  }

  void update(std::span<const uint8_t> data) noexcept {
    for (uint8_t b : data) {
      buf_[buf_len_++] = b;
      if (buf_len_ == 64) {
        compress(buf_.data());
        bit_len_ += 512;
        buf_len_ = 0;
      }
    }
  }

  std::array<uint8_t, 32> finish() noexcept {
    uint64_t total_bits = bit_len_ + static_cast<uint64_t>(buf_len_) * 8;
    buf_[buf_len_++] = 0x80;
    if (buf_len_ > 56) {
      while (buf_len_ < 64)
        buf_[buf_len_++] = 0;
      compress(buf_.data());
      buf_len_ = 0;
    }
    while (buf_len_ < 56)
      buf_[buf_len_++] = 0;
    for (int i = 7; i >= 0; --i) {
      buf_[buf_len_++] = static_cast<uint8_t>((total_bits >> (i * 8)) & 0xFF);
    }
    compress(buf_.data());

    std::array<uint8_t, 32> out{};
    for (size_t i = 0; i < 8; ++i) {
      out[i * 4] = static_cast<uint8_t>((state_[i] >> 24) & 0xFF);
      out[i * 4 + 1] = static_cast<uint8_t>((state_[i] >> 16) & 0xFF);
      out[i * 4 + 2] = static_cast<uint8_t>((state_[i] >> 8) & 0xFF);
      out[i * 4 + 3] = static_cast<uint8_t>(state_[i] & 0xFF);
    }
    reset();
    return out;
  }

 private:
  static uint32_t rotr(uint32_t x, uint32_t n) noexcept { return (x >> n) | (x << (32 - n)); }

  void compress(const uint8_t* block) noexcept {
    static constexpr uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
        0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
        0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
        0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
        0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
        0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
        0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
        0xc67178f2u};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
             (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
             (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
             static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (int i = 0; i < 64; ++i) {
      uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      uint32_t ch = (e & f) ^ (~e & g);
      uint32_t temp1 = h + s1 + ch + K[i] + w[i];
      uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t temp2 = s0 + maj;
      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  std::array<uint32_t, 8> state_{};
  uint64_t bit_len_ = 0;
  std::array<uint8_t, 64> buf_{};
  size_t buf_len_ = 0;
};

std::string normalize_entry_path(std::string_view path) {
  while (path.starts_with("./"))
    path.remove_prefix(2);
  while (!path.empty() && path.front() == '/')
    path.remove_prefix(1);
  return std::string(path);
}

uint32_t read_u32_le(const uint8_t* p) noexcept {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_u64_le(const uint8_t* p) noexcept {
  return static_cast<uint64_t>(read_u32_le(p)) | (static_cast<uint64_t>(read_u32_le(p + 4)) << 32);
}

bool parse_octal(const uint8_t* field, size_t len, uint64_t& out) noexcept {
  size_t i = 0;
  while (i < len && (field[i] == ' ' || field[i] == '\0'))
    ++i;
  uint64_t value = 0;
  bool any = false;
  for (; i < len; ++i) {
    uint8_t c = field[i];
    if (c == ' ' || c == '\0') break;
    if (c < '0' || c > '7') return false;
    value = (value << 3) + static_cast<uint64_t>(c - '0');
    any = true;
  }
  out = value;
  return any || value == 0;
}

// ---- Minimal JSON reader for BundleManifest (flat keys + string array) ----
void skip_ws(std::string_view s, size_t& i) {
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
    ++i;
}

std::optional<std::string> parse_json_string(std::string_view s, size_t& i) {
  skip_ws(s, i);
  if (i >= s.size() || s[i] != '"') return std::nullopt;
  ++i;
  std::string out;
  while (i < s.size()) {
    char c = s[i++];
    if (c == '"') return out;
    if (c == '\\' && i < s.size()) {
      char esc = s[i++];
      switch (esc) {
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        default:
          out.push_back(esc);
          break;
      }
    } else {
      out.push_back(c);
    }
  }
  return std::nullopt;
}

void skip_json_container(std::string_view s, size_t& i) {
  char open = s[i];
  char close = (open == '{') ? '}' : ']';
  int depth = 1;
  ++i;
  bool in_str = false;
  bool escaped = false;
  while (i < s.size() && depth > 0) {
    char c = s[i++];
    if (in_str) {
      if (escaped)
        escaped = false;
      else if (c == '\\')
        escaped = true;
      else if (c == '"')
        in_str = false;
    } else if (c == '"') {
      in_str = true;
    } else if (c == open) {
      ++depth;
    } else if (c == close) {
      --depth;
    }
  }
}

std::optional<int> parse_json_int(std::string_view s, size_t& i) {
  if (i >= s.size() || (s[i] != '-' && (s[i] < '0' || s[i] > '9'))) return std::nullopt;
  size_t start = i;
  if (s[i] == '-') ++i;
  while (i < s.size() && s[i] >= '0' && s[i] <= '9')
    ++i;
  // Floats and scientific notation are skipped whole by skip_json_value rather than
  // stopping mid-token at '.'/'e' and aborting the rest of the manifest.
  if (i < s.size() && (s[i] == '.' || s[i] == 'e' || s[i] == 'E')) {
    i = start;
    return std::nullopt;
  }
  int num = 0;
  auto [ptr, ec] = std::from_chars(s.data() + start, s.data() + i, num);
  if (ec != std::errc()) {
    i = start;
    return std::nullopt;
  }
  return num;
}

void skip_json_value(std::string_view s, size_t& i) {
  if (i >= s.size()) return;
  if (s[i] == '{' || s[i] == '[') {
    skip_json_container(s, i);
  } else if (s[i] == '"') {
    if (!parse_json_string(s, i)) i = s.size();
  } else {
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']')
      ++i;
  }
}

template <typename OnField>
void parse_json_object(std::string_view s, size_t& i, OnField&& on_field) {
  if (i >= s.size() || s[i] != '{') return;
  ++i;
  while (i < s.size()) {
    skip_ws(s, i);
    if (i < s.size() && s[i] == ',') {
      ++i;
      skip_ws(s, i);
    }
    if (i < s.size() && s[i] == '}') {
      ++i;
      return;
    }
    auto key = parse_json_string(s, i);
    if (!key) return;
    skip_ws(s, i);
    if (i >= s.size() || s[i] != ':') return;
    ++i;
    skip_ws(s, i);
    if (i >= s.size()) return;
    if (!on_field(*key, i)) return;
  }
}

void parse_manifest_json(std::string_view json, BundleManifest& m) {
  size_t i = 0;
  skip_ws(json, i);
  parse_json_object(json, i, [&](const std::string& key, size_t& pos) -> bool {
    if (key == "fonts" && pos < json.size() && json[pos] == '[') {
      ++pos;
      while (pos < json.size()) {
        skip_ws(json, pos);
        if (pos < json.size() && json[pos] == ']') {
          ++pos;
          break;
        }
        if (auto item = parse_json_string(json, pos)) {
          m.fonts.push_back(*item);
        } else {
          skip_json_value(json, pos);
        }
        skip_ws(json, pos);
        if (pos < json.size() && json[pos] == ',') {
          ++pos;
          continue;
        }
        if (pos < json.size() && json[pos] == ']') {
          ++pos;
          break;
        }
        return false;
      }
      return true;
    }
    if (key == "window" && pos < json.size() && json[pos] == '{') {
      // Parse only the fields present in the nested window object so top-level
      // title/width/height are not clobbered by BundleManifest defaults.
      parse_json_object(json, pos, [&](const std::string& wkey, size_t& wpos) -> bool {
        if (wpos < json.size() && json[wpos] == '"') {
          auto val = parse_json_string(json, wpos);
          if (!val) return false;
          if (wkey == "title") m.title = *val;
        } else if (auto num = parse_json_int(json, wpos)) {
          if (wkey == "width")
            m.width = *num;
          else if (wkey == "height")
            m.height = *num;
        } else {
          skip_json_value(json, wpos);
        }
        return true;
      });
      return true;
    }
    if (pos < json.size() && json[pos] == '"') {
      auto val = parse_json_string(json, pos);
      if (!val) return false;
      if (key == "name")
        m.name = *val;
      else if (key == "entry")
        m.entry = *val;
      else if (key == "title")
        m.title = *val;
      return true;
    }
    if (auto num = parse_json_int(json, pos)) {
      if (key == "width")
        m.width = *num;
      else if (key == "height")
        m.height = *num;
      return true;
    }
    skip_json_value(json, pos);
    return true;
  });
}

}  // namespace

std::optional<Bundle> Bundle::from_memory(std::span<const uint8_t> tar_bytes) {
  auto storage = std::make_shared<std::vector<uint8_t>>(tar_bytes.begin(), tar_bytes.end());
  std::span<const uint8_t> view(*storage);
  return parse_tar(std::move(storage), view);
}

std::optional<Bundle> Bundle::parse_tar(std::shared_ptr<const void> backing,
                                        std::span<const uint8_t> data) {
  Bundle b;
  b.backing_ = std::move(backing);
  b.bytes_ = data;

  size_t pos = 0;
  while (pos + 512 <= data.size()) {
    const uint8_t* hdr = data.data() + pos;
    bool all_zero = true;
    for (size_t k = 0; k < 512; ++k) {
      if (hdr[k] != 0) {
        all_zero = false;
        break;
      }
    }
    if (all_zero) break;

    // Verify ustar header checksum.
    uint64_t expected_sum = 0;
    if (!parse_octal(hdr + 148, 8, expected_sum)) return std::nullopt;
    uint64_t actual_sum = 0;
    for (size_t k = 0; k < 512; ++k) {
      actual_sum +=
          (k >= 148 && k < 156) ? static_cast<uint64_t>(' ') : static_cast<uint64_t>(hdr[k]);
    }
    if (actual_sum != expected_sum) return std::nullopt;

    uint64_t file_size = 0;
    if (!parse_octal(hdr + 124, 12, file_size)) return std::nullopt;
    if (file_size > data.size() - pos - 512) return std::nullopt;

    std::string name(reinterpret_cast<const char*>(hdr),
                     strnlen(reinterpret_cast<const char*>(hdr), 100));
    if (hdr[345] != '\0' && std::memcmp(hdr + 257, "ustar", 5) == 0) {
      std::string prefix(reinterpret_cast<const char*>(hdr + 345),
                         strnlen(reinterpret_cast<const char*>(hdr + 345), 155));
      if (!prefix.empty()) name = prefix + "/" + name;
    }
    char type = static_cast<char>(hdr[156]);
    if (type == '0' || type == '\0') {
      std::string norm = normalize_entry_path(name);
      if (!norm.empty()) {
        b.entries_[std::move(norm)] = {pos + 512, static_cast<size_t>(file_size)};
      }
    }
    uint64_t padded = ((file_size + 511) / 512) * 512;
    pos += 512 + static_cast<size_t>(padded);
  }

  if (auto manifest_bytes = b.entry_bytes("manifest.json")) {
    parse_manifest_json(std::string_view(reinterpret_cast<const char*>(manifest_bytes->data()),
                                         manifest_bytes->size()),
                        b.manifest_);
  }
  return b;
}

std::optional<Bundle> Bundle::from_executable(std::string_view exe_path) {
#ifdef __linux__
  int fd = ::open(std::string(exe_path).c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return std::nullopt;
  struct stat st{};
  if (::fstat(fd, &st) != 0 || st.st_size < static_cast<off_t>(kBundleFooterSize)) {
    ::close(fd);
    return std::nullopt;
  }
  const size_t file_size = static_cast<size_t>(st.st_size);
  void* mapped = ::mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
  ::close(fd);
  if (mapped == MAP_FAILED) return std::nullopt;

  auto unmap_deleter = [file_size](void* p) { ::munmap(p, file_size); };
  std::shared_ptr<void> backing(mapped, unmap_deleter);
  auto bytes = std::span<const uint8_t>(static_cast<const uint8_t*>(mapped), file_size);
  const uint8_t* footer = bytes.data() + file_size - kBundleFooterSize;
  if (std::memcmp(footer, kBundleFooterMagic, 8) != 0 ||
      read_u32_le(footer + 8) != kBundleFormatVersion) {
    return std::nullopt;
  }
  uint64_t tar_offset = read_u64_le(footer + 16);
  uint64_t tar_size = read_u64_le(footer + 24);
  if (tar_offset > file_size - kBundleFooterSize ||
      tar_size > file_size - kBundleFooterSize - tar_offset) {
    return std::nullopt;
  }
  auto tar_span = bytes.subspan(static_cast<size_t>(tar_offset), static_cast<size_t>(tar_size));
  Sha256 sha;
  sha.update(tar_span);
  if (sha.finish() != std::array<uint8_t, 32>{
                          footer[32], footer[33], footer[34], footer[35], footer[36], footer[37],
                          footer[38], footer[39], footer[40], footer[41], footer[42], footer[43],
                          footer[44], footer[45], footer[46], footer[47], footer[48], footer[49],
                          footer[50], footer[51], footer[52], footer[53], footer[54], footer[55],
                          footer[56], footer[57], footer[58], footer[59], footer[60], footer[61],
                          footer[62], footer[63]}) {
    return std::nullopt;
  }
  return parse_tar(std::move(backing), tar_span);
#else
  (void)exe_path;
  return std::nullopt;
#endif
}

std::optional<Bundle> Bundle::from_self_executable() {
#ifdef __linux__
  char path[4096];
  ssize_t n = ::readlink("/proc/self/exe", path, sizeof(path) - 1);
  if (n <= 0 || n >= static_cast<ssize_t>(sizeof(path))) return std::nullopt;
  path[n] = '\0';
  return from_executable(path);
#else
  return std::nullopt;
#endif
}

std::optional<std::span<const uint8_t>> Bundle::entry_bytes(std::string_view path) const {
  std::string norm = normalize_entry_path(path);
  auto it = entries_.find(norm);
  if (it == entries_.end()) return std::nullopt;
  return bytes_.subspan(it->second.first, it->second.second);
}

std::optional<std::string> Bundle::read_text(std::string_view path) const {
  auto span = entry_bytes(path);
  if (!span) return std::nullopt;
  return std::string(reinterpret_cast<const char*>(span->data()), span->size());
}

std::optional<std::span<const uint8_t>> Bundle::resolve_asset(std::string_view uri_or_path) const {
  if (uri_or_path.starts_with("asset://")) {
    return entry_bytes(uri_or_path.substr(8));
  }
  return entry_bytes(uri_or_path);
}

}  // namespace cppsh
