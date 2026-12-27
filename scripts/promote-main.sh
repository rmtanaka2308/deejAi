#!/usr/bin/env bash
# Takes to main the commit that develop has now. Only the project owner decides when to run this.
# Nothing is built again: the commit already passed the whole CI on develop. main stays locked on
# GitHub the rest of the time, so nothing else can change it.
set -euo pipefail

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=scripts/ci-doc-paths.sh
source "$script_dir/ci-doc-paths.sh"

# This replaces every protection of main. It asks for no pull request, because the push below is not one. 15368 is
# GitHub Actions, so no other app can report `ci`.
lock() {
    gh api --silent --method PUT "repos/$repo/branches/main/protection" --input - <<JSON
{
  "required_status_checks": { "strict": false, "checks": [{ "context": "ci", "app_id": 15368 }] },
  "enforce_admins": true,
  "required_pull_request_reviews": null,
  "restrictions": null,
  "required_conversation_resolution": true,
  "allow_force_pushes": false,
  "allow_deletions": false,
  "lock_branch": $1
}
JSON
}
relock() {
    lock true || echo "ATENÇÃO: a main ficou destrancada. Rode este script de novo para trancar." >&2
}

# What the checks below return when GitHub did not answer, which must never pass for an answer.
readonly query_failed=2

readonly try_again="Confira a conexão e o login (gh auth status) e rode este script de novo."
readonly build_next_code="Integre um commit de código na develop, que compila tudo, e rode este script de novo."

rerun_step() {
    echo "Reexecute com 'gh run rerun $1', espere ficar verde e rode este script de novo."
}

# Queries the latest push run of ci.yml on develop for commit $1.
# Sets run_id (empty when there is no run), run_problem (empty when the run completed with success) and next_step.
fetch_develop_run() {
    local sha="$1"
    local info status conclusion
    run_id=""
    run_problem=""
    next_step=""
    # Only the run of develop itself counts, and not the ones of its pull requests.
    if ! info=$(gh run list --workflow ci.yml --branch develop --event push --commit "$sha" --limit 1 \
        --json databaseId,status,conclusion \
        --jq '.[0] | if . == null then "missing" else "\(.databaseId)\t\(.status)\t\(.conclusion // "-")" end'); then
        run_problem="falha ao consultar a CI"
        next_step="$try_again"
        return "$query_failed"
    fi
    info=${info%$'\r'}
    if [ -z "$info" ] || [ "$info" = "missing" ]; then
        run_problem="não rodou"
        next_step="Espere a CI começar e rode este script de novo."
        return 1
    fi
    IFS=$'\t' read -r run_id status conclusion <<< "$info"
    conclusion=${conclusion%$'\r'}
    if [ "$status" != "completed" ]; then
        run_problem="ainda rodando ($status)"
        next_step="Espere terminar ('gh run watch $run_id') e rode este script de novo."
        return 1
    fi
    if [ "$conclusion" != "success" ]; then
        run_problem="$conclusion"
        next_step=$(rerun_step "$run_id")
        return 1
    fi
    return 0
}

# Checks that run $1 has completed `windows` and `linux` build jobs with conclusion `success`.
# Sets jobs_problem and next_step when the check fails, and builds_skipped when the run compiled nothing.
check_build_jobs() {
    local id="$1"
    local jobs_output name status conclusion i
    local windows_count=0
    local linux_count=0
    local skipped_count=0
    local problems=()
    jobs_problem=""
    builds_skipped=false

    if ! jobs_output=$(gh run view "$id" --json jobs \
        --jq '.jobs[] | "\(.name)\t\(.status)\t\(.conclusion // "-")"'); then
        jobs_problem="falha ao consultar os jobs da execução $id"
        next_step="$try_again"
        return "$query_failed"
    fi
    while IFS=$'\t' read -r name status conclusion; do
        [ -n "$name" ] || continue
        conclusion=${conclusion%$'\r'}
        case "$name" in
            windows | "windows ("*)
                windows_count=$((windows_count + 1))
                if [ "$status" != "completed" ]; then
                    problems+=("$name: ainda rodando ($status)")
                elif [ "$conclusion" != "success" ]; then
                    problems+=("$name: $conclusion")
                fi
                ;;
            linux | "linux ("*)
                linux_count=$((linux_count + 1))
                if [ "$status" != "completed" ]; then
                    problems+=("$name: ainda rodando ($status)")
                elif [ "$conclusion" != "success" ]; then
                    problems+=("$name: $conclusion")
                fi
                ;;
            *) continue ;;
        esac
        if [ "$conclusion" = "skipped" ]; then
            skipped_count=$((skipped_count + 1))
        fi
    done <<< "$jobs_output"

    if [ "$windows_count" -eq 0 ]; then
        problems+=("windows: não encontrado")
    fi
    if [ "$linux_count" -eq 0 ]; then
        problems+=("linux: não encontrado")
    fi

    if [ "${#problems[@]}" -gt 0 ]; then
        jobs_problem="${problems[0]}"
        for ((i = 1; i < ${#problems[@]}; i++)); do
            jobs_problem+="; ${problems[$i]}"
        done
        next_step=$(rerun_step "$id")
        if [ "$windows_count" -gt 0 ] && [ "$linux_count" -gt 0 ] &&
            [ "$skipped_count" -eq $((windows_count + linux_count)) ]; then
            # Running it again would skip them again.
            builds_skipped=true
            next_step="$build_next_code"
        fi
        return 1
    fi
    return 0
}

find_last_code_commit() {
    local head="$1"
    local candidate
    while IFS= read -r candidate; do
        if commit_changes_code "$candidate"; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done < <(git rev-list --first-parent "$head")
    return 1
}

# Checks that the code of commit $1 was built, looking from it up to $2. The commits after $1 only change
# documentation, so a build of any of them proves the same code. A push runs the CI only on its last commit: when it
# brings code and then documentation, the commit that changed the code has no run of its own.
# When there is no green build, sets build_problem and next_step.
check_code_was_built() {
    local code_commit="$1" head="$2"
    local candidate result step
    build_problem=""
    while IFS= read -r candidate; do
        result=0
        fetch_develop_run "$candidate" || result=$?
        if [ "$result" -eq "$query_failed" ]; then
            build_problem="$run_problem"
            return 1
        fi
        [ -n "$run_id" ] || continue
        if [ "$result" -eq 0 ]; then
            check_build_jobs "$run_id" || result=$?
            if [ "$result" -eq 0 ]; then
                return 0
            fi
            if [ "$result" -eq "$query_failed" ]; then
                build_problem="$jobs_problem"
                return 1
            fi
            # A push of documentation alone. It says nothing about the code.
            if [ "$candidate" != "$code_commit" ] && [ "$builds_skipped" = true ]; then
                continue
            fi
        fi
        # The oldest run is the one of the push that brought the code, so that is the one to fix.
        if [ -z "$build_problem" ]; then
            build_problem="${run_problem:-$jobs_problem}"
            step="$next_step"
        fi
    done < <(git rev-list --first-parent --reverse "$head" "^$code_commit^@")
    if [ -z "$build_problem" ]; then
        build_problem="não rodou"
        step="$build_next_code"
    fi
    next_step="$step"
    return 1
}

repo=$(gh repo view --json nameWithOwner --jq .nameWithOwner)
git fetch --quiet origin develop main
commit=$(git rev-parse origin/develop)
# Whatever happened before: a run that died halfway may have left it open.
lock true

if [ "$commit" = "$(git rev-parse origin/main)" ]; then
    echo "A main já está igual à develop."
    exit 0
fi
if ! git merge-base --is-ancestor origin/main "$commit"; then
    echo "ERRO: a main tem commits que a develop não tem. Leve-os para a develop primeiro." >&2
    exit 1
fi

if ! fetch_develop_run "$commit"; then
    echo "ERRO: a CI da develop em ${commit:0:7} não está verde: $run_problem. $next_step" >&2
    exit 1
fi

if ! code_commit=$(find_last_code_commit "$commit"); then
    echo "ERRO: nenhum commit de código encontrado na história da develop a partir de ${commit:0:7}." >&2
    exit 1
fi
if ! check_code_was_built "$code_commit" "$commit"; then
    echo "ERRO: os builds de windows/linux do último commit de código da develop (${code_commit:0:7}) não passaram: $build_problem. $next_step" >&2
    exit 1
fi

echo "Entram na main:"
git log --oneline "origin/main..$commit"
trap relock EXIT
lock false
git push origin "$commit:refs/heads/main"
echo "A main agora está em ${commit:0:7}."
