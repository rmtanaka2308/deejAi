#!/usr/bin/env bash
# Shared classification of documentation-only paths for CI and scripts/promote-main.sh.
# Keep a single source of truth so CI skipping builds and main promotion never disagree.

# The interface imports files from docs/ (design tokens), so a folder alone proves nothing.
# Only these formats, which no code reads, count as documentation.
is_doc_path() {
  case "$1" in
    *.md | docs/*.html | docs/*.json) return 0 ;;
    *) return 1 ;;
  esac
}

# Returns 0 (true) if commit $1 changes any non-documentation file relative to its first parent,
# or if the change cannot be proved to be documentation-only (root commit or empty diff).
commit_changes_code() {
  local commit="$1"
  local parent
  if ! parent=$(git rev-parse --verify -q "${commit}^1"); then
    return 0
  fi
  local changed=0
  local file
  while IFS= read -r -d '' file; do
    changed=1
    if ! is_doc_path "$file"; then
      return 0
    fi
  done < <(git diff --name-only --no-renames -z "$parent" "$commit")
  [ "$changed" -eq 0 ]
}
