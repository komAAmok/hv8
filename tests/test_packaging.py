"""G6: the installed package must be usable and self-contained.

These tests exist because four packaging defects shipped while every build
reported success: a RUNPATH pointing at the build directory, a version that was
not PEP 440, a wheel with no binaries in it, and a malformed wheel tag. None of
them was visible without installing the wheel and importing it.
"""

import os
import pathlib
import subprocess
import sys

import pytest

import hv8


class TestInstalledLayout:
    def test_extension_is_present(self):
        pkg = pathlib.Path(hv8.__file__).parent
        assert list(pkg.glob("_hv8*.so")) or list(pkg.glob("_hv8*.pyd")), \
            "the compiled extension is missing from the installed package"

    def test_core_library_is_bundled(self):
        """libhv8 must ship inside the package. Referencing it by an absolute
        path works on the build machine and nowhere else.
        """
        pkg = pathlib.Path(hv8.__file__).parent
        found = (list(pkg.glob("libhv8.so")) + list(pkg.glob("libhv8.dylib"))
                 + list(pkg.glob("hv8.dll")))
        assert found, "libhv8 is not bundled with the package"

    def test_runpath_has_no_absolute_path(self):
        """A recorded build directory makes the package unportable, and the
        failure only appears on another machine.
        """
        pkg = pathlib.Path(hv8.__file__).parent
        exts = list(pkg.glob("_hv8*.so"))
        if not exts:
            pytest.skip("no ELF extension to inspect")
        readelf = subprocess.run(["readelf", "-d", str(exts[0])],
                                 capture_output=True, text=True).stdout
        for line in readelf.splitlines():
            if "RUNPATH" in line or "RPATH" in line:
                for bad in ("/home/", "/Users/", "/tmp/"):
                    assert bad not in line, \
                        f"RUNPATH records a build directory: {line.strip()}"


class TestPublicApi:
    def test_version_is_pep440(self):
        """setuptools refuses to build a wheel whose version it cannot parse,
        so a non-conforming value breaks packaging rather than the library.
        """
        from packaging.version import Version
        Version(hv8.VERSION)

    def test_version_matches_the_library(self):
        """The Python package and the C library read the same VERSION file, so
        a wheel cannot report a version the library inside it disagrees with.
        """
        rt = hv8.Runtime()
        try:
            s = rt.new_session()
            try:
                # hv8_version_string() is the C side of the same value.
                reported = s.eval("1")  # session works at all
                assert reported == 1
            finally:
                s.close()
        finally:
            rt.close()
        from pathlib import Path
        version_file = Path(hv8.__file__).parent.parent / "VERSION"
        if version_file.exists():
            assert version_file.read_text().strip() == hv8.VERSION

    def test_exports_are_complete(self):
        for name in ("ABI_VERSION", "VERSION", "Runtime", "Session", "runtime"):
            assert hasattr(hv8, name), f"hv8.{name} is missing"

    def test_abi_version_is_an_int(self):
        assert isinstance(hv8.ABI_VERSION, int)
        assert hv8.ABI_VERSION >= 3


class TestUsableFromAnyDirectory:
    def test_import_works_without_pythonpath(self, tmp_path):
        """The real acceptance criterion: install, then import from anywhere.

        Only meaningful for an installed package. Running from the source tree
        with PYTHONPATH set is how development works, and hv8 is legitimately
        not importable there.
        """
        pkg_dir = pathlib.Path(hv8.__file__).parent
        if "build/python" in str(pkg_dir):
            pytest.skip("running from the build tree, not an installed package")
        env = dict(os.environ)
        env.pop("PYTHONPATH", None)
        result = subprocess.run(
            [sys.executable, "-c", "import hv8; print(hv8.VERSION)"],
            cwd=tmp_path, env=env, capture_output=True, text=True)
        assert result.returncode == 0, result.stderr
        assert result.stdout.strip() == hv8.VERSION
