"""crypto.subtle: the primitives, their surface, and their failure modes.

Every assertion compares against a published reference value rather than against
what this implementation happens to produce. A digest that is merely
self-consistent is worthless here: the whole point is that it matches a real
browser, because that is what a detector compares.

The values come from NIST FIPS 180-4 (SHA-256) and RFC 4231 (HMAC-SHA256).
"""

import pytest


SHA256_ABC = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
# RFC 4231 test case 1: key = 0x0b * 20, data = "Hi There".
HMAC_TC1 = "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"


def _hex_of(session, js):
    """Runs an async snippet that stores its answer in __r, then reads it back.

    The loop has to be pumped: a promise callback is a microtask, and this
    embedder drains microtasks inside eval, not across calls.
    """
    session.eval("globalThis.__r = null; globalThis.__err = null;" + js)
    session.pump_message_loop(200)
    return session.eval("__err !== null ? 'ERR: ' + __err : __r")


class TestSurface:
    def test_subtle_exists(self, session):
        assert session.eval("typeof crypto.subtle") == "object"

    def test_tostring_tag(self, session):
        assert session.eval("Object.prototype.toString.call(crypto.subtle)") == \
            "[object SubtleCrypto]"

    @pytest.mark.parametrize("name,arity", [
        ("digest", 2), ("sign", 3), ("verify", 4),
        ("encrypt", 3), ("decrypt", 3), ("importKey", 5),
    ])
    def test_method_arity_matches_chrome(self, session, name, arity):
        # Function.length is compared directly by some detectors.
        assert session.eval("crypto.subtle.%s.length" % name) == arity

    @pytest.mark.parametrize("name", ["digest", "sign", "verify", "encrypt"])
    def test_method_stringifies_as_native(self, session, name):
        # A JS-implemented method stringifies to its own source, which is a
        # one-line tell.
        text = session.eval("String(crypto.subtle.%s)" % name)
        assert "[native code]" in text
        assert "function%s(" % name in text.replace(" ", "")


class TestDigest:
    def test_sha256_matches_fips_vector(self, session):
        got = _hex_of(session, """
          (async function(){
            const d = await crypto.subtle.digest("SHA-256",
              new TextEncoder().encode("abc"));
            __r = Array.from(new Uint8Array(d))
              .map(b => b.toString(16).padStart(2, "0")).join("");
          })();
        """)
        assert got == SHA256_ABC

    def test_returns_an_arraybuffer(self, session):
        got = _hex_of(session, """
          (async function(){
            const d = await crypto.subtle.digest("SHA-256", new Uint8Array(0));
            __r = (d instanceof ArrayBuffer) + ":" + d.byteLength;
          })();
        """)
        assert got == "true:32"

    def test_unknown_algorithm_rejects_with_typeerror(self, session):
        got = _hex_of(session, """
          (async function(){
            try { await crypto.subtle.digest("MD5", new Uint8Array(1)); }
            catch (e) { __r = e.name; }
          })();
        """)
        assert got == "TypeError"


class TestHmac:
    def test_rfc4231_case1(self, session):
        got = _hex_of(session, """
          (async function(){
            const key = new Uint8Array(20).fill(0x0b);
            const k = await crypto.subtle.importKey("raw", key,
              {name: "HMAC"}, false, ["sign"]);
            const mac = await crypto.subtle.sign("HMAC", k,
              new TextEncoder().encode("Hi There"));
            __r = Array.from(new Uint8Array(mac))
              .map(b => b.toString(16).padStart(2, "0")).join("");
          })();
        """)
        assert got == HMAC_TC1

    def test_verify_accepts_correct_and_rejects_wrong(self, session):
        got = _hex_of(session, """
          (async function(){
            const k = await crypto.subtle.importKey("raw", new Uint8Array(20).fill(0x0b),
              {name: "HMAC"}, false, ["sign", "verify"]);
            const data = new TextEncoder().encode("Hi There");
            const mac = await crypto.subtle.sign("HMAC", k, data);
            const good = await crypto.subtle.verify("HMAC", k, mac, data);
            const bad = await crypto.subtle.verify("HMAC", k, new Uint8Array(32), data);
            __r = good + "," + bad;
          })();
        """)
        assert got == "true,false"


class TestAesGcm:
    def test_roundtrip(self, session):
        got = _hex_of(session, """
          (async function(){
            const k = await crypto.subtle.generateKey(
              {name: "AES-GCM", length: 256}, true, ["encrypt", "decrypt"]);
            const iv = crypto.getRandomValues(new Uint8Array(12));
            const ct = await crypto.subtle.encrypt({name: "AES-GCM", iv: iv}, k,
              new TextEncoder().encode("hello"));
            const pt = await crypto.subtle.decrypt({name: "AES-GCM", iv: iv}, k, ct);
            __r = new TextDecoder().decode(pt);
          })();
        """)
        assert got == "hello"

    def test_ciphertext_is_longer_by_the_tag(self, session):
        got = _hex_of(session, """
          (async function(){
            const k = await crypto.subtle.generateKey(
              {name: "AES-GCM", length: 256}, true, ["encrypt"]);
            const iv = crypto.getRandomValues(new Uint8Array(12));
            const ct = await crypto.subtle.encrypt({name: "AES-GCM", iv: iv}, k,
              new Uint8Array(10));
            __r = String(ct.byteLength);
          })();
        """)
        # WebCrypto appends the 16-byte GCM tag to the plaintext length.
        assert got == "26"

    def test_tampered_ciphertext_raises_operationerror(self, session):
        # A failed tag must not look like a valid empty plaintext.
        got = _hex_of(session, """
          (async function(){
            const k = await crypto.subtle.generateKey(
              {name: "AES-GCM", length: 256}, true, ["encrypt", "decrypt"]);
            const iv = crypto.getRandomValues(new Uint8Array(12));
            const ct = await crypto.subtle.encrypt({name: "AES-GCM", iv: iv}, k,
              new Uint8Array([1, 2, 3]));
            const bad = new Uint8Array(ct); bad[0] ^= 0xff;
            try { await crypto.subtle.decrypt({name: "AES-GCM", iv: iv}, k, bad); }
            catch (e) { __r = e.name; }
          })();
        """)
        assert got == "OperationError"

    def test_wrong_iv_length_rejects(self, session):
        got = _hex_of(session, """
          (async function(){
            const k = await crypto.subtle.generateKey(
              {name: "AES-GCM", length: 256}, true, ["encrypt"]);
            try {
              await crypto.subtle.encrypt({name: "AES-GCM", iv: new Uint8Array(4)},
                k, new Uint8Array(1));
            } catch (e) { __r = e.name; }
          })();
        """)
        assert got == "TypeError"


class TestCryptoKey:
    def test_key_carries_the_expected_fields(self, session):
        got = _hex_of(session, """
          (async function(){
            const k = await crypto.subtle.importKey("raw", new Uint8Array(32),
              {name: "HMAC"}, false, ["sign"]);
            __r = [k.type, k.extractable, k.algorithm.name,
                   k.usages.join("|"), k instanceof CryptoKey].join(",");
          })();
        """)
        assert got == "secret,false,HMAC,sign,true"

    def test_export_returns_the_raw_key_when_extractable(self, session):
        got = _hex_of(session, """
          (async function(){
            const raw = new Uint8Array(32).fill(7);
            const k = await crypto.subtle.importKey("raw", raw, {name: "HMAC"},
              true, ["sign"]);
            const back = await crypto.subtle.exportKey("raw", k);
            __r = String(Array.from(new Uint8Array(back))[0]);
          })();
        """)
        assert got == "7"

    def test_non_extractable_key_refuses_to_export(self, session):
        got = _hex_of(session, """
          (async function(){
            const k = await crypto.subtle.importKey("raw", new Uint8Array(32),
              {name: "HMAC"}, false, ["sign"]);
            try { await crypto.subtle.exportKey("raw", k); }
            catch (e) { __r = e.name; }
          })();
        """)
        assert got == "TypeError"
