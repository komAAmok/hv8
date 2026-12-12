#!/usr/bin/env python3
"""Downloads the Core artifacts for one target from a GitHub release.

The binaries are not committed. Six platforms come to 234 MB and each rebuild
would add that much to the git history, which reaches GitHub's 1 GB repository
limit in about four rebuilds. Releases hold them instead: they are outside the
history, and a release asset may be up to 2 GB.

AGENTS.md 4 requires V8 to be built locally with GN and never on a CI runner, so
CI cannot produce these. It downloads them, packages them and runs the suites.

    tools/fetch-core-binaries.py --target linux-x86_64 --tag v0.1.0
    tools/fetch-core-binaries.py --target linux-x86_64 --tag v0.1.0 --dest /tmp/core

The manifest is verified after extraction: its SHA-256 must match the file that
was unpacked. A release asset is fetched over the network, so a truncated or
substituted download has to fail here rather than three steps later as a
mysterious loader error.
"""

import argparse
import hashlib
import json
import os
import pathlib
import subprocess
import sys
import tarfile
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
REPO = "komAAmok/hv8"


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def asset_name(target: str, tag: str) -> str:
    return f"hv8-core-{target}-{tag}.tar.gz"


def curl(url: str, dest: pathlib.Path, token: str = "") -> bool:
    """Downloads with curl, optionally authenticated. Returns success."""
    cmd = ["curl", "-sfL", "--retry", "3", "-o", str(dest)]
    if token:
        cmd += ["-H", f"Authorization: token {token}"]
    cmd.append(url)
    try:
        return subprocess.run(cmd).returncode == 0 and dest.is_file() \
            and dest.stat().st_size > 0
    except OSError:
        return False


def api_asset_url(target: str, tag: str, token: str) -> str:
    """Finds the API asset URL for a target, which is the reliable route.

    An asset uploaded through the API can 404 on the web URL
    (github.com/<repo>/releases/download/...) while the API asset endpoint
    serves it. The API route needs a token, so it is the fallback rather than
    the first choice: a public release should download anonymously.
    """
    listing = subprocess.run(
        ["curl", "-sfL", "-H", f"Authorization: token {token}",
         f"https://api.github.com/repos/{REPO}/releases/tags/{tag}"],
        capture_output=True, text=True).stdout
    import json as _json
    try:
        release = _json.loads(listing)
    except ValueError:
        return ""
    name = asset_name(target, tag)
    for asset in release.get("assets", []):
        if asset.get("name") == name:
            return asset["url"]
    return ""


def download(url: str, dest: pathlib.Path, target: str, tag: str) -> None:
    """Fetches the asset, trying the anonymous web URL before the API."""
    if curl(url, dest):
        return
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN", "")
    if token:
        api = api_asset_url(target, tag, token)
        if api:
            # The API answers 302 to a signed URL; -L follows it.
            if subprocess.run(
                    ["curl", "-sfL", "--retry", "3", "-o", str(dest),
                     "-H", f"Authorization: token {token}",
                     "-H", "Accept: application/octet-stream", api]).returncode == 0 \
                    and dest.is_file() and dest.stat().st_size > 0:
                return
    raise SystemExit(
        f"fetch-core-binaries: could not download {dest.name}\n"
        f"  tried {url}\n"
        "  set GH_TOKEN to fall back to the API endpoint, which also works for "
        "a private repository")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", required=True,
                        help="Target name, e.g. linux-x86_64")
    parser.add_argument("--tag", required=True, help="Release tag, e.g. v0.1.0")
    parser.add_argument("--dest", default=None,
                        help="Destination directory (default: core/binaries/<target>)")
    args = parser.parse_args()

    dest = pathlib.Path(args.dest) if args.dest else (
        ROOT / "core" / "binaries" / args.target)
    dest.mkdir(parents=True, exist_ok=True)

    name = asset_name(args.target, args.tag)
    url = f"https://github.com/{REPO}/releases/download/{args.tag}/{name}"

    with tempfile.TemporaryDirectory() as tmp:
        archive = pathlib.Path(tmp) / name
        print(f"fetch-core-binaries: {url}")
        download(url, archive, args.target, args.tag)
        if not archive.is_file() or archive.stat().st_size == 0:
            print(f"fetch-core-binaries: could not download {name}", file=sys.stderr)
            return 1
        with tarfile.open(archive) as tar:
            # Refuse members that escape the destination: a release asset is
            # remote input, and tarfile would happily write outside dest.
            for member in tar.getmembers():
                resolved = (dest / member.name).resolve()
                if not str(resolved).startswith(str(dest.resolve())):
                    print(f"fetch-core-binaries: refusing unsafe path "
                          f"{member.name}", file=sys.stderr)
                    return 1
            tar.extractall(dest)

    manifest_path = dest / "manifest.json"
    if not manifest_path.is_file():
        print("fetch-core-binaries: the archive has no manifest.json",
              file=sys.stderr)
        return 1
    manifest = json.loads(manifest_path.read_text())
    library = dest / manifest["library"]
    if not library.is_file():
        print(f"fetch-core-binaries: {manifest['library']} is missing",
              file=sys.stderr)
        return 1

    actual = sha256(library)
    if actual != manifest["sha256"]:
        print(f"fetch-core-binaries: checksum mismatch for {library.name}\n"
              f"  expected {manifest['sha256']}\n  actual   {actual}",
              file=sys.stderr)
        return 1

    print(f"fetch-core-binaries: {args.target} ok "
          f"({manifest['size_bytes']} bytes, abi {manifest['abi_version']}, "
          f"sha256 {actual[:12]})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
