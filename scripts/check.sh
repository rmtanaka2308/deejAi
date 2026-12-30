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
unset DEEJAI_TEST_FILTER DEEJAI_TEST_EXCLUDE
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
        cmake -DBUILD_DIR="$PWD/out/ld" -P cmake/BuildForTests.cmake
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

check_cpp_format() {
  mapfile -d '' cpp_files < <(git ls-files -z '*.h' '*.hpp' '*.hh' '*.c' '*.cc' '*.cpp' '*.cxx')
  # An empty list would make clang-format read stdin and pass.
  [ "${#cpp_files[@]}" -gt 0 ] || { echo "Nenhum arquivo C++ encontrado." >&2; return 1; }
  clang-format-18 --dry-run --Werror --style=file "${cpp_files[@]}"
}

# std::llround gives a long long, which is std::int64_t on Windows and another type on Linux. Mixed in std::min, std::max
# or std::clamp, it compiles here and breaks the build there.
check_rounding() {
  local found
  found=$(git grep -nE 'std::(min|max|clamp)\(.*std::llround' -- '*.cpp' '*.h' ':!third_party' |
    grep -v 'static_cast<[^>]*>(std::llround') || return 0
  printf '%s\n' "$found"
  echo 'Guarde o std::llround em um const std::int64_t, ou escreva std::min<std::int64_t>(...). Sem isso, não compila no Linux.'
  return 1
}

check_contract() {
  node contract/generate.mjs --check && node --test contract/generate.test.mjs
}

# These checks only read the repository, so they run at the same time and the wait is the slowest one, not the sum.
# Each writes to its own file, printed whole and in order, and all of them finish before a failure stops the script.
logs=$(mktemp -d)
# Stopping the script stops the checks too, instead of leaving them running with nobody reading.
trap 'kill $(jobs -p) 2>/dev/null || true; rm -rf "$logs" || true' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
names=()
pids=()
failed=()

start() {
  local name="$1"
  shift
  "$@" >"$logs/${#names[@]}" 2>&1 &
  pids[${#names[@]}]=$!
  names+=("$name")
}

# Waits for the checks started so far and prints them.
collect() {
  local i result
  for i in "${!pids[@]}"; do
    result=0
    wait "${pids[$i]}" || result=$?
    step "${names[$i]}"
    cat "$logs/$i"
    [ "$result" -eq 0 ] || failed+=("${names[$i]} (saiu com $result)")
    unset "pids[$i]"
  done
}

# Reinstall when the manifest changed after the last install, so tsc never checks stale packages.
if [ ! -f ui/node_modules/.package-lock.json ] || [ ui/package.json -nt ui/node_modules/.package-lock.json ] \
  || [ ui/package-lock.json -nt ui/node_modules/.package-lock.json ]; then
  step "Pacotes da interface"
  npm --prefix ui ci --no-audit --no-fund
fi

# CI pins version 18 because other versions format differently.
if command -v clang-format-18 >/dev/null 2>&1; then
  start "Formatação C++ (clang-format-18)" check_cpp_format
else
  echo "clang-format-18 não encontrado."
  skipped+=("formatação C++ (a CI confere)")
fi
start "Arredondamento que só compila no Windows" check_rounding
start "Tipos gerados dos comandos" check_contract
start "Limpeza do cache do vcpkg" bash scripts/prune-vcpkg-cache.test.sh
start "Divisão dos testes na CI" bash scripts/ci-tests.test.sh
start "Promoção para a main" bash scripts/promote-main.test.sh
start "TypeScript da interface" npm --prefix ui exec tsc -- --noEmit -p ui
start "TypeScript da ponte" npm --prefix ui exec tsc -- --noEmit -p bridge
collect
# Alone, because its tests have time limits and the checks above would take the processor from them.
start "Ponte de agentes (aceite)" node --test bridge/tests/acceptance.test.ts bridge/tests/errors.test.ts bridge/tests/models.test.ts bridge/tests/openRouter.test.ts
collect
if [ "${#failed[@]}" -gt 0 ]; then
  printf '\n== Resultado ==\n'
  printf 'FALHOU: %s\n' "${failed[@]}"
  exit 1
fi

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
