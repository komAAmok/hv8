#!/usr/bin/env python3
"""Collects freshly built Cores into core/binaries and refreshes their manifests.

The binaries are committed rather than built in CI. AGENTS.md 4 requires V8 to
be built locally with GN and never on a CI runner, so CI cannot produce them;
its job is to package and test what was built here. Committing the artifacts is
what makes that split possible, and the manifest is the provenance record that
says which Chromium revision produced them.

A target whose build directory is missing is skipped with a warning rather than
silently leaving a stale artifact in place, and the manifest is only rewritten
when the bytes actually changed, so a rebuild that produces an identical library
does not churn the repository.

    tools/install-core-binaries.py
    tools/install-core-binaries.py --targets linux-x86_64 linux-arm64
    tools/install-core-binaries.py --check      # verify, write nothing
"""

import argparse
import hashlib
import json
import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]


def resolve_chromium_src() -> pathlib.Path:
    """Resolves the Chromium checkout the same way the shell scripts do.

    core-paths.sh is the single rule for this; duplicating it here would let the
    two disagree, and a wrong path looks exactly like a target that was never
    built.
    """
    import os
    import subprocess

    override = os.environ.get("CHROMIUM_SRC")
    if override:
        return pathlib.Path(override).expanduser().resolve()
    out = subprocess.run(
        ["bash", "-c", f'source "{ROOT}/tools/core-paths.sh"; resolve_chromium_src'],
        capture_output=True, text=True, check=True).stdout.strip()
    return pathlib.Path(out).resolve()

# target -> (library filename, extra files)
#
# The acceptance binary ships alongside the library. CI runs it against the
# downloaded artifact, so an artifact holding only the library would leave the
# runners with nothing to execute; it is small next to the library (tens of KB
# against tens of MB) and makes the release self-testing.
TARGETS = {
    "linux-x86_64": ("libhv8.so", ("hv8_smoke",)),
    "linux-arm64": ("libhv8.so", ("hv8_smoke",)),
    "windows-x86_64": ("hv8.dll", ("hv8_smoke.exe",)),
    "windows-arm64": ("hv8.dll", ("hv8_smoke.exe",)),
    "macos-x86_64": ("libhv8.dylib", ("hv8_smoke",)),
    "macos-arm64": ("libhv8.dylib", ("hv8_smoke",)),
}


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def read_abi_version() -> int:
    """Reads HV8_ABI_VERSION from the header, the single source of truth."""
    header = (ROOT / "core" / "abi" / "hv8.h").read_text()
    for line in header.splitlines():
        if line.startswith("#define HV8_ABI_VERSION"):
            return int(line.split()[-1])
    raise SystemExit("install-core-binaries: HV8_ABI_VERSION not found in hv8.h")


def read_chromium_revision() -> str:
    return (ROOT / "CHROMIUM_REVISION").read_text().strip()


def runtime_dependencies(path: pathlib.Path) -> list:
    """Lists DT_NEEDED entries, so CI can check they resolve on the runner.

    Only ELF is covered: the manifest records what the loader will ask for, and
    a missing entry is the failure this field exists to catch.
    """
    if path.suffix != ".so":
        return []
    try:
        import subprocess

        out = subprocess.run(
            ["readelf", "-d", str(path)], capture_output=True, text=True, check=True
        ).stdout
    except (OSError, subprocess.CalledProcessError):
        return []
    names = []
    for line in out.splitlines():
        if "NEEDED" in line and "[" in line:
            names.append(line.split("[", 1)[1].rstrip("]").strip())
    return sorted(set(names))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--chromium-src", default=None,
                        help="Chromium checkout (default: resolved by "
                             "tools/core-paths.sh, or $CHROMIUM_SRC)")
    parser.add_argument("--targets", nargs="*", default=None,
                        help="Targets to collect (default: all that were built)")
    parser.add_argument("--check", action="store_true",
                        help="Verify manifests against the built artifacts and "
                             "write nothing")
    args = parser.parse_args()

    chromium = (pathlib.Path(args.chromium_src).expanduser().resolve()
                if args.chromium_src else resolve_chromium_src())
    if not (chromium / "v8").is_dir():
        print(f"install-core-binaries: no Chromium checkout at {chromium}",
              file=sys.stderr)
        return 1

    abi = read_abi_version()
    revision = read_chromium_revision()
    wanted = args.targets or list(TARGETS)

    collected, missing = [], []
    for target in wanted:
        library, extras = TARGETS[target]
        build_dir = chromium / "out" / f"Hv8-{target}"
        source = build_dir / library
        if not source.is_file():
            missing.append(target)
            continue

        dest_dir = ROOT / "core" / "binaries" / target
        dest = dest_dir / library
        manifest_path = dest_dir / "manifest.json"

        digest = sha256(source)
        size = source.stat().st_size

        if args.check:
            if not manifest_path.is_file():
                print(f"  {target}: manifest missing")
                return 1
            existing = json.loads(manifest_path.read_text())
            if existing.get("sha256") != digest:
                print(f"  {target}: manifest sha256 does not match the build")
                return 1
            if existing.get("abi_version") != abi:
                print(f"  {target}: manifest abi {existing.get('abi_version')} "
                      f"!= header {abi}")
                return 1
            print(f"  {target}: ok ({existing['sha256'][:12]})")
            continue

        dest_dir.mkdir(parents=True, exist_ok=True)
        changed = (not dest.is_file()) or sha256(dest) != digest
        if changed:
            shutil.copy2(source, dest)
        for extra in extras:
            extra_src = build_dir / extra
            if not extra_src.is_file():
                # A missing test binary would make the release untestable, which
                # is worse than failing here.
                print(f"install-core-binaries: {target} is missing {extra}",
                      file=sys.stderr)
                return 1
            shutil.copy2(extra_src, dest_dir / extra)

        manifest = {
            "project": "hv8",
            "core": "hv8",
            "abi_version": abi,
            "chromium_revision": revision,
            "target": target,
            "library": library,
            "sha256": digest,
            "size_bytes": size,
            "runtime_dependencies": runtime_dependencies(dest),
        }
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
        collected.append((target, size, digest[:12], changed))

    if missing:
        # Loud, because a target that was not built must not be mistaken for one
        # that was collected unchanged.
        print("install-core-binaries: not built, skipped: " + ", ".join(missing),
              file=sys.stderr)

    if args.check:
        return 0

    for target, size, digest, changed in collected:
        print(f"  {target}: {size} bytes  {digest}  "
              f"{'updated' if changed else 'unchanged'}")
    if not collected and not missing:
        print("install-core-binaries: nothing to do")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
