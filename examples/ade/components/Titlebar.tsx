import { Icon, Text, View } from "cppsh";
import { openFolderDialog, windowAction } from "cppsh/desktop";
import { basename } from "../hostModules";
import { ICONS } from "../icons";
import { setPikeWorkspace } from "../pike/controller";
import {
  activeThread,
  addProject,
  inspectorOpen,
  paletteOpen,
  persistPrefs,
  pikeAvailable,
  pikeDaemonStatus,
  pikeError,
  pushLog,
  showToast,
  terminalOpen,
  theme,
  themeOverride,
  transportMode,
  workspacePath,
  wsConnected,
} from "../store";
import { toggleTerminalDrawer } from "./TerminalDrawer";
import { toggleTransportMode } from "../transport";
import { Badge, IconButton, Kbd } from "../ui/primitives";

export function Titlebar(props: { isMaximized: () => boolean; onToggleMaximize: () => void }) {
  const pickWorkspace = () => {
    void openFolderDialog({
      title: "Select Project Workspace",
      defaultPath: workspacePath() || undefined,
    })
      .then((paths) => {
        if (paths && paths.length > 0) {
          addProject(paths[0]);
          if (pikeAvailable()) {
            void setPikeWorkspace(paths[0]);
          } else {
            persistPrefs();
          }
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
          hoverStyle={{ backgroundColor: theme().bgHover, borderColor: theme().borderHover }}
          activeStyle={{ backgroundColor: theme().bgPressed }}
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
            {workspacePath() ? basename(workspacePath()) : "Scratch"}
          </Text>
        </View>

        <If when={Boolean(activeThread()?.branch)}>
          <Badge
            tone={activeThread()?.checkoutKind === "worktree" ? "accent" : "neutral"}
            icon={activeThread()?.checkoutKind === "worktree" ? ICONS.worktree : ICONS.gitBranch}
            label={`${activeThread()?.branch ?? ""}${activeThread()?.checkoutKind === "worktree" ? " (worktree)" : ""}`}
          />
        </If>
      </View>

      {/* Center: Command Palette + Transport Toggle */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 8 }}>
        <View
          onPress={() => paletteOpen.set(true)}
          hoverStyle={{ backgroundColor: theme().bgHover, borderColor: theme().borderHover }}
          activeStyle={{ backgroundColor: theme().bgPressed }}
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
          <Kbd label="Ctrl+K" />
        </View>

        <View
          onPress={toggleTransportMode}
          hoverStyle={{
            backgroundColor:
              transportMode() === "pike"
                ? pikeDaemonStatus()?.running
                  ? theme().successSoftHover
                  : theme().dangerSoftHover
                : transportMode() === "live"
                  ? wsConnected()
                    ? theme().successSoftHover
                    : theme().warningSoftHover
                  : theme().accentSoftHover,
          }}
          style={{
            flexDirection: "row",
            alignItems: "center",
            gap: 6,
            paddingHorizontal: 10,
            paddingVertical: 4,
            borderRadius: 999,
            backgroundColor:
              transportMode() === "pike"
                ? pikeDaemonStatus()?.running
                  ? theme().successSoft
                  : theme().dangerSoft
                : transportMode() === "live"
                  ? wsConnected()
                    ? theme().successSoft
                    : theme().warningSoft
                  : theme().accentSoft,
            borderWidth: 1,
            borderColor:
              transportMode() === "pike"
                ? pikeDaemonStatus()?.running
                  ? theme().success
                  : theme().danger
                : transportMode() === "live"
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
              transportMode() === "pike"
                ? pikeDaemonStatus()?.running
                  ? theme().success
                  : theme().danger
                : transportMode() === "live"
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
                transportMode() === "pike"
                  ? pikeDaemonStatus()?.running
                    ? theme().success
                    : theme().danger
                  : transportMode() === "live"
                    ? wsConnected()
                      ? theme().success
                      : theme().warning
                    : theme().accentText,
            }}
          >
            {transportMode() === "pike"
              ? pikeDaemonStatus()?.running
                ? `Pike ${pikeDaemonStatus()?.managed ? "Daemon" : "External"}`
                : `Pike Error`
              : transportMode() === "live"
                ? wsConnected()
                  ? "Live WS+SSE"
                  : "Live (Offline)"
                : pikeError()
                  ? "Simulator (Pike offline)"
                  : "Simulator"}
          </Text>
        </View>
      </View>

      {/* Right: Theme, Right Panel, Native Window Actions */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
        <IconButton
          svg={theme().mode === "dark" ? ICONS.sun : ICONS.moon}
          variant="surface"
          size="sm"
          tooltip={{ content: theme().mode === "dark" ? "Switch to light theme" : "Switch to dark theme", placement: "bottom" }}
          onPress={toggleTheme}
        />

        <IconButton
          svg={ICONS.terminal}
          variant="surface"
          size="sm"
          active={terminalOpen()}
          tooltip={{ content: "Toggle terminal (Ctrl+J)", placement: "bottom" }}
          onPress={toggleTerminalDrawer}
        />

        <IconButton
          svg={ICONS.panelRight}
          variant="surface"
          size="sm"
          active={inspectorOpen()}
          tooltip={{ content: "Toggle inspector panel (Ctrl+B)", placement: "bottom" }}
          onPress={() => {
            inspectorOpen.update((v) => !v);
            persistPrefs();
          }}
        />

        <View style={{ width: 1, height: 16, backgroundColor: theme().border, marginHorizontal: 4 }} />

        <IconButton
          svg={ICONS.minimize}
          variant="ghost"
          size="sm"
          color={theme().textMuted}
          tooltip={{ content: "Minimize", placement: "bottom" }}
          onPress={() => void windowAction("minimize")}
        />
        <IconButton
          svg={ICONS.maximize}
          variant="ghost"
          size="sm"
          iconSize={12}
          color={props.isMaximized() ? theme().accent : theme().textMuted}
          tooltip={{ content: props.isMaximized() ? "Restore window" : "Maximize window", placement: "bottom" }}
          onPress={props.onToggleMaximize}
        />
        <IconButton
          svg={ICONS.close}
          variant="danger"
          size="sm"
          tooltip={{ content: "Close window", placement: "bottom" }}
          onPress={() => void windowAction("close")}
        />
      </View>
    </View>
  );
}
