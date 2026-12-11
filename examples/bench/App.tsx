import { Animated, List, mount, signal, Text, View } from "cppsh";
import { Window } from "cppsh/desktop";

interface RowItem {
  id: number;
  title: string;
  tag: string;
  color: string;
}

const PALETTE = ["#0969da", "#1f883d", "#8250df", "#bf8700", "#cf222e", "#0a3069"];

function makeRows(count: number): RowItem[] {
  const out: RowItem[] = [];
  for (let i = 0; i < count; i++) {
    out.push({
      id: i,
      title: `Virtualized Row #${i + 1}`,
      tag: `Group ${(i % 6) + 1}`,
      color: PALETTE[i % PALETTE.length],
    });
  }
  return out;
}

function App() {
  const rows = signal<RowItem[]>(makeRows(10000));
  const toggled = signal(false);
  const anim = Animated.value(0);

  const toggleSpring = () => {
    const next = !toggled();
    toggled.set(next);
    Animated.spring(anim, { toValue: next ? 1 : 0, stiffness: 200, damping: 16 });
  };

  const toggleTiming = () => {
    const next = !toggled();
    toggled.set(next);
    Animated.timing(anim, { toValue: next ? 1 : 0, duration: 350, easing: "ease-in-out" });
  };

  return (
    <Window id="main" title="cppsh M4: 10k List + Native GdkFrameClock Animations">
      <View style={{ flex: 1, backgroundColor: "#f6f8fa", padding: 18, gap: 14 }}>
        {/* Native Animation Playground */}
        <View
          style={{
            backgroundColor: "#ffffff",
            borderRadius: 14,
            borderWidth: 1,
            borderColor: "#d8dee4",
            padding: 16,
            gap: 12,
          }}
        >
          <Text style={{ fontSize: 16, fontWeight: "bold", color: "#1f2328" }}>
            Native GdkFrameClock Animation (0 JS per frame)
          </Text>
          <View style={{ height: 52, justifyContent: "center" }}>
            <View
              style={{
                width: 48,
                height: 48,
                borderRadius: 12,
                backgroundColor: "#0969da",
                justifyContent: "center",
                alignItems: "center",
                opacity: anim.interpolate([0, 1], [0.55, 1.0]),
                transform: {
                  translateX: anim.interpolate([0, 1], [0, 260]),
                  scale: anim.interpolate([0, 1], [1.0, 1.18]),
                  rotate: anim.interpolate([0, 1], [0, 180]),
                },
              }}
            >
              <Text style={{ fontSize: 16, fontWeight: "bold", color: "#ffffff" }}>★</Text>
            </View>
          </View>
          <View style={{ flexDirection: "row", gap: 10 }}>
            <View
              onPress={toggleSpring}
              style={{
                paddingVertical: 8,
                paddingHorizontal: 14,
                borderRadius: 8,
                backgroundColor: "#8250df",
              }}
            >
              <Text style={{ fontSize: 13, fontWeight: "bold", color: "#ffffff" }}>
                Spring Animate
              </Text>
            </View>
            <View
              onPress={toggleTiming}
              style={{
                paddingVertical: 8,
                paddingHorizontal: 14,
                borderRadius: 8,
                backgroundColor: "#0969da",
              }}
            >
              <Text style={{ fontSize: 13, fontWeight: "bold", color: "#ffffff" }}>
                Timing (350ms)
              </Text>
            </View>
          </View>
        </View>

        {/* 10,000-row Virtualized List */}
        <Text style={{ fontSize: 15, fontWeight: "bold", color: "#1f2328" }}>
          Virtualized List ({rows().length} rows, pooled cells)
        </Text>
        <List
          data={rows()}
          itemHeight={50}
          overscan={4}
          estimatedViewportHeight={420}
          style={{
            flex: 1,
            backgroundColor: "#ffffff",
            borderRadius: 14,
            borderWidth: 1,
            borderColor: "#d8dee4",
          }}
          renderItem={(item, index) => (
            <View
              style={{
                height: 50,
                flexDirection: "row",
                alignItems: "center",
                paddingHorizontal: 16,
                gap: 12,
                borderWidth: 1,
                borderColor: "#f0f3f6",
              }}
            >
              <View
                style={{
                  width: 10,
                  height: 10,
                  borderRadius: 5,
                  backgroundColor: item().color,
                }}
              />
              <Text style={{ flex: 1, fontSize: 14, fontWeight: "bold", color: "#1f2328" }}>
                {item().title}
              </Text>
              <Text style={{ fontSize: 12, color: "#656d76" }}>
                {item().tag} · idx {index()}
              </Text>
            </View>
          )}
        />
      </View>
    </Window>
  );
}

mount(() => <App />);
