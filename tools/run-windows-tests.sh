#!/usr/bin/env bash
# Runs the Windows acceptance suite on an x86_64 Linux host via wine.
#
# Everything is rootless: the wine packages are fetched with apt-get download
# and unpacked with dpkg-deb, and the prefix lives under $HOME.
#
# Wine is a reimplementation of the Windows API, not a CPU emulator, so this
# only covers windows-x86_64. An ARM64 Windows binary would additionally need
# an aarch64 wine, which Ubuntu does not package.
#
# Four things have to line up, and each one produces a misleading error when it
# does not:
#
#   1. wineserver, wine-stable and wineapploader all hardcode /usr/lib/wine/.
#      They cannot be used from an extracted tree, so this script invokes the
#      wine64 loader directly with WINELOADER/WINESERVER pointing at the tree.
#   2. The unix side of wine (ntdll.so, win32u.so) is dlopen'd, so it needs
#      LD_LIBRARY_PATH; WINEDLLPATH only covers the PE side.
#   3. wine's user32.dll and dbghelp.dll import zlib1.dll, which ships in
#      libz-mingw-w64 rather than in wine. Without it wine reports ordinary
#      APIs such as CreateDialogParamW as "unimplemented", which reads like a
#      broken wine build rather than a missing dependency.
#   4. zlib1.dll has to be inside the prefix's system32. Copying it only into
#      the wine tree is not enough once the prefix exists.
#
# Usage: tools/run-windows-tests.sh [target]

set -Eeuo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"
export CHROMIUM_SRC=$(resolve_chromium_src)

TARGET=${1:-windows-x86_64}
# As above: a prebuilt directory is what CI has.
if [[ -n ${HV8_WINDOWS_CORE:-} ]]; then
  OUT_DIR=$HV8_WINDOWS_CORE
else
  OUT_DIR=$CHROMIUM_SRC/out/Hv8-$TARGET
fi
WORK=${HV8_WINE_WORK:-$HOME/.hv8-wine}
WINE_LIB=$WORK/extract/usr/lib/wine
WINE_BASE=$WORK/extract/usr/lib/x86_64-linux-gnu/wine
export WINEPREFIX=${WINEPREFIX:-$HOME/.hv8-wineprefix}

mkdir -p "$WORK"
cd "$WORK"

if [[ ! -x $WINE_LIB/wine64 ]]; then
  printf 'run-windows-tests: fetching wine\n'
  apt-get download wine64 libwine wine libz-mingw-w64 >/dev/null 2>&1
  for deb in wine64_*.deb libwine_*.deb wine_*.deb libz-mingw-w64_*.deb; do
    dpkg-deb -x "$deb" extract/
  done
  # The packaged wineserver hardcodes /usr/lib/wine/; make it resolve its
  # siblings instead so the tree stays self-contained.
  cat > "$WINE_LIB/wineserver" <<'INNER'
#!/bin/sh -e
dir=$(cd "$(dirname "$0")" && pwd)
for cand in "$dir/wineserver64" "$dir/wineserver32"; do
    test -x "$cand" && exec "$cand" -p0 "$@"
done
echo "error: unable to find wineserver executable." >&2
exit 1
INNER
  chmod +x "$WINE_LIB/wineserver"
  cp extract/usr/x86_64-w64-mingw32/lib/zlib1.dll "$WINE_BASE/x86_64-windows/"
fi

export WINELOADER=$WINE_LIB/wine64
export WINESERVER=$WINE_LIB/wineserver64
export WINEDLLPATH=$WINE_BASE
export LD_LIBRARY_PATH=$WINE_BASE/x86_64-unix:$WINE_BASE${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
[ -z "${WINEDEBUG:-}" ] && export WINEDEBUG=-all

if [[ ! -d $WINEPREFIX/drive_c/windows/system32 ]]; then
  printf 'run-windows-tests: initialising prefix\n'
  "$WINELOADER" wineboot --init >/dev/null 2>&1 || true
fi
cp -f "$WORK/extract/usr/x86_64-w64-mingw32/lib/zlib1.dll" \
      "$WINEPREFIX/drive_c/windows/system32/"

cd "$OUT_DIR"
printf 'run-windows-tests: running %s acceptance suite under wine\n\n' "$TARGET"
"$WINELOADER" ./hv8_smoke.exe
