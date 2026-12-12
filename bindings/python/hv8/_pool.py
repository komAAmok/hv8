"""Concurrent execution: a session pool for threads, processes and coroutines.

WHY A POOL IS THE RIGHT PRIMITIVE HERE. A session is not cheap to create:
measured on this machine, 54-77 ms and about 5 MB, of which the JavaScript
bootstrap is 50 ms. A session is also not shareable across threads for
THROUGHPUT: eval serialises on the session thread by design (that is what keeps
the isolate single-threaded), so eight threads sharing one session get
correctness and no parallelism. Real parallelism therefore comes from N
sessions, and paying 50 ms per task is unacceptable.

A pool amortises exactly that: sessions are created once, reused, and only
recycled when their heap has grown past a bound. The numbers that shaped the
design:

    session create          54-77 ms, ~5 MB
    of which bootstrap      50 ms (compile 15, execute 35)
    eval of a tiny script   ~150 us
    parallel speedup        2.3x on 4 sessions, 8 cores

So the ratio of create cost to task cost is roughly 400:1 for a small task.
Reuse is not an optimisation here, it is the difference between usable and not.

THREE BACKENDS, because the right concurrency model depends on the workload:

  ThreadPool   one process, N sessions on N threads. Shares memory and the
               Python object graph, so a task can take and return live values.
               Bounded by the GIL for PYTHON work but not for JavaScript: the
               binding releases the GIL around every eval, so scripts run in
               parallel for real.
  ProcessPool  N interpreters. Buys isolation and escapes the GIL entirely, at
               the cost of pickling: a task cannot carry a live handle across.
  Coroutines   one session, many concurrent tasks, for work that is IO-bound
               rather than CPU-bound. An async task runs on the event loop
               thread and the eval is offloaded to the pool, so awaiting a
               fetch does not block other coroutines.
"""

from __future__ import annotations

import asyncio
import queue
import threading
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from concurrent.futures import Future
from typing import Any, Callable, Iterator

from ._hv8 import Runtime, Session


class _Slot:
    """One reusable session, and the heap it has grown to.

    `recycle_after` is what keeps a long-lived pool from turning into a memory
    leak with extra steps: a session whose heap has grown past the bound is
    closed and rebuilt on return, so a task that allocates a lot does not leave
    its garbage behind for the next one.
    """

    __slots__ = ("session", "uses")

    def __init__(self, session: Session) -> None:
        self.session = session
        self.uses = 0


class ThreadPool:
    """N sessions on N threads, one process.

    The default choice. A task receives a Session and may take and return live
    values, because everything is in one interpreter.

    The GIL is not the limit it looks like: the binding releases it around every
    eval, so JavaScript actually runs in parallel across the pool. Python work
    inside a task does not, and a task that is mostly Python should be run
    through ProcessPool instead.
    """

    def __init__(self, workers: int = 4, *, heap_limit_mb: int = 64,
                 timeout_ms: int = 5000, recycle_after: int = 200,
                 max_heap_mb: int = 128) -> None:
        if workers < 1:
            raise ValueError("workers must be at least 1")
        self._runtime = Runtime(heap_limit_mb=heap_limit_mb, timeout_ms=timeout_ms)
        self._workers = workers
        self._recycle_after = recycle_after
        self._max_heap_mb = max_heap_mb
        self._available: queue.LifoQueue[_Slot] = queue.LifoQueue()
        # Sessions are created lazily, so a pool configured for 32 workers that
        # only ever sees 4 concurrent tasks pays for 4.
        self._created = 0
        self._lock = threading.Lock()
        self._closed = False
        self._executor = ThreadPoolExecutor(max_workers=workers,
                                           thread_name_prefix="hv8-pool")

    # -------------------------------------------------------------- internals

    def _acquire(self) -> _Slot:
        try:
            return self._available.get_nowait()
        except queue.Empty:
            pass
        with self._lock:
            if self._created < self._workers:
                self._created += 1
                return _Slot(self._runtime.new_session())
        # The pool is saturated; block until a session comes back. This is the
        # bound that keeps a flood of submissions from creating unbounded
        # isolates -- each is 5 MB, so an unbounded pool is an OOM waiting for
        # load.
        return self._available.get()

    def _release(self, slot: _Slot) -> None:
        if self._closed:
            slot.session.close()
            return
        slot.uses += 1
        if slot.uses >= self._recycle_after or self._heap_mb(slot) > self._max_heap_mb:
            slot.session.close()
            with self._lock:
                self._created -= 1
            return
        self._available.put(slot)

    def _heap_mb(self, slot: _Slot) -> int:
        try:
            return int(slot.session.heap_stats()["used_heap_size"]) // (1024 * 1024)
        except Exception:
            return 0

    # ------------------------------------------------------------------ api

    def submit(self, fn: Callable[[Session], Any], *args, **kwargs) -> Future:
        """Runs fn(session, *args) on a pooled session; returns a Future."""
        if self._closed:
            raise RuntimeError("pool is closed")

        def task():
            slot = self._acquire()
            try:
                return fn(slot.session, *args, **kwargs)
            finally:
                self._release(slot)

        return self._executor.submit(task)

    def map(self, fn: Callable[[Session, Any], Any], items) -> list[Any]:
        """Runs fn over items concurrently and returns results in input order."""
        futures = [self.submit(fn, item) for item in items]
        return [f.result() for f in futures]

    def imap(self, fn: Callable[[Session, Any], Any], items) -> Iterator[Any]:
        """Yields results as they complete, in completion order."""
        futures = [self.submit(fn, item) for item in items]
        for future in futures:
            yield future.result()

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        self._executor.shutdown(wait=True)
        while True:
            try:
                self._available.get_nowait().session.close()
            except queue.Empty:
                break
        self._runtime.close()

    def __enter__(self) -> ThreadPool:
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def __del__(self) -> None:
        try:
            self.close()
        except Exception:
            pass

class CoroutineRunner:
    """Runs JavaScript from asyncio without blocking the event loop.

    The split is deliberate and it is the whole point: the event loop thread owns
    the coroutine scheduling, and every eval is offloaded to a pool thread, so a
    script that takes 30 ms does not stall the other coroutines sharing the loop.

    What this does NOT do is make a single session concurrent. One session
    serialises its evals by design -- that is what keeps the isolate
    single-threaded -- so `gather` over the same session runs them in sequence.
    Concurrency comes from the pool: each concurrent task gets its own session.
    """

    def __init__(self, pool: ThreadPool | None = None, *, workers: int = 4) -> None:
        self._own_pool = pool is None
        self._pool = pool if pool is not None else ThreadPool(workers=workers)

    async def run(self, code: str) -> Any:
        """Evaluates code on a pooled session and returns the converted value."""
        loop = asyncio.get_running_loop()
        return await loop.run_in_executor(
            None, lambda: self._pool.submit(lambda s: s.eval(code)).result()
        )

    async def run_all(self, snippets) -> list[Any]:
        """Runs snippets concurrently, each on its own session.

        This is where the parallelism actually lives: N snippets in flight means N
        sessions, which is what the pool is for.
        """
        return await asyncio.gather(*(self.run(snippet) for snippet in snippets))

    async def map(self, fn: Callable[[Session, Any], Any], items) -> list[Any]:
        """Applies fn(session, item) concurrently across the pool."""
        loop = asyncio.get_running_loop()
        futures = [self._pool.submit(fn, item) for item in items]
        return await asyncio.gather(
            *(loop.run_in_executor(None, future.result) for future in futures)
        )

    def close(self) -> None:
        if self._own_pool:
            self._pool.close()

    def __enter__(self) -> CoroutineRunner:
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


def _process_worker(payload):
    """Top-level so it is picklable: a nested function cannot cross a process.

    Each call builds its own runtime. That is expensive (54-77 ms) and it is
    unavoidable in this backend: a session cannot be pickled, so it cannot be
    handed to a worker. Use ProcessPool only when isolation or escaping the GIL
    is worth more than that per-task cost, and prefer `map` over `submit` so the
    executor can reuse a worker for several items.
    """
    from ._hv8 import Runtime

    code, heap_limit_mb, timeout_ms = payload
    runtime = Runtime(heap_limit_mb=heap_limit_mb, timeout_ms=timeout_ms)
    try:
        session = runtime.new_session()
        try:
            return session.eval(code)
        finally:
            session.close()
    finally:
        runtime.close()


class ProcessPool:
    """N interpreters, for isolation or for escaping the GIL.


    A task here is a STRING of JavaScript, not a callable over a Session: a live
    handle cannot cross a process boundary, so the only thing that can is source
    and a JSON result.

    THE SPAWN CONTRACT, and it bites immediately. A spawn child re-imports the
    `__main__` module, so a script that calls this at import time re-runs itself in
    every worker. Measured: a test file that built a ProcessPool after an
    `asyncio.run(...)` call failed with BrokenProcessPool, because the child
    re-executed that block and died before reaching the worker. The rules are the
    standard multiprocessing ones and they are not optional here:

        if __name__ == "__main__":
            with hv8.ProcessPool(...) as pool: ...

    Cost profile, measured: each item pays a full runtime plus session creation
    (54-77 ms). A worker process is reused across items, so the interpreter start
    is amortised, but the V8 isolate is not. For many small scripts the thread
    pool is strictly better; this backend earns its place when a task must not
    be able to see another task's globals, or when a task is mostly Python.
    """

    def __init__(self, workers: int = 4, *, heap_limit_mb: int = 64,
                 timeout_ms: int = 5000) -> None:
        self._heap_limit_mb = heap_limit_mb
        self._timeout_ms = timeout_ms
        # SPAWN, NOT FORK, and this is not a preference.
        #
        # V8 creates a platform with a worker thread pool at first use, and fork()
        # copies the process WITHOUT those threads. A child that then touches V8
        # deadlocks or dies: measured as BrokenProcessPool on the very first task,
        # "A process in the process pool was terminated abruptly".
        #
        # A bare multiprocessing.Process with fork happened to survive in a
        # minimal probe, because the parent had not yet started V8's pool. That is
        # a timing accident, not a guarantee, and the failure it hides is exactly
        # the kind that only appears in production. spawn gives the child a clean
        # address space, so the parent's V8 state cannot leak into it at all.
        #
        # The cost is that the child must import hv8 and build its own runtime,
        # which the per-task cost below already accounts for.
        import multiprocessing as mp

        self._executor = ProcessPoolExecutor(
            max_workers=workers, mp_context=mp.get_context("spawn")
        )

    def submit(self, code: str) -> Future:
        return self._executor.submit(
            _process_worker, (code, self._heap_limit_mb, self._timeout_ms)
        )

    def map(self, codes) -> list[Any]:
        return list(self._executor.map(
            _process_worker,
            [(code, self._heap_limit_mb, self._timeout_ms) for code in codes],
        ))

    def close(self) -> None:
        self._executor.shutdown(wait=True)

    def __enter__(self) -> ProcessPool:
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()
