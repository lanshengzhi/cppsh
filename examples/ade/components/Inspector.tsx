import { Icon, Scroll, Selection, Text, View } from "cppsh";
import { notify, openExternal, saveFileDialog } from "cppsh/desktop";
import { ICONS } from "../icons";
import {
  activeThread,
  inspectorWidth,
  pushLog,
  showToast,
  theme,
  transportLogs,
} from "../store";

function channelColor(ch: "ws" | "sse" | "sim" | "desktop"): string {
  const t = theme();
  if (ch === "ws") return t.success;
  if (ch === "sse") return t.accent;
  if (ch === "desktop") return t.warning;
  return t.textMuted;
}

export function Inspector() {
  const copySelection = () => {
    const sel = Selection.getText();
    if (!sel) {
      showToast("Drag across message text first to select");
      return;
    }
    void Selection.copy().then(() => {
      pushLog("desktop", `Copied ${sel.length} selected chars via Selection.copy()`);
      showToast(`Copied selection (${sel.length} chars)`);
    });
  };

  const exportTranscript = () => {
    const t = activeThread();
    if (!t) return;
    void saveFileDialog({
      title: "Export ADE Transcript",
      defaultName: `${t.id}-transcript.md`,
      filters: [{ name: "Markdown", extensions: ["md"] }],
    })
      .then((targetPath) => {
        if (!targetPath) return;
        pushLog("desktop", `Selected export destination: ${targetPath}`);
        showToast(`Export path chosen: ${targetPath.slice(targetPath.lastIndexOf("/") + 1)}`);
      })
      .catch((err: unknown) => showToast(`Save dialog failed: ${String(err)}`));
  };

  const sendTestNotification = () => {
    void notify({
      title: "cppsh ADE Workbench",
      body: `Active thread: ${activeThread()?.title ?? "None"}`,
      priority: "normal",
    })
      .then(() => {
        pushLog("desktop", "Dispatched desktop notification via cppsh/desktop");
        showToast("Desktop notification sent");
      })
      .catch((err: unknown) => showToast(`Notify failed: ${String(err)}`));
  };

  const openDocs = () => {
    void openExternal("https://github.com/lanshengzhi/cppsh")
      .then(() => pushLog("desktop", "Opened https://github.com/lanshengzhi/cppsh via openExternal"))
      .catch((err: unknown) => showToast(`openExternal failed: ${String(err)}`));
  };

  return (
    <View
      style={{
        width: inspectorWidth(),
        backgroundColor: theme().bgInspector,
        borderLeftWidth: 1,
        borderLeftColor: theme().borderSubtle,
        flexDirection: "column",
      }}
    >
      {/* Header */}
      <View
        style={{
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
          INSPECTOR & TRANSPORT
        </Text>
      </View>

      <Scroll style={{ flex: 1, padding: 12, gap: 14 }}>
        {/* Changed Files */}
        <View style={{ gap: 6 }}>
          <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().textSecondary }}>
            Changed Files ({activeThread()?.changedFiles.length ?? 0})
          </Text>
          <If
            when={(activeThread()?.changedFiles.length ?? 0) > 0}
            else={
              <Text style={{ fontSize: 11, fontStyle: "italic", color: theme().textMuted }}>
                No file diffs recorded in this thread yet.
              </Text>
            }
          >
            <View style={{ gap: 6 }}>
              <Each of={activeThread()?.changedFiles ?? []} key={(f) => f.path}>
                {(file) => (
                  <View
                    style={{
                      padding: 8,
                      borderRadius: 7,
                      backgroundColor: theme().bgCard,
                      borderWidth: 1,
                      borderColor: theme().borderSubtle,
                      gap: 4,
                    }}
                  >
                    <View
                      style={{
                        flexDirection: "row",
                        alignItems: "center",
                        justifyContent: "space-between",
                        gap: 6,
                      }}
                    >
                      <Text
                        numberOfLines={1}
                        ellipsizeMode="start"
                        style={{
                          fontSize: 11,
                          fontFamily: "monospace",
                          color: theme().text,
                          flex: 1,
                        }}
                      >
                        {file().path}
                      </Text>
                      <View style={{ flexDirection: "row", gap: 4 }}>
                        <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().success }}>
                          +{file().additions}
                        </Text>
                        <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().danger }}>
                          -{file().deletions}
                        </Text>
                      </View>
                    </View>
                  </View>
                )}
              </Each>
            </View>
          </If>
        </View>

        {/* Desktop Primitives Actions */}
        <View style={{ gap: 6 }}>
          <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().textSecondary }}>
            Desktop OS Actions
          </Text>
          <View style={{ gap: 6 }}>
            <View
              onPress={copySelection}
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 8,
                paddingHorizontal: 10,
                paddingVertical: 7,
                borderRadius: 7,
                backgroundColor: theme().bgCard,
                borderWidth: 1,
                borderColor: theme().borderSubtle,
                cursor: "pointer",
              }}
            >
              <Icon svg={ICONS.copy} size={13} color={theme().accent} />
              <Text style={{ fontSize: 12, color: theme().text }}>Copy Active Selection</Text>
            </View>

            <View
              onPress={exportTranscript}
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 8,
                paddingHorizontal: 10,
                paddingVertical: 7,
                borderRadius: 7,
                backgroundColor: theme().bgCard,
                borderWidth: 1,
                borderColor: theme().borderSubtle,
                cursor: "pointer",
              }}
            >
              <Icon svg={ICONS.download} size={13} color={theme().success} />
              <Text style={{ fontSize: 12, color: theme().text }}>Export Transcript (Save Dialog)</Text>
            </View>

            <View
              onPress={sendTestNotification}
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 8,
                paddingHorizontal: 10,
                paddingVertical: 7,
                borderRadius: 7,
                backgroundColor: theme().bgCard,
                borderWidth: 1,
                borderColor: theme().borderSubtle,
                cursor: "pointer",
              }}
            >
              <Icon svg={ICONS.bell} size={13} color={theme().warning} />
              <Text style={{ fontSize: 12, color: theme().text }}>Send Desktop Notification</Text>
            </View>

            <View
              onPress={openDocs}
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 8,
                paddingHorizontal: 10,
                paddingVertical: 7,
                borderRadius: 7,
                backgroundColor: theme().bgCard,
                borderWidth: 1,
                borderColor: theme().borderSubtle,
                cursor: "pointer",
              }}
            >
              <Icon svg={ICONS.externalLink} size={13} color={theme().textSecondary} />
              <Text style={{ fontSize: 12, color: theme().text }}>Open cppsh Repo</Text>
            </View>
          </View>
        </View>

        {/* Live Transport Event Log */}
        <View style={{ gap: 6 }}>
          <Text style={{ fontSize: 11, fontWeight: "bold", color: theme().textSecondary }}>
            Transport & Event Log
          </Text>
          <View style={{ gap: 5 }}>
            <Each of={transportLogs()} key={(e) => e.id}>
              {(entry) => (
                <View
                  style={{
                    paddingHorizontal: 8,
                    paddingVertical: 6,
                    borderRadius: 6,
                    backgroundColor: theme().bgCode,
                    borderLeftWidth: 2,
                    borderLeftColor: channelColor(entry().channel),
                    gap: 2,
                  }}
                >
                  <View style={{ flexDirection: "row", justifyContent: "space-between", gap: 6 }}>
                    <Text
                      style={{
                        fontSize: 10,
                        fontWeight: "bold",
                        color: channelColor(entry().channel),
                      }}
                    >
                      {entry().channel.toUpperCase()}
                    </Text>
                    <Text style={{ fontSize: 10, color: theme().textMuted }}>{entry().time}</Text>
                  </View>
                  <Text
                    numberOfLines={2}
                    ellipsizeMode="tail"
                    style={{ fontSize: 11, color: theme().textSecondary }}
                  >
                    {entry().summary}
                  </Text>
                </View>
              )}
            </Each>
          </View>
        </View>
      </Scroll>
    </View>
  );
}
