# Custom-drawn rich text and multiline input over GtkTextView

Rich inline text (`<Text>` / `<Span>`), block/container text selection, and multiline `<Input>` (ADE prompt composer) will be implemented on `cppsh`'s single-pass Pango + GSK rendering pipeline and `GtkIMContext`, rather than wrapping GTK's `GtkTextView`. This preserves the single-pass text invariant (shaping on the **Engine** thread, direct `GskTextNode` rendering on the GTK main thread) and gives full control over rounded borders, transparency, auto-grow Yoga layout, cursor geometry queries (for `@`/`/` completion popups), and key interception (`Enter` vs `Shift+Enter`).

## Considered Options

- **Wrap `GtkTextView` as a native widget**: Gives mature editing, undo/redo, and accessibility out of the box, but breaks uniform GSK styling/clipping, introduces GTK widget layering friction inside `CppshView`, and moves text layout onto the GTK main thread.

## Consequences

- `cppsh` owns cursor navigation, selection, undo/redo, and IME preedit rendering for multiline `<Input>`.
- Text selection is intentionally scoped to individual `<Text>` blocks or explicit `<Selectable>` containers rather than arbitrary cross-layout browser-style DOM selection.
