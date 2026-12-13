import { computed, View } from "cppsh";
import { theme } from "../store";
import type { ChatMessage } from "../types";

interface MinimapTick {
  id: string;
  msgIndex: number;
  isUser: boolean;
  preview: string;
}

const MAX_TICKS = 24;

function summarizeMessage(m: ChatMessage, idx: number): string {
  const role = m.role === "user" ? "You" : m.author || "Assistant";
  const raw = (m.content || m.proposedPlan?.title || m.userBash?.command || "")
    .replace(/\s+/g, " ")
    .trim();
  const snippet = raw.length > 72 ? `${raw.slice(0, 72)}…` : raw || "(attachment / tool step)";
  return `#${idx + 1} · ${role}: ${snippet}`;
}

/**
 * t3code-inspired right-edge timeline minimap.
 * Displays compact turn ticks for long threads (>= 6 messages), highlights the
 * current scroll position, shows hover previews via native delayed tooltips,
 * and smoothly scrolls to any clicked turn.
 */
export function TimelineMinimap(props: {
  messages: () => ChatMessage[];
  scrollRatio: () => number;
  onJumpToIndex: (index: number) => void;
}) {
  const ticks = computed<MinimapTick[]>(() => {
    const msgs = props.messages();
    if (msgs.length < 6) return [];

    // Prefer user + assistant messages; evenly sample if very long (> MAX_TICKS)
    const relevant: Array<{ msg: ChatMessage; idx: number }> = [];
    for (let i = 0; i < msgs.length; i++) {
      if (msgs[i].role === "user" || msgs[i].role === "assistant") {
        relevant.push({ msg: msgs[i], idx: i });
      }
    }
    if (relevant.length < 4) return [];

    const sampled: Array<{ msg: ChatMessage; idx: number }> = [];
    if (relevant.length <= MAX_TICKS) {
      sampled.push(...relevant);
    } else {
      const step = (relevant.length - 1) / (MAX_TICKS - 1);
      for (let k = 0; k < MAX_TICKS; k++) {
        sampled.push(relevant[Math.round(k * step)]);
      }
    }

    return sampled.map(({ msg, idx }) => ({
      id: `${msg.id}:${idx}`,
      msgIndex: idx,
      isUser: msg.role === "user",
      preview: summarizeMessage(msg, idx),
    }));
  });

  const activeTickIdx = computed<number>(() => {
    const list = ticks();
    if (list.length === 0) return -1;
    const r = Math.max(0, Math.min(1, props.scrollRatio()));
    return Math.round(r * (list.length - 1));
  });

  return (
    <If when={ticks().length > 0}>
      <View
        style={{
          position: "absolute",
          right: 12,
          top: 32,
          bottom: 32,
          justifyContent: "center",
          alignItems: "flex-end",
          zIndex: 8,
          gap: 3,
        }}
      >
        <Each of={ticks()} key={(t) => t.id}>
          {(tick, idx) => {
            const isCurrent = () => idx() === activeTickIdx();
            return (
              <View
                onPress={() => props.onJumpToIndex(tick().msgIndex)}
                tooltip={{ content: tick().preview, placement: "left", delay: 180 }}
                hoverStyle={{
                  backgroundColor: theme().accent,
                  opacity: 1,
                }}
                style={{
                  paddingVertical: 3,
                  paddingHorizontal: 4,
                  alignItems: "flex-end",
                  justifyContent: "center",
                  borderRadius: 4,
                  cursor: "pointer",
                  transition: "background-color 110ms ease-out",
                }}
              >
                <View
                  style={{
                    width: isCurrent() ? 18 : tick().isUser ? 14 : 8,
                    height: isCurrent() ? 3.5 : 2.5,
                    borderRadius: 2,
                    backgroundColor: isCurrent()
                      ? theme().accent
                      : tick().isUser
                        ? theme().textSecondary
                        : theme().textTertiary,
                    opacity: isCurrent() ? 1 : tick().isUser ? 0.65 : 0.4,
                    transition: "background-color 120ms ease-out, opacity 120ms ease-out",
                  }}
                />
              </View>
            );
          }}
        </Each>
      </View>
    </If>
  );
}
