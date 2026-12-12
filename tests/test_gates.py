"""The G2-G4 gates from AGENTS.md, as executable tests.

These are the checks that catch problems a functional test cannot: a library
that behaves correctly while leaking, or that dies instead of terminating a
runaway script.
"""

import gc
import os
import threading

import pytest


def _rss_kb():
    """Resident set size in KiB, read from /proc so no dependency is needed."""
    with open("/proc/self/status") as fh:
        for line in fh:
            if line.startswith("VmRSS:"):
                return int(line.split()[1])
    raise RuntimeError("VmRSS not found")


@pytest.mark.gate
class TestG2Concurrency:
    """G2: many workers running many tasks, without leaks or crashes."""

    def test_many_sessions_in_sequence(self, runtime):
        for i in range(100):
            s = runtime.new_session()
            assert s.eval("1+1") == 2
            s.close()

    def test_parallel_python_threads(self, runtime):
        """The GIL is released around eval, so several Python threads may drive
        V8 at once. Each session is bound to its own thread; this checks that
        the binding does not serialise incorrectly or corrupt state.
        """
        errors = []

        def work(n):
            try:
                s = runtime.new_session()
                try:
                    for _ in range(20):
                        assert s.eval(f"{n} * 2") == n * 2
                finally:
                    s.close()
            except Exception as exc:  # noqa: BLE001 - reported below
                errors.append(exc)

        threads = [threading.Thread(target=work, args=(i,)) for i in range(8)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        assert errors == []


@pytest.mark.gate
class TestG3Memory:
    """G3: repeated session creation must reach a plateau, not grow."""

    def test_rss_plateaus(self, runtime):
        for _ in range(20):
            s = runtime.new_session()
            s.eval("1+1")
            s.close()
        gc.collect()
        baseline = _rss_kb()

        for _ in range(200):
            s = runtime.new_session()
            s.eval("1+1")
            s.close()
        gc.collect()
        after = _rss_kb()

        growth = after - baseline
        # 200 sessions must not cost anything like 200 isolates worth of
        # memory; a small amount of allocator slack is expected.
        assert growth < 20_000, f"RSS grew by {growth} KiB over 200 sessions"


@pytest.mark.gate
class TestG4Stability:
    """G4: each hostile workload is terminated and the process survives."""

    def test_infinite_loop(self, runtime):
        s = runtime.new_session()
        try:
            with pytest.raises(TimeoutError):
                s.eval("while(true){}")
            # A timeout must not leak into the next call. The watchdog used to
            # report the previous call's verdict forever because the flag was
            # cleared in Stop() instead of in Arm().
            assert s.eval("1+1") == 2
        finally:
            s.close()

    def test_deep_recursion_raises_range_error(self, runtime):
        s = runtime.new_session()
        try:
            with pytest.raises(Exception):
                s.eval("(function f(n){ return f(n+1) })(0)")
        finally:
            s.close()

    def test_single_huge_allocation_is_catchable(self, runtime):
        """A single oversized ArrayBuffer is rejected by V8 as a JS exception,
        so it must surface as an error rather than killing the host."""
        s = runtime.new_session()
        try:
            with pytest.raises(Exception):
                s.eval("new ArrayBuffer(1e10)")
        finally:
            s.close()

    def test_heap_spray_is_reported_as_memory_not_timeout(self, runtime):
        """A heap exhaustion is not a timeout, and saying it is makes the
        failure unrecoverable in the caller's mind.

        The flag that distinguishes them is set by NearHeapLimitCallback and
        read by the eval path. Before it existed the eval reported TimeoutError
        AND left a pending termination on the isolate, so the next eval failed
        too -- measured as a plain "3+3" returning TimeoutError after a storm.
        """
        s = runtime.new_session()
        try:
            with pytest.raises(MemoryError):
                s.eval("var a=[]; for(var i=0;i<1e7;i++) a.push({x:i})")
            # The isolate must be usable again: the termination was cancelled.
            assert s.eval("3+3") == 6
        finally:
            s.close()

    def test_host_still_works_after_each(self, runtime):
        for _ in range(3):
            s = runtime.new_session()
            try:
                with pytest.raises(TimeoutError):
                    s.eval("while(true){}")
            finally:
                s.close()
        check = runtime.new_session()
        try:
            assert check.eval("'alive'") == "alive"
        finally:
            check.close()
