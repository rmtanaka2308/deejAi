#!/usr/bin/env bash
# Tests scripts/prune-vcpkg-cache.sh on folders created here, in the format vcpkg writes.
set -euo pipefail

script="$(cd "$(dirname "$0")" && pwd)/prune-vcpkg-cache.sh"
work=$(mktemp -d)
trap 'chmod -R u+rwX "$work"; rm -rf "$work"' EXIT
cd "$work"
pids=()

abi() { printf "$1%.0s" {1..64}; }
a=$(abi a) b=$(abi b) c=$(abi c) old=$(abi d)
record() { printf 'Package: %s\nVersion: 1\nArchitecture: x64\nAbi: %s\nStatus: %s\n\n' "$1" "$2" "${3:-install ok installed}"; }
feature() { printf 'Package: %s\nFeature: %s\nArchitecture: x64\nStatus: %s\n\n' "$1" "$2" "${3:-install ok installed}"; }
archive() { mkdir -p "archives/${1:0:2}"; : > "archives/${1:0:2}/$1.zip"; }

# Packages a and b installed; the archive called old is left from an earlier cache.
start() {
  mkdir -p installed/vcpkg/updates
  { record a "$a"; feature a extra; record b "$b"; } > installed/vcpkg/status
  archive "$a"
  archive "$b"
  archive "$old"
}

# expect <changed> <archives left>
expect() {
  local changed left
  changed=$(bash "$script" installed archives 2> messages) || changed="erro $?"
  left=$(find archives -name '*.zip' | wc -l | tr -d ' ')
  [ "$changed" = "changed=$1" ] && [ "$left" = "$2" ] && return
  echo "esperado changed=$1 e $2 arquivos; veio $changed e $left"
  exit 1
}

remove_old_and_save() { expect true 2; }
skip_same_packages() { expect true 2; expect false 2; }
save_new_package() { expect true 2; record c "$c" >> installed/vcpkg/status; archive "$c"; expect true 3; }
windows_line_endings() { sed -i 's/$/\r/' installed/vcpkg/status; expect true 2; }
only_updates() { mv installed/vcpkg/status installed/vcpkg/updates/0000000001; expect true 2; }
finished_in_updates() {
  record b "$b" "install ok half-installed" > installed/vcpkg/updates/0000000001
  record b "$b" > installed/vcpkg/updates/0000000002
  expect true 2
}
no_updates_folder() { rmdir installed/vcpkg/updates; expect true 2; }
missing_archive() { rm "archives/${b:0:2}/$b.zip"; expect false 2; }
empty_record() { rm installed/vcpkg/status; expect false 3; }
no_record() { rm -r installed/vcpkg; expect false 3; }
status_is_a_folder() {
  mv installed/vcpkg/status installed/vcpkg/updates/0000000001
  mkdir installed/vcpkg/status
  expect false 3
}
unreadable_update() {
  record b "$b" > installed/vcpkg/updates/0000000001
  chmod 000 installed/vcpkg/updates/0000000001
  # Windows and root ignore the mode; status_is_a_folder covers them.
  if cat installed/vcpkg/updates/0000000001 > /dev/null 2>&1; then
    echo "PULADO: aqui o arquivo continua legível"
    return
  fi
  expect false 3
}
two_versions() { archive "$c"; record b "$c" > installed/vcpkg/updates/0000000001; expect false 4; }
pending_removal() { record b "$b" "purge ok not-installed" > installed/vcpkg/updates/0000000001; expect false 3; }
unfinished_install() { record b "$b" "install ok half-installed" > installed/vcpkg/updates/0000000001; expect false 3; }
# vcpkg writes the package as installed before it finishes the features.
unfinished_feature() {
  record a "$a" "install ok half-installed" > installed/vcpkg/updates/0000000000
  feature a extra "install ok half-installed" > installed/vcpkg/updates/0000000001
  record a "$a" > installed/vcpkg/updates/0000000002
  expect false 3
}
finished_feature() {
  record a "$a" "install ok half-installed" > installed/vcpkg/updates/0000000000
  feature a extra "install ok half-installed" > installed/vcpkg/updates/0000000001
  record a "$a" > installed/vcpkg/updates/0000000002
  feature a extra > installed/vcpkg/updates/0000000003
  expect true 2
}
# vcpkg writes each update to this file before renaming it, and ignores it when reading.
interrupted_update() {
  record b "$b" "install ok half-installed" > installed/vcpkg/updates/0000000000
  record b "$b" > installed/vcpkg/updates/incomplete
  expect false 3
}

cases=(remove_old_and_save skip_same_packages save_new_package windows_line_endings only_updates finished_in_updates
  no_updates_folder missing_archive empty_record no_record status_is_a_folder unreadable_update two_versions
  pending_removal unfinished_install unfinished_feature finished_feature interrupted_update)
# Starting processes is slow on Windows, so the cases run at the same time, each in its own folder.
for name in "${cases[@]}"; do
  mkdir "$name"
  (cd "$name" && start && "$name") > "$name.log" 2>&1 &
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
