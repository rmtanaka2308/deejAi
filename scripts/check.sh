#!/usr/bin/env bash
# Runs every check a pull request must pass, the same way on any machine.
# Agents and people run it before opening or updating a pull request; CI runs the fast part too.
#
#   scripts/check.sh           fast checks, then build and tests (debug)
#   scripts/check.sh --rapido  fast checks only (formatting, generated types, TypeScript)
#   scripts/check.sh --so <regex>  while working: run only the tests whose name matches (e.g. '^media\.'),
#                              building only the programs they use. It does not replace the full run before a pull request.
#
# A check that cannot run here is reported as PULADO at the end, never silently ignored.
set -euo pipefail

cd "$(dirname "$0")/.."

fast_only=false
# Read by build.cmd. Cleared first so a leftover value never shrinks a full run.
unset DEEJAI_TEST_FILTER
case "${1:-}" in
  "") ;;
  --so)
    [ -n "${2:-}" ] || { echo "Diga quais testes: scripts/check.sh --so '^media\.'" >&2; exit 2; }
    [ $# -eq 2 ] || { echo "Use um filtro só; junte as áreas assim: '^(core|media)\.'" >&2; exit 2; }
    export DEEJAI_TEST_FILTER="$2"
    ;;
  --rapido) fast_only=true ;;
  *) echo "Uso: scripts/check.sh [--rapido | --so <regex>]" >&2; exit 2 ;;
esac

skipped=()

step() { printf '\n== %s ==\n' "$1"; }

run_build_and_tests() {
  case "$(uname -s)" in
    # A cmd started from a background Git Bash does not inherit the shell's directory,
    # so call build.cmd by its full path. build.cmd switches to its own folder itself.
    MINGW* | MSYS* | CYGWIN*) cmd //c "$(cygpath -w "$PWD/build.cmd")" debug ;;
    Linux)
      cmake --preset linux-debug
      local tests=(ctest --preset linux-debug)
      if [ -n "${DEEJAI_TEST_FILTER:-}" ]; then
        cmake -DBUILD_DIR="$PWD/out/ld" "-DFILTER=$DEEJAI_TEST_FILTER" -P cmake/BuildForTests.cmake
        tests+=(--no-tests=error -R "$DEEJAI_TEST_FILTER")
      else
        cmake --build --preset linux-debug --parallel 4
      fi
      if command -v xvfb-run >/dev/null 2>&1 && [ -z "${DISPLAY:-}" ]; then
        xvfb-run -a "${tests[@]}"
      else
        "${tests[@]}"
      fi
      ;;
    *) echo "Sistema sem build configurado." ; skipped+=("build e testes") ;;
  esac
}

if [ -n "${DEEJAI_TEST_FILTER:-}" ]; then
  step "Build e só os testes que combinam com $DEEJAI_TEST_FILTER (debug)"
  run_build_and_tests
  [ "${#skipped[@]}" -eq 0 ] || exit 1
  printf '\nPARCIAL: só parte dos testes rodou. Antes do pull request, rode scripts/check.sh sem opções.\n'
  exit 0
fi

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
node --test contract/generate.test.mjs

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
node --test bridge/tests/acceptance.test.ts bridge/tests/errors.test.ts

if [ "$fast_only" = false ]; then
  step "Build e testes (debug)"
  run_build_and_tests
fi

printf '\n== Resultado ==\n'
if [ "${#skipped[@]}" -gt 0 ]; then
  for item in "${skipped[@]}"; do echo "PULADO: $item"; done
  echo "Diga no pull request o que foi pulado."
fi
echo "OK"
