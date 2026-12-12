#!/usr/bin/env bash
set -Eeuo pipefail

# Gives the files a build writes their own inodes, so an edit cannot reach
# another tree through a shared hard link.
#
# WHY THIS IS NEEDED
# ------------------
# The isolated tree is created with `cp -a --link`, which is what makes it cost
# ~2 GB instead of ~41 GB. The consequence is that every file in it initially
# shares an inode with the donor. That is safe for reading and safe for git
# (which replaces files rather than writing through them, verified by
# experiment), but it is NOT safe for anything that writes in place: such a
# write would modify the donor as well.
#
# This was a real defect, not a hypothetical one. `tools/check-isolation.sh`
# caught build/win_toolchain.json still shared after bootstrap, and the same
# class of problem had already shown up earlier for
# third_party/icu/BUILD.gn and common/icudtl.dat.
#
# The replacement is copy-then-rename, because `mv` replaces the directory entry
# and therefore breaks the link, while writing into the file would not.
#
# USAGE
#   tools/unshare-tree.sh [--src DIR] [--check] [FILES...]
#
# With no FILES, the known build-written paths are used.

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"

SRC=''
CHECK_ONLY=0
FILES=()

usage() {
  sed -n '/^# USAGE/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
  case $1 in
    --src) SRC=$2; shift 2 ;;
    --check) CHECK_ONLY=1; shift ;;
    -h | --help) usage 0 ;;
    -*) printf 'unshare-tree: unknown argument: %s\n' "$1" >&2; usage 1 ;;
    *) FILES+=("$1"); shift ;;
  esac
done

[[ -n $SRC ]] || SRC=$(resolve_chromium_src)

if [[ ${#FILES[@]} -eq 0 ]]; then
  # Paths a build is known to write. Keep this list short and specific: it is a
  # description of what hv8 modifies, not a general-purpose tree walker.
  FILES=(
    build/toolchain/win/setup_toolchain.py
    build/win_toolchain.json
    third_party/icu/common/icudtl.dat
  )
fi

changed=0
shared=0

for rel in "${FILES[@]}"; do
  path=$SRC/$rel
  if [[ ! -e $path ]]; then
    printf 'unshare-tree: skip    %s (absent)\n' "$rel"
    continue
  fi
  if ! is_hardlinked "$path"; then
    printf 'unshare-tree: private %s\n' "$rel"
    continue
  fi

  shared=$((shared + 1))
  if [[ $CHECK_ONLY == 1 ]]; then
    printf 'unshare-tree: SHARED  %s (%s links)\n' "$rel" "$(stat -c%h "$path")"
    continue
  fi

  if unshare_hardlink "$path"; then
    printf 'unshare-tree: unshared %s (now %s link)\n' "$rel" "$(stat -c%h "$path")"
    changed=$((changed + 1))
  else
    printf 'unshare-tree: FAILED  %s\n' "$rel" >&2
    exit 1
  fi
done

if [[ $CHECK_ONLY == 1 && $shared -gt 0 ]]; then
  printf '\nunshare-tree: %s file(s) still shared with another tree\n' "$shared" >&2
  exit 1
fi

[[ $CHECK_ONLY == 0 && $changed -eq 0 ]] && printf 'unshare-tree: nothing to do\n'
exit 0
