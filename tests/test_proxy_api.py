"""The live-proxy API, in the shape PyMiniRacer established.

WHY THIS FILE EXISTS AT ALL. The C ABI could already run a script and read the
JSON of its result. That covers a fraction of what an embedder needs: a
function cannot be expressed in JSON, an identity cannot be expressed at all,
and re-evaluating a string expression per access re-runs side effects. The
value-handle layer (ABI v6) closes that gap, and these tests pin the surface it
enables.

The reference for the API shape is PyMiniRacer, which is what an embedder is
likely to have been written against: eval / execute / call, a context manager,
and a live object model. Where this differs, the test says why.
"""

import pytest

import hv8


@pytest.fixture
def mr():
    """A MiniRacer on its own runtime, so a leak in one test cannot hide."""
    instance = hv8.MiniRacer(heap_limit_mb=64, timeout_ms=5000)
    yield instance
    instance.close()


class TestEvalAndExecute:
    """The two result paths: a live value, and a detached snapshot."""

    def test_scalars_come_back_converted(self, mr):
        assert mr.eval("1+1") == 2
        assert mr.eval("'a'+'b'") == "ab"
        assert mr.eval("true") is True
        assert mr.eval("null") is None

    def test_undefined_is_not_none(self, mr):
        """Conflating them is the most common source of wrong answers.

        A page that branches on `x === undefined` must not be given a value that
        Python then treats as null.
        """
        value = mr.eval("undefined")
        assert value is hv8.JSUndefined
        assert value is not None
        assert bool(value) is False

    def test_execute_returns_a_detached_graph(self, mr):
        result = mr.execute("({x:1, y:[1,2,3], z:'s'})")
        assert result == {"x": 1, "y": [1, 2, 3], "z": "s"}
        # Detached: mutating it in Python must not affect the page.
        result["x"] = 99
        assert mr.execute("({x:1}).x") == 1

    def test_execute_survives_a_parenthesised_or_semicolon_expression(self, mr):
        """The wrapper assigns to a variable rather than parenthesising.

        `return (EXPR);` breaks for an expression that already ends in a
        semicolon, and an object literal in statement position is a block.
        """
        assert mr.execute("(1+1)") == 2
        assert mr.execute("[1,2,3]") == [1, 2, 3]

    def test_call_serialises_arguments(self, mr):
        assert mr.call("(function(a,b){return a+b})", 2, 3) == 5
        assert mr.call("(function(o){return o.k})", {"k": "v"}) == "v"

    def test_a_thrown_error_is_an_exception(self, mr):
        with pytest.raises(Exception) as caught:
            mr.eval("throw new Error('boom')")
        assert "boom" in str(caught.value)

    def test_a_timeout_is_a_timeout(self):
        mr = hv8.MiniRacer(heap_limit_mb=64, timeout_ms=200)
        try:
            with pytest.raises(TimeoutError):
                mr.eval("while(true){}")
            # The session must still be usable: a termination that leaks into
            # the next call is measured behaviour on this codebase.
            assert mr.eval("1+1") == 2
        finally:
            mr.close()


class TestLiveObjectModel:
    """What the handle layer exists for: an object that stays an object."""

    def test_property_read_and_write(self, mr):
        obj = mr.eval("({a:1})")
        assert obj["a"] == 1
        obj["a"] = 2
        assert obj["a"] == 2

    def test_identity_is_preserved(self, mr):
        """A self-reference is expressible; a JSON round trip cannot carry it.

        This is the clearest demonstration that the proxy is live rather than a
        copy: the cycle survives, and a write through one path is visible from
        the other.
        """
        obj = mr.eval("(function(){var o = {n:1}; o.self = o; return o;})()")
        again = obj["self"]
        assert again["n"] == 1
        again["n"] = 7
        assert obj["n"] == 7

    def test_a_function_survives_and_is_callable(self, mr):
        obj = mr.eval("({double: function(x){return x*2;}})")
        fn = obj["double"]
        assert isinstance(fn, hv8.JSFunction)
        assert fn(21) == 42

    def test_a_closure_keeps_its_state(self, mr):
        """A function is a live value, so its closure is still there.

        Re-evaluating a string expression per call would rebuild the closure and
        reset the counter, which is what a JSON-only bridge forces.
        """
        counter = mr.eval(
            "(function(){var n = 0; return function(){return ++n;};})()")
        assert counter() == 1
        assert counter() == 2
        assert counter() == 3

    def test_call_with_this(self, mr):
        obj = mr.eval("({v: 5, get: function(){return this.v;}})")
        assert obj["get"](this=obj) == 5

    def test_array_is_a_mutable_sequence(self, mr):
        arr = mr.eval("[1,2,3]")
        assert isinstance(arr, hv8.JSArray)
        assert len(arr) == 3
        assert arr.to_list() == [1, 2, 3]
        arr.append(4)
        assert arr.to_list() == [1, 2, 3, 4]

    def test_array_push_is_observed_by_the_page(self, mr):
        mr.eval("window.__arr = [1];")
        arr = mr.get("__arr")
        arr.append(2)
        assert mr.execute("window.__arr") == [1, 2]

    def test_negative_and_slice_indexing(self, mr):
        arr = mr.eval("[10,20,30]")
        assert arr[-1] == 30
        assert arr[0:2] == [10, 20]
        with pytest.raises(IndexError):
            _ = arr[5]

    def test_delete_removes_the_property(self, mr):
        obj = mr.eval("({a:1, b:2})")
        del obj["a"]
        assert "a" not in obj
        assert "b" in obj

    def test_membership_is_not_a_read(self, mr):
        """A property whose value is undefined is still present.

        Membership answers presence; reading answers the value. A bridge that
        implements membership by attempting the read gets the first question
        wrong.
        """
        obj = mr.eval(
            "(function(){var o = {}; o.present = undefined; return o;})()")
        assert "present" in obj
        assert obj["present"] is hv8.JSUndefined

    def test_iteration_reports_own_keys_only(self, mr):
        obj = mr.eval("({a:1, b:2})")
        assert sorted(obj.keys()) == ["a", "b"]
        assert "toString" not in obj


class TestGlobalsAndMemory:
    """The context-level surface: globals, heap statistics, handle accounting."""

    def test_set_and_get_a_global(self, mr):
        mr.set("answer", 42)
        assert mr.eval("answer") == 42
        # get() returns the converted value, like eval(): a scalar is a Python
        # scalar, and only a container comes back as a proxy.
        assert mr.get("answer") == 42

    def test_a_global_object_is_the_same_object(self, mr):
        mr.eval("window.__obj = {n: 1};")
        proxy = mr.get("__obj")
        proxy["n"] = 5
        assert mr.execute("window.__obj.n") == 5

    def test_heap_stats_are_real_numbers(self, mr):
        stats = mr.heap_stats()
        for key in ("total_heap_size", "used_heap_size", "heap_size_limit",
                    "malloced_memory", "external_memory", "peak_malloced_memory",
                    "number_of_native_contexts", "total_allocated_bytes"):
            assert key in stats, key
        assert stats["heap_size_limit"] > 0
        assert stats["used_heap_size"] > 0
        assert stats["used_heap_size"] <= stats["heap_size_limit"]

    def test_low_memory_notification_frees_something(self, mr):
        mr.eval("window.__junk = []; for (var i = 0; i < 20000; i++) window.__junk.push({x:i});")
        before = mr.heap_stats()["used_heap_size"]
        mr.eval("window.__junk = null;")
        mr.low_memory_notification()
        after = mr.heap_stats()["used_heap_size"]
        assert after < before, (before, after)

    def test_handles_are_released(self, mr):
        """The leak test for this layer.

        Every proxy holds one handle. Releasing it must drop the session's count,
        or a long-running embedder grows without bound.
        """
        baseline = mr.value_count()
        for _ in range(50):
            value = mr.eval("({a: 1})")
            value.value.release()
        assert mr.value_count() == baseline

    def test_a_proxy_after_close_does_not_crash(self):
        """A Python object's lifetime is its own GC's business.

        The session can be closed while a proxy is still alive. The C layer frees
        every handle during teardown, so the proxy must be invalidated rather than
        left pointing at freed memory -- measured as a segfault at interpreter
        shutdown before this was handled.
        """
        mr = hv8.MiniRacer(heap_limit_mb=64, timeout_ms=5000)
        proxy = mr.eval("({a: 1})")
        mr.close()
        del proxy


class TestVersionAndShape:
    """The names PyMiniRacer exposes, so an embedder can move by import."""

    def test_v8_version_is_the_engine_s(self):
        version = hv8.v8_version()
        assert isinstance(version, str)
        assert version.count(".") >= 1
        # The value the page reports must be the one the engine is: a mismatch
        # between navigator.userAgent and the real V8 is a detection signal.
        mr = hv8.MiniRacer(heap_limit_mb=64, timeout_ms=5000)
        try:
            major = version.split(".")[0]
            assert major in mr.eval("navigator.userAgent")
        finally:
            mr.close()

    def test_the_public_names_exist(self):
        for name in ("MiniRacer", "StrictMiniRacer", "mini_racer", "JSObject",
                     "JSArray", "JSFunction", "JSPromise", "JSUndefined",
                     "JSUndefinedType", "Runtime", "Session"):
            assert hasattr(hv8, name), name

    def test_strict_mini_racer_is_an_alias(self):
        assert hv8.StrictMiniRacer is hv8.MiniRacer

    def test_the_context_manager_closes(self):
        with hv8.MiniRacer(heap_limit_mb=64, timeout_ms=5000) as instance:
            assert instance.eval("1+1") == 2
        assert instance.session is None


class TestOfflineResources:
    """add_resource must serve BOTH fetch and XMLHttpRequest.

    Measured before this was fixed: fetch returned the registered body while XHR
    returned status 0 and an empty string for the same URL, because XHR went
    straight to the transport and never consulted the pool. Two paths to one
    fact disagreeing is the failure mode this project treats as worse than
    either being wrong.
    """

    def test_fetch_serves_a_registered_resource(self):
        mr = hv8.MiniRacer(heap_limit_mb=64, timeout_ms=5000)
        try:
            mr.add_resource("https://example.test/api", body="OK-BODY")
            mr.eval(
                "globalThis.__r = null;"
                "fetch('https://example.test/api')"
                ".then(function(r){return r.text();})"
                ".then(function(t){globalThis.__r = t;},"
                "      function(e){globalThis.__r = 'ERR:' + e.message;});")
            mr.session.pump_message_loop(300)
            assert mr.eval("globalThis.__r") == "OK-BODY"
        finally:
            mr.close()

    def test_synchronous_xhr_serves_a_registered_resource(self):
        """Synchronous XHR must be settled when send() returns.

        The native leaf is synchronous, so the only reason it was not is that the
        result went through Promise.resolve: measured, "x.send();
        x.responseText" read "" while the same request with an onload handler
        delivered the body.
        """
        mr = hv8.MiniRacer(heap_limit_mb=64, timeout_ms=5000)
        try:
            mr.add_resource("https://example.test/api", body="OK-BODY")
            text = mr.execute(
                "(function(){"
                "  var x = new XMLHttpRequest();"
                "  x.open('GET', 'https://example.test/api', false);"
                "  x.send();"
                "  return x.responseText;"
                "})()")
            assert text == "OK-BODY"
            assert mr.execute(
                "(function(){var x=new XMLHttpRequest();"
                "x.open('GET','https://example.test/api',false);x.send();"
                "return x.status;})()") == 200
        finally:
            mr.close()

    def test_asynchronous_xhr_serves_a_registered_resource(self):
        mr = hv8.MiniRacer(heap_limit_mb=64, timeout_ms=5000)
        try:
            mr.add_resource("https://example.test/api", body="ASYNC-BODY")
            mr.eval(
                "globalThis.__t = null;"
                "var y = new XMLHttpRequest();"
                "y.open('GET', 'https://example.test/api');"
                "y.onload = function(){ globalThis.__t = y.responseText; };"
                "y.send();")
            mr.session.pump_message_loop(300)
            assert mr.eval("globalThis.__t") == "ASYNC-BODY"
        finally:
            mr.close()

    def test_fetch_and_xhr_agree(self):
        """The property that matters: one URL, one answer, both paths."""
        mr = hv8.MiniRacer(heap_limit_mb=64, timeout_ms=5000)
        try:
            mr.add_resource("https://example.test/same", body="SAME")
            mr.eval(
                "globalThis.__same = null;"
                "fetch('https://example.test/same').then(function(r){return r.text();})"
                ".then(function(t){globalThis.__same = t;});")
            via_xhr = mr.execute(
                "(function(){var x=new XMLHttpRequest();"
                "x.open('GET','https://example.test/same',false);x.send();"
                "return x.responseText;})()")
            assert via_xhr == "SAME"
            # fetch is a promise, so it needs a turn; the assertion below runs
            # after the pump in the dedicated test. Here the point is that XHR
            # matches what fetch delivers.
            mr.session.pump_message_loop(300)
            assert mr.eval("globalThis.__same") == "SAME"
        finally:
            mr.close()
