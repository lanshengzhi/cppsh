# Headless TSX Test Driver on HeadlessEngine

TSX tests run inside QuickJS on the real C++ `HeadlessEngine` (QuickJS + Yoga + Pango shaping, no GTK window) via a native `cppsh/testing` module rather than a mocked JS DOM or an N-API/FFI bridge. `cppsh-host test <bundle>` loads a compiled test bundle, executes registered tests, and reports pass/fail counts. `compile.ts --test` aliases `"bun:test"` to `"cppsh/testing"` so test files use standard `test` / `expect` imports. Element selection uses `testID` (indexed in `JsRuntime::Impl` so `Core::Node` and `MountBatch` stay unchanged) plus text and placeholder queries; `mock.module()` intercepts Host Modules in the QuickJS module loader.

## Considered Options

- **Pure Bun tests with a mocked `cppsh` module**: Fast for pure parsers (which still use `bun run *.test.ts`), but cannot verify real Yoga layout, Pango shaping, or C++ event dispatch.
- **N-API / Bun FFI binding to `HeadlessEngine`**: Rejected to avoid maintaining a native addon ABI across Bun/Node versions and sanitizer configurations.

## Consequences

- `cppsh/testing` relies on synchronous engine flushes through `JsHostServices` so queries immediately after `render()` or event helpers observe committed layout.
- Because ES modules resolve static imports before executing module bodies, tests that mock a Host Module must register `mock.module()` before dynamically importing the component under test.
- Host applications (e.g. ADE) can link `cppsh::testing` to run the same TSX test bundles against their real `NativeRegistry` implementations.
