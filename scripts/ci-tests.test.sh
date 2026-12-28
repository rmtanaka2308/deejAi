#!/usr/bin/env bash
# No test may be left out of CI, or run twice: checks the split in ci-tests.sh and its use in ci.yml.
set -euo pipefail
cd "$(dirname "$0")/.."

fail() { echo "FALHOU: $1" >&2; exit 1; }

read -ra groups <<< "$(scripts/ci-tests.sh --groups)"
excluded=$(scripts/ci-tests.sh rest | cut -d= -f2-)

# Which jobs run each name: exactly one group, or only the rest.
check() {
  local name="$1" expected="$2" found="" group
  for group in "${groups[@]}"; do
    if grep -qE "$(scripts/ci-tests.sh "$group" | cut -d= -f2-)" <<< "$name"; then found+="$group"; fi
  done
  if ! grep -qE "$excluded" <<< "$name"; then found+=rest; fi
  [ "$found" = "$expected" ] || fail "$name roda em '$found', e não em '$expected'"
}
check session.room.history room
check media.analysis media
check audio.hosted audio
check session.rhythm audio
check session.reopened audio
check session.open audio
check session.rotate rest
check app.webview rest
check mix.sound.close rest
check something.new rest

scripts/ci-tests.sh nothing 2>/dev/null && fail "aceitou um grupo que não existe"

# Every build of ci.yml must have one job for each group and one for the rest.
expected=$(printf '%s\n' "${groups[@]}" rest | sort | xargs)
for build in debug release linux; do
  used=$(sed -nE "s/^ *- \{ config: $build, .*tests: ([a-z ]+) \}\r?$/\1/p" .github/workflows/ci.yml | xargs -n1 | sort | xargs)
  [ "$used" = "$expected" ] || fail "no ci.yml, $build roda '$used', e não '$expected'"
done
# A new build cancels the older one by group. Without the tests in its name, the parts of one build would cancel each other.
shared=$(grep -E '^ +group: .*-(windows|linux)-' .github/workflows/ci.yml | grep -vF '${{ matrix.tests }}' || true)
[ -z "$shared" ] || fail "no ci.yml, os jobs de uma execução cancelariam uns aos outros: $shared"
# The required check must not run when a newer run cancels this one: it would see cancelled jobs and fail. With
# `!cancelled()` it still runs after a real failure, and GitHub marks it cancelled instead of skipped when the run
# is cancelled. A skipped job counts as success for a required check.
ci_if=$(sed -n '/^  ci:$/,/^  [a-z]/p' .github/workflows/ci.yml | sed -n 's/^    if: //p')
[ "$ci_if" = '${{ !cancelled() }}' ] || fail "no ci.yml, o job ci deve ter if: \${{ !cancelled() }}, e não '$ci_if'"
echo "A divisão dos testes na CI cobre tudo."
