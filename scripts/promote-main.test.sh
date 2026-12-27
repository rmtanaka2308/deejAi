#!/usr/bin/env bash
# Tests scripts/promote-main.sh on temporary local Git repositories with a stubbed `gh` CLI.
# Never contacts GitHub or touches the real repository's `main` branch.
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
script="$script_dir/promote-main.sh"
helper="$script_dir/ci-doc-paths.sh"
work=$(mktemp -d)
trap 'chmod -R u+rwX "$work"; rm -rf "$work"' EXIT
cd "$work"
pids=()

write_mock_gh() {
  mkdir -p bin mock
  cat > bin/gh <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
state="${MOCK_GH_DIR:?}"
case "${1:-}" in
  repo)
    [ "${2:-}" = "view" ] || { echo "unexpected gh repo args: $*" >&2; exit 99; }
    printf 'owner/deejAi\n'
    ;;
  api)
    body=$(cat)
    if [[ "$body" == *'"lock_branch": true'* ]]; then
      echo "lock:true" >> "$state/api.log"
    elif [[ "$body" == *'"lock_branch": false'* ]]; then
      echo "lock:false" >> "$state/api.log"
    else
      echo "unexpected api body: $body" >&2
      exit 98
    fi
    ;;
  run)
    sub="${2:-}"
    shift 2
    case "$sub" in
      list)
        workflow="" branch="" event="" commit=""
        while [ $# -gt 0 ]; do
          case "$1" in
            --workflow) workflow="$2"; shift 2 ;;
            --branch) branch="$2"; shift 2 ;;
            --event) event="$2"; shift 2 ;;
            --commit) commit="$2"; shift 2 ;;
            --limit | --json | --jq) shift 2 ;;
            *) echo "unexpected gh run list arg: $1" >&2; exit 97 ;;
          esac
        done
        [ "$workflow" = "ci.yml" ] || { echo "expected workflow ci.yml, got $workflow" >&2; exit 96; }
        [ "$branch" = "develop" ] || { echo "expected branch develop, got $branch" >&2; exit 96; }
        [ "$event" = "push" ] || { echo "expected event push, got $event" >&2; exit 96; }
        if [ -f "$state/list-fails-$commit" ]; then
          echo "HTTP 502" >&2
          exit 1
        fi
        if [ -f "$state/run-$commit" ]; then
          cat "$state/run-$commit"
        else
          printf 'missing\n'
        fi
        ;;
      view)
        run_id="${1:?}"
        shift
        if [ -f "$state/jobs-$run_id" ]; then
          cat "$state/jobs-$run_id"
        else
          echo "unknown run id $run_id" >&2
          exit 95
        fi
        ;;
      *)
        echo "unexpected gh run subcommand: $sub" >&2
        exit 99
        ;;
    esac
    ;;
  *)
    echo "unexpected gh command: $*" >&2
    exit 99
    ;;
esac
EOF
  chmod +x bin/gh
}

# Creates a bare origin and a working clone with an initial commit on both main and develop.
create_template() {
  mkdir -p template
  (
    cd template
    write_mock_gh
    git init --quiet --bare origin.git
    git -C origin.git symbolic-ref HEAD refs/heads/main
    git clone --quiet origin.git repo 2>/dev/null
    git -C repo remote set-url origin ../origin.git
    git -C repo config user.name "Test"
    git -C repo config user.email "test@example.com"
    git -C repo config core.autocrlf false
    git -C repo checkout --quiet -b main
    mkdir -p repo/core
    printf 'int v = 0;\n' > repo/core/app.cpp
    git -C repo add core/app.cpp
    git -C repo commit --quiet -m "Base"
    git -C repo push --quiet origin main
    git -C repo checkout --quiet -b develop
    git -C repo push --quiet origin develop
  )
}

commit_file() {
  local path="$1" content="$2" msg="$3"
  mkdir -p "repo/$(dirname "$path")"
  printf '%s\n' "$content" > "repo/$path"
  git -C repo add "$path"
  git -C repo commit --quiet -m "$msg"
  git -C repo push --quiet origin develop
  git -C repo rev-parse HEAD
}

# Merges a branch that changes $1 into develop, keeping the merge commit.
merge_branch_with_file() {
  local path="$1" content="$2"
  git -C repo checkout --quiet -b feature
  mkdir -p "repo/$(dirname "$path")"
  printf '%s\n' "$content" > "repo/$path"
  git -C repo add "$path"
  git -C repo commit --quiet -m "Altera na feature"
  git -C repo checkout --quiet develop
  git -C repo merge --quiet --no-ff -m "Junta a feature" feature
  git -C repo push --quiet origin develop
  git -C repo rev-parse HEAD
}

set_run() {
  local sha="$1" id="$2" status="$3" conclusion="$4"
  printf '%s\t%s\t%s\n' "$id" "$status" "$conclusion" > "mock/run-$sha"
}

set_jobs() {
  local id="$1"
  shift
  : > "mock/jobs-$id"
  local line
  for line in "$@"; do
    printf '%b\n' "$line" >> "mock/jobs-$id"
  done
}

set_green_full_run() {
  local sha="$1" id="$2"
  set_run "$sha" "$id" completed success
  set_jobs "$id" \
    'changes\tcompleted\tsuccess' \
    'format\tcompleted\tsuccess' \
    'windows (debug)\tcompleted\tsuccess' \
    'windows (release)\tcompleted\tsuccess' \
    'linux (debug)\tcompleted\tsuccess' \
    'ci\tcompleted\tsuccess'
}

set_green_docs_run() {
  local sha="$1" id="$2"
  set_run "$sha" "$id" completed success
  set_jobs "$id" \
    'changes\tcompleted\tsuccess' \
    'format\tcompleted\tsuccess' \
    'windows (${{ matrix.config }})\tcompleted\tskipped' \
    'linux (debug)\tcompleted\tskipped' \
    'ci\tcompleted\tsuccess'
}

run_promote() {
  local rc=0
  (
    cd repo
    PATH="$PWD/../bin:$PATH" MOCK_GH_DIR="$PWD/../mock" bash "$script"
  ) > out.log 2>&1 || rc=$?
  return "$rc"
}

origin_ref() {
  git -C origin.git rev-parse "refs/heads/$1"
}

assert_promoted() {
  local expected_sha="$1"
  if ! run_promote; then
    echo "esperado sucesso, mas falhou: $(cat out.log)"
    exit 1
  fi
  local actual_main
  actual_main=$(origin_ref main)
  if [ "$actual_main" != "$expected_sha" ]; then
    echo "esperado main=$expected_sha, veio $actual_main"
    exit 1
  fi
  local locks
  locks=$(tr '\n' ',' < mock/api.log)
  if [ "$locks" != "lock:true,lock:false,lock:true," ]; then
    echo "sequência de lock inesperada: $locks"
    exit 1
  fi
}

assert_rejected() {
  local expected_main="$1" expected_msg="$2"
  if run_promote; then
    echo "esperada falha, mas passou: $(cat out.log)"
    exit 1
  fi
  local actual_main
  actual_main=$(origin_ref main)
  if [ "$actual_main" != "$expected_main" ]; then
    echo "main mudou indevidamente: esperado $expected_main, veio $actual_main"
    exit 1
  fi
  if grep -q '^lock:false$' mock/api.log; then
    echo "main foi destrancada apesar da falha"
    exit 1
  fi
  if ! grep -Fq "$expected_msg" out.log; then
    echo "saída sem trecho esperado '$expected_msg': $(cat out.log)"
    exit 1
  fi
}

code_commit_green() {
  local c1
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_full_run "$c1" 101
  assert_promoted "$c1"
}

code_commit_with_skipped_builds() {
  local base c1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_docs_run "$c1" 102
  assert_rejected "$base" "skipped"
}

docs_commit_with_previous_code_green() {
  local c1 d1
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_full_run "$c1" 201
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 202
  assert_promoted "$d1"
}

docs_chain_with_previous_code_green() {
  local c1 d1 d2
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_full_run "$c1" 211
  d1=$(commit_file docs/design/mock.html "<html></html>" "Atualiza html")
  set_green_docs_run "$d1" 212
  d2=$(commit_file docs/design/tokens.json '{"a":1}' "Atualiza json")
  set_green_docs_run "$d2" 213
  assert_promoted "$d2"
}

docs_commit_red_even_if_code_green() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_full_run "$c1" 221
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_run "$d1" 222 completed failure
  assert_rejected "$base" "failure"
}

docs_commit_with_previous_code_failed() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_run "$c1" 301 completed failure
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 302
  assert_rejected "$base" "último commit de código"
}

docs_commit_with_previous_code_cancelled() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_run "$c1" 311 completed cancelled
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 312
  assert_rejected "$base" "cancelled"
}

docs_commit_with_previous_code_in_progress() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_run "$c1" 321 in_progress -
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 322
  assert_rejected "$base" "ainda rodando"
}

docs_commit_with_previous_code_missing_run() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 332
  assert_rejected "$base" "não rodou"
}

docs_commit_with_previous_code_builds_skipped() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_docs_run "$c1" 401
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 402
  assert_rejected "$base" "skipped"
}

docs_commit_with_previous_code_partial_build_skipped() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_run "$c1" 411 completed success
  set_jobs 411 \
    'changes\tcompleted\tsuccess' \
    'format\tcompleted\tsuccess' \
    'windows (debug)\tcompleted\tsuccess' \
    'windows (release)\tcompleted\tskipped' \
    'linux (debug)\tcompleted\tsuccess' \
    'ci\tcompleted\tsuccess'
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 412
  assert_rejected "$base" "windows (release): skipped"
}

docs_commit_with_previous_code_missing_linux_job() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_run "$c1" 421 completed success
  set_jobs 421 \
    'changes\tcompleted\tsuccess' \
    'format\tcompleted\tsuccess' \
    'windows (debug)\tcompleted\tsuccess' \
    'windows (release)\tcompleted\tsuccess' \
    'ci\tcompleted\tsuccess'
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 422
  assert_rejected "$base" "linux: não encontrado"
}

non_doc_file_in_docs_counts_as_code() {
  local base c1 c2
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_full_run "$c1" 501
  c2=$(commit_file docs/design/tokens.css ":root {}" "Altera tokens css")
  set_green_docs_run "$c2" 502
  assert_rejected "$base" "skipped"
}

docs_commit_with_own_green_builds() {
  local c1 d1
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  # Simulates a multi-commit push where CI ran windows and linux on the docs tip itself.
  set_green_full_run "$d1" 602
  assert_promoted "$d1"
}

push_with_code_then_docs_followed_by_docs() {
  local d1 d2
  # The CI ran once for the first two commits, on the last one, and built everything.
  commit_file core/app.cpp "int v = 1;" "Altera código" > /dev/null
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_full_run "$d1" 611
  d2=$(commit_file README.md "# Doc 2" "Atualiza docs de novo")
  set_green_docs_run "$d2" 612
  assert_promoted "$d2"
}

push_with_code_then_docs_cancelled() {
  local base d1 d2
  base=$(origin_ref main)
  commit_file core/app.cpp "int v = 1;" "Altera código" > /dev/null
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_run "$d1" 621 completed cancelled
  d2=$(commit_file README.md "# Doc 2" "Atualiza docs de novo")
  set_green_docs_run "$d2" 622
  assert_rejected "$base" "cancelled. Reexecute com 'gh run rerun 621'"
}

build_before_the_last_code_commit_does_not_count() {
  local base c1 d1 d2
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_full_run "$c1" 631
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_full_run "$d1" 632
  commit_file core/app.cpp "int v = 2;" "Altera código de novo" > /dev/null
  d2=$(commit_file README.md "# Doc 2" "Atualiza docs de novo")
  set_green_docs_run "$d2" 633
  assert_rejected "$base" "não rodou. Integre um commit de código"
}

docs_since_the_first_commit() {
  local d1
  # The last code commit is the first of the repository, which has no parent.
  set_green_full_run "$(origin_ref main)" 641
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 642
  assert_promoted "$d1"
}

merge_commit_with_code_green() {
  local m1 d1
  m1=$(merge_branch_with_file core/app.cpp "int v = 1;")
  set_green_full_run "$m1" 651
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 652
  assert_promoted "$d1"
}

merge_commit_with_code_failed() {
  local base c1 m1 d1
  base=$(origin_ref main)
  c1=$(commit_file ui/app.ts "let v = 1" "Altera código")
  set_green_full_run "$c1" 660
  m1=$(merge_branch_with_file core/app.cpp "int v = 1;")
  set_run "$m1" 661 completed failure
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 662
  assert_rejected "$base" "failure. Reexecute com 'gh run rerun 661'"
}

merge_commit_with_docs_after_code_green() {
  local c1 m1
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_green_full_run "$c1" 671
  m1=$(merge_branch_with_file README.md "# Doc")
  set_green_docs_run "$m1" 672
  assert_promoted "$m1"
}

jobs_query_fails() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  # No jobs file: the stub fails, as gh does without a connection.
  set_run "$c1" 681 completed success
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 682
  assert_rejected "$base" "falha ao consultar os jobs da execução 681. Confira a conexão"
}

run_query_fails_for_the_code_commit() {
  local base c1 d1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  touch "mock/list-fails-$c1"
  d1=$(commit_file README.md "# Doc" "Atualiza docs")
  set_green_docs_run "$d1" 692
  assert_rejected "$base" "falha ao consultar a CI. Confira a conexão"
}

refusal_in_progress_says_to_wait() {
  local base c1
  base=$(origin_ref main)
  c1=$(commit_file core/app.cpp "int v = 1;" "Altera código")
  set_run "$c1" 701 in_progress -
  assert_rejected "$base" "ainda rodando (in_progress). Espere terminar ('gh run watch 701')"
}

already_up_to_date() {
  if ! run_promote; then
    echo "esperado sucesso quando já está igual: $(cat out.log)"
    exit 1
  fi
  grep -Fq "A main já está igual à develop." out.log || {
    echo "mensagem inesperada: $(cat out.log)"
    exit 1
  }
  if grep -q '^lock:false$' mock/api.log; then
    echo "main foi destrancada sem precisar"
    exit 1
  fi
}

ci_doc_paths_classification() {
  # shellcheck source=scripts/ci-doc-paths.sh
  source "$helper"
  local doc_paths=("README.md" "docs/engenharia.md" "docs/design/proposta.html" "docs/design/tokens.json")
  local code_paths=("docs/design/tokens.css" "ui/package.json" "scripts/promote-main.sh" "core/app.cpp")
  local p root empty
  for p in "${doc_paths[@]}"; do
    is_doc_path "$p" || { echo "esperado doc para $p"; exit 1; }
  done
  for p in "${code_paths[@]}"; do
    if is_doc_path "$p"; then
      echo "esperado código para $p"
      exit 1
    fi
  done
  # Root commit and empty commit must both be treated as code ("anything uncertain builds").
  root=$(git -C repo rev-list --max-parents=0 HEAD)
  (cd repo && commit_changes_code "$root") || { echo "esperado código para commit raiz"; exit 1; }
  git -C repo commit --quiet --allow-empty -m "Vazio"
  empty=$(git -C repo rev-parse HEAD)
  (cd repo && commit_changes_code "$empty") || { echo "esperado código para commit vazio"; exit 1; }
}

cases=(
  code_commit_green
  code_commit_with_skipped_builds
  docs_commit_with_previous_code_green
  docs_chain_with_previous_code_green
  docs_commit_red_even_if_code_green
  docs_commit_with_previous_code_failed
  docs_commit_with_previous_code_cancelled
  docs_commit_with_previous_code_in_progress
  docs_commit_with_previous_code_missing_run
  docs_commit_with_previous_code_builds_skipped
  docs_commit_with_previous_code_partial_build_skipped
  docs_commit_with_previous_code_missing_linux_job
  non_doc_file_in_docs_counts_as_code
  docs_commit_with_own_green_builds
  push_with_code_then_docs_followed_by_docs
  push_with_code_then_docs_cancelled
  build_before_the_last_code_commit_does_not_count
  docs_since_the_first_commit
  merge_commit_with_code_green
  merge_commit_with_code_failed
  merge_commit_with_docs_after_code_green
  jobs_query_fails
  run_query_fails_for_the_code_commit
  refusal_in_progress_says_to_wait
  already_up_to_date
  ci_doc_paths_classification
)

create_template

for name in "${cases[@]}"; do
  cp -a template "$name"
  (cd "$name" && "$name") > "$name.log" 2>&1 &
  pids+=("$!")
done

failed=0
for i in "${!cases[@]}"; do
  if wait "${pids[$i]}"; then
    note=$(cat "${cases[$i]}.log")
    echo "ok: ${cases[$i]}${note:+ ($note)}"
  else
    echo "FALHOU: ${cases[$i]}: $(cat "${cases[$i]}.log")"
    failed=1
  fi
done
exit "$failed"
