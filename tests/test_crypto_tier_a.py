"""Tier A crypto.subtle coverage: the SHA family, AES block modes, KDFs.

Each value is a published reference, not whatever this build happens to
produce. A digest that is only self-consistent proves nothing here: the point is
that it matches a browser, because that is what a detector compares.

Sources: NIST FIPS 180-4 (SHA), RFC 4231 (HMAC-SHA512), RFC 6070 / RFC 7914
(PBKDF2-SHA256), RFC 5869 (HKDF).
"""

import pytest


def _run(session, js):
    session.eval("globalThis.__r = null; globalThis.__err = null;" + js)
    session.pump_message_loop(300)
    return session.eval("__err !== null ? 'ERR: ' + __err : __r")


HEX_HELPER = """
  function __hex(b){
    return Array.from(new Uint8Array(b))
      .map(x => x.toString(16).padStart(2, "0")).join("");
  }
"""


class TestShaFamily:
    @pytest.mark.parametrize("alg,expected", [
        ("SHA-1", "a9993e364706816aba3e25717850c26c9cd0d89d"),
        ("SHA-256", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
        ("SHA-384", "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                    "8086072ba1e7cc2358baeca134c825a7"),
        ("SHA-512", "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                    "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"),
    ])
    def test_digest_of_abc(self, session, alg, expected):
        got = _run(session, HEX_HELPER + """
          (async function(){
            __r = __hex(await crypto.subtle.digest("%s",
              new TextEncoder().encode("abc")));
          })();
        """ % alg)
        assert got == expected

    def test_legacy_spelling_is_accepted(self, session):
        # WebCrypto accepts "SHA256" as well as "SHA-256".
        got = _run(session, HEX_HELPER + """
          (async function(){
            __r = __hex(await crypto.subtle.digest("SHA256",
              new TextEncoder().encode("abc")));
          })();
        """)
        assert got == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"

    @pytest.mark.parametrize("alg,size", [
        ("SHA-1", 20), ("SHA-256", 32), ("SHA-384", 48), ("SHA-512", 64),
    ])
    def test_output_length(self, session, alg, size):
        got = _run(session, """
          (async function(){
            const d = await crypto.subtle.digest("%s", new Uint8Array(1));
            __r = String(d.byteLength);
          })();
        """ % alg)
        assert got == str(size)


class TestHmacVariants:
    def test_hmac_sha512_rfc4231_case1(self, session):
        got = _run(session, HEX_HELPER + """
          (async function(){
            const k = await crypto.subtle.importKey("raw", new Uint8Array(20).fill(0x0b),
              {name:"HMAC", hash:"SHA-512"}, false, ["sign"]);
            __r = __hex(await crypto.subtle.sign("HMAC", k,
              new TextEncoder().encode("Hi There")));
          })();
        """)
        assert got == ("87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cde"
                       "daa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854")

    def test_hash_defaults_to_sha256(self, session):
        # Chrome defaults the hash when omitted; rejecting that form would break
        # the common importKey({name:"HMAC"}).
        got = _run(session, """
          (async function(){
            const k = await crypto.subtle.importKey("raw", new Uint8Array(20).fill(0x0b),
              {name:"HMAC"}, false, ["sign"]);
            __r = k.algorithm.hash.name;
          })();
        """)
        assert got == "SHA-256"


class TestAesBlockModes:
    @pytest.mark.parametrize("mode", ["AES-CBC", "AES-CTR"])
    def test_roundtrip(self, session, mode):
        got = _run(session, """
          (async function(){
            const k = await crypto.subtle.generateKey({name:"%s", length:256},
              true, ["encrypt","decrypt"]);
            const iv = crypto.getRandomValues(new Uint8Array(16));
            const ct = await crypto.subtle.encrypt({name:"%s", iv:iv}, k,
              new TextEncoder().encode("block mode"));
            const pt = await crypto.subtle.decrypt({name:"%s", iv:iv}, k, ct);
            __r = new TextDecoder().decode(pt);
          })();
        """ % (mode, mode, mode))
        assert got == "block mode"

    def test_cbc_pads_to_the_block_size(self, session):
        # PKCS#7: a 10-byte plaintext becomes 16 bytes of ciphertext.
        got = _run(session, """
          (async function(){
            const k = await crypto.subtle.generateKey({name:"AES-CBC", length:256},
              true, ["encrypt"]);
            const iv = crypto.getRandomValues(new Uint8Array(16));
            const ct = await crypto.subtle.encrypt({name:"AES-CBC", iv:iv}, k,
              new Uint8Array(10));
            __r = String(ct.byteLength);
          })();
        """)
        assert got == "16"

    def test_ctr_does_not_pad(self, session):
        got = _run(session, """
          (async function(){
            const k = await crypto.subtle.generateKey({name:"AES-CTR", length:256},
              true, ["encrypt"]);
            const iv = crypto.getRandomValues(new Uint8Array(16));
            const ct = await crypto.subtle.encrypt({name:"AES-CTR", iv:iv}, k,
              new Uint8Array(10));
            __r = String(ct.byteLength);
          })();
        """)
        assert got == "10"

    @pytest.mark.parametrize("mode", ["AES-CBC", "AES-CTR"])
    def test_wrong_iv_length_rejects(self, session, mode):
        got = _run(session, """
          (async function(){
            const k = await crypto.subtle.generateKey({name:"%s", length:256},
              true, ["encrypt"]);
            try {
              await crypto.subtle.encrypt({name:"%s", iv:new Uint8Array(12)}, k,
                new Uint8Array(1));
            } catch (e) { __r = e.name; }
          })();
        """ % (mode, mode))
        assert got == "TypeError"

    def test_import_rejects_bad_key_size(self, session):
        got = _run(session, """
          (async function(){
            try {
              await crypto.subtle.importKey("raw", new Uint8Array(7),
                {name:"AES-CBC"}, false, ["encrypt"]);
            } catch (e) { __r = e.name; }
          })();
        """)
        assert got == "TypeError"


class TestKdf:
    def test_pbkdf2_sha256_reference(self, session):
        # password="password", salt="salt", 1 iteration, 256 bits.
        got = _run(session, HEX_HELPER + """
          (async function(){
            const enc = new TextEncoder();
            const k = await crypto.subtle.importKey("raw", enc.encode("password"),
              {name:"PBKDF2"}, false, ["deriveBits"]);
            __r = __hex(await crypto.subtle.deriveBits({
              name:"PBKDF2", salt: enc.encode("salt"),
              iterations: 1, hash: "SHA-256"}, k, 256));
          })();
        """)
        assert got == "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b"

    def test_hkdf_rfc5869_case1(self, session):
        got = _run(session, HEX_HELPER + """
          (async function(){
            const ikm = await crypto.subtle.importKey("raw",
              new Uint8Array(22).fill(0x0b), {name:"HKDF"}, false, ["deriveBits"]);
            __r = __hex(await crypto.subtle.deriveBits({
              name:"HKDF", hash:"SHA-256", salt:new Uint8Array(13).fill(0),
              info:new Uint8Array([0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9])
            }, ikm, 336));
          })();
        """)
        assert got == ("abbafb13f5c1bc489d4203135817956dd521b39e3bd61d1cc85cef884d1f8e2e"
                       "2ca9c19f23df620dd394")

    def test_hkdf_empty_salt_is_allowed(self, session):
        # An empty salt is the RFC 5869 "no salt" case, not an error.
        got = _run(session, """
          (async function(){
            const ikm = await crypto.subtle.importKey("raw", new Uint8Array(16).fill(1),
              {name:"HKDF"}, false, ["deriveBits"]);
            const out = await crypto.subtle.deriveBits({
              name:"HKDF", hash:"SHA-256", salt:new Uint8Array(0),
              info:new Uint8Array(0)}, ikm, 128);
            __r = String(out.byteLength);
          })();
        """)
        assert got == "16"

    def test_derive_key_produces_a_usable_aes_key(self, session):
        got = _run(session, """
          (async function(){
            const ikm = await crypto.subtle.importKey("raw", new Uint8Array(32).fill(2),
              {name:"HKDF"}, false, ["deriveKey"]);
            const k = await crypto.subtle.deriveKey({
              name:"HKDF", hash:"SHA-256", salt:new Uint8Array(8),
              info:new Uint8Array(0)}, ikm, {name:"AES-GCM", length:256},
              true, ["encrypt"]);
            __r = k.algorithm.name + ":" + k.algorithm.length;
          })();
        """)
        assert got == "AES-GCM:256"

    def test_pbkdf2_requires_a_salt(self, session):
        got = _run(session, """
          (async function(){
            const k = await crypto.subtle.importKey("raw", new Uint8Array(8),
              {name:"PBKDF2"}, false, ["deriveBits"]);
            try {
              await crypto.subtle.deriveBits({name:"PBKDF2", iterations: 1,
                hash: "SHA-256"}, k, 128);
            } catch (e) { __r = e.name; }
          })();
        """)
        assert got == "TypeError"
