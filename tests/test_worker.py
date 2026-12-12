"""Worker scope and cross-scope messaging.

A worker is a separate session with a different global scope, not a thread. The
shapes below were measured from headless Chrome; notably onmessage starts as
null, which typeof reports as "object" rather than "undefined".
"""

import pytest


class TestWorkerScope:
    def test_has_no_window_or_document(self, worker):
        assert worker.eval("typeof window") == "undefined"
        assert worker.eval("typeof document") == "undefined"

    def test_has_no_local_storage(self, worker):
        assert worker.eval("typeof localStorage") == "undefined"

    def test_self_is_still_global_this(self, worker):
        assert worker.eval("self === globalThis") is True

    @pytest.mark.parametrize("name", ["postMessage", "importScripts", "close"])
    def test_worker_only_functions_exist(self, worker, name):
        assert worker.eval(f"typeof {name}") == "function"

    def test_onmessage_starts_as_null_not_undefined(self, worker):
        # Chrome reports "object" here because the handler is null initially.
        # Returning undefined instead would be a tell.
        assert worker.eval("typeof onmessage") == "object"
        assert worker.eval("onmessage === null") is True

    def test_shares_navigator_with_the_main_scope(self, worker):
        # The same native code produces both, so a detector cross-checking the
        # worker against the main thread cannot find a disagreement.
        assert worker.eval("typeof navigator") == "object"
        assert worker.eval("navigator.hardwareConcurrency > 0") is True
        assert worker.eval("Object.keys(navigator).length") == 0

    def test_worker_flag_is_reported(self, worker):
        assert worker.worker is True

    def test_main_scope_flag_is_false(self, session):
        assert session.worker is False


class TestCrossScopeMessaging:
    """Messages use V8's own serializer, so structured clone semantics hold for
    Map, Set, Date, ArrayBuffer and cycles, which JSON would flatten.
    """

    def test_payload_reaches_the_callback(self, worker):
        seen = []
        worker.set_on_message(lambda payload: seen.append(payload))
        worker.eval("postMessage({n: 1})")
        assert len(seen) == 1
        assert isinstance(seen[0], bytes)
        assert len(seen[0]) > 0

    def test_round_trip_preserves_values(self, runtime):
        w = runtime.new_session(worker=True)
        s = runtime.new_session()
        try:
            seen = []
            w.set_on_message(lambda p: seen.append(p))
            w.eval("postMessage({n: 42, arr: [1,2,3], ok: true})")
            assert seen

            s.eval("onmessage = e => { globalThis.__got = "
                   "e.data.n + ':' + e.data.arr.join('') + ':' + e.data.ok }")
            s.post_message(seen[0])
            assert s.eval("globalThis.__got") == "42:123:true"
        finally:
            w.close()
            s.close()

    def test_preserves_types_json_cannot(self, runtime):
        w = runtime.new_session(worker=True)
        s = runtime.new_session()
        try:
            seen = []
            w.set_on_message(lambda p: seen.append(p))
            # A Map and a Date do not survive JSON.
            w.eval("postMessage({m: new Map([['k', 1]]), d: new Date(0)})")
            s.eval("onmessage = e => { globalThis.__t = "
                   "(e.data.m instanceof Map) + ':' + (e.data.d instanceof Date) }")
            s.post_message(seen[0])
            assert s.eval("globalThis.__t") == "true:true"
        finally:
            w.close()
            s.close()

    def test_no_callback_means_no_delivery(self, worker):
        # Without a registered handler postMessage must not raise.
        assert worker.eval("postMessage('dropped')") is None

    def test_callback_can_be_cleared_with_none(self, worker):
        """Passing None clears the handler, which is what the docstring says.

        This used to raise "incompatible function arguments": the C++ body
        handled None correctly but nb::object rejects it while casting, so the
        branch was unreachable. The argument is now declared optional.
        """
        seen = []
        worker.set_on_message(lambda p: seen.append(p))
        worker.eval("postMessage('first')")
        assert len(seen) == 1

        worker.set_on_message(None)
        worker.eval("postMessage('second')")
        assert len(seen) == 1, "delivery continued after the handler was cleared"

    def test_clearing_is_idempotent(self, worker):
        worker.set_on_message(None)
        worker.set_on_message(None)

    def test_non_callable_callback_is_rejected(self, worker):
        with pytest.raises(TypeError):
            worker.set_on_message(42)
