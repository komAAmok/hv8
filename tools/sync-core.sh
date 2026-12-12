#!/usr/bin/env bash
set -Eeuo pipefail

# Copies the hv8-owned Core sources into the Chromium checkout.
#
# Chromium resolves #include "hv8/x.h" from its own source root, so every file
# is flattened into $CHROMIUM_SRC/hv8/. The repository keeps them split by role:
#   core/abi/     - the single C ABI header
#   core/source/  - the implementation
#   core/exports/ - per-platform symbol export tables

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$(dirname "${BASH_SOURCE[0]}")/core-paths.sh"
CHROMIUM_SRC=$(resolve_chromium_src)

die() {
  printf 'sync-core: %s\n' "$*" >&2
  exit 1
}

test -d "$CHROMIUM_SRC/v8" \
  || die "no Chromium checkout at $CHROMIUM_SRC; set CHROMIUM_SRC to your Chromium checkout"

EXPECTED_REVISION=$(tr -d '[:space:]' <"$ROOT_DIR/CHROMIUM_REVISION")
ACTUAL_REVISION=$(git -C "$CHROMIUM_SRC" rev-parse HEAD)
[[ $ACTUAL_REVISION == "$EXPECTED_REVISION" ]] \
  || die "Chromium revision mismatch: expected $EXPECTED_REVISION, got $ACTUAL_REVISION"

# hv8 depends only on //v8:monolith, so it needs no Chromium patches. The V8
# submodule is never modified: a pristine V8 is a hard requirement (AGENTS.md
# 1.1). If a patch ever becomes necessary, restore the marker-verified
# apply_patch helper that this repository used while it still linked //gin.

# The version header is generated, not copied, so the VERSION file stays the
# single source of truth for both the C library and the Python package.
"$ROOT_DIR/tools/generate-version-header.sh" >/dev/null
"$ROOT_DIR/tools/generate-bootstrap-header.sh" >/dev/null

DEST="$CHROMIUM_SRC/hv8"
# Wipe the destination first: a file removed from this repository would
# otherwise linger in the checkout and keep being compiled.
rm -rf "$DEST"
mkdir -p "$DEST"

cp "$ROOT_DIR/core/abi/hv8.h" "$DEST/hv8.h"
cp "$ROOT_DIR"/core/source/* "$DEST/"
cp "$ROOT_DIR"/core/exports/* "$DEST/"


printf 'sync-core: synced hv8 into %s at %s\n' "$DEST" "$ACTUAL_REVISION"
