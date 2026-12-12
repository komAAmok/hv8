/* Copyright 2026 The hv8 Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Acceptance tests for the C++ host layer. Each case asserts behaviour that a
 * fingerprinting script actually checks, not merely that a call returns. */

#include <stdio.h>
#include <string.h>

#include "hv8/hv8.h"

static int failures = 0;
static int checks = 0;

/* Receives a structured-clone payload from a worker scope. */
static unsigned char g_payload[4096];
static size_t g_payload_size = 0;
static int g_message_calls = 0;

static void OnMessage(void* user_data, const uint8_t* data, size_t size) {
  (void)user_data;
  g_message_calls++;
  if (size > sizeof(g_payload)) {
    size = sizeof(g_payload);
  }
  memcpy(g_payload, data, size);
  g_payload_size = size;
}

/* Asserts that |source| evaluates to |expected|. */
static void expect(hv8_session* session, const char* source,
                   const char* expected) {
  char* result = NULL;
  char* error = NULL;
  checks++;
  hv8_status status = hv8_session_eval(session, source, &result, &error);
  if (status != HV8_OK) {
    printf("FAIL  %s\n      status=%d error=%s\n", source, (int)status,
           error ? error : "(none)");
    failures++;
  } else if (!result || strcmp(result, expected) != 0) {
    printf("FAIL  %s\n      expected=%s got=%s\n", source, expected,
           result ? result : "(null)");
    failures++;
  } else {
    printf("ok    %-58s => %s\n", source, result);
  }
  hv8_free(result);
  hv8_free(error);
}

static void expect_error(hv8_session* session, const char* source) {
  char* result = NULL;
  char* error = NULL;
  checks++;
  hv8_status status = hv8_session_eval(session, source, &result, &error);
  if (status == HV8_OK) {
    printf("FAIL  %s\n      expected an error, got %s\n", source,
           result ? result : "(null)");
    failures++;
  } else {
    printf("ok    %-58s => error: %.48s\n", source, error ? error : "(none)");
  }
  hv8_free(result);
  hv8_free(error);
}

static void section(const char* name) {
  printf("\n--- %s ---\n", name);
}

int main(void) {
  printf("hv8 abi=%u version=%s\n", hv8_abi_version(), hv8_version_string());

  hv8_config config;
  memset(&config, 0, sizeof(config));
  config.size = sizeof(config);
  config.version = HV8_ABI_VERSION;
  config.heap_limit_mb = 64;

  hv8_runtime* runtime = NULL;
  char* error = NULL;
  if (hv8_runtime_create(&config, &runtime, &error) != HV8_OK) {
    printf("FATAL runtime_create: %s\n", error ? error : "(none)");
    return 1;
  }
  hv8_session* session = NULL;
  if (hv8_session_create(runtime, &session, &error) != HV8_OK) {
    printf("FATAL session_create: %s\n", error ? error : "(none)");
    return 1;
  }

  section("core engine");
  expect(session, "1+1", "2");
  expect(session, "[1,2,3].map(x=>x*2)", "[2,4,6]");
  expect(session, "typeof Promise", "\"function\"");
  expect_error(session, "throw new Error('boom')");

  section("window integrity (C++ only: global object self-reference)");
  expect(session, "window === self", "true");
  expect(session, "window === globalThis", "true");
  expect(session, "window.window === window", "true");
  expect(session, "self.self === self", "true");
  expect(session, "window.top === window", "true");
  expect(session, "window.parent === window", "true");
  expect(session, "window.document === document", "true");
  expect(session, "window.location === location", "true");

  section("LegacyUnforgeable descriptors");
  expect(session,
         "Object.getOwnPropertyDescriptor(window,'window').configurable",
         "false");
  expect(session, "Object.getOwnPropertyDescriptor(window,'top').configurable",
         "false");
  /* Chrome: enumerable true, configurable false. LegacyUnforgeable is
   * DontDelete only -- Blink's generator adds no DontEnum. */
  expect(session,
         "Object.getOwnPropertyDescriptor(window,'document').enumerable",
         "true");
  expect_error(session, "Object.defineProperty(window,'window',{value:1})");
  expect(session, "delete window.top", "false");
  expect(session, "window.top === window", "true");

  section("window attribute placement (WebIDL: own props of the global)");
  /* Window's interface attributes are own accessor properties of the global
   * object, which is how Blink exposes them too. What matters is that the
   * LegacyUnforgeable ones are non-configurable and the rest are not. */
  expect(session, "Object.getOwnPropertyNames(window).includes('navigator')",
         "true");
  expect(session,
         "Object.getOwnPropertyNames(window).includes('localStorage')", "true");
  expect(session,
         "typeof Object.getOwnPropertyDescriptor(window,'navigator').get",
         "\"function\"");
  expect(session,
         "Object.getOwnPropertyDescriptor(window,'navigator').configurable",
         "true");
  expect(session,
         "Object.getOwnPropertyDescriptor(window,'location').configurable",
         "false");
  expect(session,
         "Object.getOwnPropertyDescriptor(window,'self').enumerable", "true");
  /* navigator's own members stay on Navigator.prototype. */
  expect(session, "Object.keys(navigator).length", "0");
  expect(session,
         "Object.getOwnPropertyDescriptor(navigator,'userAgent') === undefined",
         "true");
  expect(session, "typeof Object.getPrototypeOf(navigator).userAgent",
         "\"string\"");
  expect(session, "Object.getPrototypeOf(navigator).constructor.name",
         "\"Navigator\"");

  section("document.all (undetectable)");
  expect(session, "typeof document.all", "\"undefined\"");
  expect(session, "document.all == null", "true");
  expect(session, "document.all === null", "false");
  expect(session, "Boolean(document.all)", "false");
  expect(session, "typeof document.all.length", "\"number\"");
  expect(session, "document.all instanceof Object", "true");
  expect(session, "typeof document.all.item", "\"function\"");

  section("document");
  expect(session, "document.readyState", "\"complete\"");
  expect(session, "typeof document.createElement", "\"function\"");
  /* Chrome returns an upper-cased tagName for HTML elements. */
  expect(session, "document.createElement('div').tagName", "\"DIV\"");
  expect(session, "document.createElement('div').nodeType", "1");
  /* Chrome reports documentElement and body as real elements, never null. */
  expect(session, "document.documentElement.tagName", "\"HTML\"");
  expect(session, "document.documentElement.nodeType", "1");
  expect(session, "document.body.tagName", "\"BODY\"");
  expect(session, "document.body.nodeType", "1");

  /* Query methods: the values Chrome returns for a document with no matches. */
  expect(session, "typeof document.getElementById", "\"function\"");
  expect(session, "typeof document.querySelector", "\"function\"");
  expect(session, "typeof document.querySelectorAll", "\"function\"");
  expect(session, "typeof document.getElementsByTagName", "\"function\"");
  /* A missing element is null, not a TypeError. */
  expect(session, "document.getElementById('nope') === null", "true");
  expect(session, "document.querySelector('#nope') === null", "true");
  expect(session, "document.querySelectorAll('div').length", "0");
  expect(session, "document.getElementsByTagName('div').length", "0");
  /* Detectors compare the function surface itself. */
  expect(session, "document.getElementById.name", "\"getElementById\"");
  expect(session, "document.getElementById.length", "1");
  expect(session, "document.getElementById.toString()",
         "\"function getElementById() { [native code] }\"");

  section("navigator (native leaves: real OS facts)");
  expect(session, "typeof navigator.userAgent", "\"string\"");
  expect(session, "navigator.userAgent.includes('Mozilla/5.0')", "true");
  expect(session, "navigator.platform.length > 0", "true");
  expect(session, "navigator.hardwareConcurrency > 0", "true");
  expect(session, "navigator.webdriver", "false");
  expect(session, "Array.isArray(navigator.languages)", "true");
  expect(session, "navigator.vendor", "\"Google Inc.\"");
  expect(session, "Object.keys(navigator).length", "0");
  expect(session,
         "Object.getOwnPropertyDescriptor(navigator,'userAgent') === undefined",
         "true");

  section("location / history / screen");
  expect(session, "location.href", "\"about:blank\"");
  expect(session, "location.protocol", "\"about:\"");
  expect(session, "history.length", "1");
  expect(session, "history.state === null", "true");
  expect(session, "screen.width > 0", "true");
  expect(session, "screen.colorDepth", "24");

  section("console (real native functions)");
  expect(session, "typeof console.log", "\"function\"");
  expect(session, "console.log.toString()",
         "\"function log() { [native code] }\"");
  expect(session, "console.warn.toString()",
         "\"function warn() { [native code] }\"");

  section("crypto (real CSPRNG)");
  expect(session, "typeof crypto.getRandomValues", "\"function\"");
  expect(session, "crypto.getRandomValues(new Uint8Array(8)).length", "8");
  expect(session, "crypto.getRandomValues(new Uint32Array(4)).some(v=>v!==0)",
         "true");
  expect(session,
         "crypto.getRandomValues(new Uint32Array(8)).join() !== "
         "crypto.getRandomValues(new Uint32Array(8)).join()",
         "true");
  expect(session,
         "/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-"
         "[0-9a-f]{12}$/.test(crypto.randomUUID())",
         "true");

  section("performance (monotonic clock)");
  expect(session, "typeof performance.now()", "\"number\"");
  expect(session, "performance.now() >= 0", "true");
  expect(session, "performance.timeOrigin > 0", "true");
  expect(session, "performance.now() >= performance.now() - 1", "true");

  section("storage");
  expect(session, "localStorage.setItem('k','v') === undefined", "true");
  expect(session, "localStorage.getItem('k')", "\"v\"");
  expect(session, "localStorage.length", "1");
  expect(session, "localStorage.getItem('absent') === null", "true");
  expect(session, "localStorage.removeItem('k') === undefined", "true");
  expect(session, "localStorage.length", "0");
  expect(session, "sessionStorage.getItem('k') === null", "true");

  section("Math precision (V8 fdlibm, not the system libm)");
  expect(session, "Math.cos(13 * Math.E).toPrecision(17)",
         "\"-0.71081185010643322\"");
  expect(session, "Math.pow(Math.PI, -100).toPrecision(17)",
         "\"1.9275814160560206e-50\"");
  expect(session, "(0.1+0.2).toPrecision(17)", "\"0.30000000000000004\"");

  section("event loop (Chrome ground truth)");
  expect(session, "typeof setTimeout", "\"function\"");
  expect(session, "typeof setInterval", "\"function\"");
  expect(session, "typeof clearTimeout", "\"function\"");
  expect(session, "typeof queueMicrotask", "\"function\"");
  /* Chrome: setTimeout.length === 1 and the name is the function's own. */
  expect(session, "setTimeout.length", "1");
  expect(session, "setTimeout.name", "\"setTimeout\"");

  /* Ordering is observed in a later eval on purpose: the script that queues the
   * callbacks returns before either has run, which is also what a browser does.
   * State therefore has to live on the global object, not in a closure. */
  expect(session,
         "globalThis.__order = []; globalThis.__order.push('sync');"
         " Promise.resolve().then(function(){ __order.push('microtask'); });"
         " setTimeout(function(){ __order.push('macrotask'); }, 0);"
         " __order.join('>')",
         "\"sync\"");
  expect(session, "__order.join('>')", "\"sync>microtask>macrotask\"");

  /* A queued zero-delay timer must have run before eval returns. */
  /* setTimeout returns a numeric handle, as in a browser. */
  expect(session,
         "globalThis.__fired = 0;"
         " typeof setTimeout(function(){ __fired = 1; }, 0)",
         "\"number\"");
  expect(session, "__fired", "1");

  /* clearTimeout must actually cancel. */
  expect(session,
         "globalThis.__hit = 0; var id = setTimeout(function(){ __hit = 1; }, 5);"
         " clearTimeout(id); 'cleared'",
         "\"cleared\"");
  expect(session, "__hit", "0");

  /* setInterval repeats until cleared. */
  expect(session,
         "globalThis.__n = 0; var iid = setInterval(function(){ __n++;"
         " if (__n >= 3) clearInterval(iid); }, 1); 'started'",
         "\"started\"");
  expect(session, "__n", "3");

  /* queueMicrotask shares V8's queue, so it runs before the timer. */
  expect(session,
         "globalThis.__mq = [];"
         " queueMicrotask(function(){ __mq.push('m'); });"
         " setTimeout(function(){ __mq.push('t'); }, 0); 'queued'",
         "\"queued\"");
  expect(session, "__mq.join(',')", "\"m,t\"");

  /* The HTML spec floors a zero delay at 4ms once nesting passes five levels.
   * Detectors measure exactly this: a chain of twelve setTimeout(0) calls
   * takes far longer than twelve immediate ones. */
  expect(session,
         "globalThis.__depth = 0;"
         " (function step(){ __depth++; if (__depth < 12) setTimeout(step, 0); })()",
         "null");
  expect(session, "__depth", "12");

  /* Timer arguments are forwarded, as in a browser. */
  expect(session,
         "globalThis.__args = null;"
         " typeof setTimeout(function(a, b){ __args = a + ':' + b; }, 0, 'x',"
         " 'y')",
         "\"number\"");
  expect(session, "__args", "\"x:y\"");

  section("indexedDB / Notification (Chrome ground truth)");
  expect(session, "typeof indexedDB", "\"object\"");
  /* Chrome: Object.keys(indexedDB) is empty, so the members are on the
   * prototype and its constructor name is IDBFactory. */
  expect(session, "Object.keys(indexedDB).length", "0");
  expect(session,
         "Object.getPrototypeOf(indexedDB).constructor.name", "\"IDBFactory\"");
  expect(session, "indexedDB.open.name", "\"open\"");
  expect(session, "indexedDB.open.length", "1");
  /* A real native, so the toString check passes. */
  expect(session, "indexedDB.open.toString()",
         "\"function open() { [native code] }\"");
  expect(session, "indexedDB.deleteDatabase.name", "\"deleteDatabase\"");
  expect(session, "indexedDB.cmp.name", "\"cmp\"");
  expect(session, "indexedDB.cmp(1, 1)", "0");
  /* open() returns a request-shaped object rather than throwing, so feature
   * detection and handler registration both work. */
  expect(session, "typeof indexedDB.open('x').readyState", "\"string\"");

  expect(session, "typeof Notification", "\"function\"");
  expect(session, "Notification.name", "\"Notification\"");
  expect(session, "Notification.permission", "\"default\"");
  expect(session, "Notification.requestPermission.name",
         "\"requestPermission\"");
  expect(session, "Notification.requestPermission.length", "0");
  /* Chrome reports the static permission as an own enumerable accessor. */
  expect(session,
         "Object.getOwnPropertyDescriptor(Notification,"
         " 'permission').enumerable",
         "true");
  expect(session, "Notification.requestPermission() instanceof Promise", "true");

  section("worker scope (Chrome: no window, no document, no localStorage)");
  hv8_session* worker = NULL;
  if (hv8_session_create_in(runtime, HV8_SCOPE_WORKER, &worker, &error) !=
      HV8_OK) {
    printf("FATAL worker session: %s\n", error ? error : "(none)");
    return 1;
  }
  /* Chrome ground truth for a dedicated worker. */
  expect(worker, "typeof window", "\"undefined\"");
  expect(worker, "typeof document", "\"undefined\"");
  expect(worker, "self === globalThis", "true");
  expect(worker, "typeof postMessage", "\"function\"");
  expect(worker, "typeof importScripts", "\"function\"");
  expect(worker, "typeof close", "\"function\"");
  /* Chrome reports "object" because onmessage starts as null. */
  expect(worker, "typeof onmessage", "\"object\"");
  expect(worker, "onmessage === null", "true");
  expect(worker, "typeof navigator", "\"object\"");
  expect(worker, "typeof localStorage", "\"undefined\"");
  expect(worker, "typeof crypto", "\"object\"");
  expect(worker, "typeof performance", "\"object\"");
  expect(worker, "typeof location", "\"object\"");
  /* The shared facts come from the same native code, so a detector that
   * cross-checks the worker against the main scope cannot find a mismatch. */
  expect(worker, "navigator.hardwareConcurrency > 0", "true");
  expect(worker, "Object.keys(navigator).length", "0");
  expect(worker, "navigator.userAgent.includes('Mozilla/5.0')", "true");
  expect(worker, "crypto.getRandomValues(new Uint32Array(2)).some(v=>v!==0)",
         "true");

  section("cross-scope messaging (V8 structured clone)");
  hv8_session_set_message_callback(worker, OnMessage, NULL);
  /* postMessage returns undefined, which the ABI reports as JSON null so the
   * output is always parseable. */
  expect(worker, "postMessage({n:42, arr:[1,2,3], ok:true})", "null");
  checks++;
  if (g_message_calls != 1 || g_payload_size == 0) {
    printf("FAIL  worker postMessage reached the sink (calls=%d bytes=%zu)\n",
           g_message_calls, g_payload_size);
    failures++;
  } else {
    printf("ok    worker postMessage reached the sink (%d bytes)\n",
           (int)g_payload_size);
  }
  /* Deliver the payload into a window-scope session, as a worker would. */
  hv8_session* receiver = NULL;
  hv8_session_create(runtime, &receiver, &error);
  expect(receiver,
         "(onmessage = function(e){ globalThis.__got = e.data.n + ':' + "
         "e.data.arr.join('') + ':' + e.data.ok; }, 'set')",
         "\"set\"");
  if (g_payload_size != 0) {
    hv8_session_post_message(receiver, g_payload, g_payload_size, &error);
  }
  expect(receiver, "globalThis.__got", "\"42:123:true\"");
  hv8_session_destroy(receiver);
  hv8_session_destroy(worker);

  hv8_session_destroy(session);
  hv8_runtime_destroy(runtime);

  printf("\n%d checks, %d failure(s)\n", checks, failures);
  if (failures) {
    printf("FAILED\n");
    return 1;
  }
  printf("All hv8 host checks passed.\n");
  return 0;
}
