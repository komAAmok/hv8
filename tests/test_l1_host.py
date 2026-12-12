"""The L1 JavaScript host layer (PLAN.md 4).

PLAN.md splits the host layer: L2 is C++ and holds only what JavaScript cannot
express, L1 is js/bootstrap.js and holds the rest. Event, EventTarget,
TextEncoder, URL and AbortSignal are pure algorithms with no entropy, no IO and
no isolate-bound resource, so they fail every L2 admission rule and live here.

Every expected value in this file was measured from real Chrome. The
enumerability of prototype methods is the detail that is easy to get wrong:
Object.keys(EventTarget.prototype) lists them in Chrome, so marking them
non-enumerable is a tell.
"""

import pytest


class TestEvent:
    def test_constructor_shape(self, session):
        assert session.eval("typeof Event") == "function"
        assert session.eval("Event.name") == "Event"
        assert session.eval("Event.length") == 1
        assert session.eval("Event.prototype.constructor.name") == "Event"

    def test_default_properties(self, session):
        assert session.eval("new Event('click').type") == "click"
        assert session.eval("new Event('click').bubbles") is False
        assert session.eval("new Event('click').cancelable") is False
        assert session.eval("new Event('click').target") is None
        assert session.eval("new Event('click').defaultPrevented") is False

    def test_time_stamp_is_a_number(self, session):
        assert session.eval("typeof new Event('x').timeStamp") == "number"

    def test_is_trusted_is_false(self, session):
        # Only the browser can dispatch a trusted event.
        assert session.eval("new Event('x').isTrusted") is False

    def test_phase_constants(self, session):
        assert session.eval("Event.NONE") == 0
        assert session.eval("Event.CAPTURING_PHASE") == 1
        assert session.eval("Event.AT_TARGET") == 2
        assert session.eval("Event.BUBBLING_PHASE") == 3

    def test_prevent_default_only_when_cancelable(self, session):
        assert session.eval(
            "(() => { const e = new Event('x'); e.preventDefault();"
            " return e.defaultPrevented; })()") is False
        assert session.eval(
            "(() => { const e = new Event('x', {cancelable: true});"
            " e.preventDefault(); return e.defaultPrevented; })()") is True

    def test_requires_an_argument(self, session):
        with pytest.raises(Exception, match="1 argument required"):
            session.eval("new Event()")

    def test_custom_event_carries_detail(self, session):
        assert session.eval("typeof CustomEvent") == "function"
        assert session.eval("new CustomEvent('c', {detail: 5}).detail") == 5
        assert session.eval("new CustomEvent('c').detail") is None


class TestEventTarget:
    def test_prototype_methods_are_enumerable(self, session):
        """Chrome lists these, so Object.keys must not be empty."""
        assert session.eval(
            "Object.keys(EventTarget.prototype).sort().join(',')"
        ) == "addEventListener,dispatchEvent,removeEventListener"

    def test_instance_has_no_own_keys(self, session):
        assert session.eval("Object.keys(new EventTarget()).length") == 0

    def test_dispatch_calls_the_listener(self, session):
        session.eval("""
            globalThis.__got = [];
            const t = new EventTarget();
            t.addEventListener('x', (e) => __got.push(e.type));
            globalThis.__ret = t.dispatchEvent(new Event('x'));
        """)
        assert session.eval("__got.join(',')") == "x"
        # dispatchEvent returns false only when preventDefault was called.
        assert session.eval("__ret") is True

    def test_dispatch_sets_target_and_current_target(self, session):
        session.eval("""
            globalThis.__t = null; globalThis.__ct = null;
            const t = new EventTarget();
            t.addEventListener('x', (e) => { __t = e.target === t; __ct = e.currentTarget === t; });
            t.dispatchEvent(new Event('x'));
        """)
        assert session.eval("__t") is True
        assert session.eval("__ct") is True

    def test_remove_listener_stops_delivery(self, session):
        session.eval("""
            globalThis.__n = 0;
            const t = new EventTarget();
            const fn = () => __n++;
            t.addEventListener('x', fn);
            t.dispatchEvent(new Event('x'));
            t.removeEventListener('x', fn);
            t.dispatchEvent(new Event('x'));
        """)
        assert session.eval("__n") == 1

    def test_once_removes_after_the_first_call(self, session):
        session.eval("""
            globalThis.__n = 0;
            const t = new EventTarget();
            t.addEventListener('x', () => __n++, {once: true});
            t.dispatchEvent(new Event('x'));
            t.dispatchEvent(new Event('x'));
        """)
        assert session.eval("__n") == 1

    def test_duplicate_registration_is_ignored(self, session):
        session.eval("""
            globalThis.__n = 0;
            const t = new EventTarget();
            const fn = () => __n++;
            t.addEventListener('x', fn);
            t.addEventListener('x', fn);
            t.dispatchEvent(new Event('x'));
        """)
        assert session.eval("__n") == 1

    def test_a_throwing_listener_does_not_stop_the_others(self, session):
        session.eval("""
            globalThis.__after = false;
            const t = new EventTarget();
            t.addEventListener('x', () => { throw new Error('boom'); });
            t.addEventListener('x', () => { __after = true; });
            t.dispatchEvent(new Event('x'));
        """)
        assert session.eval("__after") is True

    def test_dispatch_requires_an_event(self, session):
        with pytest.raises(Exception, match="not of type 'Event'"):
            session.eval("new EventTarget().dispatchEvent({})")


class TestWindowIsAnEventTarget:
    def test_window_has_the_methods(self, session):
        assert session.eval("typeof window.addEventListener") == "function"
        assert session.eval("typeof window.removeEventListener") == "function"
        assert session.eval("typeof window.dispatchEvent") == "function"

    def test_window_is_an_instance_of_event_target(self, session):
        assert session.eval("window instanceof EventTarget") is True

    def test_window_listeners_work(self, session):
        session.eval("""
            globalThis.__w = 0;
            window.addEventListener('ping', () => __w++);
            window.dispatchEvent(new Event('ping'));
        """)
        assert session.eval("__w") == 1


class TestAbortController:
    def test_signal_is_not_aborted_initially(self, session):
        assert session.eval("new AbortController().signal.aborted") is False

    def test_abort_flips_the_signal_and_fires_the_event(self, session):
        session.eval("""
            globalThis.__fired = 0;
            const c = new AbortController();
            c.signal.addEventListener('abort', () => __fired++);
            c.abort();
            globalThis.__aborted = c.signal.aborted;
        """)
        assert session.eval("__aborted") is True
        assert session.eval("__fired") == 1

    def test_abort_is_idempotent(self, session):
        session.eval("""
            globalThis.__n = 0;
            const c = new AbortController();
            c.signal.addEventListener('abort', () => __n++);
            c.abort(); c.abort();
        """)
        assert session.eval("__n") == 1

    def test_reason_is_an_abort_error(self, session):
        assert session.eval(
            "(() => { const c = new AbortController(); c.abort();"
            " return c.signal.reason.name; })()") == "AbortError"

    def test_throw_if_aborted(self, session):
        with pytest.raises(Exception, match="abort"):
            session.eval(
                "(() => { const c = new AbortController(); c.abort();"
                " c.signal.throwIfAborted(); })()")


class TestTextEncoder:
    def test_constructor_shape(self, session):
        assert session.eval("typeof TextEncoder") == "function"
        assert session.eval("TextEncoder.prototype.constructor.name") == "TextEncoder"
        assert session.eval("new TextEncoder().encoding") == "utf-8"

    def test_prototype_keys(self, session):
        assert session.eval(
            "Object.keys(TextEncoder.prototype).sort().join(',')"
        ) == "encode,encodeInto,encoding"

    def test_encode_returns_a_uint8array(self, session):
        assert session.eval("new TextEncoder().encode('abc').constructor.name") == "Uint8Array"
        assert session.eval("new TextEncoder().encode('abc').length") == 3

    def test_utf8_encoding_of_non_ascii(self, session):
        # e-acute is two bytes in UTF-8.
        assert session.eval("[...new TextEncoder().encode('\\u00e9')].join(',')") == "195,169"

    def test_bom_is_encoded_as_three_bytes(self, session):
        assert session.eval("[...new TextEncoder().encode('\\ufeff')].join(',')") == "239,187,191"

    def test_astral_characters_encode_as_four_bytes(self, session):
        # U+1F600 is a surrogate pair in UTF-16 and four bytes in UTF-8.
        assert session.eval("[...new TextEncoder().encode('\\ud83d\\ude00')].join(',')") == "240,159,152,128"

    def test_empty_string(self, session):
        assert session.eval("new TextEncoder().encode('').length") == 0


class TestTextDecoder:
    def test_constructor_shape(self, session):
        assert session.eval("typeof TextDecoder") == "function"
        assert session.eval("TextDecoder.prototype.constructor.name") == "TextDecoder"
        assert session.eval("new TextDecoder().encoding") == "utf-8"

    def test_prototype_keys(self, session):
        assert session.eval(
            "Object.keys(TextDecoder.prototype).sort().join(',')"
        ) == "decode,encoding,fatal,ignoreBOM"

    def test_decodes_ascii(self, session):
        assert session.eval("new TextDecoder().decode(new Uint8Array([97,98,99]))") == "abc"

    def test_round_trips_through_the_encoder(self, session):
        # The JS escape is decoded by TextDecoder, so the result is the
        # character itself, not the escape text.
        assert session.eval(
            "new TextDecoder().decode(new TextEncoder().encode('h\\u00e9llo'))"
        ) == "h\u00e9llo"

    def test_strips_a_leading_bom(self, session):
        assert session.eval(
            "new TextDecoder().decode(new Uint8Array([239,187,191,97]))") == "a"

    def test_fatal_option(self, session):
        assert session.eval("new TextDecoder('utf-8', {fatal: true}).fatal") is True

    def test_invalid_encoding_label_is_rejected(self, session):
        with pytest.raises(Exception, match="invalid"):
            session.eval("new TextDecoder('not-a-real-encoding')")


class TestBase64:
    @pytest.mark.parametrize("plain,encoded", [
        ("", ""), ("a", "YQ=="), ("ab", "YWI="), ("abc", "YWJj"),
        ("hello world", "aGVsbG8gd29ybGQ="),
    ])
    def test_btoa(self, session, plain, encoded):
        assert session.eval(f"btoa('{plain}')") == encoded

    @pytest.mark.parametrize("plain,encoded", [
        ("", ""), ("a", "YQ=="), ("ab", "YWI="), ("abc", "YWJj"),
        ("hello world", "aGVsbG8gd29ybGQ="),
    ])
    def test_atob_round_trip(self, session, plain, encoded):
        assert session.eval(f"atob('{encoded}')") == plain

    def test_btoa_rejects_non_latin1(self, session):
        with pytest.raises(Exception, match="Latin1"):
            session.eval("btoa('\\u4e2d')")

    def test_atob_rejects_invalid_input(self, session):
        with pytest.raises(Exception, match="not correctly encoded"):
            session.eval("atob('!!!')")


class TestURL:
    def test_constructor_shape(self, session):
        assert session.eval("typeof URL") == "function"
        assert session.eval("URL.prototype.constructor.name") == "URL"

    def test_prototype_keys_match_chrome(self, session):
        assert session.eval("Object.keys(URL.prototype).sort().join(',')") == (
            "hash,host,hostname,href,origin,password,pathname,port,protocol,"
            "search,searchParams,toJSON,toString,username")

    def test_parses_every_component(self, session):
        url = "https://user:pw@example.com:8443/a/b?x=1&y=2#frag"
        for expr, want in [
            (".protocol", "https:"), (".hostname", "example.com"),
            (".port", "8443"), (".host", "example.com:8443"),
            (".pathname", "/a/b"), (".search", "?x=1&y=2"),
            (".hash", "#frag"), (".origin", "https://example.com:8443"),
            (".username", "user"), (".password", "pw"),
        ]:
            assert session.eval(f"new URL('{url}'){expr}") == want, expr

    def test_href_reassembles_the_whole_url(self, session):
        url = "https://user:pw@example.com:8443/a/b?x=1&y=2#frag"
        assert session.eval(f"new URL('{url}').href") == url

    def test_default_ports_are_dropped(self, session):
        # The URL standard omits :443 for https and :80 for http.
        assert session.eval("new URL('https://a.com:443/x').href") == "https://a.com/x"
        assert session.eval("new URL('http://a.com:80/x').href") == "http://a.com/x"

    @pytest.mark.parametrize("rel,base,want", [
        ("/p", "https://a.com/base/", "https://a.com/p"),
        ("?q=1", "https://a.com/b", "https://a.com/b?q=1"),
        ("#h", "https://a.com/b", "https://a.com/b#h"),
        ("x", "https://a.com/d/", "https://a.com/d/x"),
        ("//other.com/z", "https://a.com/b", "https://other.com/z"),
    ])
    def test_relative_resolution(self, session, rel, base, want):
        assert session.eval(f"new URL('{rel}', '{base}').href") == want

    def test_a_relative_url_without_a_base_throws(self, session):
        with pytest.raises(Exception):
            session.eval("new URL('/p')")

    def test_to_string_and_to_json(self, session):
        assert session.eval("new URL('https://a.com/x').toString()") == "https://a.com/x"
        assert session.eval("new URL('https://a.com/x').toJSON()") == "https://a.com/x"


class TestURLSearchParams:
    def test_constructor_shape(self, session):
        assert session.eval("typeof URLSearchParams") == "function"
        assert session.eval(
            "URLSearchParams.prototype.constructor.name") == "URLSearchParams"

    def test_prototype_keys_match_chrome(self, session):
        assert session.eval(
            "Object.keys(URLSearchParams.prototype).sort().join(',')"
        ) == ("append,delete,entries,forEach,get,getAll,has,keys,set,size,"
              "sort,toString,values")

    def test_get_returns_the_first_match(self, session):
        assert session.eval("new URLSearchParams('a=1&b=2&a=3').get('a')") == "1"

    def test_get_all_returns_every_match(self, session):
        assert session.eval(
            "new URLSearchParams('a=1&b=2&a=3').getAll('a').join(',')") == "1,3"

    def test_has(self, session):
        assert session.eval("new URLSearchParams('a=1').has('a')") is True
        assert session.eval("new URLSearchParams('a=1').has('z')") is False

    def test_size_counts_every_pair(self, session):
        assert session.eval("new URLSearchParams('a=1&b=2&a=3').size") == 3

    def test_to_string_preserves_order_and_duplicates(self, session):
        assert session.eval(
            "new URLSearchParams('a=1&b=2&a=3').toString()") == "a=1&b=2&a=3"

    def test_set_replaces_all_occurrences(self, session):
        session.eval("""
            const p = new URLSearchParams('a=1&b=2&a=3');
            p.set('a', '9');
            globalThis.__s = p.toString();
        """)
        assert session.eval("__s") == "a=9&b=2"

    def test_delete_removes_the_pair(self, session):
        session.eval("""
            const p = new URLSearchParams('a=1&b=2');
            p.delete('a');
            globalThis.__s = p.toString();
        """)
        assert session.eval("__s") == "b=2"

    def test_append_adds_a_pair(self, session):
        session.eval("""
            const p = new URLSearchParams('a=1');
            p.append('b', '2');
            globalThis.__s = p.toString();
        """)
        assert session.eval("__s") == "a=1&b=2"

    def test_url_exposes_search_params(self, session):
        assert session.eval(
            "new URL('https://a.com/?x=1').searchParams.constructor.name"
        ) == "URLSearchParams"
        assert session.eval("new URL('https://a.com/?x=1').searchParams.get('x')") == "1"
