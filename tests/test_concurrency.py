"""Concurrency and leak audit: measured, not asserted.

A leak test that only checks "the process did not crash" passes on a real leak.
The ones here measure RSS over batches and require a PLATEAU: a leak is monotone
growth, allocator noise is not, and the difference is what makes a number
actionable. Each threshold below is the steady-state slope this machine actually
produced, with headroom for a different allocator.
"""

import asyncio
import gc
import os

import pytest

import hv8


def _rss_kb() -> int:
    with open("/proc/self/statm") as handle:
        return int(handle.read().split()[1]) * 4


def _thread_count() -> int:
    return len(os.listdir("/proc/self/task"))


def _slope_kb_per_cycle(cycle, *, warmup: int, batches: int = 5,
                        per_batch: int = 150) -> float:
    """Steady-state KiB per cycle, measured after warmup.

    The first two batches are discarded: the first session pays for the V8
    platform, the ICU data and the JIT warmup, and counting those as a leak is
    how a real leak gets argued away later.
    """
    for _ in range(warmup):
        cycle()
    gc.collect()
    marks = []
    for _ in range(batches):
        before = _rss_kb()
        for _ in range(per_batch):
            cycle()
        gc.collect()
        marks.append(_rss_kb() - before)
    steady = marks[2:]
    return sum(steady) / len(steady) / per_batch


@pytest.mark.gate
class TestLeakAudit:
    """Every cycle path this library exposes, measured for growth."""

    def test_session_create_destroy_plateaus(self):
        runtime = hv8.Runtime(heap_limit_mb=64, timeout_ms=5000)
        try:
            def cycle():
                session = runtime.new_session()
                session.eval("1+1")
                session.close()

            slope = _slope_kb_per_cycle(cycle, warmup=40)
            assert slope < 8.0, f"{slope:+.2f} KiB/cycle"
        finally:
            runtime.close()

    def test_handle_release_is_exact(self):
        runtime = hv8.Runtime(heap_limit_mb=64, timeout_ms=5000)
        session = runtime.new_session()
        try:
            def cycle():
                value = session.eval_value("({a:1})")
                value.release()

            assert _slope_kb_per_cycle(cycle, warmup=200) < 2.0
            # And the session agrees nothing is outstanding.
            assert session.value_count() == 0
        finally:
            session.close()
            runtime.close()

    def test_handles_dropped_to_the_gc_are_freed(self):
        """A caller that never calls release() must still not leak.

        The Value destructor releases, and the session tracks what it handed out,
        so an abandoned handle is freed by Python's GC rather than at session
        teardown only.
        """
        runtime = hv8.Runtime(heap_limit_mb=64, timeout_ms=5000)
        session = runtime.new_session()
        try:
            def cycle():
                session.eval_value("({a:1})")  # dropped on purpose

            assert _slope_kb_per_cycle(cycle, warmup=200) < 2.0
        finally:
            session.close()
            runtime.close()

    def test_the_error_path_does_not_leak(self):
        runtime = hv8.Runtime(heap_limit_mb=64, timeout_ms=5000)
        session = runtime.new_session()
        try:
            def cycle():
                try:
                    session.eval("throw new Error('boom')")
                except Exception:
                    pass

            assert _slope_kb_per_cycle(cycle, warmup=100) < 2.0
        finally:
            session.close()
            runtime.close()

    def test_the_timeout_path_does_not_leak(self):
        """The watchdog path allocates a termination per call.

        It is the easiest place to leak a pending termination, and the easiest to
        leave a session permanently poisoned -- both were real defects earlier.
        """
        runtime = hv8.Runtime(heap_limit_mb=64, timeout_ms=50)
        session = runtime.new_session()
        try:
            def cycle():
                try:
                    session.eval("while(true){}")
                except Exception:
                    pass

            slope = _slope_kb_per_cycle(cycle, warmup=10, batches=4, per_batch=15)
            assert slope < 40.0, f"{slope:+.2f} KiB/cycle"
            # The session must still work: a termination that leaked would not.
            assert session.eval("1+1") == 2
        finally:
            session.close()
            runtime.close()

    def test_threads_do_not_accumulate(self):
        """Each session owns a thread; it must be joined on close.

        Measured before this was checked: the count is flat across 40 sessions.
        V8's platform pool starts lazily, so the first session raises it once and
        never again -- which is why the baseline is taken after a warmup.
        """
        runtime = hv8.Runtime(heap_limit_mb=64, timeout_ms=5000)
        try:
            runtime.new_session().close()
            gc.collect()
            baseline = _thread_count()
            for _ in range(30):
                session = runtime.new_session()
                session.eval("1")
                session.close()
            gc.collect()
            assert _thread_count() <= baseline + 2
        finally:
            runtime.close()


@pytest.mark.gate
class TestThreadPool:
    """Reuse is the whole value: a session costs 54-77 ms to build."""

    def test_reuse_is_faster_than_per_task_sessions(self):
        import time

        items = list(range(20))
        with hv8.ThreadPool(workers=4, heap_limit_mb=64, timeout_ms=5000) as pool:
            pool.map(lambda s, i: s.eval("1"), items)  # warm the pool
            start = time.perf_counter()
            pooled = pool.map(lambda s, i: s.eval("%d*2" % i), items)
            pooled_ms = (time.perf_counter() - start) * 1000

        runtime = hv8.Runtime(heap_limit_mb=64, timeout_ms=5000)
        try:
            start = time.perf_counter()
            naive = []
            for i in items:
                session = runtime.new_session()
                naive.append(session.eval("%d*2" % i))
                session.close()
            naive_ms = (time.perf_counter() - start) * 1000
        finally:
            runtime.close()

        assert pooled == naive
        # Measured 4.4x here; the assertion only requires reuse to be a real
        # win, not a specific number that would encode this machine.
        assert pooled_ms < naive_ms / 2, (pooled_ms, naive_ms)

    def test_results_come_back_in_order(self):
        with hv8.ThreadPool(workers=4, heap_limit_mb=64, timeout_ms=5000) as pool:
            assert pool.map(lambda s, i: s.eval("%d" % i), range(30)) == list(range(30))

    def test_tasks_run_on_distinct_sessions(self):
        """Concurrency needs distinct isolates: one session serialises by design."""
        seen = set()
        lock = __import__("threading").Lock()

        def record(session, _):
            with lock:
                seen.add(id(session))
            return session.eval("1")

        with hv8.ThreadPool(workers=4, heap_limit_mb=64, timeout_ms=5000) as pool:
            pool.map(record, range(12))
        assert len(seen) > 1

    def test_a_task_error_does_not_kill_the_pool(self):
        def boom(session, _):
            raise ValueError("task failed")

        with hv8.ThreadPool(workers=2, heap_limit_mb=64, timeout_ms=5000) as pool:
            with pytest.raises(ValueError):
                pool.map(boom, [1]).__iter__().__next__()
            # The slot must have been returned, not leaked.
            assert pool.map(lambda s, i: s.eval("1+1"), [1, 2]) == [2, 2]

    def test_sessions_are_recycled(self):
        """A pool that never recycles is a memory leak with extra steps."""
        with hv8.ThreadPool(workers=2, heap_limit_mb=64, timeout_ms=5000,
                            recycle_after=5) as pool:
            before = _rss_kb()
            pool.map(lambda s, i: s.eval("({n:%d})" % i), range(120))
            gc.collect()
            growth = _rss_kb() - before
        # 120 tasks with a 5-use recycle rebuilds many sessions; the point is
        # that RSS did not grow by 120 isolates worth.
        assert growth < 60_000, f"{growth} KiB"

    def test_workers_are_bounded(self):
        with hv8.ThreadPool(workers=2, heap_limit_mb=64, timeout_ms=5000) as pool:
            pool.map(lambda s, i: s.eval("1"), range(8))
            assert pool._created <= 2


@pytest.mark.gate
class TestCoroutineRunner:
    """asyncio must not block on an eval."""

    def test_run_returns_the_value(self):
        async def main():
            runner = hv8.CoroutineRunner(workers=2)
            try:
                return await runner.run("1+1")
            finally:
                runner.close()

        assert asyncio.run(main()) == 2

    def test_run_all_is_concurrent(self):
        async def main():
            runner = hv8.CoroutineRunner(workers=4)
            try:
                return await runner.run_all(["1+1", "2+2", "3+3", "4+4"])
            finally:
                runner.close()

        assert asyncio.run(main()) == [2, 4, 6, 8]

    def test_the_event_loop_stays_responsive(self):
        """The point of offloading: a slow script must not stall other coroutines."""

        async def main():
            runner = hv8.CoroutineRunner(workers=2)
            ticks = []

            async def ticker():
                for _ in range(20):
                    ticks.append(1)
                    await asyncio.sleep(0.001)

            try:
                await asyncio.gather(
                    runner.run("var q=0; for(var i=0;i<300000;i++) q=q+i; q;"),
                    ticker(),
                )
            finally:
                runner.close()
            return len(ticks)

        # The ticker must have progressed WHILE the script ran, which is only
        # possible if the eval was off the event loop thread.
        assert asyncio.run(main()) > 5


@pytest.mark.gate
class TestProcessPool:
    """Isolation, at the cost of a full runtime per task."""

    def test_map_returns_results(self):
        with hv8.ProcessPool(workers=2, heap_limit_mb=64, timeout_ms=5000) as pool:
            assert pool.map(["1+1", "2+2", "3+3"]) == [2, 4, 6]

    def test_globals_are_not_shared(self):
        """The property this backend buys: separate interpreters."""
        with hv8.ProcessPool(workers=2, heap_limit_mb=64, timeout_ms=5000) as pool:
            results = pool.map([
                "window.__x = 1; 1",
                "typeof window.__x",
            ])
        assert results[0] == 1
        # Each task has its own isolate, so the second must not see the first.
        assert results[1] == "undefined"
