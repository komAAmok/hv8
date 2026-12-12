#!/usr/bin/env bash
set -Eeuo pipefail

# Prepares everything needed to cross-compile V8 for all eight targets from a
# single Ubuntu x86_64 host.
#
# Every step is idempotent and skips work that is already done, so this is safe
# to re-run and is what a fresh machine (or CI) should call first.
#
# STEPS
#   1. Verify the host toolchain (git, python3, and the packages depot_tools and
#      the build need).
#   2. Fetch depot_tools if it is not present.
#   3. Create the hv8-private Chromium/V8 checkout (isolated from any other
#      project on the machine).
#   4. Pin the toolchains that Chromium ships as separate packages -- clang for
#      the pinned revision, plus the Windows and macOS compiler-rt runtimes that
#      are NOT part of the Linux clang package.
#   5. Fetch the Linux sysroots for i386 and arm64.
#   6. Report the state of the Windows (xwin) and macOS (osxcross) SDKs.
#
# WHAT THIS SCRIPT DELIBERATELY DOES NOT DO
#   It does not download several GB of Windows/macOS SDKs without being asked,
#   and it does not relink toolchains into another project's directories. It
#   reports what is missing and names the exact command instead.
#
# USAGE
#   tools/setup-toolchain.sh [--skip-deps] [--skip-clang] [--skip-sysroot]
#                            [--skip-cross-sdks] [--depot-tools DIR]
#                            [--chromium-src DIR] [--check]

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"

SKIP_DEPS=0
SKIP_CLANG=0
SKIP_SYSROOT=0
SKIP_CROSS_SDKS=0
CHECK_ONLY=0
DEPOT_TOOLS_DIR=${DEPOT_TOOLS_DIR:-${HOME}/depot_tools}

usage() {
  sed -n '/^# USAGE/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
  case $1 in
    --skip-deps) SKIP_DEPS=1; shift ;;
    --skip-clang) SKIP_CLANG=1; shift ;;
    --skip-sysroot) SKIP_SYSROOT=1; shift ;;
    --skip-cross-sdks) SKIP_CROSS_SDKS=1; shift ;;
    --depot-tools) DEPOT_TOOLS_DIR=$2; shift 2 ;;
    --chromium-src) HV8_CHROMIUM_SRC=$2; shift 2 ;;
    --check) CHECK_ONLY=1; shift ;;
    -h | --help) usage 0 ;;
    *) printf 'setup: unknown argument: %s\n' "$1" >&2; usage 1 ;;
  esac
done

step() { printf '\n=== %s ===\n' "$*"; }
ok() { printf '  ok      %s\n' "$*"; }
info() { printf '  info    %s\n' "$*"; }
missing() { printf '  MISSING %s\n' "$*"; }
die() {
  printf 'setup: %s\n' "$*" >&2
  exit 1
}

problems=0

# ---------------------------------------------------------------------------
step "1. host toolchain"
# ---------------------------------------------------------------------------
for tool in git python3 curl tar; do
  if command -v "$tool" >/dev/null 2>&1; then
    ok "$tool ($(command -v "$tool"))"
  else
    missing "$tool"
    problems=$((problems + 1))
  fi
done

# python3 must be recent enough for Chromium's scripts; 3.8 is the floor the
# tree enforces, and Ubuntu 24.04 ships 3.12.
py_ok=$(python3 -c 'import sys; print(1 if sys.version_info >= (3, 8) else 0)' 2>/dev/null || printf 0)
[[ $py_ok == 1 ]] && ok "python3 >= 3.8" || {
  missing "python3 >= 3.8"
  problems=$((problems + 1))
}

# Ninja and GN come from the checkout, so their absence on PATH is expected and
# is not reported as a problem.

# ---------------------------------------------------------------------------
step "2. depot_tools"
# ---------------------------------------------------------------------------
if [[ -d $DEPOT_TOOLS_DIR ]]; then
  ok "depot_tools at $DEPOT_TOOLS_DIR"
elif [[ $CHECK_ONLY == 1 || $SKIP_DEPS == 1 ]]; then
  info "depot_tools not at $DEPOT_TOOLS_DIR (skipped)"
else
  info "cloning depot_tools into $DEPOT_TOOLS_DIR"
  git clone --depth 1 \
    https://chromium.googlesource.com/chromium/tools/depot_tools.git \
    "$DEPOT_TOOLS_DIR" || die "could not clone depot_tools"
  ok "depot_tools cloned"
fi

# ---------------------------------------------------------------------------
step "3. isolated Chromium/V8 checkout"
# ---------------------------------------------------------------------------
HV8_SRC=$(resolve_chromium_src)
if require_chromium_src "$HV8_SRC" 2>/dev/null; then
  ok "checkout at $HV8_SRC"
else
  if [[ $CHECK_ONLY == 1 ]]; then
    missing "no isolated checkout at $HV8_SRC"
    problems=$((problems + 1))
  else
    info "creating it (this copies hard links, so minutes not hours)"
    "$ROOT_DIR/tools/bootstrap-isolated-src.sh" --target "$HV8_SRC" \
      || die "bootstrap failed"
    ok "checkout created at $HV8_SRC"
  fi
fi

if [[ -d $HV8_SRC/v8 ]]; then
  git -C "$HV8_SRC" checkout --detach --force \
    "$(tr -d '[:space:]' <"$ROOT_DIR/CHROMIUM_REVISION")" >/dev/null 2>&1 || true
fi

# ---------------------------------------------------------------------------
step "4. pinned clang and cross-target compiler runtimes"
# ---------------------------------------------------------------------------
# Chromium ships its toolchain as several GCS packages rather than one, and the
# Linux clang package contains only the host runtimes. Cross-compiling to Windows
# or macOS therefore needs the separate runtime packages, which update.py fetches
# only when it sees the target in a .gclient file. That is what
# $HV8_SRC/../.gclient is for.
CLANG_LIB="$HV8_SRC/third_party/llvm-build/Release+Asserts"

if [[ $SKIP_CLANG == 1 ]]; then
  info "clang update skipped"
elif [[ ! -d $CLANG_LIB ]]; then
  if [[ $CHECK_ONLY == 1 ]]; then
    missing "no clang under $CLANG_LIB"
    problems=$((problems + 1))
  fi
  info "no clang yet; it is fetched from the checkout, so run this again after step 3"
else
  # The revision matters: Chromium asserts that third_party/llvm-build matches
  # the CLANG_REVISION in tools/clang/scripts/update.py, and a mismatch is a hard
  # gn gen failure ("Did you forget to gclient sync?").
  want=$(grep -oE "CLANG_REVISION = '[^']+'" "$HV8_SRC/tools/clang/scripts/update.py" 2>/dev/null | cut -d"'" -f2 || printf '')
  sub=$(grep -oE "CLANG_SUB_REVISION = [0-9]+" "$HV8_SRC/tools/clang/scripts/update.py" 2>/dev/null | grep -oE '[0-9]+$' || printf '')
  have=$(cat "$CLANG_LIB/Release+Asserts/cr_build_revision" 2>/dev/null || cat "$CLANG_LIB/cr_build_revision" 2>/dev/null || printf '')
  # update.py stamps this file with the package version AND the enabled target
  # OSes, e.g. "llvmorg-24-...-2,win,mac", so comparing against the bare version
  # reports a mismatch on a correctly installed toolchain.
  have=${have%%,*}
  expected="$want-$sub"

  clang_dir=$(dirname "$CLANG_LIB")
  if [[ -n $expected && $have == "$expected" ]]; then
    ok "clang $have matches the pinned revision"
  elif [[ $CHECK_ONLY == 1 ]]; then
    missing "clang is $have but the tree pins $expected"
    problems=$((problems + 1))
  else
    info "clang is ${have:-absent} but the tree pins $expected; fetching"
    (cd "$HV8_SRC" && python3 tools/clang/scripts/update.py --package=clang) \
      || die "clang update failed"
    ok "clang updated"
  fi

  # The clang package does NOT contain llvm-objdump, and Chromium ships it as a
  # separate "objdump" package instead (tools/clang/scripts/update.py maps it to
  # llvmobjdump). It is not optional for macOS: build/toolchain/apple/
  # linker_driver.py runs llvm-otool (a symlink to llvm-objdump) to generate the
  # dylib's .TOC after linking, and without it the link fails at the very last
  # step with:
  #
  #   FileNotFoundError: '../../third_party/llvm-build/Release+Asserts/bin/llvm-otool'
  #
  # The dylib itself has already been produced at that point, which is what makes
  # this failure confusing: it looks like a link error but is a missing tool.
  objdump_bin=$CLANG_LIB/Release+Asserts/bin/llvm-objdump
  [[ -x $objdump_bin ]] || objdump_bin=$CLANG_LIB/bin/llvm-objdump
  if [[ -x $objdump_bin ]]; then
    ok "llvm-objdump present"
  elif [[ $CHECK_ONLY == 1 ]]; then
    missing "llvm-objdump (needed to link macOS dylibs)"
    problems=$((problems + 1))
  else
    info "llvm-objdump missing; fetching the objdump package (macOS link needs it)"
    (cd "$HV8_SRC" && python3 tools/clang/scripts/update.py --package=objdump) \
      || die "objdump package update failed"
    ok "llvm-objdump installed"
  fi

  # clang/24 is the major version directory V8's GN files and the hv8 prepare
  # scripts both name, so a bump shows up here rather than as a missing-file
  # error in two other places.
  clang_major=$(ls "$CLANG_LIB/lib/clang" 2>/dev/null | sort -V | tail -1)
  if [[ -n $clang_major ]]; then
    for pair in "windows/clang_rt.builtins-x86_64.lib" \
      "darwin/libclang_rt.osx.a"; do
      if [[ -e $CLANG_LIB/lib/clang/$clang_major/lib/$pair ]]; then
        ok "cross runtime $pair"
      else
        missing "cross runtime lib/clang/$clang_major/lib/$pair"
        problems=$((problems + 1))
      fi
    done
    if [[ $clang_major != 24 && $CHECK_ONLY == 0 ]]; then
      info "clang major is $clang_major, but V8's build files and tools/prepare-*.py name 24; update them if this was intentional"
    fi
  fi
fi

# ---------------------------------------------------------------------------
step "4b. 32-bit runtime (required by the two x86 targets)"
# ---------------------------------------------------------------------------
# V8 builds its code generators for the TARGET architecture and then executes
# them, so an x86 target needs 32-bit binaries to run on this host
# (v8/gni/snapshot_toolchain.gni selects "clang_x86" for v8_current_cpu "x86").
# Without a 32-bit loader the failure is:
#
#   FileNotFoundError: './bytecode_builtins_list_generator'
#
# which is misleading: the binary exists and is a valid ELF 32-bit executable.
#
# There is no args.gn workaround. Redirecting the generators to the x64 host
# toolchain makes them runnable but produces x64 heap layouts, and the compile
# then fails on Torque's own offset assertions ("expression evaluates to
# '16 == 12'"). V8 ships x64->arm64/mips/riscv/loong64 tool toolchains but
# deliberately none for x64->x86 for exactly that reason.
if [[ -e /lib/ld-linux.so.2 || -e /lib32/ld-linux.so.2 ]]; then
  ok "32-bit loader present (linux-x86 and windows-x86 can build)"
else
  missing "32-bit loader (/lib/ld-linux.so.2)"
  info "linux-x86 and windows-x86 REQUIRE it; the other six targets do not"
  info "install with: sudo apt-get install libc6-i386 lib32stdc++6"
  # Not counted as a blocker: six of eight targets build without it, so this is
  # reported rather than fatal.
fi

# ---------------------------------------------------------------------------
step "5. Linux sysroots (i386, arm64)"
# ---------------------------------------------------------------------------
# Building against the host glibc produces a library that only loads on machines
# at least as new as the build host. Chromium's sysroots fix the floor.
if [[ $SKIP_SYSROOT == 1 ]]; then
  info "sysroot fetch skipped"
else
  for arch in i386 arm64; do
    root=$(ls -d "$HV8_SRC"/build/linux/debian_*_"$arch"-sysroot 2>/dev/null | head -1)
    if [[ -n $root ]]; then
      ok "$arch sysroot ($(basename "$root"))"
    elif [[ $CHECK_ONLY == 1 ]]; then
      missing "$arch sysroot"
      problems=$((problems + 1))
    else
      info "installing the $arch sysroot"
      (cd "$HV8_SRC" && python3 build/linux/sysroot_scripts/install-sysroot.py --arch="$arch") \
        || die "sysroot install failed for $arch"
      ok "$arch sysroot installed"
    fi
  done
fi

# ---------------------------------------------------------------------------
step "6. Windows and macOS SDKs"
# ---------------------------------------------------------------------------
TOOLCHAIN_ROOT=$(resolve_chromium_toolchain)
XWIN=${XWIN_ROOT:-$TOOLCHAIN_ROOT/xwin-winsysroot}
OSXCROSS=${OSXCROSS_TARGET:-$TOOLCHAIN_ROOT/toolchains/osxcross-target}

if [[ $SKIP_CROSS_SDKS == 1 ]]; then
  info "cross SDK check skipped"
else
  msvc_include=$(ls -d "$XWIN"/VC/Tools/MSVC/*/include/vcruntime.h 2>/dev/null | head -1)
  if [[ -n $msvc_include ]]; then
    ok "xwin winsysroot at $XWIN"
  else
    missing "xwin winsysroot at $XWIN"
    info "Windows targets need it; see docs/CROSS_COMPILE.md for the xwin invocation"
    problems=$((problems + 1))
  fi

  if ls "$OSXCROSS"/SDK/MacOSX*.sdk >/dev/null 2>&1; then
    ok "osxcross at $OSXCROSS ($(ls -d "$OSXCROSS"/SDK/MacOSX*.sdk | xargs -n1 basename | sort -V | tail -1))"
  else
    missing "osxcross SDK at $OSXCROSS"
    info "macOS targets need it; see docs/CROSS_COMPILE.md for the osxcross invocation"
    problems=$((problems + 1))
  fi

  if [[ $problems -eq 0 ]]; then
    # The preparation scripts are what make the SDKs usable by Chromium; running
    # them here means the first build does not fail half way through.
    python3 "$ROOT_DIR/tools/prepare-xwin-toolchain.py" "$XWIN" "$HV8_SRC" >/dev/null 2>&1 \
      && ok "xwin metadata prepared" \
      || info "xwin metadata not prepared (expected if the SDK is absent)"
    python3 "$ROOT_DIR/tools/prepare-osxcross-toolchain.py" "$OSXCROSS" "$HV8_SRC" >/dev/null 2>&1 \
      && ok "osxcross metadata prepared" \
      || info "osxcross metadata not prepared (expected if the SDK is absent)"
  fi
fi

# ---------------------------------------------------------------------------
step "summary"
# ---------------------------------------------------------------------------
printf '  HV8_CHROMIUM_SRC=%s\n' "$HV8_SRC"
printf '  CHROMIUM_TOOLCHAIN=%s\n' "$TOOLCHAIN_ROOT"
printf '  XWIN_ROOT=%s\n' "$XWIN"
printf '  OSXCROSS_TARGET=%s\n' "$OSXCROSS"
printf '  free disk: %s\n' "$(df -h "$HV8_SRC" 2>/dev/null | awk 'NR==2{print $4}')"

if [[ $problems -gt 0 ]]; then
  printf '\nsetup: %s item(s) need attention before all eight targets can build\n' "$problems"
  # Only the cross SDKs are optional for a Linux-only build, so this is a
  # warning rather than a failure: `--check` is meant to report, and a caller
  # building just one platform should not be blocked by a missing macOS SDK.
  [[ $CHECK_ONLY == 1 ]] && exit 1
  exit 0
fi
printf '\nsetup: ready\n'
