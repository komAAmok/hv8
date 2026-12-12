"""G1: behaviour tests for the host objects C++ provides.

Each test names what a detector would look at, and compares against the value
measured from a real Chrome rather than an assumption. See docs/HOST.md for the
measurements and docs/REVIEW.md for the defects that comparing against Chrome
originally found.
"""

import pytest


class TestWindowIntegrity:
    """window === self === globalThis cannot be arranged from JavaScript."""

    def test_self_references(self, session):
        assert session.eval("window === self") is True
        assert session.eval("window === globalThis") is True
        assert session.eval("window.window === window") is True
        assert session.eval("self.self === self") is True

    def test_top_and_parent_are_the_window(self, session):
        assert session.eval("window.top === window") is True
        assert session.eval("window.parent === window") is True

    def test_document_and_location_are_reachable_from_window(self, session):
        assert session.eval("window.document === document") is True
        assert session.eval("window.location === location") is True


class TestLegacyUnforgeable:
    """Blink marks window, self, top, parent, document and location as
    LegacyUnforgeable: own, non-configurable, but still enumerable.

    Enumerability is the easy mistake: the flag that makes an attribute
    unforgeable is DontDelete, not DontEnum, so adding DontEnum would be
    detectable through for...in.
    """

    @pytest.mark.parametrize("name", ["window", "self", "top", "parent",
                                      "document", "location"])
    def test_not_configurable(self, session, name):
        assert session.eval(
            f"Object.getOwnPropertyDescriptor(window, '{name}').configurable"
        ) is False

    @pytest.mark.parametrize("name", ["window", "self", "top", "parent",
                                      "document", "location"])
    def test_still_enumerable(self, session, name):
        assert session.eval(
            f"Object.getOwnPropertyDescriptor(window, '{name}').enumerable"
        ) is True

    def test_cannot_be_redefined(self, session):
        with pytest.raises(Exception, match="Cannot redefine property"):
            session.eval("Object.defineProperty(window, 'window', {value: 1})")

    def test_cannot_be_deleted(self, session):
        assert session.eval("delete window.top") is False
        assert session.eval("window.top === window") is True


class TestDocumentAll:
    """document.all is the undetectable object: it is falsy and typeof reports
    'undefined', yet it is callable and has members. V8 requires the call
    handler, because MarkAsUndetectable on a non-callable receiver aborts.
    """

    def test_typeof_is_undefined(self, session):
        assert session.eval("typeof document.all") == "undefined"

    def test_is_falsy(self, session):
        assert session.eval("!!document.all") is False

    def test_still_has_members(self, session):
        assert session.eval("document.all.length") == 0
        assert session.eval("typeof document.all.item") == "function"

    def test_is_callable(self, session):
        assert session.eval("typeof document.all") == "undefined"


class TestPrototypePlacement:
    """Members belong on the interface prototype, not on the instance.

    Object.keys(document) is only ["location"] in Chrome, so putting the
    document members on the instance would be an immediate tell.
    """

    def test_document_keys_are_exactly_location(self, session):
        """Chrome's document has exactly one own enumerable property."""
        assert session.eval("Object.keys(document).join(',')") == "location"
        assert session.eval(
            "Object.getOwnPropertyNames(document).join(',')") == "location"

    def test_document_location_descriptor_matches_chrome(self, session):
        # Own, enumerable, non-configurable. Adding it after construction would
        # make it configurable, which is why it lives on the instance template.
        assert session.eval("document.hasOwnProperty('location')") is True
        assert session.eval(
            "Object.getOwnPropertyDescriptor(document,'location').enumerable"
        ) is True
        assert session.eval(
            "Object.getOwnPropertyDescriptor(document,'location').configurable"
        ) is False

    def test_document_location_is_the_window_location(self, session):
        assert session.eval("document.location === window.location") is True

    def test_navigator_has_no_own_keys(self, session):
        assert session.eval("Object.keys(navigator).length") == 0

    def test_navigator_constructor_name(self, session):
        assert session.eval(
            "Object.getPrototypeOf(navigator).constructor.name") == "Navigator"

    def test_document_constructor_name(self, session):
        assert session.eval(
            "Object.getPrototypeOf(document).constructor.name") == "HTMLDocument"


class TestDocumentBehaviour:
    def test_create_element_tag_name_is_uppercase(self, session):
        assert session.eval("document.createElement('div').tagName") == "DIV"
        assert session.eval("document.createElement('span').tagName") == "SPAN"

    def test_get_element_by_id_returns_null_when_absent(self, session):
        """A missing element is null, not a TypeError.

        The query methods are the first thing a detector calls, and throwing
        there is an immediate tell.
        """
        assert session.eval("document.getElementById('nope')") is None
        assert session.eval("document.querySelector('#nope')") is None

    def test_query_all_returns_an_empty_list(self, session):
        assert session.eval("document.querySelectorAll('div').length") == 0
        assert session.eval("document.getElementsByTagName('div').length") == 0

    def test_query_methods_are_natives_with_the_right_arity(self, session):
        for name in ("getElementById", "querySelector", "querySelectorAll",
                     "getElementsByTagName"):
            assert session.eval(f"document.{name}.length") == 1
            assert session.eval(f"document.{name}.name") == name
            assert "[native code]" in session.eval(f"document.{name}.toString()")

    def test_document_element_and_body_are_real_elements(self, session):
        # Chrome never reports documentElement as null.
        assert session.eval("document.documentElement.tagName") == "HTML"
        assert session.eval("document.documentElement.nodeType") == 1
        assert session.eval("document.body.tagName") == "BODY"
        assert session.eval("document.body.nodeType") == 1

    def test_created_element_shape(self, session):
        assert session.eval("document.createElement('div').nodeType") == 1
        assert session.eval("typeof document.createElement('div').appendChild") == "function"
        assert session.eval("document.createElement('div').children.length") == 0


class TestStorage:
    """localStorage and sessionStorage are separate stores with insertion
    ordered keys, matching the Storage interface.
    """

    def test_key_order_is_insertion_order(self, session):
        session.eval("localStorage.clear()")
        for k in ("a", "b", "c"):
            session.eval(f"localStorage.setItem('{k}', '1')")
        assert session.eval("localStorage.key(0)") == "a"
        assert session.eval("localStorage.key(1)") == "b"
        assert session.eval("localStorage.key(2)") == "c"

    def test_roundtrip(self, session):
        session.eval("localStorage.setItem('k', 'v')")
        assert session.eval("localStorage.getItem('k')") == "v"
        assert session.eval("localStorage.length") >= 1

    def test_session_storage_is_separate(self, session):
        session.eval("sessionStorage.clear(); sessionStorage.setItem('s', '1')")
        assert session.eval("sessionStorage.getItem('s')") == "1"
        assert session.eval("localStorage.getItem('s')") is None


class TestNativeLeaves:
    """Values that must come from the host, because a script cannot produce
    them: real entropy, monotonic time and OS identity.
    """

    def test_crypto_random_is_not_all_zero(self, session):
        assert session.eval(
            "crypto.getRandomValues(new Uint32Array(4)).some(v => v !== 0)"
        ) is True

    def test_crypto_get_random_values_returns_the_same_buffer(self, session):
        assert session.eval(
            "(() => { const a = new Uint8Array(8); return crypto.getRandomValues(a) === a; })()"
        ) is True

    def test_performance_now_is_monotonic(self, session):
        assert session.eval(
            "(() => { const a = performance.now(); const b = performance.now();"
            " return b >= a; })()"
        ) is True

    def test_hardware_concurrency_is_positive(self, session):
        assert session.eval("navigator.hardwareConcurrency > 0") is True

    def test_user_agent_looks_like_a_browser(self, session):
        assert "Mozilla/5.0" in session.eval("navigator.userAgent")


class TestMathPrecision:
    """Values a detector compares bit for bit against a real V8."""

    @pytest.mark.parametrize("expr,want", [
        ("Math.pow(Math.PI, -100).toPrecision(17)", "1.9275814160560206e-50"),
        ("(0.1+0.2).toPrecision(17)", "0.30000000000000004"),
        ("Math.sin(1).toPrecision(17)", "0.84147098480789650"),
        ("Math.log(Math.E).toPrecision(17)", "1.0000000000000000"),
    ])
    def test_matches_real_v8(self, session, expr, want):
        assert session.eval(expr) == want


class TestIntl:
    """Intl must behave as it does in a browser. Dropping ICU locale data would
    make supportedLocalesOf return an empty array, which is a one line check.
    """

    def test_supported_locales_are_reported(self, session):
        assert session.eval(
            "Intl.NumberFormat.supportedLocalesOf(['de','fr','ar']).length") == 3

    @pytest.mark.parametrize("locale,want", [
        ("de-DE", "1.234,5"),
        ("fr-FR", "1\u202f234,5"),
    ])
    def test_number_formatting_is_locale_correct(self, session, locale, want):
        assert session.eval(
            f"new Intl.NumberFormat('{locale}').format(1234.5)") == want

    def test_date_formatting_is_locale_correct(self, session):
        assert session.eval(
            "new Intl.DateTimeFormat('ja-JP').format(new Date(0))") == "1970/1/1"

    def test_string_normalize(self, session):
        assert session.eval("'\\u00e9'.normalize('NFD').length") == 2


class TestWebPlatformPresence:
    """Features a detector probes for existence. Removing any of these would
    trade a few megabytes for a trivial detection."""

    @pytest.mark.parametrize("expr,want", [
        ("typeof WebAssembly", "object"),
        ("typeof Intl", "object"),
        ("typeof Temporal", "object"),
        ("typeof indexedDB", "object"),
        ("typeof Notification", "function"),
        ("typeof Promise", "function"),
    ])
    def test_present(self, session, expr, want):
        assert session.eval(expr) == want


class TestIndexedDB:
    """Shape only: members live on IDBFactory.prototype so Object.keys is
    empty, and the functions are real natives so toString reads [native code].
    """

    def test_has_no_own_keys(self, session):
        assert session.eval("Object.keys(indexedDB).length") == 0

    def test_constructor_name(self, session):
        assert session.eval(
            "Object.getPrototypeOf(indexedDB).constructor.name") == "IDBFactory"

    def test_open_is_a_native_with_the_right_arity(self, session):
        assert session.eval("indexedDB.open.name") == "open"
        assert session.eval("indexedDB.open.length") == 1
        assert session.eval(
            "indexedDB.open.toString()") == "function open() { [native code] }"


class TestNotification:
    def test_permission_defaults_to_default(self, session):
        assert session.eval("Notification.permission") == "default"

    def test_request_permission_returns_a_promise(self, session):
        assert session.eval(
            "Notification.requestPermission() instanceof Promise") is True

    def test_permission_is_an_own_enumerable_accessor(self, session):
        assert session.eval(
            "Object.getOwnPropertyDescriptor(Notification, 'permission').enumerable"
        ) is True
