import { Clipboard, Icon, Scroll, Text, View } from "cppsh";
import { ICONS } from "../icons";
import {
  activeThreadId,
  contextMenu,
  createNewThread,
  deleteThread,
  showToast,
  sidebarWidth,
  sortedThreads,
  theme,
  togglePinThread,
} from "../store";
import type { Thread } from "../types";

function statusColor(status: Thread["status"]): string {
  const t = theme();
  if (status === "streaming") return t.accent;
  if (status === "done") return t.success;
  if (status === "error") return t.danger;
  return t.textMuted;
}

export function Sidebar() {
  const openThreadMenu = (thread: Thread, clientX: number, clientY: number) => {
    contextMenu.set({
      x: clientX,
      y: clientY,
      title: thread.id,
      actions: [
        {
          id: "pin",
          label: thread.pinned ? "Unpin Thread" : "Pin Thread",
          onSelect: () => togglePinThread(thread.id),
        },
        {
          id: "copy-id",
          label: "Copy Thread ID",
          onSelect: () => {
            void Clipboard.writeText(thread.id).then(() => showToast(`Copied ${thread.id}`));
          },
        },
        {
          id: "delete",
          label: "Delete Thread",
          danger: true,
          onSelect: () => deleteThread(thread.id),
        },
      ],
    });
  };

  return (
    <View
      style={{
        width: sidebarWidth(),
        backgroundColor: theme().bgSidebar,
        borderRightWidth: 1,
        borderRightColor: theme().borderSubtle,
        flexDirection: "column",
      }}
    >
      {/* Header */}
      <View
        style={{
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          paddingHorizontal: 12,
          paddingVertical: 10,
          borderBottomWidth: 1,
          borderBottomColor: theme().borderSubtle,
        }}
      >
        <Text
          style={{
            fontSize: 11,
            fontWeight: "bold",
            color: theme().textMuted,
            letterSpacing: 0.8,
          }}
        >
          THREADS ({sortedThreads().length})
        </Text>
        <View
          onPress={() => createNewThread()}
          style={{
            flexDirection: "row",
            alignItems: "center",
            gap: 4,
            paddingHorizontal: 8,
            paddingVertical: 4,
            borderRadius: 6,
            backgroundColor: theme().accentSoft,
            cursor: "pointer",
          }}
        >
          <Icon svg={ICONS.plus} size={12} color={theme().accentText} />
          <Text style={{ fontSize: 11, fontWeight: 600, color: theme().accentText }}>New</Text>
        </View>
      </View>

      {/* Thread List */}
      <Scroll style={{ flex: 1, padding: 8, gap: 4 }}>
        <Each of={sortedThreads()} key={(t) => t.id}>
          {(item) => {
            const isSelected = () => item().id === activeThreadId();
            return (
              <View
                onPress={() => activeThreadId.set(item().id)}
                onContextMenu={(ev) => openThreadMenu(item(), ev.clientX, ev.clientY)}
                style={{
                  paddingHorizontal: 10,
                  paddingVertical: 9,
                  borderRadius: 8,
                  backgroundColor: isSelected() ? theme().bgActive : "transparent",
                  borderLeftWidth: isSelected() ? 3 : 0,
                  borderLeftColor: theme().accent,
                  gap: 4,
                  cursor: "pointer",
                }}
              >
                <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
                  <Icon
                    svg={
                      item().status === "done"
                        ? ICONS.check
                        : item().status === "error"
                          ? ICONS.alert
                          : ICONS.spark
                    }
                    size={12}
                    color={statusColor(item().status)}
                  />
                  <Text
                    numberOfLines={1}
                    ellipsizeMode="tail"
                    style={{
                      flex: 1,
                      fontSize: 13,
                      fontWeight: isSelected() ? 600 : 400,
                      color: isSelected() ? theme().text : theme().textSecondary,
                    }}
                  >
                    {item().title}
                  </Text>
                  <If when={item().pinned}>
                    <Icon svg={ICONS.pin} size={11} color={theme().warning} />
                  </If>
                </View>

                <View
                  style={{
                    flexDirection: "row",
                    alignItems: "center",
                    justifyContent: "space-between",
                    gap: 6,
                  }}
                >
                  <View style={{ flexDirection: "row", alignItems: "center", gap: 4, flex: 1 }}>
                    <Icon svg={ICONS.gitBranch} size={11} color={theme().textMuted} />
                    <Text
                      numberOfLines={1}
                      ellipsizeMode="middle"
                      style={{ fontSize: 11, color: theme().textMuted, flex: 1 }}
                    >
                      {item().branch}
                    </Text>
                  </View>
                  <Text style={{ fontSize: 10, color: theme().textMuted }}>{item().updatedAt}</Text>
                </View>
              </View>
            );
          }}
        </Each>
      </Scroll>

      {/* Footer Hint */}
      <View
        style={{
          paddingHorizontal: 12,
          paddingVertical: 8,
          borderTopWidth: 1,
          borderTopColor: theme().borderSubtle,
        }}
      >
        <Text style={{ fontSize: 11, color: theme().textMuted }}>
          Right-click thread · Drag edge to resize
        </Text>
      </View>
    </View>
  );
}
