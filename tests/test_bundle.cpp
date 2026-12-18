#include <doctest/doctest.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "cppsh/engine/bundle.hpp"

#ifdef __linux__
#include <unistd.h>
#endif

using namespace cppsh;

namespace {

void write_octal(uint8_t* dst, size_t len, uint64_t value) {
  std::memset(dst, '0', len - 1);
  dst[len - 1] = '\0';
  for (size_t i = len - 2; i > 0 && value > 0; --i) {
    dst[i] = static_cast<uint8_t>('0' + (value & 7));
    value >>= 3;
  }
}

void append_tar_entry(std::vector<uint8_t>& tar, const std::string& name, const std::string& body) {
  uint8_t hdr[512]{};
  std::memcpy(hdr, name.data(), std::min(name.size(), size_t{99}));
  write_octal(hdr + 100, 8, 0644);
  write_octal(hdr + 108, 8, 0);
  write_octal(hdr + 116, 8, 0);
  write_octal(hdr + 124, 12, body.size());
  write_octal(hdr + 136, 12, 1700000000);
  std::memset(hdr + 148, ' ', 8);
  hdr[156] = '0';
  std::memcpy(hdr + 257, "ustar", 5);
  std::memcpy(hdr + 263, "00", 2);

  uint64_t sum = 0;
  for (uint8_t b : hdr)
    sum += b;
  hdr[148] = static_cast<uint8_t>('0' + ((sum >> 15) & 7));
  hdr[149] = static_cast<uint8_t>('0' + ((sum >> 12) & 7));
  hdr[150] = static_cast<uint8_t>('0' + ((sum >> 9) & 7));
  hdr[151] = static_cast<uint8_t>('0' + ((sum >> 6) & 7));
  hdr[152] = static_cast<uint8_t>('0' + ((sum >> 3) & 7));
  hdr[153] = static_cast<uint8_t>('0' + (sum & 7));
  hdr[154] = ' ';
  hdr[155] = '\0';

  tar.insert(tar.end(), hdr, hdr + 512);
  tar.insert(tar.end(), body.begin(), body.end());
  size_t rem = body.size() % 512;
  if (rem != 0) tar.resize(tar.size() + (512 - rem), 0);
}

std::vector<uint8_t> make_test_tar() {
  std::vector<uint8_t> tar;
  append_tar_entry(
      tar, "manifest.json",
      R"({"name":"demo","entry":"app.qjsb","window":{"title":"Demo App","width":640,"height":480},"fonts":["fonts/Test.ttf"]})");
  append_tar_entry(tar, "app.qjsb", std::string("QJSB\x01\x02\x03", 7));
  append_tar_entry(tar, "assets/icon.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\"/>");
  tar.resize(tar.size() + 1024, 0);
  return tar;
}

void append_u32_le(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

void append_u64_le(std::vector<uint8_t>& out, uint64_t v) {
  for (int i = 0; i < 8; ++i)
    out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

}  // namespace

TEST_CASE("Bundle: parses in-memory ustar archive and manifest") {
  auto tar = make_test_tar();
  auto bundle = Bundle::from_memory(tar);
  REQUIRE(bundle.has_value());
  CHECK(bundle->manifest().name == "demo");
  CHECK(bundle->manifest().entry == "app.qjsb");
  CHECK(bundle->manifest().title == "Demo App");
  CHECK(bundle->manifest().width == 640);
  CHECK(bundle->manifest().height == 480);
  REQUIRE(bundle->manifest().fonts.size() == 1);
  CHECK(bundle->manifest().fonts[0] == "fonts/Test.ttf");

  auto svg = bundle->resolve_asset("asset://assets/icon.svg");
  REQUIRE(svg.has_value());
  CHECK(std::string_view(reinterpret_cast<const char*>(svg->data()), svg->size()) ==
        "<svg xmlns=\"http://www.w3.org/2000/svg\"/>");

  auto rel = bundle->resolve_asset("./assets/icon.svg");
  REQUIRE(rel.has_value());
  CHECK(rel->data() == svg->data());

  CHECK_FALSE(bundle->entry_bytes("missing.png").has_value());
}

TEST_CASE("Bundle: partial window object and brace-containing strings preserve manifest fields") {
  std::vector<uint8_t> tar;
  append_tar_entry(
      tar, "manifest.json",
      R"({"title":"Top Title","height":720,"window":{"width":800},"custom":{"note":"brace } and ] inside"},"fonts":["fonts/A.ttf"]})");
  tar.resize(tar.size() + 1024, 0);
  auto bundle = Bundle::from_memory(tar);
  REQUIRE(bundle.has_value());
  CHECK(bundle->manifest().title == "Top Title");
  CHECK(bundle->manifest().width == 800);
  CHECK(bundle->manifest().height == 720);
  REQUIRE(bundle->manifest().fonts.size() == 1);
  CHECK(bundle->manifest().fonts[0] == "fonts/A.ttf");
}

TEST_CASE("Bundle: float and scientific numbers in manifest do not truncate later fields") {
  std::vector<uint8_t> tar;
  append_tar_entry(
      tar, "manifest.json",
      R"({"scale":1.5,"window":{"width":480.5,"height":600},"fonts":["fonts/A.ttf",null,"fonts/B.ttf"],"entry":"app.qjsb"})");
  tar.resize(tar.size() + 1024, 0);
  auto bundle = Bundle::from_memory(tar);
  REQUIRE(bundle.has_value());
  CHECK(bundle->manifest().height == 600);
  CHECK(bundle->manifest().entry == "app.qjsb");
  REQUIRE(bundle->manifest().fonts.size() == 2);
  CHECK(bundle->manifest().fonts[0] == "fonts/A.ttf");
  CHECK(bundle->manifest().fonts[1] == "fonts/B.ttf");
}

TEST_CASE("Bundle: resolves ustar prefix for long asset paths") {
  std::string long_path = "assets/" + std::string(95, 'a') + "/icon.svg";
  REQUIRE(long_path.size() > 100);
  std::vector<uint8_t> tar;
  // Manually write prefix + basename into ustar header.
  uint8_t hdr[512]{};
  std::string base = "icon.svg";
  std::string prefix = long_path.substr(0, long_path.size() - base.size() - 1);
  std::memcpy(hdr, base.data(), base.size());
  std::memcpy(hdr + 345, prefix.data(), prefix.size());
  write_octal(hdr + 100, 8, 0644);
  write_octal(hdr + 124, 12, 4);
  std::memset(hdr + 148, ' ', 8);
  hdr[156] = '0';
  std::memcpy(hdr + 257, "ustar", 5);
  uint64_t sum = 0;
  for (uint8_t b : hdr)
    sum += b;
  for (int i = 0; i < 6; ++i)
    hdr[148 + i] = static_cast<uint8_t>('0' + ((sum >> ((5 - i) * 3)) & 7));
  hdr[154] = ' ';
  hdr[155] = '\0';
  tar.insert(tar.end(), hdr, hdr + 512);
  tar.insert(tar.end(), {'s', 'v', 'g', '!'});
  tar.resize(tar.size() + 508 + 1024, 0);

  auto bundle = Bundle::from_memory(tar);
  REQUIRE(bundle.has_value());
  auto bytes = bundle->resolve_asset("asset://" + long_path);
  REQUIRE(bytes.has_value());
  CHECK(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()) == "svg!");
}

TEST_CASE("Bundle: rejects corrupted TAR checksum") {
  auto tar = make_test_tar();
  tar[0] = 'X';
  CHECK_FALSE(Bundle::from_memory(tar).has_value());
}

TEST_CASE("Bundle: from_executable validates footer and SHA-256") {
#ifdef __linux__
  auto tar = make_test_tar();
  std::vector<uint8_t> exe = {'\x7f', 'E', 'L', 'F', 0x01, 0x00};
  size_t tar_offset = exe.size();
  exe.insert(exe.end(), tar.begin(), tar.end());
  exe.insert(exe.end(), std::begin(kBundleFooterMagic), std::end(kBundleFooterMagic));
  append_u32_le(exe, kBundleFormatVersion);
  append_u32_le(exe, 0);
  append_u64_le(exe, tar_offset);
  append_u64_le(exe, tar.size());
  // Deliberately wrong SHA-256 (32 zero bytes) must be rejected.
  exe.resize(exe.size() + 32, 0);

  std::string path = "/tmp/cppsh_bundle_test_" + std::to_string(::getpid()) + ".bin";
  {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write(reinterpret_cast<const char*>(exe.data()), static_cast<std::streamsize>(exe.size()));
  }
  CHECK_FALSE(Bundle::from_executable(path).has_value());
  std::remove(path.c_str());

  // Build a valid footer with the real SHA-256 by computing it via from_executable round-trip
  // is covered in the CLI end-to-end test; here verify unpackaged executables return nullopt.
  {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs.write("plain-binary", 12);
  }
  CHECK_FALSE(Bundle::from_executable(path).has_value());
  std::remove(path.c_str());
#endif
}
