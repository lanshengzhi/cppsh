#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cppsh {

// Fixed 64-byte trailer appended after the TAR payload on a packaged Host executable:
//   [0..8)   magic "CPPSHPKG"
//   [8..12)  format version (u32 LE, currently 1)
//   [12..16) flags (u32 LE, reserved = 0)
//   [16..24) TAR payload byte offset from start of file (u64 LE)
//   [24..32) TAR payload byte length (u64 LE)
//   [32..64) SHA-256 digest of the TAR payload
inline constexpr char kBundleFooterMagic[8] = {'C', 'P', 'P', 'S', 'H', 'P', 'K', 'G'};
inline constexpr uint32_t kBundleFormatVersion = 1;
inline constexpr size_t kBundleFooterSize = 64;

struct BundleManifest {
  std::string name;
  std::string entry = "app.qjsb";
  std::string title = "cppsh";
  int width = 480;
  int height = 680;
  std::vector<std::string> fonts;
};

// Read-only view over an uncompressed ustar Bundle embedded in memory or appended
// to a Host executable. Thread-safe after construction (immutable).
class Bundle {
 public:
  static std::optional<Bundle> from_memory(std::span<const uint8_t> tar_bytes);
  static std::optional<Bundle> from_executable(std::string_view exe_path);
  static std::optional<Bundle> from_self_executable();

  [[nodiscard]] const BundleManifest& manifest() const noexcept { return manifest_; }
  [[nodiscard]] const std::unordered_map<std::string, std::pair<size_t, size_t>>& entries()
      const noexcept {
    return entries_;
  }

  [[nodiscard]] std::optional<std::span<const uint8_t>> entry_bytes(std::string_view path) const;
  [[nodiscard]] std::optional<std::string> read_text(std::string_view path) const;

  // Resolves "asset://foo.png" or "./foo.png" (relative to Bundle root) into entry bytes.
  [[nodiscard]] std::optional<std::span<const uint8_t>> resolve_asset(
      std::string_view uri_or_path) const;

 private:
  static std::optional<Bundle> parse_tar(std::shared_ptr<const void> backing,
                                         std::span<const uint8_t> data);

  std::shared_ptr<const void> backing_;
  std::span<const uint8_t> bytes_;
  std::unordered_map<std::string, std::pair<size_t, size_t>> entries_;
  BundleManifest manifest_;
};

}  // namespace cppsh
