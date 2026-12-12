# `cppsh-ade`（Pike Edition）产品架构与 MVP v1 设计文档

> 状态：MVP v1 已实现（M0–M3 全部交付；Q1–Q13 共识已落地，见文末「M0–M3 完成记录」）
> 原型参考：`t3code`（`/home/lansy/Work/github/coding-agent/t3code`）
> 运行时参考：`cppsh` + `../nsh` 能力对照
> 唯一对接后端：`pike`（`/home/lansy/Work/github/coding-agent/pike`）

---

## 1. 背景与核心决策摘要

当前 `examples/ade/` 验证了 `cppsh` 的三栏布局、虚拟 `<List>`、`<Selectable>`、多行 `<Input>`、`WebSocket` / `fetch` 等 UI 与基础通信能力，但其 Agent 响应、工作区文件与 Diff 均为模拟数据。

要将其演进为**只对接 `pike`、参考 `t3code` 原型、日常可用的原生桌面 ADE 产品（`cppsh-ade`）**，我们确立了以下架构原则（Q1–Q13 共识）：

1. **严格遵循 [ADR-0001](adr/0001-domain-agnostic-runtime-for-ade.md)**：`cppsh` 核心保持领域无关，不在 `cppsh` 核心塞入 Pike 协议、Git 或通用 `fs`/`process`；新建一等专属原生宿主 `apps/ade/`（产物 `cppsh-ade`），通过 `NativeRegistry` 暴露 `host/pike`、`host/fs`、`host/git`。
2. **直连托管 `pike daemon`，去掉中间 Server 层**：不同于 `t3code` 为多 Provider / Web / Mobile 引入的 Node Server + SQLite 事件溯源层，`cppsh-ade` 仅对接 `pike`——直接由 C++ 宿主通过原始 `AF_UNIX` NDJSON 连接托管的 `pike daemon`（复刻 `t3code/packages/provider-pike` 的协议状态机）。Session 历史以 Pike JSONL v4 为单一事实源；本地仅存轻量 Project / Worktree / UI 元数据。
3. **仅向 `cppsh` 核心补齐 3 项通用短板**（借鉴 `../nsh`）：
   - `NativeRegistry` 的 **C++ → JS 事件推送/订阅**；
   - `<Input>` 的 **`onPaste` 拦截**（剪贴板图片/超长文本转附件）；
   - `<Window>` 的 **几何状态读写与变化事件**（窗口位置/尺寸/最大化持久化）。
4. **MVP v1 聚焦 4 个核心工作面**：Sidebar（Projects + Scratch + Worktree + Pinned/Active/Working/Settled + `Ctrl+K`）、Timeline（流式 Markdown + 语法高亮 + Thinking + Tool 实时输出 + 非阻塞内联审批/提问卡 + Plan/Todo + 遥测）、Composer（`@file`/`/cmd`/`$skill` + 附件 + Model/Thinking/Policy/Plan + Queue/Steer/Stop/Resume）、右侧面板（Git Diff + 文件预览/外部编辑器打开）。
5. **TS 侧先行实现增量 Markdown / 高亮 / Diff**：渲染到 `cppsh` 原生 `<Text>`/`<Span>`/`<View>`，用真实 Pike 长会话配合 `cppsh-bench` 实测后再决定是否下沉 C++。

---

## 2. 总体架构与进程拓扑

```mermaid
flowchart LR
  subgraph Host["cppsh-ade (apps/ade/, GTK4 + cppsh)"]
    UI["TSX UI + Pike ReadModel Store\n(QuickJS Engine Thread)"]
    Core["cppsh Core + Platform Linux\n(Yoga / Pango / GSK / GTK4 Main Thread)"]
    HP["host/pike\n(Daemon Supervisor + AF_UNIX NDJSON)"]
    HF["host/fs\n(Scoped Read / Base64 / GFileMonitor / OpenEditor)"]
    HG["host/git\n(Safe argv git runner)"]
    UI <--> Core
    UI <-->|"fn / async_fn / subscribe"| HP
    UI <-->|"async_fn / subscribe"| HF
    UI <-->|"async_fn"| HG
  end

  subgraph Pike["pike daemon (Managed or External)"]
    UDS["AF_UNIX Stream Socket\n($XDG_RUNTIME_DIR/cppsh-ade/pike.sock)"]
    S1["SessionChannel #1 (cwd A)"]
    S2["SessionChannel #2 (worktree B)"]
    JSONL["JSONL v4 Sessions\n(~/.local/share/pike/sessions/)"]
    UDS --> S1
    UDS --> S2
    S1 --> JSONL
    S2 --> JSONL
  end

  HP <-->|"NDJSON Host Protocol v1\n& Daemon Control RPCs"| UDS
  HG -->|"git status / diff / worktree / ls-files"| Repo["Workspace / Worktrees"]
  HF -->|"read / watch config"| Repo
```

### 2.1 仓库目录规划

- `apps/ade/`：专属 C++23 宿主（CMake target `cppsh-ade`，共享 `debug-asan` 与 `release` presets）
  - `src/main.cpp`：GTK4 + `CppshSurface` 启动、CLI 参数（`--pike-bin`、`--daemon-socket`、`--dev <tsx>`）、默认加载内嵌编译字节码（`QJSB`）。
  - `src/host_pike.cpp`：Daemon 托管（`--parent-death-exit --parent-pid <pid> --parent-eof-stdin --max-sessions 32 --idle-ttl 30m`）、`AF_UNIX` 连接池、NDJSON 行缓冲收发、`pike probe --json`。
  - `src/host_fs.cpp`：受限文本/Base64 读取、导出写入、`GFileMonitor` 监听 Pike 配置、外部编辑器唤起。
  - `src/host_git.cpp`：无 shell 拼接的 `argv` 子进程运行器（超时 + 输出字节上限），封装 `git` 命令。
- `apps/ade/ui/`（由现有 `examples/ade/` 演进迁入，或保持 `examples/ade/` 为源码入口并编译打包进 `apps/ade/`）：
  - `pike/`：参考 `t3code/packages/provider-pike` 移植的 `hostProtocolSchema.ts`、`hostProtocolClient.ts`、`readModelReducer.ts`。
  - `markdown/`：增量块级 Markdown 解析、轻量词法高亮、Unified Diff 解析器。
  - `store/`：Projects / Threads / Worktrees / Preferences 响应式状态树。
  - `components/`：Sidebar、Timeline、Composer、RightPanel、Overlays。

### 2.2 `pike` 二进制发现与 Daemon 生命周期

1. **二进制发现顺序**：CLI `--pike-bin` → 环境变量 `PIKE_BIN` → 本地设置项 → `PATH` 中的 `pike`。
2. **默认私有托管 Daemon**：
   - Socket 路径：`$XDG_RUNTIME_DIR/cppsh-ade/pike.sock`（回退 `/tmp/cppsh-ade-$UID/pike.sock`，权限 `0600`）。
   - 启动参数：`pike daemon start --socket <path> --parent-death-exit --parent-pid <pid> --parent-eof-stdin --max-sessions 32 --idle-ttl 30m`。
   - 宿主异常退出或正常关闭时，`PR_SET_PDEATHSIG` + stdin EOF 双保险自动回收 daemon。
3. **外部附着模式**：若传入 `--daemon-socket <path>` 或设置 `PIKE_DAEMON_SOCKET`，直接连接已有 daemon，便于开发期热重启 GUI 而不中断运行中的 Pike Session。

---

## 3. `cppsh` 核心通用增强（MVP v1 最小集）

严格限定为以下 **3 项完全领域无关的能力**，完成后需同步更新 `types/cppsh.d.ts`、`tools/compiler/compile.ts` 及 `debug-asan`/`release` 单测：

### 3.1 `NativeRegistry`：C++ → JS 事件推送与订阅

现状：`libs/core/include/cppsh/core/extension.hpp` 仅支持 `fn`（同步）与 `async_fn`（单次 Promise）。
新增：
- **C++ 侧**：`Engine::emit_host_event(std::string module, std::string event, NativeValue payload)`（线程安全投递至 Engine 线程 inbox，可由任意后台 IO 线程调用，例如 `AF_UNIX` 读线程或 `GFileMonitor` 回调）。
- **JS 侧**（每个 `host/*` 模块自动挂载或显式声明）：
  ```ts
  export function on(event: string, listener: (payload: unknown) => void): () => void;
  ```
- **生命周期**：遵循 QuickJS 所有权不变式——listener 函数句柄存入 `JsRuntime::Impl::retained`，在取消订阅或当前 reactive owner 销毁（`graph.on_cleanup`）时自动释放，确保零 LSan 泄漏。

### 3.2 `<Input>`：`onPaste` 剪贴板拦截

参考 `../nsh` 的 `onPaste` / `pasteBehavior`：
- 新增 `<Input>` prop：
  ```ts
  onPaste?: (event: {
    hasText: boolean;
    hasImage: boolean;
    textLength: number;
    preventDefault(): void;
  }) => void;
  ```
- 行为：在 `<Input>` 处理 `Ctrl+V` / `Shift+Insert` 时，先同步/异步探测剪贴板内容并派发 `onPaste`。若回调调用 `event.preventDefault()`，`<Input>` 跳过默认文本插入；ADE 借此调用 `Clipboard.readImage()` 生成图片附件芯片，或在 `textLength > 32768` 时自动转为大文本附件芯片。

### 3.3 `<Window>`：几何状态读写与持久化事件

参考 `../nsh` 的 `WindowPlacement`：
- 新增 `<Window>` props：
  ```ts
  x?: number;
  y?: number;
  onBoundsChange?: (bounds: {
    width: number;
    height: number;
    maximized: boolean;
    fullscreen: boolean;
  }) => void;
  ```
- 行为：GTK 4 侧监听 `notify::default-width` / `notify::default-height` / `notify::maximized` / `notify::fullscreen`（防抖 ~150ms 后上报 Engine 线程），ADE 将最新几何状态写入 `Storage`，下次启动时恢复上次窗口大小与最大化状态（注：Wayland 不保证允许设置全局 `x`/`y`，但 `width`/`height`/`maximized` 跨 X11/Wayland 均可靠）。

---

## 4. `apps/ade` 宿主原生模块契约（`host/*`）

### 4.1 `host/pike`（薄 UDS / Daemon 传输与探测层）

C++ 侧不解析业务状态机，仅做进程托管、连接管理与按行 NDJSON 收发：

```ts
declare module "host/pike" {
  export interface DaemonStatus {
    running: boolean;
    managed: boolean;
    socketPath: string;
    pikeBin: string;
    pid?: number;
  }

  export function ensureDaemon(opts?: {
    pikeBin?: string;
    daemonSocket?: string;
  }): Promise<DaemonStatus>;

  export function probe(opts?: {
    cwd?: string;
    refresh?: boolean;
    offline?: boolean;
  }): Promise<string>; // 原始 JSON 字符串（来自 daemon_probe 或 pike probe --json）

  export function listWorkspaceSessions(cwd: string): Promise<string>; // 索引已有 JSONL 会话

  // 打开一条到 daemon 的独立 AF_UNIX 连接（控制连接或单 Session attach 连接）
  export function connect(): Promise<{ connId: number }>;
  export function sendLine(connId: number, ndjsonLine: string): Promise<void>;
  export function close(connId: number): Promise<void>;

  // 事件推送：
  // - "line": { connId: number; line: string }
  // - "closed": { connId: number; error?: string }
  // - "daemon_exited": { code: number; signal?: number }
  export function on(event: string, listener: (payload: any) => void): () => void;
}
```

**TS 侧协议状态机**（直接对照 `t3code/packages/provider-pike` 移植）：
- 复用 `daemon_attach`（初始用 `history_projection: "active_window"` 加速切换，滚顶按需 `get_history`）、`daemon_list_sessions`、`daemon_open_session`、`daemon_close_session`、`daemon_fork_session`、`daemon_workspace_snapshot`。
- 完整消费 `ReadModelPatch`：`assistant_text_delta`、`assistant_reasoning_delta`、`assistant_tool_call_delta`、`tool_started`/`tool_output_delta`/`tool_completed`、`user_bash_output_delta`/`finished`、`turn_telemetry_updated`（上下文占用 + 费用）、`todo_list_updated`、`proposed_plan_delta`/`committed`、`compaction_*`、`recovery_retry_*`、`interaction_opened`/`resolved`。
- 双向处理 `host_request` / `host_response`：`tool_approval`、`structured_question`（`ask_user`）、`mcp_elicitation`、`mcp_auth_refresh`。
- 控制命令：`submit_prompt`（含 `images` base64）、`steer_prompt`、`follow_up_prompt`、`interrupt_run`、`resume_run`、`clear_queued_prompts`、`switch_model`、`set_thinking_level`、`set_execution_policy`、`set_plan_mode`、`switch_branch`、`compact_session`、`run_user_bash`。

### 4.2 `host/git`（安全 `argv` 子进程封装）

无 shell 拼接，单次调用带默认超时（10s）与输出上限（4 MiB）：

```ts
declare module "host/git" {
  export interface GitStatusEntry {
    path: string;
    indexStatus: string;
    workTreeStatus: string;
    additions?: number;
    deletions?: number;
  }

  export function isRepo(cwd: string): Promise<boolean>;
  export function currentBranch(cwd: string): Promise<string | null>;
  export function listBranches(cwd: string): Promise<string[]>;
  export function status(cwd: string): Promise<GitStatusEntry[]>;
  export function diff(opts: {
    cwd: string;
    mode: "uncommitted" | "branch";
    baseBranch?: string;
    path?: string;
  }): Promise<string>;
  export function lsFiles(cwd: string, limit?: number): Promise<string[]>; // 供 @file 补全
  export function worktreeList(cwd: string): Promise<Array<{ path: string; branch: string; head: string }>>;
  export function worktreeAdd(opts: {
    repoCwd: string;
    worktreePath: string;
    newBranch: string;
    baseRef?: string;
  }): Promise<{ path: string; branch: string }>;
  export function worktreeRemove(opts: {
    repoCwd: string;
    worktreePath: string;
    force?: boolean;
  }): Promise<void>;
}
```

### 4.3 `host/fs`（工作区受限读写、配置监听与外部编辑器）

```ts
declare module "host/fs" {
  export function readFileText(opts: {
    root: string; // 路径越界校验（canonicalize 后必须位于 root 内）
    path: string;
    maxBytes?: number; // 默认 1 MiB
  }): Promise<{ content: string; truncated: boolean; sizeBytes: number }>;

  export function readFileBase64(opts: {
    path: string;
    maxBytes?: number; // 默认 10 MiB，用于图片附件
  }): Promise<{ base64: string; mimeType: string; sizeBytes: number }>;

  export function writeExportFile(path: string, content: string): Promise<void>;

  export function openInEditor(opts: {
    path: string;
    line?: number;
    editorCmd?: string; // 优先用户配置，回退 $VISUAL / $EDITOR / xdg-open
  }): Promise<void>;

  // 监听 Pike 配置目录（config.json / trust.json / model-catalog-cache.json）
  export function watchPikeConfig(): Promise<void>;
  export function on(event: "pike_config_changed", listener: () => void): () => void;
}
```

---

## 5. 对齐 `t3code` 的产品 UX 蓝图与范围边界

### 5.1 MVP v1 四个核心工作面

| 工作面 | MVP v1 交付能力（对齐 `t3code`） | 底层支撑 |
|---|---|---|
| **Sidebar** | Project 目录管理 + Scratch 线程；已有 Pike JSONL 会话自动发现与恢复；**Pinned / Active / Working / Settled** 四区自动流转（运行完/待审批自动置顶 Active）；线程状态徽章（运行中 / 等待审批 / 出错）；新建线程默认 Shared checkout，支持一键切 **New worktree**（统一目录 `~/.local/share/cppsh-ade/worktrees/<project>/<slug>`，Settle/删除时可选清理）；`Ctrl+K` 全局搜索线程与操作。 | `host/pike`、`host/git`、`Storage`、`openFolderDialog` |
| **Timeline** | 变高虚拟 `<List stickToBottom>` + `<Selectable>` 跨消息选区复制；TS 侧**增量块级 Markdown**（标题/列表/引用/表格/行内格式）+ **轻量词法代码高亮**（带语言标签与一键复制）；可折叠 Thinking 块；Tool Call 折叠卡 + 实时流式 `stdout`/`stderr` tail；**非阻塞内联交互卡**（`tool_approval` / `ask_user` / `mcp_elicitation`，窗口失焦触发桌面 `notify`）；Plan / Todo 进度卡；`run_user_bash` 输出卡；Token / 上下文占用 / 费用遥测条；基于 Pike `switch_branch` 的对话分支回退。 | `cppsh` `<List>`/`<Selectable>`、`host/pike`、`notify` |
| **Composer** | 多行自适应 `<Input>` + IME + `getCaretRect()` 锚定补全弹层（真实 `@file`、`host/git lsFiles`；`/cmd` 与 `$skill` 来自 Pike `probe`/`workspace_snapshot`）；`onPaste` 拦截粘贴图片/超长文本转附件芯片 + `onFileDrop` + `openFileDialog`；Model / Thinking Level / ExecutionPolicy（默认 `approval_required`，信任策略默认 `respect_pike`）/ Plan Mode 切换器；运行中 **Queue / Steer** 切换与待发队列条 + Stop / Resume；`ArrowUp` 历史回溯。 | `cppsh` `<Input onPaste>`、`Clipboard`、`host/pike`、`host/fs` |
| **右侧面板** | 2 个核心 Tab：① **Git Diff**（Uncommitted / Branch vs Base，Unified 视图 + 变更文件列表 + 行数统计）；② **File Preview**（点击 Diff 文件或消息内路径只读预览，支持一键 **Open in External Editor**）。顶部保留上下文窗口占用与快速导出（`saveFileDialog` + `host/fs.writeExportFile`）。 | `host/git`、`host/fs`、`saveFileDialog` |

### 5.2 明确延后至 v2+ 的能力（不做范围蔓延）

- **内嵌 PTY 终端**（`<Native>` 封装 VTE / `libghostty`）
- **文件级 Turn Checkpoints 回滚**（隐藏 Git ref 自动快照 + *Revert files too*）
- **多窗口 / Thread Pop-out**（MVP v1 为单主窗口 + 几何持久化）
- **高级桌面与列表增强**（参考 `../nsh`：单实例 IPC、声明式 `keymap` 表、系统托盘、`<List>` 粘性分组头、Split Diff + 内联代码评审批注）
- **外围生态集成**（远程 SSH/Tailscale、Browser Preview、GitHub/Linear/Jira PR & Issue 面板、语音输入/TTS、Side Chat、Subagents 面板）
- **C++ 原生 Markdown / 语法高亮 / Diff 引擎**（仅在 TS 侧方案经 `cppsh-bench` 实测确认存在帧率瓶颈时触发下沉）

---

## 6. 分阶段实施路线图与验证门禁

### M0：`cppsh` 核心 3 项增强与 `apps/ade` 宿主骨架
- **交付**：
  1. `NativeRegistry` + `Engine` 事件推送（`emit_host_event` + JS `on()` + cleanup 释放），补齐单元测试与 LSan 检查。
  2. `<Input onPaste>` 与 `<Window x/y/onBoundsChange>` 实现与单测，更新 `types/cppsh.d.ts` 与 `tools/compiler/compile.ts`。
  3. 搭建 `apps/ade/` CMake target（`cppsh-ade`），支持内嵌字节码与 `--dev` 热重载。
- **验收**：`debug-asan` 与 `release` 全套 `ctest` 0 warning / 0 leak；`cppsh-bench` 无回退；GTK4 冒烟启动/关闭无 GLib critical。

### M1：`host/pike` 接通真实流式对话与非阻塞审批闭环
- **交付**：
  1. 实现 `apps/ade/src/host_pike.cpp`（Daemon 托管 + `AF_UNIX` NDJSON + `pike probe` + 已有会话索引）。
  2. TS 侧移植 `ReadModel` reducer 与 `HostProtocolClient`（对照 `t3code/packages/provider-pike`）。
  3. 跑通端到端真实 Pike 会话：发送消息、流式文本/Thinking/Tool tail、内联 `tool_approval` / `ask_user` / `mcp_elicitation`、Model/Thinking/Policy/Plan 切换、Queue/Steer/Stop/Resume、上下文与费用遥测。
- **验收**：使用 `PIKE_PROVIDER=mock` + Pike golden fixtures 跑自动化集成测试；再用真实 `pike` 二进制完成一次含工具审批与中断恢复的完整对话。

### M2：`host/git` + `host/fs` + Project/Worktree Sidebar + 右侧 Diff/文件面板
- **交付**：
  1. 实现 `host_git.cpp` 与 `host_fs.cpp`（含 `GFileMonitor` 配置热监听与外部编辑器打开）。
  2. 升级 Sidebar 为 Project + Scratch + Pinned/Active/Working/Settled + 已有 Pike 会话恢复 + 一键 New Worktree 创建/清理 + `Ctrl+K` 搜索。
  3. 右侧面板替换为 **Git Diff**（Uncommitted / Branch）+ **File Preview** + 外部编辑器跳转。
  4. 接通真实 `@file` / `/cmd` / `$skill` 补全与图片/大文本附件（`onPaste` / `onFileDrop` / `openFileDialog`）。
- **验收**：在真实 Git 仓库中完成「添加项目 → 建 Worktree 线程 → 让 Pike 改代码 → 审批 → 右侧看 Diff → 外链编辑器 → Settle 清理 Worktree」全链路。

### M3：增量 Markdown / 语法高亮 / 性能与日常可用性打磨
- **交付**：
  1. TS 侧增量块级 Markdown 解析器（GFM 表格、列表、引用、行内代码、流式防闪烁）与轻量词法代码高亮器。
  2. Unified Diff 行级渲染与 `<List>` 长会话性能实测（1,200+ 消息 + 60Hz 流式 delta 下校验帧耗时 ≤ 2ms）。
  3. 窗口几何持久化、失焦审批桌面通知、错误恢复提示（daemon 断连重连、`recovery_retry` 倒计时）与一键导出会话。
- **验收**：全量 `debug-asan` / `release` ctest + `cppsh-bench` 性能门禁 + GTK4 长时间真实使用无内存增长与 GLib 警告。

---

## 7. M0–M3 完成记录（MVP v1）

截至 M3，`cppsh-ade`（Pike Edition）MVP v1 的四个里程碑已全部落地：

- **M0 — `cppsh` 核心增强与宿主骨架**：`NativeRegistry` C++ → JS 事件订阅（`on()` + owner cleanup 释放）、`<Input onPaste>` 剪贴板拦截、`<Window>` 几何读写与 `onBoundsChange`（150ms 防抖），以及 `apps/ade/`（`cppsh-ade`）内嵌 QJSB / `--dev` 热重载宿主。
- **M1 — 真实 Pike 流式对话闭环**：`host/pike`（`AF_UNIX` NDJSON + 托管/外部 daemon 生命周期 + `PR_SET_PDEATHSIG`/stdin EOF 回收）、TS 侧 `PikeClient` / `ReadModel` reducer、流式文本/Thinking/Tool tail、非阻塞 `tool_approval` / `ask_user` / `mcp_elicitation` / `mcp_auth_refresh` 内联交互卡、Model/Thinking/Policy/Plan 切换与 Queue/Steer/Stop/Resume。
- **M2 — Git / FS / Worktree / 右侧面板**：`host/git`（安全 `argv` 运行器）与 `host/fs`（受限读写、Base64 图片、`GFileMonitor` 配置热监听、外部编辑器唤起）、Project + Scratch + Pinned/Active/Working/Settled Sidebar、一键 New Worktree 创建/Settle 清理、`Ctrl+K` 全局搜索、真实 `@file` / `/cmd` / `$skill` 补全与图片/大文本附件。
- **M3 — 增量 Markdown / 语法高亮 / Unified Diff / 日常可用性打磨**：
  - `examples/ade/markdown/parser.ts` + `components/MarkdownView.tsx`：面向流式回复的增量块级解析器（标题 `#`–`####`、段落、流式未闭合围栏自动修复、引用、无序/有序/任务/嵌套列表、GFM 表格横向滚动、分割线、Setext 标题；行内粗体/斜体/删除线/行内代码/外链/工作区文件链接）。已完成前缀块保持对象引用不变，`<Each>` 跳过已完成块的通知与重排，仅重解析活跃尾部块；在 Timeline 与 Plan 卡片中保持 `<Selectable>` 跨块选区。
  - `examples/ade/markdown/highlight.ts` + `theme.ts`：单遍无回溯词法高亮器（TS/JS、C/C++、Rust、Python、Go、Shell、JSON、YAML、TOML、SQL、Diff），Dark/Light 双套 token 配色；接入围栏代码块（语言标签 + Copy + 横向滚动 + 200 行分块 `<Text>`）与右侧 File Preview（按扩展名推断语言 + 虚拟 `<List>` 行级高亮）。
  - `examples/ade/markdown/diff.ts` + `components/RightPanel.tsx`：Unified Diff 解析（多文件、重命名、新增/删除、二进制、模式变更、行号追踪），右侧 Git Diff 升级为可折叠文件头 + 新旧行号 gutter + `+`/`-` 着色与左侧强调边 + 每文件「预览 / Editor」快捷操作。文件头、hunk 与 diff 行由 `computed` 拍平成单层虚拟 `<List>`（2,000 行截断上限下也只挂载可见窗口），拖拽右侧分隔条从 250–330 ms/步降到约 10 ms/步，且 `Changed Files` 迷你列表有独立滚动区。
  - 日常可用性：窗口尺寸与最大化状态持久化（`Storage` `cppsh.ade.window.v1`，防抖写入）、daemon 断连非阻塞横幅与一键 **Reconnect**（重新 `ensureDaemon` + 恢复已附着会话 + Command Palette 入口）、`recovery_retry` 稳定行内倒计时与头部徽标（重试成功/回合结束自动清除）、按 `interaction_id` 去重的桌面通知（`tool_approval` / `ask_user` / `mcp_elicitation` / `mcp_auth_refresh`）、一键导出干净 Markdown 会话记录。
  - `libs/core` 通用修复：`<Scroll>` 在 `height` 未设且 `maxHeight` 为定值时按内容自适应高度（上限即 `maxHeight`），命令面板结果列表、审批交互卡与 `Changed Files` 列表不再塌缩为 0 高；由 `Core::commit()` 单次布局内最多 3 轮收敛，并配 `tests/test_core.cpp` 覆盖增/减内容与取消 `maxHeight` 三种路径。
  - 测试与基准：`examples/ade/markdown/markdown.test.ts` 覆盖增量解析、跨语言高亮、Unified Diff 解析与 60 Hz 流式追加吞吐门禁（平均帧耗时远低于 1 ms）。
