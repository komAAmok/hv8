"""T2: fetch, XMLHttpRequest and WebSocket.

PLAN.md 5 originally placed T2 in `net/`, meaning Chromium's network stack, but
AGENTS.md 1.1 forbids linking //net. The interfaces and their state machines are
pure algorithms and live in the L1 layer; real IO goes through a transport the
host registers, so the library contains no network stack of its own.

Two properties matter for detection and are tested here:

  * the interfaces exist and stringify to "[native code]", like Chrome's
  * with no transport registered, a request fails with a clear error rather than
    resolving with an empty body. Pretending to succeed would be easier to
    detect than an honest failure.
"""

import json

import pytest


class Net:
    """A session plus the requests its transport has seen.

    The list lives here rather than on the Session because a nanobind class
    does not accept arbitrary attributes.
    """

    def __init__(self, session):
        self.session = session
        self.requests = []

    def eval(self, source):
        return self.session.eval(source)


@pytest.fixture
def net(runtime):
    """A session with a recording transport installed."""
    s = runtime.new_session()
    holder = Net(s)

    def transport(req):
        holder.requests.append(req)
        return {
            "status": 200,
            "statusText": "OK",
            "headers": {"content-type": "application/json"},
            "body": json.dumps({"n": 42, "url": req.get("url")}),
        }

    s.set_transport(transport)
    yield holder
    s.close()


class TestInterfaceSurface:
    @pytest.mark.parametrize("name", [
        "fetch", "Request", "Response", "Headers",
        "XMLHttpRequest", "WebSocket",
    ])
    def test_exists(self, session, name):
        assert session.eval(f"typeof {name}") == "function"

    def test_fetch_shape(self, session):
        assert session.eval("fetch.name") == "fetch"
        assert session.eval("fetch.length") == 1

    @pytest.mark.parametrize("expr,want", [
        ("Request.prototype.constructor.name", "Request"),
        ("Response.prototype.constructor.name", "Response"),
        ("Headers.prototype.constructor.name", "Headers"),
        ("XMLHttpRequest.prototype.constructor.name", "XMLHttpRequest"),
        ("WebSocket.prototype.constructor.name", "WebSocket"),
    ])
    def test_constructor_names(self, session, want, expr):
        assert session.eval(expr) == want

    def test_xhr_ready_state_constants(self, session):
        assert session.eval(
            "[XMLHttpRequest.UNSENT, XMLHttpRequest.OPENED,"
            " XMLHttpRequest.HEADERS_RECEIVED, XMLHttpRequest.LOADING,"
            " XMLHttpRequest.DONE].join(',')") == "0,1,2,3,4"

    def test_websocket_ready_state_constants(self, session):
        assert session.eval(
            "[WebSocket.CONNECTING, WebSocket.OPEN, WebSocket.CLOSING,"
            " WebSocket.CLOSED].join(',')") == "0,1,2,3"

    @pytest.mark.parametrize("expr", [
        "fetch.toString()", "Event.toString()", "URL.toString()",
        "TextEncoder.toString()", "XMLHttpRequest.toString()",
        "btoa.toString()",
        "Request.prototype.json.toString()",
        "Response.prototype.text.toString()",
        "Headers.prototype.get.toString()",
        "XMLHttpRequest.prototype.send.toString()",
        "WebSocket.prototype.send.toString()",
        "EventTarget.prototype.addEventListener.toString()",
    ])
    def test_stringifies_as_native(self, session, expr):
        """Chrome reports "[native code]"; a JS implementation would leak its
        own source, which is an immediate tell."""
        assert "[native code]" in session.eval(expr)

    def test_interface_constructors_are_not_enumerable(self, session):
        """Chrome reports interface constructors as enumerable:false.

        Measured on Chrome 149: getOwnPropertyDescriptor(window, 'Event') gives
        {enumerable: false, configurable: true, writable: true}. The earlier
        version of this test asserted that fetch was not in Object.keys(window),
        which the same measurement contradicts: Chrome reports fetch with
        enumerable:true, as it does alert, setTimeout and every other window
        function. Enumerating the constructors is the real tell, so that is
        what is checked here.
        """
        for name in ('Event', 'Element', 'HTMLDivElement', 'ReadableStream',
                     'Node', 'Document'):
            expr = ('Object.getOwnPropertyDescriptor(window, "%s").enumerable'
                    % name)
            assert session.eval(expr) is False, name + ' should not be enumerable'

    def test_window_functions_are_enumerable(self, session):
        """The other half of the same measurement.

        Window functions ARE enumerable in Chrome, so a for-in over window finds
        them. Asserting the opposite was the original bug in this test.
        """
        for name in ('fetch', 'setTimeout', 'alert', 'matchMedia'):
            expr = ('Object.getOwnPropertyDescriptor(window, "%s").enumerable'
                    % name)
            assert session.eval(expr) is True, name + ' should be enumerable'

    def test_window_has_no_internal_properties(self, session):
        """No host-internal name may appear on window under any spelling."""
        assert session.eval(
            "Object.getOwnPropertyNames(window)"
            ".filter(k => k.startsWith('__hv8') || k === '_listeners')"
            ".length") == 0


class TestNoTransport:
    def test_fetch_rejects_with_a_clear_error(self, session):
        session.eval("globalThis.__e = null;"
                     " fetch('https://x.test/').catch(e => __e = e)")
        assert session.eval("__e !== null") is True
        assert "transport" in session.eval("__e.message")

    def test_xhr_errors_rather_than_hanging(self, session):
        session.eval("""
            globalThis.__x = 'pending';
            const x = new XMLHttpRequest();
            x.open('GET', 'https://x.test/');
            x.onerror = () => { __x = 'error'; };
            x.send();
        """)
        assert session.eval("__x") == "error"


class TestPerIsolateResourcePool:
    """The pool must be resolved per isolate, never from shared state.

    Measured defect: the pool was published through one process-global pointer
    rewritten on every session creation. Creating a worker session repointed it
    at the worker's pool, so the *window* session's fetch() started consulting an
    empty pool, fell through to the transport guard and rejected with "no
    transport is registered". Closing the worker did not restore it, so the
    window session stayed broken for good -- while resource_count still reported
    1, which is what made it worse than a crash.

    Every assertion below is on observable fetch behaviour, because the count is
    exactly the signal that lied.
    """

    @staticmethod
    def _text(session, url):
        session.eval("globalThis.__r = 'pending';"
                     " fetch(%r).then(r => r.text())"
                     ".then(t => __r = 'OK:' + t)"
                     ".catch(e => __r = 'REJ:' + e.message)" % url)
        return session.eval("__r")

    def test_window_pool_survives_a_worker(self, runtime):
        s = runtime.new_session()
        w = None
        try:
            s.add_resource("https://a.test/x", 200, "{}", "hello")
            assert self._text(s, "https://a.test/x") == "OK:hello"
            w = runtime.new_session(worker=True)
            assert self._text(s, "https://a.test/x") == "OK:hello"
            w.close()
            w = None
            assert self._text(s, "https://a.test/x") == "OK:hello"
        finally:
            if w is not None:
                w.close()
            s.close()

    def test_pools_do_not_leak_between_sessions(self, runtime):
        s = runtime.new_session()
        w = runtime.new_session(worker=True)
        try:
            s.add_resource("https://a.test/x", 200, "{}", "hello")
            w.add_resource("https://b.test/y", 200, "{}", "world")
            assert self._text(s, "https://a.test/x") == "OK:hello"
            assert self._text(w, "https://b.test/y") == "OK:world"
            # A miss, not a crash and not the other session's resource.
            assert "REJ:" in self._text(s, "https://b.test/y")
            assert "REJ:" in self._text(w, "https://a.test/x")
            assert s.resource_count == 1
            assert w.resource_count == 1
        finally:
            w.close()
            s.close()

    def test_alternating_access_stays_correct(self, runtime):
        s = runtime.new_session()
        w = runtime.new_session(worker=True)
        try:
            s.add_resource("https://a.test/x", 200, "{}", "hello")
            w.add_resource("https://b.test/y", 200, "{}", "world")
            for _ in range(10):
                assert self._text(s, "https://a.test/x") == "OK:hello"
                assert self._text(w, "https://b.test/y") == "OK:world"
        finally:
            w.close()
            s.close()

    def test_closing_a_worker_leaves_no_dangling_pool(self, runtime):
        """A destroyed worker must not leave its pool reachable from anywhere."""
        s = runtime.new_session()
        try:
            s.add_resource("https://a.test/x", 200, "{}", "hello")
            for _ in range(3):
                w = runtime.new_session(worker=True)
                w.add_resource("https://b.test/y", 200, "{}", "world")
                w.close()
                assert self._text(s, "https://a.test/x") == "OK:hello"
            assert s.resource_count == 1
        finally:
            s.close()


class TestFetch:
    def test_transport_receives_the_request(self, net):
        net.eval("fetch('https://api.test/v1/x')")
        assert net.requests[-1]["url"] == "https://api.test/v1/x"
        assert net.requests[-1]["method"] == "GET"

    def test_method_and_body_reach_the_transport(self, net):
        net.eval("fetch('https://api.test/', {method: 'POST', body: 'hi'})")
        assert net.requests[-1]["method"] == "POST"
        # The body crosses as text, not as a JSON object of byte indices.
        assert net.requests[-1]["body"] == "hi"

    def test_response_json_round_trip(self, net):
        net.eval("globalThis.__r = null;"
                 " fetch('https://api.test/x').then(r => r.json())"
                 ".then(j => { __r = j.n })")
        assert net.eval("__r") == 42

    def test_response_metadata(self, net):
        net.eval("""
            globalThis.__m = null;
            fetch('https://api.test/').then(r => {
              __m = [r.status, r.ok, r.statusText,
                     r.headers.get('content-type')].join('|');
            });
        """)
        assert net.eval("__m") == "200|true|OK|application/json"

    def test_response_text(self, net):
        net.eval("globalThis.__t = null;"
                 " fetch('https://api.test/').then(r => r.text())"
                 ".then(t => { __t = t })")
        assert '"n": 42' in net.eval("__t")

    def test_body_used_flips_after_reading(self, net):
        net.eval("""
            globalThis.__before = null;
            globalThis.__after = null;
            fetch('https://api.test/').then(async (r) => {
              __before = r.bodyUsed;
              await r.text();
              __after = r.bodyUsed;
            });
        """)
        assert net.eval("__before") is False
        assert net.eval("__after") is True

    def test_abort_signal_rejects(self, net):
        net.eval("""
            globalThis.__a = null;
            const c = new AbortController();
            c.abort();
            fetch('https://api.test/', {signal: c.signal})
              .catch(e => { __a = e.name });
        """)
        assert net.eval("__a") == "AbortError"

    def test_transport_failure_rejects(self, runtime):
        s = runtime.new_session()
        try:
            s.set_transport(lambda req: (_ for _ in ()).throw(ValueError("boom")))
            s.eval("globalThis.__f = null;"
                   " fetch('https://x.test/').catch(() => { __f = 'rejected' })")
            assert s.eval("__f") == "rejected"
        finally:
            s.close()


class TestResponseConstruction:
    def test_json_helper_sets_content_type(self, session):
        assert session.eval(
            "Response.json({a: 1}).headers.get('content-type')") == "application/json"

    def test_status_and_ok(self, session):
        assert session.eval("new Response('x', {status: 404}).ok") is False
        assert session.eval("new Response('x', {status: 204}).ok") is True

    def test_status_out_of_range_throws(self, session):
        with pytest.raises(Exception):
            session.eval("new Response('x', {status: 100})")


class TestHeaders:
    def test_names_are_case_insensitive(self, session):
        session.eval("globalThis.__h = new Headers({'Content-Type': 'text/plain'})")
        assert session.eval("__h.get('content-type')") == "text/plain"
        assert session.eval("__h.has('CONTENT-TYPE')") is True

    def test_append_joins_and_set_replaces(self, session):
        session.eval("""
            const h = new Headers();
            h.append('a', '1'); h.append('a', '2');
            globalThis.__joined = h.get('a');
            h.set('a', '9');
            globalThis.__replaced = h.get('a');
        """)
        assert session.eval("__joined") == "1, 2"
        assert session.eval("__replaced") == "9"

    def test_delete(self, session):
        session.eval("const h = new Headers({a: '1'}); h.delete('a');"
                     " globalThis.__gone = h.get('a')")
        assert session.eval("__gone") is None

    def test_missing_header_is_null(self, session):
        assert session.eval("new Headers().get('nope')") is None

    def test_invalid_name_throws(self, session):
        with pytest.raises(Exception):
            session.eval("new Headers().set('bad name', 'v')")


class TestXMLHttpRequest:
    def test_lifecycle(self, net):
        net.eval("""
            globalThis.__states = [];
            globalThis.__x = null;
            const x = new XMLHttpRequest();
            x.onreadystatechange = () => __states.push(x.readyState);
            x.open('GET', 'https://api.test/xhr');
            x.onload = () => { __x = x.status + '|' + x.responseText; };
            x.send();
        """)
        assert net.eval("__x").startswith("200|")
        # Chrome passes through OPENED, HEADERS_RECEIVED, LOADING and DONE.
        assert net.eval("__states.join(',')") == "1,2,3,4"

    def test_send_before_open_throws(self, session):
        with pytest.raises(Exception, match="OPENED"):
            session.eval("new XMLHttpRequest().send()")

    def test_set_request_header_before_open_throws(self, session):
        with pytest.raises(Exception, match="OPENED"):
            session.eval("new XMLHttpRequest().setRequestHeader('a', 'b')")

    def test_request_headers_reach_the_transport(self, net):
        net.eval("""
            const x = new XMLHttpRequest();
            x.open('GET', 'https://api.test/');
            x.setRequestHeader('X-Test', 'v');
            x.send();
        """)
        headers = net.requests[-1].get("headers")
        assert headers is not None

    def test_response_headers_are_readable(self, net):
        net.eval("""
            globalThis.__rh = null;
            const x = new XMLHttpRequest();
            x.open('GET', 'https://api.test/');
            x.onload = () => { __rh = x.getResponseHeader('content-type'); };
            x.send();
        """)
        assert net.eval("__rh") == "application/json"

    def test_abort_resets_to_unsent(self, session):
        session.eval("""
            const x = new XMLHttpRequest();
            x.open('GET', 'https://x.test/');
            x.abort();
            globalThis.__st = x.readyState;
        """)
        assert session.eval("__st") == 0


class TestWebSocket:
    def test_constructor_shape(self, session):
        assert session.eval("new WebSocket('wss://x.test/').url") == "wss://x.test/"

    def test_initial_ready_state(self, session):
        assert session.eval("new WebSocket('wss://x.test/').readyState") == 0

    def test_open_event_fires_asynchronously(self, session):
        session.eval("""
            globalThis.__o = null;
            const w = new WebSocket('wss://x.test/');
            w.onopen = () => { __o = w.readyState; };
        """)
        # A listener registered after the constructor still sees the event,
        # which is why the transition is deferred to a microtask.
        assert session.eval("__o") == 1

    def test_close_transitions_to_closed(self, session):
        session.eval("""
            globalThis.__c = null;
            const w = new WebSocket('wss://x.test/');
            w.onclose = (e) => { __c = w.readyState + '|' + e.wasClean; };
            w.close();
        """)
        assert session.eval("__c") == "3|true"

    def test_invalid_scheme_throws(self, session):
        with pytest.raises(Exception, match="scheme"):
            session.eval("new WebSocket('https://x.test/')")

    def test_send_before_open_throws(self, session):
        with pytest.raises(Exception):
            session.eval("new WebSocket('wss://x.test/').send('x')")

    def test_is_an_event_target(self, session):
        assert session.eval("new WebSocket('wss://x.test/') instanceof EventTarget") is True
