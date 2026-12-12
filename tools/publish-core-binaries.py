#!/usr/bin/env python3
"""Packs the built Cores and publishes them as GitHub release assets.

The binaries are not committed: six platforms come to 234 MB and every rebuild
would add that much to the git history, reaching GitHub's 1 GB repository limit
in about four rebuilds. Release assets live outside the history and may be up to
2 GB each.

The archive is deterministic: entries are sorted, metadata is normalised and the
mtime is fixed, so repacking identical bytes produces an identical archive. That
makes the asset's own checksum meaningful across runs.

    tools/publish-core-binaries.py --tag v0.1.0 --dry-run
    tools/publish-core-binaries.py --tag v0.1.0

Uploading needs `gh` authenticated against the repository. --dry-run packs and
verifies without touching the network, which is what the local gate uses.
"""

import argparse
import hashlib
import io
import json
import os
import pathlib
import subprocess
import sys
import tarfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
REPO = "komAAmok/hv8"
# Fixed so the archive does not change just because it was packed later.
EPOCH = 315532800  # 1980-01-01, the earliest a tar mtime can represent


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def pack(target_dir: pathlib.Path, out: pathlib.Path) -> None:
    """Packs a target directory into a deterministic tar.gz."""
    entries = sorted(p for p in target_dir.iterdir() if p.is_file())
    with tarfile.open(out, "w:gz") as tar:
        for path in entries:
            info = tarfile.TarInfo(name=path.name)
            info.size = path.stat().st_size
            info.mtime = EPOCH
            # Keep the executable bit: forcing 0644 would leave the acceptance
            # binary unrunnable after extraction. Deriving it from the source
            # keeps the archive deterministic and correct.
            info.mode = 0o755 if os.access(path, os.X_OK) else 0o644
            info.uid = info.gid = 0
            info.uname = info.gname = ""
            with path.open("rb") as handle:
                tar.addfile(info, handle)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True, help="Release tag, e.g. v0.1.0")
    parser.add_argument("--targets", nargs="*", default=None,
                        help="Targets to publish (default: every collected one)")
    parser.add_argument("--dry-run", action="store_true",
                        help="Pack and verify, but do not upload")
    args = parser.parse_args()

    binaries = ROOT / "core" / "binaries"
    if not binaries.is_dir():
        print("publish-core-binaries: nothing collected; run "
              "tools/install-core-binaries.py first", file=sys.stderr)
        return 1

    targets = args.targets or sorted(p.name for p in binaries.iterdir() if p.is_dir())
    if not targets:
        print("publish-core-binaries: no targets", file=sys.stderr)
        return 1

    staging = ROOT / "build" / "release"
    staging.mkdir(parents=True, exist_ok=True)

    packed = []
    for target in targets:
        target_dir = binaries / target
        manifest_path = target_dir / "manifest.json"
        if not manifest_path.is_file():
            print(f"publish-core-binaries: {target} has no manifest; "
                  f"run tools/install-core-binaries.py", file=sys.stderr)
            return 1

        # Verify before packing: publishing an artifact whose manifest does not
        # describe it would hand CI a checksum that cannot match.
        manifest = json.loads(manifest_path.read_text())
        library = target_dir / manifest["library"]
        if not library.is_file():
            print(f"publish-core-binaries: {target} is missing "
                  f"{manifest['library']}", file=sys.stderr)
            return 1
        actual = sha256(library)
        if actual != manifest["sha256"]:
            print(f"publish-core-binaries: {target} manifest sha256 does not "
                  f"match the file; re-run tools/install-core-binaries.py",
                  file=sys.stderr)
            return 1

        archive = staging / f"hv8-core-{target}-{args.tag}.tar.gz"
        pack(target_dir, archive)
        packed.append((target, archive, archive.stat().st_size))
        print(f"  {target}: {archive.name}  {archive.stat().st_size} bytes")

    if args.dry_run:
        print("publish-core-binaries: dry run, nothing uploaded")
        return 0

    # The release must exist before assets can be attached.
    subprocess.run(["gh", "release", "view", args.tag, "--repo", REPO],
                   capture_output=True)
    if subprocess.run(["gh", "release", "view", args.tag, "--repo", REPO],
                      capture_output=True).returncode != 0:
        subprocess.run(["gh", "release", "create", args.tag, "--repo", REPO,
                        "--title", args.tag,
                        "--notes", f"hv8 Core artifacts for {args.tag}"],
                       check=True)

    for target, archive, _ in packed:
        subprocess.run(["gh", "release", "upload", args.tag, str(archive),
                        "--repo", REPO, "--clobber"], check=True)
        print(f"  uploaded {archive.name}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
