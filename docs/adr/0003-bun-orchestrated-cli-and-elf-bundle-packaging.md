# Bun-orchestrated CLI and appended-TAR Bundle packaging

`cppsh` ships a TypeScript/Bun CLI (`tools/cli/cppsh.ts`) providing `dev`, `build`, `test`, and `package` subcommands, backed by the C++ runtime binary (`cppsh-host`) for QuickJS bytecode compilation, headless test execution, and running packaged apps. App packaging appends an uncompressed TAR **Bundle** (`manifest.json`, `app.qjsb`, `fonts/*`, `assets/*`) plus a fixed-size footer to a copy of the Host executable; the runtime detects the footer on `/proc/self/exe` and mounts the Bundle in memory (command-line module paths take precedence for development). The same Bundle format can be embedded at build time by C++ hosts via `cmake/CppshApp.cmake` (`cppsh_embed_app`).

## Considered Options

- **C++ CLI binary (like `nsh`'s single Rust CLI)**: Rejected because `cppsh`'s TSX compiler is a TypeScript AST transform on `Bun.build`; a C++ CLI would still have to spawn Bun for every compile while duplicating asset and manifest logic.
- **Build-time C++ array embedding only**: Works for in-repo hosts (such as ADE) but requires a C++ toolchain and recompilation to package a standalone TSX app; appending the Bundle to a prebuilt Host binary enables instant packaging without a compiler.

## Consequences

- The Bundle footer (`CPPSHPKG`, version, TAR offset/size, SHA-256) is a stable on-disk contract shared by the TS packer, CMake embedder, and C++ reader (`cppsh::Bundle`).
- Bundled assets use the `asset://<path>` scheme (and relative `./` paths against the Bundle root); bundled fonts are registered per Engine on its isolated `PangoCairoFontMap` via Fontconfig, preserving the two-thread boundary and zero global singletons.
- Passing `--desktop` (or `"desktop": true` in `cppsh.json`) additionally emits a minimal `<output>.desktop` launcher entry alongside the packaged executable.
