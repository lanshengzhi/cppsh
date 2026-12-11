# cppsh

Modern C++23 + QuickJS-ng + Yoga + GTK 4/GSK/Pango dynamic native UI framework for Linux, inspired by Native Shell (`nsh`).

## Architecture

```text
TSX Source ──(Bun + TS AST compiler)──▶ Single ES Module or QJSB Bytecode (template/clone + cppsh:rt)
                                                │
════════════════════ Engine Thread (C++23) ═════▼═══════════════════════════════
  cppsh-js (QuickJS-ng)   • Native modules: cppsh, cppsh/desktop, cppsh:rt, host/*
                          • Zero-alloc Solid reactive graph, Context, ErrorBoundary
                          • O(1) AtomTable style decoder, timers, cancellable fetch, Storage, Clipboard
                          • Ring-buffer virtualized <List>, env signals (windowSize/colorScheme/scaleFactor)
  cppsh-core              • Slim shadow tree, static templates, Yoga Flexbox + position:absolute + zIndex
                          • Isolated PangoCairoFontMap single-pass shaping (GlyphRun) + O(1) MeasureCache
                          • O(changed) 3-way dirty commit (0 Yoga / 0 Pango on color-only updates)
════════════════════ GTK 4 Main Thread (Linux) ═════════════════════════════════
  cppsh-platform-linux    • Embeddable CppshSurface (GtkOverlay + CppshView)
                          • Zero-layout direct GskTextNode rendering, boxShadow, rounded overflow clip
                          • Async GTask Image decoding + texture cache, hover/focus/IME controllers
                          • O(active) GdkFrameClock native Animator (0 JS per animation frame)
                          • Multi-window, Overlay, GFileMonitor hot reload, coalesced high-priority drain
```

## Prerequisites (Linux)

- C++23 compiler (`clang++` or `g++`), `cmake >= 3.28`, `ninja`, `pkg-config`
- System libraries: `gtk4 >= 4.14`, `pangocairo`, `libcurl`
- `bun` (for compiling TSX apps)
- Fetched automatically via CMake `FetchContent`: `quickjs-ng`, `yoga`, `doctest`

## Build & Test

```bash
# Debug build with ASan + UBSan + LSan
cmake --preset debug-asan
cmake --build --preset debug-asan
ctest --preset debug-asan

# Release (-O3) build & tests
cmake --preset release
cmake --build --preset release
ctest --preset release

# Run performance benchmarks (see docs/benchmarks.md for cppsh vs nsh results)
./build/release/apps/bench/cppsh-bench

# Optional: compile TSX directly to QuickJS bytecode (.qjsb)
bun run tools/compiler/compile.ts examples/counter/App.tsx -o examples/counter/dist/app.js --bytecode
./build/release/apps/host/cppsh-host examples/counter/dist/app.qjsb
```

## Examples

Install TSX compiler dependency once:

```bash
(cd tools/compiler && bun install)
```

1. **Counter** (`examples/counter/App.tsx`):
   ```bash
   bun run tools/compiler/compile.ts examples/counter/App.tsx -o examples/counter/dist/app.js
   ./build/release/apps/host/cppsh-host examples/counter/dist/app.js --watch
   ```
2. **Tasks** (`examples/tasks/App.tsx` — `Scroll`, `Input` + IME, `Image`, keyed `Each`, live hot reload):
   ```bash
   bun run tools/compiler/compile.ts examples/tasks/App.tsx -o examples/tasks/dist/app.js --watch
   ./build/release/apps/host/cppsh-host examples/tasks/dist/app.js --watch
   ```
3. **C++ Host Embedding Studio** (`apps/embed-demo` + `examples/studio/App.tsx` — host C++ modules, native `GtkScale` widget, multi-window, modal `Overlay`, `setInterval`, `Clipboard`, `fetch`):
   ```bash
   bun run tools/compiler/compile.ts examples/studio/App.tsx -o examples/studio/dist/app.js --external host/system
   ./build/release/apps/embed-demo/cppsh-embed-demo examples/studio/dist/app.js --watch
   ```
4. **10,000-Row Virtualized List & Native Animation Playground** (`examples/bench/App.tsx`):
   ```bash
   bun run tools/compiler/compile.ts examples/bench/App.tsx -o examples/bench/dist/app.js
   ./build/release/apps/host/cppsh-host examples/bench/dist/app.js
   ```
