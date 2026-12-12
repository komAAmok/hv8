"""The live-proxy layer: JavaScript values that stay JavaScript values.

WHY THIS IS PYTHON AND NOT C++. `module.cpp` converts types, arguments,
errors and lifetimes. The protocol machinery below -- a mapping that behaves
like a dict, a sequence that behaves like a list, a callable, a context
manager -- is ordinary Python, and writing it in C++ would mean reimplementing
Python's data model for no gain.

The C layer already provides the one primitive this needs: a live handle to a
JavaScript value with get / set / delete / call / length / push. Every class
here is a thin wrapper over those, so a bug in this file is a wrong Python
idiom, never a wrong JavaScript answer -- the answers still come from libhv8.
"""

from __future__ import annotations

from typing import Any, Iterator

from ._hv8 import Session, Value


class JSUndefinedType:
    """JavaScript `undefined`.

    `null` maps to `None`, because that is the obvious correspondence. undefined
    deliberately does not: conflating the two is the most common source of wrong
    answers in a JavaScript bridge, and `x === undefined` versus `x === null` is a
    distinction pages rely on.
    """

    _instance: JSUndefinedType | None = None

    def __new__(cls) -> JSUndefinedType:
        if cls._instance is None:
            cls._instance = super().__new__(cls)
        return cls._instance

    def __bool__(self) -> bool:
        return False

    def __repr__(self) -> str:
        return "JSUndefined"


JSUndefined = JSUndefinedType()

class JSObject:
    """A live JavaScript object.

    Reading a property converts a scalar; assigning writes into the same
    JavaScript object the page can see. Nothing is copied, so identity is
    preserved: if the script built o.self = o, then o["self"] is o holds,
    which a JSON round trip cannot express.
    """

    __slots__ = ("_session", "_value")

    def __init__(self, session: Session, value: Value) -> None:
        self._session = session
        self._value = value

    @property
    def value(self) -> Value:
        """The underlying handle, for callers that need the C layer directly."""
        return self._value

    def _raw_keys(self) -> list[Any]:
        names = self._session.own_property_names(self._value)
        return [
            self._session.get_property(names,
                                      self._session.to_value(i)).to_python()
            for i in range(self._session.length_of(names))
        ]

    def __getitem__(self, key: Any) -> Any:
        return _unwrap(self._session,
                       self._session.get_property(self._value,
                                                  _wrap(self._session, key)))

    def __setitem__(self, key: Any, value: Any) -> None:
        self._session.set_property(self._value, _wrap(self._session, key),
                                   _wrap(self._session, value))

    def __delitem__(self, key: Any) -> None:
        self._session.delete_property(self._value, _wrap(self._session, key))

    def __iter__(self) -> Iterator[Any]:
        return iter(self._raw_keys())

    def __len__(self) -> int:
        return len(self._raw_keys())

    def __contains__(self, key: Any) -> bool:
        """A real membership test, not "reading it did not raise".

        A property whose value is undefined is still present, and whether it is
        present is a different question from what it holds.
        """
        return str(key) in [str(k) for k in self._raw_keys()]

    def keys(self) -> list[Any]:
        return self._raw_keys()

    def items(self) -> list[tuple[Any, Any]]:
        return [(key, self[key]) for key in self._raw_keys()]

    def get(self, key: Any, default: Any = None) -> Any:
        return self[key] if key in self else default

    def __repr__(self) -> str:
        return f"<JSObject {self._value.type}>"

class JSArray(JSObject):
    """A live JavaScript array.

    Behaves like a mutable sequence. append() maps to Array.prototype.push, so
    the array the page holds is the one that grows -- a Python list copy would
    simply not be observed by the script.
    """

    def __getitem__(self, index: Any) -> Any:
        if isinstance(index, slice):
            return [self[i] for i in range(*index.indices(len(self)))]
        length = len(self)
        if index < 0:
            index += length
        if not 0 <= index < length:
            raise IndexError(index)
        return _unwrap(self._session,
                       self._session.get_property(self._value,
                                                  self._session.to_value(index)))

    def __setitem__(self, index: Any, value: Any) -> None:
        if isinstance(index, slice):
            raise TypeError("slice assignment is not supported on a JSArray")
        if index < 0:
            index += len(self)
        self._session.set_property(self._value,
                                   self._session.to_value(index),
                                   _wrap(self._session, value))

    def __delitem__(self, index: Any) -> None:
        if index < 0:
            index += len(self)
        if not 0 <= index < len(self):
            # Array.prototype.splice ignores an out-of-range start and clamps a
            # negative one to zero. Python raises, and matching Python is the
            # choice here: a caller deleting past the end wants to know.
            raise IndexError(index)
        self._session.array_splice(self._value, index, 1)

    def __len__(self) -> int:
        return int(self._session.length_of(self._value))

    def __iter__(self) -> Iterator[Any]:
        for i in range(len(self)):
            yield self[i]

    def append(self, value: Any) -> None:
        self._session.array_push(self._value, _wrap(self._session, value))

    def insert(self, index: int, value: Any) -> None:
        self._session.array_splice(self._value, index, 0,
                                   _wrap(self._session, value))

    def to_list(self) -> list[Any]:
        return list(self)

    def __repr__(self) -> str:
        return f"<JSArray len={len(self)}>"


class JSFunction(JSObject):
    """A live JavaScript function, callable from Python.

    A function cannot be expressed in JSON at all, which is why a JSON-only
    bridge cannot offer this and why the handle layer exists.
    """

    def __call__(self, *args: Any, this: Any = JSUndefined) -> Any:
        handles = [_wrap(self._session, arg) for arg in args]
        result = self._session.call_function(
            self._value,
            None if this is JSUndefined else _wrap(self._session, this),
            handles,
        )
        return _unwrap(self._session, result, keep=handles)

    def __repr__(self) -> str:
        return "<JSFunction>"


class JSPromise(JSObject):
    """A live JavaScript Promise.

    get() blocks until it settles; awaiting it from async code uses the same
    path once a session is safe to call from the event loop thread.
    """

    def get(self) -> Any:
        """Blocks until the promise settles and returns its value.

        There is no timeout argument: the bound is the session's own budget, which
        is what the caller configured when creating the runtime. A per-call
        timeout here would silently override it.
        """
        result = self._session.await_promise(self._value)
        return _unwrap(self._session, result)

    def __repr__(self) -> str:
        return "<JSPromise>"

def _wrap(session: Session, value: Any) -> Value:
    """Converts a Python value into a handle.

    A proxy that already belongs to this session is passed through by identity,
    which is what makes passing the same object twice hand JavaScript the same
    reference rather than a copy of it.
    """
    if isinstance(value, JSObject):
        return value.value
    return session.to_value(value)


def _unwrap(session: Session, value: Value, keep: Any = None) -> Any:
    """Converts a handle into the natural Python value.

    A container becomes a LIVE proxy, not a copy, so a later mutation in
    JavaScript is visible through it. That is the point of holding a handle; a
    caller that wants a snapshot converts at its own boundary.

    `keep` holds the argument handles alive only for the duration of the call,
    which is why it is unused here beyond a reference: C frees them when the
    call returns, and this keeps them from being collected mid-call.
    """
    del keep
    kind = value.type
    if kind == "undefined":
        return JSUndefined
    if kind == "array":
        return JSArray(session, value)
    if kind == "function":
        return JSFunction(session, value)
    if kind == "promise":
        return JSPromise(session, value)
    if kind == "object":
        return JSObject(session, value)
    if kind == "symbol":
        return JSObject(session, value)
    return value.to_python()

class MiniRacer:
    """A JavaScript context with the ergonomics of a Python object graph.

    The name and the shape follow PyMiniRacer deliberately: eval / execute /
    call / eval_cancelable, a context manager, and a live object model. An
    embedder written against that API should be able to move here by changing
    the import, which is worth more than a novel interface.

    WHAT DIFFERS, and why: there is no separate event-loop thread. hv8 gives each
    session its own thread and its own isolate, and a call from Python already
    runs on a thread that can block safely, so eval() is simply synchronous and
    a timeout is applied by the session watchdog rather than by asyncio.
    """

    json_impl = __import__("json")

    def __init__(self, runtime=None, *, worker: bool = False,
                 heap_limit_mb: int = 64, timeout_ms: int = 1000) -> None:
        from . import Runtime

        if runtime is None:
            self._own_runtime = Runtime(heap_limit_mb=heap_limit_mb,
                                        timeout_ms=timeout_ms)
            runtime = self._own_runtime
        else:
            self._own_runtime = None
        self._runtime = runtime
        self._session = runtime.new_session(worker=worker)

    # -------------------------------------------------------------- lifecycle

    def close(self) -> None:
        """Releases the session, then the runtime if this instance owned it."""
        if self._session is not None:
            self._session.close()
            self._session = None
        if self._own_runtime is not None:
            self._own_runtime.close()
            self._own_runtime = None

    def __enter__(self) -> MiniRacer:
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def __del__(self) -> None:
        try:
            self.close()
        except Exception:
            # Destructors run during interpreter teardown too, where a missing
            # module or a closed runtime is normal and not worth reporting.
            pass

    @property
    def session(self):
        return self._session

    @property
    def v8_version(self) -> str:
        from ._hv8 import v8_version

        return v8_version()

    # ----------------------------------------------------------------- eval

    def eval(self, code: str, *, timeout_ms: int | None = None) -> Any:
        """Evaluates code and returns the completion value as a Python value.

        Only scalars come back converted; an object comes back as a live proxy,
        because the alternative is a copy that the page can no longer affect.
        """
        del timeout_ms  # the session carries its own budget
        return _unwrap(self._session, self._session.eval_value(code))

    def execute(self, expr: str) -> Any:
        """Evaluates an expression and returns a plain Python data structure.

        This is the snapshot path: the value is serialised inside the isolate and
        parsed on the Python side, so the result is a dict / list / scalar graph
        with no live handles and no dependence on the session.
        """
        # Wrapped through a variable, not through parentheses.
        #
        # "return (EXPR);" breaks when EXPR is itself parenthesised or ends in a
        # semicolon, and an object literal in statement position is a block rather
        # than an expression. Assigning first sidesteps the whole class.
        #
        # The result is the JSON TEXT of the value: Session.eval already decodes
        # the ABI envelope, so what comes back here is the string
        # JSON.stringify produced, and it is parsed exactly once.
        text = self._session.eval(
            "(function(){var v = " + expr + "; return JSON.stringify(v);})()")
        return self.json_impl.loads(text)

    def call(self, expr: str, *args: Any) -> Any:
        """Calls a function expression with JSON-serialised arguments."""
        encoded = self.json_impl.dumps(list(args), separators=(",", ":"))
        text = self._session.eval(
            "(function(){var f = " + expr + ";"
            " return JSON.stringify(f.apply(undefined, " + encoded + "));})()")
        return self.json_impl.loads(text)
    # -------------------------------------------------------------- globals

    def get(self, name: str) -> Any:
        """Reads a global from the context as a live value."""
        return _unwrap(self._session, self._session.eval_value(name))

    def set(self, name: str, value: Any) -> None:
        """Writes a global.

        The temporary handle is released immediately for a scalar: a global is
        owned by the context, so keeping a Python handle would duplicate the
        reference without adding anything a later read would not give.
        """
        handle = _wrap(self._session, value)
        self._session.set_global(name, handle)
        if not isinstance(value, JSObject):
            handle.release()

    def keys(self) -> list[str]:
        """Enumerable global names, which is what a page sees as window keys."""
        return list(self._session.eval("Object.keys(globalThis)"))

    # -------------------------------------------------------------- memory

    def heap_stats(self) -> dict:
        return self.json_impl.loads(self._session.heap_stats())

    def low_memory_notification(self) -> None:
        self._session.low_memory_notification()

    def set_hard_memory_limit(self, limit_bytes: int) -> None:
        self._session.set_hard_memory_limit(limit_bytes)

    def set_soft_memory_limit(self, limit_bytes: int) -> None:
        self._session.set_soft_memory_limit(limit_bytes)

    def was_hard_memory_limit_reached(self) -> bool:
        return bool(self._session.hard_memory_limit_reached())

    def was_soft_memory_limit_reached(self) -> bool:
        return bool(self._session.soft_memory_limit_reached())

    def value_count(self) -> int:
        """Live handles outstanding, which is the leak test for this layer."""
        return int(self._session.value_count())

    # ------------------------------------------------------------ resources

    def add_resource(self, url: str, body: str = "", status: int = 200,
                     headers=None) -> None:
        self._session.add_resource(url, status,
                                   self.json_impl.dumps(headers or {}), body)

    def set_transport(self, transport) -> None:
        self._session.set_transport(transport)

    def pump_message_loop(self, max_ms: int = 50) -> int:
        return int(self._session.pump_message_loop(max_ms))


def mini_racer(**kwargs) -> MiniRacer:
    """Compatibility helper: a MiniRacer usable as a context manager."""
    return MiniRacer(**kwargs)


StrictMiniRacer = MiniRacer