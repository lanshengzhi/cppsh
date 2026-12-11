#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace cppsh {

struct OwnerId {
  uint32_t index = 0;
  uint32_t generation = 0;

  constexpr bool operator==(const OwnerId&) const = default;
  [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }
};

struct SignalId {
  uint32_t index = 0;
  uint32_t generation = 0;

  constexpr bool operator==(const SignalId&) const = default;
  [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }
};

struct ComputationId {
  uint32_t index = 0;
  uint32_t generation = 0;

  constexpr bool operator==(const ComputationId&) const = default;
  [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }
};

// Solid-style glitch-free reactive graph (zero-alloc steady-state tracking,
// lazy owner scopes, context propagation, and error boundaries).
class ReactiveGraph {
 public:
  ReactiveGraph() = default;
  ~ReactiveGraph();

  ReactiveGraph(const ReactiveGraph&) = delete;
  ReactiveGraph& operator=(const ReactiveGraph&) = delete;

  // Owner scopes
  OwnerId create_root(const std::function<void(OwnerId)>& fn);
  OwnerId create_child_owner(std::optional<OwnerId> parent = std::nullopt,
                             std::optional<OwnerId> context_parent = std::nullopt);
  void run_with_owner(OwnerId owner, const std::function<void()>& fn);
  void dispose_owner(OwnerId owner);
  void on_cleanup(std::function<void()> fn);
  [[nodiscard]] std::optional<OwnerId> current_owner() const noexcept;
  [[nodiscard]] bool is_owner_alive(OwnerId owner) const noexcept;

  // Context & ErrorBoundary propagation (walks owner/context_parent chain)
  void set_context(uint32_t context_id, uint32_t value_handle);
  [[nodiscard]] std::optional<uint32_t> get_context(uint32_t context_id) const noexcept;
  void set_error_handler(std::function<void(const std::string&)> handler);
  bool dispatch_error(const std::string& error);

  // Signals
  SignalId create_signal();
  void track_signal(SignalId id);
  void notify_signal(SignalId id);
  void dispose_signal(SignalId id);
  [[nodiscard]] bool is_signal_alive(SignalId id) const noexcept;

  // Memos: evaluate() returns true if the memo's value changed.
  ComputationId create_memo(std::function<bool()> evaluate);
  void track_memo(ComputationId id);

  // Effects: run immediately on creation and whenever tracked dependencies change.
  ComputationId create_effect(std::function<void()> execute);

  // Scheduling helpers
  void batch(const std::function<void()>& fn);
  void untracked(const std::function<void()>& fn);
  void flush();

 private:
  enum class CompKind : uint8_t { Memo, Effect };
  enum class CompState : uint8_t { Clean, Check, Stale };

  struct SourceRef {
    bool is_memo = false;
    uint32_t index = 0;
    uint32_t generation = 0;

    constexpr bool operator==(const SourceRef&) const = default;
  };

  struct ContextEntry {
    uint32_t context_id = 0;
    uint32_t value_handle = 0;
  };

  struct OwnerSlot {
    uint32_t generation = 0;
    bool alive = false;
    std::optional<OwnerId> parent;
    std::optional<OwnerId> context_parent;
    std::vector<OwnerId> children;
    std::vector<ComputationId> computations;
    std::vector<std::function<void()>> cleanups;
    std::vector<ContextEntry> contexts;
    std::function<void(const std::string&)> error_handler;
  };

  struct SignalSlot {
    uint32_t generation = 0;
    bool alive = false;
    std::vector<ComputationId> subscribers;
  };

  struct CompSlot {
    uint32_t generation = 0;
    bool alive = false;
    CompKind kind = CompKind::Effect;
    CompState state = CompState::Clean;
    std::optional<OwnerId> parent_owner;
    OwnerId own_scope{};
    std::vector<SourceRef> sources;
    uint32_t dep_cursor = 0;
    std::vector<ComputationId> subscribers;  // Memo only
    std::function<bool()> memo_eval;
    std::function<void()> effect_exec;
  };

  OwnerSlot* get_owner(OwnerId id) noexcept;
  const OwnerSlot* get_owner(OwnerId id) const noexcept;
  SignalSlot* get_signal(SignalId id) noexcept;
  const SignalSlot* get_signal(SignalId id) const noexcept;
  CompSlot* get_comp(ComputationId id) noexcept;
  const CompSlot* get_comp(ComputationId id) const noexcept;

  std::optional<OwnerId> ensure_current_owner();
  void unlink_source_at(ComputationId id, const SourceRef& src);
  void unlink_sources_from(ComputationId id, size_t start_index);
  void track_source(const SourceRef& ref);
  void dispose_computation(ComputationId id);
  void mark_downstream(ComputationId id, CompState target_state);
  void update_if_necessary(ComputationId id);
  void run_computation(ComputationId id);

  std::vector<OwnerSlot> owners_;
  std::vector<uint32_t> free_owners_;

  std::vector<SignalSlot> signals_;
  std::vector<uint32_t> free_signals_;

  std::vector<CompSlot> comps_;
  std::vector<uint32_t> free_comps_;

  std::optional<OwnerId> current_owner_;
  std::optional<ComputationId> current_observer_;
  std::optional<ComputationId> lazy_owner_comp_;

  uint32_t batch_depth_ = 0;
  bool flushing_ = false;
  std::vector<ComputationId> pending_effects_;
  std::vector<ComputationId> flush_queue_;
};

}  // namespace cppsh
