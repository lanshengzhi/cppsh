#!/usr/bin/env bun
import { existsSync, statSync } from "node:fs";
import { chmod, mkdir, readFile, readdir, unlink, writeFile } from "node:fs/promises";
import path from "node:path";
import { buildOnce, DEFAULT_EXTERNALS, findHostBinary } from "../compiler/compile";
import { createAppendedBundle, createTarArchive } from "./bundle";

interface WindowConfig {
  title?: string;
  width?: number;
  height?: number;
}

interface CppshConfig {
  name?: string;
  entry?: string;
  window?: WindowConfig;
  fonts?: string[];
  assets?: string[];
  externals?: string[];
  desktop?: boolean;
}

interface TestCaseResult {
  suite: string;
  name: string;
  ok: boolean;
  ms: number;
  error: string;
}

const REPO_ROOT = path.resolve(import.meta.dir, "../..");

function printUsage(): void {
  console.log(`cppsh — native UI toolchain (TypeScript orchestrator + C++ runtime)

Usage:
  cppsh dev [entry.tsx] [--host <cppsh-host>] [--width N] [--height N] [--title STR] [--inspect]
  cppsh run [entry.tsx] [dev options...]   (alias for dev)
  cppsh build [entry.tsx] [-o dist/app.js] [--no-bytecode] [--host <cppsh-host>]
  cppsh test [pattern...] [--real-text] [--trace] [--host <cppsh-host>] [--keep]
  cppsh package [entry.tsx] [-o <output>] [--desktop] [--host <binary>]

Configuration (optional cppsh.json):
  { "name": "my-app", "entry": "src/App.tsx", "window": { "title": "My App", "width": 480, "height": 680 },
    "fonts": ["assets/fonts/*.ttf"], "assets": ["assets/**/*"], "desktop": false }
`);
}

const BOOLEAN_FLAGS = new Set(["no-bytecode", "real-text", "keep", "watch", "trace", "desktop", "inspect", "help"]);

function parseFlags(args: string[]) {
  const positional: string[] = [];
  const flags: Record<string, string | boolean> = {};
  for (let i = 0; i < args.length; i++) {
    const a = args[i];
    if (a.startsWith("--")) {
      const key = a.slice(2);
      const next = args[i + 1];
      if (next !== undefined && !next.startsWith("-") && !BOOLEAN_FLAGS.has(key)) {
        flags[key] = next;
        ++i;
      } else {
        flags[key] = true;
      }
    } else if (a === "-o") {
      flags.out = args[++i];
    } else {
      positional.push(a);
    }
  }
  return { positional, flags };
}

async function loadConfig(cwd: string): Promise<CppshConfig> {
  const file = path.join(cwd, "cppsh.json");
  if (!existsSync(file)) return {};
  return JSON.parse(await readFile(file, "utf8")) as CppshConfig;
}

function resolveEntry(cwd: string, argEntry: string | undefined, config: CppshConfig): string {
  const candidate = argEntry ?? config.entry ?? (existsSync(path.join(cwd, "App.tsx")) ? "App.tsx" : "src/App.tsx");
  const full = path.resolve(cwd, candidate);
  if (!existsSync(full)) {
    console.error(`Error: entry not found: ${full}`);
    process.exit(1);
  }
  return full;
}

async function collectFiles(cwd: string, patterns: string[]): Promise<Array<{ name: string; data: Uint8Array }>> {
  const out: Array<{ name: string; data: Uint8Array }> = [];
  const seen = new Set<string>();
  for (const pattern of patterns) {
    if (existsSync(pattern) && statSync(pattern).isDirectory()) {
      const walk = async (dir: string) => {
        for (const ent of await readdir(dir, { withFileTypes: true })) {
          const full = path.join(dir, ent.name);
          if (ent.isDirectory()) await walk(full);
          else if (ent.isFile()) {
            const rel = path.relative(cwd, full).split(path.sep).join("/");
            if (!seen.has(rel)) {
              seen.add(rel);
              out.push({ name: rel, data: new Uint8Array(await readFile(full)) });
            }
          }
        }
      };
      await walk(pattern);
      continue;
    }
    const glob = new Bun.Glob(pattern);
    for await (const match of glob.scan({ cwd, absolute: true, onlyFiles: true })) {
      const rel = path.relative(cwd, match).split(path.sep).join("/");
      if (!seen.has(rel)) {
        seen.add(rel);
        out.push({ name: rel, data: new Uint8Array(await readFile(match)) });
      }
    }
  }
  return out;
}

async function cmdBuild(cwd: string, config: CppshConfig, args: string[]): Promise<boolean> {
  const { positional, flags } = parseFlags(args);
  const entry = resolveEntry(cwd, positional[0], config);
  const outPath = path.resolve(cwd, (flags.out as string) ?? "dist/app.js");
  const hostBin = findHostBinary(flags.host as string | undefined);
  const externals = [...DEFAULT_EXTERNALS, ...(config.externals ?? [])];
  const emitBc = flags["no-bytecode"] !== true;
  if (emitBc && !hostBin) {
    console.error("Error: cppsh-host not found; build the release preset or pass --host <path>");
    return false;
  }
  return buildOnce(entry, outPath, externals, emitBc, hostBin ?? undefined);
}

async function cmdDev(cwd: string, config: CppshConfig, args: string[]): Promise<number> {
  const { positional, flags } = parseFlags(args);
  const entry = resolveEntry(cwd, positional[0], config);
  const hostBin = findHostBinary(flags.host as string | undefined);
  if (!hostBin) {
    console.error("Error: cppsh-host not found; build the release preset or pass --host <path>");
    return 1;
  }
  const outPath = path.join(cwd, "dist", "app.js");
  // compile.ts --watch performs the initial build once; wait for its output before launching the host.
  const startedAt = Date.now();
  const watchArgs = ["bun", "run", path.join(REPO_ROOT, "tools/compiler/compile.ts"), entry, "-o", outPath, "--watch"];
  for (const ext of config.externals ?? []) watchArgs.push("--external", ext);
  const child = Bun.spawn(watchArgs, {
    cwd,
    stdout: "inherit",
    stderr: "inherit",
  });
  for (let waited = 0; waited < 200; ++waited) {
    if (child.exitCode !== null) return child.exitCode ?? 1;
    if (existsSync(outPath) && statSync(outPath).mtimeMs >= startedAt - 50) break;
    await Bun.sleep(25);
  }

  const win = config.window ?? {};
  const hostArgs = [hostBin, outPath, "--watch"];
  hostArgs.push("--title", (flags.title as string) ?? win.title ?? config.name ?? "cppsh");
  if (flags.width ?? win.width) hostArgs.push("--width", String(flags.width ?? win.width));
  if (flags.height ?? win.height) hostArgs.push("--height", String(flags.height ?? win.height));
  if (flags.inspect) hostArgs.push("--inspect");

  const app = Bun.spawn(hostArgs, { cwd, stdout: "inherit", stderr: "inherit" });
  const stop = () => {
    child.kill();
    app.kill();
  };
  process.on("SIGINT", stop);
  process.on("SIGTERM", stop);
  const code = await app.exited;
  child.kill();
  return code;
}

async function findTestFiles(cwd: string, patterns: string[]): Promise<string[]> {
  const found = new Set<string>();
  if (patterns.length > 0) {
    for (const p of patterns) {
      if (existsSync(p) && statSync(p).isFile()) {
        found.add(path.resolve(cwd, p));
        continue;
      }
      if (existsSync(p) && statSync(p).isDirectory()) {
        const dirGlob = new Bun.Glob("**/*.{test,spec}.tsx");
        for await (const f of dirGlob.scan({ cwd: path.resolve(cwd, p), absolute: true, onlyFiles: true })) {
          if (!f.includes("/node_modules/") && !f.includes("/build/") && !f.includes("/dist/")) found.add(f);
        }
        continue;
      }
      const glob = new Bun.Glob(p.includes("*") ? p : `**/${p}*.{test,spec}.tsx`);
      for await (const f of glob.scan({ cwd, absolute: true, onlyFiles: true })) {
        if (!f.includes("/node_modules/") && !f.includes("/build/") && !f.includes("/dist/")) found.add(f);
      }
    }
  } else {
    // Pure .test.ts parser suites are run with `bun test`; cppsh test targets TSX UI suites by default.
    const glob = new Bun.Glob("**/*.{test,spec}.tsx");
    for await (const f of glob.scan({ cwd, absolute: true, onlyFiles: true })) {
      if (!f.includes("/node_modules/") && !f.includes("/build/") && !f.includes("/dist/")) found.add(f);
    }
  }
  return Array.from(found).sort();
}

async function cmdTest(cwd: string, config: CppshConfig, args: string[]): Promise<number> {
  const { positional, flags } = parseFlags(args);
  const hostBin = findHostBinary(flags.host as string | undefined);
  if (!hostBin) {
    console.error("Error: cppsh-host not found; build the release preset or pass --host <path>");
    return 1;
  }
  const files = await findTestFiles(cwd, positional);
  if (files.length === 0) {
    console.log("No test files found.");
    return 0;
  }

  const outDir = path.join(cwd, ".cppsh", "test");
  await mkdir(outDir, { recursive: true });
  const externals = [...DEFAULT_EXTERNALS, ...(config.externals ?? [])];
  let totalPassed = 0;
  let totalFailed = 0;

  for (const file of files) {
    const rel = path.relative(cwd, file);
    // Keep compiled outputs inside .cppsh/test even when a test lives outside cwd.
    const safeRel = rel.startsWith("..") || path.isAbsolute(rel) ? path.basename(rel) : rel;
    const outPath = path.join(outDir, safeRel.replace(/\.(tsx|ts)$/, ".js"));
    const ok = await buildOnce(file, outPath, externals, false, hostBin, true);
    if (!ok) {
      totalFailed++;
      console.error(`✗ ${rel} (compile failed)`);
      continue;
    }
    const runArgs = [hostBin, "test", outPath, "--json"];
    if (flags["real-text"]) runArgs.push("--real-text");
    if (flags.trace) runArgs.push("--trace");
    const proc = Bun.spawnSync(runArgs, { cwd, stdout: "pipe", stderr: "pipe" });
    const stderrText = proc.stderr.toString().trim();
    if (stderrText && flags.trace) {
      console.log(stderrText.split("\n").map((l) => `  ${l}`).join("\n"));
    }
    try {
      const cases = JSON.parse(proc.stdout.toString()) as TestCaseResult[];
      const passed = cases.filter((c) => c.ok).length;
      const failed = cases.length - passed;
      totalPassed += passed;
      totalFailed += failed;
      if (proc.exitCode !== 0 && failed === 0) {
        totalFailed++;
        console.error(`✗ ${rel}: cppsh-host exited with code ${proc.exitCode} despite passing tests`);
        if (stderrText) console.error(`  ${stderrText.split("\n").join("\n  ")}`);
      }
      const mark = failed === 0 && proc.exitCode === 0 ? "✓" : "✗";
      console.log(`${mark} ${rel} (${passed}/${cases.length} passed)`);
      for (const c of cases) {
        if (!c.ok) {
          console.error(`  ✗ ${c.name} (${c.ms.toFixed(2)} ms)`);
          console.error(`    ${c.error.split("\n").join("\n    ")}`);
        }
      }
    } catch {
      totalFailed++;
      console.error(`✗ ${rel}: ${proc.stderr.toString() || proc.stdout.toString()}`);
    }
    if (!flags.keep && existsSync(outPath)) await unlink(outPath);
  }

  console.log(`\nTests: ${totalPassed} passed, ${totalFailed} failed`);
  return totalFailed === 0 ? 0 : 1;
}

async function cmdPackage(cwd: string, config: CppshConfig, args: string[]): Promise<number> {
  const { positional, flags } = parseFlags(args);
  const entry = resolveEntry(cwd, positional[0], config);
  const hostBin = findHostBinary(flags.host as string | undefined);
  if (!hostBin) {
    console.error("Error: cppsh-host not found; build the release preset or pass --host <binary>");
    return 1;
  }
  const outPath = path.resolve(cwd, (flags.out as string) ?? config.name ?? "app");
  const buildDir = path.join(cwd, ".cppsh", "build");
  await mkdir(buildDir, { recursive: true });
  const jsPath = path.join(buildDir, "app.js");
  const externals = [...DEFAULT_EXTERNALS, ...(config.externals ?? [])];
  if (!(await buildOnce(entry, jsPath, externals, true, hostBin))) return 1;

  const qjsb = new Uint8Array(await readFile(jsPath.replace(/\.js$/, ".qjsb")));
  const fontEntries = await collectFiles(cwd, config.fonts ?? []);
  const assetEntries = await collectFiles(cwd, config.assets ?? []);
  const files: Record<string, Uint8Array> = {
    "app.qjsb": qjsb,
    "manifest.json": new TextEncoder().encode(JSON.stringify({
      name: config.name ?? path.basename(outPath),
      entry: "app.qjsb",
      window: {
        title: config.window?.title ?? config.name ?? "cppsh",
        width: config.window?.width ?? 480,
        height: config.window?.height ?? 680,
      },
      fonts: fontEntries.map((f) => f.name),
    })),
  };
  for (const f of [...fontEntries, ...assetEntries]) files[f.name] = f.data;

  const tar = createTarArchive(files);
  const hostBytes = new Uint8Array(await readFile(hostBin));
  const packaged = createAppendedBundle(hostBytes, tar);
  await mkdir(path.dirname(outPath), { recursive: true });
  await writeFile(outPath, packaged);
  await chmod(outPath, 0o755);
  const appName = config.name ?? path.basename(outPath);
  const mb = (packaged.byteLength / (1024 * 1024)).toFixed(2);
  console.log(`Packaged ${path.relative(cwd, outPath)} (${mb} MB, bundle ${(tar.byteLength / 1024).toFixed(1)} KB)`);
  if (flags.desktop || config.desktop) {
    const desktopPath = `${outPath}.desktop`;
    await writeFile(desktopPath, [
      "[Desktop Entry]",
      "Type=Application",
      "Version=1.0",
      `Name=${appName}`,
      `Comment=${config.window?.title ?? appName}`,
      `Exec="${outPath}"`,
      `Icon=${appName}`,
      "Categories=Utility;",
      "Terminal=false",
      "",
    ].join("\n"));
    console.log(`Desktop entry ${path.relative(cwd, desktopPath)}`);
  }
  return 0;
}

async function main(): Promise<void> {
  const [cmd, ...rest] = process.argv.slice(2);
  if (!cmd || cmd === "--help" || cmd === "-h") {
    printUsage();
    process.exit(cmd ? 0 : 1);
  }
  const cwd = process.cwd();
  const config = await loadConfig(cwd);
  let code = 0;
  switch (cmd) {
    case "build":
      code = (await cmdBuild(cwd, config, rest)) ? 0 : 1;
      break;
    case "dev":
    case "run":
      code = await cmdDev(cwd, config, rest);
      break;
    case "test":
      code = await cmdTest(cwd, config, rest);
      break;
    case "package":
      code = await cmdPackage(cwd, config, rest);
      break;
    default:
      console.error(`Unknown command: ${cmd}`);
      printUsage();
      code = 1;
  }
  process.exit(code);
}

if (import.meta.main) {
  await main();
}
