#!/usr/bin/env bash
# Splits the tests among the parallel jobs of CI. Prints, for $GITHUB_ENV, which tests one job runs.
#
#   scripts/ci-tests.sh <group>...   tests of these groups; the job builds only what they use
#   scripts/ci-tests.sh rest         every test in no group; the job builds everything
#
# `rest` is what the groups leave out, so a new test always runs somewhere without changing this file.
# scripts/ci-tests.test.sh checks that every job set in ci.yml covers all the groups.
set -euo pipefail

names=(room media audio)
# The regexes of CTest have no "except", so `audio` lists what follows "session." to leave session.room.* out.
regexes=('^session\.room\.' '^media\.' '^(audio\.|session\.[^r]|session\.r[^o])')

join() { local IFS='|'; echo "$*"; }

if [ "${1:-}" = --groups ]; then
  echo "${names[*]}"
elif [ "$*" = rest ]; then
  echo "DEEJAI_TEST_EXCLUDE=$(join "${regexes[@]}")"
elif [ $# -gt 0 ]; then
  chosen=()
  for group in "$@"; do
    found=false
    for i in "${!names[@]}"; do
      if [ "${names[$i]}" = "$group" ]; then chosen+=("${regexes[$i]}"); found=true; fi
    done
    [ "$found" = true ] || { echo "Grupo de testes desconhecido: $group" >&2; exit 2; }
  done
  echo "DEEJAI_TEST_FILTER=$(join "${chosen[@]}")"
else
  echo "Uso: scripts/ci-tests.sh <grupo>... | rest" >&2
  exit 2
fi
