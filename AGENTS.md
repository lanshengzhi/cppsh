# AGENTS.md

`cppsh` is a C++23 + QuickJS-ng + Meta Yoga + GTK 4/GSK/Pango native UI runtime (a lean, high-throughput C++ subset inspired by Native Shell / `nsh`).

## Context pointers

- `types/cppsh.d.ts` — public JS/TSX API contract; update whenever adding or changing `cppsh`, `cppsh/desktop`, or JSX props.
- `tools/compiler/compile.ts` — TSX lowering, static `template`/`clone` hoisting, and `--bytecode` (`QJSB`) emission; read when changing `cppsh:rt` ops or JSX semantics.
- `examples/ade/` — flagship multi-agent ADE workbench example (plus optional `examples/ade/server.ts` WS+SSE mock server); consult and keep compiling/passing smoke checks when changing Spec #1 UI, desktop, or transport APIs.
- `docs/benchmarks.md` — same-machine `cppsh` vs `nsh` baselines and reproduction commands; read before and after touching hot paths (`Core::commit`, `ReactiveGraph`, `Animator`, `PangoTextEngine`, `CppshView`, `AtomTable`, `<List>`).
- `../nsh/` *(optional local checkout)* — reference runtime and benchmark target; consult if present when checking feature parity or reproducing comparative numbers.

## Architectural invariants

### Two-thread boundary
- **Engine thread** exclusively owns QuickJS (`JsRuntime`), the Yoga shadow tree (`Core`), isolated Pango shaping (`PangoTextEngine` with its own `PangoCairoFontMap`), timers, and `HttpWorkerPool`.
- **GTK 4 main thread** exclusively owns `CppshSurface`, `CppshView`, `Animator` (`GdkFrameClock`), and GTK widgets.
- Cross the boundary solely via immutable `MountBatch` (Engine → GTK, coalesced at `G_PRIORITY_HIGH_IDLE`) and the `Engine::Command` inbox (GTK → Engine).

### Single-pass text pipeline
- Shape text once on the Engine thread into plain `GlyphRun`s using the pooled `PangoLayout` ring and color-agnostic `MeasureCache`/`ShapedCache` (`libs/platform-linux/src/pango_text.cpp`).
- Build and cache `GskTextNode`s directly from `GlyphRun`s on the GTK main thread via `MainFontCache` (`libs/platform-linux/src/cppsh_view.cpp`), keeping Pango layout off the main thread.
- Route color-only text updates through `TextEngine::recolor()` so they skip both Yoga layout and Pango shaping.

### Incremental `Core::commit()`
- Classify style changes along three independent channels in `libs/core/src/core.cpp`: layout (`layout_equals`), visual (`ViewStyle`), and text metrics (`text_metrics_equal`). Visual-only and color-only updates bypass Yoga layout and full-tree traversal via `dirty_nodes_` / `dirty_texts_`.
- Call `YGNodeMarkDirty` exclusively on leaf Yoga nodes with custom measure functions (`Tag::Text`, `Tag::Input`).
- Keep `Core::Node` slim; place element-specific cold state in on-demand `ExtraData` (`TextExtra`, `ScrollExtra`, `InputExtra`, `ImageExtra`, `OverlayExtra`, `WindowExtra`, `NativeExtra`, `SelectableExtra`), and keep native interaction state styles (`hover`/`active`/`focus`/`disabled`) in the separate `Core::Node::interaction` (`InteractionExtra`) sidecar so they do not collide with tag-specific `ExtraData` and visual-only transitions stay on the `dirty_nodes_` / `dirty_texts_` fast path without entering QuickJS.

### QuickJS ownership, `AtomTable`, and `NodeId` recycling
- Retain every C++-held `JSValue` in `JsRuntime::Impl::retained` or `signal_values` (traced by `gc_root_mark`), and release handles in `graph.on_cleanup(...)` so owner disposal frees all JS state (`libs/js/src/runtime_impl.hpp`).
- Intern every hot JS property name once in `libs/js/src/atoms.hpp` and free it in `AtomTable::destroy(ctx)` before `JS_FreeContext`.
- Recycle destroyed `NodeId`s via `pending_free_node_ids`, flushed into `free_node_ids` only inside `JsRuntime::take_ops()` so an ID is never reused within the same turn. Track both elements and `TextFragment`s (`kTextFragmentTag`) in `node_tags` so `destroy_node_subtree()` is strictly idempotent.

### Main-thread responsiveness and GTK lifetime
- Guard every GTK/GLib signal handler, idle callback, and `GTask` callback with `GWeakRef` or `std::weak_ptr<State>` (`libs/platform-linux/src/linux_app.cpp`, `cppsh_view.cpp`) so window and surface teardown succeed in any order.
- Decode images off-thread with `GTask` into `MainTextureCache`, and execute HTTP requests on the bounded, cancellable `HttpWorkerPool` (`CURLOPT_XFERINFOFUNCTION`) joined cleanly on `Engine::stop()`.

## Verification gates

Run every applicable gate before finishing:

1. **Static checks** (every TS or C++ change):
   ```bash
   ./tools/check.sh
   ```
   Runs `tsc --noEmit` on `tools/`, `clang-format --dry-run --Werror` on new C++ files, and `clang-tidy` (analyzer/bugprone/nullptr checks as errors) on changed C++ files.
2. **Sanitizer + Release suites** (every C++ change):
   ```bash
   cmake --build --preset debug-asan && ctest --preset debug-asan --output-on-failure
   cmake --build --preset release && ctest --preset release --output-on-failure
   ```
   Both presets must pass with zero warnings, zero ASan/UBSan findings, and zero LSan leaks.
2. **Performance gate** (any hot-path change):
   ```bash
   ./build/release/apps/bench/cppsh-bench
   ```
   Verify all metrics remain at or better than `docs/benchmarks.md`.
3. **Compiler / API lockstep** (any `cppsh:rt` op or public JS API change): update `types/cppsh.d.ts` and `tools/compiler/compile.ts`, and recompile affected `examples/*/App.tsx` bundles with `bun run tools/compiler/compile.ts`.
4. **GTK smoke check** (any `libs/platform-linux` change): launch `./build/release/apps/host/cppsh-host` on an example and confirm clean startup and teardown with zero GLib criticals or warnings.

## Agent skills

### Issue tracker

Issues and specs are tracked in GitHub Issues (`lanshengzhi/cppsh`) via the `gh` CLI. See `docs/agents/issue-tracker.md`.

### Triage labels

Uses the default five canonical triage labels (`needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`). See `docs/agents/triage-labels.md`.

### Domain docs

Single-context layout (`GLOSSARY.md` and `docs/adr/` at repo root, created lazily). See `docs/agents/domain.md`.
