#!/usr/bin/env bash
# Builds a wheel containing the extension and the core library.
#
# The core library is bundled rather than referenced. An earlier build recorded
# the build directory in RUNPATH, which made the extension importable on the
# machine that built it and nowhere else; the wheel would install cleanly and
# then fail at import. $ORIGIN plus a copy of libhv8.so inside the package is
# what makes "pip install and it works" true.
#
# The wheel is platform specific and not manylinux: libhv8 links the system
# libstdc++ and libm, so it is tagged for the platform it was built on. Making
# it manylinux would mean building against an old glibc, which is a separate
# project from this one.
#
# Usage: tools/build-wheel.sh [target]
#   target defaults to linux-x86_64

set -Eeuo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"
export CHROMIUM_SRC=$(resolve_chromium_src)

TARGET=${1:-linux-x86_64}
VENV=$ROOT_DIR/.venv
DIST=$ROOT_DIR/dist

[[ -x $VENV/bin/python ]] || { printf 'build-wheel: no venv; run tools/setup-python.sh\n' >&2; exit 1; }
[[ -d $CHROMIUM_SRC/out/Hv8-$TARGET ]] || {
  printf 'build-wheel: no build for %s; run tools/build-core-%s.sh first\n' "$TARGET" "$TARGET" >&2
  exit 1
}

# The extension must be rebuilt for the requested target, because it embeds the
# library and its RUNPATH is resolved relative to itself.
LIBHV8_DIR=$CHROMIUM_SRC/out/Hv8-$TARGET \
  "$ROOT_DIR/tools/build-python-extension.sh"

STAGE=$ROOT_DIR/build/wheel
rm -rf "$STAGE"
mkdir -p "$STAGE/hv8"

# Only what ships: the package sources and the two binaries.
cp "$ROOT_DIR/bindings/python/hv8/__init__.py" "$STAGE/hv8/"
cp "$ROOT_DIR"/build/python/hv8/_hv8*.so "$STAGE/hv8/"
cp "$CHROMIUM_SRC/out/Hv8-$TARGET/libhv8.so" "$STAGE/hv8/"
[[ -f $ROOT_DIR/README.md ]] && cp "$ROOT_DIR/README.md" "$STAGE/"
cp "$ROOT_DIR/pyproject.toml" "$STAGE/"
# VERSION drives the dynamic version in pyproject.toml, so it has to be present
# in the staging tree or the build silently falls back to 0.0.0.
cp "$ROOT_DIR/VERSION" "$STAGE/"

# The wheel must not carry the developer's build directory, so verify the
# RUNPATH here as well: this is the artifact that leaves the machine.
ext=$(ls "$STAGE"/hv8/_hv8*.so | head -1)
# grep -c rather than -q, for the same SIGPIPE/pipefail reason as
# check-artifacts.sh: -q exits early and can fail a pipeline that matched.
if [[ $(readelf -d "$ext" | grep RUNPATH | grep -cE '/(home|Users|tmp)/' || true) -gt 0 ]]; then
  printf 'build-wheel: %s records an absolute RUNPATH; the wheel would not be portable\n' "$ext" >&2
  readelf -d "$ext" | grep RUNPATH >&2
  exit 1
fi

mkdir -p "$DIST"
( cd "$STAGE" && "$VENV/bin/python" -m pip wheel . --no-deps --no-build-isolation -w "$DIST" >/dev/null )

# setuptools labels a package with no ext_modules as py3-none-any, which would
# claim the wheel is portable when it contains a platform specific .so. The tag
# is corrected after the fact; the alternative is a build backend that derives
# it from the contents, which is more machinery than this needs.
wheel_built=$(ls -t "$DIST"/hv8-*.whl | head -1)
if [[ $(basename "$wheel_built") == *py3-none-any* ]]; then
  # A wheel tag is three parts: python, abi, platform. A CPython extension is
  # ABI specific, so the abi part must repeat the interpreter tag; writing just
  # "cp312-linux_x86_64" produces a filename pip rejects as invalid.
  tag=$("$VENV/bin/python" - <<'PYTAG'
from packaging.tags import sys_tags
t = next(sys_tags())
print(f"{t.interpreter}-{t.abi}-{t.platform}")
PYTAG
)
  fixed=${wheel_built/py3-none-any/$tag}
  mv "$wheel_built" "$fixed"
  "$VENV/bin/python" - "$fixed" "$tag" <<'PYFIX'
import sys, zipfile, shutil, pathlib
wheel, tag = sys.argv[1], sys.argv[2]
src = pathlib.Path(wheel)
tmp = src.with_suffix('.tmp')
with zipfile.ZipFile(src) as zin, zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as zout:
    for item in zin.infolist():
        data = zin.read(item.filename)
        if item.filename.endswith('WHEEL'):
            text = data.decode()
            text = text.replace('Tag: py3-none-any', 'Tag: ' + tag)
            if 'Root-Is-Purelib: true' in text:
                text = text.replace('Root-Is-Purelib: true', 'Root-Is-Purelib: false')
            data = text.encode()
        zout.writestr(item, data)
shutil.move(tmp, src)
PYFIX
fi

wheel=$(ls -t "$DIST"/hv8-*.whl | head -1)
printf 'build-wheel: %s (%s)\n' "$wheel" "$(du -h "$wheel" | cut -f1)"

# Verify the wheel by installing it somewhere clean and importing it. Checking
# the archive contents is not enough: a wheel can contain the right files and
# still fail to import, which is exactly what an absolute RUNPATH does.
if [[ ${HV8_SKIP_WHEEL_TEST:-0} != 1 ]]; then
  printf 'build-wheel: verifying in a throwaway venv\n'
  check=$(mktemp -d)
  python3 -m venv "$check/venv" >/dev/null 2>&1
  "$check/venv/bin/pip" install --quiet pytest packaging >/dev/null 2>&1
  "$check/venv/bin/pip" install --quiet "$wheel" >/dev/null 2>&1
  if HV8_TEST_PYTHON=$check/venv/bin/python \
       "$ROOT_DIR/tools/run-python-tests.sh" --installed --gates >"$check/out" 2>&1; then
    tail -1 "$check/out"
  else
    printf 'build-wheel: the wheel failed its own test suite\n' >&2
    tail -20 "$check/out" >&2
    rm -rf "$check"
    exit 1
  fi
  rm -rf "$check"
fi

# Report what actually landed in the archive rather than what was intended.
"$VENV/bin/python" - "$wheel" <<'PY'
import sys, zipfile
names = zipfile.ZipFile(sys.argv[1]).namelist()
for n in sorted(names):
    print('  ' + n)
PY
