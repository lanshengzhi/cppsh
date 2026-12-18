#!/usr/bin/env bun
import ts from "typescript";
import { existsSync, watch } from "node:fs";
import { mkdir, readFile, rename, writeFile } from "node:fs/promises";
import path from "node:path";

const HOST_PRIMITIVES: Record<string, string> = {
  View: "view",
  Text: "text",
  Span: "text",
  Scroll: "scroll",
  Input: "input",
  Image: "image",
  Icon: "icon",
  Overlay: "overlay",
  Native: "native",
  Selectable: "selectable",
};

export const DEFAULT_EXTERNALS = [
  "cppsh",
  "cppsh/desktop",
  "cppsh/testing",
  "cppsh:rt",
  "nsh",
  "nsh/desktop",
  "nsh:rt",
  "host/*",
];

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

// Checks whether an AST expression is a pure JSON-like literal (safe to hoist into module-level template()).
function isPureStaticLiteral(node: ts.Expression): boolean {
  if (
    ts.isStringLiteral(node) ||
    ts.isNoSubstitutionTemplateLiteral(node) ||
    ts.isNumericLiteral(node) ||
    node.kind === ts.SyntaxKind.TrueKeyword ||
    node.kind === ts.SyntaxKind.FalseKeyword ||
    node.kind === ts.SyntaxKind.NullKeyword
  ) {
    return true;
  }
  if (
    ts.isPrefixUnaryExpression(node) &&
    (node.operator === ts.SyntaxKind.MinusToken || node.operator === ts.SyntaxKind.PlusToken) &&
    ts.isNumericLiteral(node.operand)
  ) {
    return true;
  }
  if (ts.isParenthesizedExpression(node)) {
    return isPureStaticLiteral(node.expression);
  }
  if (ts.isArrayLiteralExpression(node)) {
    return node.elements.every((el) => !ts.isSpreadElement(el) && isPureStaticLiteral(el));
  }
  if (ts.isObjectLiteralExpression(node)) {
    return node.properties.every((p) => {
      if (!ts.isPropertyAssignment(p)) return false;
      if (
        !ts.isIdentifier(p.name) &&
        !ts.isStringLiteral(p.name) &&
        !ts.isNumericLiteral(p.name)
      ) {
        return false;
      }
      // Don't hoist style objects containing `transform` (could contain animated values if nested)
      const pname = ts.isIdentifier(p.name) ? p.name.text : p.name.text;
      if (pname === "transform") return false;
      return isPureStaticLiteral(p.initializer);
    });
  }
  return false;
}

// All `onXxx` handlers (onPress, onKeyDown, onPaste, onBoundsChange, ...) are event callbacks:
// pass them directly via prop()/component props rather than wrapping them in reactive getters.
function isEventProp(name: string): boolean {
  return name.length > 2 && name.startsWith("on") && name[2] === name[2].toUpperCase();
}

export function compileTsxSource(sourceText: string, fileName: string): string {
  const f = ts.factory;
  let needsRuntime = false;
  let tempCounter = 0;
  let tmplCounter = 0;

  // Track which local identifiers were imported as View/Text/... from "cppsh"
  const primitiveBindings = new Map<string, string>();
  // Hoisted static templates: key -> { ident, declStmt }
  const hoistedTemplates = new Map<string, { ident: ts.Identifier; stmt: ts.VariableStatement }>();
  const printer = ts.createPrinter({ removeComments: true });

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

  // Try to extract a static template descriptor `[tag, styleOrNull, ...children]` for pure View/Text subtrees.
  function tryBuildStaticTemplateSpec(
    tagName: ts.JsxTagNameExpression,
    attributes: ts.JsxAttributes,
    jsxChildren: ts.NodeArray<ts.JsxChild> | undefined
  ): { expr: ts.ArrayLiteralExpression; nodeCount: number; hasContent: boolean } | null {
    if (!ts.isIdentifier(tagName)) return null;
    const prim = primitiveBindings.get(tagName.text);
    if (prim !== "view" && prim !== "text") return null;

    let styleExpr: ts.Expression = f.createNull();
    let hasStyle = false;
    for (const attr of attributes.properties) {
      if (!ts.isJsxAttribute(attr) || !ts.isIdentifier(attr.name)) return null;
      if (attr.name.text !== "style") return null;
      if (!attr.initializer || !ts.isJsxExpression(attr.initializer) || !attr.initializer.expression) {
        return null;
      }
      if (!isPureStaticLiteral(attr.initializer.expression)) return null;
      styleExpr = attr.initializer.expression;
      hasStyle = true;
    }

    const childSpecs: ts.Expression[] = [];
    let nodeCount = 1;
    if (jsxChildren) {
      for (const child of jsxChildren) {
        if (ts.isJsxText(child)) {
          const cleaned = cleanJsxText(child.getText());
          if (cleaned.length > 0) {
            childSpecs.push(f.createStringLiteral(cleaned));
            nodeCount += 1;
          }
        } else if (ts.isJsxExpression(child)) {
          if (!child.expression) continue;
          if (ts.isStringLiteral(child.expression) || ts.isNumericLiteral(child.expression)) {
            childSpecs.push(child.expression);
            nodeCount += 1;
          } else {
            return null;
          }
        } else if (ts.isJsxElement(child)) {
          const sub = tryBuildStaticTemplateSpec(
            child.openingElement.tagName,
            child.openingElement.attributes,
            child.children
          );
          if (!sub) return null;
          childSpecs.push(sub.expr);
          nodeCount += sub.nodeCount;
        } else if (ts.isJsxSelfClosingElement(child)) {
          const sub = tryBuildStaticTemplateSpec(child.tagName, child.attributes, undefined);
          if (!sub) return null;
          childSpecs.push(sub.expr);
          nodeCount += sub.nodeCount;
        } else {
          return null;
        }
      }
    }

    const elems: ts.Expression[] = [f.createStringLiteral(prim), styleExpr, ...childSpecs];
    return {
      expr: f.createArrayLiteralExpression(elems, false),
      nodeCount,
      hasContent: hasStyle || childSpecs.length > 0,
    };
  }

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
          const isControlFlow =
            (ts.isJsxElement(child) &&
              ts.isIdentifier(child.openingElement.tagName) &&
              (child.openingElement.tagName.text === "If" ||
                child.openingElement.tagName.text === "Each" ||
                child.openingElement.tagName.text === "ErrorBoundary")) ||
            (ts.isJsxSelfClosingElement(child) &&
              ts.isIdentifier(child.tagName) &&
              (child.tagName.text === "If" ||
                child.tagName.text === "Each" ||
                child.tagName.text === "ErrorBoundary"));
          out.push({ kind: isControlFlow ? "dynamic" : "static", expr });
        }
      }
      return out;
    };

    const lowerJsx = (
      tagName: ts.JsxTagNameExpression,
      attributes: ts.JsxAttributes,
      jsxChildren: ts.NodeArray<ts.JsxChild> | undefined,
      visit: (n: ts.Node) => ts.Node,
      sourceFile: ts.SourceFile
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

      // 3. Static subtree hoisting: hoist pure <View>/<Text> subtrees to template() + clone()
      const staticSpec = tryBuildStaticTemplateSpec(tagName, attributes, jsxChildren);
      if (staticSpec && staticSpec.hasContent) {
        const key = printer.printNode(ts.EmitHint.Expression, staticSpec.expr, sourceFile);
        let entry = hoistedTemplates.get(key);
        if (!entry) {
          const ident = f.createIdentifier(`_tmpl${++tmplCounter}`);
          const stmt = f.createVariableStatement(
            undefined,
            f.createVariableDeclarationList(
              [f.createVariableDeclaration(ident, undefined, undefined, rtCall("template", [staticSpec.expr]))],
              ts.NodeFlags.Const
            )
          );
          entry = { ident, stmt };
          hoistedTemplates.set(key, entry);
        }
        return rtCall("clone", [entry.ident]);
      }

      // 4. Host primitives: <View>, <Text>, <Scroll>, <Input>, <Image>, <Overlay>, <Native>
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

        const deferredRefStmts: ts.Statement[] = [];

        for (const attr of attributes.properties) {
          if (ts.isJsxSpreadAttribute(attr)) {
            const visitedExpr = ts.visitNode(attr.expression, visit) as ts.Expression;
            stmts.push(
              f.createExpressionStatement(
                rtCall("spread", [
                  elId,
                  isDynamicExpr(attr.expression) ? wrapThunk(visitedExpr) : visitedExpr,
                ])
              )
            );
            continue;
          }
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
            if (propName === "ref") {
              deferredRefStmts.push(
                f.createExpressionStatement(
                  rtCall("prop", [elId, f.createStringLiteral(propName), visitedExpr])
                )
              );
            } else if (!isEventProp(propName) && isDynamicExpr(rawExpr)) {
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

        stmts.push(...deferredRefStmts);

        // Fast path: bare element with no props/children avoids IIFE closure allocation!
        if (stmts.length === 1) {
          return rtCall("element", [f.createStringLiteral(primitiveTag)]);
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

      // 5. User / Desktop / Context / ErrorBoundary components
      const mergeParts: ts.Expression[] = [];
      let currentProps: ts.ObjectLiteralElementLike[] = [];
      const flushPropsObj = () => {
        if (currentProps.length > 0) {
          mergeParts.push(f.createObjectLiteralExpression(currentProps, true));
          currentProps = [];
        }
      };

      for (const attr of attributes.properties) {
        if (ts.isJsxSpreadAttribute(attr)) {
          flushPropsObj();
          mergeParts.push(ts.visitNode(attr.expression, visit) as ts.Expression);
          continue;
        }
        if (!ts.isJsxAttribute(attr) || !ts.isIdentifier(attr.name)) continue;
        const propName = attr.name.text;
        const init = attr.initializer;
        if (!init) {
          currentProps.push(f.createPropertyAssignment(propName, f.createTrue()));
        } else if (ts.isStringLiteral(init)) {
          currentProps.push(
            f.createPropertyAssignment(propName, f.createStringLiteral(init.text))
          );
        } else if (ts.isJsxExpression(init) && init.expression) {
          const rawExpr = init.expression;
          const visitedExpr = ts.visitNode(rawExpr, visit) as ts.Expression;
          if (propName !== "ref" && !isEventProp(propName) && isDynamicExpr(rawExpr)) {
            currentProps.push(
              f.createGetAccessorDeclaration(
                undefined,
                propName,
                [],
                undefined,
                f.createBlock([f.createReturnStatement(visitedExpr)], true)
              )
            );
          } else {
            currentProps.push(f.createPropertyAssignment(propName, visitedExpr));
          }
        }
      }

      if (jsxChildren) {
        const kids = transformChildren(jsxChildren, visit);
        // For ErrorBoundary / Context.Provider, defer children evaluation as getter/thunk
        const isDeferredChildrenComp =
          tagText === "ErrorBoundary" ||
          (ts.isPropertyAccessExpression(tagName) && tagName.name.text === "Provider");

        if (kids.length === 1) {
          const k = kids[0];
          const val = k.kind === "text" ? rtCall("text", [k.expr]) : k.expr;
          if (k.kind === "dynamic" || isDeferredChildrenComp) {
            currentProps.push(
              f.createGetAccessorDeclaration(
                undefined,
                "children",
                [],
                undefined,
                f.createBlock([f.createReturnStatement(val)], true)
              )
            );
          } else {
            currentProps.push(f.createPropertyAssignment("children", val));
          }
        } else if (kids.length > 1) {
          const arr = f.createArrayLiteralExpression(
            kids.map((k) => (k.kind === "text" ? rtCall("text", [k.expr]) : k.expr))
          );
          if (isDeferredChildrenComp) {
            currentProps.push(
              f.createGetAccessorDeclaration(
                undefined,
                "children",
                [],
                undefined,
                f.createBlock([f.createReturnStatement(arr)], true)
              )
            );
          } else {
            currentProps.push(f.createPropertyAssignment("children", arr));
          }
        }
      }

      flushPropsObj();
      const propsArg =
        mergeParts.length === 0
          ? f.createObjectLiteralExpression([], false)
          : mergeParts.length === 1
            ? mergeParts[0]
            : rtCall("merge", mergeParts);

      const compExpr = ts.visitNode(tagName, visit) as ts.Expression;
      return rtCall("component", [compExpr, propsArg]);
    };

    return (sourceFile: ts.SourceFile) => {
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

      const visit = (node: ts.Node): ts.Node => {
        if (ts.isJsxElement(node)) {
          return lowerJsx(
            node.openingElement.tagName,
            node.openingElement.attributes,
            node.children,
            visit,
            sourceFile
          );
        }
        if (ts.isJsxSelfClosingElement(node)) {
          return lowerJsx(node.tagName, node.attributes, undefined, visit, sourceFile);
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

      const rtImport = f.createImportDeclaration(
        undefined,
        f.createImportClause(
          false,
          undefined,
          f.createNamespaceImport(f.createIdentifier("__cppsh_rt"))
        ),
        f.createStringLiteral("cppsh:rt")
      );
      const tmplStmts = Array.from(hoistedTemplates.values()).map((e) => e.stmt);
      return f.updateSourceFile(visited, [rtImport, ...tmplStmts, ...visited.statements]);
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

// In test bundles, Bun.build would otherwise hoist external `host/*` static imports from
// dynamically imported components above `mock.module()` calls. Rewriting them to module-level
// `await import("host/...")` keeps resolution lazy so mocks registered before `import()` apply.
function deferHostModuleImports(sourceText: string, fileName: string): string {
  const result = ts.transpileModule(sourceText, {
    fileName,
    compilerOptions: {
      target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.ESNext,
      verbatimModuleSyntax: false,
    },
    transformers: {
      before: [
        (ctx) => {
          const f = ctx.factory;
          const dynImport = (spec: string) =>
            f.createAwaitExpression(
              f.createCallExpression(
                f.createToken(ts.SyntaxKind.ImportKeyword) as unknown as ts.Expression,
                undefined,
                [
                f.createStringLiteral(spec),
              ])
            );
          const constDecl = (name: ts.BindingName, init: ts.Expression) =>
            f.createVariableStatement(
              undefined,
              f.createVariableDeclarationList(
                [f.createVariableDeclaration(name, undefined, undefined, init)],
                ts.NodeFlags.Const
              )
            );
          return (sf) => {
            const stmts: ts.Statement[] = [];
            for (const stmt of sf.statements) {
              if (
                ts.isImportDeclaration(stmt) &&
                ts.isStringLiteral(stmt.moduleSpecifier) &&
                stmt.moduleSpecifier.text.startsWith("host/") &&
                !stmt.importClause?.isTypeOnly
              ) {
                const spec = stmt.moduleSpecifier.text;
                const clause = stmt.importClause;
                if (
                  clause?.namedBindings &&
                  ts.isNamedImports(clause.namedBindings) &&
                  !clause.name &&
                  clause.namedBindings.elements.every((el) => el.isTypeOnly)
                ) {
                  continue;
                }
                if (!clause) {
                  stmts.push(f.createExpressionStatement(dynImport(spec)));
                  continue;
                }
                const modId = f.createUniqueName("__host_mod");
                stmts.push(constDecl(modId, dynImport(spec)));
                if (clause.name) {
                  stmts.push(
                    constDecl(clause.name, f.createPropertyAccessExpression(modId, "default"))
                  );
                }
                if (clause.namedBindings) {
                  if (ts.isNamespaceImport(clause.namedBindings)) {
                    stmts.push(constDecl(clause.namedBindings.name, modId));
                  } else {
                    for (const el of clause.namedBindings.elements) {
                      if (el.isTypeOnly) continue;
                      const prop = el.propertyName ? el.propertyName.text : el.name.text;
                      stmts.push(
                        constDecl(el.name, f.createPropertyAccessExpression(modId, prop))
                      );
                    }
                  }
                }
                continue;
              }
              stmts.push(stmt);
            }
            return f.updateSourceFile(sf, stmts);
          };
        },
      ],
    },
  });
  return result.outputText;
}

export function findHostBinary(explicitPath?: string): string | null {
  if (explicitPath && existsSync(explicitPath)) return path.resolve(explicitPath);
  const repoRoot = path.resolve(import.meta.dir, "../..");
  const candidates: string[] = [];
  for (const root of [process.cwd(), repoRoot]) {
    candidates.push(
      path.resolve(root, "build/release/apps/host/cppsh-host"),
      path.resolve(root, "build/debug/apps/host/cppsh-host"),
      path.resolve(root, "build/debug-asan/apps/host/cppsh-host")
    );
  }
  for (const c of candidates) {
    if (existsSync(c)) return c;
  }
  return null;
}

export async function buildOnce(
  entryPath: string,
  outPath: string,
  externals: string[],
  emitBytecode: boolean,
  hostBin?: string,
  testMode = false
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
          if (testMode) {
            build.onResolve({ filter: /^bun:test$/ }, () => ({
              path: "cppsh/testing",
              external: true,
            }));
          }
          build.onLoad(
            { filter: testMode ? /\.(tsx|ts|jsx|mjs|js)$/ : /\.(tsx|jsx)$/ },
            async (loadArgs) => {
              if (loadArgs.path.endsWith(".d.ts")) return undefined;
              const src = await readFile(loadArgs.path, "utf8");
              let compiled = /\.(tsx|jsx)$/.test(loadArgs.path)
                ? compileTsxSource(src, loadArgs.path)
                : src;
              if (testMode) compiled = deferHostModuleImports(compiled, loadArgs.path);
              return { contents: compiled, loader: "js" };
            }
          );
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

  if (emitBytecode) {
    const bin = findHostBinary(hostBin);
    if (!bin) {
      console.error("Error: --bytecode requires cppsh-host binary (pass --host <path> or build release preset)");
      return false;
    }
    const bcPath = outPath.replace(/\.js$/, ".qjsb");
    const proc = Bun.spawnSync([bin, outPath, "--emit-bytecode", bcPath], {
      stdout: "inherit",
      stderr: "inherit",
    });
    if (proc.exitCode !== 0) return false;
  }

  return true;
}

async function main() {
  const args = process.argv.slice(2);
  if (args.length < 1) {
    console.error(
      "Usage: bun run tools/compiler/compile.ts <entry.tsx> [-o <out.js>] [--external <mod>] [--bytecode] [--host <cppsh-host>] [--watch] [--test]"
    );
    process.exit(1);
  }

  const entryPath = path.resolve(args[0]);
  let outPath = path.join(path.dirname(entryPath), "dist", "app.js");
  let watchMode = false;
  let emitBytecode = false;
  let testMode = false;
  let hostBin: string | undefined;
  const externals = [...DEFAULT_EXTERNALS];
  for (let i = 1; i < args.length; i++) {
    if ((args[i] === "-o" || args[i] === "--out") && i + 1 < args.length) {
      outPath = path.resolve(args[++i]);
    } else if ((args[i] === "--external" || args[i] === "-e") && i + 1 < args.length) {
      externals.push(args[++i]);
    } else if (args[i] === "--bytecode" || args[i] === "-b") {
      emitBytecode = true;
    } else if (args[i] === "--host" && i + 1 < args.length) {
      hostBin = path.resolve(args[++i]);
    } else if (args[i] === "--watch" || args[i] === "-w") {
      watchMode = true;
    } else if (args[i] === "--test") {
      testMode = true;
    }
  }

  const ok = await buildOnce(entryPath, outPath, externals, emitBytecode, hostBin, testMode);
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
      void buildOnce(entryPath, outPath, externals, emitBytecode, hostBin, testMode);
    }, 50);
  });
}

if (import.meta.main) {
  main();
}
