# Keep cppsh a domain-agnostic runtime for ADE hosts

`cppsh` targets **ADE** clients (multi-agent control planes such as Mira and T3 Code) as its primary driving workload, but stays strictly domain-agnostic: it will not embed agent protocols, PTY/terminal emulation, Git/worktree management, or a WebView. Instead, the **Host** supplies domain and privileged capabilities through **Host Modules** (`host/*`) and heavy specialized views (such as embedded terminals) through **Native Widgets** (`<Native>`), while `cppsh` owns the general-purpose native UI runtime, real-time transport (`WebSocket` / streaming `fetch` / UDS), and desktop primitives.

## Considered Options

- **ADE-specific shell with built-in agent/PTY/Git modules**: Faster for one specific ADE, but couples the runtime to a single agent protocol and bloats core maintenance.
- **Hybrid WebView (WebKitGTK) for rich/heavy views**: Eases Markdown/diff/terminal reuse, but sacrifices `cppsh`'s sub-millisecond update budget, low memory footprint, and unified native rendering.

## Consequences

- `cppsh` core must be strong enough to render streaming Markdown, syntax-highlighted code, diffs, and large variable-height timelines natively without falling back to a WebView.
- `Engine` and `Surface` must remain free of global singletons so a **Host** can later isolate untrusted plugins or agent-generated UIs in separate **Engine** instances with restricted **Host Module** allowlists.
