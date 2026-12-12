#!/usr/bin/env bash
# Runs the arm64 acceptance suite on an x86_64 host via qemu-user.
#
# Everything here is rootless: qemu comes from a .deb extracted into a scratch
# directory and the rootfs is assembled from packages fetched from
# ports.ubuntu.com. Nothing is installed system-wide.
#
# Why this is not just "run qemu": a Chromium sysroot contains *stub* shared
# libraries. Its ld-2.31.so is 8784 bytes and has no _dl_start, and its
# libgcc_s.so.1 is 12896 bytes. They exist so the linker can resolve symbols
# during a cross build; they cannot be executed. Running an arm64 binary
# against one produces a SIGSEGV inside the loader that looks like a V8 bug.
# A working rootfs therefore needs real arm64 libc and libgcc.
#
# Usage: tools/run-arm64-tests.sh [target]
#   target defaults to linux-arm64

set -Eeuo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"
export CHROMIUM_SRC=$(resolve_chromium_src)

TARGET=${1:-linux-arm64}
# A prebuilt directory lets this run without a Chromium checkout, which is what
# CI has: the release asset is unpacked and the suite runs against it.
if [[ -n ${HV8_ARM64_CORE:-} ]]; then
  OUT_DIR=$HV8_ARM64_CORE
else
  OUT_DIR=$CHROMIUM_SRC/out/Hv8-$TARGET
fi
WORK=${HV8_QEMU_WORK:-/tmp/hv8-qemu}
ROOTFS=$WORK/rootfs

# Modern Ubuntu puts runtime libraries under /usr/lib/aarch64-linux-gnu while
# older layouts use /lib/aarch64-linux-gnu. Both are searched, so the checks
# below must look in both places.
LIBDIR=$ROOTFS/usr/lib/aarch64-linux-gnu
LEGACY_LIBDIR=$ROOTFS/lib/aarch64-linux-gnu
find_lib() {
  for d in "$LIBDIR" "$LEGACY_LIBDIR"; do
    [[ -s $d/$1 ]] && { printf '%s\n' "$d/$1"; return 0; }
  done
  return 1
}
PORTS=http://ports.ubuntu.com/ubuntu-ports/pool/main

fetch() {
  # fetch <url> <destination>
  [[ -s $2 ]] && return 0
  curl -sfL --retry 2 --max-time 180 -o "$2" "$1"
  [[ -s $2 ]] || { printf 'fetch failed: %s\n' "$1" >&2; return 1; }
}

printf 'run-arm64-tests: preparing qemu and rootfs in %s\n' "$WORK"
mkdir -p "$WORK" "$LIBDIR" "$ROOTFS/lib" "$ROOTFS/usr/lib/aarch64-linux-gnu"

# --- qemu-user-static, extracted rather than installed ---------------------
if [[ ! -x $WORK/qemu-aarch64-static ]]; then
  ( cd "$WORK"
    apt-get download qemu-user-static >/dev/null 2>&1
    deb=$(ls -1 qemu-user-static_*.deb | head -1)
    dpkg-deb -x "$deb" qemu-extract
    cp qemu-extract/usr/bin/qemu-aarch64-static .
    chmod +x qemu-aarch64-static )
fi
QEMU=$WORK/qemu-aarch64-static
"$QEMU" --version | head -1

# --- a real arm64 runtime --------------------------------------------------
# The loader must be a real file, not a symlink into /usr/lib: qemu resolves
# the interpreter path itself and an absolute symlink escapes the -L prefix.
if [[ ! -s $ROOTFS/lib/ld-linux-aarch64.so.1 ]]; then
  fetch "$PORTS/g/glibc/libc6_2.42-0ubuntu3.1_arm64.deb" "$WORK/libc6.deb"
  # Extract the package whole rather than picking files out of it. libc is not
  # just libc.so.6: the loader pulls in nss modules, the gconv tables and the
  # locale config, and a partial copy segfaults inside the loader in a way that
  # looks like a fault in the program under test.
  dpkg-deb -x "$WORK/libc6.deb" "$ROOTFS"
  # qemu resolves the interpreter path itself, so /lib/ld-linux-aarch64.so.1
  # must be a real file: an absolute symlink into /usr/lib escapes the -L prefix.
  cp -L "$ROOTFS/usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1" \
        "$ROOTFS/lib/ld-linux-aarch64.so.1"
fi

# libgcc_s.so.1 from the Chromium sysroot is a 12896 byte stub with no usable
# unwinder, so the real one is required.
existing=$(find_lib libgcc_s.so.1 || true)
if [[ -z $existing ]] || [[ $(stat -c %s "$existing") -lt 100000 ]]; then
  fetch "$PORTS/g/gcc-14/libgcc-s1_14.2.0-4ubuntu2~24.04.1_arm64.deb" "$WORK/libgcc.deb"
  dpkg-deb -x "$WORK/libgcc.deb" "$ROOTFS"
fi

# libhv8 is C++, so libstdc++ is needed at runtime even though the smoke test
# itself is C.
if ! find_lib libstdc++.so.6 >/dev/null; then
  src=$(find "$CHROMIUM_SRC/build/linux/debian_bullseye_arm64-sysroot" -name 'libstdc++.so.6' 2>/dev/null | head -1)
  [[ -n $src ]] && cp -L "$src" "$LIBDIR/"
fi
find_lib libstdc++.so.6 >/dev/null || { printf 'libstdc++.so.6 missing\n' >&2; exit 1; }
g=$(find_lib libgcc_s.so.1 || true)
[[ -n $g ]] || { printf 'libgcc_s.so.1 missing\n' >&2; exit 1; }
printf 'run-arm64-tests: libgcc_s.so.1 = %s bytes\n' "$(stat -c %s "$g")"

test -s "$LIBDIR/libgcc_s.so.1" || { printf 'libgcc_s.so.1 missing\n' >&2; exit 1; }
printf 'run-arm64-tests: rootfs ready (%s)\n' "$(du -sh "$ROOTFS" | cut -f1)"

# --- run ------------------------------------------------------------------
cd "$OUT_DIR"
printf 'run-arm64-tests: running %s acceptance suite under qemu\n\n' "$TARGET"
"$QEMU" -L "$ROOTFS" -E LD_LIBRARY_PATH="$OUT_DIR" ./hv8_smoke
