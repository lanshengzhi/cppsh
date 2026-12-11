#!/usr/bin/env bun
import ts from "typescript";
import { watch } from "node:fs";
import { mkdir, readFile, rename, writeFile } from "node:fs/promises";
import path from "node:path";

const HOST_PRIMITIVES: Record<string, string> = {
  View: "view",
  Text: "text",
  Scroll: "scroll",
  Input: "input",
  Image: "image",
  Overlay: "overlay",
  Native: "native",
};

const DEFAULT_EXTERNALS = ["cppsh", "cppsh/desktop", "cppsh:rt", "nsh", "nsh/desktop", "nsh:rt"];

// Babel/React JSX text whitespace normalization (matches nsh-bundler's jsx.rs)
function cleanJsxText(raw: string): string {
  const lines = raw.split(/\r\n|\n|\r/);
  let lastNonEmpty = -1;
  for (let i = 0; i < lines.length; i++) {
    if (/[^ \t]/.test(lines[i])) lastNonEmpty = i;
  }
  let out = "";
  for (let i = 0; i < lines.length; i++) {
    let line = lines[i].replace(/\t/g, " ");
    if (i > 0) line = line.replace(/^ +/, "");
    if (i < lines.length - 1) line = line.replace(/ +$/, "");
    if (line.length > 0) {
      if (out.length > 0) out += " ";
      out += line;
    }
  }
  return lastNonEmpty === -1 ? "" : out;
}

// Solid/NSH dynamic expression rule: dynamic if it calls a function or reads a property outside nested functions.
function isDynamicExpr(node: ts.Node): boolean {
  if (
    ts.isArrowFunction(node) ||
    ts.isFunctionExpression(node) ||
    ts.isClassExpression(node)
  ) {
    return false;
  }
  if (
    ts.isCallExpression(node) ||
    ts.isPropertyAccessExpression(node) ||
    ts.isElementAccessExpression(node) ||
    ts.isOptionalChain(node)
  ) {
    return true;
  }
  let dynamic = false;
  ts.forEachChild(node, (child) => {
    if (!dynamic && isDynamicExpr(child)) {
      dynamic = true;
    }
  });
  return dynamic;
}

function isEventProp(name: string): boolean {
  return name.length > 2 && name.startsWith("on") && name[2] === name[2].toUpperCase();
}

export function compileTsxSource(sourceText: string, fileName: string): string {
  const f = ts.factory;
  let needsRuntime = false;
  let tempCounter = 0;

  // Track which local identifiers were imported as View/Text from "cppsh"
  const primitiveBindings = new Map<string, string>();

  const rtIdent = () => {
    needsRuntime = true;
    return f.createIdentifier("__cppsh_rt");
  };

  const rtCall = (method: string, args: ts.Expression[]) =>
    f.createCallExpression(f.createPropertyAccessExpression(rtIdent(), method), undefined, args);

  const wrapThunk = (expr: ts.Expression) =>
    f.createArrowFunction(
      undefined,
      undefined,
      [],
      undefined,
      f.createToken(ts.SyntaxKind.EqualsGreaterThanToken),
      expr
    );

  const transformer: ts.TransformerFactory<ts.SourceFile> = (context) => {
    const transformChildren = (
      children: ts.NodeArray<ts.JsxChild>,
      visitChild: (n: ts.Node) => ts.Node
    ): { kind: "text" | "static" | "dynamic"; expr: ts.Expression }[] => {
      const out: { kind: "text" | "static" | "dynamic"; expr: ts.Expression }[] = [];
      for (const child of children) {
        if (ts.isJsxText(child)) {
          const cleaned = cleanJsxText(child.getText());
          if (cleaned.length > 0) {
            out.push({ kind: "text", expr: f.createStringLiteral(cleaned) });
          }
        } else if (ts.isJsxExpression(child)) {
          if (!child.expression) continue;
          const expr = ts.visitNode(child.expression, visitChild) as ts.Expression;
          if (isDynamicExpr(child.expression)) {
            out.push({ kind: "dynamic", expr: wrapThunk(expr) });
          } else {
            out.push({ kind: "static", expr });
          }
        } else if (ts.isJsxElement(child) || ts.isJsxSelfClosingElement(child) || ts.isJsxFragment(child)) {
          const expr = ts.visitNode(child, visitChild) as ts.Expression;
          // cond() and each() return dynamic accessors
          const isControlFlow =
            (ts.isJsxElement(child) &&
              ts.isIdentifier(child.openingElement.tagName) &&
              (child.openingElement.tagName.text === "If" ||
                child.openingElement.tagName.text === "Each")) ||
            (ts.isJsxSelfClosingElement(child) &&
              ts.isIdentifier(child.tagName) &&
              (child.tagName.text === "If" || child.tagName.text === "Each"));
          out.push({ kind: isControlFlow ? "dynamic" : "static", expr });
        }
      }
      return out;
    };

    const lowerJsx = (
      tagName: ts.JsxTagNameExpression,
      attributes: ts.JsxAttributes,
      jsxChildren: ts.NodeArray<ts.JsxChild> | undefined,
      visit: (n: ts.Node) => ts.Node
    ): ts.Expression => {
      const tagText = ts.isIdentifier(tagName) ? tagName.text : null;

      // 1. <If when={...} else={...}>{...}</If>
      if (tagText === "If") {
        let whenExpr: ts.Expression = f.createFalse();
        let elseExpr: ts.Expression | undefined;
        for (const attr of attributes.properties) {
          if (!ts.isJsxAttribute(attr) || !ts.isIdentifier(attr.name)) continue;
          const name = attr.name.text;
          const init = attr.initializer;
          if (name === "when" && init && ts.isJsxExpression(init) && init.expression) {
            whenExpr = ts.visitNode(init.expression, visit) as ts.Expression;
          } else if (name === "else" && init) {
            if (ts.isJsxExpression(init) && init.expression) {
              elseExpr = wrapThunk(ts.visitNode(init.expression, visit) as ts.Expression);
            } else if (ts.isStringLiteral(init)) {
              elseExpr = wrapThunk(rtCall("text", [f.createStringLiteral(init.text)]));
            }
          }
        }

        const kids = jsxChildren ? transformChildren(jsxChildren, visit) : [];
        let thenExpr: ts.Expression = wrapThunk(f.createNull());
        if (kids.length === 1) {
          const k = kids[0];
          if (k.kind === "static" && (ts.isArrowFunction(k.expr) || ts.isFunctionExpression(k.expr))) {
            thenExpr = k.expr;
          } else if (k.kind === "text") {
            thenExpr = wrapThunk(rtCall("text", [k.expr]));
          } else {
            thenExpr = wrapThunk(k.expr);
          }
        } else if (kids.length > 1) {
          thenExpr = wrapThunk(
            f.createArrayLiteralExpression(
              kids.map((k) => (k.kind === "text" ? rtCall("text", [k.expr]) : k.expr))
            )
          );
        }

        const args: ts.Expression[] = [wrapThunk(whenExpr), thenExpr];
        if (elseExpr) args.push(elseExpr);
        return rtCall("cond", args);
      }

      // 2. <Each of={...} key={...}>{(item, index) => ...}</Each>
      if (tagText === "Each") {
        let ofExpr: ts.Expression = f.createArrayLiteralExpression([]);
        let keyExpr: ts.Expression | undefined;
        for (const attr of attributes.properties) {
          if (!ts.isJsxAttribute(attr) || !ts.isIdentifier(attr.name)) continue;
          if (
            attr.name.text === "of" &&
            attr.initializer &&
            ts.isJsxExpression(attr.initializer) &&
            attr.initializer.expression
          ) {
            ofExpr = ts.visitNode(attr.initializer.expression, visit) as ts.Expression;
          } else if (
            attr.name.text === "key" &&
            attr.initializer &&
            ts.isJsxExpression(attr.initializer) &&
            attr.initializer.expression
          ) {
            keyExpr = ts.visitNode(attr.initializer.expression, visit) as ts.Expression;
          }
        }
        const kids = jsxChildren ? transformChildren(jsxChildren, visit) : [];
        const mapFn = kids.length > 0 ? kids[0].expr : wrapThunk(f.createNull());
        const args: ts.Expression[] = [wrapThunk(ofExpr), mapFn];
        if (keyExpr) args.push(keyExpr);
        return rtCall("each", args);
      }

      // 3. Host primitives: <View>, <Text>
      const primitiveTag = tagText ? primitiveBindings.get(tagText) : undefined;
      if (primitiveTag) {
        const elName = `_el${++tempCounter}`;
        const elId = f.createIdentifier(elName);
        const stmts: ts.Statement[] = [
          f.createVariableStatement(
            undefined,
            f.createVariableDeclarationList(
              [
                f.createVariableDeclaration(
                  elId,
                  undefined,
                  undefined,
                  rtCall("element", [f.createStringLiteral(primitiveTag)])
                ),
              ],
              ts.NodeFlags.Const
            )
          ),
        ];

        for (const attr of attributes.properties) {
          if (!ts.isJsxAttribute(attr) || !ts.isIdentifier(attr.name)) continue;
          const propName = attr.name.text;
          const init = attr.initializer;
          if (!init) {
            stmts.push(
              f.createExpressionStatement(
                rtCall("prop", [elId, f.createStringLiteral(propName), f.createTrue()])
              )
            );
          } else if (ts.isStringLiteral(init)) {
            stmts.push(
              f.createExpressionStatement(
                rtCall("prop", [
                  elId,
                  f.createStringLiteral(propName),
                  f.createStringLiteral(init.text),
                ])
              )
            );
          } else if (ts.isJsxExpression(init) && init.expression) {
            const rawExpr = init.expression;
            const visitedExpr = ts.visitNode(rawExpr, visit) as ts.Expression;
            if (!isEventProp(propName) && isDynamicExpr(rawExpr)) {
              stmts.push(
                f.createExpressionStatement(
                  rtCall("bindProp", [
                    elId,
                    f.createStringLiteral(propName),
                    wrapThunk(visitedExpr),
                  ])
                )
              );
            } else {
              stmts.push(
                f.createExpressionStatement(
                  rtCall("prop", [elId, f.createStringLiteral(propName), visitedExpr])
                )
              );
            }
          }
        }

        if (jsxChildren) {
          for (const child of transformChildren(jsxChildren, visit)) {
            if (child.kind === "text") {
              stmts.push(
                f.createExpressionStatement(
                  rtCall("append", [elId, rtCall("text", [child.expr])])
                )
              );
            } else if (child.kind === "dynamic") {
              stmts.push(f.createExpressionStatement(rtCall("insert", [elId, child.expr])));
            } else {
              stmts.push(f.createExpressionStatement(rtCall("append", [elId, child.expr])));
            }
          }
        }

        stmts.push(f.createReturnStatement(elId));
        return f.createCallExpression(
          f.createParenthesizedExpression(
            f.createArrowFunction(
              undefined,
              undefined,
              [],
              undefined,
              f.createToken(ts.SyntaxKind.EqualsGreaterThanToken),
              f.createBlock(stmts, true)
            )
          ),
          undefined,
          []
        );
      }

      // 4. User / Desktop components: <Button ... />, <Window ...>{App}</Window>
      const propsEntries: ts.ObjectLiteralElementLike[] = [];
      for (const attr of attributes.properties) {
        if (!ts.isJsxAttribute(attr) || !ts.isIdentifier(attr.name)) continue;
        const propName = attr.name.text;
        const init = attr.initializer;
        if (!init) {
          propsEntries.push(f.createPropertyAssignment(propName, f.createTrue()));
        } else if (ts.isStringLiteral(init)) {
          propsEntries.push(
            f.createPropertyAssignment(propName, f.createStringLiteral(init.text))
          );
        } else if (ts.isJsxExpression(init) && init.expression) {
          const rawExpr = init.expression;
          const visitedExpr = ts.visitNode(rawExpr, visit) as ts.Expression;
          if (!isEventProp(propName) && isDynamicExpr(rawExpr)) {
            propsEntries.push(
              f.createGetAccessorDeclaration(
                undefined,
                propName,
                [],
                undefined,
                f.createBlock([f.createReturnStatement(visitedExpr)], true)
              )
            );
          } else {
            propsEntries.push(f.createPropertyAssignment(propName, visitedExpr));
          }
        }
      }

      if (jsxChildren) {
        const kids = transformChildren(jsxChildren, visit);
        if (kids.length === 1) {
          const k = kids[0];
          const val = k.kind === "text" ? rtCall("text", [k.expr]) : k.expr;
          if (k.kind === "dynamic") {
            propsEntries.push(
              f.createGetAccessorDeclaration(
                undefined,
                "children",
                [],
                undefined,
                f.createBlock([f.createReturnStatement(val)], true)
              )
            );
          } else {
            propsEntries.push(f.createPropertyAssignment("children", val));
          }
        } else if (kids.length > 1) {
          propsEntries.push(
            f.createPropertyAssignment(
              "children",
              f.createArrayLiteralExpression(
                kids.map((k) => (k.kind === "text" ? rtCall("text", [k.expr]) : k.expr))
              )
            )
          );
        }
      }

      const compExpr = ts.visitNode(tagName, visit) as ts.Expression;
      return rtCall("component", [compExpr, f.createObjectLiteralExpression(propsEntries, true)]);
    };

    return (sourceFile: ts.SourceFile) => {
      // Collect imports of View / Text from "cppsh" (or "nsh")
      for (const stmt of sourceFile.statements) {
        if (
          ts.isImportDeclaration(stmt) &&
          ts.isStringLiteral(stmt.moduleSpecifier) &&
          (stmt.moduleSpecifier.text === "cppsh" || stmt.moduleSpecifier.text === "nsh") &&
          stmt.importClause?.namedBindings &&
          ts.isNamedImports(stmt.importClause.namedBindings)
        ) {
          for (const spec of stmt.importClause.namedBindings.elements) {
            const imported = spec.propertyName ? spec.propertyName.text : spec.name.text;
            const local = spec.name.text;
            if (imported in HOST_PRIMITIVES) {
              primitiveBindings.set(local, HOST_PRIMITIVES[imported]);
            }
          }
        }
      }

      const visit: ts.Visitor = (node) => {
        if (ts.isJsxElement(node)) {
          return lowerJsx(node.openingElement.tagName, node.openingElement.attributes, node.children, visit);
        }
        if (ts.isJsxSelfClosingElement(node)) {
          return lowerJsx(node.tagName, node.attributes, undefined, visit);
        }
        if (ts.isJsxFragment(node)) {
          const kids = transformChildren(node.children, visit);
          return f.createArrayLiteralExpression(
            kids.map((k) => (k.kind === "text" ? rtCall("text", [k.expr]) : k.expr))
          );
        }
        return ts.visitEachChild(node, visit, context);
      };

      const visited = ts.visitNode(sourceFile, visit) as ts.SourceFile;
      if (!needsRuntime) return visited;

      // Prepend `import * as __cppsh_rt from "cppsh:rt";`
      const rtImport = f.createImportDeclaration(
        undefined,
        f.createImportClause(
          false,
          undefined,
          f.createNamespaceImport(f.createIdentifier("__cppsh_rt"))
        ),
        f.createStringLiteral("cppsh:rt")
      );
      return f.updateSourceFile(visited, [rtImport, ...visited.statements]);
    };
  };

  const result = ts.transpileModule(sourceText, {
    fileName,
    compilerOptions: {
      target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.ESNext,
      jsx: ts.JsxEmit.Preserve,
      verbatimModuleSyntax: false,
    },
    transformers: {
      before: [transformer],
    },
  });

  return result.outputText;
}

async function buildOnce(
  entryPath: string,
  outPath: string,
  externals: string[]
): Promise<boolean> {
  const t0 = performance.now();
  const buildResult = await Bun.build({
    entrypoints: [entryPath],
    target: "browser",
    format: "esm",
    external: externals,
    plugins: [
      {
        name: "cppsh-tsx",
        setup(build) {
          build.onLoad({ filter: /\.(tsx|jsx)$/ }, async (loadArgs) => {
            const src = await readFile(loadArgs.path, "utf8");
            const compiled = compileTsxSource(src, loadArgs.path);
            return { contents: compiled, loader: "js" };
          });
        },
      },
    ],
  });

  if (!buildResult.success) {
    for (const log of buildResult.logs) {
      console.error(log);
    }
    return false;
  }

  const output = await buildResult.outputs[0].text();
  await mkdir(path.dirname(outPath), { recursive: true });
  const tmpPath = `${outPath}.tmp.${process.pid}`;
  await writeFile(tmpPath, output, "utf8");
  await rename(tmpPath, outPath);
  const ms = (performance.now() - t0).toFixed(1);
  console.log(
    `Compiled ${path.relative(process.cwd(), entryPath)} -> ${path.relative(process.cwd(), outPath)} (${output.length} bytes, ${ms} ms)`
  );
  return true;
}

async function main() {
  const args = process.argv.slice(2);
  if (args.length < 1) {
    console.error(
      "Usage: bun run tools/compiler/compile.ts <entry.tsx> [-o <out.js>] [--external <mod>] [--watch]"
    );
    process.exit(1);
  }

  const entryPath = path.resolve(args[0]);
  let outPath = path.join(path.dirname(entryPath), "dist", "app.js");
  let watchMode = false;
  const externals = [...DEFAULT_EXTERNALS];
  for (let i = 1; i < args.length; i++) {
    if ((args[i] === "-o" || args[i] === "--out") && i + 1 < args.length) {
      outPath = path.resolve(args[++i]);
    } else if ((args[i] === "--external" || args[i] === "-e") && i + 1 < args.length) {
      externals.push(args[++i]);
    } else if (args[i] === "--watch" || args[i] === "-w") {
      watchMode = true;
    }
  }

  const ok = await buildOnce(entryPath, outPath, externals);
  if (!watchMode) {
    if (!ok) process.exit(1);
    return;
  }

  const watchDir = path.dirname(entryPath);
  const outDir = path.dirname(outPath);
  console.log(`Watching ${path.relative(process.cwd(), watchDir)} for changes...`);
  let timer: ReturnType<typeof setTimeout> | null = null;
  watch(watchDir, { recursive: true }, (_event, filename) => {
    if (!filename) return;
    const full = path.resolve(watchDir, filename);
    if (full.startsWith(outDir)) return;
    if (!/\.(tsx|ts|jsx|js)$/.test(filename)) return;
    if (timer) clearTimeout(timer);
    timer = setTimeout(() => {
      void buildOnce(entryPath, outPath, externals);
    }, 50);
  });
}

if (import.meta.main) {
  main();
}
