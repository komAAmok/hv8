#!/usr/bin/env bash
set -Eeuo pipefail

# Builds, strips, audits and packages hv8 for every supported target.
#
# SERIAL BY DEFAULT, AND THAT IS NOT A PREFERENCE
# -----------------------------------------------
# Each ThinLTO link peaks at several GB. This machine has 8 cores but only about
# 4 GB free, so two concurrent platform builds do not run twice as fast -- the
# kernel starts reclaiming and every process on the box, including the browser,
# stalls. A previous run of the sibling project hit exactly this. Targets are
# therefore built one after another, and each link is capped at HV8_LINK_JOBS.
#
# A FAILED TARGET DOES NOT STOP THE RUN: the point of a matrix build is to learn
# which platforms are broken, and aborting on the first failure hides the rest.
# The exit status is non-zero if anything failed.
#
# RESUMABLE: a target whose artifact already exists is skipped unless --force is
# given, so a run interrupted by disk or time can be continued.
#
# USAGE
#   tools/build-all.sh [--targets LIST] [--force] [--jobs N] [--no-package]
#                      [--with-monolith] [--skip-icu] [--gn-only] [--dist DIR]
#
# Packaging produces two shapes, deliberately kept apart:
#   hv8-core-<target>       the loadable library + header  (~9-12 MB)
#   hv8-monolith-<target>   the v8_monolith static archive (--with-monolith)

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"

# name|archive-or-library-name
ALL_TARGETS=(
  linux-x86_64
  linux-x86
  linux-arm64
  windows-x86_64
  windows-x86
  windows-arm64
  macos-x86_64
  macos-arm64
)

TARGETS=("${ALL_TARGETS[@]}")
FORCE=0
JOBS=${JOBS:-$(nproc)}
NO_PACKAGE=0
SKIP_ICU=0
WITH_MONOLITH=0
GN_ONLY=0
DIST=${DIST_DIR:-$ROOT_DIR/dist}

usage() {
  sed -n '/^# USAGE/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
  case $1 in
    --targets)
      IFS=',' read -r -a TARGETS <<<"$2"
      shift 2
      ;;
    --force) FORCE=1; shift ;;
    --jobs) JOBS=$2; shift 2 ;;
    --no-package) NO_PACKAGE=1; shift ;;
    --with-monolith) WITH_MONOLITH=1; shift ;;
    --skip-icu) SKIP_ICU=1; shift ;;
    --gn-only) GN_ONLY=1; shift ;;
    --dist) DIST=$2; shift 2 ;;
    --status) STATUS=1; shift ;;
    -h | --help) usage 0 ;;
    *) printf 'build-all: unknown argument: %s\n' "$1" >&2; usage 1 ;;
  esac
done

CHROMIUM_SRC=$(resolve_chromium_src)
export CHROMIUM_SRC
require_chromium_src "$CHROMIUM_SRC" || exit 1

# --status answers "what is built and what is left" without building anything.
#
# The question came up in every session and was answered by reading `ls` and
# guessing at sizes, which is exactly the kind of question a tool should answer:
# a half-built target and a never-started one look identical from the outside,
# and the difference decides whether resuming is minutes or an hour.
if [[ ${STATUS:-0} == 1 ]]; then
  printf '%-16s %-10s %s\n' TARGET STATE DETAIL
  for target in "${TARGETS[@]}"; do
    out_dir=$CHROMIUM_SRC/out/Hv8-$target
    lib=$out_dir/libhv8.so
    [[ $target == windows-* ]] && lib=$out_dir/hv8.dll
    [[ $target == macos-* ]] && lib=$out_dir/libhv8.dylib
    archive=$(find "$out_dir/obj" -name "$(case $target in windows-*) printf 'v8_monolith.lib' ;; *) printf 'libv8_monolith.a' ;; esac)" 2>/dev/null | head -1)
    if [[ -f $lib ]]; then
      printf '%-16s %-10s %s\n' "$target" built "$(du -h "$lib" | cut -f1)"
    elif [[ -n $archive ]]; then
      printf '%-16s %-10s %s\n' "$target" linked "archive present, library not linked"
    elif [[ -d $out_dir ]]; then
      # A configured directory with objects means a run was started and can be
      # resumed; without them it is only a gn gen.
      objects=$(find "$out_dir" -name '*.o' 2>/dev/null | wc -l)
      if [[ $objects -gt 0 ]]; then
        printf '%-16s %-10s %s\n' "$target" partial "$objects objects, resumable"
      else
        printf '%-16s %-10s %s\n' "$target" configured "gn gen done, nothing compiled"
      fi
    else
      printf '%-16s %-10s %s\n' "$target" absent "never built"
    fi
  done
  exit 0
fi

printf 'build-all: source tree %s\n' "$CHROMIUM_SRC"
printf 'build-all: targets     %s\n' "${TARGETS[*]}"
printf 'build-all: jobs        %s (link jobs %s)\n' "$JOBS" "${HV8_LINK_JOBS:-2}"

# The ICU dataset is embedded, so it has to be right before anything is built.
# Checked once here rather than per target: regenerating it mid-run would
# invalidate the artifacts already produced.
if [[ $SKIP_ICU == 0 ]]; then
  if [[ -f $CHROMIUM_SRC/third_party/icu/common/icudtl.dat.hv8-pristine ]]; then
    printf 'build-all: ICU dataset already trimmed\n'
  else
    printf 'build-all: trimming ICU dataset (this takes a few minutes)\n'
    "$ROOT_DIR/tools/icu-build.sh" --src "$CHROMIUM_SRC" || {
      printf 'build-all: ICU trimming failed; continuing with the full dataset\n' >&2
      printf 'build-all: every artifact will be ~8.5 MiB larger than intended\n' >&2
    }
  fi
fi

# Isolation is a precondition, not a warning. If a file the build writes is still
# hard-linked to another tree, the build would modify that other project -- and
# if the tree is at the wrong revision, every artifact produced here is suspect.
# Failing before the first compile is the only point where that is cheap.
if ! "$ROOT_DIR/tools/check-isolation.sh" --quiet; then
  printf 'build-all: refusing to build; run tools/bootstrap-isolated-src.sh or tools/unshare-tree.sh\n' >&2
  exit 1
fi
printf 'build-all: isolation verified\n'

archive_for() {
  case $1 in
    windows-*) printf 'v8_monolith.lib\n' ;;
    *) printf 'libv8_monolith.a\n' ;;
  esac
}

results=()
failed=0

for target in "${TARGETS[@]}"; do
  out_dir=$CHROMIUM_SRC/out/Hv8-$target
  script=$ROOT_DIR/tools/build-core-$target.sh

  if [[ ! -x $script ]]; then
    printf '\n=== %s ===\nbuild-all: no such build script: %s\n' "$target" "$script" >&2
    results+=("$target|SKIP|no script")
    continue
  fi

  printf '\n=== %s ===\n' "$target"

  start=$(date +%s)
  if [[ $FORCE == 0 && $GN_ONLY == 0 ]]; then
    # A build is considered complete when its archives exist. Checking the
    # archive rather than a marker file means an interrupted run is detected
    # correctly: a marker would claim success for a link that never finished.
    found=$(find "$out_dir/obj" -name "$(archive_for "$target")" 2>/dev/null | head -1)
    if [[ -n $found ]]; then
      printf 'build-all: archive already present; skipping (use --force to rebuild)\n'
      # Recorded with the artifact's size, not a placeholder, so the summary and
      # the packaging step treat a resumed target exactly like a freshly built
      # one. Using a distinct "SKIP" token here meant a resumed run packaged
      # nothing at all, silently.
      existing=$(find "$out_dir" -maxdepth 1 \( -name 'libhv8.so' -o -name 'libhv8.dylib' -o -name 'hv8.dll' \) 2>/dev/null | head -1)
      if [[ -n $existing ]]; then
        results+=("$target|OK|$(stat -c%s "$existing")")
      else
        results+=("$target|SKIP|no library")
      fi
      continue
    fi
  fi

  # The x86 targets need 32-bit host tools (V8 builds its generators for the
  # target ISA and executes them). tools/build-core-*.sh handles this by
  # assembling a private runtime when none is installed system-wide, so there is
  # nothing to block on here. See docs/CROSS_COMPILE.md 5.6.

  run_ok=0
  if [[ $GN_ONLY == 1 ]]; then
    HV8_GN_ONLY=1 JOBS=$JOBS "$script" && run_ok=1
  else
    JOBS=$JOBS "$script" && run_ok=1
  fi
  elapsed=$(( $(date +%s) - start ))

  if [[ $run_ok == 0 ]]; then
    printf 'build-all: %s FAILED after %ss\n' "$target" "$elapsed" >&2
    results+=("$target|FAIL|${elapsed}s")
    failed=$((failed + 1))
    continue
  fi

  if [[ $GN_ONLY == 1 ]]; then
    results+=("$target|GEN|${elapsed}s")
    continue
  fi

  # Strip + audit, then record the size that will be reported.
  if "$ROOT_DIR/tools/check-artifacts.sh" --out "$out_dir" --target "$target" --static; then
    artifact=$(find "$out_dir" -maxdepth 1 \( -name 'libhv8.so' -o -name 'libhv8.dylib' -o -name 'hv8.dll' \) | head -1)
    if [[ -n $artifact ]]; then
      results+=("$target|OK|$(stat -c%s "$artifact")")
    else
      results+=("$target|OK|0")
    fi
  else
    printf 'build-all: %s built but FAILED the artifact audit\n' "$target" >&2
    results+=("$target|AUDIT|${elapsed}s")
    failed=$((failed + 1))
  fi
done

# ---------------------------------------------------------------------------
# Size table.
#
# Reported for every target including the ones that did not build, because a
# missing row is exactly the information that matters when a platform starts
# failing.
# ---------------------------------------------------------------------------
printf '\n=== size summary ===\n'
printf '%-18s %-8s %12s %12s %8s\n' TARGET STATUS BYTES MiB TIME
for row in "${results[@]}"; do
  IFS='|' read -r name status value <<<"$row"
  case $status in
    OK)
      printf '%-18s %-8s %12s %12s\n' "$name" "$status" "$value" \
        "$(awk "BEGIN{printf \"%.1f\", $value/1048576}")"
      ;;
    *)
      printf '%-18s %-8s %12s %12s\n' "$name" "$status" "-" "${value:--}"
      ;;
  esac
done

if [[ $GN_ONLY == 1 || $NO_PACKAGE == 1 ]]; then
  printf '\nbuild-all: %s failed\n' "$failed"
  [[ $failed -eq 0 ]]
  exit $?
fi

# ---------------------------------------------------------------------------
# Package.
#
# zstd rather than gzip: it decompresses several times faster at the same ratio,
# which matters when the archive is fetched on every install. Packages are
# written with --no-icu-note; the ICU dataset is embedded, so there is nothing
# to ship beside the library.
# ---------------------------------------------------------------------------
mkdir -p "$DIST"
printf '\n=== packaging -> %s ===\n' "$DIST"

version=$(tr -d '[:space:]' <"$ROOT_DIR/VERSION" 2>/dev/null || printf '0.0.0')
for row in "${results[@]}"; do
  IFS='|' read -r name status value <<<"$row"
  [[ $status == OK ]] || continue

  out_dir=$CHROMIUM_SRC/out/Hv8-$name
  artifact=$(find "$out_dir" -maxdepth 1 \( -name 'libhv8.so' -o -name 'libhv8.dylib' -o -name 'hv8.dll' \) | head -1)
  [[ -n $artifact ]] || continue

  stage=$(mktemp -d)
  cp "$artifact" "$stage/"
  cp "$ROOT_DIR/core/abi/hv8.h" "$stage/" 2>/dev/null || true

  # The monolith ships as a SEPARATE archive, never inside the default one.
  # Putting it here was tried and is wrong: v8_monolith is 103-494 MiB
  # uncompressed, so the distribution archive went from 9 MB to 53-73 MB, which
  # is the opposite of the size goal this pipeline exists to meet.
  #
  # The two artifacts have different consumers -- the shared library is loaded,
  # the archive is linked against -- so they are published separately and each
  # can be fetched on its own.
  monolith=''
  if [[ $WITH_MONOLITH == 1 ]]; then
    monolith=$(find "$out_dir/obj" -name "$(archive_for "$name")" 2>/dev/null | head -1)
    if [[ -n $monolith ]]; then
      cp "$monolith" "$stage/"
    fi
  fi

  if [[ $WITH_MONOLITH == 1 ]]; then
    base=hv8-monolith-${name}-v${version}
  else
    base=hv8-core-${name}-v${version}
  fi
  if command -v zstd >/dev/null 2>&1; then
    archive=$DIST/$base.tar.zst
    tar -C "$stage" -cf - . | zstd -q -19 -T0 -o "$archive" -f
  else
    archive=$DIST/$base.tar.gz
    tar -C "$stage" -czf "$archive" .
  fi
  rm -rf "$stage"

  printf '%-18s %10s bytes  %8s  %s\n' "$name" "$(stat -c%s "$archive")" \
    "$(du -h "$archive" | cut -f1)" "$(basename "$archive")"
done

printf '\nbuild-all: %s target(s) failed\n' "$failed"
[[ $failed -eq 0 ]]
