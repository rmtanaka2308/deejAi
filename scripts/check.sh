#!/usr/bin/env bash
# Runs every check a pull request must pass, the same way on any machine.
# Agents and people run it before opening or updating a pull request; CI runs the fast part too.
#
#   scripts/check.sh           fast checks, then build and tests (debug)
#   scripts/check.sh --rapido  fast checks only (formatting, generated types, TypeScript)
#
# A check that cannot run here is reported as PULADO at the end, never silently ignored.
set -euo pipefail

cd "$(dirname "$0")/.."

fast_only=false
case "${1:-}" in
  "") ;;
  --rapido) fast_only=true ;;
  *) echo "Uso: scripts/check.sh [--rapido]" >&2; exit 2 ;;
esac

skipped=()

step() { printf '\n== %s ==\n' "$1"; }

step "Formatação C++ (clang-format-18)"
# CI pins version 18 because other versions format differently.
if command -v clang-format-18 >/dev/null 2>&1; then
  mapfile -d '' cpp_files < <(git ls-files -z '*.h' '*.hpp' '*.hh' '*.c' '*.cc' '*.cpp' '*.cxx')
  # An empty list would make clang-format read stdin and pass.
  [ "${#cpp_files[@]}" -gt 0 ] || { echo "Nenhum arquivo C++ encontrado." >&2; exit 1; }
  clang-format-18 --dry-run --Werror --style=file "${cpp_files[@]}"
else
  echo "clang-format-18 não encontrado."
  skipped+=("formatação C++ (a CI confere)")
fi

step "Tipos gerados dos comandos"
node contract/generate.mjs --check

step "Limpeza do cache do vcpkg"
bash scripts/prune-vcpkg-cache.test.sh

step "TypeScript"
# Reinstall when the manifest changed after the last install, so tsc never checks stale packages.
if [ ! -f ui/node_modules/.package-lock.json ] || [ ui/package.json -nt ui/node_modules/.package-lock.json ] \
  || [ ui/package-lock.json -nt ui/node_modules/.package-lock.json ]; then
  npm --prefix ui ci --no-audit --no-fund
fi
npm --prefix ui exec tsc -- --noEmit -p ui
npm --prefix ui exec tsc -- --noEmit -p bridge

step "Ponte de agentes (aceite)"
node --test bridge/tests/acceptance.test.ts

if [ "$fast_only" = false ]; then
  step "Build e testes (debug)"
  case "$(uname -s)" in
    # A cmd started from a background Git Bash does not inherit the shell's directory,
    # so call build.cmd by its full path. build.cmd switches to its own folder itself.
    MINGW* | MSYS* | CYGWIN*) cmd //c "$(cygpath -w "$PWD/build.cmd")" debug ;;
    Linux)
      cmake --preset linux-debug
      cmake --build --preset linux-debug --parallel 4
      if command -v xvfb-run >/dev/null 2>&1 && [ -z "${DISPLAY:-}" ]; then
        xvfb-run -a ctest --preset linux-debug
      else
        ctest --preset linux-debug
      fi
      ;;
    *) echo "Sistema sem build configurado." ; skipped+=("build e testes") ;;
  esac
fi

printf '\n== Resultado ==\n'
if [ "${#skipped[@]}" -gt 0 ]; then
  for item in "${skipped[@]}"; do echo "PULADO: $item"; done
  echo "Diga no pull request o que foi pulado."
fi
echo "OK"
