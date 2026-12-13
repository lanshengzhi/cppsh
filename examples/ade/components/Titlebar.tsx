import { Icon, Input, Text, View, signal, type ElementHandle } from "cppsh";
import { openFolderDialog, windowAction } from "cppsh/desktop";
import { basename } from "../hostModules";
import { ICONS } from "../icons";
import { setPikeWorkspace } from "../pike/controller";
import { isRecoveryActive, recoveryStatusLabel } from "../pike/sync";
import {
  activeThread,
  addProject,
  inspectorOpen,
  paletteOpen,
  persistPrefs,
  pikeAvailable,
  pushLog,
  renameThread,
  showToast,
  sidebarOpen,
  terminalOpen,
  theme,
  themeOverride,
  workspacePath,
} from "../store";
import { Badge, IconButton } from "../ui/primitives";
import { toggleTerminalDrawer } from "./TerminalDrawer";

export function Titlebar(props: {
  isMaximized: () => boolean;
  onToggleMaximize: () => void;
  findOpen: () => boolean;
  onToggleFind: () => void;
  telemetryLabel: () => string;
}) {
  const renaming = signal(false);
  const renameDraft = signal("");
  const renameInputRef = signal<ElementHandle | null>(null);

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

  const startRename = () => {
    const t = activeThread();
    if (!t) return;
    renameDraft.set(t.title);
    renaming.set(true);
    queueMicrotask(() => renameInputRef()?.focus());
  };

  const commitRename = () => {
    const t = activeThread();
    if (t && renameDraft().trim()) {
      renameThread(t.id, renameDraft());
    }
    renaming.set(false);
  };

  const projectName = () => {
    const t = activeThread();
    const dir = t?.projectPath || workspacePath();
    return dir ? basename(dir) : "Scratch";
  };

  return (
    <View
      style={{
        height: 44,
        flexDirection: "row",
        alignItems: "center",
        justifyContent: "space-between",
        paddingHorizontal: 10,
        backgroundColor: theme().bgTitlebar,
        borderBottomWidth: 1,
        borderBottomColor: theme().borderSubtle,
        gap: 10,
      }}
    >
      {/* Left: Sidebar Toggle + t3code Breadcrumb (Project / Thread Title) */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 6, flex: 1, overflow: "hidden" }}>
        <IconButton
          svg={ICONS.panelLeft}
          variant="ghost"
          size="sm"
          active={sidebarOpen()}
          tooltip={{ content: "Toggle sidebar (Ctrl+Shift+B)", placement: "bottom" }}
          onPress={() => {
            sidebarOpen.update((v) => !v);
            persistPrefs();
          }}
        />

        {/* Project Crumb */}
        <View
          onPress={pickWorkspace}
          tooltip={{ content: workspacePath() || "Switch workspace folder", placement: "bottom" }}
          hoverStyle={{ backgroundColor: theme().bgHover }}
          activeStyle={{ backgroundColor: theme().bgPressed }}
          style={{
            flexDirection: "row",
            alignItems: "center",
            gap: 5,
            paddingHorizontal: 7,
            paddingVertical: 4,
            borderRadius: 7,
            cursor: "pointer",
            transition: "background-color 110ms ease-out",
          }}
        >
          <Icon svg={ICONS.folder} size={13} color={theme().textMuted} />
          <Text
            numberOfLines={1}
            ellipsizeMode="middle"
            style={{ fontSize: 12.5, fontWeight: 500, color: theme().textSecondary, maxWidth: 150 }}
          >
            {projectName()}
          </Text>
        </View>

        <Text style={{ fontSize: 12, color: theme().textTertiary }}>/</Text>

        {/* Thread Title Crumb (click to rename inline) */}
        <If when={!renaming()}>
          <View
            onPress={startRename}
            tooltip={{ content: "Click to rename thread", placement: "bottom" }}
            hoverStyle={{ backgroundColor: theme().bgHover }}
            style={{
              flexDirection: "row",
              alignItems: "center",
              paddingHorizontal: 7,
              paddingVertical: 4,
              borderRadius: 7,
              cursor: "pointer",
              maxWidth: 340,
              transition: "background-color 110ms ease-out",
            }}
          >
            <Text
              numberOfLines={1}
              ellipsizeMode="tail"
              style={{ fontSize: 12.5, fontWeight: 600, color: theme().text }}
            >
              {activeThread()?.title ?? "New Thread"}
            </Text>
          </View>
        </If>
        <If when={renaming()}>
          <Input
            ref={renameInputRef}
            value={renameDraft()}
            onChangeText={renameDraft.set}
            onBlur={commitRename}
            onKeyDown={(ev) => {
              if (ev.key === "Enter") {
                ev.preventDefault();
                commitRename();
              } else if (ev.key === "Escape") {
                ev.preventDefault();
                renaming.set(false);
              }
            }}
            caretColor={theme().caret}
            selectionColor={theme().selection}
            style={{
              width: 240,
              fontSize: 12.5,
              fontWeight: 600,
              color: theme().text,
              backgroundColor: theme().bgCard,
              borderWidth: 1,
              borderColor: theme().borderFocus,
              borderRadius: 6,
              paddingHorizontal: 7,
              paddingVertical: 3,
            }}
          />
        </If>

        <If when={Boolean(activeThread()?.branch)}>
          <Badge
            tone={activeThread()?.checkoutKind === "worktree" ? "accent" : "neutral"}
            icon={activeThread()?.checkoutKind === "worktree" ? ICONS.worktree : ICONS.gitBranch}
            label={`${activeThread()?.branch ?? ""}${activeThread()?.checkoutKind === "worktree" ? " · wt" : ""}`}
          />
        </If>

        <If when={isRecoveryActive(activeThread()?.recovery)}>
          <Badge
            tone="warning"
            icon={ICONS.refresh}
            label={recoveryStatusLabel(activeThread()?.recovery)}
          />
        </If>
      </View>

      {/* Right: Quiet Telemetry + Icon-only Controls + Window Actions */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 4 }}>
        <If when={props.telemetryLabel().length > 0}>
          <Text
            style={{
              fontSize: 11,
              fontVariant: "tabular-nums",
              color: theme().textMuted,
              marginRight: 6,
            }}
          >
            {props.telemetryLabel()}
          </Text>
        </If>

        <IconButton
          svg={ICONS.search}
          variant="ghost"
          size="sm"
          active={props.findOpen()}
          tooltip={{ content: "Find in thread (Ctrl+F)", placement: "bottom" }}
          onPress={props.onToggleFind}
        />

        <IconButton
          svg={ICONS.spark}
          variant="ghost"
          size="sm"
          tooltip={{ content: "Command palette (Ctrl+K)", placement: "bottom" }}
          onPress={() => paletteOpen.set(true)}
        />

        <IconButton
          svg={ICONS.terminal}
          variant="ghost"
          size="sm"
          active={terminalOpen()}
          tooltip={{ content: "Toggle terminal (Ctrl+J)", placement: "bottom" }}
          onPress={toggleTerminalDrawer}
        />

        <IconButton
          svg={ICONS.panelRight}
          variant="ghost"
          size="sm"
          active={inspectorOpen()}
          tooltip={{ content: "Toggle diff & files panel (Ctrl+B)", placement: "bottom" }}
          onPress={() => {
            inspectorOpen.update((v) => !v);
            persistPrefs();
          }}
        />

        <IconButton
          svg={theme().mode === "dark" ? ICONS.sun : ICONS.moon}
          variant="ghost"
          size="sm"
          tooltip={{
            content: theme().mode === "dark" ? "Switch to light theme" : "Switch to dark theme",
            placement: "bottom",
          }}
          onPress={toggleTheme}
        />

        <View
          style={{
            width: 1,
            height: 14,
            backgroundColor: theme().borderSubtle,
            marginHorizontal: 4,
          }}
        />

        <IconButton
          svg={ICONS.minimize}
          size="sm"
          iconSize={12}
          tooltip={{ content: "Minimize", placement: "bottom" }}
          onPress={() => windowAction("minimize")}
        />
        <IconButton
          svg={ICONS.maximize}
          size="sm"
          iconSize={12}
          tooltip={{ content: props.isMaximized() ? "Restore" : "Maximize", placement: "bottom" }}
          onPress={props.onToggleMaximize}
        />
        <IconButton
          svg={ICONS.close}
          size="sm"
          iconSize={12}
          variant="danger"
          tooltip={{ content: "Close window", placement: "bottom" }}
          onPress={() => windowAction("close")}
        />
      </View>
    </View>
  );
}
