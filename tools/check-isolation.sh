#!/usr/bin/env bash
set -Eeuo pipefail

# Verifies that hv8 and any other project on this machine cannot affect each
# other's Chromium resources.
#
# WHY THIS IS A GATE
# ------------------
# The isolation this repository relies on is not self-evident from the directory
# layout: it comes from the tree being a hard-linked copy with its own git
# metadata, and from build scripts refusing to fall back to a shared checkout.
# Any of those can be undone silently -- by a manual `git checkout` in the wrong
# tree, by copying `.git` again, or by someone re-adding a $HOME/chromium/src
# fallback -- and the symptom would be a build that links a revision nobody
# chose. That is the failure this file exists to catch, so it checks the
# mechanism rather than trusting it.
#
# The specific defect it is modelled on: hv8 pinned b75a5a95 and the sibling
# project pinned 58bcc148, both resolving to the same $HOME/chromium/src, so
# whichever synced last moved HEAD under the other. sync-core.sh asserts
# HEAD == CHROMIUM_REVISION and was failing for exactly that reason.
#
# USAGE
#   tools/check-isolation.sh [--src DIR] [--donor DIR] [--quiet]

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"

SRC=''
DONOR=''
QUIET=0

usage() {
  sed -n '/^# USAGE/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
  case $1 in
    --src) SRC=$2; shift 2 ;;
    --donor) DONOR=$2; shift 2 ;;
    --quiet) QUIET=1; shift ;;
    -h | --help) usage 0 ;;
    *) printf 'check-isolation: unknown argument: %s\n' "$1" >&2; usage 1 ;;
  esac
done

[[ -n $SRC ]] || SRC=$(resolve_chromium_src)
[[ -n $DONOR ]] || DONOR=$(resolve_donor_src)

failures=0
ok() { [[ $QUIET == 1 ]] || printf '  ok      %s\n' "$*"; }
bad() {
  printf '  FAIL    %s\n' "$*" >&2
  failures=$((failures + 1))
}
info() { [[ $QUIET == 1 ]] || printf '  info    %s\n' "$*"; }

printf 'check-isolation: src=%s\n' "$SRC"
printf 'check-isolation: donor=%s\n' "$DONOR"

# ---------------------------------------------------------------------------
# 1. The tree must exist and must not BE the donor.
#
# Two projects sharing one mutable checkout is the defect, so an identical path
# is fatal rather than a warning.
# ---------------------------------------------------------------------------
if [[ ! -d $SRC/v8 ]]; then
  bad "no isolated checkout at $SRC (run tools/bootstrap-isolated-src.sh)"
  printf '\ncheck-isolation: %s problem(s)\n' "$failures" >&2
  exit 1
fi

src_real=$(readlink -f "$SRC")
if [[ -d $DONOR ]]; then
  donor_real=$(readlink -f "$DONOR")
  if [[ $src_real == "$donor_real" ]]; then
    bad "the isolated tree IS the donor ($SRC); isolation is not in effect"
  else
    ok "distinct from the donor ($donor_real)"
  fi
else
  info "no donor at $DONOR to compare against"
fi

# ---------------------------------------------------------------------------
# 2. The tree must be at the revision this repository pins.
#
# This is the assertion sync-core.sh makes, checked here so a broken isolation
# is reported as an isolation problem rather than as a confusing revision error
# three scripts later.
# ---------------------------------------------------------------------------
expected=$(tr -d '[:space:]' <"$ROOT_DIR/CHROMIUM_REVISION")
actual=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || printf 'unknown')
if [[ $actual == "$expected" ]]; then
  ok "chromium at the pinned revision ${actual:0:12}"
else
  bad "chromium is ${actual:0:12} but CHROMIUM_REVISION pins ${expected:0:12}"
fi

# The V8 submodule revision comes from that commit's gitlink, not from whatever
# the donor happened to have. The two differ by 882 commits here.
want_v8=$(git -C "$SRC" ls-tree "$expected" v8 2>/dev/null | awk '{print $3}')
have_v8=$(git -C "$SRC/v8" rev-parse HEAD 2>/dev/null || printf 'unknown')
if [[ -n $want_v8 && $have_v8 == "$want_v8" ]]; then
  ok "v8 at the pinned submodule revision ${have_v8:0:12}"
elif [[ -z $want_v8 ]]; then
  info "no v8 gitlink at ${expected:0:12}; cannot verify the v8 revision"
else
  bad "v8 is ${have_v8:0:12} but that Chromium pins ${want_v8:0:12}"
fi

# ---------------------------------------------------------------------------
# 3. V8 source must be unmodified -- AGENTS.md 1.1, a hard requirement.
# ---------------------------------------------------------------------------
v8_dirty=$(git -C "$SRC/v8" status --porcelain 2>/dev/null | wc -l)
if [[ $v8_dirty == 0 ]]; then
  ok "v8 working tree is pristine"
else
  bad "v8 has $v8_dirty modified/untracked entries; AGENTS.md 1.1 requires zero"
  git -C "$SRC/v8" status --porcelain 2>/dev/null | head -5 | sed 's/^/          /' >&2
fi

# ---------------------------------------------------------------------------
# 4. hv8 must own its git metadata.
#
# The copy hard-links .git along with everything else. If the marker is missing
# the metadata is still shared with the donor, and a checkout here would write
# into directories the donor also uses.
# ---------------------------------------------------------------------------
for pair in "$SRC:chromium" "$SRC/v8:v8"; do
  repo=${pair%:*}
  label=${pair#*:}
  if [[ -f $repo/.git/hv8-private ]]; then
    ok "$label/.git is hv8's own"
  elif [[ -f $repo/.git ]]; then
    info "$label/.git is a pointer file (indirection, acceptable)"
  else
    bad "$label/.git is shared with the donor (no hv8-private marker)"
  fi
done

# ---------------------------------------------------------------------------
# 5. Files the build WRITES must have private inodes.
#
# The tree is hard-linked, so a file that still has link count > 1 is shared
# with another tree and writing to it would modify that tree. This was a real
# defect: third_party/icu/BUILD.gn and common/icudtl.dat were both still linked
# to the donor after bootstrap.
#
# Only files the build actually touches are checked. Checking all 1.3M would be
# slow, and most are never written.
# ---------------------------------------------------------------------------
checked=0
shared=0
for rel in \
  build/toolchain/win/setup_toolchain.py \
  third_party/icu/common/icudtl.dat \
  build/win_toolchain.json; do
  [[ -e $SRC/$rel ]] || continue
  checked=$((checked + 1))
  if is_hardlinked "$SRC/$rel"; then
    bad "$rel is hard-linked to another tree; a build would modify it (run tools/unshare-tree.sh)"
    shared=$((shared + 1))
  fi
done
if [[ $checked -gt 0 && $shared == 0 ]]; then
  ok "build-written files have private inodes ($checked checked)"
fi

# ---------------------------------------------------------------------------
# 6. The donor must still be usable by its own project.
#
# The point of isolation is that neither side loses anything. The V8 submodule
# is the one both projects care about most.
# ---------------------------------------------------------------------------
if [[ -d $DONOR/v8 ]]; then
  donor_v8=$(git -C "$DONOR/v8" rev-parse HEAD 2>/dev/null || printf 'unknown')
  info "donor v8 is at ${donor_v8:0:12}"
  if [[ $donor_v8 == "$have_v8" && $src_real != "$donor_real" ]]; then
    bad "donor and isolated tree are both on ${have_v8:0:12}; they are supposed to differ"
  fi
  [[ -e $DONOR/v8/BUILD.gn ]] || bad "donor v8 looks damaged (BUILD.gn missing)"
fi

printf '\n'
if [[ $failures -gt 0 ]]; then
  printf 'check-isolation: %s problem(s)\n' "$failures" >&2
  exit 1
fi
printf 'check-isolation: isolated and healthy\n'
