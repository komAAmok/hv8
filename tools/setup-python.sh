#!/usr/bin/env bash
set -Eeuo pipefail

# Creates the repository virtualenv, installs nanobind, builds nanobind's
# backend, and prints the GN arguments the binding needs.
#
# Keeping the venv and the backend inside the repository is what lets the GN
# arguments stay derivable instead of hard-coding a developer's paths.

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
VENV=$ROOT_DIR/.venv

if [[ ! -x $VENV/bin/python ]]; then
  printf 'setup-python: creating %s\n' "$VENV"
  python3 -m venv "$VENV"
fi

"$VENV/bin/pip" install --quiet --upgrade pip
"$VENV/bin/pip" install --quiet nanobind

"$ROOT_DIR/tools/build-python-binding.sh"

NB_DIR=$("$VENV/bin/python" -c 'import nanobind, pathlib; print(pathlib.Path(nanobind.__file__).parent)')
PY_INC=$("$VENV/bin/python" -c 'import sysconfig; print(sysconfig.get_paths()["include"])')

printf '\nsetup-python: add these to args.gn:\n'
printf '  hv8_nanobind_dir = "%s"\n' "$NB_DIR"
printf '  hv8_python_include = "%s"\n' "$PY_INC"
printf '  hv8_nanobind_backend_lib = "%s"\n' "$ROOT_DIR/build/nanobind-backend/libnanobind_backend.a"
