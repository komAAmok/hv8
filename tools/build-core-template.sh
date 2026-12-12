#!/usr/bin/env bash
set -Eeuo pipefail

# Builds the hv8 Core for @TARGET_NAME@.
#
# Generated from tools/build-core-template.sh by tools/gen-build-scripts.sh.
# Edit the template, not this file.

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"
source "$ROOT_DIR/tools/hv8-args.sh"

CHROMIUM_SRC=$(resolve_chromium_src)
export CHROMIUM_SRC
require_chromium_src "$CHROMIUM_SRC"

TARGET=@TARGET_NAME@
TARGET_OS=@TARGET_OS@
TARGET_CPU=@TARGET_CPU@
OUT_DIR=${OUT_DIR:-$CHROMIUM_SRC/out/Hv8-$TARGET}
JOBS=${JOBS:-$(nproc)}
GN=$CHROMIUM_SRC/buildtools/linux64/gn
NINJA=$CHROMIUM_SRC/third_party/ninja/ninja

test -x "$GN" || { printf 'build-core: no gn at %s\n' "$GN" >&2; exit 1; }
test -x "$NINJA" || { printf 'build-core: no ninja at %s\n' "$NINJA" >&2; exit 1; }

# Chromium's build scripts index os.environ["PATH"] without a default, so a
# process environment without PATH fails the Windows configure step with
# "KeyError: 'PATH'" -- which reads as a broken Visual Studio install rather
# than as a missing variable. Measured in a sandbox whose shell had PATH but
# whose child processes did not inherit it.
if [[ -z ${PATH:-} ]]; then
  export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
  printf 'build-core: PATH was unset; using a default one\n' >&2
fi

# Cross toolchains need their SDK laid out the way Chromium expects. The
# preparation is idempotent, so it is safe to run on every build.
#
# A missing toolchain root is reported HERE, naming the override. Without this
# check the path is built from an empty root -- measured, "/xwin-winsysroot" and
# "/toolchains/osxcross-target" -- and the failure surfaces as a list of files
# that "are incomplete", which reads as a corrupt SDK rather than as "the SDK is
# not here and you did not say where it is".
case "$TARGET" in
  windows-*)
    if [[ -z ${XWIN_ROOT:-} ]]; then
      _tc=$(resolve_chromium_toolchain)
      [[ -n $_tc ]] || {
        printf 'build-core: %s: no Chromium toolchain root found.\n' "$TARGET" >&2
        printf 'build-core: set CHROMIUM_TOOLCHAIN to the directory holding xwin-winsysroot,\n' >&2
        printf 'build-core: or XWIN_ROOT to the winsysroot itself.\n' >&2
        exit 1
      }
      XWIN_ROOT=$_tc/xwin-winsysroot
    fi
    python3 "$ROOT_DIR/tools/prepare-xwin-toolchain.py" "$XWIN_ROOT" "$CHROMIUM_SRC"
    ;;
  macos-*)
    if [[ -z ${OSXCROSS_TARGET:-} ]]; then
      _tc=$(resolve_chromium_toolchain)
      [[ -n $_tc ]] || {
        printf 'build-core: %s: no Chromium toolchain root found.\n' "$TARGET" >&2
        printf 'build-core: set CHROMIUM_TOOLCHAIN to the directory holding toolchains/,\n' >&2
        printf 'build-core: or OSXCROSS_TARGET to the osxcross target itself.\n' >&2
        exit 1
      }
      OSXCROSS_TARGET=$_tc/toolchains/osxcross-target
    fi
    python3 "$ROOT_DIR/tools/prepare-osxcross-toolchain.py" "$OSXCROSS_TARGET" "$CHROMIUM_SRC"
    ;;
esac

"$ROOT_DIR/tools/sync-core.sh"

# The ICU dataset is baked into the library, so it must be the trimmed one before
# anything is generated. Regenerating it is opt-in (HV8_REBUILD_ICU=1) because it
# takes minutes and only changes when the filter or the ICU version does.
if [[ ! -f $CHROMIUM_SRC/third_party/icu/common/icudtl.dat.hv8-pristine && ${HV8_REBUILD_ICU:-0} != 1 ]]; then
  printf 'build-core: warning: ICU data has not been trimmed; the library will embed the full dataset\n' >&2
  printf 'build-core: run tools/icu-build.sh once to cut ~8.5 MiB\n' >&2
fi
if [[ ${HV8_REBUILD_ICU:-0} == 1 ]]; then
  "$ROOT_DIR/tools/icu-build.sh" --src "$CHROMIUM_SRC"
fi

hv8_emit_args "$TARGET_OS" "$TARGET_CPU" "$OUT_DIR"

# Platform specifics that must be passed at generation time rather than as build
# args, because they depend on toolchain paths that only exist on this host.
EXTRA_GN=()
case "$TARGET" in
  macos-*)
    OSXCROSS_TARGET=${OSXCROSS_TARGET:-$(resolve_chromium_toolchain)/toolchains/osxcross-target}
    # The SDK version is discovered instead of hardcoded: osxcross ships a set of
    # them and a literal goes stale the moment the toolchain is refreshed.
    SDK_PATH=$(ls -d "$OSXCROSS_TARGET"/SDK/MacOSX*.sdk 2>/dev/null | sort -V | tail -1)
    if [[ -z $SDK_PATH ]]; then
      printf 'build-core: no MacOSX*.sdk under %s/SDK\n' "$OSXCROSS_TARGET" >&2
      exit 1
    fi
    SDK_VERSION=$(basename "$SDK_PATH" .sdk | sed 's/^MacOSX//')
    printf 'build-core: using macOS SDK %s (%s)\n' "$SDK_VERSION" "$SDK_PATH"
    {
      printf '\nmac_sdk_path = "%s"\n' "$SDK_PATH"
      printf 'mac_sdk_official_version = "%s"\n' "$SDK_VERSION"
    } >>"$OUT_DIR/args.gn"
    ;;
esac

# is_hv8_build gates //hv8's own assert, and it is declared inside //hv8/BUILD.gn
# rather than in a shared Chromium file, so hv8 needs no Chromium patch to
# publish it.
printf '\nis_hv8_build = true\n' >>"$OUT_DIR/args.gn"

cd "$CHROMIUM_SRC"
# Generation is scoped, because the tree also contains all of Chromium: without
# scoping, GN walks targets hv8 never links and fails on unrelated desktop
# dependencies ("GIO is required for building with GTK", from //ui/gtk).
#
# //v8:v8_monolith is listed as a second root on purpose. It is not reachable
# from //hv8 -- which links //v8 directly to avoid duplicate-symbol errors, see
# core/source/BUILD.gn -- so scoping to //hv8 alone would leave the static
# archive the pipeline exists to produce out of the graph entirely, and
# `ninja v8_monolith` would fail with "unknown target".
# PATH is passed explicitly. GN runs exec_script() children with the environment
# it was started with, and Chromium's vs_toolchain.py indexes os.environ["PATH"]
# without a default: with PATH absent from the process environment the Windows
# configure step dies with "KeyError: 'PATH'", which reads as a broken Visual
# Studio install. Exporting it above is not enough on its own when the caller
# started us with a stripped environment, so it is named here too.
PATH=${PATH:-/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin} \
"$GN" gen "$OUT_DIR" --fail-on-unused-args \
  --root-target=//hv8 \
  '--root-pattern=//hv8/*' \
  '--root-pattern=//v8:v8_monolith'

if [[ ${HV8_GN_ONLY:-0} == 1 ]]; then
  printf 'build-core: %s: gn gen OK (HV8_GN_ONLY=1, not compiling)\n' "$TARGET"
  exit 0
fi

# 32-bit x86 targets: V8 builds its code generators for the TARGET ISA and then
# EXECUTES them (v8/gni/snapshot_toolchain.gni selects clang_x86 when
# v8_current_cpu is "x86"). On a host with no 32-bit runtime at the standard
# paths the build dies with
#
#   FileNotFoundError: './clang_x86/bytecode_builtins_list_generator'
#
# which names a file that exists: it is a valid ELF 32-bit executable whose
# interpreter /lib/ld-linux.so.2 is missing. tools/hv8-i386-runtime.py assembles
# a private runtime from a loader already on this machine and rewrites each
# tool's ELF interpreter to point at it, so ninja's plain ./ invocation keeps
# working without root and without touching the build graph.
#
# ORDERING IS THE WHOLE PROBLEM, and it is why this converges in a loop rather
# than running the tools' targets first. Linking a generator and running the
# action that consumes it are INDEPENDENT ninja edges, so they are scheduled
# concurrently: by the time a tool exists it may already have been executed.
# Measured failure:
#
#   [462/463] LINK clang_x86/gen-regexp-special-case
#   [463/463] ACTION //v8:run_gen-regexp-special-case
#   FAILED: gen/v8/src/regexp/special-case.cc
#
# So: patch whatever 32-bit tools exist, run the build, and repeat. ninja is
# incremental, so each pass gets strictly further until it completes -- there are
# four generators, so it converges in a few passes.
# Compile first at full parallelism, then link at low parallelism.
#
# libhv8 is linked with ThinLTO, and each ThinLTO backend job peaks at several GB.
# On this machine (8 cores, ~4 GB free) --thinlto-jobs=all exhausts memory, the
# kernel starts thrashing, and unrelated processes get dragged down. Two phases
# keep the compile fast and make the link survive; this was a real observed
# failure, not a precaution.
LINK_JOBS=${HV8_LINK_JOBS:-2}

# The 32-bit runtime is a build artefact, and its path is SHORT on purpose.
#
# The ELF interpreter field is fixed-width: the patched ld.so path must fit in
# 70 bytes, and a path inside the output directory does not. Measured:
#
#   WARNING bytecode_builtins_list_generator: new interpreter
#   ".../out/Hv8-linux-x86/i386-runtime/ld.so" needs 70 bytes but only 19 are
#   available; use a shorter runtime path
#
# The patch then silently left the old interpreter in place and verification
# failed with a FileNotFoundError much later. /tmp is used by default because it
# is short and writable everywhere; HV8_I386_RUNTIME_DIR overrides it.
#
# HOME is deliberately not used: with HOME unset -- a container, a CI runner, a
# systemd unit -- `set -u` aborted the script at the first use with "HOME:
# unbound variable", before anything was compiled.
# 19 BYTES is the budget, and it is not negotiable: PT_INTERP in the i386
# sysroot is sized for "/lib/ld-linux.so.2" (19 with the NUL), and the segment
# cannot grow. Measured with /tmp/hv8-i386-runtime: "needs 28 bytes but only 19
# are available", the patch was skipped, and the generators then failed with a
# FileNotFoundError much later in the build.
#
# So the directory is two characters and the loader inside it is named "ld",
# which leaves /i/ld at 6 bytes -- comfortable. HV8_I386_RUNTIME_DIR overrides
# it for a caller who has a shorter path of their own.
I386_RUNTIME_DIR=${HV8_I386_RUNTIME_DIR:-/tmp/hv8i}
I386_RUNTIME=''
case "$TARGET" in
  *-x86)
    if [[ -e /lib/ld-linux.so.2 ]]; then
      printf 'build-core: %s: system 32-bit runtime present\n' "$TARGET"
    else
      printf 'build-core: %s: no system 32-bit runtime; preparing a private one\n' "$TARGET"
      python3 "$ROOT_DIR/tools/hv8-i386-runtime.py" \
        --out-dir "$OUT_DIR" --chromium-src "$CHROMIUM_SRC" --runtime "$I386_RUNTIME_DIR" || {
        printf 'build-core: %s: could not prepare a 32-bit runtime\n' "$TARGET" >&2
        printf 'build-core: install one with: sudo apt-get install libc6-i386 lib32stdc++6\n' >&2
        exit 1
      }
      # Only 32-bit objects live here, so 64-bit tools cannot load them and
      # ignore the path entirely (verified against clang, ninja and python3).
      export LD_LIBRARY_PATH="$I386_RUNTIME_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
      I386_RUNTIME=$I386_RUNTIME_DIR
    fi
    ;;
esac

if [[ -n $I386_RUNTIME ]]; then
  # Link the four generators FIRST, by name. ninja links a named target and
  # stops; it only runs the dependent run_* actions when those are requested. On
  # a fresh out dir the plain build otherwise dies at once, because the action
  # for bytecode_builtins_list_generator is scheduled before its linker output
  # exists -- so there is nothing to patch yet and the retry loop cannot start.
  for tool in bytecode_builtins_list_generator gen-regexp-special-case torque mksnapshot; do
    # Target names differ by platform ("tool" vs "clang_x86/tool"), so look it up.
    # `|| true` because grep exits 1 on no match and set -e would abort first.
    target=$({ "$NINJA" -C "$OUT_DIR" -t targets all 2>/dev/null \
      | grep -oE "^[A-Za-z0-9_/-]*${tool}: [A-Za-z0-9_]+\$" \
      | grep -vE "\.(inputs|harddeps|linkdeps)\$" \
      | sed 's/: .*//' | head -1; } || true)
    [[ -n $target ]] || continue
    # LD_LIBRARY_PATH must be exported (it is, above) so the freshly linked tool
    # can be executed by whatever action follows in the same ninja call.
    "$NINJA" -C "$OUT_DIR" -j"$JOBS" "$target" \
      || printf 'build-core: note: %s not linkable yet\n' "$tool"
  done

  # Patch straight away: linking the last tool may have run an earlier one.
  python3 "$ROOT_DIR/tools/hv8-i386-runtime.py" \
    --out-dir "$OUT_DIR" --chromium-src "$CHROMIUM_SRC" --runtime "$I386_RUNTIME_DIR" \
    --patch "$OUT_DIR" --quiet || true

  attempt=1
  passes=${HV8_X86_PASSES:-8}
  while :; do
    if "$NINJA" -C "$OUT_DIR" -j"$JOBS" hv8:hv8_smoke; then
      break
    fi
    n=$("$ROOT_DIR/tools/hv8-i386-runtime.py" \
      --out-dir "$OUT_DIR" --chromium-src "$CHROMIUM_SRC" --runtime "$I386_RUNTIME_DIR" \
      --patch "$OUT_DIR" --count-only 2>/dev/null || printf '0')
    printf 'build-core: pass %s stopped early; newly patched %s tool(s)\n' "$attempt" "$n"
    if [[ $attempt -ge $passes ]]; then
      printf 'build-core: %s did not converge after %s passes\n' "$TARGET" "$passes" >&2
      exit 1
    fi
    attempt=$((attempt + 1))
  done
else
  "$NINJA" -C "$OUT_DIR" -j"$JOBS" hv8:hv8_smoke
fi
"$NINJA" -C "$OUT_DIR" -j"$LINK_JOBS" hv8:hv8

# The static archive the pipeline actually exists to produce. v8_monolith is a
# v8_static_library target, so the output is obj/v8/libv8_monolith.a on
# Linux/macOS and v8_monolith.lib on Windows.
"$NINJA" -C "$OUT_DIR" -j"$LINK_JOBS" v8_monolith

# Strip the symbol table. A V8 build is ~99.8% V8 code, and the unstripped symbol
# table alone is roughly a third of the file while being useless to a release
# artifact. The exported ABI is declared separately (version script, .def,
# exported_symbols_list), so stripping cannot remove it; this is verified below
# rather than assumed.
STRIP=$CHROMIUM_SRC/third_party/llvm-build/Release+Asserts/bin/llvm-strip
if [[ -x $STRIP ]]; then
  for artifact in "$OUT_DIR"/libhv8.so "$OUT_DIR"/libhv8.dylib "$OUT_DIR"/hv8.dll; do
    [[ -f $artifact ]] && "$STRIP" --strip-unneeded "$artifact" 2>/dev/null || true
  done
fi

printf '\nbuild-core: artifacts in %s\n' "$OUT_DIR"
ls -la "$OUT_DIR"/libhv8.so "$OUT_DIR"/libhv8.dylib "$OUT_DIR"/hv8.dll \
      "$OUT_DIR"/hv8_smoke* 2>/dev/null || true
find "$OUT_DIR/obj" -name 'libv8_monolith.a' -o -name 'v8_monolith.lib' 2>/dev/null \
  | while read -r a; do ls -la "$a"; done

# Stripping must not touch the ABI. Confirm it, because a silently empty export
# table is exactly the failure mode -fvisibility=hidden produces (L3).
READELF=$CHROMIUM_SRC/third_party/llvm-build/Release+Asserts/bin/llvm-readelf
if [[ -x $READELF && -f "$OUT_DIR/libhv8.so" ]]; then
  count=$("$READELF" --dyn-syms -W "$OUT_DIR/libhv8.so" | grep -c 'hv8_' || true)
  # The expected count comes from the export table, not a literal: a hardcoded
  # number silently becomes wrong the moment the ABI grows, which is exactly what
  # the gate exists to catch.
  expected=$(grep -cE '^\s+hv8_' "$ROOT_DIR/core/exports/hv8.lds" || true)
  printf 'build-core: %s of %s exported hv8 symbols\n' "$count" "$expected"
  if [[ $count -lt $expected ]]; then
    printf 'build-core: EXPECTED at least %s exported symbols, found %s\n' \
      "$expected" "$count" >&2
    exit 1
  fi
fi
