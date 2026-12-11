import { computed, Image, Input, mount, Scroll, signal, Text, View } from "cppsh";
import { Window } from "cppsh/desktop";

interface Task {
  id: number;
  title: string;
  done: boolean;
}

type Filter = "all" | "active" | "done";

const INITIAL_TASKS: Task[] = [
  { id: 1, title: "Build cppsh-core with Solid reactivity & Yoga", done: true },
  { id: 2, title: "Embed QuickJS-ng with zero GC leaks", done: true },
  { id: 3, title: "Render native GTK 4 + GSK + Pango views", done: true },
  { id: 4, title: "Add Scroll container with wheel & touchpad support", done: true },
  { id: 5, title: "Add native Input with full IME support (支持中文输入)", done: true },
  { id: 6, title: "Add Image rendering & GFileMonitor hot reload", done: false },
  { id: 7, title: "Design M3 native module extension API", done: false },
  { id: 8, title: "Add multi-window & Overlay / Popover support", done: false },
  { id: 9, title: "Wire GdkFrameClock native animation graph", done: false },
  { id: 10, title: "Benchmark 1,000-row virtualized List", done: false },
];

function FilterTab(props: { label: string; active: boolean; onPress: () => void }) {
  return (
    <View
      onPress={props.onPress}
      style={{
        paddingVertical: 6,
        paddingHorizontal: 14,
        borderRadius: 8,
        backgroundColor: props.active ? "#0969da" : "#e8edf2",
      }}
    >
      <Text
        style={{
          fontSize: 13,
          fontWeight: "bold",
          color: props.active ? "#ffffff" : "#24292f",
        }}
      >
        {props.label}
      </Text>
    </View>
  );
}

function App() {
  const tasks = signal<Task[]>(INITIAL_TASKS);
  const draft = signal("");
  const filter = signal<Filter>("all");
  let nextId = INITIAL_TASKS.length + 1;

  const remaining = computed(() => tasks().filter((t) => !t.done).length);

  const filtered = computed(() => {
    const f = filter();
    const list = tasks();
    if (f === "active") return list.filter((t) => !t.done);
    if (f === "done") return list.filter((t) => t.done);
    return list;
  });

  const addTask = (raw?: string) => {
    const title = (raw ?? draft()).trim();
    if (!title) return;
    const id = nextId++;
    tasks.update((list) => [{ id, title, done: false }, ...list]);
    draft.set("");
  };

  const toggleTask = (id: number) => {
    tasks.update((list) => list.map((t) => (t.id === id ? { ...t, done: !t.done } : t)));
  };

  const removeTask = (id: number) => {
    tasks.update((list) => list.filter((t) => t.id !== id));
  };

  return (
    <View style={{ flex: 1, backgroundColor: "#f6f8fa", padding: 20, gap: 16 }}>
      {/* Header */}
      <View style={{ flexDirection: "row", alignItems: "center", gap: 12 }}>
        <Image
          source="../logo.svg"
          resizeMode="contain"
          style={{ width: 36, height: 36, borderRadius: 10 }}
        />
        <View style={{ flex: 1, gap: 2 }}>
          <Text style={{ fontSize: 22, fontWeight: "bold", color: "#1f2328" }}>cppsh tasks</Text>
          <Text style={{ fontSize: 13, color: "#656d76" }}>
            <Text style={{ fontWeight: "bold", color: "#0969da" }}>{remaining()}</Text> remaining ·{" "}
            {tasks().length} total
          </Text>
        </View>
      </View>

      {/* Input row */}
      <View style={{ flexDirection: "row", gap: 8, alignItems: "center" }}>
        <Input
          value={draft()}
          placeholder="Add a task (支持中文输入)..."
          onChangeText={(text) => draft.set(text)}
          onSubmit={(text) => addTask(text)}
          style={{
            flex: 1,
            height: 40,
            backgroundColor: "#ffffff",
            borderRadius: 10,
            borderWidth: 1,
            borderColor: "#d0d7de",
            paddingHorizontal: 12,
            paddingVertical: 8,
            fontSize: 14,
            color: "#1f2328",
          }}
        />
        <View
          onPress={() => addTask()}
          style={{
            height: 40,
            paddingHorizontal: 18,
            borderRadius: 10,
            backgroundColor: "#1f883d",
            justifyContent: "center",
            alignItems: "center",
          }}
        >
          <Text style={{ fontSize: 14, fontWeight: "bold", color: "#ffffff" }}>Add</Text>
        </View>
      </View>

      {/* Filter bar */}
      <View style={{ flexDirection: "row", gap: 8 }}>
        <FilterTab label="All" active={filter() === "all"} onPress={() => filter.set("all")} />
        <FilterTab
          label="Active"
          active={filter() === "active"}
          onPress={() => filter.set("active")}
        />
        <FilterTab label="Done" active={filter() === "done"} onPress={() => filter.set("done")} />
      </View>

      {/* Scrollable task list */}
      <Scroll
        style={{
          flex: 1,
          backgroundColor: "#ffffff",
          borderRadius: 14,
          borderWidth: 1,
          borderColor: "#d8dee4",
          padding: 12,
          gap: 8,
        }}
      >
        <If when={filtered().length === 0}>
          <View style={{ padding: 28, alignItems: "center" }}>
            <Text style={{ fontSize: 14, color: "#656d76" }}>No tasks in this view</Text>
          </View>
        </If>
        <Each of={filtered()} key={(t) => t.id}>
          {(task) => (
            <View
              style={{
                flexDirection: "row",
                alignItems: "center",
                gap: 10,
                padding: 12,
                borderRadius: 10,
                backgroundColor: task().done ? "#f6f8fa" : "#ffffff",
                borderWidth: 1,
                borderColor: "#e6ebf1",
              }}
            >
              <View
                onPress={() => toggleTask(task().id)}
                style={{
                  width: 22,
                  height: 22,
                  borderRadius: 6,
                  borderWidth: 2,
                  borderColor: task().done ? "#1f883d" : "#8c959f",
                  backgroundColor: task().done ? "#1f883d" : "transparent",
                  justifyContent: "center",
                  alignItems: "center",
                }}
              >
                <If when={task().done}>
                  <Text style={{ fontSize: 13, fontWeight: "bold", color: "#ffffff" }}>✓</Text>
                </If>
              </View>
              <View style={{ flex: 1 }} onPress={() => toggleTask(task().id)}>
                <Text
                  style={{
                    fontSize: 14,
                    color: task().done ? "#8c959f" : "#1f2328",
                  }}
                >
                  {task().title}
                </Text>
              </View>
              <View
                onPress={() => removeTask(task().id)}
                style={{
                  paddingHorizontal: 8,
                  paddingVertical: 4,
                  borderRadius: 6,
                  backgroundColor: "#ffebe9",
                }}
              >
                <Text style={{ fontSize: 12, fontWeight: "bold", color: "#cf222e" }}>✕</Text>
              </View>
            </View>
          )}
        </Each>
      </Scroll>
    </View>
  );
}

mount(() => (
  <Window id="main" title="cppsh tasks">
    {App}
  </Window>
));
