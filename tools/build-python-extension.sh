#!/usr/bin/env bash
set -Eeuo pipefail

# Builds the Python extension.
#
# The extension is built with the system compiler rather than inside Chromium.
# That is safe because hv8.h is a pure C ABI: no libc++ type crosses the
# boundary, so the extension does not need to match libhv8's libc++ exactly. It
# only needs the libhv8 shared library at run time.
#
# Building it inside Chromium is not viable: Chromium's clang carries the
# find-bad-constructs plugin, which always errors on third-party code such as
# nanobind's headers, and the diagnostic cannot be downgraded to a warning.
#
# Output: build/python/hv8/_hv8.<abi>.so

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
VENV=$ROOT_DIR/.venv
OUT_DIR=$ROOT_DIR/build/python
CHROMIUM_SRC=${CHROMIUM_SRC:-$HOME/chromium/src}

source "$ROOT_DIR/tools/core-paths.sh"
CHROMIUM_SRC=$(resolve_chromium_src)

if [[ ! -x $VENV/bin/python ]]; then
  printf 'build-python-binding: no venv; run tools/setup-python.sh first\n' >&2
  exit 1
fi

LIBHV8_DIR=${LIBHV8_DIR:-$CHROMIUM_SRC/out/Hv8-linux-x86_64}
if [[ ! -f $LIBHV8_DIR/libhv8.so ]]; then
  printf 'build-python-binding: no libhv8.so in %s; build the core first\n' "$LIBHV8_DIR" >&2
  exit 1
fi

"$ROOT_DIR/tools/build-python-binding.sh"

NB_DIR=$("$VENV/bin/python" -c 'import nanobind, pathlib; print(pathlib.Path(nanobind.__file__).parent)')
PY_INC=$("$VENV/bin/python" -c 'import sysconfig; print(sysconfig.get_paths()["include"])')
PY_MULTIARCH=$(dirname "$PY_INC")/x86_64-linux-gnu
EXT_SUFFIX=$("$VENV/bin/python" -c 'import sysconfig; print(sysconfig.get_config_var("EXT_SUFFIX"))')

# The ABI header is included as <hv8/hv8.h>, so a staging directory mirrors
# that layout rather than pointing the include path at core/abi.
STAGE=$ROOT_DIR/build/include
mkdir -p "$STAGE/hv8"
cp "$ROOT_DIR/core/abi/hv8.h" "$STAGE/hv8/hv8.h"

mkdir -p "$OUT_DIR/hv8"

# Ship the core library inside the package and resolve it purely through
# $ORIGIN.
#
# An earlier version also added -rpath "$LIBHV8_DIR", which is this developer's
# build directory. It made the extension work here and nowhere else: the wheel
# would install cleanly and then fail to import on any other machine, because
# the recorded path does not exist there. $ORIGIN is the directory the extension
# itself lives in, so the library is found wherever the package is installed.
cp -f "$LIBHV8_DIR/libhv8.so" "$OUT_DIR/hv8/libhv8.so"

# The package's Python files are part of the build tree too. They were never
# refreshed, so build/python/hv8/__init__.py stayed at whatever it was the day the
# directory was created while the extension beside it moved on -- and a stale
# __init__ imports cleanly and then lacks the names the new extension exports,
# which reads as "the binding is broken" rather than "the tree is stale".
for py in "$ROOT_DIR/bindings/python/hv8"/*.py; do
  cp -f "$py" "$OUT_DIR/hv8/$(basename "$py")"
done

# C++20: V8 13.x headers require it; v8config.h hard-errors on C++17.
# BoringSSL headers come from the checkout; the crypto library is Chromium
# static archive when present, else the system libcrypto, which is
# ABI-compatible with those headers (verified vs the SHA-256 reference).
# The extension does NOT link BoringSSL. crypto.subtle is implemented inside
# libhv8 and reached through the hv8_sha256_hex / hv8_aes_gcm_* entry points, so
# linking a second copy of the crypto library here would duplicate state and,
# as measured, fail outright: the Chromium archive ships without an index.

g++ -std=c++20 -fPIC -shared -O2 -fexceptions -frtti -fvisibility=hidden \
  -I"$PY_INC" -I"$PY_MULTIARCH" \
  -I"$NB_DIR/include" -I"$NB_DIR/src" -I"$NB_DIR/ext/robin_map/include" \
  -I"$STAGE" -I"$ROOT_DIR/bindings/python" \
  "$ROOT_DIR/bindings/python/module.cpp" \
  "$ROOT_DIR/bindings/python/extras.cc" \
  "$ROOT_DIR/build/nanobind-backend/libnanobind_backend.a" \
  -L"$LIBHV8_DIR" -lhv8 \
  -Wl,-rpath,'$ORIGIN' \
  -o "$OUT_DIR/hv8/_hv8$EXT_SUFFIX"

# The point of the change above is portability, so verify it rather than
# assuming: any absolute path in RUNPATH would reintroduce the original bug.
#
# grep -c, not grep -q: -q exits on the first match and sends SIGPIPE upstream,
# and under `set -o pipefail` that fails the whole pipeline with 141 -- so the
# check reads as "no RUNPATH" even when there is one. Measured in
# check-artifacts.sh, where the identical pattern reported five present features
# as missing from a library containing hundreds of occurrences of each.
runpath=$(readelf -d "$OUT_DIR/hv8/_hv8$EXT_SUFFIX" 2>/dev/null | grep 'RUNPATH' || true)
if [[ -n $runpath ]]; then
  if [[ $(printf '%s\n' "$runpath" | grep -cE '/(home|Users|tmp)/' || true) -gt 0 ]]; then
    printf 'build-python-binding: RUNPATH still contains an absolute path:\n' >&2
    readelf -d "$OUT_DIR/hv8/_hv8$EXT_SUFFIX" | grep RUNPATH >&2
    exit 1
  fi
fi

printf 'build-python-binding: %s\n' "$OUT_DIR/hv8/_hv8$EXT_SUFFIX"
printf 'build-python-binding: %s\n' "$OUT_DIR/hv8/libhv8.so"
