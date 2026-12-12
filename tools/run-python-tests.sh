#!/usr/bin/env bash
# Runs the Python test suite.
#
# Two modes, because they answer different questions and have different costs:
#
#   default   the behaviour tests, fast, safe to run on every change
#   --gates   additionally the AGENTS.md acceptance gates (G2-G5): concurrency,
#             memory plateau, stability under hostile input, and worker/main
#             consistency. Slower, and meant as a release check.
#
#   --installed  run against an installed wheel instead of the build tree. This
#             is the only mode that verifies packaging, so it is what
#             tools/build-wheel.sh points at.
#
# Usage: tools/run-python-tests.sh [--gates] [--installed] [pytest args...]

set -Eeuo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
VENV=$ROOT_DIR/.venv

[[ -x $VENV/bin/python ]] || { printf 'run-python-tests: no venv; run tools/setup-python.sh\n' >&2; exit 1; }

gates=0
installed=0
args=()
for arg in "$@"; do
  case "$arg" in
    --gates)     gates=1 ;;
    --installed) installed=1 ;;
    *)           args+=("$arg") ;;
  esac
done

if [[ $installed == 1 ]]; then
  # Verify an *installed* package, which is the only way to catch packaging
  # defects: a RUNPATH pointing at the build tree, a wheel with no binaries, a
  # version setuptools rejects. Those all pass when running from the source
  # tree, because there the library is found by PYTHONPATH.
  #
  # HV8_TEST_PYTHON selects the interpreter that has the wheel installed;
  # without it there is nothing to verify, so fail rather than silently test
  # the source tree and report success.
  python=${HV8_TEST_PYTHON:-}
  if [[ -z $python ]]; then
    printf 'run-python-tests: --installed needs HV8_TEST_PYTHON pointing at an interpreter with hv8 installed\n' >&2
    exit 1
  fi
  [[ -x $python ]] || { printf 'run-python-tests: %s is not executable\n' "$python" >&2; exit 1; }
  "$python" -c 'import hv8' 2>/dev/null || {
    printf 'run-python-tests: %s cannot import hv8\n' "$python" >&2
    exit 1
  }
  VENV=$(dirname "$(dirname "$python")")
else
  # The build tree is not on sys.path, so point at it explicitly.
  export PYTHONPATH=$ROOT_DIR/build/python${PYTHONPATH:+:$PYTHONPATH}
fi

if [[ $gates == 1 ]]; then
  marker=()
else
  marker=(-m 'not gate')
fi

printf 'run-python-tests: %s\n' \
  "$([[ $installed == 1 ]] && echo 'installed package' || echo 'build tree')"

"$VENV/bin/python" -m pytest "$ROOT_DIR/tests" -q "${marker[@]}" "${args[@]+"${args[@]}"}"
