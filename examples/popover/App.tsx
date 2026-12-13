import {
  If,
  mount,
  Popover,
  Selectable,
  type SelectionChangeEvent,
  signal,
  Span,
  Text,
  View,
} from "cppsh";
import { type ElementHandle, Window, popupMenu } from "cppsh/desktop";

function App() {
  const menuOpen = signal(false);
  const helpOpen = signal(false);
  const anchor = signal<ElementHandle | null>(null);
  const disabled = signal(false);
  const selection = signal<SelectionChangeEvent | null>(null);

  return (
    <Window id="main" title="cppsh popover & state styles" width={460} height={340}>
      <View style={{ flex: 1, backgroundColor: "#f6f8fa", padding: 24, gap: 16 }}>
        <Text style={{ fontSize: 20, fontWeight: "bold", color: "#1f2328" }}>
          Native State Styles, Popover & Span Press
        </Text>

        <View style={{ flexDirection: "row", gap: 10, alignItems: "center" }}>
          <View
            ref={anchor}
            focusable
            disabled={disabled()}
            onPress={() => menuOpen.update((v) => !v)}
            hoverStyle={{ backgroundColor: "#e8edf2", borderColor: "#8c959f" }}
            activeStyle={{ backgroundColor: "#d0d7de" }}
            focusStyle={{ borderColor: "#0969da" }}
            disabledStyle={{ opacity: 0.45 }}
            style={{
              paddingHorizontal: 14,
              paddingVertical: 8,
              borderRadius: 8,
              borderWidth: 1,
              borderColor: "#d0d7de",
              backgroundColor: "#ffffff",
              cursor: "pointer",
            }}
          >
            <Text style={{ fontSize: 14, color: "#1f2328" }}>Open Popup Menu</Text>
          </View>

          <View
            onPress={() => disabled.update((v) => !v)}
            hoverStyle={{ backgroundColor: "#ffebe9" }}
            style={{ paddingHorizontal: 12, paddingVertical: 8, borderRadius: 8 }}
          >
            <Text style={{ fontSize: 13, color: "#cf222e" }}>
              {disabled() ? "Enable" : "Disable"} trigger
            </Text>
          </View>
        </View>

        <If when={menuOpen()}>
          <Popover
            anchor={anchor()}
            placement="bottom-start"
            offset={6}
            onDismiss={() => menuOpen.set(false)}
            style={{ backgroundColor: "#ffffff", borderRadius: 8, borderWidth: 1, borderColor: "#d0d7de", padding: 6, gap: 2, boxShadow: "0 6px 20px rgba(0,0,0,0.12)" }}
          >
            <View
              onPress={() => {
                menuOpen.set(false);
                popupMenu({
                  anchor: anchor(),
                  items: [
                    { id: "new", label: "New Window", shortcut: "Ctrl+N", onSelect: () => helpOpen.set(true) },
                    { type: "separator" },
                    { id: "mode", label: "Plan Mode", checked: true, onSelect: () => {} },
                    { id: "more", label: "More", submenu: [{ id: "about", label: "About", onSelect: () => helpOpen.set(true) }] },
                  ],
                });
              }}
              hoverStyle={{ backgroundColor: "#f3f4f6" }}
              style={{ paddingHorizontal: 10, paddingVertical: 7, borderRadius: 5 }}
            >
              <Text style={{ fontSize: 13, color: "#1f2328" }}>Show GtkPopoverMenu…</Text>
            </View>
            <View
              onPress={() => {
                menuOpen.set(false);
                helpOpen.set(true);
              }}
              hoverStyle={{ backgroundColor: "#f3f4f6" }}
              style={{ paddingHorizontal: 10, paddingVertical: 7, borderRadius: 5 }}
            >
              <Text style={{ fontSize: 13, color: "#1f2328" }}>About inline spans</Text>
            </View>
          </Popover>
        </If>

        <If when={helpOpen()}>
          <Popover
            anchor={anchor()}
            placement="right-start"
            offset={10}
            onDismiss={() => helpOpen.set(false)}
            style={{ width: 240, backgroundColor: "#1f2328", borderRadius: 8, padding: 12 }}
          >
            <Text style={{ fontSize: 13, lineHeight: 20, color: "#f0f3f6" }}>
              Click the{" "}
              <Span
                onPress={() => helpOpen.set(false)}
                hoverStyle={{ color: "#79c0ff" }}
                style={{ color: "#58a6ff", backgroundColor: "#1f6feb33", borderRadius: 4, paddingHorizontal: 4 }}
              >
                inline link
              </Span>{" "}
              to dismiss this popover.
            </Text>
          </Popover>
        </If>

        <View style={{ gap: 8, marginTop: 8 }}>
          <Selectable
            selectionColor="#0969da33"
            onSelectionChange={(ev) => selection.set(ev.text ? ev : null)}
          >
            <Text style={{ fontSize: 14, lineHeight: 22, color: "#24292f" }}>
              Drag to select this sentence and inspect its live viewport bounds below.
            </Text>
          </Selectable>
          <Text style={{ fontSize: 12, color: "#656d76" }}>
            {selection()
              ? `Selected: "${selection()!.text}" @ (${Math.round(selection()!.bounds?.x ?? 0)}, ${Math.round(selection()!.bounds?.y ?? 0)})`
              : "No text selected"}
          </Text>
        </View>
      </View>
    </Window>
  );
}

mount(() => <App />);
