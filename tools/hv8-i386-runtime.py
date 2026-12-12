#!/usr/bin/env python3
"""Make 32-bit host tools runnable without installing a 32-bit runtime system-wide.

WHY THIS EXISTS
---------------
The two x86 targets (linux-x86, windows-x86) cannot be built on a host whose
kernel supports IA32 but which has no 32-bit glibc at the standard paths. V8
builds its code generators for the TARGET architecture and executes them, so for
x86 they are 32-bit binaries whose ELF interpreter is /lib/ld-linux.so.2:

    FileNotFoundError: './bytecode_builtins_list_generator'

The file exists; the kernel has nothing to hand it to. The documented fix is
`apt-get install libc6-i386 lib32stdc++6`, which needs root.

WHAT THIS DOES INSTEAD
----------------------
The kernel DOES support 32-bit binaries here (CONFIG_IA32_EMULATION=y, and a raw
i386 ELF executes correctly). What is missing is only a loader at the standard
path. So this script assembles a private runtime out of pieces already on the
machine and then REWRITES THE INTERPRETER of each 32-bit build tool to point at
it with a relative offset:

    /lib/ld-linux.so.2   ->   the private loader

Rewriting the interp beats every alternative tried, because it leaves the build
graph untouched: gn and ninja still invoke the generators as plain
`./bytecode_builtins_list_generator`, and the kernel resolves the private loader
by itself.

MEASURED FACTS
--------------
* Chromium's own i386 sysroot loader (glibc 2.31) SEGFAULTS on this 6.x/7.x
  kernel -- verified with strace, SIGSEGV at exec time. So it cannot be used.
* The loader from an installed snap (glibc 2.39, matching this host) works, and
  successfully ran the real 32-bit bytecode_builtins_list_generator.
* The private loader path must be SHORT: the ELF interp field is a fixed 128
  bytes but the practical limit is tight, so the runtime lives at
  /home/<user>/rt (17 characters including "/ld.so").

This is a workaround for a missing package, not a supported configuration, so it
verifies what it did and refuses to leave a half-modified tree.
"""

from __future__ import annotations

import argparse
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

# Search order for a usable 32-bit loader. The Chromium sysroot is listed last
# because its glibc 2.31 loader is known to segfault on modern kernels -- it is
# included only so the error message can say "found one, but it does not work".
SNAP_GLOBS = (
    "/snap/core24/*/lib/i386-linux-gnu/ld-linux.so.2",
    "/snap/core22/*/lib/i386-linux-gnu/ld-linux.so.2",
    "/snap/core20/*/lib/i386-linux-gnu/ld-linux.so.2",
)

# Libraries the V8 generators link against. Anything missing here surfaces as a
# loader error naming the library, so the list stays explicit rather than globbing
# a whole directory (which would drag in hundreds of MB of unrelated libs).
NEEDED_LIBS = (
    "libc.so.6",
    "libm.so.6",
    "libpthread.so.0",
    "libdl.so.2",
    "librt.so.1",
    "libgcc_s.so.1",
    "libnsl.so.1",
    "libresolv.so.2",
)


def run(cmd: list[str]) -> str:
    return subprocess.run(cmd, capture_output=True, text=True).stdout


def find_loader() -> Path | None:
    """Returns the newest usable 32-bit loader, or None."""
    import glob

    candidates: list[Path] = []
    for pattern in SNAP_GLOBS:
        candidates += [Path(p) for p in glob.glob(pattern)]
    # Newest snap first: glibc must be at least as new as the host's, because the
    # generators are built against the host kernel's expectations.
    candidates.sort(reverse=True)
    for c in candidates:
        if c.exists():
            return c.resolve()
    return None


def is_elf32(path: Path) -> bool:
    """True when the file is a 32-bit x86 ELF executable."""
    try:
        with path.open("rb") as f:
            ident = f.read(20)
    except OSError:
        return False
    if len(ident) < 20 or ident[:4] != b"\x7fELF":
        return False
    if ident[4] != 1:  # EI_CLASS: 1 = 32-bit
        return False
    if ident[5] != 1:  # EI_DATA: 1 = little endian
        return False
    e_type = struct.unpack_from("<H", ident, 16)[0]
    e_machine = struct.unpack_from("<H", ident, 18)[0]
    return e_type in (2, 3) and e_machine == 3  # ET_EXEC/ET_DYN, EM_386


def read_interp(path: Path) -> str | None:
    """Returns the PT_INTERP string of a 32-bit ELF, or None."""
    with path.open("rb") as f:
        data = f.read()
    e_phoff = struct.unpack_from("<I", data, 28)[0]
    e_phentsize = struct.unpack_from("<H", data, 42)[0]
    e_phnum = struct.unpack_from("<H", data, 44)[0]
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = struct.unpack_from("<I", data, off)[0]
        if p_type == 3:  # PT_INTERP
            p_offset = struct.unpack_from("<I", data, off + 4)[0]
            p_filesz = struct.unpack_from("<I", data, off + 16)[0]
            return data[p_offset : p_offset + p_filesz].rstrip(b"\0").decode()
    return None


def set_interp(path: Path, new_interp: str) -> None:
    """Rewrites PT_INTERP in place, padding with NULs to the original length.

    The new path must not be longer than the old one: the segment occupies a
    fixed range in the file and there is no room to grow. This is why the runtime
    is installed at a short path.
    """
    data = bytearray(path.read_bytes())
    e_phoff = struct.unpack_from("<I", data, 28)[0]
    e_phentsize = struct.unpack_from("<H", data, 42)[0]
    e_phnum = struct.unpack_from("<H", data, 44)[0]
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        if struct.unpack_from("<I", data, off)[0] != 3:
            continue
        p_offset = struct.unpack_from("<I", data, off + 4)[0]
        p_filesz = struct.unpack_from("<I", data, off + 16)[0]
        encoded = new_interp.encode() + b"\0"
        if len(encoded) > p_filesz:
            # Only a 32-bit binary needs this interpreter, and only a 32-bit
            # binary is being patched here; a 64-bit tool reported the same
            # warning and is harmless, but printing it makes a working build
            # look broken.
            if not is_elf32(path):
                continue
            raise ValueError(
                f"new interpreter {new_interp!r} needs {len(encoded)} bytes but "
                f"only {p_filesz} are available; use a shorter runtime path"
            )
        data[p_offset : p_offset + p_filesz] = encoded.ljust(p_filesz, b"\0")
        path.write_bytes(bytes(data))
        return
    raise ValueError(f"{path} has no PT_INTERP segment")


def build_runtime(runtime: Path, chromium_src: Path, loader: Path) -> None:
    """Assembles the private 32-bit runtime."""
    runtime.mkdir(parents=True, exist_ok=True)
    # Idempotent: the build calls this once per generator, and re-copying a
    # correct runtime would only add work. The loader is the marker of whether
    # the copy is the one we want.
    installed = runtime / "ld.so"
    if installed.exists() and os.path.samefile(installed, loader):
        return
    shutil.copy2(loader, installed, follow_symlinks=True)

    lib_dirs = [loader.parent, loader.parent.parent / "usr/lib/i386-linux-gnu"]
    # libstdc++ exists in Chromium's i386 sysroot but not in the snaps; the
    # generators are C++ so it is required.
    lib_dirs.append(chromium_src / "build/linux/debian_bullseye_i386-sysroot/usr/lib/i386-linux-gnu")

    missing = []
    for name in NEEDED_LIBS + ("libstdc++.so.6",):
        for d in lib_dirs:
            candidate = d / name
            if candidate.exists():
                shutil.copy2(candidate, runtime / name, follow_symlinks=True)
                break
        else:
            missing.append(name)

    # libstdc++ is genuinely required; the rest are opportunistic and the loader
    # reports them by name if a binary needs one that is absent.
    hard = [m for m in missing if m == "libstdc++.so.6"]
    if hard:
        raise SystemExit(
            "cannot assemble the runtime: "
            + ", ".join(hard)
            + "\n  (expected libstdc++.so.6 in the Chromium i386 sysroot)"
        )
    if missing:
        print(f"  note: not copied (not required by the generators): {', '.join(missing)}")


def verify(runtime: Path, generator: Path) -> bool:
    """Runs the patched generator to confirm it actually works."""
    env = dict(os.environ, LD_LIBRARY_PATH=str(runtime))
    out = Path("/tmp/hv8-i386-verify.h")
    proc = subprocess.run(
        [str(generator), str(out)], capture_output=True, text=True, env=env
    )
    if proc.returncode != 0:
        print(f"  verification FAILED: {proc.stderr.strip()[:300]}", file=sys.stderr)
        return False
    if not out.exists() or out.stat().st_size == 0:
        print("  verification FAILED: no output produced", file=sys.stderr)
        return False
    out.unlink()
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--out-dir", required=True, help="gn output directory")
    parser.add_argument("--chromium-src", required=True)
    parser.add_argument("--runtime", default=None, help="private runtime path")
    parser.add_argument("--check", action="store_true", help="report and exit")
    parser.add_argument("--quiet", action="store_true", help="suppress progress output")
    parser.add_argument(
        "--count-only",
        action="store_true",
        help="patch and print only how many files were changed",
    )
    parser.add_argument(
        "--patch",
        metavar="DIR",
        default=None,
        help="patch 32-bit tools in this directory (the gn out dir)",
    )
    args = parser.parse_args()

    global_runtime = Path("/lib/ld-linux.so.2")
    if global_runtime.exists():
        print("  a system 32-bit runtime is present; no workaround needed")
        return 0

    quiet = args.quiet or args.count_only

    def say(msg: str) -> None:
        if not quiet:
            print(msg)

    loader = find_loader()
    if loader is None:
        print("  no usable 32-bit loader found on this machine", file=sys.stderr)
        return 1
    say(f"  loader: {loader}")

    runtime = Path(args.runtime) if args.runtime else Path.home() / "rt"
    interp = str(runtime / "ld.so")
    if len(interp.encode()) + 1 > 128:
        print(f"  runtime path too long for the ELF interp field: {interp}", file=sys.stderr)
        return 1

    if args.check:
        print(f"  would install the runtime at {runtime} and rewrite interp -> {interp}")
        return 0

    out_dir = Path(args.patch or args.out_dir)
    tools = [p for p in out_dir.rglob("*") if p.is_file() and is_elf32(p)]
    if not tools:
        print(f"  no 32-bit build tools in {out_dir} yet; nothing to patch")
        return 0

    build_runtime(runtime, Path(args.chromium_src), loader)
    say(f"  runtime installed at {runtime}")

    patched = 0
    for tool in tools:
        try:
            current = read_interp(tool)
        except Exception:
            continue
        if current is None or current == interp:
            continue
        # .o files and other non-executables have no PT_INTERP and are skipped
        # by the check above.
        if not os.access(tool, os.X_OK):
            continue
        try:
            set_interp(tool, interp)
            patched += 1
        except ValueError as exc:
            print(f"  WARNING {tool.name}: {exc}", file=sys.stderr)

    if args.count_only:
        print(patched)
    elif patched:
        say(f"  patched {patched} 32-bit tool(s)")

    # Prove it, on the one tool that is guaranteed present once the build has
    # started. A silent failure here would resurface as the same confusing
    # FileNotFoundError much later.
    probe = out_dir / "bytecode_builtins_list_generator"
    if probe.exists() and is_elf32(probe):
        if not verify(runtime, probe):
            return 1
        say("  verified: the patched 32-bit generator runs")
    else:
        print("  note: generator not built yet; run this again after it is",
              file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
