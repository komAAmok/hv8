"""Shared fixtures for the hv8 test suite.

Every test asserts observable behaviour, not that a call succeeded. The
distinction matters: a check like "typeof document.all == 'undefined'" can pass
while the object is entirely wrong, so the tests compare against values measured
from a real Chrome (see docs/HOST.md for how those were obtained).
"""

import pytest

import hv8


@pytest.fixture(scope="session")
def runtime():
    """One runtime for the whole session.

    V8's platform is a process-wide singleton, so creating a runtime per test
    would only add bookkeeping without isolating anything.
    """
    rt = hv8.Runtime(heap_limit_mb=128, timeout_ms=2000)
    yield rt
    rt.close()


@pytest.fixture
def session(runtime):
    """A window-scope session with state that persists across evals."""
    s = runtime.new_session()
    yield s
    s.close()


@pytest.fixture
def worker(runtime):
    """A worker-scope session: no window, no document, no localStorage."""
    w = runtime.new_session(worker=True)
    yield w
    w.close()
