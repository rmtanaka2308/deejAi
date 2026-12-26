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

# Queries the latest push run of ci.yml on develop for commit $1.
# Sets run_id and run_problem (empty when the run completed with success).
fetch_develop_run() {
    local sha="$1"
    local info status conclusion
    run_id=""
    run_problem=""
    # Only the run of develop itself counts, and not the ones of its pull requests.
    if ! info=$(gh run list --workflow ci.yml --branch develop --event push --commit "$sha" --limit 1 \
        --json databaseId,status,conclusion \
        --jq '.[0] | if . == null then "missing" else "\(.databaseId)\t\(.status)\t\(.conclusion // "-")" end'); then
        run_problem="falha ao consultar a CI"
        return 1
    fi
    info=${info%$'\r'}
    if [ -z "$info" ] || [ "$info" = "missing" ]; then
        run_problem="não rodou"
        return 1
    fi
    IFS=$'\t' read -r run_id status conclusion <<< "$info"
    conclusion=${conclusion%$'\r'}
    if [ "$status" != "completed" ]; then
        run_problem="ainda rodando ($status)"
        return 1
    fi
    if [ "$conclusion" != "success" ]; then
        run_problem="$conclusion"
        return 1
    fi
    return 0
}

# Checks that run $1 has completed `windows` and `linux` build jobs with conclusion `success`.
# Sets jobs_problem when the check fails.
check_build_jobs() {
    local id="$1"
    local jobs_output name status conclusion i
    local windows_count=0
    local linux_count=0
    local problems=()
    jobs_problem=""

    if ! jobs_output=$(gh run view "$id" --json jobs \
        --jq '.jobs[] | "\(.name)\t\(.status)\t\(.conclusion // "-")"'); then
        jobs_problem="falha ao consultar os jobs da execução $id"
        return 1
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
        esac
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
    echo "ERRO: a CI da develop em ${commit:0:7} não está verde: $run_problem." >&2
    exit 1
fi
head_run_id="$run_id"

if ! code_commit=$(find_last_code_commit "$commit"); then
    echo "ERRO: nenhum commit de código encontrado na história da develop a partir de ${commit:0:7}." >&2
    exit 1
fi

if [ "$code_commit" = "$commit" ]; then
    if ! check_build_jobs "$head_run_id"; then
        echo "ERRO: os builds de windows/linux da develop em ${commit:0:7} não passaram: $jobs_problem." >&2
        exit 1
    fi
elif ! check_build_jobs "$head_run_id"; then
    # The latest commit is documentation-only and skipped the build jobs; verify the latest code commit.
    if ! fetch_develop_run "$code_commit"; then
        echo "ERRO: a CI do último commit de código da develop (${code_commit:0:7}) não está verde: $run_problem." >&2
        exit 1
    fi
    if ! check_build_jobs "$run_id"; then
        echo "ERRO: os builds de windows/linux do último commit de código da develop (${code_commit:0:7}) não passaram: $jobs_problem." >&2
        exit 1
    fi
fi

echo "Entram na main:"
git log --oneline "origin/main..$commit"
trap relock EXIT
lock false
git push origin "$commit:refs/heads/main"
echo "A main agora está em ${commit:0:7}."
