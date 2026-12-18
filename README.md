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

## Performance Highlights

Measured on Linux x86_64 (Intel Core i5-8300H, Release `-O3 -flto=thin`). Full methodology and same-machine `cppsh` vs `nsh` comparison: [`docs/benchmarks.md`](docs/benchmarks.md).

| Metric | `cppsh` |
|---|---:|
| Stripped host binary | **1.9 MB** |
| Counter tap (headless / real Pango shaping) | **6.3 µs** / **27.8 µs** |
| Color-only style update (0 Yoga, 0 Pango) | **1.1 µs** |
| 10,000-row `<List>` 1-row scroll (headless / warm Pango) | **19.0 µs** / **39.5 µs** |
| 1-node update in 12,000-node tree | **1.1 µs** |
| 200 active native animated nodes @ 60 Hz | **6.5 µs** |

## Prerequisites (Linux)

- C++23 compiler (`clang++` required by CMake presets; pass `-DCMAKE_CXX_COMPILER=g++` if using GCC), `cmake >= 3.28`, `ninja`, `pkg-config`
- System libraries: `gtk4 >= 4.14`, `pangocairo`, `libcurl`
- `bun` (for compiling TSX apps)
- Fetched automatically via CMake `FetchContent`: `quickjs-ng`, `yoga`, `doctest`

## Build & Test

```bash
# Debug build with ASan + UBSan + LSan
cmake --preset debug-asan
cmake --build --preset debug-asan
ctest --preset debug-asan

# Release (-O3 + ThinLTO) build & tests
cmake --preset release
cmake --build --preset release
ctest --preset release

# Run performance benchmarks (see docs/benchmarks.md for cppsh vs nsh results)
./build/release/apps/bench/cppsh-bench

# Run headless TSX tests (real QuickJS + Yoga + Pango, no GTK window)
bun run tools/cli/cppsh.ts test examples/counter/App.test.tsx

# Package a standalone single-file ELF (embeds QJSB + manifest + fonts/assets)
bun run tools/cli/cppsh.ts package examples/counter/App.tsx --out /tmp/counter-app
/tmp/counter-app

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
5. **ADE Workbench** (`examples/ade/App.tsx` — flagship multi-agent desktop workbench exercising all Spec #1 primitives: custom titlebar, resizable split panes with pointer capture, `<Icon>`, `<Span>` rich text & diffs, `<Selectable>` text selection/copy, variable-height `<List stickToBottom />`, multiline `<Input>` composer with `getCaretRect()` `@`/`/` completions, `Ctrl+K` modal focus-trapped `<Overlay>`, `cppsh/desktop` dialogs/drag-drop/notifications/clipboard images, `WebSocket` + streaming `fetch`/SSE + `AbortController`):
   ```bash
   bun run tools/compiler/compile.ts examples/ade/App.tsx -o examples/ade/dist/app.js
   ./build/release/apps/host/cppsh-host examples/ade/dist/app.js --watch

   # Optional: run the zero-dependency local mock server and click "Simulator" → "Live WS+SSE" in the titlebar
   bun examples/ade/server.ts
   ```
6. **Native State Styles, Anchored Popover, Popup Menus & Inline Span Press** (`examples/popover/App.tsx` — zero-JS `hoverStyle`/`activeStyle`/`focusStyle`/`disabledStyle`, flipping `<Popover>`, `popupMenu` with submenus/checkmarks, `<Selectable onSelectionChange>`, and inline `<Span onPress>` with pill backgrounds):
   ```bash
   bun run tools/compiler/compile.ts examples/popover/App.tsx -o examples/popover/dist/app.js
   ./build/release/apps/host/cppsh-host examples/popover/dist/app.js --watch
   ```
7. **DevTools Element Inspector** (toggle with `F12` or `Ctrl+Shift+I` in any `cppsh-host` / `cppsh dev` window, or launch with `--inspect`; hover to highlight the content/margin box, click to inspect layout, computed styles, and hierarchy; dump the tree as JSON headlessly with `--dump-tree`):
   ```bash
   ./build/release/apps/host/cppsh-host examples/counter/dist/app.qjsb --inspect
   ./build/release/apps/host/cppsh-host examples/counter/dist/app.qjsb --dump-tree --width 360 --height 640
   ```
