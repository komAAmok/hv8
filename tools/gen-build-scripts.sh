#!/usr/bin/env bash
set -Eeuo pipefail

# Generates a build-core-<platform>.sh for every supported target.
#
# All platforms must carry identical flags except for the target triple, so a
# difference in behaviour can only come from the platform. This script keeps them
# that way instead of leaving eight near-identical files to drift; the flags
# themselves live in tools/hv8-args.sh, which both the generated scripts and
# tools/build-all.sh share.
#
# Usage: tools/gen-build-scripts.sh

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
TEMPLATE=$ROOT_DIR/tools/build-core-template.sh

test -f "$TEMPLATE" || {
  printf 'gen-build-scripts: missing %s\n' "$TEMPLATE" >&2
  exit 1
}

# name|cpu|os
#
# The cpu spelling is GN's, which is not the marketing name: 32-bit x86 is "x86"
# (not "ia32") and what is called x86_64 elsewhere is "x64".
TARGETS=(
  'linux-x86_64|x64|linux'
  'linux-x86|x86|linux'
  'linux-arm64|arm64|linux'
  'windows-x86_64|x64|win'
  'windows-x86|x86|win'
  'windows-arm64|arm64|win'
  'macos-x86_64|x64|mac'
  'macos-arm64|arm64|mac'
)

for entry in "${TARGETS[@]}"; do
  IFS='|' read -r name cpu os <<<"$entry"
  out=$ROOT_DIR/tools/build-core-${name}.sh
  sed -e "s|@TARGET_NAME@|${name}|g" \
      -e "s|@TARGET_CPU@|${cpu}|g" \
      -e "s|@TARGET_OS@|${os}|g" \
      "$TEMPLATE" >"$out"
  chmod +x "$out"
  printf 'wrote %s (os=%s cpu=%s)\n' "${out##*/}" "$os" "$cpu"
done
