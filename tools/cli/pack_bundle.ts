#!/usr/bin/env bun
// Build-time Bundle -> C++ array generator used by cmake/CppshApp.cmake (cppsh_embed_app).
import { readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import { buildOnce, DEFAULT_EXTERNALS } from "../compiler/compile";
import { createTarArchive, tarToCppArray } from "./bundle";

function parseArgs(argv: string[]) {
  const out: Record<string, string> = {};
  for (let i = 0; i < argv.length; i += 2) {
    out[argv[i].replace(/^--/, "")] = argv[i + 1];
  }
  return out;
}

async function main() {
  const args = parseArgs(process.argv.slice(2));
  const entry = path.resolve(args.entry);
  const outCpp = path.resolve(args.out);
  const cwd = path.resolve(args.cwd ?? process.cwd());
  const hostBin = args.host ? path.resolve(args.host) : undefined;

  const tag = (args.tag ?? "embedded").replace(/[^a-zA-Z0-9_-]/g, "_");
  const qjsbPath = path.join(path.dirname(outCpp), `${tag}.qjsb`);
  const ok = await buildOnce(entry, path.join(path.dirname(outCpp), `${tag}.js`), DEFAULT_EXTERNALS, true, hostBin);
  if (!ok) process.exit(1);

  const files: Record<string, Uint8Array> = {
    "app.qjsb": new Uint8Array(await readFile(qjsbPath)),
  };
  const fontNames: string[] = [];
  for (const [spec, isFont] of [[args.fonts, true], [args.assets, false]] as const) {
    if (!spec) continue;
    for (const item of spec.split(";").filter(Boolean)) {
      const full = path.resolve(cwd, item);
      const rel = path.relative(cwd, full).split(path.sep).join("/");
      files[rel] = new Uint8Array(await readFile(full));
      if (isFont && !fontNames.includes(rel)) fontNames.push(rel);
    }
  }
  files["manifest.json"] = new TextEncoder().encode(JSON.stringify({
    name: args.name ?? "embedded-app",
    entry: "app.qjsb",
    fonts: fontNames,
  }));

  const tar = createTarArchive(files);
  const cpp = tarToCppArray(tar, args.namespace ?? "cppsh::embedded", args.symbol ?? "kEmbeddedBundle");
  await writeFile(outCpp, cpp);
  console.log(`Embedded Bundle -> ${outCpp} (${tar.byteLength} bytes TAR)`);
}

if (import.meta.main) await main();
