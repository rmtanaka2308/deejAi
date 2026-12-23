#!/usr/bin/env bash
# Takes to main the commit that develop has now. Only the project owner decides when to run this.
# Nothing is built again: the commit already passed the whole CI on develop. main stays locked on
# GitHub the rest of the time, so nothing else can change it.
set -euo pipefail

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
# Only the run of develop itself counts, and not the ones of its pull requests.
result=$(gh run list --workflow CI --branch develop --event push --commit "$commit" --limit 1 \
    --json status,conclusion --jq '.[0] | if . == null then "não rodou" elif .status != "completed" then "ainda rodando" else .conclusion end')
if [ "$result" != success ]; then
    echo "ERRO: a CI da develop em ${commit:0:7} não está verde: $result." >&2
    exit 1
fi

echo "Entram na main:"
git log --oneline "origin/main..$commit"
trap relock EXIT
lock false
git push origin "$commit:refs/heads/main"
echo "A main agora está em ${commit:0:7}."
