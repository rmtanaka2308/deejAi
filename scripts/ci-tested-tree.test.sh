#!/usr/bin/env bash
# Tests ci-tested-tree.sh in a repository of its own, with a pretend gh.
set -euo pipefail
script="$(cd "$(dirname "$0")" && pwd)/ci-tested-tree.sh"
folder=$(mktemp -d)
trap 'rm -rf "$folder"' EXIT
cd "$folder"
# The answers of GitHub come from these variables, as the --jq of the script would print them.
mkdir bin
cat > bin/gh <<'GH'
#!/usr/bin/env bash
case "$2" in
  *"/artifacts?name=tested-tree-$TREE&"*) [ "$ARTIFACTS" != down ] && echo "$ARTIFACTS" ;;
  */artifacts*) ;;
  */runs/7) echo "$RUN" ;;
esac
GH
chmod +x bin/gh
export PATH="$folder/bin:$PATH" GITHUB_REPOSITORY=me/here
git init -q repo && cd repo
git config user.name t && git config user.email t@example.invalid && git config core.autocrlf false
mkdir cmake && echo 1 > code.cpp && echo 1 > cmake/a.cmake && git add . && git commit -qm 1
echo 2 > code.cpp && git commit -qam 2

here="7 1 1"
fork="7 2 1"
good="pull_request .github/workflows/ci.yml success"
export TREE ARTIFACTS RUN
TREE=$(git rev-parse 'HEAD^{tree}')

expect() {
  local what="$1" expected="$2" got
  ARTIFACTS="$3" RUN="$4"
  got=$("$script" HEAD^ 2>/dev/null)
  [ "$got" = "tested=$expected" ] || { echo "FALHOU: $what deu '$got'" >&2; exit 1; }
}
expect "a mesma árvore que passou" true "$here" "$good"
expect "um fork" false "$fork" "$good"
expect "uma execução que falhou" false "$here" "pull_request .github/workflows/ci.yml failure"
expect "uma execução ainda rodando" false "$here" "pull_request .github/workflows/ci.yml null"
expect "outro workflow" false "$here" "pull_request .github/workflows/other.yml success"
expect "outro evento" false "$here" "push .github/workflows/ci.yml success"
expect "o GitHub fora do ar" false down ""
expect "nenhum artefato" false "" "$good"
echo 3 > code.cpp && git commit -qam 3
expect "outra árvore" false "$here" "$good"
echo 2 > cmake/a.cmake && git commit -qam 4
TREE=$(git rev-parse 'HEAD^{tree}')
expect "uma mudança que os caches guardam" false "$here" "$good"
echo "A develop só pula o que já passou."
