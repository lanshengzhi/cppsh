# cppsh

A native UI runtime designed to serve as the desktop client foundation for an **ADE** while remaining domain-agnostic and reusable across **Host** applications.

## Language

**ADE**:
An Agentic Development Environment—a control plane for orchestrating, observing, and reviewing multiple coding agents across workspaces, sessions, diffs, and terminals.
_Avoid_: IDE, AI editor

**Engine**:
An isolated **cppsh** runtime instance that owns a script execution context, reactive graph, layout tree, and text shaping pipeline, and drives one or more **Surfaces**.
_Avoid_: VM, runtime thread, app instance

**Host**:
The native application that embeds **cppsh**, owns domain-specific or privileged capabilities, and exposes them to the UI layer as **Host Modules** and **Native Widgets**.
_Avoid_: Shell, backend, daemon

**Host Module**:
A domain-specific API surface registered by a **Host** and imported by UI code to invoke native or privileged operations outside the core runtime.
_Avoid_: Plugin API, bridge, FFI binding

**Native Widget**:
A platform-native control (such as an embedded terminal) supplied by a **Host** and composed directly inside a **cppsh** layout tree.
_Avoid_: Custom view, plugin view, webview

**Surface**:
An embeddable native viewport managed by **cppsh** that renders a reactive UI tree inside a **Host** window or pane.
_Avoid_: Canvas, frame, webview

**Bundle**:
The packaged application payload—containing a compiled **cppsh** module, manifest, fonts, and static assets—that a **Host** loads and executes.
_Avoid_: Archive, package blob

**Test Driver**:
The headless **cppsh** harness that executes TSX tests against a real **Engine** without creating native windows.
_Avoid_: DOM mock, browser emulator
