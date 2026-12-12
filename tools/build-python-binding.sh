#!/usr/bin/env bash
set -Eeuo pipefail

# Builds nanobind's backend with the system compiler.
#
# It is not a GN target because Chromium's clang carries the find-bad-constructs
# plugin, which always errors on third-party code and cannot be downgraded with
# a warning flag. The backend is plain C++ over the CPython C API and no libc++
# type crosses its boundary, so building it separately is safe; only module.cpp
# must match libhv8's libc++.
#
# Output: build/nanobind-backend/libnanobind_backend.a

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
VENV=$ROOT_DIR/.venv
OUT_DIR=$ROOT_DIR/build/nanobind-backend

if [[ ! -x $VENV/bin/python ]]; then
  printf 'build-python-binding: no venv at %s; run tools/setup-python.sh first\n' "$VENV" >&2
  exit 1
fi

NB_DIR=$("$VENV/bin/python" -c 'import nanobind, pathlib; print(pathlib.Path(nanobind.__file__).parent)')
PY_INC=$("$VENV/bin/python" -c 'import sysconfig; print(sysconfig.get_paths()["include"])')

# pyconfig.h is reached through <multiarch-triple/pythonX.Y/pyconfig.h>, so the
# multiarch directory must be on the include path. It is added relative to the
# Python include root so that no host libc headers come with it.
PY_MULTIARCH=$(dirname "$PY_INC")/x86_64-linux-gnu

mkdir -p "$OUT_DIR"
rm -f "$OUT_DIR"/*.o "$OUT_DIR"/libnanobind_backend.a

SOURCES=(
  common.cpp
  error.cpp
  implicit.cpp
  nb_datetime.cpp
  nb_enum.cpp
  nb_func.cpp
  nb_internals.cpp
  nb_ndarray.cpp
  nb_static_property.cpp
  nb_type.cpp
  trampoline.cpp
)

for src in "${SOURCES[@]}"; do
  g++ -std=c++17 -fPIC -O2 -DNB_BUILD -fexceptions -frtti \
    -I"$PY_INC" -I"$PY_MULTIARCH" \
    -I"$NB_DIR/include" -I"$NB_DIR/src" -I"$NB_DIR/ext/robin_map/include" \
    -c "$NB_DIR/src/$src" -o "$OUT_DIR/${src%.cpp}.o"
done

ar rcs "$OUT_DIR/libnanobind_backend.a" "$OUT_DIR"/*.o

printf 'build-python-binding: %s\n' "$OUT_DIR/libnanobind_backend.a"
