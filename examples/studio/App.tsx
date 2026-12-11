import {
  cleanup,
  Clipboard,
  computed,
  mount,
  Native,
  Overlay,
  Scroll,
  signal,
  Text,
  View,
} from "cppsh";
import { Window } from "cppsh/desktop";
import { fibonacci, pingHost, platformInfo } from "host/system";

function ActionButton(props: { label: string; color?: string; onPress: () => void }) {
  return (
    <View
      onPress={props.onPress}
      style={{
        paddingVertical: 8,
        paddingHorizontal: 14,
        borderRadius: 8,
        backgroundColor: props.color ?? "#0969da",
        alignItems: "center",
      }}
    >
      <Text style={{ fontSize: 13, fontWeight: "bold", color: "#ffffff" }}>{props.label}</Text>
    </View>
  );
}

function App() {
  const info = platformInfo();
  const fibN = signal(20);
  const fibResult = computed(() => fibonacci(fibN()));
  const uptime = signal(0);
  const hostReply = signal("Click 'Ping C++ Host' to call async C++ Promise");
  const clipStatus = signal("");
  const fetchStatus = signal("");
  const showModal = signal(false);
  const showInspector = signal(false);
  const lastKey = signal("(press any key)");

  const timerId = setInterval(() => {
    uptime.update((u) => u + 1);
  }, 1000);
  cleanup(() => clearInterval(timerId));

  const runPing = () => {
    hostReply.set("Calling C++ thread...");
    void pingHost(`fib(${fibN()}) = ${fibResult()}`).then((res) => {
      hostReply.set(res.reply);
    });
  };

  const copyResult = () => {
    const text = `fib(${fibN()}) = ${fibResult()}`;
    void Clipboard.writeText(text)
      .then(() => Clipboard.readText())
      .then((readBack) => clipStatus.set(`Clipboard synced: "${readBack}"`));
  };

  const runFetch = () => {
    fetchStatus.set("Fetching https://httpbin.org/uuid ...");
    void fetch("https://httpbin.org/uuid")
      .then((r) => r.json<{ uuid: string }>())
      .then((data) => fetchStatus.set(`UUID: ${data.uuid}`))
      .catch((err: unknown) => fetchStatus.set(`Fetch error: ${String(err)}`));
  };

  return (
    <Window
      id="main"
      title="cppsh Studio (M3)"
      onKeyDown={(ev) => lastKey.set(`${ev.ctrl ? "Ctrl+" : ""}${ev.key}`)}
    >
      <Scroll style={{ flex: 1, backgroundColor: "#f6f8fa", padding: 20, gap: 16 }}>
        {/* Host Info Card */}
        <View
          style={{
            backgroundColor: "#ffffff",
            borderRadius: 12,
            borderWidth: 1,
            borderColor: "#d8dee4",
            padding: 16,
            gap: 6,
          }}
        >
          <Text style={{ fontSize: 18, fontWeight: "bold", color: "#1f2328" }}>
            C++ Host Bridge & Native GTK Widget
          </Text>
          <Text style={{ fontSize: 13, color: "#656d76" }}>
            Engine: {info.engine} (PID {info.pid}) · Uptime: {uptime()}s · Key: {lastKey()}
          </Text>
        </View>

        {/* Native GtkScale Slider + C++ Fibonacci */}
        <View
          style={{
            backgroundColor: "#ffffff",
            borderRadius: 12,
            borderWidth: 1,
            borderColor: "#d8dee4",
            padding: 16,
            gap: 10,
          }}
        >
          <Text style={{ fontSize: 15, fontWeight: "bold", color: "#1f2328" }}>
            Native GtkScale → C++ fibonacci({fibN()}) = {fibResult()}
          </Text>
          <Native
            component="NativeScale"
            props={{ min: 0, max: 50, value: fibN() }}
            onNativeEvent={(ev) => {
              if (typeof ev.value === "number") fibN.set(ev.value);
            }}
            style={{ height: 32 }}
          />
          <View style={{ flexDirection: "row", gap: 8 }}>
            <ActionButton label="Ping C++ Host" onPress={runPing} />
            <ActionButton label="Copy & Read Clipboard" color="#1f883d" onPress={copyResult} />
          </View>
          <Text style={{ fontSize: 13, color: "#24292f" }}>{hostReply()}</Text>
          <If when={clipStatus().length > 0}>
            <Text style={{ fontSize: 13, color: "#1f883d" }}>{clipStatus()}</Text>
          </If>
        </View>

        {/* Multi-Window, Overlay & Fetch */}
        <View
          style={{
            backgroundColor: "#ffffff",
            borderRadius: 12,
            borderWidth: 1,
            borderColor: "#d8dee4",
            padding: 16,
            gap: 10,
          }}
        >
          <Text style={{ fontSize: 15, fontWeight: "bold", color: "#1f2328" }}>
            Desktop Capabilities
          </Text>
          <View style={{ flexDirection: "row", gap: 8, flexWrap: "wrap" }}>
            <ActionButton
              label={showInspector() ? "Close Inspector Window" : "Open Secondary Window"}
              color="#8250df"
              onPress={() => showInspector.update((v) => !v)}
            />
            <ActionButton
              label="Open Modal Overlay"
              color="#bf8700"
              onPress={() => showModal.set(true)}
            />
            <ActionButton label="Test fetch()" color="#0969da" onPress={runFetch} />
          </View>
          <If when={fetchStatus().length > 0}>
            <Text style={{ fontSize: 13, color: "#24292f" }}>{fetchStatus()}</Text>
          </If>
        </View>

        {/* Secondary Window */}
        <If when={showInspector()}>
          <Window
            id="inspector"
            title="Live Inspector Window"
            width={340}
            height={220}
            onClose={() => showInspector.set(false)}
          >
            <View style={{ flex: 1, backgroundColor: "#161b22", padding: 20, gap: 12 }}>
              <Text style={{ fontSize: 18, fontWeight: "bold", color: "#f0f6fc" }}>
                Secondary GTK Window
              </Text>
              <Text style={{ fontSize: 14, color: "#8b949e" }}>
                Synced live with primary window signals!
              </Text>
              <Text style={{ fontSize: 20, fontWeight: "bold", color: "#58a6ff" }}>
                fib({fibN()}) = {fibResult()}
              </Text>
              <Text style={{ fontSize: 13, color: "#7ee787" }}>Uptime: {uptime()}s</Text>
            </View>
          </Window>
        </If>

        {/* Modal Overlay Dialog */}
        <If when={showModal()}>
          <Overlay
            modal={true}
            dismissOnOutsidePress={true}
            onDismiss={() => showModal.set(false)}
            style={{ justifyContent: "center", alignItems: "center", padding: 24 }}
          >
            <View
              style={{
                width: 340,
                backgroundColor: "#ffffff",
                borderRadius: 16,
                padding: 20,
                gap: 12,
                borderWidth: 1,
                borderColor: "#d0d7de",
              }}
            >
              <Text style={{ fontSize: 18, fontWeight: "bold", color: "#1f2328" }}>
                Modal Overlay
              </Text>
              <Text style={{ fontSize: 14, color: "#656d76" }}>
                Click outside this dialog or press Escape to dismiss.
              </Text>
              <ActionButton label="Close Dialog" onPress={() => showModal.set(false)} />
            </View>
          </Overlay>
        </If>
      </Scroll>
    </Window>
  );
}

mount(() => <App />);
