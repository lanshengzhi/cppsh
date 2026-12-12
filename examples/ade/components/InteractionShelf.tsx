import { Icon, Input, Scroll, signal, Text, View } from "cppsh";
import { ICONS } from "../icons";
import {
  respondToPikeApproval,
  respondToPikeMcpAuthRefresh,
  respondToPikeMcpElicitation,
  respondToPikeQuestion,
} from "../pike/controller";
import type {
  PikeInteractionWire,
  PikeStructuredQuestionAnswerWire,
  PikeStructuredQuestionWire,
} from "../pike/protocol";
import { activeThread, theme } from "../store";

function ActionButton(props: {
  label: string;
  tone?: "accent" | "success" | "danger" | "muted";
  onPress: () => void;
}) {
  const bg = () => {
    const t = theme();
    if (props.tone === "success") return t.successSoft;
    if (props.tone === "danger") return t.dangerSoft;
    if (props.tone === "muted") return t.bgCardAlt;
    return t.accentSoft;
  };
  const fg = () => {
    const t = theme();
    if (props.tone === "success") return t.success;
    if (props.tone === "danger") return t.danger;
    if (props.tone === "muted") return t.textSecondary;
    return t.accentText;
  };
  const border = () => {
    const t = theme();
    if (props.tone === "success") return t.success;
    if (props.tone === "danger") return t.danger;
    if (props.tone === "muted") return t.borderSubtle;
    return t.accent;
  };
  return (
    <View
      onPress={props.onPress}
      style={{
        paddingHorizontal: 10,
        paddingVertical: 5,
        borderRadius: 6,
        backgroundColor: bg(),
        borderWidth: 1,
        borderColor: border(),
        cursor: "pointer",
      }}
    >
      <Text style={{ fontSize: 11, fontWeight: 600, color: fg() }}>{props.label}</Text>
    </View>
  );
}

function ToolApprovalCard(props: { interaction: PikeInteractionWire }) {
  const showFeedback = signal(false);
  const feedback = signal("");
  const p = () => props.interaction.payload as Record<string, unknown>;
  const toolName = () => String(p().tool_name ?? "tool");
  const command = () =>
    typeof p().command === "string" ? String(p().command) : String(p().arguments_json ?? "");
  const grants = () =>
    Array.isArray(p().proposed_session_grants)
      ? (p().proposed_session_grants as unknown[])
      : [];
  const outsidePaths = () =>
    Array.isArray(p().outside_root_paths) ? (p().outside_root_paths as string[]) : [];

  return (
    <View
      style={{
        padding: 11,
        borderRadius: 9,
        backgroundColor: theme().bgCard,
        borderWidth: 1,
        borderColor: theme().warning,
        borderLeftWidth: 3,
        gap: 7,
      }}
    >
      <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
        <Icon svg={ICONS.alert} size={13} color={theme().warning} />
        <Text style={{ fontSize: 12, fontWeight: "bold", color: theme().text }}>
          Approval required · {toolName()}
        </Text>
        <Text style={{ fontSize: 10, color: theme().textMuted, flex: 1 }} numberOfLines={1}>
          {String(p().category ?? "")}
        </Text>
      </View>

      <If when={Boolean(p().reason)}>
        <Text style={{ fontSize: 11, color: theme().textSecondary }}>{String(p().reason)}</Text>
      </If>

      <Text
        selectable={true}
        selectionColor={theme().selection}
        style={{
          fontFamily: "monospace",
          fontSize: 11,
          lineHeight: 16,
          color: theme().textSecondary,
          backgroundColor: theme().bgCode,
          padding: 7,
          borderRadius: 5,
        }}
      >
        {command()}
      </Text>

      <If when={outsidePaths().length > 0}>
        <Text style={{ fontSize: 11, color: theme().danger }}>
          Touches outside workspace: {outsidePaths().join(", ")}
        </Text>
      </If>

      <If when={showFeedback()}>
        <Input
          value={feedback()}
          onChangeText={feedback.set}
          placeholder="Optional feedback for the agent (why decline / what to change)..."
          placeholderTextColor={theme().textMuted}
          style={{
            fontSize: 12,
            color: theme().text,
            backgroundColor: theme().bgCode,
            paddingHorizontal: 8,
            paddingVertical: 6,
            borderRadius: 5,
            borderWidth: 1,
            borderColor: theme().border,
          }}
        />
      </If>

      <View style={{ flexDirection: "row", alignItems: "center", gap: 6, flexWrap: "wrap" }}>
        <ActionButton
          label="Accept"
          tone="success"
          onPress={() => void respondToPikeApproval(props.interaction, "accept")}
        />
        <If when={grants().length > 0}>
          <ActionButton
            label="Accept for Session"
            tone="accent"
            onPress={() => void respondToPikeApproval(props.interaction, "accept_for_session")}
          />
        </If>
        <ActionButton
          label={showFeedback() ? "Confirm Decline" : "Decline"}
          tone="danger"
          onPress={() => {
            if (!showFeedback()) {
              showFeedback.set(true);
              return;
            }
            void respondToPikeApproval(props.interaction, "decline", {
              feedback: feedback(),
            });
          }}
        />
        <ActionButton
          label="Cancel Run"
          tone="muted"
          onPress={() => void respondToPikeApproval(props.interaction, "cancel")}
        />
      </View>
    </View>
  );
}

function QuestionItem(props: {
  question: PikeStructuredQuestionWire;
  selected: () => string[];
  custom: () => string;
  onToggle: (value: string) => void;
  onCustom: (v: string) => void;
}) {
  return (
    <View style={{ gap: 5 }}>
      <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
        <Text style={{ fontSize: 10, fontWeight: "bold", color: theme().accentText }}>
          {props.question.header}
        </Text>
        <If when={Boolean(props.question.required)}>
          <Text style={{ fontSize: 10, color: theme().warning }}>* required</Text>
        </If>
      </View>
      <Text style={{ fontSize: 12, color: theme().text }}>{props.question.question}</Text>
      <If when={(props.question.options?.length ?? 0) > 0}>
        <View style={{ flexDirection: "row", flexWrap: "wrap", gap: 6 }}>
          <Each of={props.question.options ?? []} key={(o) => o.label}>
            {(opt) => {
              const val = () => opt().value ?? opt().label;
              const active = () => props.selected().includes(val());
              return (
                <View
                  onPress={() => props.onToggle(val())}
                  style={{
                    paddingHorizontal: 9,
                    paddingVertical: 5,
                    borderRadius: 6,
                    backgroundColor: active() ? theme().accentSoft : theme().bgCardAlt,
                    borderWidth: 1,
                    borderColor: active() ? theme().accent : theme().borderSubtle,
                    cursor: "pointer",
                    gap: 1,
                  }}
                >
                  <Text
                    style={{
                      fontSize: 11,
                      fontWeight: active() ? 600 : 400,
                      color: active() ? theme().accentText : theme().text,
                    }}
                  >
                    {opt().label}
                  </Text>
                  <If when={opt().description.length > 0}>
                    <Text style={{ fontSize: 10, color: theme().textMuted }}>
                      {opt().description}
                    </Text>
                  </If>
                </View>
              );
            }}
          </Each>
        </View>
      </If>
      <If when={props.question.allow_custom_answer !== false}>
        <Input
          value={props.custom()}
          onChangeText={props.onCustom}
          placeholder="Or type a custom answer..."
          placeholderTextColor={theme().textMuted}
          style={{
            fontSize: 12,
            color: theme().text,
            backgroundColor: theme().bgCode,
            paddingHorizontal: 8,
            paddingVertical: 5,
            borderRadius: 5,
            borderWidth: 1,
            borderColor: theme().border,
          }}
        />
      </If>
    </View>
  );
}

function StructuredQuestionCard(props: { interaction: PikeInteractionWire }) {
  const questions = () =>
    ((props.interaction.payload as Record<string, unknown>).questions ??
      []) as PikeStructuredQuestionWire[];
  const selected = signal<Record<string, string[]>>({});
  const custom = signal<Record<string, string>>({});
  const didInit = signal(false);
  if (!didInit()) {
    didInit.set(true);
    const initSel: Record<string, string[]> = {};
    for (const q of questions()) {
      if (q.initial_answer) {
        initSel[q.id] = Array.isArray(q.initial_answer) ? [...q.initial_answer] : [q.initial_answer];
      }
    }
    selected.set(initSel);
  }

  const toggle = (q: PikeStructuredQuestionWire, value: string) => {
    selected.update((prev) => {
      const cur = prev[q.id] ?? [];
      const next = q.multi_select
        ? cur.includes(value)
          ? cur.filter((v) => v !== value)
          : [...cur, value]
        : [value];
      return { ...prev, [q.id]: next };
    });
  };

  const submit = () => {
    const answers: PikeStructuredQuestionAnswerWire[] = questions().map((q) => {
      const customText = (custom()[q.id] ?? "").trim();
      const sel = selected()[q.id] ?? [];
      return {
        question_id: q.id,
        selected_values: customText ? [] : sel,
        ...(customText ? { custom_text: customText } : {}),
      };
    });
    void respondToPikeQuestion(props.interaction, answers);
  };

  return (
    <View
      style={{
        padding: 11,
        borderRadius: 9,
        backgroundColor: theme().bgCard,
        borderWidth: 1,
        borderColor: theme().accent,
        borderLeftWidth: 3,
        gap: 9,
      }}
    >
      <View style={{ flexDirection: "row", alignItems: "center", gap: 6 }}>
        <Icon svg={ICONS.spark} size={13} color={theme().accent} />
        <Text style={{ fontSize: 12, fontWeight: "bold", color: theme().text }}>
          Agent question (ask_user)
        </Text>
      </View>
      <Each of={questions()} key={(q) => q.id}>
        {(q) => (
          <QuestionItem
            question={q()}
            selected={() => selected()[q().id] ?? []}
            custom={() => custom()[q().id] ?? ""}
            onToggle={(v) => toggle(q(), v)}
            onCustom={(v) => custom.update((prev) => ({ ...prev, [q().id]: v }))}
          />
        )}
      </Each>
      <View style={{ flexDirection: "row", gap: 6 }}>
        <ActionButton label="Submit Answer" tone="accent" onPress={submit} />
        <ActionButton
          label="Cancel"
          tone="muted"
          onPress={() => void respondToPikeQuestion(props.interaction, null)}
        />
      </View>
    </View>
  );
}

function McpElicitationCard(props: { interaction: PikeInteractionWire }) {
  const contentJson = signal("");
  const p = () => props.interaction.payload as Record<string, unknown>;
  return (
    <View
      style={{
        padding: 11,
        borderRadius: 9,
        backgroundColor: theme().bgCard,
        borderWidth: 1,
        borderColor: theme().accent,
        borderLeftWidth: 3,
        gap: 7,
      }}
    >
      <Text style={{ fontSize: 12, fontWeight: "bold", color: theme().text }}>
        MCP Elicitation · {String(p().server_name ?? "server")}
      </Text>
      <Text style={{ fontSize: 12, color: theme().textSecondary }}>
        {String(p().message ?? "MCP server requests input")}
      </Text>
      <If when={Boolean(p().requested_schema_json)}>
        <Text style={{ fontSize: 10, fontFamily: "monospace", color: theme().textMuted }}>
          Schema: {String(p().requested_schema_json)}
        </Text>
        <Input
          value={contentJson()}
          onChangeText={contentJson.set}
          placeholder='Optional JSON content, e.g. {"confirm":true}'
          placeholderTextColor={theme().textMuted}
          style={{
            fontSize: 11,
            fontFamily: "monospace",
            color: theme().text,
            backgroundColor: theme().bgCode,
            paddingHorizontal: 8,
            paddingVertical: 5,
            borderRadius: 5,
            borderWidth: 1,
            borderColor: theme().border,
          }}
        />
      </If>
      <View style={{ flexDirection: "row", gap: 6 }}>
        <ActionButton
          label="Accept"
          tone="success"
          onPress={() =>
            void respondToPikeMcpElicitation(props.interaction, "accept", contentJson())
          }
        />
        <ActionButton
          label="Decline"
          tone="danger"
          onPress={() => void respondToPikeMcpElicitation(props.interaction, "decline")}
        />
        <ActionButton
          label="Cancel"
          tone="muted"
          onPress={() => void respondToPikeMcpElicitation(props.interaction, "cancel")}
        />
      </View>
    </View>
  );
}

function McpAuthRefreshCard(props: { interaction: PikeInteractionWire }) {
  const headersJson = signal("{}");
  const p = () => props.interaction.payload as Record<string, unknown>;
  return (
    <View
      style={{
        padding: 11,
        borderRadius: 9,
        backgroundColor: theme().bgCard,
        borderWidth: 1,
        borderColor: theme().warning,
        borderLeftWidth: 3,
        gap: 7,
      }}
    >
      <Text style={{ fontSize: 12, fontWeight: "bold", color: theme().text }}>
        MCP Auth Refresh · {String(p().server_name ?? "server")} (HTTP {String(p().http_status ?? 401)})
      </Text>
      <Input
        value={headersJson()}
        onChangeText={headersJson.set}
        placeholder='Refreshed headers JSON, e.g. {"Authorization":"Bearer ..."}'
        placeholderTextColor={theme().textMuted}
        style={{
          fontSize: 11,
          fontFamily: "monospace",
          color: theme().text,
          backgroundColor: theme().bgCode,
          paddingHorizontal: 8,
          paddingVertical: 5,
          borderRadius: 5,
          borderWidth: 1,
          borderColor: theme().border,
        }}
      />
      <View style={{ flexDirection: "row", gap: 6 }}>
        <ActionButton
          label="Submit Refreshed Auth"
          tone="accent"
          onPress={() => void respondToPikeMcpAuthRefresh(props.interaction, true, headersJson())}
        />
        <ActionButton
          label="Cancel"
          tone="muted"
          onPress={() => void respondToPikeMcpAuthRefresh(props.interaction, false)}
        />
      </View>
    </View>
  );
}

export function InteractionShelf() {
  const interactions = () => activeThread()?.pendingInteractions ?? [];
  return (
    <If when={interactions().length > 0}>
      <View
        style={{
          paddingHorizontal: 16,
          paddingTop: 6,
          paddingBottom: 2,
          gap: 8,
        }}
      >
        <Scroll style={{ maxHeight: 320, gap: 8 }}>
          <Each of={interactions()} key={(i) => i.interaction_id}>
            {(it) => {
              const kind = () => it().kind;
              if (kind() === "tool_approval") return <ToolApprovalCard interaction={it()} />;
              if (kind() === "structured_question") {
                return <StructuredQuestionCard interaction={it()} />;
              }
              if (kind() === "mcp_elicitation") return <McpElicitationCard interaction={it()} />;
              if (kind() === "mcp_auth_refresh") return <McpAuthRefreshCard interaction={it()} />;
              return (
                <View
                  style={{
                    padding: 10,
                    borderRadius: 8,
                    backgroundColor: theme().bgCard,
                    borderWidth: 1,
                    borderColor: theme().border,
                    gap: 6,
                  }}
                >
                  <Text style={{ fontSize: 12, color: theme().text }}>
                    Interaction: {kind()}
                  </Text>
                  <ActionButton
                    label="Cancel"
                    tone="muted"
                    onPress={() =>
                      void respondToPikeQuestion(it(), null)
                    }
                  />
                </View>
              );
            }}
          </Each>
        </Scroll>
      </View>
    </If>
  );
}
