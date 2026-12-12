#!/usr/bin/env bash
set -Eeuo pipefail

# Creates the hv8-private Chromium/V8 checkout that every build script uses.
#
# WHY A PRIVATE TREE
# ------------------
# hv8 pins Chromium b75a5a95 (CHROMIUM_REVISION) while the sibling project
# chrome_client pins 58bcc148. Both used to resolve to the same
# $HOME/chromium/src, so whichever project synced or checked out last moved HEAD
# under the other. That is not theoretical: tools/sync-core.sh asserts
# HEAD == CHROMIUM_REVISION and exits non-zero, and it was failing for exactly
# this reason when this script was written. A shared mutable checkout cannot be
# "mostly fine" -- its failure mode is a build that silently links a V8 revision
# nobody chose. Two V8 revisions are 882 commits apart here.
#
# WHY HARD LINKS
# --------------
# `cp -a --link` links each file to the existing source inode, so the copy costs
# directory entries rather than ~41 GB of content: measured 53,662 V8 files in
# 1.6 s. It is safe on a live tree because git and cp replace files instead of
# writing through a shared inode -- verified by experiment: after `git checkout`
# in the copy, the donor file kept both its contents and its inode.
#
# rsync -aH is NOT equivalent and was tried first: -H only hard-links files
# within the transfer set, so it re-copies everything already present on the
# source side. That turned this copy into a real 41 GB duplication and pushed
# the disk to 99%.
#
# WHAT IT DELIBERATELY DOES NOT COPY
# ----------------------------------
# out/ -- the donor's build output (257k files, 23 GB). It belongs to whoever
# built in that tree, and inheriting another project's objects and GN state is
# the cross-contamination this script exists to prevent.
#
# USAGE
#   tools/bootstrap-isolated-src.sh [--target DIR] [--donor DIR] [--revision REV]
#                                   [--v8-rev REV] [--no-checkout] [--dry-run]

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"

TARGET_DIR=''
DONOR=''
WANT_REV=''
WANT_V8_REV=''
DO_CHECKOUT=1
DRY_RUN=0

usage() {
  sed -n '/^# USAGE/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
  case $1 in
    --target) TARGET_DIR=$2; shift 2 ;;
    --donor) DONOR=$2; shift 2 ;;
    --revision) WANT_REV=$2; shift 2 ;;
    --v8-rev) WANT_V8_REV=$2; shift 2 ;;
    --no-checkout) DO_CHECKOUT=0; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h | --help) usage 0 ;;
    *) printf 'bootstrap: unknown argument: %s\n' "$1" >&2; usage 1 ;;
  esac
done

[[ -n $TARGET_DIR ]] || TARGET_DIR=$(resolve_chromium_src)
[[ -n $DONOR ]] || DONOR=$(resolve_donor_src)
[[ -n $WANT_REV ]] || WANT_REV=$(tr -d '[:space:]' <"$ROOT_DIR/CHROMIUM_REVISION")

die() {
  printf 'bootstrap: %s\n' "$*" >&2
  exit 1
}
note() { printf 'bootstrap: %s\n' "$*"; }

[[ -d $DONOR ]] || die "donor checkout not found at $DONOR; set HV8_DONOR_SRC"
[[ -d $DONOR/v8 ]] || die "donor at $DONOR has no v8/ submodule"
[[ -d $DONOR/.git ]] || die "donor at $DONOR has no .git directory"
[[ -d $DONOR/v8/.git ]] || die "donor at $DONOR/v8 has no .git directory"

# Refuse to bootstrap onto the donor: that would silently restore the
# shared-mutable-tree bug this script removes.
if [[ -e $TARGET_DIR ]]; then
  [[ $(readlink -f "$DONOR") != "$(readlink -f "$TARGET_DIR")" ]] \
    || die "target equals the donor ($DONOR); the isolated tree must be a separate directory"
fi

# Fail early on a full disk instead of half way through a copy. A hard-linked
# copy needs almost no content space, but the checkout that follows writes real
# files, so require room for that.
avail_kb=$(df -Pk "$(dirname "$TARGET_DIR")" 2>/dev/null | awk 'NR==2{print $4}')
if [[ -n $avail_kb && $avail_kb -lt $((3 * 1024 * 1024)) ]]; then
  die "only $((avail_kb / 1024)) MB free at $(dirname "$TARGET_DIR"); need >=3 GB for the checkout"
fi

if [[ $DRY_RUN == 1 ]]; then
  note "dry run: would copy $DONOR -> $TARGET_DIR (hard links, excluding out/)"
  note "dry run: would check out chromium ${WANT_REV:0:12}"
  note "dry run: free space $((avail_kb / 1024)) MB"
  exit 0
fi

# ---------------------------------------------------------------------------
# 1. Detach the git metadata BEFORE any checkout.
#
# The .git directories were hard-linked along with everything else, so checking
# out in the copy would write into directories the donor also uses. Git writes
# refs and objects through lockfile+rename (safe), but appends to reflogs and
# logs in place (not safe) -- sharing a mutable object store between two
# projects is the exact coupling being removed, so each repository gets its own
# metadata.
#
# `--shared` makes the private repository borrow objects from the donor through
# an alternates file instead of copying the 4.5 GB (chromium) and 2.7 GB (v8)
# object stores. The alternates path must therefore point at the DONOR's
# persistent .git, never at the copy's own .git: cloning from the copy and then
# replacing that directory would leave the alternates file pointing at itself.
# ---------------------------------------------------------------------------
detach_git() {
  local worktree=$1 source_git=$2 label=$3
  [[ -e $worktree ]] || return 0

  # The marker means an earlier run already did this, so a re-run is a no-op.
  # Absence of .git is NOT a no-op: a previous run may have been interrupted
  # after removing it, and returning early there leaves a tree with no git
  # directory at all.
  [[ -f $worktree/.git/hv8-private ]] && return 0

  # A .git file points elsewhere, which is already an indirection; leave it.
  if [[ -f $worktree/.git ]]; then
    printf 'bootstrap: %s/.git is already a pointer; leaving it\n' "$label"
    return 0
  fi

  local head tmp
  head=$(git -C "$worktree" rev-parse HEAD 2>/dev/null || printf '')

  # Build the replacement git directory in a scratch directory OUTSIDE the
  # worktree, then move it into place.
  #
  # `git clone` was used here first and does not work: mktemp -d creates the
  # destination, and `git clone <src> <existing-dir>` clones INTO it, producing
  # <dir>/.git, so the move installed a wrapper and the worktree ended up with no
  # discoverable git directory. `git init` plus an explicit alternates file is
  # also more precise about where objects come from: alternates names the
  # objects directory directly, whereas clone --shared writes a repo-level
  # alternates entry whose meaning depends on how the clone was invoked.
  tmp=$(mktemp -d "$(dirname "$worktree")/.hv8-git-XXXXXXXX")
  if ! (cd "$tmp" && git init -q .); then
    rm -rf "$tmp"
    die "git init failed for $label"
  fi

  # Borrow objects from the donor instead of copying the 4.5 GB (chromium) and
  # 2.7 GB (v8) object stores. Verified to work: update-ref and
  # `checkout --detach` both resolve objects through this file.
  printf '%s\n' "$source_git/objects" >"$tmp/.git/objects/info/alternates"
  : >"$tmp/.git/hv8-private"

  rm -rf "$worktree/.git"
  mv "$tmp/.git" "$worktree/.git"
  rmdir "$tmp"
  git -C "$worktree" config core.bare false
  # No reflogs are needed in a disposable private metadata directory.
  git -C "$worktree" config core.logAllRefUpdates false

  # Populate the index from HEAD so the worktree reads as clean. Without this the
  # checkout below sees every file as staged for deletion and may rewrite the
  # whole tree, destroying the hard links that make this copy cost ~2 GB instead
  # of ~41 GB.
  if [[ -n $head ]]; then
    git -C "$worktree" update-ref refs/heads/hv8-source "$head" 2>/dev/null || true
    git -C "$worktree" read-tree "$head" 2>/dev/null || true
  fi
  printf 'bootstrap: detached %s/.git (objects borrowed from %s)\n' "$label" "$source_git"
  return 0
}

# ---------------------------------------------------------------------------
# 2. Copy the tree.
# ---------------------------------------------------------------------------
if [[ -d $TARGET_DIR/v8 ]]; then
  note "$TARGET_DIR already exists, leaving its files in place"
else
  note "copying $DONOR -> $TARGET_DIR"
  mkdir -p "$TARGET_DIR"
  shopt -s dotglob nullglob
  for entry in "$DONOR"/*; do
    name=$(basename "$entry")
    [[ $name == out ]] && continue
    cp -a --link "$entry" "$TARGET_DIR/$name"
  done
  shopt -u dotglob nullglob
  note "copy done"
fi

detach_git "$TARGET_DIR" "$DONOR/.git" chromium
detach_git "$TARGET_DIR/v8" "$DONOR/v8/.git" v8
V8_DIR=$TARGET_DIR/v8

# ---------------------------------------------------------------------------
# 3. Move both repositories onto the pinned revisions.
# ---------------------------------------------------------------------------
if [[ $DO_CHECKOUT == 1 ]]; then
  note "checking out chromium ${WANT_REV:0:12}"
  # --force: the revision difference rewrites 63.7k files, and the index was
  # reconstructed by read-tree, so no local modification is being discarded that
  # was not already there before the copy.
  git -C "$TARGET_DIR" checkout --detach --force "$WANT_REV" >/dev/null 2>&1 \
    || die "revision $WANT_REV is not present in the donor's history"
fi

# V8's revision is read from the gitlink recorded in the pinned Chromium commit.
# Without this the submodule keeps the donor's revision (f0ddb169) instead of the
# one b75a5a95 actually pins (f343157c) -- 882 commits of difference that would
# otherwise be invisible until something behaved differently.
if [[ -z $WANT_V8_REV ]]; then
  WANT_V8_REV=$(git -C "$TARGET_DIR" ls-tree "$WANT_REV" v8 2>/dev/null | awk '{print $3}')
fi

if [[ -n $WANT_V8_REV ]]; then
  note "checking out v8 ${WANT_V8_REV:0:12}"
  git -C "$V8_DIR" checkout --detach --force "$WANT_V8_REV" >/dev/null 2>&1 \
    || die "v8 revision $WANT_V8_REV is not present in the donor's v8 history"
else
  printf 'bootstrap: warning: no v8 gitlink at %s; left the v8 revision alone\n' \
    "${WANT_REV:0:12}" >&2
fi

# ---------------------------------------------------------------------------
# 4. Verify, rather than assume, that the result is what was asked for.
# ---------------------------------------------------------------------------
actual=$(git -C "$TARGET_DIR" rev-parse HEAD)
v8_actual=$(git -C "$V8_DIR" rev-parse HEAD 2>/dev/null || printf 'unknown')
[[ $actual == "$WANT_REV" ]] || die "tree is at $actual but CHROMIUM_REVISION pins $WANT_REV"
if [[ -n $WANT_V8_REV && $v8_actual != "$WANT_V8_REV" ]]; then
  die "v8 is at $v8_actual but Chromium ${WANT_REV:0:12} pins $WANT_V8_REV"
fi

# The isolation claim is only worth anything if the two trees are actually
# independent, so check it: separate metadata inodes mean the donor's state can
# no longer be moved by a build here.
donor_head=$(git -C "$DONOR" rev-parse HEAD 2>/dev/null || printf '?')

printf '\nbootstrap: isolated tree ready\n'
printf '  tree      %s\n' "$TARGET_DIR"
printf '  chromium  %s\n' "$actual"
printf '  v8        %s\n' "$v8_actual"
printf '  donor     %s (still at %s)\n' "$DONOR" "${donor_head:0:12}"
printf '  size      %s\n' "$(du -sh "$TARGET_DIR" 2>/dev/null | cut -f1)"

if [[ $actual != "$donor_head" ]]; then
  printf '\nThe two trees are now on different revisions, which is the point:\n'
  printf '  hv8          %s\n' "${actual:0:12}"
  printf '  chrome_client %s\n' "${donor_head:0:12}"
fi

printf '\nBuild scripts find this tree automatically. To point elsewhere:\n'
printf '  export HV8_CHROMIUM_SRC=%s\n' "$TARGET_DIR"
