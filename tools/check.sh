#!/usr/bin/env bash
# Static gates for cppsh: TypeScript typecheck + clang-format (new files) + clang-tidy (changed C++).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

TSC="$ROOT_DIR/tools/compiler/node_modules/.bin/tsc"
if [[ ! -x "$TSC" ]]; then
  echo "Installing compiler dependencies..."
  (cd tools/compiler && bun install --frozen-lockfile 2>/dev/null || bun install)
fi

echo "[check] 1/3 TypeScript typecheck (tools/)"
"$TSC" -p tools/tsconfig.json --noEmit

echo "[check] 2/3 clang-format check (new C++ files)"
mapfile -t UNTRACKED_CPP < <(git ls-files --others --exclude-standard -- '*.cpp' '*.hpp')
if ((${#UNTRACKED_CPP[@]} > 0)); then
  clang-format --dry-run --Werror "${UNTRACKED_CPP[@]}"
fi

echo "[check] 3/3 clang-tidy (changed & new C++ sources)"
BUILD_DIR="${CPPSH_BUILD_DIR:-$ROOT_DIR/build/debug-asan}"
if [[ ! -f "$BUILD_DIR/compile_commands.json" ]]; then
  cmake -S . -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCPPSH_ENABLE_ASAN=ON
fi

mapfile -t CHANGED_CPP < <(
  {
    git diff --name-only --diff-filter=ACMR HEAD -- '*.cpp'
    git ls-files --others --exclude-standard -- '*.cpp'
  } | sort -u | grep -E '^(libs|apps|tests)/' || true
)

if ((${#CHANGED_CPP[@]} > 0)); then
  clang-tidy -p "$BUILD_DIR" \
    --warnings-as-errors='clang-analyzer-*,bugprone-*,modernize-use-nullptr' \
    "${CHANGED_CPP[@]}"
fi

echo "[check] All static gates passed."
