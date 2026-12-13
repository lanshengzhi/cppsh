declare module "host/pike" {
  export interface DaemonStatus {
    running: boolean;
    managed: boolean;
    socketPath: string;
    pikeBin: string;
    hostCwd?: string;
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
    pikeBin?: string;
    daemonSocket?: string;
    projectTrustOverride?: boolean;
  }): Promise<string>;

  export function listWorkspaceSessions(
    cwd: string,
    opts?: { pikeBin?: string; daemonSocket?: string }
  ): Promise<string>;

  export function daemonStatus(): Promise<DaemonStatus>;

  export function connect(opts?: {
    pikeBin?: string;
    daemonSocket?: string;
  }): Promise<{ connId: number }>;
  export function sendLine(connId: number, ndjsonLine: string): Promise<void>;
  export function close(connId: number): Promise<void>;

  export function on(
    event: "line" | "closed" | "daemon_exited" | "daemon_status" | (string & {}),
    listener: (payload: any) => void
  ): () => void;
}

declare module "host/git" {
  export interface GitStatusEntry {
    path: string;
    origPath?: string;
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
  export function lsFiles(cwd: string, limit?: number): Promise<string[]>;
  export function worktreeList(
    cwd: string
  ): Promise<Array<{ path: string; branch: string; head: string }>>;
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

  export function on(event: string, listener: (payload: any) => void): () => void;
}

declare module "host/fs" {
  export function readFileText(opts: {
    root: string;
    path: string;
    maxBytes?: number;
  }): Promise<{ content: string; truncated: boolean; sizeBytes: number }>;

  export function readFileBase64(opts: {
    path: string;
    root?: string;
    maxBytes?: number;
  }): Promise<{ base64: string; mimeType: string; sizeBytes: number }>;

  export function writeExportFile(path: string, content: string): Promise<void>;

  export function openInEditor(opts: {
    path: string;
    line?: number;
    editorCmd?: string;
  }): Promise<void>;

  export function watchPikeConfig(): Promise<void>;
  export function hostPaths(): Promise<{
    homeDir: string;
    dataDir: string;
    worktreesDir: string;
  }>;
  export function on(event: "pike_config_changed" | (string & {}), listener: () => void): () => void;
}

declare module "host/terminal" {
  export function available(): boolean;
  export function list(): string[];
  export function close(sessionId: string): boolean;
  export function write(sessionId: string, data: string): boolean;
  export function clear(sessionId: string): boolean;
  export function restart(sessionId: string, cwd?: string): boolean;
  export function on(
    event: "title" | "exit" | "bell" | (string & {}),
    listener: (payload: { sessionId: string; title?: string; exitCode?: number }) => void,
  ): () => void;
}
