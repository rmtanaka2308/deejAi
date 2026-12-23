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
# An install that just finished may still be in updates/ instead of status, so either may be missing.
# One that exists and cannot be read must stop here: its packages would look unused and be deleted.
records=()
[ ! -e "$installed/vcpkg/status" ] || records+=("$installed/vcpkg/status")
# vcpkg writes each update here before renaming it, so this file only stays behind when it was interrupted.
[ ! -e "$installed/vcpkg/updates/incomplete" ] || give_up "o vcpkg parou no meio de uma gravação."
if [ -e "$installed/vcpkg/updates" ]; then
  updates=$(find "$installed/vcpkg/updates" -mindepth 1 2>/dev/null | sort) ||
    give_up "não foi possível ler o registro de pacotes."
  while IFS= read -r update; do
    [ -z "$update" ] || records+=("$update")
  done <<< "$updates"
fi
registry=""
for record in ${records[@]+"${records[@]}"}; do
  content=$(cat -- "$record" 2>/dev/null) || give_up "não foi possível ler o registro de pacotes."
  registry+="$content"$'\n\n'
done

# vcpkg names each archive after the package hash ("Abi"). Later records replace earlier ones. Two hashes for
# one package, or a package or feature that did not end up installed, mean we cannot tell which archives are in
# use. Features have their own status but no hash: they come in the archive of their package.
used=$(tr -d '\r' <<< "$registry" | awk '
  BEGIN { RS = ""; FS = "\n" }
  {
    split("", field)
    for (i = 1; i <= NF; i++)
      if (match($i, /^[A-Za-z-]+: /)) field[substr($i, 1, RLENGTH - 2)] = substr($i, RLENGTH + 1)
    name = field["Package"] ":" field["Architecture"]
    status[name, field["Feature"]] = field["Status"]
    if (field["Feature"] != "") next
    if (field["Abi"] == "" || (name in abi && abi[name] != field["Abi"])) bad = 1
    abi[name] = field["Abi"]
  }
  END {
    for (part in status) if (status[part] != "install ok installed") bad = 1
    for (name in abi) print abi[name]
    exit bad
  }' | sort -u) || give_up "o registro tem pacotes em conflito ou não instalados."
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
