#!/usr/bin/env bash
# Shared path resolution for the hv8 Core scripts.
#
# Source this file; do not execute it. It defines:
#   chromium_src       - the pinned, hv8-private Chromium checkout
#   chromium_toolchain - the cross toolchain root (xwin / osxcross)
#
# CHROMIUM_SRC and CHROMIUM_TOOLCHAIN override the discovered defaults, so no
# developer's absolute path is ever committed.
#
# ISOLATION (why there is no $HOME/chromium/src fallback)
# ------------------------------------------------------
# hv8 pins Chromium b75a5a95 (CHROMIUM_REVISION); the sibling project
# chrome_client pins 58bcc148. Both used to resolve to the same
# $HOME/chromium/src, so whichever project synced or checked out last moved HEAD
# under the other. That is not theoretical: sync-core.sh compares HEAD against
# CHROMIUM_REVISION and hard-fails, and it was failing when this file was
# written, because the shared tree had been moved to chrome_client's revision.
#
# A shared mutable checkout cannot be "mostly fine": the failure mode is a build
# that silently links a V8 revision nobody chose. So hv8 owns a tree, created by
# tools/bootstrap-isolated-src.sh (hard links: seconds, no extra content blocks).
# A missing private tree fails loudly and names that script, because falling
# back to a shared tree is precisely the bug this ordering exists to prevent.
#
# Toolchains are shared on purpose: they are read-only, so no project can leave
# state in them for another to find.

# shellcheck shell=bash

_hv8_repo_root() {
  cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd
}

resolve_chromium_src() {
  # HV8_CHROMIUM_SRC is checked first: it names the isolated tree specifically,
  # so it stays correct even when a caller exports CHROMIUM_SRC for a shared one.
  if [[ -n ${HV8_CHROMIUM_SRC:-} ]]; then
    printf '%s\n' "$HV8_CHROMIUM_SRC"
    return
  fi
  if [[ -n ${CHROMIUM_SRC:-} ]]; then
    printf '%s\n' "$CHROMIUM_SRC"
    return
  fi
  local root sibling home
  root=$(_hv8_repo_root)
  sibling="$(dirname "$root")/chromium-src"
  if [[ -d $sibling ]]; then
    printf '%s\n' "$sibling"
    return
  fi
  home="${HOME:-}/hv8/chromium-src"
  if [[ -n ${HOME:-} && -d $home ]]; then
    printf '%s\n' "$home"
    return
  fi
  # Nothing found: return the sibling path so the caller's error message is
  # stable, and let require_chromium_src name the bootstrap script.
  printf '%s\n' "$sibling"
}

# The donor tree that bootstrap-isolated-src.sh copies from. Only the bootstrap
# script reads this; build scripts use resolve_chromium_src exclusively.
resolve_donor_src() {
  if [[ -n ${HV8_DONOR_SRC:-} ]]; then
    printf '%s\n' "$HV8_DONOR_SRC"
    return
  fi
  printf '%s\n' "${HOME:-}/chromium/src"
}

resolve_chromium_toolchain() {
  if [[ -n ${CHROMIUM_TOOLCHAIN:-} ]]; then
    printf '%s\n' "$CHROMIUM_TOOLCHAIN"
    return
  fi
  # A sibling of the SOURCE checkout is checked before $HOME. The toolchains are
  # shared read-only artefacts that usually live beside the tree they serve, and
  # $HOME is not set in every environment: measured, with HOME unset this
  # function returned "/chromium", a path that exists on no machine, and the
  # failure surfaced much later as an incomprehensible GN error.
  # Order: $HOME/chromium first, then a sibling of the source checkout.
  #
  # The toolchains are large, shared, read-only artefacts that live where
  # Chromium put them, which is $HOME/chromium in the common case; the sibling
  # location covers an isolated tree that carries its own copy. Emitting an
  # EMPTY string when neither exists is what makes the caller fail with its own
  # message: measured, the old code emitted "/chromium", so
  # "$(resolve_chromium_toolchain)/xwin-winsysroot" became "/xwin-winsysroot"
  # and the error named a path no one could have created.
  if [[ -n ${HOME:-} && -d $HOME/chromium ]]; then
    printf '%s\n' "$HOME/chromium"
    return
  fi
  local sibling
  sibling="$(dirname "$(_hv8_repo_root)")/chromium"
  if [[ -d $sibling ]]; then
    printf '%s\n' "$sibling"
    return
  fi
  printf '%s\n' ''
}

# Fails with an actionable message instead of a confusing downstream error.
require_chromium_src() {
  local src=$1
  if [[ ! -d $src/v8 ]]; then
    printf 'hv8: no isolated Chromium/V8 checkout at %s\n' "$src" >&2
    printf 'hv8: run tools/bootstrap-isolated-src.sh to create it,\n' >&2
    printf 'hv8: or set HV8_CHROMIUM_SRC to an existing private checkout.\n' >&2
    printf 'hv8: refusing to fall back to a shared checkout; see tools/core-paths.sh.\n' >&2
    return 1
  fi
  local missing='' path
  for path in third_party/llvm-build/Release+Asserts/bin/clang buildtools/linux64/gn; do
    [[ -e $src/$path ]] || missing="$missing $path"
  done
  if [[ -n $missing ]]; then
    printf 'hv8: %s is incomplete, missing:%s\n' "$src" "$missing" >&2
    printf 'hv8: the donor was incomplete when the copy was made; re-run tools/bootstrap-isolated-src.sh\n' >&2
    return 1
  fi
}

# Gives a file in the isolated tree its own inode, so an edit cannot reach the
# donor through a shared hard link.
#
# The isolated tree is created with hard links, so before anything writes to a
# file that also exists in the donor, the link must be broken. Verified risk:
# third_party/icu/BUILD.gn and third_party/icu/common/icudtl.dat were both still
# linked to $HOME/chromium/src after bootstrap, so writing through them would
# have modified chrome_client's tree as well.
#
# The replacement is copied and then renamed into place, because rename replaces
# the directory entry instead of writing through the shared inode.
unshare_hardlink() {
  local file=$1
  [[ -f $file ]] || return 0
  local links
  links=$(stat -c%h "$file" 2>/dev/null || printf '1')
  if [[ $links -le 1 ]]; then
    return 0
  fi
  local tmp
  tmp="$file.hv8-unshare.$$"
  cp -a "$file" "$tmp" || return 1
  mv -f "$tmp" "$file" || return 1
  return 0
}

# Reports whether a file is still shared with another directory entry. Used as a
# build gate: a shared file that a build writes to would corrupt the donor tree.
is_hardlinked() {
  local file=$1
  [[ -f $file ]] || return 1
  local links
  links=$(stat -c%h "$file" 2>/dev/null || printf '1')
  [[ $links -gt 1 ]]
}
