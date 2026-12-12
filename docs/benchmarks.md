# cppsh Performance Benchmarks (`cppsh` vs `nsh`)

All numbers below were measured on the **same machine** under Release + ThinLTO builds:

- **Hardware**: Intel Core i5-8300H (4C/8T @ 2.30 GHz), Linux x86_64
- **cppsh**: C++23 (`clang++ 23.1.5`, `-O3 -flto=thin -fvisibility=hidden`), QuickJS-ng v0.18.0, Meta Yoga v3.2.2, Pango 1.58.2, GTK 4.24.2
- **nsh**: `../nsh` v0.9.0 (`rustc 1.100.1`, `--release`, `CARGO_PROFILE_RELEASE_LTO=thin CARGO_PROFILE_RELEASE_CODEGEN_UNITS=8`)

---

## 1. Head-to-Head Comparison (`cppsh` vs `nsh`, Same Machine)

Values are medians across 3 runs (`./build/release/apps/bench/cppsh-bench` vs `../nsh/target/release/nsh test ... --trace`).

| Workload | `nsh` v0.9.0 (Rust) | `cppsh` Before (M4) | `cppsh` After (Optimized) | `cppsh` vs `nsh` |
|---|---:|---:|---:|---:|
| **Stripped Binary Size** | 43.7 MB (runtime) / 120 MB (CLI) | 2.0 MB | **1.9 MB** (2.2 MB unstripped) | **23×–63× smaller** |
| **Counter First Commit** (headless, bytecode) | 166.0 µs *(commit only)* | — | **102.2 µs** *(full load + eval + commit)* | **1.6× faster** |
| **Counter Tap** (headless, full JS turn) | 57.5 µs *(commit 45.0 µs)* | 81.1 µs *(Pango)* | **6.3 µs** *(headless)* / **27.8 µs** *(real Pango)* | **9.1× faster** *(headless)* / **2.1× faster** *(real Pango)* |
| **Color-Only Style Tap** (0 Yoga, 0 Pango) | — | ~64.0 µs | **1.1 µs** *(real Pango recolor)* | **~58× faster** vs before |
| **Virtualized List Mount** (10k rows / 100k table) | 17,874 µs *(874 nodes)* | 41,800 µs *(cold Pango)* | **7,055 µs** *(headless)* / **15,325 µs** *(warm Pango)* | **2.5× faster** *(headless)* |
| **Virtualized Scroll 1-Row Rebind** (full turn) | 478.0 µs *(commit 145.0 µs)* | 468.6 µs *(Pango)* | **19.0 µs** *(headless)* / **39.5 µs** *(warm Pango)* | **25× faster** *(headless)* / **12× faster** *(real Pango)* |
| **Virtualized Scroll Page-Jump** (420px / 9 rows) | — | 468.6 µs *(p95 950.1 µs)* | **43.2 µs** *(headless)* / **241.0 µs** *(warm Pango)* | **2.0×–3.4× faster** vs before |
| **Large Static Tree Mount** (2,000 items, `template`/`clone`) | 213.3 ms *(21,008 nodes)* | — | **32.6 ms** *(12,002 nodes; ~57 ms @ 21k)* | **3.7×–6.5× faster** |
| **1-Node Update in Large Tree** (full turn) | 1,775 µs *(commit 1,827 µs)* | — | **1.1 µs** *(p50 0.8 µs)* | **>1,600× faster** |
| **Native Animator** (200 active nodes @ 60Hz) | — | p95 198.5 µs | **6.5 µs** *(p95 7.0 µs)* | **~30× faster** vs before |
| **ReactiveGraph Diamond Update** (10k iters) | — | 0.728 µs | **0.158 µs** | **4.6× faster** vs before |

---

## 2. ADE Workload Benchmark Gate (Spec #1)

Added in `apps/bench/src/main.cpp` (`bench_ade_workload`) as a permanent regression gate for desktop **ADE** workloads (1440×900 3-pane layout: 16-session sidebar + 1,200 heterogeneous variable-height rich inline text / code diff / tool-call rows in `<List estimatedItemHeight={72} stickToBottom={true}>` + prompt composer bar + 12-file diff inspector).

Values are medians across 3 runs under Release + ThinLTO (`./build/release/apps/bench/cppsh-bench`):

| ADE Workload (1440×900, 3 Panes, 1,200 Variable-Height Rows) | Headless (`FallbackTextEngine`) | Warm Pango (`PangoTextEngine`, real shaping) | Share of 60 Hz Budget (16.67 ms) |
|---|---:|---:|---:|
| **Initial Multi-Pane Mount** (`native_views=139`) | **2.33 ms** | **24.74 ms** | one-time startup |
| **60 Hz Streaming Tail Updates + `stickToBottom`** (120 frames) | **37.0 µs** *(p50 32.5 µs, p95 111.8 µs)* | **288.1 µs** *(p50 297.8 µs, p95 656.2 µs)* | **1.7% avg** *(3.9% p95)* |
| **Variable-Height 1-Step Scroll** (72 px, Fenwick + rich spans) | **81.3 µs** *(p50 87.7 µs, p95 120.0 µs)* | **341.0 µs** *(p50 268.1 µs, p95 747.0 µs)* | **2.0% avg** *(4.5% p95)* |
| **Variable-Height Page-Jump Scroll** (480 px, ring-buffer recycle) | **141.0 µs** *(p50 127.2 µs, p95 180.8 µs)* | **1,454.2 µs** *(p50 1,341.6 µs, p95 2,581.5 µs)* | **8.7% avg** *(15.5% p95)* |

**Post-Spec #1 hot-path regression check** (same machine, medians of 3 runs after #2–#13 + review optimizations: opt-in selection geometry, zero-copy `ShapedEntry`, per-slot `PangoLayout` state caching, and single-line LTR fast path):
- `ReactiveGraph` diamond: **0.155 µs** *(baseline 0.158 µs)*
- Counter tap: **6.8 µs** headless *(p50 6.4 µs)* / **24.8 µs** real Pango *(p50 22.5 µs; baseline 6.3 µs / 27.8 µs)*; color-only Pango recolor: **1.2 µs** *(p50 1.1 µs; baseline 1.1 µs)*
- Fixed-height `<List>` 10k rows: mount **5,684 µs** headless / **13,851 µs** warm Pango *(baseline 7,055 µs / 15,325 µs)*, 1-row scroll **18.2 µs** headless *(p50 17.7 µs)* / **39.3 µs** warm Pango *(p50 38.9 µs; baseline 19.0 µs / 39.5 µs)*, page-jump **44.7 µs** headless *(p50 42.8 µs)* / **213.1 µs** warm Pango *(p50 202.7 µs; baseline 43.2 µs / 241.0 µs)*
- 1-node update in 10k-node tree: **1.0 µs** *(p50 0.9 µs; baseline 1.1 µs)*
- Native `Animator` 200 active nodes @ 60 Hz: **6.4 µs** *(p95 6.7 µs; baseline 6.5 µs, p95 7.0 µs)*
- Stripped `cppsh-host` binary size with full ADE foundation (`librsvg`, `libcurl` WS/SSE, Web globals, `DesktopServices`, variable-height `<List>`): **2.7 MB** *(3.2 MB unstripped; still 16×–44× smaller than `nsh`)*

---

## 3. Key Architectural Optimizations Behind the Speedup

1. **Pre-interned `JSAtom` O(1) Style Decoder (`libs/js/src/atoms.hpp`, `protocol.cpp`)**
   - Replaced 42 hardcoded `JS_GetPropertyStr()` lookups per style object with a flat array-indexed `JSAtom -> StyleKey` lookup iterating only own present keys, with zero-allocation `std::string_view` parsing and single-pass `Animated` extraction.
2. **Static Subtree Hoisting (`template` / `clone`) & QJSB Bytecode (`tools/compiler/compile.ts`, `libs/js/src/runtime.cpp`)**
   - Pure `<View>` / `<Text>` subtrees are hoisted to module-level `template([...])` blueprints decoded once in C++ and instantiated via a single `OpCreateTemplate`.
   - `--bytecode` / `--emit-bytecode` precompiles ES modules into QuickJS bytecode (`QJSB`) to skip JS parsing at startup (`182 µs -> 102 µs`).
3. **Incremental O(Changed) `Core::commit()` (`libs/core/src/core.cpp`)**
   - 3-way dirty classification (`layout_equals`, `ViewStyle`, `text_metrics_equal`, `color`): visual/color-only updates bypass Yoga and Pango completely (`1.1 µs`).
   - Dirty node/text queues + Yoga `YGNodeGetHasNewLayout` subtree pruning turn single-node updates inside a 12,000-node tree into **0.8–1.1 µs**.
   - Slim `Core::Node` with cold element-specific props moved into on-demand `ExtraData`, zero-heap-alloc `YGNode` measure context, O(1) Yoga append, and O(N) initial child mounting.
4. **Single-Pass Engine-Thread Pango Shaping -> Direct `GskTextNode` (`pango_text.cpp`, `cppsh_view.cpp`)**
   - Engine thread shapes text once using a 64-slot `PangoLayout` ring, color-agnostic O(1) `MeasureCache` + `ShapedCache`, and zero-AttrList single-span fast path.
   - Emits plain `GlyphRun` data; GTK main thread builds & caches `GskTextNode`s directly via a main-thread `PangoFont` cache (**0 Pango layout on GTK main thread**).
5. **Ring-Buffer `<List>` Virtualization (`libs/js/src/runtime.cpp`)**
   - Early-exits sub-row scrolls when visible indices don't change, keeps still-visible rows in place with absolute `OpSetSlotOffset`, and recycles only newly entering slots (1-row scroll touches 1 row instead of all 20).
6. **Zero-Alloc Steady-State `ReactiveGraph` & O(Active) `Animator` (`reactive.cpp`, `animation.cpp`)**
   - `ReactiveGraph` uses `dep_cursor` fast-path re-tracking (zero unlink/relink on static dependencies), lazy `OwnerSlot` creation, and zero vector copies during signal notification.
   - `Animator` uses dense `AnimId` slots, an active-only swap-and-pop list, and O(1) stamp deduplication (`198.5 µs -> 6.5 µs`).

---

## 4. Reproducing

```bash
# Build & run cppsh benchmarks
cmake --preset release
cmake --build --preset release
./build/release/apps/bench/cppsh-bench

# Verify ASan + UBSan + LSan suite
cmake --preset debug-asan
cmake --build --preset debug-asan
ctest --preset debug-asan --output-on-failure

# Run nsh comparison on the same machine
(cd ../nsh && ./target/release/nsh test examples/counter/App.test.tsx --trace)
(cd ../nsh && ./target/release/nsh test examples/bench/link-hints/press.test.tsx --trace)
(cd ../nsh && ./target/release/nsh test examples/bench/data-table/scroll.test.tsx --trace)
```
