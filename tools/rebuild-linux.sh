#!/usr/bin/env bash
# Rebuild lane for local iteration: regenerate the embedded bootstrap header from
# js/bootstrap.js, sync core/source into the Chromium checkout, regenerate the
# ninja files and link libhv8.so.
#
# WHY NOT tools/build-core-linux-x86_64.sh: that script does the full pipeline
# (toolchain prep, ICU trim check, per-target GN args) and re-appends its GN
# block to args.gn, which duplicates keys on every run. This lane assumes the
# build directory already exists and only refreshes what changed.
set -Eeuo pipefail
ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"
CHROMIUM_SRC=$(resolve_chromium_src)
OUT_DIR=${OUT_DIR:-$CHROMIUM_SRC/out/Hv8-linux-x86_64}
GN=$CHROMIUM_SRC/buildtools/linux64/gn
NINJA=$CHROMIUM_SRC/third_party/ninja/ninja

"$ROOT_DIR/tools/generate-bootstrap-header.sh"
"$ROOT_DIR/tools/generate-version-header.sh" >/dev/null
"$ROOT_DIR/tools/sync-core.sh"

cd "$OUT_DIR"
# --root is deliberately NOT passed: with it, gn resolves the build arg file
# against a different root and rejects chrome_pgo_phase as unused.
"$GN" gen . --fail-on-unused-args \
  --root-target=//hv8 \
  '--root-pattern=//hv8/*' \
  '--root-pattern=//v8:v8_monolith'

cd "$CHROMIUM_SRC"
"$NINJA" -C "$OUT_DIR" hv8

# The Python binding loads the library from the build tree, so keep it in step.
cp "$OUT_DIR/libhv8.so" "$ROOT_DIR/build/python/hv8/libhv8.so"
printf 'rebuild: %s -> build/python/hv8/libhv8.so\n' "$OUT_DIR/libhv8.so"
