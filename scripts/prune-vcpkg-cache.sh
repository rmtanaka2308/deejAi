#!/usr/bin/env bash
# Prepares the vcpkg binary cache to be saved by CI: keeps only the packages this configuration installed.
# A cache restored from an older key still holds the packages it replaced, and would grow at every change.
#
#   scripts/prune-vcpkg-cache.sh <vcpkg_installed folder> <archives folder>
#
# Prints changed=true when the packages differ from the restored cache, and changed=false when there is
# nothing new to save or the list cannot be trusted.
set -euo pipefail

[ $# -eq 2 ] || { echo "Uso: scripts/prune-vcpkg-cache.sh <vcpkg_installed> <arquivos>" >&2; exit 2; }
installed=$1
archives=$2
if command -v cygpath >/dev/null 2>&1; then
  installed=$(cygpath -u "$installed")
  archives=$(cygpath -u "$archives")
fi
# Saved with the archives, so the next run knows what it restored.
list="$archives/packages.txt"

give_up() {
  echo "::warning::Cache do vcpkg não será salvo: $1" >&2
  echo "changed=false"
  exit 0
}

[ -d "$installed/vcpkg" ] || give_up "registro de pacotes não encontrado."
# vcpkg names each archive after the package hash ("Abi") that it records here. An install that just
# finished may still be in updates/ instead of status.
used=$(find "$installed/vcpkg/status" "$installed/vcpkg/updates" -type f -exec cat {} + 2>/dev/null |
  tr -d '\r' | sed -n 's/^Abi: //p' | sort -u) || true
[ -n "$used" ] || give_up "nenhum pacote no registro."

# If vcpkg ever changes how it names archives, stop here instead of deleting everything.
while IFS= read -r abi; do
  [ -f "$archives/${abi:0:2}/$abi.zip" ] || give_up "falta o arquivo de um pacote instalado."
done <<< "$used"

removed=0
while IFS= read -r -d '' archive; do
  if ! grep -qxF "$(basename "$archive" .zip)" <<< "$used"; then
    rm -f -- "$archive"
    removed=$((removed + 1))
  fi
done < <(find "$archives" -type f -name '*.zip' -print0)
echo "Pacotes em uso: $(wc -l <<< "$used" | tr -d ' '); antigos retirados: $removed." >&2

if [ -f "$list" ] && [ "$(cat "$list")" = "$used" ]; then
  echo "changed=false"
else
  printf '%s\n' "$used" > "$list"
  echo "changed=true"
fi
