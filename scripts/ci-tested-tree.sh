#!/usr/bin/env bash
# Says whether these exact files already passed the whole CI in a pull request, so develop does not repeat it.
#
#   scripts/ci-tested-tree.sh <base commit>   prints tested=true or tested=false
#
# It compares the Git tree, which names the content of every file: if develop moved after the pull request was
# tested, the tree is another one and everything runs. Any doubt or error also answers false.
# Needs GH_TOKEN with `actions: read` and GITHUB_REPOSITORY.
set -euo pipefail

answer() { echo "$2" >&2; echo "tested=$1"; exit 0; }

base=$1
# Only develop saves these caches, so a change to what they hold has to build here.
cached=(CMakeLists.txt CMakePresets.json build.cmd cmake third_party vcpkg.json ui/package-lock.json)
git diff --quiet "$base" HEAD -- "${cached[@]}" || answer false "Mudou algo que os caches guardam: roda tudo."

tree=$(git rev-parse 'HEAD^{tree}')
# The `ci` job of a pull request leaves this artifact only after everything passed. Another repository could
# leave one with any name, so it only counts if the branch is from here.
runs=$(gh api "repos/$GITHUB_REPOSITORY/actions/artifacts?name=tested-tree-$tree&per_page=20" --jq \
  '.artifacts[].workflow_run | "\(.id) \(.head_repository_id) \(.repository_id)"') || answer false "Não deu para consultar: roda tudo."
while read -r run from here; do
  [ -n "$run" ] && [ "$from" = "$here" ] || continue
  result=$(gh api "repos/$GITHUB_REPOSITORY/actions/runs/$run" --jq \
    '"\(.event) \(.path) \(.conclusion)"' </dev/null) || continue
  if [ "$result" = "pull_request .github/workflows/ci.yml success" ]; then
    answer true "Estes arquivos já passaram na CI: https://github.com/$GITHUB_REPOSITORY/actions/runs/$run"
  fi
done <<< "$runs"
answer false "Nenhum pull request testou exatamente estes arquivos: roda tudo."
