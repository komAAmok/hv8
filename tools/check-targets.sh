#!/usr/bin/env bash
# Validates every target's toolchain wiring without compiling anything.
#
# A full build is tens of minutes per target, so this runs the real build
# scripts with HV8_GN_ONLY=1: same args, same toolchain preparation, same
# source sync, but it stops after GN generation. A broken sysroot or SDK path
# is then obvious in seconds instead of an hour.
#
# Usage: tools/check-targets.sh
set -uo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

# Kept in step with gen-build-scripts.sh BY CONSTRUCTION: the list is derived
# from the scripts that actually exist, so a target cannot be added to the
# generator and silently skipped here. It previously named six of eight, and the
# two it omitted -- linux-x86 and windows-x86 -- were exactly the ones whose
# 32-bit path was broken.
TARGETS=()
for _script in "$ROOT_DIR"/tools/build-core-*.sh; do
  _name=${_script##*/build-core-}
  _name=${_name%.sh}
  [[ $_name == template ]] && continue
  TARGETS+=("$_name")
done

failed=0
for target in "${TARGETS[@]}"; do
  script=$ROOT_DIR/tools/build-core-$target.sh
  printf '%-16s ' "$target"
  if [[ ! -x $script ]]; then
    printf 'MISSING\n'
    failed=1
    continue
  fi
  if HV8_GN_ONLY=1 "$script" >"/tmp/hv8-check-$target.log" 2>&1; then
    printf 'OK\n'
  else
    printf 'FAILED\n'
    grep -m3 -E 'ERROR|error:|No such file' "/tmp/hv8-check-$target.log" | sed 's/^/    /'
    failed=1
  fi
done
exit $failed