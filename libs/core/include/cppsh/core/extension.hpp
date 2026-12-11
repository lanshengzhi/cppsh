#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace cppsh {

// Platform- & JS-independent value type for C++ <-> TSX host extensions and native component props.
struct NativeValue {
  using Array = std::vector<NativeValue>;
  using Object = std::unordered_map<std::string, NativeValue>;
  using Storage = std::variant<std::monostate, bool, double, std::string, Array, Object>;

  Storage data;

  NativeValue() = default;
  NativeValue(std::nullptr_t) : data(std::monostate{}) {}
  NativeValue(bool b) : data(b) {}
  NativeValue(int i) : data(static_cast<double>(i)) {}
  NativeValue(int64_t i) : data(static_cast<double>(i)) {}
  NativeValue(double d) : data(d) {}
  NativeValue(const char* s) : data(std::string(s)) {}
  NativeValue(std::string s) : data(std::move(s)) {}
  NativeValue(Array arr) : data(std::move(arr)) {}
  NativeValue(Object obj) : data(std::move(obj)) {}

  bool operator==(const NativeValue& other) const = default;

  [[nodiscard]] bool is_null() const noexcept {
    return std::holds_alternative<std::monostate>(data);
  }
  [[nodiscard]] bool is_bool() const noexcept { return std::holds_alternative<bool>(data); }
  [[nodiscard]] bool is_number() const noexcept { return std::holds_alternative<double>(data); }
  [[nodiscard]] bool is_string() const noexcept {
    return std::holds_alternative<std::string>(data);
  }
  [[nodiscard]] bool is_array() const noexcept { return std::holds_alternative<Array>(data); }
  [[nodiscard]] bool is_object() const noexcept { return std::holds_alternative<Object>(data); }

  [[nodiscard]] bool as_bool(bool fallback = false) const noexcept {
    if (auto* v = std::get_if<bool>(&data)) return *v;
    return fallback;
  }
  [[nodiscard]] double as_number(double fallback = 0.0) const noexcept {
    if (auto* v = std::get_if<double>(&data)) return *v;
    return fallback;
  }
  [[nodiscard]] const std::string& as_string() const noexcept {
    static const std::string kEmpty;
    if (auto* v = std::get_if<std::string>(&data)) return *v;
    return kEmpty;
  }
  [[nodiscard]] const Array& as_array() const noexcept {
    static const Array kEmpty;
    if (auto* v = std::get_if<Array>(&data)) return *v;
    return kEmpty;
  }
  [[nodiscard]] const Object& as_object() const noexcept {
    static const Object kEmpty;
    if (auto* v = std::get_if<Object>(&data)) return *v;
    return kEmpty;
  }
};

using NativeSyncFn = std::function<NativeValue(std::span<const NativeValue>)>;

// Async callback receives either a resolved NativeValue or an error message string.
struct NativeAsyncResult {
  bool ok = true;
  NativeValue value;
  std::string error;

  static NativeAsyncResult resolve(NativeValue v) { return NativeAsyncResult{true, std::move(v), {}}; }
  static NativeAsyncResult reject(std::string err) {
    return NativeAsyncResult{false, {}, std::move(err)};
  }
};

using NativeAsyncCallback = std::function<void(NativeAsyncResult)>;
using NativeAsyncFn = std::function<void(std::span<const NativeValue>, NativeAsyncCallback)>;

struct NativeModuleSpec {
  std::string specifier;
  std::unordered_map<std::string, NativeSyncFn> sync_fns;
  std::unordered_map<std::string, NativeAsyncFn> async_fns;
};

// Host-owned registry of native C++ modules exported to TSX apps.
class NativeRegistry {
 public:
  class ModuleBuilder {
   public:
    explicit ModuleBuilder(NativeModuleSpec& spec) : spec_(spec) {}

    ModuleBuilder& fn(std::string name, NativeSyncFn callback) {
      spec_.sync_fns[std::move(name)] = std::move(callback);
      return *this;
    }

    ModuleBuilder& async_fn(std::string name, NativeAsyncFn callback) {
      spec_.async_fns[std::move(name)] = std::move(callback);
      return *this;
    }

   private:
    NativeModuleSpec& spec_;
  };

  ModuleBuilder module(std::string specifier) {
    auto& spec = modules_[specifier];
    spec.specifier = std::move(specifier);
    return ModuleBuilder(spec);
  }

  [[nodiscard]] const NativeModuleSpec* find_module(std::string_view specifier) const {
    auto it = modules_.find(std::string(specifier));
    if (it == modules_.end()) return nullptr;
    return &it->second;
  }

  [[nodiscard]] const std::unordered_map<std::string, NativeModuleSpec>& modules() const noexcept {
    return modules_;
  }

 private:
  std::unordered_map<std::string, NativeModuleSpec> modules_;
};

}  // namespace cppsh
