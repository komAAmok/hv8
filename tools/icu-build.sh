#!/usr/bin/env bash
set -Eeuo pipefail

# Builds the trimmed ICU dataset that hv8 compiles into libhv8.
#
# WHY A TRIMMED DATASET RATHER THAN DISABLING ICU
# -----------------------------------------------
# v8_enable_i18n_support = false would save more, and is not an option: Intl is
# one of the most frequently probed surfaces in browser fingerprinting. So the
# code stays and only the DATA shrinks. The full Chromium dataset is 10.8 MB and
# lands entirely in .rodata; the filtered one is roughly 2-3 MB with every
# Intl-observable feature intact. See tools/icu/filter-intl.json for exactly
# which categories are dropped and why.
#
# WHY A SCRATCH COPY
# ------------------
# ICU's data build runs configure and writes build state into its own source
# tree. Doing that inside the pinned checkout would leave a modified
# third_party/icu, which is not hv8's to modify and would break the revision
# check. The copy is a real copy (not hard links) precisely because the build
# writes to it.
#
# WHY CONFIGURE RUNS TWICE
# ------------------------
# The filtered dataset is produced by the data build, which needs the ICU tools
# (genrb, pkgdata, genccode, ...) to exist first. The filter is therefore
# applied on the second pass, which is also where ICU_DATA_FILTER_FILE takes
# effect.
#
# USAGE
#   tools/icu-build.sh [--src DIR] [--filter FILE] [--out FILE] [--jobs N]
#                      [--work DIR] [--keep-work]

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"

SRC=''
FILTER=$ROOT_DIR/tools/icu/filter-intl.json
OUT=''
JOBS=${HV8_ICU_JOBS:-6}
WORK=${HV8_ICU_WORK:-/tmp/hv8-icu-build}
KEEP_WORK=1

usage() {
  sed -n '/^# USAGE/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
  case $1 in
    --src) SRC=$2; shift 2 ;;
    --filter) FILTER=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --jobs) JOBS=$2; shift 2 ;;
    --work) WORK=$2; shift 2 ;;
    --keep-work) KEEP_WORK=1; shift ;;
    --drop-work) KEEP_WORK=0; shift ;;
    -h | --help) usage 0 ;;
    *) printf 'icu-build: unknown argument: %s\n' "$1" >&2; usage 1 ;;
  esac
done

[[ -n $SRC ]] || SRC=$(resolve_chromium_src)
die() {
  printf 'icu-build: %s\n' "$*" >&2
  exit 1
}
note() { printf 'icu-build: %s\n' "$*"; }

require_chromium_src "$SRC"
[[ -f $FILTER ]] || die "filter not found: $FILTER"

# Default destination is the checkout's own dataset, and this is the whole trick:
# Chromium's third_party/icu/BUILD.gn already selects data_dir = "common" for
# every non-Android/iOS/ChromeOS/minicronet target, and that reads exactly this
# file. Replacing it therefore needs NO patch to any source file -- which matters
# because third_party/icu/BUILD.gn is tracked, while common/icudtl.dat is a CIPD
# download and untracked. The tree stays byte-identical to the pinned revision,
# and `git status` stays clean.
#
# The sibling project takes a different route (a new minicronet/ directory plus a
# BUILD.gn patch selecting it). That route existed because two projects shared
# one checkout; hv8 now owns its tree, so the no-patch route is available and is
# strictly less risky.
[[ -n $OUT ]] || OUT=$SRC/third_party/icu/common/icudtl.dat

ICU_SRC=$SRC/third_party/icu
[[ -d $ICU_SRC/source ]] || die "no ICU source at $ICU_SRC"

# The generated data file is named for ICU's major version (icudt78l.dat for
# ICU 78), so read the version instead of hardcoding it: upgrading Chromium
# changes the number and a stale literal would fail confusingly.
ICU_VER=$(grep -oE 'U_ICU_VERSION_MAJOR_NUM +[0-9]+' \
  "$ICU_SRC/source/common/unicode/uvernum.h" | grep -oE '[0-9]+' | head -1)
[[ -n $ICU_VER ]] || die "could not read the ICU major version from uvernum.h"
note "ICU major version: $ICU_VER"

# 4-6 parallel C++ jobs is deliberate even on an 8 core machine: each ICU
# compile peaks at a few hundred MB, and this host has ~4 GB free, so a full -j8
# would trade a faster build for swapping.
[[ $JOBS -le 6 ]] || note "capping jobs at 6 (requested $JOBS) to avoid exhausting RAM"
((JOBS > 6)) && JOBS=6

mkdir -p "$(dirname "$OUT")"

# If OUT is inside the checkout, two safeguards apply: keep a copy of the
# original so the change is reversible, and break any hard link first, because
# the isolated tree was created by hard-linking and writing through a shared
# inode would modify whichever other tree it came from.
if [[ $OUT == "$SRC"/* ]]; then
  if [[ -f $OUT && ! -f $OUT.hv8-pristine ]]; then
    cp -a "$OUT" "$OUT.hv8-pristine"
    note "saved the original dataset to $(basename "$OUT").hv8-pristine"
  fi
  unshare_hardlink "$OUT" || die "could not break the hard link on $OUT"
fi

WORKDIR=$WORK
if [[ -d $WORKDIR/source ]]; then
  note "reusing scratch tree at $WORKDIR"
else
  note "copying ICU source to scratch tree ($WORKDIR)"
  rm -rf "$WORKDIR"
  mkdir -p "$WORKDIR"
  # A real copy, not `--link`: the build writes into this tree. `cp` is used
  # rather than rsync because rsync's -H hard-links only within a transfer set --
  # a mistake already made once in bootstrap-isolated-src.sh, where it turned a
  # cheap copy into a 41 GB duplication.
  cp -a "$ICU_SRC/." "$WORKDIR/"
fi

# Validate the filter before building anything.
#
# This is not ceremony. ICU checks the filter against
# source/python/icutools/databuilder/filtration_schema.json but reports
# violations only as WARNINGS, and it looks for its filter file in a specific
# place -- so a misspelled key or a wrong path is dropped silently and the build
# succeeds with the wrong dataset. That happened here: "localeFilters" instead of
# "localeFilter" produced 959 locales instead of 76 and a 25 MB dataset, larger
# than the 10.8 MB being replaced. The size budget below caught it, but only
# after a full rebuild.
python3 - "$FILTER" "$WORKDIR" <<'PYCHECK'
import io, json, sys
from pathlib import Path

filter_path, workdir = Path(sys.argv[1]), Path(sys.argv[2])
repo = Path(sys.argv[0]).resolve().parent.parent if False else None
sys.path.insert(0, str(workdir / "source" / "python"))
try:
    from icutools.databuilder.comment_stripper import CommentStripper
except ImportError:
    print("icu-build: cannot import ICU's CommentStripper; skipping validation")
    sys.exit(0)

data = json.loads(CommentStripper(io.StringIO(filter_path.read_text())).read())

schema_path = workdir / "source" / "python" / "icutools" / "databuilder" / "filtration_schema.json"
try:
    import jsonschema
except ImportError:
    print("icu-build: jsonschema not installed; skipping schema validation")
    sys.exit(0)

schema = json.loads(CommentStripper(io.StringIO(schema_path.read_text())).read())
errors = list(jsonschema.Draft4Validator(schema).iter_errors(data))
if errors:
    for e in errors:
        print("icu-build: FILTER SCHEMA ERROR: %s at %s" % (e.message, list(e.absolute_path)), file=sys.stderr)
    print("icu-build: refusing to build with an invalid filter; an unknown key"
          " is dropped silently and produces the wrong dataset", file=sys.stderr)
    sys.exit(1)
print("icu-build: filter validates against ICU's schema")
PYCHECK

# ICU looks for filters under source/data/filters/. The sibling project records
# that this path is what makes ICU_DATA_FILTER_FILE resolve.
mkdir -p "$WORKDIR/source/data/filters"
cp "$FILTER" "$WORKDIR/source/data/filters/hv8-intl.json"
note "filter installed at source/data/filters/hv8-intl.json"

run_configure() {
  local filter_env=$1
  (
    cd "$WORKDIR/source"
    if [[ -n $filter_env ]]; then
      ICU_DATA_FILTER_FILE=$filter_env ./runConfigureICU Linux/gcc \
        --disable-tests --disable-samples --disable-layoutex \
        --enable-rpath --prefix="$WORKDIR/install"
    else
      ./runConfigureICU Linux/gcc \
        --disable-tests --disable-samples --disable-layoutex \
        --enable-rpath --prefix="$WORKDIR/install"
    fi
  ) >"$WORKDIR/configure.log" 2>&1 || {
    tail -30 "$WORKDIR/configure.log" >&2
    die "configure failed (log: $WORKDIR/configure.log)"
  }
}

# Pass 1: build the tools, unfiltered.
if [[ ! -x $WORKDIR/source/bin/genrb && ! -x $WORKDIR/bin/genrb ]]; then
  note "pass 1: configure (unfiltered) + build tools"
  run_configure ''
  make -C "$WORKDIR/source" -j"$JOBS" >"$WORKDIR/make-tools.log" 2>&1 || {
    tail -30 "$WORKDIR/make-tools.log" >&2
    die "building ICU tools failed (log: $WORKDIR/make-tools.log)"
  }
else
  note "pass 1: tools already built"
fi

# Pass 2: rebuild the data with the filter applied.
note "pass 2: configure with the hv8 filter + build data"
(
  cd "$WORKDIR/source/data"
  make clean >/dev/null 2>&1 || true
)
run_configure "$WORKDIR/source/data/filters/hv8-intl.json"
make -C "$WORKDIR/source" -j"$JOBS" >"$WORKDIR/make-data.log" 2>&1 || {
  tail -30 "$WORKDIR/make-data.log" >&2
  die "building filtered ICU data failed (log: $WORKDIR/make-data.log)"
}

# The output lives under data/out/tmp for a filtered build.
GENERATED=$(find "$WORKDIR/source/data/out" -name "icudt${ICU_VER}*.dat" 2>/dev/null | head -1)
[[ -n $GENERATED ]] || die "no generated dataset found under $WORKDIR/source/data/out"

cp "$GENERATED" "$OUT"
# A copy in the repository makes the artifact reproducible without re-running
# this build, and lets a size regression be spotted by diffing a checked-in file.
REPO_COPY=$ROOT_DIR/core/icu/icudtl.dat
mkdir -p "$(dirname "$REPO_COPY")"
cp "$GENERATED" "$REPO_COPY"
SIZE=$(stat -c%s "$OUT")
note "wrote $OUT ($SIZE bytes, $(awk "BEGIN{printf \"%.1f\", $SIZE/1048576}") MiB)"
note "repository copy: $REPO_COPY"

# Guard the assumption that makes this worth doing. If a future Chromium changes
# how the filter is applied, the dataset silently reverts to the unfiltered size
# and the only symptom is a larger artifact -- or, worse, a filter that IS applied
# but stripped the wrong categories. Fail here, where the cause is obvious.
#
# The budget is RELATIVE to what Chromium ships for this dataset, not an absolute
# number. An absolute limit cannot express the invariant: the goal is to be
# smaller than the baseline while keeping every Intl-observable feature, and the
# baseline moves whenever Chromium bumps ICU. Measured: Chromium 10,822,000 bytes
# -> hv8 8,525,168 bytes, both embedding full Intl.
#
# There is NO small absolute target. The remaining 8.1 MiB is almost entirely
# probe-visible Intl data -- collation 2.0, currency 1.9, language names 1.9,
# time zones 1.9, region names 1.3, units 1.3 MiB -- and cutting it would change
# what Intl.Collator / NumberFormat / DateTimeFormat / DisplayNames return. That
# is the trade this project refuses to make; see docs/SIZE.md.
PRISTINE=$OUT.hv8-pristine
if [[ -f $PRISTINE ]]; then
  baseline=$(stat -c%s "$PRISTINE")
  if ((SIZE >= baseline)); then
    printf 'icu-build: dataset is %s bytes, NOT smaller than the %s byte baseline\n' \
      "$SIZE" "$baseline" >&2
    printf 'icu-build: the filter was probably not applied (check %s)\n' "$WORKDIR/make-data.log" >&2
    exit 1
  fi
  printf 'icu-build: %s bytes against a %s byte baseline (-%s%%)\n' "$SIZE" "$baseline" \
    "$(awk "BEGIN{printf \"%.1f\", ($baseline-$SIZE)*100/$baseline}")"
else
  printf 'icu-build: warning: no baseline at %s, so the size cannot be judged\n' "$PRISTINE" >&2
fi
LIMIT=${HV8_ICU_MAX_BYTES:-0}
if ((LIMIT > 0)) && ((SIZE > LIMIT)); then
  printf 'icu-build: dataset is %s bytes, above the explicit %s byte limit\n' "$SIZE" "$LIMIT" >&2
  exit 1
fi

if [[ $KEEP_WORK == 0 ]]; then
  note "removing scratch tree (pass --keep-work to keep it)"
  rm -rf "$WORKDIR"
else
  note "keeping scratch tree at $WORKDIR"
fi

note "done"
