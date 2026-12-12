import { Icon, Text, View } from "cppsh";
import { openFolderDialog, windowAction } from "cppsh/desktop";
import { ICONS } from "../icons";
import {
  inspectorOpen,
  paletteOpen,
  persistPrefs,
  pushLog,
  showToast,
  theme,
  themeOverride,
  transportMode,
  workspacePath,
  wsConnected,
} from "../store";
import { toggleTransportMode } from "../transport";

function basename(p: string): string {
  const trimmed = p.replace(/\/+$/, "");
  const idx = trimmed.lastIndexOf("/");
  return idx >= 0 ? trimmed.slice(idx + 1) : trimmed || p;
}

export function Titlebar(props: { isMaximized: () => boolean; onToggleMaximize: () => void }) {
  const pickWorkspace = () => {
    void openFolderDialog({
      title: "Select Workspace Folder",
      defaultPath: workspacePath(),
    })
      .then((paths) => {
        if (paths && paths.length > 0) {
          workspacePath.set(paths[0]);
          persistPrefs();
          pushLog("desktop", `Workspace switched to ${paths[0]}`);
          showToast(`Workspace: ${basename(paths[0])}`);
        }
      })
      .catch((err: unknown) => {
        showToast(`Folder dialog unavailable: ${String(err)}`);
      });
  };

  const toggleTheme = () => {
    const next = theme().mode === "dark" ? "light" : "dark";
    themeOverride.set(next);
    persistPrefs();
  };

  return (
    <View
      style={{
        height: 40,
        flexDirection: "row",
        alignItems: "center",
        justifyContent: "space-between",
        paddingHorizontal: 12,
        backgroundColor: theme().bgTitlebar,
        borderBottomWidth: 1,
        borderBottomColor: theme().borderSubtle,
      }}
    >
      {/* Left: Brand + Workspace Picker */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 10 }}>
        <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
          <Icon svg={ICONS.spark} size={15} color={theme().accent} />
          <Text
            style={{
              fontSize: 13,
              fontWeight: "bold",
              color: theme().text,
              letterSpacing: 0.4,
            }}
          >
            cppsh ADE
          </Text>
        </View>

        <View
          onPress={pickWorkspace}
          style={{
            flexDirection: "row",
            alignItems: "center",
            gap: 6,
            paddingHorizontal: 9,
            paddingVertical: 4,
            borderRadius: 6,
            backgroundColor: theme().bgCard,
            borderWidth: 1,
            borderColor: theme().border,
            cursor: "pointer",
          }}
        >
          <Icon svg={ICONS.folder} size={13} color={theme().textMuted} />
          <Text
            numberOfLines={1}
            ellipsizeMode="middle"
            style={{ fontSize: 12, color: theme().textSecondary, maxWidth: 150 }}
          >
            {basename(workspacePath())}
          </Text>
        </View>
      </View>

      {/* Center: Command Palette + Transport Toggle */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 8 }}>
        <View
          onPress={() => paletteOpen.set(true)}
          style={{
            flexDirection: "row",
            alignItems: "center",
            gap: 8,
            paddingHorizontal: 12,
            paddingVertical: 4,
            borderRadius: 6,
            backgroundColor: theme().bgCard,
            borderWidth: 1,
            borderColor: theme().border,
            cursor: "pointer",
          }}
        >
          <Icon svg={ICONS.search} size={13} color={theme().textMuted} />
          <Text style={{ fontSize: 12, color: theme().textMuted }}>Command Palette...</Text>
          <Text
            style={{
              fontSize: 10,
              color: theme().textSecondary,
              backgroundColor: theme().bgHover,
              paddingHorizontal: 5,
              paddingVertical: 1,
              borderRadius: 4,
            }}
          >
            Ctrl+K
          </Text>
        </View>

        <View
          onPress={toggleTransportMode}
          style={{
            flexDirection: "row",
            alignItems: "center",
            gap: 6,
            paddingHorizontal: 10,
            paddingVertical: 4,
            borderRadius: 999,
            backgroundColor:
              transportMode() === "live"
                ? wsConnected()
                  ? theme().successSoft
                  : theme().warningSoft
                : theme().accentSoft,
            borderWidth: 1,
            borderColor:
              transportMode() === "live"
                ? wsConnected()
                  ? theme().success
                  : theme().warning
                : theme().accent,
            cursor: "pointer",
          }}
        >
          <Icon
            svg={ICONS.wifi}
            size={12}
            color={
              transportMode() === "live"
                ? wsConnected()
                  ? theme().success
                  : theme().warning
                : theme().accentText
            }
          />
          <Text
            style={{
              fontSize: 11,
              fontWeight: 600,
              color:
                transportMode() === "live"
                  ? wsConnected()
                    ? theme().success
                    : theme().warning
                  : theme().accentText,
            }}
          >
            {transportMode() === "live"
              ? wsConnected()
                ? "Live WS+SSE"
                : "Live (Offline)"
              : "Simulator"}
          </Text>
        </View>
      </View>

      {/* Right: Theme, Inspector, Native Window Actions */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
        <View
          onPress={toggleTheme}
          style={{
            padding: 6,
            borderRadius: 6,
            backgroundColor: theme().bgCard,
            borderWidth: 1,
            borderColor: theme().borderSubtle,
            cursor: "pointer",
          }}
        >
          <Icon
            svg={theme().mode === "dark" ? ICONS.sun : ICONS.moon}
            size={13}
            color={theme().textSecondary}
          />
        </View>

        <View
          onPress={() => {
            inspectorOpen.update((v) => !v);
            persistPrefs();
          }}
          style={{
            padding: 6,
            borderRadius: 6,
            backgroundColor: inspectorOpen() ? theme().accentSoft : theme().bgCard,
            borderWidth: 1,
            borderColor: inspectorOpen() ? theme().accent : theme().borderSubtle,
            cursor: "pointer",
          }}
        >
          <Icon
            svg={ICONS.panelRight}
            size={13}
            color={inspectorOpen() ? theme().accentText : theme().textSecondary}
          />
        </View>

        <View style={{ width: 1, height: 16, backgroundColor: theme().border, marginHorizontal: 4 }} />

        <View
          onPress={() => void windowAction("minimize")}
          style={{ padding: 6, borderRadius: 5, cursor: "pointer" }}
        >
          <Icon svg={ICONS.minimize} size={13} color={theme().textMuted} />
        </View>
        <View
          onPress={props.onToggleMaximize}
          style={{ padding: 6, borderRadius: 5, cursor: "pointer" }}
        >
          <Icon
            svg={ICONS.maximize}
            size={12}
            color={props.isMaximized() ? theme().accent : theme().textMuted}
          />
        </View>
        <View
          onPress={() => void windowAction("close")}
          style={{ padding: 6, borderRadius: 5, cursor: "pointer" }}
        >
          <Icon svg={ICONS.close} size={13} color={theme().danger} />
        </View>
      </View>
    </View>
  );
}
