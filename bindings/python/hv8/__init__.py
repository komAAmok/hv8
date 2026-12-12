"""hv8 - a minimal V8 embedder for browser-environment emulation.

The C++ core owns V8 and the host environment; this package only re-exports it
and adds the pieces that are naturally Python-side. See docs/PLAN.md for the
architecture and docs/HOST.md for what lives in C++ versus JavaScript.
"""

from ._hv8 import ABI_VERSION, VERSION, Runtime, Session, Value, v8_version
from ._pool import CoroutineRunner, ProcessPool, ThreadPool
from ._proxy import (
    JSArray,
    JSFunction,
    JSObject,
    JSPromise,
    JSUndefined,
    JSUndefinedType,
    MiniRacer,
    StrictMiniRacer,
    mini_racer,
)

__all__ = [
    "ABI_VERSION",
    "CoroutineRunner",
    "ProcessPool",
    "ThreadPool",
    "JSArray",
    "JSFunction",
    "JSObject",
    "JSPromise",
    "JSUndefined",
    "JSUndefinedType",
    "MiniRacer",
    "Runtime",
    "Session",
    "StrictMiniRacer",
    "VERSION",
    "Value",
    "mini_racer",
    "runtime",
    "v8_version",
]

__version__ = VERSION


def runtime(**kwargs):
    """Returns a Runtime, or reuses one when called with no arguments.

    Most callers want a single long-lived runtime: V8's platform is a
    process-wide singleton, so extra runtimes only add bookkeeping.
    """
    global _shared
    if kwargs:
        return Runtime(**kwargs)
    if _shared is None or _shared.closed:
        _shared = Runtime()
    return _shared


_shared = None
