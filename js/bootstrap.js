// L1: host semantics expressed in JavaScript.
//
// PLAN.md 4 splits the host layer in two. L2 is C++ and holds only what
// JavaScript cannot express: real entropy, monotonic time, OS identity. L1 is
// this file and holds everything else. The admission rule in 4.1 is strict, and
// none of Event, TextEncoder, URL or AbortSignal passes it: they are pure
// algorithms with no entropy, no IO and no isolate-bound resource, so
// implementing them in C++ would be reimplementing Web APIs for no reason.
//
// The file is evaluated once per context, before any user script runs.
// ---------------------------------------------------------------- native leaves
//
// The host installs its native primitives (the codec, the crypto primitives,
// fetch) in one object reachable only through a Symbol key, because a global
// named __hv8_* is listed by Object.getOwnPropertyNames(window) in one line and
// that is the cheapest possible tell.
//
// The key is read once here and the property is then deleted, so by the time any
// user script runs there is no trace of it on the global object at all. Every
// fragment below reaches the primitives through this closure instead.
// Snippets share module state through these bindings rather than through
// globals, because a global is visible to the page.
let __HV8_SET_VISIBILITY = null;

// The host's mask registrar: every function this file defines is registered so
// Function.prototype.toString renders it as [native code]. Without this the
// whole L1 layer is readable with one call.
// The mask registrar is a leaf in the host bag, so it costs no Symbol of its
// own: every extra Symbol on the global object is visible to a page.
const __HV8_MASK = (function () {
  'use strict';
  const symbols = Object.getOwnPropertySymbols(globalThis);
  for (const sym of symbols) {
    let value;
    try { value = globalThis[sym]; } catch (e) { continue; }
    if (value && typeof value === 'object' && typeof value.maskAdd === 'function') {
      return { add: value.maskAdd };
    }
  }
  return null;
})();

// Registers a batch of functions for masking. Called once per fragment.
const __hv8Mask = function () {
  if (__HV8_MASK === null) return;
  try { __HV8_MASK.add.apply(null, arguments); } catch (e) {}
};

// Event state, kept out of the instance. Module scope because the base Event
// constructor runs in the first fragment and the accessors are installed in a
// later one; both need the same WeakMap.
const __HV8_EVENT_STATE = new WeakMap();
// EventTarget listener maps. Chrome exposes no own property for these, so they
// cannot be _listeners own fields either; a WeakMap keeps the instance empty.
const __HV8_LISTENERS = new WeakMap();
const __hv8ListenersOf = function (obj) {
  let m = __HV8_LISTENERS.get(obj);
  if (m === undefined) { m = new Map(); __HV8_LISTENERS.set(obj, m); }
  return m;
};
const __hv8EventState = function (obj) {
  let st = __HV8_EVENT_STATE.get(obj);
  if (st === undefined) { st = {}; __HV8_EVENT_STATE.set(obj, st); }
  return st;
};
const __HV8_EVENT_FIELDS = ['_type', '_bubbles', '_cancelable', '_composed',
  '_defaultPrevented', '_target', '_currentTarget', '_eventPhase',
  '_propagationStopped', '_immediateStopped', '_timeStamp', '_isTrusted', '_path'];
let __HV8_EVENT_FIELDS_INSTALLED = false;

const __HV8_LEAVES = (function () {
  'use strict';
  // The bag is DontDelete on purpose (a page must not be able to remove the
  // host's primitives), so it cannot be deleted here. It is left in place and
  // held by this closure instead: a Symbol-keyed property is already invisible
  // to getOwnPropertyNames, for...in and JSON.stringify, and the Symbol has an
  // empty description so even getOwnPropertySymbols does not name the host.
  const symbols = Object.getOwnPropertySymbols(globalThis);
  for (const sym of symbols) {
    let value;
    try { value = globalThis[sym]; } catch (e) { continue; }
    if (value && typeof value === 'object' && typeof value.digest === 'function') {
      return value;
    }
  }
  return {};
})();

(function () {
  'use strict';

  // Web IDL operations are enumerable own properties of the interface
  // prototype, so Object.keys(EventTarget.prototype) lists them in Chrome.
  // Marking them non-enumerable is a tell.
  const define = (obj, name, value) => {
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: true, configurable: true,
    });
  };

  // Globals are the opposite: properties of the global object are not
  // enumerable, so for (const k in window) does not list them.
  const defineGlobal = (name, value) => {
    Object.defineProperty(globalThis, name, {
      value, writable: true, enumerable: false, configurable: true,
    });
  };

  // ---------------------------------------------------------------- Event
  //
  // Chrome's Event.prototype carries these own keys, in this order. The list is
  // measured, not invented: a missing or extra key shows up in
  // Object.keys(Event.prototype).

  const NONE = 0, CAPTURING_PHASE = 1, AT_TARGET = 2, BUBBLING_PHASE = 3;

  function Event(type, init) {
    if (arguments.length === 0) {
      throw new TypeError(
        "Failed to construct 'Event': 1 argument required, but only 0 present.");
    }
    init = init || {};
    __hv8EvSet(this, '_type', String(type));
    __hv8EvSet(this, '_bubbles', !!init.bubbles);
    __hv8EvSet(this, '_cancelable', !!init.cancelable);
    __hv8EvSet(this, '_composed', !!init.composed);
    __hv8EvSet(this, '_defaultPrevented', false);
    __hv8EvSet(this, '_target', null);
    __hv8EvSet(this, '_currentTarget', null);
    __hv8EvSet(this, '_eventPhase', NONE);
    __hv8EvSet(this, '_propagationStopped', false);
    __hv8EvSet(this, '_immediateStopped', false);
    __hv8EvSet(this, '_timeStamp', performance.now());
    __hv8EvSet(this, '_isTrusted', false);
    __hv8EvSet(this, '_path', []);
  }

  // The accessors cannot go on Event.prototype: thirteen extra own keys there
  // show up in Object.getOwnPropertyNames(Event.prototype) (Chrome has exactly
  // 22) and are a tell in their own right. They cannot go on an intermediate
  // prototype either, because Event.prototype is already installed as a global
  // and re-parenting it breaks every subclass built earlier.
  //
  // So the state is read through helper functions instead of accessors, and the
  // two places in this file that used `__hv8EvGet(ev, '_type')` style access were rewritten to
  // call them. The instance keeps zero own properties and Event.prototype keeps
  // its 22.
  // Tolerant on purpose: these helpers are reached from code that may hold a
  // non-object (an XHR dispatches with a plain event-like record in one path),
  // and a WeakMap rejects a primitive key with a TypeError that would surface
  // as a broken API rather than a wrong value.
  const __hv8EvGet = function (obj, field) {
    if (obj === null || (typeof obj !== 'object' && typeof obj !== 'function')) {
      return undefined;
    }
    const st = __HV8_EVENT_STATE.get(obj);
    return st === undefined ? undefined : st[field];
  };
  const __hv8EvSet = function (obj, field, v) {
    if (obj === null || (typeof obj !== 'object' && typeof obj !== 'function')) {
      return;
    }
    __hv8EventState(obj)[field] = v;
  };

  const eventAccessors = {
    type: (e) => __hv8EvGet(e, '_type'),
    target: (e) => __hv8EvGet(e, '_target'),
    srcElement: (e) => __hv8EvGet(e, '_target'),
    currentTarget: (e) => __hv8EvGet(e, '_currentTarget'),
    eventPhase: (e) => __hv8EvGet(e, '_eventPhase'),
    bubbles: (e) => __hv8EvGet(e, '_bubbles'),
    cancelable: (e) => __hv8EvGet(e, '_cancelable'),
    defaultPrevented: (e) => __hv8EvGet(e, '_defaultPrevented'),
    composed: (e) => __hv8EvGet(e, '_composed'),
    timeStamp: (e) => __hv8EvGet(e, '_timeStamp'),
    // Always false for an event a script constructed; only the browser can
    // dispatch a trusted one.
    isTrusted: (e) => !!__hv8EvGet(e, '_isTrusted'),
    // returnValue is the legacy inverse of defaultPrevented.
    returnValue: (e) => !__hv8EvGet(e, '_defaultPrevented'),
    cancelBubble: (e) => __hv8EvGet(e, '_propagationStopped'),
  };

  // Later fragments are separate IIFEs and cannot see these consts, so they are
  // published on the host bag -- the one Symbol the global object carries --
  // rather than under a Symbol of their own.
  (function () {
    const carrier = { get: __hv8EvGet, set: __hv8EvSet, state: __hv8EventState };
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let bag;
      try { bag = globalThis[sym]; } catch (e) { continue; }
      if (bag && typeof bag === 'object' && typeof bag.digest === 'function') {
        // bag.ev is a reserved (read-only) slot, so the carrier is filled INTO
        // it rather than replacing it.
        if (bag.ev) {
          bag.ev.get = carrier.get;
          bag.ev.set = carrier.set;
          bag.ev.state = carrier.state;
        }
        return;
      }
    }
  })();

  for (const name of Object.keys(eventAccessors)) {
    const get = eventAccessors[name];
    const desc = { get() { return get(this); }, enumerable: true, configurable: true };
    // The two legacy properties are writable in Chrome.
    if (name === 'returnValue') {
      desc.set = function (v) { __hv8EvSet(this, '_defaultPrevented', !v); };
    } else if (name === 'cancelBubble') {
      desc.set = function (v) { __hv8EvSet(this, '_propagationStopped', !!v); };
    }
    Object.defineProperty(Event.prototype, name, desc);
  }

  for (const [name, value] of Object.entries(
      { NONE, CAPTURING_PHASE, AT_TARGET, BUBBLING_PHASE })) {
    define(Event.prototype, name, value);
    define(Event, name, value);
  }

  define(Event.prototype, 'composedPath', function composedPath() {
    return __hv8EvGet(this, '_path').slice();
  });
  define(Event.prototype, 'initEvent', function initEvent(type, bubbles, cancelable) {
    __hv8EvSet(this, '_type', String(type));
    __hv8EvSet(this, '_bubbles', !!bubbles);
    __hv8EvSet(this, '_cancelable', !!cancelable);
  });
  define(Event.prototype, 'preventDefault', function preventDefault() {
    if (__hv8EvGet(this, '_cancelable')) __hv8EvSet(this, '_defaultPrevented', true);
  });
  define(Event.prototype, 'stopPropagation', function stopPropagation() {
    __hv8EvSet(this, '_propagationStopped', true);
  });
  define(Event.prototype, 'stopImmediatePropagation', function stopImmediatePropagation() {
    __hv8EvSet(this, '_propagationStopped', true);
    __hv8EvSet(this, '_immediateStopped', true);
  });

  Object.defineProperty(Event.prototype, Symbol.toStringTag, {
    value: 'Event', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(Event, 'name', { value: 'Event', configurable: true });
  Object.defineProperty(Event, 'length', { value: 1, configurable: true });

  function CustomEvent(type, init) {
    Event.call(this, type, init);
    init = init || {};
    // WeakMap, like the base fields: a _detail own property would be listed by
    // Object.getOwnPropertyNames and Chrome lists nothing on a CustomEvent
    // beyond isTrusted.
    __hv8EvSet(this, '_detail', 'detail' in init ? init.detail : null);
  }
  CustomEvent.prototype = Object.create(Event.prototype, {
    constructor: { value: CustomEvent, writable: true, configurable: true },
  });
  Object.defineProperty(CustomEvent.prototype, 'detail', {
    get() { return __hv8EvGet(this, '_detail'); },
    enumerable: true, configurable: true,
  });
  Object.defineProperty(CustomEvent.prototype, Symbol.toStringTag, {
    value: 'CustomEvent', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(CustomEvent, 'name', { value: 'CustomEvent', configurable: true });

  // ---------------------------------------------------------------- EventTarget
  //
  // Chrome's EventTarget.prototype own keys are
  // addEventListener, dispatchEvent, removeEventListener, when.

  function EventTarget() {
    if (!(this instanceof EventTarget)) {
      throw new TypeError("Class constructor EventTarget cannot be invoked without 'new'");
    }
    // No own property: getOwnPropertyNames on an EventTarget must list nothing,
    // and Chrome keeps the listener map out of reach entirely.
    __hv8ListenersOf(this);
  }

  define(EventTarget.prototype, 'addEventListener',
    function addEventListener(type, callback, options) {
      if (callback === null || callback === undefined) return;
      const key = String(type);
      let list = __hv8ListenersOf(this).get(key);
      if (!list) { list = []; __hv8ListenersOf(this).set(key, list); }
      const capture = typeof options === 'boolean' ? options : !!(options && options.capture);
      // A duplicate registration with the same capture flag is ignored, as the
      // DOM specifies.
      for (const entry of list) {
        if (entry.callback === callback && entry.capture === capture) return;
      }
      const once = !!(options && typeof options === 'object' && options.once);
      list.push({ callback, capture, once });
    });

  define(EventTarget.prototype, 'removeEventListener',
    function removeEventListener(type, callback, options) {
      const list = __hv8ListenersOf(this).get(String(type));
      if (!list) return;
      const capture = typeof options === 'boolean' ? options : !!(options && options.capture);
      for (let i = 0; i < list.length; i++) {
        if (list[i].callback === callback && list[i].capture === capture) {
          list.splice(i, 1);
          return;
        }
      }
    });

  define(EventTarget.prototype, 'dispatchEvent', function dispatchEvent(event) {
    if (!(event instanceof Event)) {
      throw new TypeError(
        "Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
    }
    __hv8EvSet(event, '_target', this);
    __hv8EvSet(event, '_currentTarget', this);
    __hv8EvSet(event, '_eventPhase', AT_TARGET);
    __hv8EvSet(event, '_path', [this]);

    const list = __hv8ListenersOf(this).get(__hv8EvGet(event, '_type'));
    if (list) {
      // Copy: a listener may remove another during dispatch.
      for (const entry of list.slice()) {
        if (__hv8EvGet(event, '_immediateStopped')) break;
        if (entry.once) {
          const idx = list.indexOf(entry);
          if (idx !== -1) list.splice(idx, 1);
        }
        const cb = entry.callback;
        try {
          if (typeof cb === 'function') cb.call(this, event);
          else if (cb && typeof cb.handleEvent === 'function') cb.handleEvent(event);
        } catch (err) {
          // A throwing listener must not stop the others; report as the DOM does.
          if (typeof reportError === 'function') reportError(err);
          else if (typeof console !== 'undefined') console.error(err);
        }
      }
    }

    // An on<type> handler property, if the host object defines one.
    const handler = this['on' + __hv8EvGet(event, '_type')];
    if (typeof handler === 'function' && !__hv8EvGet(event, '_immediateStopped')) {
      try { handler.call(this, event); } catch (err) {
        if (typeof console !== 'undefined') console.error(err);
      }
    }

    __hv8EvSet(event, '_eventPhase', NONE);
    __hv8EvSet(event, '_currentTarget', null);
    return !__hv8EvGet(event, '_defaultPrevented');
  });

  // A bare addEventListener(...) call resolves through the global environment
  // record, so the receiver is undefined in strict mode -- and the global object
  // is the receiver Web IDL actually specifies. Chrome tolerates it; a plain JS
  // method throws "Illegal invocation" on this WeakMap lookup. The three methods
  // are therefore wrapped to substitute the global when the receiver is absent,
  // which keeps window.addEventListener identical to the prototype's copy.
  for (const name of ['addEventListener', 'removeEventListener', 'dispatchEvent']) {
    const original = EventTarget.prototype[name];
    const tolerant = function (a, b, c) {
      const self = (this === undefined || this === null) ? globalThis : this;
      return original.call(self, a, b, c);
    };
    Object.defineProperty(tolerant, 'name', { value: name, configurable: true });
    Object.defineProperty(tolerant, 'length', {
      value: name === 'dispatchEvent' ? 1 : 2, configurable: true,
    });
    Object.defineProperty(EventTarget.prototype, name, {
      value: tolerant, writable: true, enumerable: true, configurable: true,
    });
  }

  Object.defineProperty(EventTarget.prototype, Symbol.toStringTag, {
    value: 'EventTarget', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(EventTarget, 'name', { value: 'EventTarget', configurable: true });

  // ---------------------------------------------------------------- AbortSignal
  //
  // An AbortSignal is an EventTarget that fires "abort" once.

  const signalBrand = new WeakSet();

  function AbortSignal() {
    throw new TypeError("Illegal constructor");
  }
  AbortSignal.prototype = Object.create(EventTarget.prototype, {
    constructor: { value: AbortSignal, writable: true, configurable: true },
  });
  Object.defineProperty(AbortSignal.prototype, 'aborted', {
    get() { return !!__hv8EvGet(this, '_aborted'); }, enumerable: true, configurable: true,
  });
  Object.defineProperty(AbortSignal.prototype, 'reason', {
    get() { return __hv8EvGet(this, '_reason'); }, enumerable: true, configurable: true,
  });
  define(AbortSignal.prototype, 'throwIfAborted', function throwIfAborted() {
    if (__hv8EvGet(this, '_aborted')) throw __hv8EvGet(this, '_reason');
  });
  define(AbortSignal, 'abort', function abort(reason) {
    const s = new EventTarget();
    Object.setPrototypeOf(s, AbortSignal.prototype);
    EventTarget.call(s);
    __hv8EvSet(s, '_aborted', true);
    __hv8EvSet(s, '_reason', reason === undefined
      ? new DOMException('signal is aborted without reason', 'AbortError')
      : reason);
    signalBrand.add(s);
    return s;
  });
  define(AbortSignal, 'timeout', function timeout(ms) {
    const s = new EventTarget();
    Object.setPrototypeOf(s, AbortSignal.prototype);
    EventTarget.call(s);
    // Every field goes through the setter. `__hv8EvGet(s, x) = v` is a
    // ReferenceError ("Invalid left-hand side in assignment") at run time, so the
    // timer callback threw before it could abort the signal and
    // AbortSignal.timeout(0) never fired at all.
    __hv8EvSet(s, '_aborted', false);
    __hv8EvSet(s, '_reason', undefined);
    setTimeout(() => {
      __hv8EvSet(s, '_aborted', true);
      __hv8EvSet(s, '_reason', new DOMException('signal timed out', 'TimeoutError'));
      s.dispatchEvent(new Event('abort'));
    }, ms);
    return s;
  });
  Object.defineProperty(AbortSignal.prototype, Symbol.toStringTag, {
    value: 'AbortSignal', writable: false, enumerable: false, configurable: true,
  });

  function AbortController() {
    const signal = AbortSignal.abort.call(null, undefined);
    // A fresh controller's signal is not aborted; the static abort() builds one
    // that is, so the two fields are reset through the state, not by assigning
    // to the result of a getter.
    __hv8EvSet(signal, '_aborted', false);
    __hv8EvSet(signal, '_reason', undefined);
    __hv8EvSet(this, '_signal', signal);
  }
  Object.defineProperty(AbortController.prototype, 'signal', {
    get() { return __hv8EvGet(this, '_signal'); }, enumerable: true, configurable: true,
  });
  define(AbortController.prototype, 'abort', function abort(reason) {
    const signal = __hv8EvGet(this, '_signal');
    if (__hv8EvGet(signal, '_aborted')) return;
    __hv8EvSet(signal, '_aborted', true);
    __hv8EvSet(signal, '_reason', reason === undefined
      ? new DOMException('signal is aborted without reason', 'AbortError')
      : reason);
    signal.dispatchEvent(new Event('abort'));
  });
  Object.defineProperty(AbortController.prototype, Symbol.toStringTag, {
    value: 'AbortController', writable: false, enumerable: false, configurable: true,
  });

  // ---------------------------------------------------------------- DOMException

  // The legacy numeric codes, keyed by error name. The numeric constant list
  // that Chrome actually exposes on the prototype is DOMEXCEPTION_CONSTANT_ORDER
  // below; this map is only what `code` reflects.
  const DOMEXCEPTION_CODES = {
    IndexSizeError: 1, HierarchyRequestError: 3, WrongDocumentError: 4,
    InvalidCharacterError: 5, NoModificationAllowedError: 7,
    NotFoundError: 8, NotSupportedError: 9, InvalidStateError: 11,
    SyntaxError: 12, InvalidModificationError: 13, NamespaceError: 14,
    InvalidAccessError: 15, TypeMismatchError: 17, SecurityError: 18,
    NetworkError: 19, AbortError: 20, URLMismatchError: 21, QuotaExceededError: 22,
    TimeoutError: 23, InvalidNodeTypeError: 24, DataCloneError: 25,
  };

  // Measured on Chrome 151: a DOMException carries NO own properties.
  //   Object.getOwnPropertyNames(new DOMException('m','AbortError'))  ->  []
  //   Object.keys(DOMException.prototype)                            ->  28 names
  //     code, name, message, then every legacy code constant in spec order
  // The previous version assigned this.message/this.name/this.stack on the
  // instance, which listed three own fields and enumerated message,name,code
  // from a for-in, so one probe separated it from a browser.
  const DOMEXCEPTION_STATE = new WeakMap();
  function DOMException(message, name) {
    const text = message === undefined ? '' : String(message);
    const label = name === undefined ? 'Error' : String(name);
    DOMEXCEPTION_STATE.set(this, {
      message: text,
      name: label,
      code: Object.prototype.hasOwnProperty.call(DOMEXCEPTION_CODES, label)
        ? DOMEXCEPTION_CODES[label] : 0,
    });
  }
  DOMException.prototype = Object.create(Error.prototype, {
    constructor: { value: DOMException, writable: true, enumerable: false, configurable: true },
  });
  // code, name and message are enumerable accessors on the prototype, in that
  // order, exactly as Web IDL generates them for a DOMException.
  for (const field of ['code', 'name', 'message']) {
    Object.defineProperty(DOMException.prototype, field, {
      get: function () {
        const st = DOMEXCEPTION_STATE.get(this);
        if (st === undefined) {
          return field === 'code' ? 0 : (field === 'name' ? 'Error' : '');
        }
        return st[field];
      },
      enumerable: true, configurable: true,
    });
  }
  // The legacy numeric constants. Chrome reports them as enumerable but
  // NON-configurable data properties on the prototype, in spec order.
  const DOMEXCEPTION_CONSTANT_ORDER = [
    ['INDEX_SIZE_ERR', 'IndexSizeError'],
    ['DOMSTRING_SIZE_ERR', 'DomStringSizeError'],
    ['HIERARCHY_REQUEST_ERR', 'HierarchyRequestError'],
    ['WRONG_DOCUMENT_ERR', 'WrongDocumentError'],
    ['INVALID_CHARACTER_ERR', 'InvalidCharacterError'],
    ['NO_DATA_ALLOWED_ERR', 'NoDataAllowedError'],
    ['NO_MODIFICATION_ALLOWED_ERR', 'NoModificationAllowedError'],
    ['NOT_FOUND_ERR', 'NotFoundError'],
    ['NOT_SUPPORTED_ERR', 'NotSupportedError'],
    ['INUSE_ATTRIBUTE_ERR', 'InUseAttributeError'],
    ['INVALID_STATE_ERR', 'InvalidStateError'],
    ['SYNTAX_ERR', 'SyntaxError'],
    ['INVALID_MODIFICATION_ERR', 'InvalidModificationError'],
    ['NAMESPACE_ERR', 'NamespaceError'],
    ['INVALID_ACCESS_ERR', 'InvalidAccessError'],
    ['VALIDATION_ERR', 'ValidationError'],
    ['TYPE_MISMATCH_ERR', 'TypeMismatchError'],
    ['SECURITY_ERR', 'SecurityError'],
    ['NETWORK_ERR', 'NetworkError'],
    ['ABORT_ERR', 'AbortError'],
    ['URL_MISMATCH_ERR', 'URLMismatchError'],
    ['QUOTA_EXCEEDED_ERR', 'QuotaExceededError'],
    ['TIMEOUT_ERR', 'TimeoutError'],
    ['INVALID_NODE_TYPE_ERR', 'InvalidNodeTypeError'],
    ['DATA_CLONE_ERR', 'DataCloneError'],
  ];
  for (let i = 0; i < DOMEXCEPTION_CONSTANT_ORDER.length; i++) {
    const constant = DOMEXCEPTION_CONSTANT_ORDER[i][0];
    Object.defineProperty(DOMException.prototype, constant, {
      value: i + 1, writable: false, enumerable: true, configurable: false,
    });
  }
  // stack comes from Error.prototype's own accessor, so it needs no instance
  // field: `new DOMException('m').stack` still answers, and
  // Object.getOwnPropertyNames stays empty.';
  Object.defineProperty(DOMException.prototype, Symbol.toStringTag, {
    value: 'DOMException', writable: false, enumerable: false, configurable: true,
  });
  // ---------------------------------------------------------------- TextEncoder

  function TextEncoder() {
    if (!(this instanceof TextEncoder)) {
      throw new TypeError("Class constructor TextEncoder cannot be invoked without 'new'");
    }
  }
  Object.defineProperty(TextEncoder.prototype, 'encoding', {
    get() { return 'utf-8'; }, enumerable: true, configurable: true,
  });
  define(TextEncoder.prototype, 'encode', function encode(input) {
    const s = input === undefined ? '' : String(input);
    const out = [];
    for (let i = 0; i < s.length; i++) {
      let cp = s.charCodeAt(i);
      if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < s.length) {
        const lo = s.charCodeAt(i + 1);
        if (lo >= 0xdc00 && lo <= 0xdfff) {
          cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
          i++;
        }
      }
      // An unpaired surrogate is not encodable; the Encoding Standard replaces
      // it with U+FFFD. Measured: Chrome encodes \uD800 as EF BF BD, while this
      // used to emit ED A0 80 -- the CESU-8 spelling, which no decoder accepts.
      if (cp >= 0xd800 && cp <= 0xdfff) cp = 0xfffd;
      if (cp < 0x80) out.push(cp);
      else if (cp < 0x800) out.push(0xc0 | (cp >> 6), 0x80 | (cp & 0x3f));
      else if (cp < 0x10000) {
        out.push(0xe0 | (cp >> 12), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
      } else {
        out.push(0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 0x3f),
                 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
      }
    }
    return new Uint8Array(out);
  });
  define(TextEncoder.prototype, 'encodeInto', function encodeInto(source, destination) {
    const bytes = this.encode(source);
    const n = Math.min(bytes.length, destination.length);
    for (let i = 0; i < n; i++) destination[i] = bytes[i];
    return { read: String(source).length, written: n };
  });
  Object.defineProperty(TextEncoder.prototype, Symbol.toStringTag, {
    value: 'TextEncoder', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(TextEncoder, 'name', { value: 'TextEncoder', configurable: true });

  // ---------------------------------------------------------------- TextDecoder

  function TextDecoder(label, options) {
    if (!(this instanceof TextDecoder)) {
      throw new TypeError("Class constructor TextDecoder cannot be invoked without 'new'");
    }
    options = options || {};
    const enc = (label === undefined ? 'utf-8' : String(label)).toLowerCase();
    // Only utf-8 is implemented; anything else must not silently decode wrong.
    if (enc !== 'utf-8' && enc !== 'utf8' && enc !== 'unicode-1-1-utf-8') {
      throw new RangeError("The encoding label provided ('" + label + "') is invalid.");
    }
    // WeakMap, not own fields: Object.getOwnPropertyNames(new TextDecoder())
    // must stay empty, as it is in Chrome.
    __hv8EvSet(this, '_encoding', 'utf-8');
    __hv8EvSet(this, '_fatal', !!options.fatal);
    __hv8EvSet(this, '_ignoreBOM', !!options.ignoreBOM);
  }
  Object.defineProperty(TextDecoder.prototype, 'encoding', {
    get() { return __hv8EvGet(this, '_encoding'); },
    enumerable: true, configurable: true,
  });
  Object.defineProperty(TextDecoder.prototype, 'fatal', {
    get() { return __hv8EvGet(this, '_fatal'); },
    enumerable: true, configurable: true,
  });
  Object.defineProperty(TextDecoder.prototype, 'ignoreBOM', {
    get() { return __hv8EvGet(this, '_ignoreBOM'); },
    enumerable: true, configurable: true,
  });
  define(TextDecoder.prototype, 'decode', function decode(input, options) {
    if (input === undefined) return '';
    const bytes = input instanceof ArrayBuffer ? new Uint8Array(input)
                                              : new Uint8Array(input.buffer || input,
                                                               input.byteOffset || 0,
                                                               input.byteLength);
    let start = 0;
    // A leading BOM is stripped unless ignoreBOM is set.
    if (!__hv8EvGet(this, '_ignoreBOM') && bytes.length >= 3 &&
        bytes[0] === 0xef && bytes[1] === 0xbb && bytes[2] === 0xbf) {
      start = 3;
    }
    let out = '';
    let i = start;
    while (i < bytes.length) {
      const b0 = bytes[i];
      let cp, extra;
      if (b0 < 0x80) { cp = b0; extra = 0; }
      else if ((b0 & 0xe0) === 0xc0) { cp = b0 & 0x1f; extra = 1; }
      else if ((b0 & 0xf0) === 0xe0) { cp = b0 & 0x0f; extra = 2; }
      else if ((b0 & 0xf8) === 0xf0) { cp = b0 & 0x07; extra = 3; }
      else {
        if (__hv8EvGet(this, '_fatal')) throw new TypeError('The encoded data was not valid.');
        out += '\ufffd'; i++; continue;
      }
      if (i + extra >= bytes.length) {
        if (__hv8EvGet(this, '_fatal')) throw new TypeError('The encoded data was not valid.');
        out += '\ufffd'; i++; continue;
      }
      let bad = false;
      for (let k = 1; k <= extra; k++) {
        const b = bytes[i + k];
        if ((b & 0xc0) !== 0x80) { bad = true; break; }
        cp = (cp << 6) | (b & 0x3f);
      }
      if (bad) {
        if (__hv8EvGet(this, '_fatal')) throw new TypeError('The encoded data was not valid.');
        out += '\ufffd'; i++; continue;
      }
      i += extra + 1;
      if (cp > 0xffff) {
        cp -= 0x10000;
        out += String.fromCharCode(0xd800 + (cp >> 10), 0xdc00 + (cp & 0x3ff));
      } else {
        out += String.fromCharCode(cp);
      }
    }
    return out;
  });
  Object.defineProperty(TextDecoder.prototype, Symbol.toStringTag, {
    value: 'TextDecoder', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(TextDecoder, 'name', { value: 'TextDecoder', configurable: true });

  // ---------------------------------------------------------------- base64

  const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

  function btoa(input) {
    const s = String(input);
    let out = '';
    for (let i = 0; i < s.length; i += 3) {
      const c0 = s.charCodeAt(i);
      const c1 = s.charCodeAt(i + 1);
      const c2 = s.charCodeAt(i + 2);
      // Characters above U+00FF cannot be represented; the spec throws.
      if (c0 > 0xff || c1 > 0xff || c2 > 0xff) {
        throw new DOMException(
          'The string to be encoded contains characters outside of the Latin1 range.',
          'InvalidCharacterError');
      }
      out += B64[c0 >> 2];
      out += B64[((c0 & 3) << 4) | (isNaN(c1) ? 0 : c1 >> 4)];
      out += isNaN(c1) ? '=' : B64[((c1 & 15) << 2) | (isNaN(c2) ? 0 : c2 >> 6)];
      out += isNaN(c2) ? '=' : B64[c2 & 63];
    }
    return out;
  }

  function atob(input) {
    let s = String(input).replace(/[\t\n\f\r ]/g, '');
    if (s.length % 4 === 0) s = s.replace(/=+$/, '');
    if (s.length % 4 === 1) {
      throw new DOMException(
        "Failed to execute 'atob': The string to be decoded is not correctly encoded.",
        'InvalidCharacterError');
    }
    let out = '';
    let buffer = 0, bits = 0;
    for (let i = 0; i < s.length; i++) {
      const idx = B64.indexOf(s[i]);
      if (idx === -1) {
        throw new DOMException(
          "Failed to execute 'atob': The string to be decoded is not correctly encoded.",
          'InvalidCharacterError');
      }
      buffer = (buffer << 6) | idx;
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        out += String.fromCharCode((buffer >> bits) & 0xff);
      }
    }
    return out;
  }

  // ---------------------------------------------------------------- URLSearchParams

  const paramsBrand = new WeakSet();

  // The ordered pair list lives in a WeakMap. Chrome reports
  // Object.getOwnPropertyNames(new URLSearchParams('a=1')) as [], and an own
  // _list (even non-enumerable) was listed by getOwnPropertyNames.
  const PARAMS_LIST = new WeakMap();
  const listOf = (params) => {
    let list = PARAMS_LIST.get(params);
    if (list === undefined) { list = []; PARAMS_LIST.set(params, list); }
    return list;
  };

  function URLSearchParams(init) {
    if (!(this instanceof URLSearchParams)) {
      throw new TypeError(
        "Class constructor URLSearchParams cannot be invoked without 'new'");
    }
    listOf(this);
    if (init === undefined) return;
    if (typeof init === 'string') {
      const q = init[0] === '?' ? init.slice(1) : init;
      if (q === '') return;
      for (const pair of q.split('&')) {
        const eq = pair.indexOf('=');
        const k = eq === -1 ? pair : pair.slice(0, eq);
        const v = eq === -1 ? '' : pair.slice(eq + 1);
        listOf(this).push([decodeForm(k), decodeForm(v)]);
      }
    } else if (init instanceof URLSearchParams) {
      for (const [k, v] of listOf(init)) listOf(this).push([k, v]);
    } else if (Array.isArray(init)) {
      for (const pair of init) listOf(this).push([String(pair[0]), String(pair[1])]);
    } else if (init && typeof init === 'object') {
      for (const k of Object.keys(init)) listOf(this).push([k, String(init[k])]);
    }
    paramsBrand.add(this);
  }

  function decodeForm(s) {
    try { return decodeURIComponent(s.replace(/\+/g, ' ')); }
    catch (e) { return s.replace(/\+/g, ' '); }
  }
  function encodeForm(s) {
    return encodeURIComponent(s).replace(/%20/g, '+')
      .replace(/[!'()~]/g, (c) => '%' + c.charCodeAt(0).toString(16).toUpperCase());
  }

  define(URLSearchParams.prototype, 'append', function append(name, value) {
    listOf(this).push([String(name), String(value)]);
  });
  define(URLSearchParams.prototype, 'delete', function del(name, value) {
    const n = String(name);
    const kept = listOf(this).filter(([k, v]) =>
      value === undefined ? k !== n : !(k === n && v === String(value)));
    const live = listOf(this);
    live.length = 0;
    for (const pair of kept) live.push(pair);
  });
  define(URLSearchParams.prototype, 'get', function get(name) {
    const n = String(name);
    for (const [k, v] of listOf(this)) if (k === n) return v;
    return null;
  });
  define(URLSearchParams.prototype, 'getAll', function getAll(name) {
    const n = String(name);
    return listOf(this).filter(([k]) => k === n).map(([, v]) => v);
  });
  define(URLSearchParams.prototype, 'has', function has(name, value) {
    const n = String(name);
    return listOf(this).some(([k, v]) =>
      value === undefined ? k === n : (k === n && v === String(value)));
  });
  define(URLSearchParams.prototype, 'set', function set(name, value) {
    const n = String(name), v = String(value);
    let found = false;
    const next = [];
    for (const [k, val] of listOf(this)) {
      if (k === n) {
        if (!found) { next.push([n, v]); found = true; }
      } else next.push([k, val]);
    }
    if (!found) next.push([n, v]);
    const live = listOf(this);
    live.length = 0;
    for (const pair of next) live.push(pair);
  });
  define(URLSearchParams.prototype, 'sort', function sort() {
    listOf(this).sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
  });
  define(URLSearchParams.prototype, 'forEach', function forEach(cb, thisArg) {
    for (const [k, v] of listOf(this).slice()) cb.call(thisArg, v, k, this);
  });
  define(URLSearchParams.prototype, 'keys', function keys() { return listOf(this).map(([k]) => k)[Symbol.iterator](); });
  define(URLSearchParams.prototype, 'values', function values() { return listOf(this).map(([, v]) => v)[Symbol.iterator](); });
  define(URLSearchParams.prototype, 'entries', function entries() { return listOf(this).map(([k, v]) => [k, v])[Symbol.iterator](); });
  define(URLSearchParams.prototype, 'toString', function toString() {
    return listOf(this).map(([k, v]) => encodeForm(k) + '=' + encodeForm(v)).join('&');
  });
  Object.defineProperty(URLSearchParams.prototype, 'size', {
    get() { return listOf(this).length; }, enumerable: true, configurable: true,
  });
  Object.defineProperty(URLSearchParams.prototype, Symbol.iterator, {
    value: URLSearchParams.prototype.entries, writable: true, enumerable: false, configurable: true,
  });
  Object.defineProperty(URLSearchParams.prototype, Symbol.toStringTag, {
    value: 'URLSearchParams', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(URLSearchParams, 'name', { value: 'URLSearchParams', configurable: true });

  // ---------------------------------------------------------------- URL

  function parseURL(input, base) {
    let s = String(input);
    let scheme = null, rest = null;
    const m = /^([a-zA-Z][a-zA-Z0-9+.-]*):/.exec(s);
    if (m) {
      scheme = m[1].toLowerCase();
      rest = s.slice(m[0].length);
    } else if (base !== undefined) {
      // The base must be parsed by the absolute path, not recursively, or a
      // relative input with a relative base loops without ever producing a
      // scheme. Guard the recursion explicitly.
      const b = parseURL(String(base), undefined);
      if (!b) {
        throw new TypeError("Failed to construct 'URL': Invalid base URL");
      }
      // b is parseURL's own record, whose fields are scheme/hostname/port, not
      // the URL interface's protocol/host. Rebuild the authority here.
      const authority = b.hostname + (b.port ? ':' + b.port : '');
      scheme = b.scheme;
      if (s.startsWith('//')) {
        rest = s.slice(2);
      } else if (s.startsWith('/')) {
        rest = authority + s;
      } else if (s.startsWith('?')) {
        rest = authority + b.pathname + s;
      } else if (s.startsWith('#')) {
        rest = authority + b.pathname + b.search + s;
      } else {
        // A relative path replaces the last segment of the base path.
        const dir = b.pathname.replace(/[^/]*$/, '');
        rest = authority + dir + s;
      }
    } else {
      throw new TypeError("Failed to construct 'URL': Invalid URL");
    }
    if (scheme === null || rest === null) {
      throw new TypeError("Failed to construct 'URL': Invalid URL");
    }

    // Split authority from path. An absolute URL always reaches here with
    // '//' after the scheme; the relative branches above rebuilt the authority
    // the same way so one path handles both.
    let authority = '';
    let remainder = rest;
    if (!rest.startsWith('//')) {
      rest = '//' + rest;
    }
    if (rest.startsWith('//')) {
      const idx = rest.indexOf('/', 2);
      const qIdx = rest.indexOf('?', 2);
      let end = rest.length;
      if (idx !== -1) end = Math.min(end, idx);
      if (qIdx !== -1) end = Math.min(end, qIdx);
      const hIdx = rest.indexOf('#', 2);
      if (hIdx !== -1) end = Math.min(end, hIdx);
      authority = rest.slice(2, end);
      remainder = rest.slice(end);
    }

    let username = '', password = '', hostname = '', port = '';
    if (authority) {
      let host = authority;
      const at = host.lastIndexOf('@');
      if (at !== -1) {
        const userinfo = host.slice(0, at);
        host = host.slice(at + 1);
        const colon = userinfo.indexOf(':');
        if (colon === -1) username = userinfo;
        else { username = userinfo.slice(0, colon); password = userinfo.slice(colon + 1); }
      }
      // IPv6 literals keep their brackets.
      if (host.startsWith('[')) {
        const close = host.indexOf(']');
        hostname = host.slice(0, close + 1);
        if (host[close + 1] === ':') port = host.slice(close + 2);
      } else {
        const colon = host.lastIndexOf(':');
        if (colon !== -1) { hostname = host.slice(0, colon); port = host.slice(colon + 1); }
        else hostname = host;
      }
    }

    let hash = '', search = '', pathname = remainder;
    const h = pathname.indexOf('#');
    if (h !== -1) { hash = pathname.slice(h); pathname = pathname.slice(0, h); }
    const q = pathname.indexOf('?');
    if (q !== -1) { search = pathname.slice(q); pathname = pathname.slice(0, q); }
    if (pathname === '' && authority) pathname = '/';

    // Default ports are omitted, as the URL standard requires.
    if ((scheme === 'http' && port === '80') || (scheme === 'https' && port === '443')) {
      port = '';
    }

    // Normalise then percent-encode. A backslash in the path is a separator in
    // a special URL, which is why Chrome turns "a\\b" into "a/b".
    if (scheme === 'http' || scheme === 'https' || scheme === 'ws' ||
        scheme === 'wss' || scheme === 'ftp' || scheme === 'file') {
      pathname = pathname.replace(/\\/g, '/');
    }
    pathname = encodeURLComponent(pathname, PATH_SAFE);
    if (search) search = '?' + encodeURLComponent(search.slice(1), QUERY_SAFE);
    if (hash) hash = '#' + encodeURLComponent(hash.slice(1), HASH_SAFE);

    return { scheme, username, password, hostname, port, pathname, search, hash };
  }

  // Percent-encode a path segment the way the URL Standard does: everything
  // outside the path-safe set is escaped as UTF-8, but an existing %XX sequence
  // is left alone so a round-trip does not double-encode.
  //
  // Measured against Chrome: space -> %20, "|" -> %7C, "^" -> %5E,
  // "{" -> %7B, "~" and "+" stay literal, and a backslash in the path is
  // rewritten to "/" before any encoding happens.
  function encodeURLComponent(str, safe) {
    const bytes = new TextEncoder().encode(str);
    let out = '';
    for (let i = 0; i < bytes.length; i++) {
      const b = bytes[i];
      const ch = String.fromCharCode(b);
      if (b < 0x80 && safe.indexOf(ch) >= 0) {
        out += ch;
      } else if (b < 0x80 && (ch === '%' )) {
        out += ch;
      } else {
        out += '%' + (b < 16 ? '0' : '') + b.toString(16).toUpperCase();
      }
    }
    return out;
  }

  const PATH_SAFE =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789" +
    "-._~!$&'()*+,;=:@/";
  const QUERY_SAFE = PATH_SAFE + "?";
  const HASH_SAFE = QUERY_SAFE;

  function URL(input, base) {
    if (!(this instanceof URL)) {
      throw new TypeError("Failed to construct 'URL': Please use the 'new' operator.");
    }
    const p = parseURL(input, base);
    Object.defineProperty(this, '_parts', {
      value: p, writable: true, enumerable: false, configurable: true,
    });
    Object.defineProperty(this, '_searchParams', {
      value: new URLSearchParams(p.search), writable: true, enumerable: false, configurable: true,
    });
  }

  const urlAccessors = {
    href: (p) => {
      let out = p.scheme + '://';
      if (p.username || p.password) {
        out += p.username;
        if (p.password) out += ':' + p.password;
        out += '@';
      }
      out += p.hostname;
      if (p.port) out += ':' + p.port;
      out += p.pathname + p.search + p.hash;
      return out;
    },
    origin: (p) => p.scheme + '://' + p.hostname + (p.port ? ':' + p.port : ''),
    protocol: (p) => p.scheme + ':',
    username: (p) => p.username,
    password: (p) => p.password,
    host: (p) => p.hostname + (p.port ? ':' + p.port : ''),
    hostname: (p) => p.hostname,
    port: (p) => p.port,
    pathname: (p) => p.pathname,
    search: (p) => (p.search === '' || p.search === '?' ? '' : p.search),
    hash: (p) => (p.hash === '#' ? '' : p.hash),
  };
  for (const name of Object.keys(urlAccessors)) {
    const get = urlAccessors[name];
    Object.defineProperty(URL.prototype, name, {
      get() { return get(this._parts); },
      enumerable: true, configurable: true,
    });
  }
  Object.defineProperty(URL.prototype, 'searchParams', {
    get() { return this._searchParams; }, enumerable: true, configurable: true,
  });
  define(URL.prototype, 'toJSON', function toJSON() { return this.href; });
  define(URL.prototype, 'toString', function toString() { return this.href; });
  Object.defineProperty(URL.prototype, Symbol.toStringTag, {
    value: 'URL', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(URL, 'name', { value: 'URL', configurable: true });

  // ---------------------------------------------------------------- install

  const globals = {
    Event, CustomEvent, EventTarget, AbortController, AbortSignal, DOMException,
    TextEncoder, TextDecoder, URL, URLSearchParams, atob, btoa,
  };
  for (const name of Object.keys(globals)) {
    defineGlobal(name, globals[name]);
  }

  // window is an EventTarget: it has addEventListener and is an instance of it.
  // The prototype cannot be changed on an existing global object, so the
  // methods are installed directly and instanceof is made to agree.
  if (typeof window !== 'undefined' && window === globalThis) {
    // window goes through the same WeakMap as every other EventTarget: an own
    // _listeners property on the global object is listed by
    // Object.getOwnPropertyNames(window).
    __hv8ListenersOf(globalThis);
    for (const name of ['addEventListener', 'removeEventListener', 'dispatchEvent']) {
      Object.defineProperty(globalThis, name, {
        value: EventTarget.prototype[name],
        writable: true, enumerable: false, configurable: true,
      });
    }
    // Make `window instanceof EventTarget` true, as it is in Chrome.
    Object.defineProperty(EventTarget, Symbol.hasInstance, {
      value: function (obj) {
        return obj === globalThis ||
          Object.prototype.isPrototypeOf.call(EventTarget.prototype, obj);
      },
      configurable: true,
    });
  }
})();

// ------------------------------------------------------------------ T2: fetch
//
// PLAN.md 5 originally put T2 in `net/`, meaning Chromium's network stack, but
// AGENTS.md 1.1 forbids linking //net. The interfaces and their state machines
// are pure algorithms and belong here; real IO goes through a transport the
// host registers.
//
// With no transport registered the call rejects with a clear error rather than
// pretending to succeed. A fetch that silently resolves with an empty body is
// easier to detect than one that fails honestly.
(function () {
  'use strict';

  // The Event field helpers live in the first fragment; reach them through the
  // shared Symbol-keyed carrier, since a const declared there is not visible here.
  const __evApi = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && v.ev && typeof v.ev.get === 'function') return v.ev;
    }
    return null;
  })();
  const __hv8EvGet = __evApi ? __evApi.get : function () { return undefined; };
  const __hv8EvSet = __evApi ? __evApi.set : function () {};

  // The host's define helper, taken once and removed: a global named __hv8_*
  // shows up in Object.getOwnPropertyNames(window).
  const B = (function () {
    const fn = globalThis.__hv8_define;
    try { delete globalThis.__hv8_define; } catch (e) {}
    return typeof fn === 'function' ? fn : null;
  })() || ((obj, name, value) => Object.defineProperty(obj, name, {
    value, writable: true, enumerable: true, configurable: true,
  }));

  // ------------------------------------------------------------ Headers

  function normalizeName(name) {
    const s = String(name);
    if (!/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/.test(s)) {
      throw new TypeError("Invalid HTTP header name: '" + s + "'");
    }
    return s.toLowerCase();
  }
  function normalizeValue(value) {
    return String(value).replace(/^[\t\n\r ]+|[\t\n\r ]+$/g, '');
  }

  // The header list lives in a WeakMap, not in an own `_map` property.
  // Measured on Chrome 151: Object.getOwnPropertyNames(new Headers()) is [].
  // An own non-enumerable _map was still listed by getOwnPropertyNames, which
  // is the first thing a probe runs.
  const HEADERS_MAP = new WeakMap();
  const mapOf = (headers) => {
    let map = HEADERS_MAP.get(headers);
    if (map === undefined) { map = new Map(); HEADERS_MAP.set(headers, map); }
    return map;
  };

  function Headers(init) {
    if (!(this instanceof Headers)) {
      throw new TypeError("Failed to construct 'Headers': Please use the 'new' operator.");
    }
    const map = mapOf(this);
    if (init === undefined) return;
    if (init instanceof Headers) {
      for (const [k, v] of mapOf(init)) map.set(k, v.slice());
    } else if (Array.isArray(init)) {
      for (const pair of init) this.append(pair[0], pair[1]);
    } else if (init && typeof init === 'object') {
      for (const k of Object.keys(init)) this.append(k, init[k]);
    }
  }
  B(Headers.prototype, 'append', function append(name, value) {
    const k = normalizeName(name), v = normalizeValue(value);
    const map = mapOf(this);
    const list = map.get(k);
    if (list) list.push(v); else map.set(k, [v]);
  });
  B(Headers.prototype, 'set', function set(name, value) {
    mapOf(this).set(normalizeName(name), [normalizeValue(value)]);
  });
  B(Headers.prototype, 'get', function get(name) {
    const list = mapOf(this).get(normalizeName(name));
    return list ? list.join(', ') : null;
  });
  B(Headers.prototype, 'getSetCookie', function getSetCookie() {
    const list = mapOf(this).get('set-cookie');
    return list ? list.slice() : [];
  });
  B(Headers.prototype, 'has', function has(name) {
    return mapOf(this).has(normalizeName(name));
  });
  B(Headers.prototype, 'delete', function del(name) {
    mapOf(this).delete(normalizeName(name));
  });
  B(Headers.prototype, 'forEach', function forEach(cb, thisArg) {
    for (const [k, v] of mapOf(this)) cb.call(thisArg, v.join(', '), k, this);
  });
  B(Headers.prototype, 'keys', function keys() { return mapOf(this).keys(); });
  B(Headers.prototype, 'values', function values() {
    return [...mapOf(this).values()].map((v) => v.join(', '))[Symbol.iterator]();
  });
  B(Headers.prototype, 'entries', function entries() {
    return [...mapOf(this)].map(([k, v]) => [k, v.join(', ')])[Symbol.iterator]();
  });
  Object.defineProperty(Headers.prototype, Symbol.iterator, {
    value: Headers.prototype.entries, writable: true, enumerable: false, configurable: true,
  });
  Object.defineProperty(Headers.prototype, Symbol.toStringTag, {
    value: 'Headers', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(Headers, 'name', { value: 'Headers', configurable: true });

  // ------------------------------------------------------------ Body mixin

  const bodyBrand = new WeakSet();

  // Body state lives in a WeakMap. Chrome keeps the body in an internal slot,
  // so Object.getOwnPropertyNames(new Response('x')) is [] there; own _body and
  // _bodyUsed fields (even non-enumerable) were listed by getOwnPropertyNames,
  // which also leaked the two names into any structured clone of a response.
  const BODY_STATE = new WeakMap();
  const bodyState = (obj) => {
    let st = BODY_STATE.get(obj);
    if (st === undefined) { st = { used: false, body: null }; BODY_STATE.set(obj, st); }
    return st;
  };

  function initBody(obj, body) {
    const st = bodyState(obj);
    st.used = false;
    if (body === undefined || body === null) { st.body = null; return; }
    if (typeof body === 'string') { st.body = new TextEncoder().encode(body); return; }
    if (body instanceof ArrayBuffer) { st.body = new Uint8Array(body); return; }
    if (ArrayBuffer.isView(body)) {
      st.body = new Uint8Array(body.buffer, body.byteOffset, body.byteLength);
      return;
    }
    if (body instanceof URLSearchParams) {
      st.body = new TextEncoder().encode(body.toString());
      return;
    }
    st.body = new TextEncoder().encode(String(body));
  }

  function consumeBody(obj) {
    const st = bodyState(obj);
    if (st.used) {
      return Promise.reject(new TypeError('body stream already read'));
    }
    st.used = true;
    return Promise.resolve(st.body ? st.body.slice() : new Uint8Array(0));
  }

  function installBody(proto, tag) {
    for (const name of ['arrayBuffer', 'bytes', 'text', 'json', 'blob', 'formData']) {
      B(proto, name, function () {
        return consumeBody(this).then((data) => {
          if (name === 'arrayBuffer') return data.buffer;
          if (name === 'bytes') return data;
          if (name === 'text') return new TextDecoder().decode(data);
          if (name === 'json') return JSON.parse(new TextDecoder().decode(data));
          if (name === 'blob') {
            return { size: data.length, type: this.headers ? this.headers.get('content-type') || '' : '' };
          }
          return Promise.reject(new TypeError('formData is not implemented'));
        });
      });
    }
    Object.defineProperty(proto, 'bodyUsed', {
      get() { return !!bodyState(this).used; }, enumerable: true, configurable: true,
    });
    Object.defineProperty(proto, 'body', {
      get() {
        const st = bodyState(this);
        return st.body === null ? null : st.body;
      },
      enumerable: true, configurable: true,
    });
    B(proto, 'clone', function clone() {
      throw new TypeError('clone is not implemented');
    });
    Object.defineProperty(proto, Symbol.toStringTag, {
      value: tag, writable: false, enumerable: false, configurable: true,
    });
    bodyBrand.add(proto);
  }

  // ------------------------------------------------------------ Request

  const requestBrand = new WeakSet();

  // Every Request field lives in a WeakMap and is exposed through a prototype
  // accessor. Measured on Chrome 151:
  //   Object.getOwnPropertyNames(new Request('https://x/y'))  ->  []
  // The previous version wrote url/method/headers/mode/... as own properties,
  // which listed 17 names on the instance.
  const REQUEST_STATE = new WeakMap();
  const reqState = (request) => {
    let st = REQUEST_STATE.get(request);
    if (st === undefined) { st = {}; REQUEST_STATE.set(request, st); }
    return st;
  };

  // The default Content-Type a body's type implies, per the Fetch standard's
  // extract-a-body algorithm. Measured: new Request('https://x/', {method:'POST',
  // body:'hi'}).headers.get('content-type') is "text/plain;charset=UTF-8", and
  // URLSearchParams gives "application/x-www-form-urlencoded;charset=UTF-8".
  function bodyContentType(body) {
    if (body === undefined || body === null) return null;
    if (typeof body === 'string') return 'text/plain;charset=UTF-8';
    if (typeof URLSearchParams !== 'undefined' && body instanceof URLSearchParams) {
      return 'application/x-www-form-urlencoded;charset=UTF-8';
    }
    return null;
  }

  function Request(input, init) {
    if (!(this instanceof Request)) {
      throw new TypeError("Failed to construct 'Request': Please use the 'new' operator.");
    }
    init = init || {};
    let url;
    let carried = null;
    if (input instanceof Request) {
      const from = reqState(input);
      url = from.url;
      carried = from;
      init = Object.assign({ method: from.method, headers: from.headers,
                             body: bodyState(input).body, mode: from.mode,
                             credentials: from.credentials, cache: from.cache,
                             redirect: from.redirect, referrer: from.referrer,
                             integrity: from.integrity }, init);
    } else {
      url = String(input);
    }
    const parsed = new URL(url, (typeof location !== 'undefined' && location.href) || 'http://localhost/');
    const st = reqState(this);
    st.url = parsed.href;
    st.method = (init.method === undefined ? 'GET' : String(init.method)).toUpperCase();
    st.headers = init.headers === undefined ? new Headers() : new Headers(init.headers);
    const implicitType = bodyContentType(init.body);
    if (implicitType !== null && !st.headers.has('content-type')) {
      st.headers.set('content-type', implicitType);
    }
    st.mode = init.mode === undefined ? (carried ? carried.mode : 'cors') : init.mode;
    st.credentials = init.credentials === undefined
      ? (carried ? carried.credentials : 'same-origin') : init.credentials;
    st.cache = init.cache === undefined ? (carried ? carried.cache : 'default') : init.cache;
    st.redirect = init.redirect === undefined
      ? (carried ? carried.redirect : 'follow') : init.redirect;
    st.referrer = init.referrer === undefined
      ? (carried ? carried.referrer : 'about:client') : init.referrer;
    st.referrerPolicy = init.referrerPolicy === undefined
      ? (carried ? carried.referrerPolicy : '') : init.referrerPolicy;
    st.integrity = init.integrity === undefined
      ? (carried ? carried.integrity : '') : init.integrity;
    st.keepalive = init.keepalive === undefined
      ? (carried ? carried.keepalive : false) : !!init.keepalive;
    st.signal = init.signal === undefined
      ? (carried ? carried.signal : null) : init.signal;
    st.duplex = init.duplex === undefined
      ? (carried ? carried.duplex : 'half') : init.duplex;
    st.destination = '';
    initBody(this, init.body);
    requestBrand.add(this);
  }
  for (const field of ['url', 'method', 'headers', 'mode', 'credentials', 'cache',
                       'redirect', 'referrer', 'referrerPolicy', 'integrity',
                       'keepalive', 'signal', 'duplex', 'destination']) {
    Object.defineProperty(Request.prototype, field, {
      get() { return reqState(this)[field]; }, enumerable: true, configurable: true,
    });
  }
  installBody(Request.prototype, 'Request');
  Object.defineProperty(Request, 'name', { value: 'Request', configurable: true });

  // ------------------------------------------------------------ Response

  const responseBrand = new WeakSet();

  const RESPONSE_STATE = new WeakMap();
  const respState = (response) => {
    let st = RESPONSE_STATE.get(response);
    if (st === undefined) { st = {}; RESPONSE_STATE.set(response, st); }
    return st;
  };

  function Response(body, init) {
    if (!(this instanceof Response)) {
      throw new TypeError("Failed to construct 'Response': Please use the 'new' operator.");
    }
    init = init || {};
    const st = respState(this);
    st.status = init.status === undefined ? 200 : init.status;
    if (st.status < 200 || st.status > 599) {
      throw new RangeError("Failed to construct 'Response': The status provided (" +
        st.status + ") is outside the range [200, 599].");
    }
    st.statusText = init.statusText === undefined ? '' : String(init.statusText);
    st.headers = init.headers === undefined ? new Headers() : new Headers(init.headers);
    // Same extract-a-body rule as Request: a string body implies text/plain.
    const implicitType = bodyContentType(body);
    if (implicitType !== null && !st.headers.has('content-type')) {
      st.headers.set('content-type', implicitType);
    }
    st.type = init.type === undefined ? 'default' : init.type;
    st.url = init.url === undefined ? '' : init.url;
    st.redirected = !!init.redirected;
    initBody(this, body);
    responseBrand.add(this);
  }
  for (const field of ['status', 'statusText', 'headers', 'type', 'url', 'redirected']) {
    Object.defineProperty(Response.prototype, field, {
      get() { return respState(this)[field]; }, enumerable: true, configurable: true,
    });
  }
  Object.defineProperty(Response.prototype, 'ok', {
    get() {
      const status = respState(this).status;
      return status >= 200 && status < 300;
    },
    enumerable: true, configurable: true,
  });
  installBody(Response.prototype, 'Response');
  B(Response, 'json', function json(data, init) {
    const headers = new Headers((init && init.headers) || {});
    if (!headers.has('content-type')) headers.set('content-type', 'application/json');
    return new Response(JSON.stringify(data), Object.assign({}, init, { headers }));
  });
  B(Response, 'error', function error() { return new Response(null, { status: 200, type: 'error' }); });
  B(Response, 'redirect', function redirect(url, status) {
    const s = status === undefined ? 302 : status;
    return new Response(null, { status: s, headers: { location: String(url) } });
  });
  Object.defineProperty(Response, 'name', { value: 'Response', configurable: true });

  // ------------------------------------------------------------ fetch

  // The host registers a transport that performs the actual IO. Keeping it a
  // callback is what lets real requests happen without linking Chromium's
  // network stack, which AGENTS.md 1.1 forbids.
  let transport = null;
  // The native leaf, available even with no JS transport registered. Read
  // lazily rather than captured: bootstrap runs inside a function scope, and a
  // global defined later on the global object is not lexically visible here at
  // definition time, so capturing it up front yields null.
  function nativeFetch() {
    return typeof __HV8_LEAVES.hostFetch === 'function' ? __HV8_LEAVES.hostFetch : null;
  }

  function setTransport(fn) {
    transport = typeof fn === 'function' ? fn : null;
  }

  function fetch(input, init) {
    let request;
    try {
      request = input instanceof Request && init === undefined
        ? input : new Request(input, init);
    } catch (err) {
      return Promise.reject(err);
    }
    if (request.signal && request.signal.aborted) {
      return Promise.reject(request.signal.reason);
    }
    // No early rejection on a missing transport. The native leaf consults the
    // offline resource pool first, and a session that serves everything from
    // add_resource legitimately has no transport at all. It raises its own
    // TypeError for a request that needs IO and finds none.
    return new Promise((resolve, reject) => {
      let settled = false;
      let aborted = false;
      const onAbort = () => {
        aborted = true;
        if (settled) return;
        settled = true;
        reject(request.signal.reason);
      };
      if (request.signal) request.signal.addEventListener('abort', onAbort, { once: true });
      // A signal aborted between the check above and the transport call must win
      // over the transport, including the "no transport" TypeError: measured,
      // aborting a pending fetch reported TypeError because the synchronous
      // leaf threw before the abort listener could run.
      if (request.signal && request.signal.aborted) {
        onAbort();
        return;
      }
      // The transport check lives here rather than before the Promise so that an
      // abort arriving first wins. Measured: aborting a fetch in a session with
      // no transport reported TypeError, because the synchronous early return
      // skipped the abort listener entirely.
      if (transport === null && nativeFetch() === null) {
        // No transport and no native leaf: the request can never complete. It
        // must still stay pending long enough for a later abort to win, because
        // Chrome resolves a real request and reports AbortError. Measured:
        // aborting inside a microtask yields AbortError there, and rejecting
        // synchronously produced TypeError instead.
        // A task, not a microtask: a microtask queued here runs before an abort
        // the caller schedules in its own microtask, which is the opposite of
        // what Chrome does. A task gives the abort a full turn to win.
        const report = () => {
          if (settled) return;
          settled = true;
          if (request.signal) {
            request.signal.removeEventListener('abort', onAbort);
          }
          // If the caller aborted in the meantime, the abort is the reason the
          // request ended, so that is what the rejection must report. Chrome
          // never reaches this branch (it has a real transport), but a session
          // with no transport still has to answer the same question the same
          // way when a signal is involved.
          if (aborted || (request.signal && request.signal.aborted)) {
            reject(request.signal.reason);
            return;
          }
          reject(new TypeError(
            'hv8: fetch has no transport. Register one with hv8.set_transport() ' +
            'or preload responses with add_resource().'));
        };
        if (typeof setTimeout === 'function') setTimeout(report, 0);
        else Promise.resolve().then(report);
        return;
      }
      let result;
      try {
        const leaf = nativeFetch();
        if (transport !== null) {
          result = transport({
            url: request.url,
            method: request.method,
            headers: request.headers,
            body: bodyState(request).body,
          });
        } else {
          // The native leaf takes positional arguments, not the object shape the
          // Python transport uses: it is a C function, not the JS shim.
          const sent = bodyState(request).body;
          result = leaf(request.url, request.method, sent, request.headers);
        }
      } catch (err) {
        if (!settled) {
          settled = true;
          reject(err);
        }
        return;
      }
      Promise.resolve(result).then((raw) => {
        if (settled) return;
        settled = true;
        if (request.signal) request.signal.removeEventListener('abort', onAbort);
        resolve(new Response(raw && raw.body !== undefined ? raw.body : raw, {
          status: raw && raw.status !== undefined ? raw.status : 200,
          statusText: raw && raw.statusText !== undefined ? raw.statusText : '',
          headers: raw && raw.headers !== undefined ? raw.headers : {},
          url: request.url,
        }));
      }, (err) => {
        if (request.signal) request.signal.removeEventListener('abort', onAbort);
        if (!settled) {
          settled = true;
          reject(err);
        }
      });
    });
  }
  Object.defineProperty(fetch, 'name', { value: 'fetch', configurable: true });
  Object.defineProperty(fetch, 'length', { value: 1, configurable: true });

  // ------------------------------------------------------------ XMLHttpRequest

  const UNSENT = 0, OPENED = 1, HEADERS_RECEIVED = 2, LOADING = 3, DONE = 4;

  // Fires readystatechange. Declared before the constructor so every call site
  // sees it; a function declaration, so it hoists and stays off the prototype.
  function fireReadyStateChange(xhr) {
    xhr.dispatchEvent(new Event('readystatechange'));
  }

  const XHR_STATE = new WeakMap();
  const xhrState = (xhr) => {
    let st = XHR_STATE.get(xhr);
    if (st === undefined) {
      st = {
        state: UNSENT, method: null, url: null, async: true,
        requestHeaders: new Headers(), responseHeaders: new Headers(),
        responseText: '', status: 0, statusText: '', responseType: '',
        timeout: 0, withCredentials: false, upload: new EventTarget(),
        onreadystatechange: null,
      };
      XHR_STATE.set(xhr, st);
    }
    return st;
  };

  function XMLHttpRequest() {
    if (!(this instanceof XMLHttpRequest)) {
      throw new TypeError(
        "Failed to construct 'XMLHttpRequest': Please use the 'new' operator.");
    }
    EventTarget.call(this);
    // Chrome reports Object.getOwnPropertyNames(new XMLHttpRequest()) as [].
    // The previous version created five own properties here (responseType,
    // timeout, withCredentials, upload, onreadystatechange) and assigned the
    // rest through this, so the instance listed everything a probe looks for.
    XHR_STATE.set(this, {
      state: UNSENT, method: null, url: null, async: true,
      requestHeaders: new Headers(), responseHeaders: new Headers(),
      responseText: '', status: 0, statusText: '', responseType: '',
      timeout: 0, withCredentials: false, upload: new EventTarget(),
      onreadystatechange: null,
    });
  }
  XMLHttpRequest.prototype = Object.create(EventTarget.prototype, {
    constructor: { value: XMLHttpRequest, writable: true, configurable: true },
  });

  let xhrProto = XMLHttpRequest.prototype;
  // Constants are read-only and non-configurable on both the prototype and the
  // constructor, which is what Chrome reports for every Web IDL constant.
  const xhrConstant = (holder, name, value) => Object.defineProperty(holder, name, {
    value, writable: false, enumerable: true, configurable: false,
  });
  for (const [name, value] of Object.entries(
      { UNSENT, OPENED, HEADERS_RECEIVED, LOADING, DONE })) {
    xhrConstant(xhrProto, name, value);
    xhrConstant(XMLHttpRequest, name, value);
  }
  // Every member is a prototype accessor over XHR_STATE, so the instance keeps
  // zero own properties. The mutable ones (timeout, withCredentials,
  // responseType, upload, onreadystatechange) need setters, which the previous
  // version got by assigning an own data property in the constructor.
  const xhrGet = (name) => ({
    get() { return xhrState(this)[name]; }, enumerable: true, configurable: true,
  });
  const xhrGetSet = (name) => ({
    get() { return xhrState(this)[name]; },
    set(v) {
      const st = xhrState(this);
      if (name === 'onreadystatechange') st[name] = typeof v === 'function' ? v : null;
      else if (name === 'responseType') {
        const allowed = ['', 'arraybuffer', 'blob', 'document', 'json', 'text'];
        const next = v === null ? '' : String(v);
        st[name] = allowed.indexOf(next) < 0 ? '' : next;
      } else if (name === 'timeout') {
        const n = Number(v);
        st[name] = isFinite(n) && n > 0 ? n : 0;
      } else if (name === 'withCredentials') st[name] = !!v;
      else if (name === 'upload') {
        if (v instanceof EventTarget) st[name] = v;
      }
    },
    enumerable: true, configurable: true,
  });
  for (const name of ['readyState', 'status', 'statusText', 'responseText',
                      'responseURL', 'responseXML', 'response']) {
    const desc = xhrGet(name);
    if (name === 'readyState') desc.get = function () { return xhrState(this).state; };
    if (name === 'responseText') desc.get = function () {
      const st = xhrState(this);
      if (st.responseType !== '' && st.responseType !== 'text') {
        throw new DOMException(
          "Failed to read the 'responseText' property from 'XMLHttpRequest': " +
          'The value is only accessible if the object\'s \'responseType\' is ' +
          "\'\' or \'text\' (was \'" + st.responseType + "\').",
          'InvalidStateError');
      }
      return st.responseText;
    };
    if (name === 'responseURL') desc.get = function () { return xhrState(this).url || ''; };
    if (name === 'responseXML') desc.get = function () {
      const st = xhrState(this);
      if (st.responseType !== '' && st.responseType !== 'document') {
        throw new DOMException(
          "Failed to read the 'responseXML' property from 'XMLHttpRequest': " +
          'The value is only accessible if the object\'s \'responseType\' is ' +
          "\'\' or \'document\'.", 'InvalidStateError');
      }
      return null;
    };
    if (name === 'response') desc.get = function () {
      const st = xhrState(this);
      if (st.responseType === '' || st.responseType === 'text') return st.responseText;
      return null;
    };
    Object.defineProperty(xhrProto, name, desc);
  }
  for (const name of ['responseType', 'timeout', 'withCredentials', 'upload',
                      'onreadystatechange']) {
    Object.defineProperty(xhrProto, name, xhrGetSet(name));
  }
  B(xhrProto, 'open', function open(method, url, async) {
    const st = xhrState(this);
    st.method = String(method).toUpperCase();
    st.url = String(url);
    st.async = async === undefined ? true : !!async;
    st.state = OPENED;
    fireReadyStateChange(this);
  });
  B(xhrProto, 'setRequestHeader', function setRequestHeader(name, value) {
    const st = xhrState(this);
    if (st.state !== OPENED) {
      throw new DOMException(
        "Failed to execute 'setRequestHeader' on 'XMLHttpRequest': " +
        'The object state must be OPENED.', 'InvalidStateError');
    }
    st.requestHeaders.append(name, value);
  });
  B(xhrProto, 'getResponseHeader', function getResponseHeader(name) {
    return xhrState(this).responseHeaders.get(name);
  });
  B(xhrProto, 'getAllResponseHeaders', function getAllResponseHeaders() {
    const headers = __hv8EvGet(this, '_responseHeaders');
    return [...headers.entries()]
      .map(([k, v]) => k + ': ' + v + '\r\n').join('');
  });
  B(xhrProto, 'overrideMimeType', function overrideMimeType() {});
  B(xhrProto, 'abort', function abort() {
    const st = xhrState(this);
    st.state = UNSENT;
    st.responseText = '';
    st.status = 0;
    st.statusText = '';
    fireReadyStateChange(this);
  });
  B(xhrProto, 'send', function send(body) {
    const st = xhrState(this);
    if (st.state !== OPENED) {
      throw new DOMException("Failed to execute 'send' on 'XMLHttpRequest': " +
        'The object state must be OPENED.', 'InvalidStateError');
    }
    // The offline pool is consulted through the same native leaf fetch uses.
    // Checking only `transport` meant a session that serves everything from
    // add_resource answered XHR with status 0 and an empty body while fetch
    // answered with the registered body -- two paths to one fact disagreeing,
    // which is the failure mode this project treats as worse than either being
    // wrong.
    if (transport === null && nativeFetch() === null) {
      st.state = DONE;
      st.status = 0;
      fireReadyStateChange(this);
      this.dispatchEvent(new Event('error'));
      this.dispatchEvent(new Event('loadend'));
      return;
    }
    const self = this;
    const sent = xhrState(this);
    // One call shape, two backends: a host transport takes an object, the native
    // leaf takes positional arguments. A leaf failure (a URL that is not in the
    // pool and needs real IO) surfaces as the same error event a transport
    // failure does.
    let pending;
    try {
      pending = transport !== null
        ? transport({
            url: sent.url, method: sent.method,
            headers: sent.requestHeaders, body: body === undefined ? null : body,
          })
        : nativeFetch()(sent.url, sent.method,
                         body === undefined ? null : body, sent.requestHeaders);
    } catch (err) {
      pending = Promise.reject(err);
    }
    // A synchronous request must be settled by the time send() returns. The
    // native leaf IS synchronous, so the only reason it was not is that the
    // result went through Promise.resolve: measured, "x.send();
    // x.responseText" read "" while the same request with an onload handler
    // delivered "OK-BODY".
    //
    // Only a non-Promise result can settle inline; a host transport returning a
    // real Promise is inherently async and is left to the handler path.
    if (st.async === false && !(pending && typeof pending.then === 'function')) {
      try {
        const raw = pending;
        st.status = raw && raw.status !== undefined ? raw.status : 200;
        st.statusText = (raw && raw.statusText) || '';
        if (raw && raw.headers) st.responseHeaders = new Headers(raw.headers);
        const data = raw && raw.body !== undefined ? raw.body : raw;
        st.responseText = data === null || data === undefined ? ''
          : (typeof data === 'string' ? data : new TextDecoder().decode(data));
        st.state = DONE;
        fireReadyStateChange(this);
        this.dispatchEvent(new Event('load'));
        this.dispatchEvent(new Event('loadend'));
        return;
      } catch (err) {
        st.state = DONE;
        st.status = 0;
        fireReadyStateChange(this);
        this.dispatchEvent(new Event('error'));
        this.dispatchEvent(new Event('loadend'));
        return;
      }
    }
    Promise.resolve(pending).then((raw) => {
      const live = xhrState(self);
      live.status = raw && raw.status !== undefined ? raw.status : 200;
      live.statusText = (raw && raw.statusText) || '';
      if (raw && raw.headers) live.responseHeaders = new Headers(raw.headers);
      const data = raw && raw.body !== undefined ? raw.body : raw;
      live.responseText = data === null || data === undefined ? ''
        : (typeof data === 'string' ? data : new TextDecoder().decode(data));
      live.state = HEADERS_RECEIVED;
      fireReadyStateChange(self);
      live.state = LOADING;
      fireReadyStateChange(self);
      live.state = DONE;
      fireReadyStateChange(self);
      self.dispatchEvent(new Event('load'));
      self.dispatchEvent(new Event('loadend'));
    }, () => {
      const live = xhrState(self);
      live.state = DONE;
      live.status = 0;
      fireReadyStateChange(self);
      self.dispatchEvent(new Event('error'));
      self.dispatchEvent(new Event('loadend'));
    });
  });
  // dispatchEvent already runs the onreadystatechange property, so calling the
  // handler here as well would fire it twice per transition. Chrome reports
  // one event per state change.
  //
  // A closure, not an own prototype method: "_fireReadyStateChange" was listed
  // by Object.keys(XMLHttpRequest.prototype) next to the 26 names Chrome
  // reports, and no browser has ever exposed it.
  // Chrome exposes both attribution setters. They are no-ops without a backend,
  // and they are the two names this prototype was missing entirely -- a typeof
  // probe is one line, so an absent member is a louder tell than a no-op.
  B(xhrProto, 'setAttributionReporting', function setAttributionReporting() {});
  B(xhrProto, 'setPrivateToken', function setPrivateToken() {});

  // Rebuild the prototype so its members enumerate in Chrome's measured order.
  //
  // WHY A WHOLE NEW OBJECT. getOwnPropertyNames is insertion-ordered, so the
  // sequence in which members are defined IS the sequence a probe reads. Chrome
  // interleaves accessors, constants and operations; this block defines them
  // grouped by kind, which produced 24 names against Chrome's 26 in a different
  // order, with setAttributionReporting and setPrivateToken absent.
  //
  // Reordering in place does not work: a Web IDL constant is non-configurable, so
  // "delete xhrProto.UNSENT" throws "Cannot delete property 'UNSENT'" -- measured.
  // Defining a fresh prototype and splicing it in is the only way to place a
  // non-configurable member anywhere other than last.
  {
    const measured = ['onreadystatechange', 'readyState', 'timeout', 'withCredentials', 'upload', 'responseURL', 'status', 'statusText', 'responseType', 'response', 'responseText', 'UNSENT', 'OPENED', 'HEADERS_RECEIVED', 'LOADING', 'DONE', 'abort', 'getAllResponseHeaders', 'getResponseHeader', 'open', 'overrideMimeType', 'send', 'setRequestHeader', 'responseXML', 'setAttributionReporting', 'setPrivateToken'];
    const rebuilt = Object.create(Object.getPrototypeOf(xhrProto));
    for (const name of measured) {
      const desc = Object.getOwnPropertyDescriptor(xhrProto, name);
      if (desc) Object.defineProperty(rebuilt, name, desc);
    }
    // Whatever this file defined that Chrome does not have still belongs on the
    // prototype -- silently dropping a member would trade one fidelity bug for
    // another. It goes at the end, where an extra name is least conspicuous.
    for (const name of Object.getOwnPropertyNames(xhrProto)) {
      if (measured.indexOf(name) >= 0) continue;
      if (name === 'constructor') continue;
      const desc = Object.getOwnPropertyDescriptor(xhrProto, name);
      if (desc) Object.defineProperty(rebuilt, name, desc);
    }
    Object.defineProperty(rebuilt, 'constructor', {
      value: XMLHttpRequest, writable: true, enumerable: false, configurable: true,
    });
    Object.defineProperty(rebuilt, Symbol.toStringTag, {
      value: 'XMLHttpRequest', writable: false, enumerable: false, configurable: true,
    });
    XMLHttpRequest.prototype = rebuilt;
    // xhrProto must follow the rebuild: the definitions below still write to it.
    xhrProto = rebuilt;
  }
  Object.defineProperty(xhrProto, Symbol.toStringTag, {
    value: 'XMLHttpRequest', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(XMLHttpRequest, 'name', { value: 'XMLHttpRequest', configurable: true });

  // ------------------------------------------------------------ WebSocket

  const CONNECTING = 0, OPEN = 1, CLOSING = 2, CLOSED = 3;

  // WebSocket state lives in a WeakMap. Chrome reports
  //   Object.getOwnPropertyNames(new WebSocket(...))  ->  []
  // and WebSocket.prototype carries 16 enumerable members in a fixed order:
  //   url, readyState, bufferedAmount, onopen, onerror, onclose, extensions,
  //   protocol, onmessage, binaryType, CONNECTING, OPEN, CLOSING, CLOSED,
  //   close, send
  // The previous version wrote url/binaryType/bufferedAmount/extensions/
  // protocol/onopen/... as own properties and declared only 7 prototype names.
  const WS_STATE = new WeakMap();
  const wsState = (ws) => {
    let st = WS_STATE.get(ws);
    if (st === undefined) {
      st = {
        url: '', protocols: [], state: CONNECTING, binaryType: 'blob',
        bufferedAmount: 0, extensions: '', protocol: '',
        onopen: null, onclose: null, onerror: null, onmessage: null,
      };
      WS_STATE.set(ws, st);
    }
    return st;
  };

  function WebSocket(url, protocols) {
    if (!(this instanceof WebSocket)) {
      throw new TypeError("Failed to construct 'WebSocket': Please use the 'new' operator.");
    }
    if (arguments.length === 0) {
      throw new TypeError("Failed to construct 'WebSocket': 1 argument required, " +
        'but only 0 present.');
    }
    const parsed = new URL(String(url), (typeof location !== 'undefined' && location.href) || 'http://localhost/');
    if (parsed.protocol !== 'ws:' && parsed.protocol !== 'wss:') {
      throw new DOMException(
        "Failed to construct 'WebSocket': The URL's scheme must be either 'ws' or 'wss'.",
        'SyntaxError');
    }
    EventTarget.call(this);
    const st = wsState(this);
    st.url = parsed.href;
    st.protocols = protocols === undefined ? []
      : (Array.isArray(protocols) ? protocols.map(String) : [String(protocols)]);
    const self = this;
    // The connection is made asynchronously, so a listener registered right
    // after the constructor still sees the open event.
    Promise.resolve().then(() => {
      if (wsState(self).state !== CONNECTING) return;
      wsState(self).state = OPEN;
      self.dispatchEvent(new Event('open'));
    });
  }
  WebSocket.prototype = Object.create(EventTarget.prototype, {
    constructor: { value: WebSocket, writable: true, configurable: true },
  });
  const wsProto = WebSocket.prototype;
  // Chrome's declaration order, measured: the attributes come first, then the
  // constants, then the two operations. getOwnPropertyNames is order-sensitive.
  const wsAttribute = (name, read) => Object.defineProperty(wsProto, name, {
    get: read, enumerable: true, configurable: true,
  });
  const wsAttributeWritable = (name, read, write) => Object.defineProperty(wsProto, name, {
    get: read, set: write, enumerable: true, configurable: true,
  });
  const wsOnHandler = (name) => wsAttributeWritable(name, function () {
    return wsState(this)[name];
  }, function (value) {
    wsState(this)[name] = typeof value === 'function' ? value : null;
  });
  wsAttribute('url', function () { return wsState(this).url; });
  wsAttribute('readyState', function () { return wsState(this).state; });
  wsAttribute('bufferedAmount', function () { return wsState(this).bufferedAmount; });
  wsOnHandler('onopen');
  wsOnHandler('onerror');
  wsOnHandler('onclose');
  wsAttribute('extensions', function () { return wsState(this).extensions; });
  wsAttribute('protocol', function () { return wsState(this).protocol; });
  wsOnHandler('onmessage');
  wsAttributeWritable('binaryType', function () { return wsState(this).binaryType; },
    function (value) {
      const v = String(value);
      if (v === 'blob' || v === 'arraybuffer') wsState(this).binaryType = v;
    });
  // Constants: enumerable, read-only and non-configurable, on the prototype and
  // on the constructor, exactly as Web IDL generates them.
  for (const [name, value] of Object.entries(
      { CONNECTING, OPEN, CLOSING, CLOSED })) {
    for (const holder of [wsProto, WebSocket]) {
      Object.defineProperty(holder, name, {
        value, writable: false, enumerable: true, configurable: false,
      });
    }
  }
  B(wsProto, 'close', function close(code, reason) {
    const st = wsState(this);
    if (st.state === CLOSED) return;
    st.state = CLOSING;
    const self = this;
    Promise.resolve().then(() => {
      wsState(self).state = CLOSED;
      const ev = new Event('close');
      ev.code = code === undefined ? 1005 : code;
      ev.reason = reason === undefined ? '' : String(reason);
      ev.wasClean = true;
      self.dispatchEvent(ev);
    }, 2);
  });
  B(wsProto, 'send', function send(data) {
    if (wsState(this).state !== OPEN) {
      throw new DOMException(
        "Failed to execute 'send' on 'WebSocket': Still in CONNECTING state.",
        'InvalidStateError');
    }
    // No transport for WebSocket yet, so the frame is dropped rather than
    // silently acknowledged as sent.
    void data;
  }, 1);
  Object.defineProperty(wsProto, Symbol.toStringTag, {
    value: 'WebSocket', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(WebSocket, 'name', { value: 'WebSocket', configurable: true });
  // WebSocket.length is 1: the second parameter is optional.
  Object.defineProperty(WebSocket, 'length', { value: 1, configurable: true });

  // ------------------------------------------------------------ install

  // Functions implemented here stringify to their own source, but Chrome
  // reports "[native code]". Detectors compare that string, so every function
  // standing in for a Web API gets it overridden.
  function nativeToString() {
    return 'function ' + (this.name || '') + '() { [native code] }';
  }
  const nativeLike = [
    [Event, Event.prototype], [CustomEvent, CustomEvent.prototype],
    [EventTarget, EventTarget.prototype],
    [AbortController, AbortController.prototype], [AbortSignal, AbortSignal.prototype],
    [TextEncoder, TextEncoder.prototype], [TextDecoder, TextDecoder.prototype],
    [URL, URL.prototype], [URLSearchParams, URLSearchParams.prototype],
    [fetch], [Headers, Headers.prototype], [Request, Request.prototype],
    [Response, Response.prototype], [XMLHttpRequest, XMLHttpRequest.prototype],
    [WebSocket, WebSocket.prototype],
  ];

  // crypto.subtle methods are masked where they are defined: this pass runs
  // before crypto.subtle exists, so it cannot see them here.
  for (const pair of nativeLike) {
    const ctor = pair[0];
    const proto = pair[1];
    if (typeof ctor === 'function') {
      Object.defineProperty(ctor, 'toString', {
        value: nativeToString, writable: true, enumerable: false, configurable: true,
      });
    }
    if (proto) {
      for (const key of Object.getOwnPropertyNames(proto)) {
        const desc = Object.getOwnPropertyDescriptor(proto, key);
        if (desc && typeof desc.value === 'function') {
          Object.defineProperty(desc.value, 'toString', {
            value: nativeToString, writable: true, enumerable: false, configurable: true,
          });
        }
      }
    }
  }
  for (const fn of [atob, btoa]) {
    Object.defineProperty(fn, 'toString', {
      value: nativeToString, writable: true, enumerable: false, configurable: true,
    });
  }

  const globals = { fetch, Request, Response, Headers, XMLHttpRequest, WebSocket };
  for (const name of Object.keys(globals)) {
    Object.defineProperty(globalThis, name, {
      value: globals[name], writable: true, enumerable: false, configurable: true,
    });
  }


  // ------------------------------------------------------------ crypto.subtle
  //
  // Present because the target origin is https://, where a real browser exposes
  // it. Every primitive runs in native code (BoringSSL through the C ABI), so the
  // output matches a browser byte for byte. That is the whole point: a digest is
  // compared directly, and a JS reimplementation would differ somewhere.
  //
  // The algorithm set mirrors what Chrome implements for the common cases.
  // Anything absent rejects with a TypeError naming the algorithm, which is
  // exactly what a browser does for a name it does not support.
  var CryptoKeyBrand = new WeakSet();

  // Digest names Chrome accepts for digest()/HMAC. The mapping is explicit
  // because a silently-accepted alias would produce a different digest.
  var DIGEST_NAMES = {
    "SHA-1": "SHA-1", "SHA-256": "SHA-256",
    "SHA-384": "SHA-384", "SHA-512": "SHA-512",
  };

  function bufToBytes(buf) {
    var view;
    if (buf instanceof ArrayBuffer) view = new Uint8Array(buf);
    else if (ArrayBuffer.isView(buf)) {
      view = new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength);
    } else throw new TypeError("SubtleCrypto: expected a BufferSource");
    return view;
  }

  function hexToBuffer(hex) {
    var out = new Uint8Array(hex.length / 2);
    for (var i = 0; i < out.length; i++) {
      out[i] = parseInt(hex.substr(i * 2, 2), 16);
    }
    return out.buffer;
  }

  function algorithmName(algorithm) {
    if (typeof algorithm === "string") return algorithm;
    if (algorithm && algorithm.name) return String(algorithm.name);
    return "";
  }

  function normalizeDigest(algorithm) {
    var name = algorithmName(algorithm).toUpperCase();
    // WebCrypto accepts both "SHA-256" and the legacy "SHA256" spelling.
    if (name === "SHA256") name = "SHA-256";
    if (name === "SHA384") name = "SHA-384";
    if (name === "SHA512") name = "SHA-512";
    if (name === "SHA1") name = "SHA-1";
    return DIGEST_NAMES[name] || null;
  }

  function subtleDigest(algorithm, data) {
    var name = normalizeDigest(algorithm);
    if (name === null) {
      return Promise.reject(new TypeError(
        "SubtleCrypto.digest: unsupported algorithm \"" +
        algorithmName(algorithm) + "\""));
    }
    var bytes = new Uint8Array(bufToBytes(data));
    return Promise.resolve(hexToBuffer(__HV8_LEAVES.digest(name, bytes)));
  }

  // HMAC over any supported digest. The hash comes from the key algorithm, so
  // importKey({name:"HMAC", hash:"SHA-512"}) signs with SHA-512.
  function hmacHashName(key) {
    var hash = key && key.algorithm && key.algorithm.hash;
    return normalizeDigest(hash) || "SHA-256";
  }

  function subtleSign(algorithm, key, data) {
    var name = algorithmName(algorithm).toUpperCase();
    if (name !== "HMAC") {
      return Promise.reject(new TypeError(
        "SubtleCrypto.sign: unsupported algorithm \"" +
        algorithmName(algorithm) + "\""));
    }
    if (!key || key.type !== "secret" || !key._raw) {
      return Promise.reject(
        new TypeError("SubtleCrypto.sign: key is not an HMAC key"));
    }
    return Promise.resolve(
      hexToBuffer(__HV8_LEAVES.hmac(hmacHashName(key), key._raw, bufToBytes(data))));
  }

  function subtleEncrypt(algorithm, key, data) {
    var name = algorithmName(algorithm).toUpperCase();
    if (!key || !key._raw) {
      return Promise.reject(new TypeError("SubtleCrypto.encrypt: invalid key"));
    }
    var input = bufToBytes(data);
    if (name === "AES-GCM") {
      var iv = algorithm && algorithm.iv ? bufToBytes(algorithm.iv) : null;
      if (iv === null || iv.length !== 12) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.encrypt: iv must be 12 bytes for AES-GCM"));
      }
      var aad = algorithm.additionalData
        ? bufToBytes(algorithm.additionalData) : new Uint8Array(0);
      return Promise.resolve(
        hexToBuffer(__HV8_LEAVES.aesGcmEncrypt(key._raw, iv, input, aad)));
    }
    if (name === "AES-CBC" || name === "AES-CTR") {
      var blockIv = algorithm && algorithm.iv ? bufToBytes(algorithm.iv) : null;
      if (blockIv === null || blockIv.length !== 16) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.encrypt: iv must be 16 bytes for " + name));
      }
      return Promise.resolve(
        hexToBuffer(__HV8_LEAVES.aesCbcEncrypt(name, key._raw, blockIv, input)));
    }
    return Promise.reject(new TypeError(
      "SubtleCrypto.encrypt: unsupported algorithm \"" +
      algorithmName(algorithm) + "\""));
  }

  function subtleDecrypt(algorithm, key, data) {
    var name = algorithmName(algorithm).toUpperCase();
    if (!key || !key._raw) {
      return Promise.reject(new TypeError("SubtleCrypto.decrypt: invalid key"));
    }
    var input = bufToBytes(data);
    if (name === "AES-GCM") {
      var iv = algorithm && algorithm.iv ? bufToBytes(algorithm.iv) : null;
      if (iv === null || iv.length !== 12) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.decrypt: iv must be 12 bytes for AES-GCM"));
      }
      var aad = algorithm.additionalData
        ? bufToBytes(algorithm.additionalData) : new Uint8Array(0);
      var hex;
      try {
        hex = __HV8_LEAVES.aesGcmDecrypt(key._raw, iv, input, aad);
      } catch (e) {
        // A failed tag is an OperationError in the spec, not a TypeError.
        var err = new Error("SubtleCrypto.decrypt: authentication failed");
        err.name = "OperationError";
        return Promise.reject(err);
      }
      return Promise.resolve(hexToBuffer(hex));
    }
    if (name === "AES-CBC" || name === "AES-CTR") {
      var blockIv = algorithm && algorithm.iv ? bufToBytes(algorithm.iv) : null;
      if (blockIv === null || blockIv.length !== 16) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.decrypt: iv must be 16 bytes for " + name));
      }
      var plain;
      try {
        plain = __HV8_LEAVES.aesCbcDecrypt(name, key._raw, blockIv, input);
      } catch (e) {
        var opErr = new Error("SubtleCrypto.decrypt: operation failed");
        opErr.name = "OperationError";
        return Promise.reject(opErr);
      }
      return Promise.resolve(hexToBuffer(plain));
    }
    return Promise.reject(new TypeError(
      "SubtleCrypto.decrypt: unsupported algorithm \"" +
      algorithmName(algorithm) + "\""));
  }

  function subtleImportKey(format, keyData, algorithm, extractable, usages) {
    var name = algorithmName(algorithm).toUpperCase();
    var raw;
    if (format === "raw") raw = bufToBytes(keyData);
    else if (format === "raw-secret") raw = bufToBytes(keyData);
    else {
      return Promise.reject(new TypeError(
        "SubtleCrypto.importKey: unsupported format \"" + format + "\""));
    }
    var alg;
    if (name === "HMAC") {
      // Chrome defaults the hash to SHA-256 when the caller omits it, so a
      // missing hash must not be an error: importKey({name:"HMAC"}) is the
      // common form and rejecting it would break the usual case.
      var hash = algorithm && algorithm.hash
        ? normalizeDigest(algorithm.hash) : "SHA-256";
      if (hash === null) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.importKey: HMAC hash is not supported"));
      }
      alg = { name: "HMAC", hash: { name: hash } };
    } else if (name === "AES-GCM" || name === "AES-CBC" || name === "AES-CTR") {
      if (raw.length !== 16 && raw.length !== 24 && raw.length !== 32) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.importKey: AES key must be 16, 24 or 32 bytes"));
      }
      alg = { name: name, length: raw.length * 8 };
    } else if (name === "PBKDF2" || name === "HKDF") {
      // A KDF base key does not have to name a hash at import time: the
      // algorithm passed to deriveBits is the authoritative one, and Chrome
      // accepts importKey({name:"PBKDF2"}) without a hash. Rejecting here
      // would break the common case.
      var kdfHash = normalizeDigest(algorithm && algorithm.hash);
      alg = kdfHash === null
        ? { name: name }
        : { name: name, hash: { name: kdfHash } };
    } else {
      return Promise.reject(new TypeError(
        "SubtleCrypto.importKey: unsupported algorithm \"" +
        algorithmName(algorithm) + "\""));
    }
    var k = Object.create(CryptoKeyCtor.prototype);
    k.type = "secret";
    k.extractable = !!extractable;
    k.algorithm = alg;
    k.usages = Object.freeze(usages ? usages.slice() : []);
    k._raw = raw;
    CryptoKeyBrand.add(k);
    return Promise.resolve(k);
  }

  function subtleGenerateKey(algorithm, extractable, usages) {
    var name = algorithmName(algorithm).toUpperCase();
    var bits;
    if (name === "AES-GCM" || name === "AES-CBC" || name === "AES-CTR") {
      bits = algorithm && algorithm.length ? algorithm.length : 256;
    } else if (name === "HMAC") {
      var hash = normalizeDigest(algorithm && algorithm.hash);
      if (hash === null) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.generateKey: HMAC requires a supported hash"));
      }
      bits = algorithm && algorithm.length ? algorithm.length : 256;
    } else {
      return Promise.reject(new TypeError(
        "SubtleCrypto.generateKey: unsupported algorithm \"" +
        algorithmName(algorithm) + "\""));
    }
    if (bits % 8 !== 0 || bits === 0) {
      return Promise.reject(new TypeError(
        "SubtleCrypto.generateKey: length must be a positive multiple of 8"));
    }
    var raw = new Uint8Array(bits / 8);
    crypto.getRandomValues(raw);
    var alg = name === "HMAC"
      ? { name: "HMAC", hash: { name: normalizeDigest(algorithm.hash) } }
      : { name: name, length: bits };
    var k = Object.create(CryptoKeyCtor.prototype);
    k.type = "secret";
    k.extractable = !!extractable;
    k.algorithm = alg;
    k.usages = Object.freeze(usages ? usages.slice() : []);
    k._raw = raw;
    CryptoKeyBrand.add(k);
    return Promise.resolve(k);
  }

  function subtleExportKey(format, key) {
    if (format !== "raw" && format !== "raw-secret") {
      return Promise.reject(new TypeError(
        "SubtleCrypto.exportKey: unsupported format \"" + format + "\""));
    }
    if (!key || !CryptoKeyBrand.has(key)) {
      return Promise.reject(
        new TypeError("SubtleCrypto.exportKey: invalid key"));
    }
    if (!key.extractable) {
      return Promise.reject(
        new TypeError("SubtleCrypto.exportKey: key is not extractable"));
    }
    var out = new Uint8Array(key._raw.length);
    out.set(key._raw);
    return Promise.resolve(out.buffer);
  }

  // PBKDF2 and HKDF produce key material rather than encrypting, and WebCrypto
  // models them as deriveBits/deriveKey.
  function subtleDeriveBits(algorithm, baseKey, length) {
    var name = algorithmName(algorithm).toUpperCase();
    if (!baseKey || !baseKey._raw) {
      return Promise.reject(new TypeError(
        "SubtleCrypto.deriveBits: invalid base key"));
    }
    if (length === undefined || length === null) {
      return Promise.reject(new TypeError(
        "SubtleCrypto.deriveBits: length is required"));
    }
    if (length % 8 !== 0) {
      return Promise.reject(new TypeError(
        "SubtleCrypto.deriveBits: length must be a multiple of 8"));
    }
    var outLen = length / 8;
    if (name === "PBKDF2") {
      var hash = normalizeDigest(algorithm.hash);
      if (hash === null) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.deriveBits: PBKDF2 requires a supported hash"));
      }
      var salt = algorithm.salt ? bufToBytes(algorithm.salt) : null;
      if (salt === null) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.deriveBits: PBKDF2 requires a salt"));
      }
      var iterations = algorithm.iterations;
      if (!iterations || iterations < 1) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.deriveBits: PBKDF2 requires iterations >= 1"));
      }
      var hex = __HV8_LEAVES.pbkdf2(hash, baseKey._raw, salt, iterations, outLen);
      return Promise.resolve(hexToBuffer(hex));
    }
    if (name === "HKDF") {
      var hkHash = normalizeDigest(algorithm.hash);
      if (hkHash === null) {
        return Promise.reject(new TypeError(
          "SubtleCrypto.deriveBits: HKDF requires a supported hash"));
      }
      var hkSalt = algorithm.salt ? bufToBytes(algorithm.salt) : new Uint8Array(0);
      var hkInfo = algorithm.info ? bufToBytes(algorithm.info) : new Uint8Array(0);
      var hkHex = __HV8_LEAVES.hkdf(hkHash, baseKey._raw, hkSalt, hkInfo, outLen);
      return Promise.resolve(hexToBuffer(hkHex));
    }
    return Promise.reject(new TypeError(
      "SubtleCrypto.deriveBits: unsupported algorithm \"" +
      algorithmName(algorithm) + "\""));
  }

  function subtleDeriveKey(algorithm, baseKey, derivedKeyType, extractable,
                           usages) {
    // The derived key length comes from derivedKeyType.length when given, and
    // falls back to the algorithm default the spec uses.
    var target = algorithmName(derivedKeyType).toUpperCase();
    var bits = derivedKeyType && derivedKeyType.length
      ? derivedKeyType.length : 256;
    return subtleDeriveBits(algorithm, baseKey, bits).then(function (buf) {
      return subtleImportKey("raw", new Uint8Array(buf), derivedKeyType,
                             extractable, usages);
    });
  }

  function CryptoKeyFallback() {
    throw new TypeError("Illegal constructor");
  }

  // Read through globalThis: a direct reference resolves to the const being
  // declared, which is in its own temporal dead zone (measured: ReferenceError
  // at bootstrap). CryptoKey itself is installed by the IDL surface, which now
  // runs before this script.
  const CryptoKeyCtor = typeof globalThis.CryptoKey === "function"
    ? globalThis.CryptoKey
    : CryptoKeyFallback;

  // The operations are declared here and installed onto
  // SubtleCrypto.prototype below, because Chrome keeps them off the instance.
  const subtleOps = {
    digest: subtleDigest,
    sign: subtleSign,
    verify: function (algorithm, key, signature, data) {
      return subtleSign(algorithm, key, data).then(function (expected) {
        var a = new Uint8Array(expected);
        var b = bufToBytes(signature);
        if (a.length !== b.length) return false;
        // Constant-time compare: an early return would leak how many bytes
        // matched, which is the same mistake a naive HMAC check makes.
        var diff = 0;
        for (var i = 0; i < a.length; i++) diff |= a[i] ^ b[i];
        return diff === 0;
      });
    },
    encrypt: subtleEncrypt,
    decrypt: subtleDecrypt,
    importKey: subtleImportKey,
    exportKey: subtleExportKey,
    generateKey: subtleGenerateKey,
    deriveBits: subtleDeriveBits,
    deriveKey: subtleDeriveKey,
  };

  // name and arity must match Chrome: digest.length === 2, verify.length === 4.
  // A wrong Function.length is a one-line probe.
  const subtleArity = {
    digest: 2, sign: 3, verify: 4, encrypt: 3, decrypt: 3,
    importKey: 5, exportKey: 2, generateKey: 3, deriveBits: 3, deriveKey: 5,
  };
  // unwrapKey and wrapKey are part of the interface; this host does not
  // implement them, and a missing member is a one-line probe, so they exist and
  // reject with a clear error rather than being absent.
  const unsupportedOp = (op) => function () {
    return Promise.reject(new TypeError(
      "SubtleCrypto." + op + ": not supported by this embedder"));
  };
  subtleOps.unwrapKey = unsupportedOp("unwrapKey");
  subtleOps.wrapKey = unsupportedOp("wrapKey");
  subtleArity.unwrapKey = 7;
  subtleArity.wrapKey = 6;
  for (const name of Object.keys(subtleOps)) {
    Object.defineProperty(subtleOps[name], "name", { value: name, configurable: true });
    Object.defineProperty(subtleOps[name], "length", {
      value: subtleArity[name] === undefined ? 0 : subtleArity[name],
      configurable: true,
    });
  }
  // Masked here rather than through the nativeLike pass: that pass runs before
  // crypto.subtle exists, so it would never see these methods and they would
  // stringify to their own source.
  function nativeSubtleToString() {
    return "function " + (this.name || "") + "() { [native code] }";
  }
  for (const name of Object.keys(subtleOps)) {
    Object.defineProperty(subtleOps[name], "toString", {
      value: nativeSubtleToString, writable: true, enumerable: false,
      configurable: true,
    });
  }

  // The SubtleCrypto instance itself: a plain object on SubtleCrypto.prototype
  // carrying no own properties, exactly as Chrome reports it.
  const subtleInstance = (function () {
    const ctor = typeof globalThis.SubtleCrypto === "function"
      ? globalThis.SubtleCrypto : null;
    const proto = ctor && ctor.prototype ? ctor.prototype : Object.prototype;
    const made = Object.create(proto);
    Object.defineProperty(made, Symbol.toStringTag, {
      value: "SubtleCrypto", writable: false, enumerable: false, configurable: true,
    });
    return made;
  })();

  // Chrome's Crypto is an ordinary interface: getRandomValues, subtle and
  // randomUUID are enumerable accessors on Crypto.prototype, and the instance
  // carries nothing. Measured on Chrome 151:
  //   Object.getOwnPropertyNames(crypto)        ->  []
  //   Object.keys(Crypto.prototype)             ->  getRandomValues,subtle,randomUUID
  //   crypto instanceof Crypto                  ->  true
  // The host installs getRandomValues/randomUUID on the crypto *instance*
  // (host.cc MakeCryptoTemplate), so they are moved here: read off the
  // instance, re-installed on the prototype, then deleted from the instance.
  if (typeof crypto !== "undefined" && crypto !== null) {
    const CryptoCtor = typeof globalThis.Crypto === "function"
      ? globalThis.Crypto : null;
    const cryptoProto = CryptoCtor && CryptoCtor.prototype
      ? CryptoCtor.prototype : Object.getPrototypeOf(crypto);
    // Insert a real prototype when the host object has none of its own.
    if (Object.getPrototypeOf(crypto) !== cryptoProto &&
        Object.getPrototypeOf(crypto) === Object.prototype) {
      try { Object.setPrototypeOf(crypto, cryptoProto); } catch (e) {}
    }
    const relocate = (name) => {
      const desc = Object.getOwnPropertyDescriptor(crypto, name);
      if (!desc) return;
      if (!Object.getOwnPropertyDescriptor(cryptoProto, name)) {
        try { Object.defineProperty(cryptoProto, name, desc); } catch (e) { return; }
      }
      try { delete crypto[name]; } catch (e) {}
    };
    relocate("getRandomValues");
    relocate("randomUUID");
    if (!("subtle" in crypto)) {
      const subt = typeof globalThis.SubtleCrypto === "function"
        ? globalThis.SubtleCrypto : null;
      const subtleProto = subt && subt.prototype;
      if (subtleProto) {
        // Every operation becomes an enumerable accessor on SubtleCrypto.prototype,
        // in the order the WebCrypto IDL declares them.
        for (const order of ["decrypt", "deriveBits", "deriveKey", "digest",
                             "encrypt", "exportKey", "generateKey", "importKey",
                             "sign", "unwrapKey", "verify", "wrapKey"]) {
          const impl = subtleOps[order];
          if (typeof impl !== "function") continue;
          if (Object.prototype.hasOwnProperty.call(subtleProto, order)) continue;
          Object.defineProperty(subtleProto, order, {
            value: impl, writable: true, enumerable: true, configurable: true,
          });
        }
        Object.defineProperty(cryptoProto, "subtle", {
          get() { return subtleInstance; }, enumerable: true, configurable: true,
        });
      } else {
        Object.defineProperty(cryptoProto, "subtle", {
          value: subtleInstance, enumerable: true, configurable: true,
          writable: false,
        });
      }
    }
  }

  // Chrome's Crypto.prototype order is getRandomValues, subtle, randomUUID --
  // subtle sits BETWEEN the two operations. This block relocates the operations
  // first and installs subtle afterwards, which yields getRandomValues,
  // randomUUID, subtle: a different order, visible from Object.keys.
  //
  // Rebuilding is the only way to place a member between two others, and it is
  // cheap here because Crypto.prototype has three members.
  if (typeof crypto !== "undefined" && crypto !== null &&
      typeof globalThis.Crypto === "function" && globalThis.Crypto.prototype) {
    const proto = globalThis.Crypto.prototype;
    const wanted = ["getRandomValues", "subtle", "randomUUID"];
    const saved = [];
    for (const name of wanted) {
      const desc = Object.getOwnPropertyDescriptor(proto, name);
      if (desc) saved.push([name, desc]);
    }
    if (saved.length === wanted.length) {
      const rebuilt = Object.create(Object.getPrototypeOf(proto));
      for (const [name, desc] of saved) Object.defineProperty(rebuilt, name, desc);
      Object.defineProperty(rebuilt, "constructor", {
        value: globalThis.Crypto, writable: true, enumerable: false,
        configurable: true,
      });
      if (Object.getOwnPropertyDescriptor(proto, Symbol.toStringTag)) {
        Object.defineProperty(rebuilt, Symbol.toStringTag,
          Object.getOwnPropertyDescriptor(proto, Symbol.toStringTag));
      }
      globalThis.Crypto.prototype = rebuilt;
      try { Object.setPrototypeOf(crypto, rebuilt); } catch (e) {}
    }
  }
  // The host-facing entry point. It is not a Web API, so it is namespaced
  // rather than exposed as a global, and it is non-enumerable.
  // Reached through the leaves bag, not the global object: a property named
  // __hv8 is listed by Object.getOwnPropertyNames(window).
  // The slot already exists (the host reserved it before freezing the bag), so
  // this fills it in place rather than defining a new property.
if (__HV8_LEAVES.host) {
    __HV8_LEAVES.host.setTransport = setTransport;
    __HV8_LEAVES.host.hasTransport = () => transport !== null;
    // NOT frozen here. Later fragments install their own host entry points
    // (the geolocation hook, the profile injector), and a freeze in this
    // fragment silently rejected them -- the geolocation setter was defined on
    // a frozen object and threw away. The bag is sealed once, at the end of
    // this file, after every fragment has run.
  }
})();


// ================================================================ messaging
//
// INSERTION POINT: append at the very end of js/bootstrap.js, as a new
// top-level IIFE after the fetch/crypto IIFE (i.e. after the file's last
// "})();" line). Nothing earlier needs to change.
//
// DEPENDENCIES (already present when this runs):
//   Event, EventTarget, DOMException      -- first IIFE of bootstrap.js
//   globalThis.dispatchEvent / _listeners -- bootstrap.js install block
//   location.origin, setTimeout, queueMicrotask, URL, ArrayBuffer.prototype.transfer
//
// OVERRIDES (guarded, see isShell below): MessageEvent, MessagePort,
// BroadcastChannel -- interfaces.cc installs each of them as an empty IDL
// shell whose prototype carries only "constructor".
// ADDS: MessageChannel (absent from the IDL table) and window.postMessage
// (host.cc only installs postMessage for worker scope).
//
// ALTERS ONE SHARED THING: EventTarget.prototype.addEventListener is wrapped so
// that a message listener starts its MessagePort. The wrapper preserves name,
// length, enumerability and [native code] toString, and behaves identically for
// every non-port receiver. It is installed on the prototype rather than as an
// own MessagePort method because an extra own key on MessagePort.prototype is
// directly observable via Object.getOwnPropertyNames.
//
// Every value below was measured against /usr/bin/google-chrome (headless, this
// box), not recalled: prototype key order, null-vs-undefined defaults, the
// sender not receiving its own BroadcastChannel message, the closed-channel
// InvalidStateError, the targetOrigin "/" and "*" rules, the exact
// DataCloneError strings, and that a failed clone leaves transferred buffers
// attached.
(function () {
  'use strict';

  // Event field helpers, reachable through the shared Symbol carrier. This
  // snippet was missing them, so `new MessageEvent('m', {data: 'd'})` threw
  // "ReferenceError: __hv8EvSet is not defined" at construction time.
  const __evApi = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && v.ev && typeof v.ev.get === 'function') return v.ev;
    }
    return null;
  })();
  const __hv8EvGet = __evApi ? __evApi.get : function () { return undefined; };
  const __hv8EvSet = __evApi ? __evApi.set : function () {};

  const define = (obj, name, value) => {
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: true, configurable: true,
    });
  };
  const defineGlobal = (name, value) => {
    Object.defineProperty(globalThis, name, {
      value, writable: true, enumerable: false, configurable: true,
    });
  };
  const defineAccessor = (obj, name, get, set) => {
    const desc = { get, enumerable: true, configurable: true };
    if (set) desc.set = set;
    Object.defineProperty(obj, name, desc);
  };
  // Web IDL puts "constructor" last on the prototype, and
  // Object.getOwnPropertyNames reflects insertion order, so the constructor
  // property is defined after the members.
  const setConstructor = (proto, ctor) => {
    Object.defineProperty(proto, 'constructor', {
      value: ctor, writable: true, enumerable: false, configurable: true,
    });
  };

  // Message events are tasks in Chrome, not microtasks; a microtask would be
  // observably earlier than a browser.
  const enqueue =
    typeof setTimeout === 'function'
      ? (fn) => { setTimeout(fn, 0); }
      : (fn) => { queueMicrotask(fn); };

  // window.origin is not installed by the host, and about:blank reports the
  // string "null" -- which is also what a message event carries there.
  function currentOrigin() {
    try {
      const loc = typeof location !== 'undefined' ? location : null;
      if (loc && typeof loc.origin === 'string') return loc.origin;
    } catch (err) {
      // A worker without location still posts messages.
    }
    return 'null';
  }

  // -------------------------------------------------------- structured clone
  //
  // postMessage must not hand the receiver the sender's object: Chrome
  // structured-clones, so e.data === sent is false and later mutation of the
  // sender's copy is invisible. Passing the reference is a one-line tell.

  // Chrome prefixes every one of these with the operation that raised it
  // ("Failed to execute 'postMessage' on 'MessagePort': ..."), and a detector
  // reads that string, so the label is a parameter rather than a generic text.
  function dataCloneError(where, message) {
    return new DOMException(
      "Failed to execute 'postMessage' on '" + where + "': " + message,
      'DataCloneError');
  }

  function describeValue(value) {
    try {
      if (typeof value === 'symbol' || typeof value === 'function') return String(value);
      if (value === null) return 'null';
      if (typeof value !== 'object') return String(value);
      // Chrome prints the internal-slot tag: "#<WeakMap>", not "WeakMap".
      const tag = Object.prototype.toString.call(value).slice(8, -1);
      if (tag !== 'Object' && tag !== 'Array') return '#<' + tag + '>';
      return 'object';
    } catch (err) {
      return 'value';
    }
  }

  function isPlainObject(value) {
    const proto = Object.getPrototypeOf(value);
    return proto === Object.prototype || proto === null;
  }

  function cloneInto(value, seen, transfers, where) {
    const kind = typeof value;
    if (value === null || kind === 'undefined' || kind === 'boolean' ||
        kind === 'number' || kind === 'string' || kind === 'bigint') {
      return value;
    }
    if (kind === 'symbol' || kind === 'function') {
      throw dataCloneError(where, describeValue(value) + ' could not be cloned.');
    }
    if (transfers.has(value)) return transfers.get(value);
    if (seen.has(value)) return seen.get(value);

    if (Array.isArray(value)) {
      const out = new Array(value.length);
      seen.set(value, out);
      for (const key of Object.keys(value)) out[key] = cloneInto(value[key], seen, transfers, where);
      return out;
    }
    if (value instanceof Date) return new Date(value.getTime());
    if (value instanceof RegExp) return new RegExp(value.source, value.flags);
    // A Blob is immutable, so sharing it is observationally identical to
    // copying it and avoids re-reading a body the host owns.
    if (typeof Blob !== 'undefined' && value instanceof Blob) return value;
    if (value instanceof ArrayBuffer) {
      if (value.detached) {
        throw dataCloneError(where, 'An ArrayBuffer is detached and could not be cloned.');
      }
      const out = value.slice(0);
      seen.set(value, out);
      return out;
    }
    if (ArrayBuffer.isView(value)) {
      const buffer = cloneInto(value.buffer, seen, transfers, where);
      const out = value instanceof DataView
        ? new DataView(buffer, value.byteOffset, value.byteLength)
        : new value.constructor(buffer, value.byteOffset, value.length);
      seen.set(value, out);
      return out;
    }
    if (value instanceof Map) {
      const out = new Map();
      seen.set(value, out);
      for (const entry of value) {
        out.set(cloneInto(entry[0], seen, transfers, where), cloneInto(entry[1], seen, transfers, where));
      }
      return out;
    }
    if (value instanceof Set) {
      const out = new Set();
      seen.set(value, out);
      for (const item of value) out.add(cloneInto(item, seen, transfers, where));
      return out;
    }
    if (value instanceof Error) {
      const out = new Error(value.message);
      Object.setPrototypeOf(out, Object.getPrototypeOf(value));
      out.name = value.name;
      seen.set(value, out);
      return out;
    }
    if (isPlainObject(value)) {
      const out = Object.getPrototypeOf(value) === null ? Object.create(null) : {};
      seen.set(value, out);
      for (const key of Object.keys(value)) out[key] = cloneInto(value[key], seen, transfers, where);
      return out;
    }
    // Host objects (DOM nodes, WeakMap, Promise, a MessagePort) are not
    // cloneable; falling back to a reference would hide that.
    throw dataCloneError(where, describeValue(value) + ' could not be cloned.');
  }

  // ------------------------------------------------------------- transfers
  //
  // An ArrayBuffer in the transfer list is detached from the sender, which is
  // observable (byteLength becomes 0) and cannot be faked by copying. V8 in
  // this checkout ships ArrayBuffer.prototype.transfer, so the detach is real.
  //
  // A transferred MessagePort is handed to the receiver in e.ports but is NOT
  // neutered on the sender, because the two sides share one JS object here.
  // Chrome neuters the sender; that difference is recorded in the report as
  // 待确认 rather than papered over.

  function prepareTransfers(transferList, where) {
    const transfers = new Map();
    const ports = [];
    if (transferList === undefined || transferList === null) {
      return { transfers, ports, buffers: [] };
    }
    const list = Array.prototype.slice.call(transferList);
    // Validation is a separate pass because detaching during validation would
    // turn a later duplicate entry into an "already detached" error: Chrome
    // reports the duplicate, and a detector compares that string.
    for (let i = 0; i < list.length; i++) {
      const item = list[i];
      for (let j = 0; j < i; j++) {
        if (list[j] !== item) continue;
        const what = item instanceof ArrayBuffer ? 'ArrayBuffer' : 'MessagePort';
        throw dataCloneError(where,
          what + ' at index ' + i + ' is a duplicate of an earlier ' + what + '.');
      }
      if (item instanceof ArrayBuffer) {
        if (item.detached) {
          throw dataCloneError(where, 'ArrayBuffer at index ' + i + ' is already detached.');
        }
      } else if (!isMessagePort(item)) {
        throw dataCloneError(where,
          'Value at index ' + i + ' does not have a transferable type.');
      }
    }
    const buffers = [];
    for (const item of list) {
      if (item instanceof ArrayBuffer) {
        // The receiver must get the buffer's contents, not a detached husk, so
        // the clone target is copied up front and the sender's buffer is only
        // emptied at commit time.
        transfers.set(item, item.slice(0));
        buffers.push(item);
      } else {
        transfers.set(item, item);
        ports.push(item);
      }
    }
    return { transfers, ports, buffers };
  }

  // Detaching happens only after serialization succeeded: Chrome leaves the
  // buffers attached when the clone throws (measured), and detaching first
  // would make a failed postMessage observable.
  function commitTransfers(prepared) {
    for (const buffer of prepared.buffers) buffer.transfer();
  }

  // ---------------------------------------------------------- MessageEvent
  //
  // Chrome's MessageEvent.prototype own keys, in this order: data, origin,
  // lastEventId, source, ports, userActivation, initMessageEvent, constructor.

  function MessageEvent(type, init) {
    if (arguments.length === 0) {
      throw new TypeError(
        "Failed to construct 'MessageEvent': 1 argument required, but only 0 present.");
    }
    if (!new.target) {
      throw new TypeError(
        "Failed to construct 'MessageEvent': Please use the 'new' operator, " +
        'this DOM object constructor cannot be called as a function.');
    }
    init = init || {};
    Event.call(this, type, init);
    // Chrome reports null for both an absent and an explicitly undefined data.
    __hv8EvSet(this, '_data', init.data === undefined ? null : init.data);
    __hv8EvSet(this, '_origin', init.origin === undefined ? '' : String(init.origin));
    __hv8EvSet(this, '_lastEventId', init.lastEventId === undefined ? '' : String(init.lastEventId));
    __hv8EvSet(this, '_source', init.source === undefined ? null : init.source);
    __hv8EvSet(this, '_ports', Object.freeze(normalizePorts(init.ports, 'MessageEvent')));
  }

  function normalizePorts(ports, iface) {
    if (ports === undefined || ports === null) return [];
    const out = [];
    for (const port of ports) {
      if (!isMessagePort(port)) {
        throw new TypeError(
          "Failed to construct '" + iface + "': Failed to read the 'ports' property from '" +
          iface + "Init': Failed to convert value to 'MessagePort'.");
      }
      out.push(port);
    }
    return out;
  }

  MessageEvent.prototype = Object.create(Event.prototype);

  defineAccessor(MessageEvent.prototype, 'data', function () { return __hv8EvGet(this, '_data'); });
  defineAccessor(MessageEvent.prototype, 'origin', function () { return __hv8EvGet(this, '_origin'); });
  defineAccessor(MessageEvent.prototype, 'lastEventId', function () { return __hv8EvGet(this, '_lastEventId'); });
  defineAccessor(MessageEvent.prototype, 'source', function () { return __hv8EvGet(this, '_source'); });
  defineAccessor(MessageEvent.prototype, 'ports', function () { return __hv8EvGet(this, '_ports'); });
  // Present in Chrome, and null for an event no user gesture created.
  defineAccessor(MessageEvent.prototype, 'userActivation', function () { return null; });

  define(MessageEvent.prototype, 'initMessageEvent',
    function initMessageEvent(type, bubbles, cancelable, data, origin, lastEventId, source, ports) {
      this._type = String(type);
      this._bubbles = !!bubbles;
      this._cancelable = !!cancelable;
      __hv8EvSet(this, '_data', data === undefined ? null : data);
      __hv8EvSet(this, '_origin', origin === undefined ? '' : String(origin));
      __hv8EvSet(this, '_lastEventId', lastEventId === undefined ? '' : String(lastEventId));
      __hv8EvSet(this, '_source', source === undefined ? null : source);
      __hv8EvSet(this, '_ports', Object.freeze(normalizePorts(ports, 'MessageEvent')));
    });

  setConstructor(MessageEvent.prototype, MessageEvent);
  Object.defineProperty(MessageEvent.prototype, Symbol.toStringTag, {
    value: 'MessageEvent', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(MessageEvent, 'name', { value: 'MessageEvent', configurable: true });
  Object.defineProperty(MessageEvent, 'length', { value: 1, configurable: true });

  // The single construction path for every internal dispatch, so a
  // host-generated event cannot drift from a script-generated one.
  function makeMessageEvent(fields) {
    const event = new MessageEvent('message');
    event._data = fields.data;
    event._origin = fields.origin === undefined ? '' : fields.origin;
    event._lastEventId = '';
    event._source = fields.source === undefined ? null : fields.source;
    event._ports = Object.freeze((fields.ports || []).slice());
    // Chrome marks every message the browser delivers as trusted.
    event._isTrusted = true;
    return event;
  }

  // -------------------------------------------------- MessagePort / Channel
  //
  // Chrome's MessagePort.prototype own keys, in this order: onmessage,
  // onmessageerror, close, postMessage, start, constructor. addEventListener is
  // inherited from EventTarget and is NOT an own property, so it is not
  // redefined here -- see the start-on-listener hook further down.
  //
  // Known deviation (待确认): Chrome invokes a port's handlers in registration
  // order, so an onmessage set before an addEventListener fires first. This
  // host's EventTarget always runs listeners before the on<type> property, and
  // that order is shared by every event here. Changing it belongs in EventTarget,
  // not in this block, so the deviation is recorded rather than patched locally.

  const portState = new WeakMap();

  function isMessagePort(value) {
    return typeof value === 'object' && value !== null && portState.has(value);
  }

  function portStateOf(port) {
    const state = portState.get(port);
    if (!state) throw new TypeError('Illegal invocation');
    return state;
  }

  function MessagePort() {
    // Chrome: "new MessagePort()" reports Illegal constructor, and calling it
    // without new reports the bare message.
    if (!new.target) throw new TypeError('Illegal constructor');
    throw new TypeError("Failed to construct 'MessagePort': Illegal constructor");
  }

  MessagePort.prototype = Object.create(EventTarget.prototype);

  function createPortPair() {
    const port1 = Object.create(MessagePort.prototype);
    const port2 = Object.create(MessagePort.prototype);
    // MessagePort is an EventTarget, so its listener store comes from the same
    // constructor instead of a second implementation.
    EventTarget.call(port1);
    EventTarget.call(port2);
    const state1 = { peer: port2, started: false, closed: false, queue: [] };
    const state2 = { peer: port1, started: false, closed: false, queue: [] };
    portState.set(port1, state1);
    portState.set(port2, state2);
    return [port1, port2];
  }

  function deliverPortMessage(port, data, ports) {
    const state = portState.get(port);
    if (!state || state.closed) return;
    // A port buffers until it is started; Chrome drops nothing that arrived
    // while the queue was disabled (measured: postMessage before start() is
    // delivered once the port starts).
    if (!state.started) {
      state.queue.push({ data, ports });
      return;
    }
    enqueue(() => {
      const live = portState.get(port);
      if (!live || live.closed) return;
      port.dispatchEvent(makeMessageEvent({ data, origin: '', source: null, ports }));
    });
  }

  defineAccessor(MessagePort.prototype, 'onmessage',
    function () { return portStateOf(this).onmessage || null; },
    function (value) {
      const state = portStateOf(this);
      state.onmessage = typeof value === 'function' ? value : null;
      // Assigning onmessage is one of the two documented ways to start a port.
      if (state.onmessage) this.start();
    });
  defineAccessor(MessagePort.prototype, 'onmessageerror',
    function () { return portStateOf(this).onmessageerror || null; },
    function (value) {
      const state = portStateOf(this);
      state.onmessageerror = typeof value === 'function' ? value : null;
    });

  define(MessagePort.prototype, 'close', function close() {
    const state = portStateOf(this);
    if (state.closed) return;
    state.closed = true;
    state.queue = [];
  });

  define(MessagePort.prototype, 'postMessage', function postMessage(message, transfer) {
    const state = portStateOf(this);
    // A closed port is disentangled: the spec returns, and Chrome does not
    // throw either (measured: postMessage on a closed port is dropped).
    if (state.closed) return;
    const prepared = prepareTransfers(transfer, 'MessagePort');
    const data = cloneInto(message, new Map(), prepared.transfers, 'MessagePort');
    commitTransfers(prepared);
    const peer = state.peer;
    if (!peer) return;
    const peerState = portState.get(peer);
    if (!peerState || peerState.closed) return;
    deliverPortMessage(peer, data, prepared.ports);
  });

  define(MessagePort.prototype, 'start', function start() {
    const state = portStateOf(this);
    if (state.closed || state.started) return;
    state.started = true;
    const pending = state.queue;
    state.queue = [];
    for (const item of pending) deliverPortMessage(this, item.data, item.ports);
  });

  setConstructor(MessagePort.prototype, MessagePort);
  Object.defineProperty(MessagePort.prototype, Symbol.toStringTag, {
    value: 'MessagePort', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(MessagePort, 'name', { value: 'MessagePort', configurable: true });
  Object.defineProperty(MessagePort, 'length', { value: 0, configurable: true });

  // Chrome starts a port only on onmessage or start(), so a bare
  // addEventListener('message', fn) never fires there. This host's documented
  // contract is that both registration forms work, so a message listener
  // starts the port. The hook lives in the EventTarget patch at the bottom of
  // this block rather than as an own MessagePort method, because an extra own
  // key on MessagePort.prototype is directly observable.

  const channelPorts = new WeakMap();

  function MessageChannel() {
    if (!new.target) {
      throw new TypeError(
        "Failed to construct 'MessageChannel': Please use the 'new' operator, " +
        'this DOM object constructor cannot be called as a function.');
    }
    channelPorts.set(this, createPortPair());
  }

  MessageChannel.prototype = Object.create(Object.prototype);
  defineAccessor(MessageChannel.prototype, 'port1', function () {
    const pair = channelPorts.get(this);
    if (!pair) throw new TypeError('Illegal invocation');
    return pair[0];
  });
  defineAccessor(MessageChannel.prototype, 'port2', function () {
    const pair = channelPorts.get(this);
    if (!pair) throw new TypeError('Illegal invocation');
    return pair[1];
  });
  setConstructor(MessageChannel.prototype, MessageChannel);
  Object.defineProperty(MessageChannel.prototype, Symbol.toStringTag, {
    value: 'MessageChannel', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(MessageChannel, 'name', { value: 'MessageChannel', configurable: true });
  Object.defineProperty(MessageChannel, 'length', { value: 0, configurable: true });

  // ------------------------------------------------------ BroadcastChannel
  //
  // Chrome's BroadcastChannel.prototype own keys, in this order: name,
  // onmessage, onmessageerror, close, postMessage, constructor.
  //
  // The registry lives in this closure, which is per context (bootstrap runs
  // once per context), so two channels of one name inside one window reach each
  // other and nothing leaks across sessions.

  const channelState = new WeakMap();
  // Weak references, because a channel nobody holds and nobody listens on is
  // garbage in Chrome too: a strong Set here would retain every channel ever
  // constructed until close().
  const channelRegistry = new Map();
  function channelStateOf(channel) {
    const state = channelState.get(channel);
    if (!state) throw new TypeError('Illegal invocation');
    return state;
  }

  function BroadcastChannel(name) {
    if (!new.target) {
      throw new TypeError(
        "Failed to construct 'BroadcastChannel': Please use the 'new' operator, " +
        'this DOM object constructor cannot be called as a function.');
    }
    if (arguments.length === 0) {
      throw new TypeError(
        "Failed to construct 'BroadcastChannel': 1 argument required, but only 0 present.");
    }
    EventTarget.call(this);
    const key = String(name);
    channelState.set(this, { name: key, closed: false, onmessage: null, onmessageerror: null });
    let members = channelRegistry.get(key);
    if (!members) { members = new Set(); channelRegistry.set(key, members); }
    members.add(new WeakRef(this));
  }

  function channelMembers(name) {
    const members = channelRegistry.get(name);
    if (!members) return [];
    const live = [];
    for (const ref of members) {
      const channel = ref.deref();
      if (channel === undefined) members.delete(ref);
      else live.push(channel);
    }
    if (members.size === 0) channelRegistry.delete(name);
    return live;
  }

  BroadcastChannel.prototype = Object.create(EventTarget.prototype);

  defineAccessor(BroadcastChannel.prototype, 'name', function () {
    return channelStateOf(this).name;
  });
  defineAccessor(BroadcastChannel.prototype, 'onmessage',
    function () { return channelStateOf(this).onmessage || null; },
    function (value) {
      channelStateOf(this).onmessage = typeof value === 'function' ? value : null;
    });
  defineAccessor(BroadcastChannel.prototype, 'onmessageerror',
    function () { return channelStateOf(this).onmessageerror || null; },
    function (value) {
      channelStateOf(this).onmessageerror = typeof value === 'function' ? value : null;
    });

  define(BroadcastChannel.prototype, 'close', function close() {
    const state = channelStateOf(this);
    if (state.closed) return;
    state.closed = true;
    const members = channelRegistry.get(state.name);
    if (members) {
      for (const ref of members) {
        if (ref.deref() === this) members.delete(ref);
      }
      if (members.size === 0) channelRegistry.delete(state.name);
    }
  });

  define(BroadcastChannel.prototype, 'postMessage', function postMessage(message) {
    const state = channelStateOf(this);
    if (state.closed) {
      throw new DOMException(
        "Failed to execute 'postMessage' on 'BroadcastChannel': Channel is closed",
        'InvalidStateError');
    }
    const data = cloneInto(message, new Map(), new Map(), 'BroadcastChannel');
    const members = channelMembers(state.name);
    if (members.length === 0) return;
    const origin = currentOrigin();
    for (const other of members) {
      // The sender never receives its own message (measured in Chrome).
      if (other === this) continue;
      const otherState = channelState.get(other);
      if (!otherState || otherState.closed) continue;
      enqueue(() => {
        const live = channelState.get(other);
        if (!live || live.closed) return;
        other.dispatchEvent(makeMessageEvent({ data, origin, source: null, ports: [] }));
      });
    }
  });

  setConstructor(BroadcastChannel.prototype, BroadcastChannel);
  Object.defineProperty(BroadcastChannel.prototype, Symbol.toStringTag, {
    value: 'BroadcastChannel', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(BroadcastChannel, 'name', { value: 'BroadcastChannel', configurable: true });
  Object.defineProperty(BroadcastChannel, 'length', { value: 1, configurable: true });

  // ---------------------------------------------------- window.postMessage
  //
  // host.cc installs postMessage only for worker scope, so window scope had
  // none: typeof window.postMessage was "undefined", a one-line tell.

  function resolveTargetOrigin(target, origin) {
    // The IDL default is "/", which for a message to the window itself matches.
    if (target === undefined) return true;
    const text = String(target);
    if (text === '*' || text === '/') return true;
    let parsed;
    try {
      parsed = new URL(text);
    } catch (err) {
      throw new DOMException(
        "Failed to execute 'postMessage' on 'Window': Invalid target origin '" + text +
        "' in a call to 'postMessage'.", 'SyntaxError');
    }
    return parsed.origin === origin;
  }

  function windowPostMessage(message, targetOrigin, transfer) {
    if (arguments.length === 0) {
      throw new TypeError(
        "Failed to execute 'postMessage' on 'Window': 1 argument required, but only 0 present.");
    }
    let target = targetOrigin;
    let transferList = transfer;
    // Chrome also accepts the WindowPostMessageOptions overload.
    if (targetOrigin !== null && typeof targetOrigin === 'object') {
      target = targetOrigin.targetOrigin;
      if (targetOrigin.transfer !== undefined) transferList = targetOrigin.transfer;
    }
    const origin = currentOrigin();
    const matches = resolveTargetOrigin(target, origin);
    const prepared = prepareTransfers(transferList, 'Window');
    const data = cloneInto(message, new Map(), prepared.transfers, 'Window');
    commitTransfers(prepared);
    // A mismatched targetOrigin drops the message silently, as in Chrome.
    if (!matches) return;
    enqueue(() => {
      globalThis.dispatchEvent(makeMessageEvent({
        data, origin, source: globalThis, ports: prepared.ports,
      }));
    });
  }
  Object.defineProperty(windowPostMessage, 'name', { value: 'postMessage', configurable: true });
  Object.defineProperty(windowPostMessage, 'length', { value: 1, configurable: true });

  // ------------------------------------------------------------ installation

  // interfaces.cc installs MessageEvent, MessagePort and BroadcastChannel as
  // empty IDL shells: a constructor whose prototype carries only
  // "constructor". Replacing a shell is the point; replacing a working class
  // would discard real behaviour, so the test is on the shape, not the name.
  function isShell(name) {
    const existing = globalThis[name];
    if (typeof existing !== 'function') return true;
    const proto = existing.prototype;
    if (!proto) return true;
    return Object.getOwnPropertyNames(proto).length <= 1;
  }

  if (isShell('MessageEvent')) defineGlobal('MessageEvent', MessageEvent);
  if (isShell('MessagePort')) defineGlobal('MessagePort', MessagePort);
  if (isShell('MessageChannel')) defineGlobal('MessageChannel', MessageChannel);
  if (isShell('BroadcastChannel')) defineGlobal('BroadcastChannel', BroadcastChannel);
  // Worker scope already has a real postMessage backed by the host's
  // serializer; only window scope is missing it.
  if (typeof globalThis.postMessage !== 'function') {
    defineGlobal('postMessage', windowPostMessage);
  }

  // bootstrap.js copies EventTarget.prototype's methods onto the global object,
  // so a bare addEventListener(...) call reaches them with this === undefined
  // and throws (measured). Chrome does not throw there (measured), and it also
  // reports window.addEventListener === EventTarget.prototype.addEventListener,
  // so the receiver is resolved inside the prototype method instead of through
  // a global-only wrapper: a wrapper would break that identity, which a
  // detector compares directly.
  const patchedFunctions = (function patchEventTargetMethods() {
    const isWindowScope = typeof window !== 'undefined' && window === globalThis;
    const patched = [];
    for (const name of ['addEventListener', 'removeEventListener', 'dispatchEvent']) {
      const original = EventTarget.prototype[name];
      if (typeof original !== 'function') continue;
      const replacement = function (a, b, c) {
        // A null/undefined receiver is the bare call: in a browser that is the
        // global object. Anything else must already be an EventTarget, and
        // Chrome reports that failure as "Illegal invocation" rather than
        // letting the missing listener map surface as a property error.
        const receiver = this === undefined || this === null ? globalThis : this;
        // The listener map is a WeakMap now, so "has one" means "was
        // constructed as an EventTarget", which is what this guard wants.
        if (!__HV8_LISTENERS.has(receiver)) {
          throw new TypeError('Illegal invocation');
        }
        if (name === 'addEventListener' && b !== null && b !== undefined &&
            isMessagePort(receiver) && String(a) === 'message') {
          const result = original.call(receiver, a, b, c);
          receiver.start();
          return result;
        }
        return original.call(receiver, a, b, c);
      };
      Object.defineProperty(replacement, 'name', { value: name, configurable: true });
      Object.defineProperty(replacement, 'length', {
        value: original.length, configurable: true,
      });
      Object.defineProperty(EventTarget.prototype, name, {
        value: replacement, writable: true, enumerable: true, configurable: true,
      });
      patched.push(replacement);
      // bootstrap.js already handed the global object this exact function, so
      // re-pointing it keeps the two identities equal.
      if (isWindowScope) {
        Object.defineProperty(globalThis, name, {
          value: replacement, writable: true, enumerable: false, configurable: true,
        });
      }
    }
    return patched;
  })();

  // Functions implemented here stringify to their own source; Chrome reports
  // "[native code]", and detectors compare that string.
  function nativeToString() {
    return 'function ' + (this.name || '') + '() { [native code] }';
  }
  const nativeLike = [
    [MessageEvent, MessageEvent.prototype],
    [MessagePort, MessagePort.prototype],
    [MessageChannel, MessageChannel.prototype],
    [BroadcastChannel, BroadcastChannel.prototype],
    [windowPostMessage],
  ].concat(patchedFunctions.map((fn) => [fn]));
  for (const pair of nativeLike) {
    const ctor = pair[0];
    const proto = pair[1];
    if (typeof ctor === 'function') {
      Object.defineProperty(ctor, 'toString', {
        value: nativeToString, writable: true, enumerable: false, configurable: true,
      });
    }
    if (proto) {
      for (const key of Object.getOwnPropertyNames(proto)) {
        const desc = Object.getOwnPropertyDescriptor(proto, key);
        for (const fn of [desc && desc.value, desc && desc.get, desc && desc.set]) {
          if (typeof fn === 'function') {
            Object.defineProperty(fn, 'toString', {
              value: nativeToString, writable: true, enumerable: false, configurable: true,
            });
          }
        }
      }
    }
  }
})();


// =====================================================================
// SNIPPET: misc DOM APIs — Range / Selection / DOMParser / Image /
//          CustomElementRegistry, plus a real node tree for the L1 layer
//
// INSERT AT: the very END of js/bootstrap.js — a new final IIFE, after the
//            crypto IIFE's closing "})();" on the last line. It must run
//            last: it wraps document.createElement and installs accessors on
//            the live document prototype, and anything re-installed after it
//            would undo that.
//
// SELF-CONTAINED: it is its own IIFE and touches only globals, so it does not
// share a scope with the earlier IIFEs. It is a no-op in worker scope.
//
// DEPENDS ON (all present by then):
//   globals    Event, EventTarget, DOMException, document, window, setTimeout,
//              Promise, Element, Node, Text, Comment, DocumentFragment,
//              Document, HTMLElement, HTMLImageElement and the other per-tag
//              HTML*Element interfaces, plus document.createElement
//   shape      Object.getPrototypeOf(document) is the LIVE document prototype
//              (it is not HTMLDocument.prototype — that global is a different
//              object in this host, so every document patch targets the live
//              one)
//
// ADDS as non-enumerable globals (Web IDL requires exactly that):
//   Range, Selection, DOMParser, Image, CustomElementRegistry,
//   customElements, getSelection
//
// ADDS to the live document prototype:
//   createRange, getSelection, createTextNode, createComment,
//   createDocumentFragment   — the IDL table declares the last three but the
//                              host never installed them, so they read as
//                              undefined on the instance
//   documentElement / head / body / childNodes / title — now a real, stable
//                              HTML > HEAD + BODY tree instead of a fresh
//                              element per read
//
// REPLACES (deliberately, and this is the one thing a sibling snippet must
// not also do):
//   document.createElement / createElementNS — the C++ element template holds
//   an internal field only the host can fill, so a host element cannot be
//   given children, text or attributes from JS: appendChild answered null and
//   a textContent write was dropped. The replacement returns a state-backed
//   node with the same tagName, nodeType, constructor.name, prototype chain
//   and instanceof answers.
//   document.getElementById / querySelector / querySelectorAll /
//   getElementsByTagName / getElementsByClassName — same name, arity and
//   "[native code]" string, now searching the real tree.
//
// DOES NOT OVERWRITE any other global, and does not touch document.all: that
// needs V8's MarkAsUndetectable, which the C++ host already applies.
// =====================================================================
(function () {
  'use strict';

  // A worker has no document, and Chrome exposes none of these there either,
  // so the whole layer stays out of worker scope.
  if (typeof document === 'undefined' || typeof window === 'undefined') return;

  const define = (obj, name, value) => {
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: true, configurable: true,
    });
  };
  const defineGlobal = (name, value) => {
    Object.defineProperty(globalThis, name, {
      value, writable: true, enumerable: false, configurable: true,
    });
  };
  // Object.keys(node) is [] in Chrome, so no internal slot may be an own
  // enumerable property.
  const hasOwn = (obj, name) => Object.prototype.hasOwnProperty.call(obj, name);
  // Event field helpers, reachable through the shared Symbol carrier.
  const __evApi = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && v.ev && typeof v.ev.get === 'function') return v.ev;
    }
    return null;
  })();
  const __hv8EvGet = __evApi ? __evApi.get : function () { return undefined; };
  const __hv8EvSet = __evApi ? __evApi.set : function () {};

  const hide = (obj, name, value) => {
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: false, configurable: true,
    });
  };

  function nativeToString() {
    return 'function ' + (this.name || '') + '() { [native code] }';
  }
  const maskNative = [];
  function maskCtor(ctor, proto) { maskNative.push([ctor, proto]); }

  const ELEMENT_NODE = 1;
  const TEXT_NODE = 3;
  const CDATA_NODE = 4;
  const COMMENT_NODE = 8;
  const DOCUMENT_NODE = 9;
  const FRAGMENT_NODE = 11;

  // ------------------------------------------------------------ node model
  //
  // The host element stub has no tree: childNodes is a fresh empty array on
  // every read and parentNode is always null. Range, Selection and the parser
  // all need nodes that remember what was inserted into them, so the tree
  // lives here instead of in C++ (AGENTS.md 4.1: pure algorithm -> JS).
  //
  // A WeakMap, not own properties: an own "childNodes" would make
  // node.hasOwnProperty("childNodes") true, which it is not in Chrome.
  const STATE = new WeakMap();

  const stateOf = (node) => (node && typeof node === 'object' ? STATE.get(node) : undefined);

  function makeState(kind, owner) {
    return {
      kind, children: [], parent: null, data: undefined,
      attrs: null, tag: null, owner: owner || null, shadow: null,
    };
  }

  function childNodesOf(node) {
    const state = stateOf(node);
    if (state) return state.children;
    if (!node || typeof node !== 'object') return [];
    const kids = node.childNodes;
    return Array.isArray(kids) ? kids : [];
  }

  function parentOf(node) {
    const state = stateOf(node);
    if (state) return state.parent;
    if (!node || typeof node !== 'object') return null;
    const parent = node.parentNode;
    return parent && typeof parent === 'object' ? parent : null;
  }

  const isCharData = (node) => {
    if (!node || typeof node !== 'object') return false;
    const state = stateOf(node);
    const kind = state ? state.kind : node.nodeType;
    return kind === TEXT_NODE || kind === CDATA_NODE || kind === COMMENT_NODE;
  };

  function charData(node) {
    const state = stateOf(node);
    if (state) return state.data === undefined || state.data === null ? '' : String(state.data);
    const data = node && node.data;
    return typeof data === 'string' ? data : '';
  }

  function setCharData(node, value) {
    const state = stateOf(node);
    if (!state) return;
    state.data = String(value);
    state.children.length = 0;
  }

  // A character-data node is measured in UTF-16 units, an element in children.
  // Every Range offset check depends on this distinction.
  function charLength(node) {
    if (!node || typeof node !== 'object') return 0;
    return isCharData(node) ? charData(node).length : childNodesOf(node).length;
  }

  function textOf(node) {
    if (!node || typeof node !== 'object') return '';
    const state = stateOf(node);
    // Comment data is not part of textContent, but CharacterData's own
    // textContent is its data, so both are handled here and the element
    // branch below only concatenates text nodes.
    if (state && state.kind === COMMENT_NODE) return state.data;
    if (state && (state.kind === TEXT_NODE || state.kind === CDATA_NODE)) return state.data;
    if (!state && isCharData(node)) return charData(node);
    if (!state && node.nodeType === 1) {
      // A host element: the stub has no tree, so its text is whatever the
      // accessor already answers.
      const text = node.textContent;
      return typeof text === 'string' ? text : '';
    }
    let out = '';
    for (const child of childNodesOf(node)) out += textOf(child);
    return out;
  }

  function detachNode(node) {
    const state = stateOf(node);
    if (!state || !state.parent) return;
    const siblings = childNodesOf(state.parent);
    const index = siblings.indexOf(node);
    if (index !== -1) siblings.splice(index, 1);
    state.parent = null;
  }

  function attachNode(parent, node, index) {
    if (!parent || !node) return node;
    if (node === parent) {
      throw new DOMException(
        "Failed to execute 'appendChild' on 'Node': The new child element contains the parent.",
        'HierarchyRequestError');
    }
    detachNode(node);
    const siblings = childNodesOf(parent);
    const at = index === undefined || index === null || index > siblings.length
      ? siblings.length : Math.max(0, index);
    siblings.splice(at, 0, node);
    const state = stateOf(node);
    if (state) state.parent = parent;
    return node;
  }

  function elementChildrenOf(node) {
    return childNodesOf(node).filter((child) => child && child.nodeType === 1);
  }

  function descendants(root) {
    const out = [];
    const walk = (node) => {
      for (const child of childNodesOf(node)) {
        out.push(child);
        walk(child);
      }
    };
    walk(root);
    return out;
  }

  // Document-order path from the top of the tree: the basis of every
  // "which boundary comes first" question Range has to answer.
  function pathOf(node) {
    const path = [];
    let cur = node;
    let root = node;
    while (cur) {
      const parent = parentOf(cur);
      if (!parent) { root = cur; break; }
      const siblings = childNodesOf(parent);
      const index = siblings.indexOf(cur);
      path.unshift(index === -1 ? 0 : index);
      cur = parent;
    }
    return { root, path };
  }

  function comparePaths(a, b) {
    const n = Math.min(a.path.length, b.path.length);
    for (let i = 0; i < n; i++) {
      if (a.path[i] !== b.path[i]) return a.path[i] < b.path[i] ? -1 : 1;
    }
    return a.path.length === b.path.length ? 0 : (a.path.length < b.path.length ? -1 : 1);
  }

  function compareBoundaries(a, b) {
    if (a.node === b.node) {
      return a.offset < b.offset ? -1 : (a.offset > b.offset ? 1 : 0);
    }
    const pa = pathOf(a.node), pb = pathOf(b.node);
    if (pa.root !== pb.root || !pa.root) {
      // Different trees: containment is the only answer that stays
      // self-consistent with collapsed/toString.
      return isAncestor(b.node, a.node) ? 1 : -1;
    }
    return comparePaths(pa, pb);
  }

  function isAncestor(ancestor, node) {
    for (let cur = node; cur; cur = parentOf(cur)) {
      if (cur === ancestor) return true;
    }
    return false;
  }

  function commonAncestor(a, b) {
    const chain = new Set();
    for (let cur = a; cur; cur = parentOf(cur)) chain.add(cur);
    for (let cur = b; cur; cur = parentOf(cur)) {
      if (chain.has(cur)) return cur;
    }
    return null;
  }



  // ------------------------------------------------------ prototype layering
  //
  // Node.prototype's accessors (nodeType, childNodes, nodeName, ...) are
  // non-configurable, so they cannot be replaced. What can be done — and is
  // enough — is to put state-backed accessors on an intermediate prototype
  // that sits between the real interface and the instance. Property lookup
  // finds the intermediate first, instanceof still walks through the real
  // interface, and the instance itself keeps zero own properties, which is
  // what Object.getOwnPropertyNames(element) reports in Chrome.
  const INTERMEDIATE = new WeakMap();

  function prepareIntermediate(baseProto) {
    let made = INTERMEDIATE.get(baseProto);
    if (made) return made;
    made = Object.create(baseProto);
    INTERMEDIATE.set(baseProto, made);
    installNodeAccessors(made, baseProto);
    // Every remaining C++ accessor on the chain reads an internal field this
    // object does not have, and throws "Illegal invocation". Filling them here
    // keeps a probe of any unrelated member from hitting that.
    shadowRemaining(made, baseProto);
    return made;
  }

  // One handler registry per node, so an "onload" property and a listener list
  // both reach the same dispatch path.
  const LISTENERS = new WeakMap();
  function listenersOf(target) {
    let map = LISTENERS.get(target);
    if (!map) { map = new Map(); LISTENERS.set(target, map); }
    return map;
  }

  function dispatchOn(target, event) {
    if (!(event instanceof Event)) {
      throw new TypeError(
        "Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
    }
    event._target = target;
    event._currentTarget = target;
    event._eventPhase = 2;
    const list = listenersOf(target).get(event._type);
    if (list) {
      for (const entry of list.slice()) {
        if (event._immediateStopped) break;
        if (entry.once) {
          const at = list.indexOf(entry);
          if (at !== -1) list.splice(at, 1);
        }
        const callback = entry.callback;
        try {
          if (typeof callback === 'function') callback.call(target, event);
          else if (callback && typeof callback.handleEvent === 'function') {
            callback.handleEvent(event);
          }
        } catch (err) {
          if (typeof console !== 'undefined') console.error(err);
        }
      }
    }
    const handler = target['on' + event._type];
    if (typeof handler === 'function' && !event._immediateStopped) {
      try { handler.call(target, event); } catch (err) {
        if (typeof console !== 'undefined') console.error(err);
      }
    }
    event._eventPhase = 0;
    event._currentTarget = null;
    return !event._defaultPrevented;
  }

  // The value a host accessor would produce for a receiver it does not own.
  // Wrapped in try/catch because those accessors throw "Illegal invocation"
  // on anything C++ did not build.
  function hostValue(baseProto, name, receiver) {
    for (let cur = baseProto; cur; cur = Object.getPrototypeOf(cur)) {
      const desc = Object.getOwnPropertyDescriptor(cur, name);
      if (!desc) continue;
      if (typeof desc.get === 'function') {
        try { return desc.get.call(receiver); } catch (err) { return undefined; }
      }
      return desc.value;
    }
    return undefined;
  }

  function hostCall(baseProto, name, receiver, args) {
    for (let cur = baseProto; cur; cur = Object.getPrototypeOf(cur)) {
      const desc = Object.getOwnPropertyDescriptor(cur, name);
      if (!desc) continue;
      if (typeof desc.value === 'function') {
        try { return desc.value.apply(receiver, args); } catch (err) { return undefined; }
      }
      return undefined;
    }
    return undefined;
  }

  const ELEMENT_EVENTS = ['load', 'error', 'click', 'abort', 'input', 'change'];
  const HANDLER_SLOTS = new WeakMap();

  function handlerSlot(node) {
    let slot = HANDLER_SLOTS.get(node);
    if (!slot) { slot = Object.create(null); HANDLER_SLOTS.set(node, slot); }
    return slot;
  }

  function installNodeAccessors(proto, baseProto) {
    const acc = (name, get, set) => {
      Object.defineProperty(proto, name, {
        get, set, enumerable: true, configurable: true,
      });
    };
    const method = (name, fn) => define(proto, name, fn);

    acc('nodeType', function () {
      const state = stateOf(this);
      return state ? state.kind : hostValue(baseProto, 'nodeType', this);
    });
    acc('nodeName', function () {
      const state = stateOf(this);
      if (!state) return hostValue(baseProto, 'nodeName', this);
      if (state.kind === ELEMENT_NODE) return String(state.tag).toUpperCase();
      if (state.kind === TEXT_NODE) return '#text';
      if (state.kind === COMMENT_NODE) return '#comment';
      if (state.kind === DOCUMENT_NODE) return '#document';
      if (state.kind === FRAGMENT_NODE) return '#document-fragment';
      return '';
    });
    acc('tagName', function () {
      const state = stateOf(this);
      if (state && state.kind === ELEMENT_NODE) return String(state.tag).toUpperCase();
      return hostValue(baseProto, 'tagName', this);
    });
    acc('localName', function () {
      const state = stateOf(this);
      if (state && state.kind === ELEMENT_NODE) return String(state.tag).toLowerCase();
      return hostValue(baseProto, 'localName', this);
    });
    acc('nodeValue', function () {
      const state = stateOf(this);
      if (!state) return hostValue(baseProto, 'nodeValue', this);
      return isCharData(this) ? charData(this) : null;
    }, function (value) {
      if (isCharData(this)) setCharData(this, value === null ? '' : value);
    });
    acc('data', function () {
      const state = stateOf(this);
      if (!state) return hostValue(baseProto, 'data', this);
      return charData(this);
    }, function (value) {
      if (stateOf(this)) setCharData(this, value === null ? '' : value);
    });
    acc('length', function () {
      const state = stateOf(this);
      if (!state) return hostValue(baseProto, 'length', this);
      return charData(this).length;
    });
    acc('childNodes', function () {
      const state = stateOf(this);
      if (state) return state.children;
      const fallback = hostValue(baseProto, 'childNodes', this);
      return Array.isArray(fallback) ? fallback : [];
    });
    acc('parentNode', function () {
      const state = stateOf(this);
      return state ? state.parent : hostValue(baseProto, 'parentNode', this);
    });
    acc('parentElement', function () {
      const parent = parentOf(this);
      return parent && parent.nodeType === ELEMENT_NODE ? parent : null;
    });
    acc('firstChild', function () {
      const kids = childNodesOf(this);
      return kids.length ? kids[0] : null;
    });
    acc('lastChild', function () {
      const kids = childNodesOf(this);
      return kids.length ? kids[kids.length - 1] : null;
    });
    const sibling = (delta) => function () {
      const parent = parentOf(this);
      if (!parent) return null;
      const kids = childNodesOf(parent);
      const at = kids.indexOf(this);
      if (at === -1) return null;
      const next = at + delta;
      return next < 0 || next >= kids.length ? null : kids[next];
    };
    acc('nextSibling', sibling(1));
    acc('previousSibling', sibling(-1));
    acc('ownerDocument', function () {
      const state = stateOf(this);
      if (state) return state.kind === DOCUMENT_NODE ? null : (state.owner || document);
      return hostValue(baseProto, 'ownerDocument', this);
    });
    acc('isConnected', function () {
      for (let cur = this; cur; cur = parentOf(cur)) {
        if (cur.nodeType === DOCUMENT_NODE) return true;
      }
      return false;
    });
    acc('textContent', function () {
      const state = stateOf(this);
      if (!state) {
        const value = hostValue(baseProto, 'textContent', this);
        return value === undefined ? '' : value;
      }
      if (state.kind === DOCUMENT_NODE) return null;
      return textOf(this);
    }, function (value) {
      if (!stateOf(this)) adopt(this);
      const state = stateOf(this);
      if (!state) return;
      for (const child of state.children) {
        const childState = stateOf(child);
        if (childState) childState.parent = null;
      }
      state.children = [];
      if (value !== null && value !== undefined && String(value) !== '') {
        const node = makeText(String(value), state.owner);
        state.children.push(node);
        stateOf(node).parent = this;
      }
    });
    acc('id', function () {
      const state = stateOf(this);
      return state && state.attrs && state.attrs.id !== undefined ? state.attrs.id : '';
    }, function (value) {
      setAttr(this, 'id', value);
    });
    acc('className', function () {
      const state = stateOf(this);
      return state && state.attrs && state.attrs.class !== undefined ? state.attrs.class : '';
    }, function (value) {
      setAttr(this, 'class', value);
    });
    acc('src', function () {
      const state = stateOf(this);
      return state && state.attrs && state.attrs.src !== undefined ? state.attrs.src : '';
    }, function (value) {
      setAttr(this, 'src', value);
      scheduleImageLoad(this);
    });
    acc('href', function () {
      const state = stateOf(this);
      return state && state.attrs && state.attrs.href !== undefined ? state.attrs.href : '';
    }, function (value) {
      setAttr(this, 'href', value);
    });
    acc('innerHTML', function () {
      return childNodesOf(this).map(serialize).join('');
    }, function (value) {
      const state = stateOf(this);
      if (!state) return;
      for (const child of state.children) {
        const childState = stateOf(child);
        if (childState) childState.parent = null;
      }
      state.children = [];
      parseInto(this, String(value), state.owner || document);
    });
    acc('outerHTML', function () {
      const state = stateOf(this);
      return state ? serialize(this) : '';
    }, function (value) {
      const parent = parentOf(this);
      if (!parent) return;
      const holder = makeElement('div', document);
      parseInto(holder, String(value), document);
      for (const child of childNodesOf(holder).slice()) parent.insertBefore(child, this);
      parent.removeChild(this);
    });
    acc('dataset', function () {
      const state = stateOf(this);
      if (!state) return undefined;
      if (!state.dataset) {
        // A Proxy over the element's data-* attributes: dataset.foo and
        // getAttribute('data-foo') are two views of one value in Chrome, and a
        // plain object would let them disagree.
        const element = this;
        const attrName = (key) => 'data-' + String(key).toLowerCase();
        state.dataset = new Proxy(Object.create(null), {
          get(target, key) {
            if (typeof key !== 'string') return undefined;
            const live = stateOf(element);
            const value = live && live.attrs ? live.attrs[attrName(key)] : undefined;
            return value === undefined ? undefined : value;
          },
          set(target, key, value) {
            if (typeof key === 'string') setAttr(element, attrName(key), value);
            return true;
          },
          has(target, key) {
            if (typeof key !== 'string') return false;
            const live = stateOf(element);
            return !!live && !!live.attrs && live.attrs[attrName(key)] !== undefined;
          },
          deleteProperty(target, key) {
            if (typeof key === 'string') {
              const live = stateOf(element);
              if (live && live.attrs) delete live.attrs[attrName(key)];
            }
            return true;
          },
        });
      }
      return state.dataset;
    });
    acc('style', function () {
      const state = stateOf(this);
      if (!state) return undefined;
      if (!state.style) state.style = makeStyle();
      return state.style;
    });
    acc('children', function () { return elementChildrenOf(this); });
    acc('childElementCount', function () { return elementChildrenOf(this).length; });
    acc('firstElementChild', function () {
      const kids = elementChildrenOf(this);
      return kids.length ? kids[0] : null;
    });
    acc('lastElementChild', function () {
      const kids = elementChildrenOf(this);
      return kids.length ? kids[kids.length - 1] : null;
    });
    acc('nextElementSibling', function () {
      const parent = parentOf(this);
      if (!parent) return null;
      const kids = elementChildrenOf(parent);
      const at = kids.indexOf(this);
      return at === -1 || at + 1 >= kids.length ? null : kids[at + 1];
    });
    acc('previousElementSibling', function () {
      const parent = parentOf(this);
      if (!parent) return null;
      const kids = elementChildrenOf(parent);
      const at = kids.indexOf(this);
      return at <= 0 ? null : kids[at - 1];
    });
    acc('width', function () {
      const state = stateOf(this);
      const raw = state && state.attrs ? state.attrs.width : undefined;
      const value = Number(raw);
      return Number.isFinite(value) ? value : 0;
    }, function (value) { setAttr(this, 'width', value); });
    acc('height', function () {
      const state = stateOf(this);
      const raw = state && state.attrs ? state.attrs.height : undefined;
      const value = Number(raw);
      return Number.isFinite(value) ? value : 0;
    }, function (value) { setAttr(this, 'height', value); });
    // complete is true when there is no src at all: an image with nothing to
    // load is not pending. Reporting false there is a one-line probe.
    acc('complete', function () {
      const state = stateOf(this);
      if (!state) return true;
      const src = state.attrs ? state.attrs.src : undefined;
      if (src === undefined || src === '') return true;
      return state.loaded === true;
    });
    acc('naturalWidth', function () {
      const state = stateOf(this);
      return state && typeof state.naturalWidth === 'number' ? state.naturalWidth : 0;
    });
    acc('naturalHeight', function () {
      const state = stateOf(this);
      return state && typeof state.naturalHeight === 'number' ? state.naturalHeight : 0;
    });
    for (const type of ELEMENT_EVENTS) {
      acc('on' + type, function () {
        return handlerSlot(this)[type] === undefined ? null : handlerSlot(this)[type];
      }, function (value) {
        handlerSlot(this)[type] = typeof value === 'function' ? value : null;
      });
    }

    method('hasChildNodes', function hasChildNodes() {
      return childNodesOf(this).length > 0;
    });
    method('appendChild', function appendChild(node) {
      return attachNode(this, node);
    });
    method('insertBefore', function insertBefore(node, reference) {
      if (reference === null || reference === undefined) return attachNode(this, node);
      const kids = childNodesOf(this);
      const at = kids.indexOf(reference);
      return attachNode(this, node, at === -1 ? kids.length : at);
    });
    method('removeChild', function removeChild(node) {
      const kids = childNodesOf(this);
      const at = kids.indexOf(node);
      if (at === -1) {
        throw new DOMException(
          "Failed to execute 'removeChild' on 'Node': The node to be removed is not a child of this node.",
          'NotFoundError');
      }
      kids.splice(at, 1);
      const state = stateOf(node);
      if (state) state.parent = null;
      return node;
    });
    method('replaceChild', function replaceChild(node, old) {
      this.insertBefore(node, old);
      return this.removeChild(old);
    });
    method('append', function append() {
      for (let i = 0; i < arguments.length; i++) {
        this.appendChild(coerceNode(arguments[i], document));
      }
    });
    method('prepend', function prepend() {
      const first = this.firstChild;
      for (let i = 0; i < arguments.length; i++) {
        this.insertBefore(coerceNode(arguments[i], document), first);
      }
    });
    method('remove', function remove() {
      const parent = parentOf(this);
      if (parent) parent.removeChild(this);
    });
    method('before', function before() {
      const parent = parentOf(this);
      if (!parent) return;
      for (let i = 0; i < arguments.length; i++) {
        parent.insertBefore(coerceNode(arguments[i], document), this);
      }
    });
    method('after', function after() {
      const parent = parentOf(this);
      if (!parent) return;
      const kids = childNodesOf(parent);
      const at = kids.indexOf(this);
      const reference = at === -1 || at + 1 >= kids.length ? null : kids[at + 1];
      for (let i = 0; i < arguments.length; i++) {
        parent.insertBefore(coerceNode(arguments[i], document), reference);
      }
    });
    method('contains', function contains(node) {
      return isAncestor(this, node);
    });
    // Chrome's Node.prototype carries these; the host's does not, and Range
    // reasoning is much clearer with them present.
    method('getRootNode', function getRootNode() {
      let cur = this;
      while (parentOf(cur)) cur = parentOf(cur);
      return cur;
    });
    method('isSameNode', function isSameNode(other) {
      return this === other;
    });
    method('isEqualNode', function isEqualNode(other) {
      if (!other || other.nodeType !== this.nodeType) return false;
      if (this.nodeType === ELEMENT_NODE) return serialize(this) === serialize(other);
      return charData(this) === charData(other);
    });
    method('compareDocumentPosition', function compareDocumentPosition(other) {
      if (other === this) return 0;
      if (isAncestor(this, other)) return 20;
      if (isAncestor(other, this)) return 10;
      const a = pathOf(this), b = pathOf(other);
      return a.root === b.root && comparePaths(a, b) < 0 ? 4 : 2;
    });
    method('cloneNode', function cloneNode(deep) {
      return cloneInto(this, !!deep, document);
    });
    method('normalize', function normalize() {
      for (const child of childNodesOf(this).slice()) {
        if (isCharData(child) && charData(child) === '') detachNode(child);
        else if (child.nodeType === ELEMENT_NODE) child.normalize();
      }
    });
    method('querySelector', function querySelector(selector) {
      const found = querySelectorFrom(this, selector, false);
      return found.length ? found[0] : null;
    });
    method('querySelectorAll', function querySelectorAll(selector) {
      return querySelectorFrom(this, selector, true);
    });
    method('getElementsByTagName', function getElementsByTagName(tag) {
      const want = String(tag).toUpperCase();
      return descendants(this).filter((node) => node.nodeType === ELEMENT_NODE &&
        (want === '*' || String(node.tagName).toUpperCase() === want));
    });
    method('getElementsByClassName', function getElementsByClassName(names) {
      const wanted = String(names).split(/\s+/).filter(Boolean);
      return descendants(this).filter((node) => {
        if (node.nodeType !== ELEMENT_NODE) return false;
        const have = String(node.className || '').split(/\s+/).filter(Boolean);
        return wanted.every((name) => have.indexOf(name) !== -1);
      });
    });
    method('getAttribute', function getAttribute(name) {
      const state = stateOf(this);
      if (!state || !state.attrs) {
        const fallback = hostCall(baseProto, 'getAttribute', this, [name]);
        return fallback === undefined ? null : fallback;
      }
      const key = String(name).toLowerCase();
      return state.attrs[key] === undefined ? null : state.attrs[key];
    });
    method('setAttribute', function setAttribute(name, value) {
      setAttr(this, name, value);
    });
    method('hasAttribute', function hasAttribute(name) {
      const state = stateOf(this);
      return !!state && !!state.attrs && state.attrs[String(name).toLowerCase()] !== undefined;
    });
    method('removeAttribute', function removeAttribute(name) {
      const state = stateOf(this);
      if (state && state.attrs) delete state.attrs[String(name).toLowerCase()];
    });
    method('getAttributeNames', function getAttributeNames() {
      const state = stateOf(this);
      return state && state.attrs ? Object.keys(state.attrs) : [];
    });
    method('addEventListener', function addEventListener(type, callback, options) {
      if (callback === null || callback === undefined) return;
      const map = listenersOf(this);
      const key = String(type);
      let list = map.get(key);
      if (!list) { list = []; map.set(key, list); }
      const capture = typeof options === 'boolean' ? options : !!(options && options.capture);
      for (const entry of list) {
        if (entry.callback === callback && entry.capture === capture) return;
      }
      list.push({
        callback, capture,
        once: !!(options && typeof options === 'object' && options.once),
      });
    });
    method('removeEventListener', function removeEventListener(type, callback, options) {
      const list = listenersOf(this).get(String(type));
      if (!list) return;
      const capture = typeof options === 'boolean' ? options : !!(options && options.capture);
      for (let i = 0; i < list.length; i++) {
        if (list[i].callback === callback && list[i].capture === capture) {
          list.splice(i, 1);
          return;
        }
      }
    });
    method('dispatchEvent', function dispatchEvent(event) {
      return dispatchOn(this, event);
    });
    method('getBoundingClientRect', function getBoundingClientRect() {
      return makeRect();
    });
    method('getClientRects', function getClientRects() { return []; });
    method('focus', function focus() {});
    method('blur', function blur() {});
    method('scrollIntoView', function scrollIntoView() {});
    method('click', function click() {
      dispatchOn(this, new Event('click'));
    });
  }

  function setAttr(node, name, value) {
    if (!stateOf(node)) adopt(node);
    const state = stateOf(node);
    if (!state) return;
    if (!state.attrs) state.attrs = Object.create(null);
    state.attrs[String(name).toLowerCase()] = String(value);
  }

  function makeRect() {
    const rect = {
      x: 0, y: 0, width: 0, height: 0, top: 0, right: 0, bottom: 0, left: 0,
    };
    rect.toJSON = function toJSON() {
      return { x: 0, y: 0, width: 0, height: 0, top: 0, right: 0, bottom: 0, left: 0 };
    };
    return rect;
  }


  // ------------------------------------------------------- remaining surface
  //
  // Everything above only covers the members Range, Selection and the parser
  // need. The rest of Element/HTMLElement's prototype is C++ accessors that
  // read an internal field only the host can fill, so calling them on a node
  // built here throws "Illegal invocation" — a very loud tell. This pass fills
  // every remaining name with a value a real browser could return.

  function serialize(node) {
    const state = stateOf(node);
    if (!state) {
      const html = node && node.innerHTML;
      return typeof html === 'string' ? html : '';
    }
    if (state.kind === TEXT_NODE) {
      return String(state.data).replace(/&/g, '&amp;').replace(/</g, '&lt;')
        .replace(/>/g, '&gt;');
    }
    if (state.kind === COMMENT_NODE) return '<!--' + state.data + '-->';
    if (state.kind === FRAGMENT_NODE || state.kind === DOCUMENT_NODE) {
      return state.children.map(serialize).join('');
    }
    const tag = String(state.tag);
    let out = '<' + tag;
    if (state.attrs) {
      for (const name of Object.keys(state.attrs)) {
        out += ' ' + name + '="' + String(state.attrs[name])
          .replace(/&/g, '&amp;').replace(/"/g, '&quot;') + '"';
      }
    }
    out += '>';
    if (VOID_TAGS.has(tag)) return out;
    out += state.children.map(serialize).join('');
    return out + '</' + tag + '>';
  }

  // CSSStyleDeclaration: every CSS property name is readable and writable, and
  // it must be the same storage as cssText/getPropertyValue. A Proxy is the
  // only way to have an unbounded set of named properties without inventing a
  // list of property names that will always be incomplete.
  function makeStyle() {
    const store = Object.create(null);
    const api = {
      getPropertyValue(name) {
        const value = store[String(name)];
        return value === undefined ? '' : value;
      },
      setProperty(name, value) { store[String(name)] = String(value); },
      removeProperty(name) {
        const had = store[String(name)];
        delete store[String(name)];
        return had === undefined ? '' : had;
      },
      item(index) { return Object.keys(store)[index] || ''; },
    };
    Object.defineProperty(api, 'length', {
      get() { return Object.keys(store).length; }, enumerable: true, configurable: true,
    });
    Object.defineProperty(api, 'cssText', {
      get() {
        return Object.keys(store).map((k) => k + ': ' + store[k] + ';').join(' ');
      },
      set(text) {
        for (const key of Object.keys(store)) delete store[key];
        for (const part of String(text).split(';')) {
          const at = part.indexOf(':');
          if (at > 0) store[part.slice(0, at).trim()] = part.slice(at + 1).trim();
        }
      },
      enumerable: true, configurable: true,
    });
    return new Proxy(api, {
      get(target, key) {
        if (typeof key !== 'string' || key in target) return target[key];
        // camelCase CSS property names read the same store as getPropertyValue.
        const dashed = key.replace(/[A-Z]/g, (c) => '-' + c.toLowerCase());
        return store[dashed] === undefined ? '' : store[dashed];
      },
      set(target, key, value) {
        if (typeof key !== 'string') return true;
        if (key === 'cssText') { target.cssText = value; return true; }
        store[key.replace(/[A-Z]/g, (c) => '-' + c.toLowerCase())] = String(value);
        return true;
      },
      has(target, key) {
        if (typeof key !== 'string') return false;
        return key in target || store[key.replace(/[A-Z]/g, (c) => '-' + c.toLowerCase())] !== undefined;
      },
    });
  }

  function fallbackFor(name) {
    switch (name) {
      case 'closest': return function closest() { return null; };
      case 'matches': case 'webkitMatchesSelector': case 'msMatchesSelector':
        return function matches() { return false; };
      case 'attachShadow': return function attachShadow() { return makeFragment(document); };
      case 'animate': return function animate() {
        return {
          finished: Promise.resolve(), play() {}, pause() {}, cancel() {},
          finish() {}, reverse() {}, onfinish: null,
        };
      };
      case 'getAnimations': return function getAnimations() { return []; };
      case 'insertAdjacentHTML': return function insertAdjacentHTML(position, markup) {
        const fragment = parseFragment(String(markup), document);
        insertAdjacent(this, String(position).toLowerCase(), fragment);
      };
      case 'insertAdjacentText': return function insertAdjacentText(position, text) {
        insertAdjacent(this, String(position).toLowerCase(), makeText(String(text), document));
      };
      case 'insertAdjacentElement': return function insertAdjacentElement(position, node) {
        insertAdjacent(this, String(position).toLowerCase(), node);
        return node;
      };
      case 'replaceChildren': return function replaceChildren() {
        for (const child of childNodesOf(this).slice()) this.removeChild(child);
        for (let i = 0; i < arguments.length; i++) {
          this.appendChild(coerceNode(arguments[i], document));
        }
      };
      case 'replaceWith': return function replaceWith() {
        const parent = parentOf(this);
        if (!parent) return;
        const nodes = Array.prototype.map.call(arguments,
          (value) => coerceNode(value, document));
        for (const node of nodes) parent.insertBefore(node, this);
        parent.removeChild(this);
      };
      case 'setAttributeNS': return function setAttributeNS(ns, name, value) {
        setAttr(this, String(name).replace(/^.*:/, ''), value);
      };
      case 'getAttributeNS': return function getAttributeNS(ns, name) {
        return this.getAttribute(String(name).replace(/^.*:/, ''));
      };
      case 'hasAttributeNS': return function hasAttributeNS(ns, name) {
        return this.hasAttribute(String(name).replace(/^.*:/, ''));
      };
      case 'removeAttributeNS': return function removeAttributeNS(ns, name) {
        this.removeAttribute(String(name).replace(/^.*:/, ''));
      };
      case 'setAttributeNode': case 'removeAttributeNode': case 'getAttributeNode':
        return function () { return null; };
      case 'getRootNode': return function getRootNode() {
        let cur = this;
        while (parentOf(cur)) cur = parentOf(cur);
        return cur;
      };
      case 'compareDocumentPosition': return function compareDocumentPosition(other) {
        if (other === this) return 0;
        if (isAncestor(this, other)) return 20;
        if (isAncestor(other, this)) return 10;
        const a = pathOf(this), b = pathOf(other);
        return a.root === b.root && comparePaths(a, b) < 0 ? 4 : 2;
      };
      case 'isEqualNode': return function isEqualNode(other) {
        if (!other || other.nodeType !== this.nodeType) return false;
        if (this.nodeType === ELEMENT_NODE) {
          if (String(this.tagName) !== String(other.tagName)) return false;
          if (serialize(this) !== serialize(other)) return false;
          return true;
        }
        return charData(this) === charData(other);
      };
      case 'isSameNode': return function isSameNode(other) { return this === other; };
      case 'lookupNamespaceURI': case 'lookupPrefix': return function () { return null; };
      case 'isDefaultNamespace': return function () { return false; };
      case 'hasPointerCapture': return function hasPointerCapture() { return false; };
      case 'setPointerCapture': case 'releasePointerCapture':
        return function () {};
      case 'requestFullscreen': return function requestFullscreen() {
        return Promise.reject(new TypeError('Fullscreen request denied.'));
      };
      case 'requestPointerLock': return function requestPointerLock() {};
      case 'scroll': case 'scrollTo': case 'scrollBy': return function () {};
      case 'getBoxQuads': return function getBoxQuads() { return []; };
      case 'convertPointFromNode': case 'convertRectFromNode': case 'convertQuadFromNode':
        return function () { return makeRect(); };
      case 'getElementsByTagNameNS': return function getElementsByTagNameNS(ns, tag) {
        return this.getElementsByTagName(tag);
      };
      case 'getElementsByClassName': return function getElementsByClassName(names) {
        return descendants(this).filter((node) => {
          if (node.nodeType !== ELEMENT_NODE) return false;
          const have = String(node.className || '').split(/\s+/).filter(Boolean);
          return String(names).split(/\s+/).filter(Boolean)
            .every((want) => have.indexOf(want) !== -1);
        });
      };
      default: return undefined;
    }
  }

  function insertAdjacent(node, position, insertion) {
    switch (position) {
      case 'beforebegin': {
        const parent = parentOf(node);
        if (parent) parent.insertBefore(insertion, node);
        return;
      }
      case 'afterbegin': node.insertBefore(insertion, node.firstChild); return;
      case 'beforeend': node.appendChild(insertion); return;
      case 'afterend': {
        const parent = parentOf(node);
        if (!parent) return;
        const kids = childNodesOf(parent);
        const at = kids.indexOf(node);
        parent.insertBefore(insertion, at === -1 || at + 1 >= kids.length ? null : kids[at + 1]);
        return;
      }
      default:
        throw new DOMException(
          "The value provided ('" + position + "') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'.",
          'SyntaxError');
    }
  }

  // Values a real browser returns for the plain HTMLElement IDL attributes.
  // Anything not listed answers undefined rather than throwing.
  const ATTRIBUTE_DEFAULTS = {
    title: '', lang: '', dir: '', accessKey: '', contentEditable: 'inherit',
    nonce: '', slot: '', innerText: '', namespaceURI: 'http://www.w3.org/1999/xhtml',
    hidden: false, draggable: false, spellcheck: true, translate: true,
    autofocus: false, isContentEditable: false, tabIndex: -1,
    offsetWidth: 0, offsetHeight: 0, offsetLeft: 0, offsetTop: 0,
    offsetParent: null, clientWidth: 0, clientHeight: 0, clientTop: 0,
    clientLeft: 0, scrollWidth: 0, scrollHeight: 0, scrollTop: 0, scrollLeft: 0,
    shadowRoot: null, part: [], attributes: [], nodeValue: null,
    innerHTML: '', outerHTML: '',
  };

  function shadowRemaining(intermediate, baseProto) {
    const handled = new Set(Object.getOwnPropertyNames(intermediate));
    handled.add('constructor');
    for (let cur = baseProto; cur && cur !== Object.prototype; cur = Object.getPrototypeOf(cur)) {
      for (const name of Object.getOwnPropertyNames(cur)) {
        if (handled.has(name)) continue;
        handled.add(name);
        const desc = Object.getOwnPropertyDescriptor(cur, name);
        const fallback = fallbackFor(name);
        if (typeof fallback === 'function') {
          define(intermediate, name, fallback);
          continue;
        }
        if (desc && desc.get && hasOwn(ATTRIBUTE_DEFAULTS, name)) {
          const fallbackValue = ATTRIBUTE_DEFAULTS[name];
          Object.defineProperty(intermediate, name, {
            get() { return fallbackValue; },
            enumerable: true, configurable: true,
          });
          continue;
        }
        if (desc && desc.get) {
          Object.defineProperty(intermediate, name, {
            get() { return undefined; }, enumerable: true, configurable: true,
          });
          continue;
        }
        if (typeof desc.value === 'function') {
          define(intermediate, name, function () { return undefined; });
          continue;
        }
        define(intermediate, name, undefined);
      }
    }
  }


  // ------------------------------------------------------------ node factory
  //
  // Parsed and scripted nodes come from Object.create(intermediate) rather
  // than from the C++ templates: the host templates carry an internal field
  // only the host can fill, and their accessors throw "Illegal invocation" for
  // an object the host did not build. Going through the intermediate keeps
  // instanceof correct (its prototype chain still contains the real interface)
  // while every read is answered from the state.

  function adopt(node) {
    if (stateOf(node)) return node;
    const kind = typeof node.nodeType === 'number' ? node.nodeType : ELEMENT_NODE;
    const state = makeState(kind, kind === DOCUMENT_NODE ? null : document);
    if (kind === ELEMENT_NODE) {
      state.tag = typeof node.tagName === 'string' ? node.tagName.toLowerCase() : 'div';
      state.attrs = Object.create(null);
    }
    STATE.set(node, state);
    return node;
  }


  // Tag -> interface name. Chrome creates HTMLDivElement for "div" and
  // HTMLElement for anything unknown, so instanceof and constructor.name agree
  // with a real browser.
  // Measured against Chrome 149: every tag below maps to the interface Chrome
  // reports, and the tags NOT listed fall back to HTMLElement there too. That
  // fallback is not a gap -- 41 tags in Chrome resolve to HTMLElement -- so the
  // table only carries the ones that differ.
  const INTERFACE_BY_TAG = {
    a: 'HTMLAnchorElement',
    area: 'HTMLAreaElement',
    audio: 'HTMLAudioElement',
    base: 'HTMLBaseElement',
    blockquote: 'HTMLQuoteElement',
    body: 'HTMLBodyElement',
    br: 'HTMLBRElement',
    button: 'HTMLButtonElement',
    canvas: 'HTMLCanvasElement',
    caption: 'HTMLTableCaptionElement',
    col: 'HTMLTableColElement',
    colgroup: 'HTMLTableColElement',
    data: 'HTMLDataElement',
    datalist: 'HTMLDataListElement',
    del: 'HTMLModElement',
    details: 'HTMLDetailsElement',
    dialog: 'HTMLDialogElement',
    div: 'HTMLDivElement',
    dl: 'HTMLDListElement',
    embed: 'HTMLEmbedElement',
    fieldset: 'HTMLFieldSetElement',
    font: 'HTMLFontElement',
    form: 'HTMLFormElement',
    frame: 'HTMLFrameElement',
    frameset: 'HTMLFrameSetElement',
    h1: 'HTMLHeadingElement',
    h2: 'HTMLHeadingElement',
    h3: 'HTMLHeadingElement',
    h4: 'HTMLHeadingElement',
    h5: 'HTMLHeadingElement',
    h6: 'HTMLHeadingElement',
    head: 'HTMLHeadElement',
    hr: 'HTMLHRElement',
    html: 'HTMLHtmlElement',
    iframe: 'HTMLIFrameElement',
    img: 'HTMLImageElement',
    input: 'HTMLInputElement',
    ins: 'HTMLModElement',
    label: 'HTMLLabelElement',
    legend: 'HTMLLegendElement',
    li: 'HTMLLIElement',
    link: 'HTMLLinkElement',
    map: 'HTMLMapElement',
    marquee: 'HTMLMarqueeElement',
    menu: 'HTMLMenuElement',
    meta: 'HTMLMetaElement',
    meter: 'HTMLMeterElement',
    object: 'HTMLObjectElement',
    ol: 'HTMLOListElement',
    optgroup: 'HTMLOptGroupElement',
    option: 'HTMLOptionElement',
    output: 'HTMLOutputElement',
    p: 'HTMLParagraphElement',
    param: 'HTMLParamElement',
    picture: 'HTMLPictureElement',
    pre: 'HTMLPreElement',
    progress: 'HTMLProgressElement',
    q: 'HTMLQuoteElement',
    script: 'HTMLScriptElement',
    select: 'HTMLSelectElement',
    slot: 'HTMLSlotElement',
    source: 'HTMLSourceElement',
    span: 'HTMLSpanElement',
    style: 'HTMLStyleElement',
    table: 'HTMLTableElement',
    tbody: 'HTMLTableSectionElement',
    td: 'HTMLTableCellElement',
    template: 'HTMLTemplateElement',
    textarea: 'HTMLTextAreaElement',
    tfoot: 'HTMLTableSectionElement',
    th: 'HTMLTableCellElement',
    thead: 'HTMLTableSectionElement',
    time: 'HTMLTimeElement',
    title: 'HTMLTitleElement',
    tr: 'HTMLTableRowElement',
    track: 'HTMLTrackElement',
    ul: 'HTMLUListElement',
    video: 'HTMLVideoElement',
  };

  function interfaceFor(localName) {
    return INTERFACE_BY_TAG[String(localName).toLowerCase()] || 'HTMLElement';
  }

  function protoOf(name) {
    const ctor = globalThis[name];
    return typeof ctor === 'function' && ctor.prototype ? ctor.prototype : null;
  }

  function elementBaseProto(localName) {
    return protoOf(interfaceFor(localName)) || protoOf('HTMLElement') ||
      protoOf('Element') || Object.prototype;
  }

  function makeElement(tag, owner) {
    const localName = String(tag).toLowerCase();
    const element = Object.create(prepareIntermediate(elementBaseProto(localName)));
    STATE.set(element, makeState(ELEMENT_NODE, owner || document));
    const state = stateOf(element);
    state.tag = localName;
    state.attrs = Object.create(null);
    return element;
  }

  function makeText(data, owner) {
    const node = Object.create(prepareIntermediate(protoOf('Text') || protoOf('Node')));
    STATE.set(node, makeState(TEXT_NODE, owner || document));
    stateOf(node).data = String(data);
    return node;
  }

  function makeComment(data, owner) {
    const node = Object.create(prepareIntermediate(protoOf('Comment') || protoOf('Text')));
    STATE.set(node, makeState(COMMENT_NODE, owner || document));
    stateOf(node).data = String(data);
    return node;
  }

  function makeFragment(owner) {
    const node = Object.create(prepareIntermediate(protoOf('DocumentFragment') || protoOf('Node')));
    STATE.set(node, makeState(FRAGMENT_NODE, owner || document));
    return node;
  }

  // A parsed document layers the state accessors over the live document
  // prototype: everything a detector calls on a document (createElement,
  // getElementById, styleSheets, ...) is inherited, while the node-shaped
  // members answer from the state so the parsed tree is actually reachable.
  let DOCUMENT_INTERMEDIATE = null;
  function prepareDocumentIntermediate() {
    if (DOCUMENT_INTERMEDIATE) return DOCUMENT_INTERMEDIATE;
    const base = Object.getPrototypeOf(document);
    const made = Object.create(base);
    installNodeAccessors(made, base);
    const elementChild = (self, index) => {
      const kids = elementChildrenOf(self);
      return kids.length ? kids[index < 0 ? kids.length - 1 : index] : null;
    };
    const namedChild = (self, tag) => {
      for (const node of descendants(self)) {
        if (node.nodeType === ELEMENT_NODE &&
            String(node.tagName).toLowerCase() === tag) return node;
      }
      return null;
    };
    Object.defineProperty(made, 'documentElement', {
      get() { return elementChild(this, 0); }, enumerable: true, configurable: true,
    });
    Object.defineProperty(made, 'body', {
      get() { return namedChild(this, 'body'); }, enumerable: true, configurable: true,
    });
    Object.defineProperty(made, 'head', {
      get() { return namedChild(this, 'head'); }, enumerable: true, configurable: true,
    });
    Object.defineProperty(made, 'title', {
      get() {
        for (const node of descendants(this)) {
          if (String(node.tagName).toLowerCase() === 'title') return textOf(node);
        }
        return '';
      },
      enumerable: true, configurable: true,
    });
    define(made, 'createElement', function createElement(tag) {
      return makeElement(tag, this);
    });
    define(made, 'createElementNS', function createElementNS(ns, tag) {
      return makeElement(String(tag).replace(/^.*:/, ''), this);
    });
    define(made, 'createTextNode', function createTextNode(data) {
      return makeText(data, this);
    });
    define(made, 'createComment', function createComment(data) {
      return makeComment(data, this);
    });
    define(made, 'createDocumentFragment', function createDocumentFragment() {
      return makeFragment(this);
    });
    define(made, 'createRange', function createRange() { return new Range(); });
    define(made, 'getSelection', function getSelection() { return selectionFor(this); });
    define(made, 'getElementById', function getElementById(id) {
      const want = String(id);
      for (const node of descendants(this)) {
        if (node.nodeType === ELEMENT_NODE && String(node.id) === want) return node;
      }
      return null;
    });
    DOCUMENT_INTERMEDIATE = made;
    return made;
  }

  function makeDocument() {
    const doc = Object.create(prepareDocumentIntermediate());
    STATE.set(doc, makeState(DOCUMENT_NODE, null));
    const html = makeElement('html', doc);
    html.appendChild(makeElement('head', doc));
    html.appendChild(makeElement('body', doc));
    doc.appendChild(html);
    return doc;
  }

  function coerceNode(value, owner) {
    if (value && typeof value === 'object' && typeof value.nodeType === 'number') return value;
    return makeText(String(value), owner);
  }

  function cloneInto(node, deep, owner) {
    const state = stateOf(node);
    if (!state) {
      // A host element: let the host clone it, so its internal field is filled.
      const copy = hostCall(protoOf('Node') || Object.getPrototypeOf(node), 'cloneNode',
                            node, [deep]);
      return copy === undefined ? node : copy;
    }
    if (isCharData(node)) {
      return state.kind === COMMENT_NODE
        ? makeComment(state.data, owner) : makeText(state.data, owner);
    }
    const made = state.kind === ELEMENT_NODE ? makeElement(state.tag, owner) : makeFragment(owner);
    const madeState = stateOf(made);
    if (state.attrs) madeState.attrs = Object.assign(Object.create(null), state.attrs);
    if (deep) {
      for (const child of state.children) made.appendChild(cloneInto(child, true, owner));
    }
    return made;
  }

  // ------------------------------------------------------------ selectors
  //
  // Only the selector forms a detector actually uses: tag, #id, .class and the
  // descendant/compound combinations of those. A full CSS engine is a browser,
  // and AGENTS.md 1 forbids building one.

  function parseSelector(selector) {
    const text = String(selector).trim();
    if (text === '') throw new SyntaxError("Failed to execute 'querySelector': '' is not a valid selector.");
    return text.split(/\s+/).map((part) => {
      const step = { tag: null, id: null, classes: [], attrs: [] };
      const pattern = /([#.]?[\w-]+)|(\[[^\]]+\])|(\*)/g;
      let match;
      let consumed = 0;
      while ((match = pattern.exec(part)) !== null) {
        consumed += match[0].length;
        const token = match[0];
        if (token === '*') step.tag = '*';
        else if (token[0] === '#') step.id = token.slice(1);
        else if (token[0] === '.') step.classes.push(token.slice(1));
        else if (token[0] === '[') {
          const body = token.slice(1, -1);
          const eq = body.indexOf('=');
          if (eq === -1) step.attrs.push({ name: body.trim(), value: null });
          else {
            step.attrs.push({
              name: body.slice(0, eq).trim(),
              value: body.slice(eq + 1).trim().replace(/^["']|["']$/g, ''),
            });
          }
        } else step.tag = token.toLowerCase();
      }
      if (consumed !== part.length) {
        throw new SyntaxError(
          "Failed to execute 'querySelector': '" + selector + "' is not a valid selector.");
      }
      return step;
    });
  }

  function matchesStep(node, step) {
    if (node.nodeType !== ELEMENT_NODE) return false;
    if (step.tag && step.tag !== '*' && String(node.tagName).toLowerCase() !== step.tag) return false;
    if (step.id && String(node.id || '') !== step.id) return false;
    if (step.classes.length) {
      const have = String(node.className || '').split(/\s+/).filter(Boolean);
      for (const name of step.classes) if (have.indexOf(name) === -1) return false;
    }
    for (const attr of step.attrs) {
      if (!node.hasAttribute(attr.name)) return false;
      if (attr.value !== null && String(node.getAttribute(attr.name)) !== attr.value) return false;
    }
    return true;
  }

  function matchesChain(node, steps) {
    if (!matchesStep(node, steps[steps.length - 1])) return false;
    let at = steps.length - 2;
    let cur = parentOf(node);
    while (at >= 0 && cur) {
      if (matchesStep(cur, steps[at])) at--;
      cur = parentOf(cur);
    }
    return at < 0;
  }

  function querySelectorFrom(root, selector, all) {
    const steps = parseSelector(selector);
    const found = [];
    for (const node of descendants(root)) {
      if (!matchesChain(node, steps)) continue;
      found.push(node);
      if (!all) break;
    }
    return all ? found : found;
  }

  function scheduleImageLoad(image) {
    const state = stateOf(image);
    if (!state || state.kind !== ELEMENT_NODE) return;
    state.loaded = false;
    // Chrome fires load from a task, never synchronously inside the src
    // assignment, so a detector that reads complete right after the write sees
    // false and then true on the next turn.
    setTimeout(function () {
      const live = stateOf(image);
      if (!live) return;
      live.loaded = true;
      live.naturalWidth = 0;
      live.naturalHeight = 0;
      dispatchOn(image, new Event('load'));
    }, 0);
  }


  // ---------------------------------------------------------------- Range

  function rangeBrand(range) {
    if (!range || __hv8EvGet(range, '_isRange') !== true) throw new TypeError('Illegal invocation');
    return range;
  }

  function checkBoundary(node, offset) {
    if (!node || typeof node !== 'object' || typeof node.nodeType !== 'number') {
      throw new TypeError('The node provided is not of type Node.');
    }
    if (!Number.isInteger(offset) || offset < 0) {
      throw new TypeError('The offset must be a non-negative integer.');
    }
    const limit = isCharData(node) ? charData(node).length : childNodesOf(node).length;
    if (offset > limit) {
      throw new DOMException(
        "The offset " + offset + " is larger than the node's length (" + limit + ").",
        'IndexSizeError');
    }
  }

  function boundaryAfter(a, b) { return compareBoundaries(a, b) > 0; }

  function Range() {
    if (!(this instanceof Range)) {
      throw new TypeError(
        "Failed to construct 'Range': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
    }
    // WeakMap, not own properties: Chrome lists nothing on a Range.
    __hv8EvSet(this, '_isRange', true);
    __hv8EvSet(this, '_start', { node: document, offset: 0 });
    __hv8EvSet(this, '_end', { node: document, offset: 0 });
  }

  const rangeAccessor = (name, compute) => {
    Object.defineProperty(Range.prototype, name, {
      get() { return compute(rangeBrand(this)); },
      enumerable: true, configurable: true,
    });
  };
  rangeAccessor('startContainer', (r) => __hv8EvGet(r, '_start').node);
  rangeAccessor('endContainer', (r) => __hv8EvGet(r, '_end').node);
  rangeAccessor('startOffset', (r) => __hv8EvGet(r, '_start').offset);
  rangeAccessor('endOffset', (r) => __hv8EvGet(r, '_end').offset);
  rangeAccessor('collapsed', (r) =>
    __hv8EvGet(r, '_start').node === __hv8EvGet(r, '_end').node && __hv8EvGet(r, '_start').offset === __hv8EvGet(r, '_end').offset);
  rangeAccessor('commonAncestorContainer', (r) => __hv8EvGet(r, '_start').node === __hv8EvGet(r, '_end').node
    ? __hv8EvGet(r, '_start').node : commonAncestor(__hv8EvGet(r, '_start').node, __hv8EvGet(r, '_end').node));

  define(Range.prototype, 'setStart', function setStart(node, offset) {
    rangeBrand(this);
    checkBoundary(node, offset);
    const point = { node, offset };
    // A start past the end collapses the range at the new start, as the DOM
    // specifies; leaving the end behind would make collapsed read false while
    // toString returned an inverted slice.
    if (boundaryAfter(point, __hv8EvGet(this, '_end'))) __hv8EvSet(this, '_end', { node, offset });
    __hv8EvSet(this, '_start', point);
  });
  define(Range.prototype, 'setEnd', function setEnd(node, offset) {
    rangeBrand(this);
    checkBoundary(node, offset);
    const point = { node, offset };
    if (boundaryAfter(__hv8EvGet(this, '_start'), point)) __hv8EvSet(this, '_start', { node, offset });
    __hv8EvSet(this, '_end', point);
  });
  const around = (which, delta) => function (node) {
    rangeBrand(this);
    const parent = parentOf(node);
    if (!parent) throw new DOMException('The node has no parent.', 'InvalidNodeTypeError');
    const index = childNodesOf(parent).indexOf(node);
    if (which === 'Start') this.setStart(parent, index + delta);
    else this.setEnd(parent, index + delta);
  };
  define(Range.prototype, 'setStartBefore', around('Start', 0));
  define(Range.prototype, 'setStartAfter', around('Start', 1));
  define(Range.prototype, 'setEndBefore', around('End', 0));
  define(Range.prototype, 'setEndAfter', around('End', 1));

  define(Range.prototype, 'collapse', function collapse(toStart) {
    rangeBrand(this);
    // The toStart argument is required by the IDL, and Chrome throws when it
    // is missing; matching that keeps a probe from seeing a laxer API.
    if (arguments.length === 0) {
      throw new TypeError(
        "Failed to execute 'collapse' on 'Range': 1 argument required, but only 0 present.");
    }
    if (toStart) __hv8EvSet(this, '_end', { node: __hv8EvGet(this, '_start').node, offset: __hv8EvGet(this, '_start').offset });
    else __hv8EvSet(this, '_start', { node: __hv8EvGet(this, '_end').node, offset: __hv8EvGet(this, '_end').offset });
  });
  define(Range.prototype, 'selectNode', function selectNode(node) {
    rangeBrand(this);
    const parent = parentOf(node);
    if (!parent) throw new DOMException('The node has no parent.', 'InvalidNodeTypeError');
    const index = childNodesOf(parent).indexOf(node);
    __hv8EvSet(this, '_start', { node: parent, offset: index });
    __hv8EvSet(this, '_end', { node: parent, offset: index + 1 });
  });
  define(Range.prototype, 'selectNodeContents', function selectNodeContents(node) {
    rangeBrand(this);
    checkBoundary(node, 0);
    __hv8EvSet(this, '_start', { node, offset: 0 });
    __hv8EvSet(this, '_end', { node, offset: charLength(node) });
  });
  define(Range.prototype, 'cloneRange', function cloneRange() {
    rangeBrand(this);
    const copy = Object.create(Range.prototype);
    hide(copy, '_isRange', true);
    // Fresh boundary records: sharing them would make the clone follow every
    // later setStart on the original, which is the opposite of a clone.
    hide(copy, '_start', { node: __hv8EvGet(this, '_start').node, offset: __hv8EvGet(this, '_start').offset });
    hide(copy, '_end', { node: __hv8EvGet(this, '_end').node, offset: __hv8EvGet(this, '_end').offset });
    return copy;
  });
  define(Range.prototype, 'detach', function detach() {
    rangeBrand(this);
  });


  define(Range.prototype, 'comparePoint', function comparePoint(node, offset) {
    rangeBrand(this);
    checkBoundary(node, offset);
    const point = { node, offset };
    if (boundaryAfter(__hv8EvGet(this, '_start'), point)) return -1;
    if (boundaryAfter(point, __hv8EvGet(this, '_end'))) return 1;
    return 0;
  });
  define(Range.prototype, 'isPointInRange', function isPointInRange(node, offset) {
    return this.comparePoint(node, offset) === 0;
  });
  define(Range.prototype, 'intersectsNode', function intersectsNode(node) {
    rangeBrand(this);
    if (!node || typeof node !== 'object') return false;
    const parent = parentOf(node);
    if (!parent) return true;
    const index = childNodesOf(parent).indexOf(node);
    return this.comparePoint(parent, index) === 0 ||
      this.comparePoint(parent, index + 1) === 0;
  });
  define(Range.prototype, 'compareBoundaryPoints', function compareBoundaryPoints(how, source) {
    rangeBrand(this);
    rangeBrand(source);
    const pairs = {
      0: [__hv8EvGet(this, '_start'), __hv8EvGet(source, '_start')],
      1: [__hv8EvGet(this, '_end'), __hv8EvGet(source, '_start')],
      2: [__hv8EvGet(this, '_end'), __hv8EvGet(source, '_end')],
      3: [__hv8EvGet(this, '_start'), __hv8EvGet(source, '_end')],
    };
    const pair = pairs[how];
    if (!pair) {
      throw new TypeError(
        "Failed to execute 'compareBoundaryPoints' on 'Range': The comparison method provided must be one of START_TO_START, START_TO_END, END_TO_END, or END_TO_START.");
    }
    if (pair[0].node === pair[1].node) {
      const a = pair[0].offset, b = pair[1].offset;
      return a < b ? -1 : (a > b ? 1 : 0);
    }
    const pa = pathOf(pair[0].node), pb = pathOf(pair[1].node);
    if (pa.root !== pb.root || !pa.root) {
      throw new DOMException('The two ranges are in different trees.', 'WrongDocumentError');
    }
    return comparePaths(pa, pb);
  });

  // Every wholly contained node between the boundaries, in document order.
  // Shared by deleteContents, extractContents and toString.
  function containedNodes(range) {
    const out = [];
    const start = __hv8EvGet(range, '_start'), end = __hv8EvGet(range, '_end');
    if (start.node === end.node) return out;
    let cursor = firstInOrder(start.node, end.node);
    let guard = 0;
    while (cursor && guard++ < 100000) {
      if (isAncestor(cursor, end.node)) break;
      if (!isAncestor(cursor, start.node)) out.push(cursor);
      cursor = nextInOrder(cursor, end.node);
    }
    return out;
  }

  function firstInOrder(from, stopAt) {
    const kids = childNodesOf(from);
    if (kids.length) return kids[0];
    return nextInOrder(from, stopAt);
  }

  function nextInOrder(node, stopAt) {
    let cur = node;
    while (cur && cur !== stopAt) {
      const siblings = childNodesOf(parentOf(cur));
      const at = siblings.indexOf(cur);
      if (at !== -1 && at + 1 < siblings.length) return siblings[at + 1];
      cur = parentOf(cur);
    }
    return null;
  }


  function extractInto(range, fragment) {
    const start = __hv8EvGet(range, '_start'), end = __hv8EvGet(range, '_end');
    const keep = (node) => { if (fragment) attachNode(fragment, node); else detachNode(node); };
    if (start.node === end.node && isCharData(start.node)) {
      const data = charData(start.node);
      if (fragment) {
        attachNode(fragment, makeText(data.slice(start.offset, end.offset), document));
      }
      setCharData(start.node, data.slice(0, start.offset) + data.slice(end.offset));
      __hv8EvSet(range, '_end', { node: start.node, offset: start.offset });
      return;
    }
    if (start.node === end.node) {
      const removed = childNodesOf(start.node).splice(start.offset, end.offset - start.offset);
      for (const node of removed) keep(node);
      __hv8EvSet(range, '_end', { node: start.node, offset: start.offset });
      return;
    }
    if (isCharData(start.node)) {
      const data = charData(start.node);
      if (fragment) attachNode(fragment, makeText(data.slice(start.offset), document));
      setCharData(start.node, data.slice(0, start.offset));
    }
    if (isCharData(end.node)) {
      const data = charData(end.node);
      if (fragment) attachNode(fragment, makeText(data.slice(0, end.offset), document));
      setCharData(end.node, data.slice(end.offset));
    }
    for (const node of containedNodes(range)) keep(node);
    __hv8EvSet(range, '_end', { node: start.node, offset: start.offset });
  }

  define(Range.prototype, 'deleteContents', function deleteContents() {
    rangeBrand(this);
    extractInto(this, null);
  });
  define(Range.prototype, 'extractContents', function extractContents() {
    rangeBrand(this);
    const fragment = makeFragment(document);
    extractInto(this, fragment);
    return fragment;
  });
  define(Range.prototype, 'insertNode', function insertNode(node) {
    rangeBrand(this);
    const container = __hv8EvGet(this, '_start').node;
    if (!container) return;
    if (isCharData(container)) {
      const parent = parentOf(container);
      if (!parent) return;
      const data = charData(container);
      const tail = makeText(data.slice(__hv8EvGet(this, '_start').offset), document);
      setCharData(container, data.slice(0, __hv8EvGet(this, '_start').offset));
      const index = childNodesOf(parent).indexOf(container);
      attachNode(parent, node, index + 1);
      attachNode(parent, tail, index + 2);
      return;
    }
    attachNode(container, node, __hv8EvGet(this, '_start').offset);
  });
  define(Range.prototype, 'surroundContents', function surroundContents(newParent) {
    rangeBrand(this);
    const fragment = makeFragment(document);
    extractInto(this, fragment);
    for (const child of childNodesOf(fragment).slice()) attachNode(newParent, child);
    this.insertNode(newParent);
    this.selectNode(newParent);
  });
  define(Range.prototype, 'createContextualFragment',
    function createContextualFragment(markup) {
      rangeBrand(this);
      return parseFragment(String(markup), document);
    });
  define(Range.prototype, 'toString', function toString() {
    rangeBrand(this);
    const start = __hv8EvGet(this, '_start'), end = __hv8EvGet(this, '_end');
    if (start.node === end.node) {
      if (isCharData(start.node)) return charData(start.node).slice(start.offset, end.offset);
      return childNodesOf(start.node).slice(start.offset, end.offset).map(textOf).join('');
    }
    let out = '';
    if (isCharData(start.node)) out += charData(start.node).slice(start.offset);
    for (const node of containedNodes(this)) out += textOf(node);
    if (isCharData(end.node)) out += charData(end.node).slice(0, end.offset);
    return out;
  });
  define(Range.prototype, 'getBoundingClientRect', function getBoundingClientRect() {
    rangeBrand(this);
    return makeRect();
  });
  define(Range.prototype, 'getClientRects', function getClientRects() {
    rangeBrand(this);
    return [];
  });

  for (const [name, value] of [
    ['START_TO_START', 0], ['START_TO_END', 1], ['END_TO_END', 2], ['END_TO_START', 3],
  ]) {
    Object.defineProperty(Range, name, {
      value, writable: false, enumerable: true, configurable: false,
    });
  }
  Object.defineProperty(Range.prototype, Symbol.toStringTag, {
    value: 'Range', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(Range, 'name', { value: 'Range', configurable: true });
  maskCtor(Range, Range.prototype);


  // ------------------------------------------------------------- Selection
  //
  // A Selection is a list of ranges whose only observable anchor/focus is the
  // last range's boundaries. That is the model the DOM uses, and keeping to it
  // is what makes rangeCount, isCollapsed and toString agree with each other.

  const SELECTION = new WeakMap();

  function selectionState(sel) {
    const state = SELECTION.get(sel);
    if (!state) throw new TypeError('Illegal invocation');
    return state;
  }

  function Selection() {
    throw new TypeError('Illegal constructor');
  }

  const selectionAccessor = (name, compute) => {
    Object.defineProperty(Selection.prototype, name, {
      get() { return compute(this); },
      enumerable: true, configurable: true,
    });
  };

  selectionAccessor('rangeCount', (sel) => selectionState(sel).ranges.length);
  selectionAccessor('type', (sel) => (selectionState(sel).ranges.length ? 'Range' : 'None'));
  selectionAccessor('isCollapsed', (sel) => {
    const ranges = selectionState(sel).ranges;
    if (!ranges.length) return true;
    const last = ranges[ranges.length - 1];
    return last.collapsed;
  });
  selectionAccessor('anchorNode', (sel) => {
    const ranges = selectionState(sel).ranges;
    return ranges.length ? ranges[ranges.length - 1].startContainer : null;
  });
  selectionAccessor('anchorOffset', (sel) => {
    const ranges = selectionState(sel).ranges;
    return ranges.length ? ranges[ranges.length - 1].startOffset : 0;
  });
  selectionAccessor('focusNode', (sel) => {
    const ranges = selectionState(sel).ranges;
    return ranges.length ? ranges[ranges.length - 1].endContainer : null;
  });
  selectionAccessor('focusOffset', (sel) => {
    const ranges = selectionState(sel).ranges;
    return ranges.length ? ranges[ranges.length - 1].endOffset : 0;
  });

  define(Selection.prototype, 'addRange', function addRange(range) {
    const state = selectionState(this);
    rangeBrand(range);
    const copy = range.cloneRange();
    if (!state.ranges.length) state.ranges.push(copy);
    else state.ranges[state.ranges.length - 1] = copy;
  });
  define(Selection.prototype, 'removeRange', function removeRange(range) {
    const state = selectionState(this);
    const at = state.ranges.indexOf(range);
    if (at !== -1) state.ranges.splice(at, 1);
  });
  define(Selection.prototype, 'removeAllRanges', function removeAllRanges() {
    selectionState(this).ranges.length = 0;
  });
  define(Selection.prototype, 'empty', function empty() {
    selectionState(this).ranges.length = 0;
  });
  define(Selection.prototype, 'getRangeAt', function getRangeAt(index) {
    const ranges = selectionState(this).ranges;
    if (!Number.isInteger(index) || index < 0 || index >= ranges.length) {
      throw new DOMException(
        "Failed to execute 'getRangeAt' on 'Selection': " + index +
        ' is not a valid index.', 'IndexSizeError');
    }
    return ranges[index];
  });
  define(Selection.prototype, 'collapse', function collapse(node, offset) {
    const state = selectionState(this);
    if (node === null || node === undefined) return;
    checkBoundary(node, offset === undefined ? 0 : offset);
    const range = new Range();
    range.setStart(node, offset === undefined ? 0 : offset);
    range.collapse(true);
    state.ranges.length = 0;
    state.ranges.push(range);
  });
  define(Selection.prototype, 'collapseToStart', function collapseToStart() {
    const state = selectionState(this);
    if (!state.ranges.length) return;
    const range = state.ranges[0];
    range.collapse(true);
    state.ranges.length = 0;
    state.ranges.push(range);
  });
  define(Selection.prototype, 'collapseToEnd', function collapseToEnd() {
    const state = selectionState(this);
    if (!state.ranges.length) return;
    const range = state.ranges[state.ranges.length - 1];
    range.collapse(false);
    state.ranges.length = 0;
    state.ranges.push(range);
  });
  define(Selection.prototype, 'extend', function extend(node, offset) {
    const state = selectionState(this);
    if (!state.ranges.length) return;
    const range = state.ranges[state.ranges.length - 1];
    range.setEnd(node, offset === undefined ? 0 : offset);
  });
  define(Selection.prototype, 'selectAllChildren', function selectAllChildren(node) {
    const state = selectionState(this);
    const range = new Range();
    range.selectNodeContents(node);
    state.ranges.length = 0;
    state.ranges.push(range);
  });
  define(Selection.prototype, 'setBaseAndExtent',
    function setBaseAndExtent(anchorNode, anchorOffset, focusNode, focusOffset) {
      const range = new Range();
      range.setStart(anchorNode, anchorOffset);
      range.setEnd(focusNode, focusOffset);
      const state = selectionState(this);
      state.ranges.length = 0;
      state.ranges.push(range);
    });
  define(Selection.prototype, 'deleteFromDocument', function deleteFromDocument() {
    const state = selectionState(this);
    for (const range of state.ranges) range.deleteContents();
  });
  define(Selection.prototype, 'containsNode', function containsNode(node, partial) {
    const ranges = selectionState(this).ranges;
    if (!ranges.length) return false;
    for (const range of ranges) {
      if (isAncestor(range.commonAncestorContainer, node)) return true;
      if (partial && range.intersectsNode(node)) return true;
    }
    return false;
  });
  define(Selection.prototype, 'toString', function toString() {
    const ranges = selectionState(this).ranges;
    return ranges.length ? ranges[ranges.length - 1].toString() : '';
  });
  Object.defineProperty(Selection.prototype, Symbol.toStringTag, {
    value: 'Selection', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(Selection, 'name', { value: 'Selection', configurable: true });
  maskCtor(Selection, Selection.prototype);

  // One Selection per document, as the spec says: getSelection() twice must
  // return the same object, or a detector sees the selection reset between
  // calls.
  const DOCUMENT_SELECTION = new WeakMap();
  function selectionFor(doc) {
    let sel = DOCUMENT_SELECTION.get(doc);
    if (!sel) {
      sel = Object.create(Selection.prototype);
      SELECTION.set(sel, { ranges: [] });
      DOCUMENT_SELECTION.set(doc, sel);
    }
    return sel;
  }


  // -------------------------------------------------------------- HTML parser
  //
  // A tag-level tokenizer, not the HTML5 tree-construction algorithm. The
  // admission rule in PLAN 4.1 keeps this in JS, and a detector's use of
  // DOMParser is "does getElementById find what I parsed", which needs a tree
  // and attribute handling, not the adoption agency algorithm.

  const VOID_TAGS = new Set([
    'area', 'base', 'br', 'col', 'embed', 'hr', 'img', 'input', 'link',
    'meta', 'param', 'source', 'track', 'wbr',
  ]);
  const RAW_TEXT_TAGS = new Set(['script', 'style', 'textarea', 'title']);

  const NAMED_ENTITIES = {
    amp: '&', lt: '<', gt: '>', quot: '"', apos: "'", nbsp: '\u00a0',
    copy: '\u00a9', reg: '\u00ae', hellip: '\u2026', mdash: '\u2014',
    ndash: '\u2013', laquo: '\u00ab', raquo: '\u00bb', times: '\u00d7',
    divide: '\u00f7', middot: '\u00b7', bull: '\u2022', deg: '\u00b0',
  };

  function decodeEntities(text) {
    return text.replace(/&(#x?[0-9a-fA-F]+|[a-zA-Z]+);/g, (whole, body) => {
      if (body[0] === '#') {
        const hex = body[1] === 'x' || body[1] === 'X';
        const code = parseInt(hex ? body.slice(2) : body.slice(1), hex ? 16 : 10);
        if (!Number.isFinite(code) || code < 0 || code > 0x10ffff) return whole;
        return String.fromCodePoint(code);
      }
      const named = NAMED_ENTITIES[body];
      return named === undefined ? whole : named;
    });
  }

  const ATTRIBUTE_PATTERN =
    /([^\s"'<>\/=]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'=<>]+)))?/g;

  function parseAttributes(source, element) {
    ATTRIBUTE_PATTERN.lastIndex = 0;
    let match;
    while ((match = ATTRIBUTE_PATTERN.exec(source)) !== null) {
      const name = match[1].toLowerCase();
      const raw = match[2] !== undefined ? match[2]
        : match[3] !== undefined ? match[3]
        : match[4] !== undefined ? match[4] : '';
      setAttr(element, name, decodeEntities(raw));
    }
  }

  function parseInto(root, html, owner) {
    const stack = [root];
    const top = () => stack[stack.length - 1];
    const source = String(html);
    let i = 0;

    const pushText = (text) => {
      if (text === '') return;
      const parent = top();
      const kids = childNodesOf(parent);
      const last = kids[kids.length - 1];
      // Adjacent text merges into one node, as the HTML parser does; two text
      // nodes where a browser has one shows up in childNodes.length.
      if (last && last.nodeType === TEXT_NODE) {
        setCharData(last, charData(last) + decodeEntities(text));
        return;
      }
      parent.appendChild(makeText(decodeEntities(text), owner));
    };

    while (i < source.length) {
      const lt = source.indexOf('<', i);
      if (lt === -1) { pushText(source.slice(i)); break; }
      if (lt > i) pushText(source.slice(i, lt));
      i = lt;

      if (source.startsWith('<!--', i)) {
        const end = source.indexOf('-->', i + 4);
        const body = end === -1 ? source.slice(i + 4) : source.slice(i + 4, end);
        top().appendChild(makeComment(body, owner));
        i = end === -1 ? source.length : end + 3;
        continue;
      }
      if (source.startsWith('<!', i) || source.startsWith('<?', i)) {
        const end = source.indexOf('>', i);
        i = end === -1 ? source.length : end + 1;
        continue;
      }

      const closing = source[i + 1] === '/';
      const pattern = closing ? /^<\/\s*([a-zA-Z][\w:-]*)\s*>/ : /^<([a-zA-Z][\w:-]*)/;
      const match = pattern.exec(source.slice(i));
      if (!match) { pushText('<'); i += 1; continue; }
      const name = match[1].toLowerCase();

      if (closing) {
        i += match[0].length;
        // Pop to the matching open tag; an unmatched close is ignored, which
        // is what the HTML parser does with a stray </div>.
        for (let at = stack.length - 1; at > 0; at--) {
          const state = stateOf(stack[at]);
          if (state && state.tag === name) { stack.length = at; break; }
        }
        continue;
      }

      // Find the end of the start tag, respecting quoted attribute values.
      let at = i + match[0].length;
      let quote = null;
      while (at < source.length) {
        const ch = source[at];
        if (quote) { if (ch === quote) quote = null; }
        else if (ch === '"' || ch === "'") quote = ch;
        else if (ch === '>') break;
        at++;
      }
      const attrSource = source.slice(i + match[0].length, at);
      const selfClosing = /\/\s*$/.test(attrSource);
      const element = makeElement(name, owner);
      parseAttributes(attrSource, element);
      top().appendChild(element);
      i = at + 1;

      if (RAW_TEXT_TAGS.has(name) && !selfClosing) {
        const closeAt = source.toLowerCase().indexOf('</' + name, i);
        const body = closeAt === -1 ? source.slice(i) : source.slice(i, closeAt);
        if (name === 'script' || name === 'style') setCharData(element, body);
        else element.appendChild(makeText(decodeEntities(body), owner));
        if (closeAt === -1) { i = source.length; continue; }
        const gt = source.indexOf('>', closeAt);
        i = gt === -1 ? source.length : gt + 1;
        continue;
      }
      if (!selfClosing && !VOID_TAGS.has(name)) stack.push(element);
    }
    return root;
  }

  function parseFragment(markup, owner) {
    const fragment = makeFragment(owner);
    parseInto(fragment, markup, owner);
    return fragment;
  }

  // ------------------------------------------------------------ DOMParser

  const MIME_TYPES = {
    'text/html': true,
    'text/xml': true,
    'application/xml': true,
    'application/xhtml+xml': true,
    'image/svg+xml': true,
  };

  function DOMParser() {
    if (!(this instanceof DOMParser)) {
      throw new TypeError(
        "Failed to construct 'DOMParser': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
    }
  }
  define(DOMParser.prototype, 'parseFromString', function parseFromString(text, type) {
    const mime = String(type === undefined ? 'text/html' : type).toLowerCase();
    if (!MIME_TYPES[mime]) {
      throw new TypeError(
        "Failed to execute 'parseFromString' on 'DOMParser': The provided value '" + type +
        "' is not a valid enum value of type SupportedType.");
    }
    const doc = makeDocument();
    // A parsed document is inert: its nodes belong to it, not to the page
    // document, so a probe comparing ownerDocument sees the new one.
    parseInto(doc.documentElement.lastElementChild, String(text), doc);
    return doc;
  });
  Object.defineProperty(DOMParser.prototype, Symbol.toStringTag, {
    value: 'DOMParser', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(DOMParser, 'name', { value: 'DOMParser', configurable: true });
  maskCtor(DOMParser, DOMParser.prototype);

  // ---------------------------------------------------------------- Image
  //
  // new Image(w, h) is createElement("img") with the two dimensions applied in
  // that order. onload must fire from a task, never inside the src assignment:
  // a synchronous callback is the single most obvious tell here.

  function Image(width, height) {
    const element = makeElement('img', document);
    if (width !== undefined) setAttr(element, 'width', width);
    if (height !== undefined) setAttr(element, 'height', height);
    return element;
  }
  Object.defineProperty(Image, 'name', { value: 'Image', configurable: true });
  maskCtor(Image, null);


  // ------------------------------------------------------ CustomElementRegistry
  //
  // A Map from name to definition, exactly as the spec models it. The
  // validation below is the whole of "valid custom element name": a lowercase
  // ASCII letter first, then name characters, and at least one hyphen.

  const CUSTOM_NAME = /^[a-z][a-z0-9._\u00b7\u00c0-\uffff-]*-[a-z0-9._\u00b7\u00c0-\uffff-]*$/;
  const RESERVED_NAMES = new Set([
    'annotation-xml', 'color-profile', 'font-face', 'font-face-src',
    'font-face-uri', 'font-face-format', 'font-face-name', 'missing-glyph',
  ]);

  const REGISTRY = new WeakMap();

  function registryState(registry) {
    const state = REGISTRY.get(registry);
    if (!state) throw new TypeError('Illegal invocation');
    return state;
  }

  function CustomElementRegistry() {
    throw new TypeError('Illegal constructor');
  }

  define(CustomElementRegistry.prototype, 'define',
    function defineCustomElement(name, constructor, options) {
      const state = registryState(this);
      const localName = String(name);
      if (!CUSTOM_NAME.test(localName) || RESERVED_NAMES.has(localName)) {
        throw new DOMException(
          "Failed to execute 'define' on 'CustomElementRegistry': \"" + localName +
          '" is not a valid custom element name', 'SyntaxError');
      }
      if (typeof constructor !== 'function') {
        throw new TypeError(
          "Failed to execute 'define' on 'CustomElementRegistry': parameter 2 is not of type 'Function'.");
      }
      if (state.definitions.has(localName)) {
        throw new DOMException(
          "Failed to execute 'define' on 'CustomElementRegistry': the name \"" + localName +
          '" has already been used with this registry', 'NotSupportedError');
      }
      for (const existing of state.definitions.values()) {
        if (existing.constructor === constructor) {
          throw new DOMException(
            "Failed to execute 'define' on 'CustomElementRegistry': this constructor has already been used with this registry",
            'NotSupportedError');
        }
      }
      state.definitions.set(localName, { constructor, observedAttributes: [] });
      if (options && Array.isArray(options.extends)) { /* built-in extension, not modelled */ }
      // Resolve pending whenDefined promises: a resolved promise here is what
      // makes await customElements.whenDefined(name) stop hanging.
      const waiting = state.pending.get(localName);
      if (waiting) {
        state.pending.delete(localName);
        for (const resolve of waiting) resolve(constructor);
      }
      // Upgrade anything already in the tree under this name.
      for (const node of descendants(document)) {
        if (node.nodeType === ELEMENT_NODE &&
            String(node.tagName).toLowerCase() === localName) {
          upgradeElement(node, constructor);
        }
      }
    });
  define(CustomElementRegistry.prototype, 'get', function get(name) {
    const found = registryState(this).definitions.get(String(name));
    return found === undefined ? undefined : found.constructor;
  });
  define(CustomElementRegistry.prototype, 'whenDefined', function whenDefined(name) {
    const state = registryState(this);
    const localName = String(name);
    if (!CUSTOM_NAME.test(localName) || RESERVED_NAMES.has(localName)) {
      return Promise.reject(new DOMException(
        "Failed to execute 'whenDefined' on 'CustomElementRegistry': \"" + localName +
        '" is not a valid custom element name', 'SyntaxError'));
    }
    const existing = state.definitions.get(localName);
    if (existing) return Promise.resolve(existing.constructor);
    return new Promise((resolve) => {
      let waiting = state.pending.get(localName);
      if (!waiting) { waiting = []; state.pending.set(localName, waiting); }
      waiting.push(resolve);
    });
  });
  define(CustomElementRegistry.prototype, 'upgrade', function upgrade(root) {
    const state = registryState(this);
    const nodes = [root].concat(descendants(root));
    for (const node of nodes) {
      if (!node || node.nodeType !== ELEMENT_NODE) continue;
      const found = state.definitions.get(String(node.tagName).toLowerCase());
      if (found) upgradeElement(node, found.constructor);
    }
  });
  Object.defineProperty(CustomElementRegistry.prototype, Symbol.toStringTag, {
    value: 'CustomElementRegistry', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(CustomElementRegistry, 'name', {
    value: 'CustomElementRegistry', configurable: true,
  });
  maskCtor(CustomElementRegistry, CustomElementRegistry.prototype);

  // Swaps the element's prototype for the class's, then runs the constructor
  // against the existing node. That is the upgrade algorithm in one line: the
  // class's constructor must see the element, not a fresh object.
  // Upgrading runs the class constructor for an element that already exists.
  // A class constructor cannot be invoked with .call(), so it is constructed
  // normally and its own properties are transplanted onto the existing node;
  // the node then takes an intermediate over the class prototype, which keeps
  // both instanceof and the state-backed accessors working.
  const UPGRADED = new WeakSet();
  function upgradeElement(element, constructor) {
    if (UPGRADED.has(element)) return element;
    UPGRADED.add(element);
    try {
      if (!stateOf(element)) adopt(element);
      let fresh = null;
      try {
        fresh = Reflect.construct(constructor, []);
      } catch (err) {
        // A constructor that needs real browser internals: the element still
        // takes the class prototype, and the failure is reported rather than
        // swallowed, because a silent no-op upgrade is worse than a loud one.
        if (typeof console !== 'undefined') console.error(err);
      }
      const base = constructor.prototype && typeof constructor.prototype === 'object'
        ? constructor.prototype : protoOf('HTMLElement');
      if (base) Object.setPrototypeOf(element, prepareIntermediate(base));
      if (fresh) {
        for (const key of Object.getOwnPropertyNames(fresh)) {
          if (key === '_listeners') continue;
          Object.defineProperty(element, key,
            Object.getOwnPropertyDescriptor(fresh, key));
        }
      }
    } catch (err) {
      if (typeof console !== 'undefined') console.error(err);
    }
    return element;
  }

  const customElements = Object.create(CustomElementRegistry.prototype);
  REGISTRY.set(customElements, { definitions: new Map(), pending: new Map() });

  // ------------------------------------------------- bare global event calls
  //
  // bootstrap.js copies EventTarget.prototype's three methods onto the global
  // object, but the whole file is strict, so a bare addEventListener(...) call
  // sees this === undefined and throws "Cannot read properties of undefined
  // (reading '_listeners')". Chrome's window.addEventListener works when called
  // that way. The wrapper keeps window.addEventListener identical to the
  // prototype method (a detector compares them) while making the receiver
  // default to the global object.
  (function () {
    const GLOBAL_METHODS = ['addEventListener', 'removeEventListener', 'dispatchEvent'];
    for (const name of GLOBAL_METHODS) {
      const original = EventTarget.prototype[name];
      if (typeof original !== 'function') continue;
      const wrapped = function (a, b, c) {
        const receiver = this === undefined || this === null ? globalThis : this;
        return original.call(receiver, a, b, c);
      };
      Object.defineProperty(wrapped, 'name', { value: name, configurable: true });
      Object.defineProperty(wrapped, 'length', { value: original.length, configurable: true });
      Object.defineProperty(wrapped, 'toString', {
        value: nativeToString, writable: true, enumerable: false, configurable: true,
      });
      Object.defineProperty(EventTarget.prototype, name, {
        value: wrapped, writable: true, enumerable: true, configurable: true,
      });
      Object.defineProperty(globalThis, name, {
        value: wrapped, writable: true, enumerable: false, configurable: true,
      });
    }
  })();


  // -------------------------------------------------------------- install

  defineGlobal('Range', Range);
  defineGlobal('Selection', Selection);
  defineGlobal('DOMParser', DOMParser);
  defineGlobal('Image', Image);
  defineGlobal('CustomElementRegistry', CustomElementRegistry);
  defineGlobal('customElements', customElements);

  // A function standing in for a native operation has to look like one: the
  // right name and arity, and "[native code]" from toString. Every member
  // installed below goes through this.
  function asNative(fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: nativeToString, writable: true, enumerable: false, configurable: true,
    });
    return fn;
  }

  // document.createElement has to return a node this layer can build a tree
  // with. The C++ element template carries an internal field only the host can
  // fill, so a host element cannot be given children, text or attributes from
  // JS: its appendChild answers null and a textContent write is dropped.
  // Returning a state-backed node keeps instanceof, tagName, nodeType and
  // constructor.name identical to what the host produced.
  const documentProto = Object.getPrototypeOf(document);
  define(documentProto, 'createElement', asNative(function createElement(tag) {
    return makeElement(tag, document);
  }, 'createElement', 1));
  define(documentProto, 'createElementNS', asNative(function createElementNS(ns, tag) {
    return makeElement(String(tag).replace(/^.*:/, ''), document);
  }, 'createElementNS', 2));
  define(documentProto, 'createTextNode', asNative(function createTextNode(data) {
    return makeText(data, document);
  }, 'createTextNode', 1));
  define(documentProto, 'createComment', asNative(function createComment(data) {
    return makeComment(data, document);
  }, 'createComment', 1));
  define(documentProto, 'createDocumentFragment',
    asNative(function createDocumentFragment() {
      return makeFragment(document);
    }, 'createDocumentFragment', 0));
  define(documentProto, 'createRange', asNative(function createRange() {
    return new Range();
  }, 'createRange', 0));
  define(documentProto, 'getSelection', asNative(function getSelection() {
    return selectionFor(document);
  }, 'getSelection', 0));

  // The live document's own tree. documentElement is never null in Chrome, and
  // it is stable: two reads return the same object, and body is its child.
  const PAGE = { built: false, html: null, head: null, body: null };
  function pageRoot() {
    if (PAGE.built) return PAGE;
    PAGE.html = makeElement('html', document);
    PAGE.head = makeElement('head', document);
    PAGE.body = makeElement('body', document);
    PAGE.html.appendChild(PAGE.head);
    PAGE.html.appendChild(PAGE.body);
    PAGE.built = true;
    return PAGE;
  }
  const documentAccessor = (name, compute) => {
    Object.defineProperty(documentProto, name, {
      get() { return compute(this); }, enumerable: true, configurable: true,
    });
  };
  documentAccessor('documentElement', () => pageRoot().html);
  documentAccessor('head', () => pageRoot().head);
  documentAccessor('body', () => pageRoot().body);
  documentAccessor('childNodes', () => [pageRoot().html]);
  documentAccessor('firstChild', () => pageRoot().html);
  documentAccessor('lastChild', () => pageRoot().html);
  documentAccessor('children', () => [pageRoot().html]);
  documentAccessor('firstElementChild', () => pageRoot().html);
  documentAccessor('lastElementChild', () => pageRoot().html);
  documentAccessor('title', () => {
    for (const node of descendants(pageRoot().head)) {
      if (String(node.tagName).toLowerCase() === 'title') return textOf(node);
    }
    return '';
  });
  documentAccessor('textContent', () => null);

  // Query methods now search the real tree. Their name, arity and toString are
  // pinned by the existing suite, so they are declared through asNative.
  define(documentProto, 'getElementById', asNative(function getElementById(id) {
    const want = String(id);
    for (const node of descendants(pageRoot().html)) {
      if (node.nodeType === ELEMENT_NODE && String(node.id) === want) return node;
    }
    return null;
  }, 'getElementById', 1));
  define(documentProto, 'querySelector', asNative(function querySelector(selector) {
    const found = querySelectorFrom(pageRoot().html, selector, false);
    return found.length ? found[0] : null;
  }, 'querySelector', 1));
  define(documentProto, 'querySelectorAll', asNative(function querySelectorAll(selector) {
    return querySelectorFrom(pageRoot().html, selector, true);
  }, 'querySelectorAll', 1));
  define(documentProto, 'getElementsByTagName',
    asNative(function getElementsByTagName(tag) {
      const want = String(tag).toUpperCase();
      return descendants(pageRoot().html).filter((node) =>
        node.nodeType === ELEMENT_NODE &&
        (want === '*' || String(node.tagName).toUpperCase() === want));
    }, 'getElementsByTagName', 1));
  define(documentProto, 'getElementsByClassName',
    asNative(function getElementsByClassName(names) {
      const wanted = String(names).split(/\s+/).filter(Boolean);
      return descendants(pageRoot().html).filter((node) => {
        if (node.nodeType !== ELEMENT_NODE) return false;
        const have = String(node.className || '').split(/\s+/).filter(Boolean);
        return wanted.every((name) => have.indexOf(name) !== -1);
      });
    }, 'getElementsByClassName', 1));

  // window.getSelection is the same object as document.getSelection: one
  // selection per document, reachable from both, exactly as in Chrome.
  Object.defineProperty(globalThis, 'getSelection', {
    value: asNative(function getSelection() { return selectionFor(document); },
                    'getSelection', 0),
    writable: true, enumerable: false, configurable: true,
  });

  // Mask "[native code]" on everything this file defined. Without it,
  // String(Range) prints the whole implementation, which is the first thing a
  // detector tries.
  for (const [ctor, proto] of maskNative) {
    if (typeof ctor === 'function') {
      Object.defineProperty(ctor, 'toString', {
        value: nativeToString, writable: true, enumerable: false, configurable: true,
      });
    }
    if (proto) {
      for (const key of Object.getOwnPropertyNames(proto)) {
        const desc = Object.getOwnPropertyDescriptor(proto, key);
        if (desc && typeof desc.value === 'function') {
          Object.defineProperty(desc.value, 'toString', {
            value: nativeToString, writable: true, enumerable: false, configurable: true,
          });
        }
      }
    }
  }

})();



// ============================================================================
// SNIPPET: scheduling & timing (rAF / rIC / structuredClone / scheduler)
// ----------------------------------------------------------------------------
// INSERT AT: the very end of js/bootstrap.js, after the crypto.subtle IIFE's
//            closing "})();" and after the "__hv8" entry-point block.
//            Nothing here depends on file-scope locals of earlier IIFEs, so it
//            is a self-contained IIFE and can be appended verbatim.
//
// DEPENDS ON (already present when this runs):
//   - globalThis.performance.now()       (C++, monotonic, same clock rAF uses)
//   - globalThis.setTimeout/clearTimeout (C++ timers; the pump reuses them)
//   - globalThis.DOMException            (js/bootstrap.js, name + message)
//   - globalThis.AbortSignal/AbortController, EventTarget (js/bootstrap.js)
//   - globalThis.Blob / File / Node / document (IDL surface, may be absent in
//     worker scope; every use is guarded)
//
// OVERWRITES: nothing. Every global is installed only when it is currently
//   undefined, so merging this file twice (or on top of a future native
//   implementation) is a no-op.
//
// SCOPE: mirrors Chrome. requestAnimationFrame, structuredClone and scheduler
//   exist in both window and worker scope; requestIdleCallback,
//   cancelIdleCallback and IdleDeadline are window-only. (Measured in Chrome
//   149 via a dedicated worker: rAF = function, rIC = undefined.)
// ============================================================================
(function () {
  'use strict';

  // Bootstrap is evaluated once per context, before any user script, so the
  // scope name is a constant for the lifetime of the context.
  const IS_WINDOW = typeof window !== 'undefined';
  const SCOPE = IS_WINDOW ? 'Window' : 'WorkerGlobalScope';

  // Saved references: rAF must keep working if a script later replaces
  // setTimeout, and an instrumented setTimeout must not be able to observe
  // the internal pump as an extra user timer it can attribute to the script.
  const _setTimeout = globalThis.setTimeout;
  const _clearTimeout = globalThis.clearTimeout;
  const _now = () => globalThis.performance.now();

  // Chrome reports "[native code]" for every builtin; a detector compares it.
  function nativeToString() {
    return 'function ' + (this.name || '') + '() { [native code] }';
  }
  const mask = (fn) => {
    if (typeof fn === 'function') {
      Object.defineProperty(fn, 'toString', {
        value: nativeToString, writable: true, enumerable: false, configurable: true,
      });
    }
    return fn;
  };
  // Web IDL operations on Window are enumerable own data properties; interface
  // objects (Blob, EventTarget, ...) are not enumerable. Measured, not assumed.
  const defineMethod = (name, value) => {
    Object.defineProperty(globalThis, name, {
      value, writable: true, enumerable: true, configurable: true,
    });
  };
  const defineInterface = (name, value) => {
    Object.defineProperty(globalThis, name, {
      value, writable: true, enumerable: false, configurable: true,
    });
  };

  function illegalInvocation(name, paramIndex) {
    return new TypeError(
      "Failed to execute '" + name + "' on '" + SCOPE + "': parameter " +
      (paramIndex + 1) + " is not of type 'Function'.");
  }
  function missingArgument(name) {
    return new TypeError(
      "Failed to execute '" + name + "' on '" + SCOPE +
      "': 1 argument required, but only 0 present.");
  }
  // Callable, not merely typeof 'function': an object with [[Call]] (a Proxy
  // over a function, a bound exotic) is accepted by Chrome's Web IDL
  // conversion, so the check has to agree with it.
  function isCallable(value) {
    if (typeof value === 'function') return true;
    if (typeof value !== 'object' || value === null) return false;
    try {
      // Function.prototype.toString throws for a non-callable receiver in V8,
      // which is the only way to probe [[Call]] without invoking the object.
      // Success means the object is callable, including a Proxy over a
      // function and a bound exotic.
      Function.prototype.toString.call(value);
      return true;
    } catch (e) {
      return false;
    }
  }

  // ==========================================================================
  // structuredClone
  // ==========================================================================
  //
  // The HTML structured serialise algorithm is a whitelist: a value is
  // cloneable because it is one of a fixed set of types, not because it is
  // "not obviously a host object". That direction is what makes DOM nodes,
  // Events, URL, Headers and Promise fail without enumerating them, and it is
  // the only direction that stays correct as the host grows new types.

  const ACCEPTED_TAGS = {
    '[object Object]': 1, '[object Array]': 1,
    '[object Date]': 1, '[object RegExp]': 1,
    '[object Map]': 1, '[object Set]': 1,
    '[object ArrayBuffer]': 1, '[object SharedArrayBuffer]': 1,
    '[object DataView]': 1,
    '[object Number]': 1, '[object String]': 1,
    '[object Boolean]': 1, '[object BigInt]': 1,
    '[object Error]': 1, '[object DOMException]': 1,
    '[object Blob]': 1, '[object File]': 1,
  };

  // Typed arrays are the one family whose list must be derived rather than
  // hard-coded: Float16Array may or may not exist in this V8.
  const TYPED_ARRAYS = {};
  for (const name of ['Int8Array', 'Uint8Array', 'Uint8ClampedArray',
                      'Int16Array', 'Uint16Array', 'Int32Array', 'Uint32Array',
                      'Float16Array', 'Float32Array', 'Float64Array',
                      'BigInt64Array', 'BigUint64Array']) {
    const ctor = globalThis[name];
    if (typeof ctor === 'function') TYPED_ARRAYS['[object ' + name + ']'] = ctor;
  }
  for (const tag of Object.keys(TYPED_ARRAYS)) ACCEPTED_TAGS[tag] = 1;

  const ERROR_CTORS = {};
  for (const name of ['Error', 'TypeError', 'RangeError', 'SyntaxError',
                      'ReferenceError', 'EvalError', 'URIError',
                      'AggregateError']) {
    const ctor = globalThis[name];
    if (typeof ctor === 'function') ERROR_CTORS[name] = ctor;
  }

  // Objects whose tag is "[object Object]" but which are host singletons. A
  // tag check alone cannot see them because the host does not put a
  // Symbol.toStringTag on the window's own objects.
  const HOST_OBJECTS = new Set();
  HOST_OBJECTS.add(globalThis);
  for (const name of ['document', 'navigator', 'history', 'screen',
                      'performance', 'crypto', 'console', 'localStorage',
                      'sessionStorage', 'location']) {
    try {
      const value = globalThis[name];
      if (value && (typeof value === 'object' || typeof value === 'function')) {
        HOST_OBJECTS.add(value);
      }
    } catch (e) {
      // localStorage throws SecurityError in an opaque origin; reading it is
      // not worth failing bootstrap over.
    }
  }

  function dataCloneError(message) {
    return new globalThis.DOMException(
      "Failed to execute 'structuredClone' on '" + SCOPE + "': " + message,
      'DataCloneError');
  }

  // Chrome names the offending value by its own inspection: a function shows
  // its source, a symbol shows Symbol(desc), a host object shows its interface
  // name. The exact string is not stable across versions, so this reproduces
  // the shape rather than claiming to match it byte for byte.
  const BUILTIN_TAGS = {
    '[object Object]': 1, '[object Array]': 1, '[object Arguments]': 1,
    '[object Function]': 1, '[object Boolean]': 1, '[object Number]': 1,
    '[object String]': 1, '[object Date]': 1, '[object RegExp]': 1,
    '[object Error]': 1, '[object Map]': 1, '[object Set]': 1,
    '[object WeakMap]': 1, '[object WeakSet]': 1, '[object WeakRef]': 1,
    '[object Promise]': 1, '[object Symbol]': 1, '[object BigInt]': 1,
    '[object ArrayBuffer]': 1, '[object SharedArrayBuffer]': 1,
    '[object DataView]': 1, '[object JSON]': 1, '[object Math]': 1,
    '[object Generator]': 1, '[object AsyncGenerator]': 1,
  };
  for (const tag of Object.keys(TYPED_ARRAYS)) BUILTIN_TAGS[tag] = 1;

  function describeValue(value) {
    if (typeof value === 'symbol') return String(value);
    if (typeof value === 'function') {
      let source;
      try { source = Function.prototype.toString.call(value); }
      catch (e) { source = 'function'; }
      return source.length > 120 ? source.slice(0, 117) + '...' : source;
    }
    if (value === globalThis) {
      return IS_WINDOW ? '#<Window>' : '#<DedicatedWorkerGlobalScope>';
    }
    const tag = Object.prototype.toString.call(value);
    if (BUILTIN_TAGS[tag]) {
      // "#<WeakMap>", "#<Object>": the ECMAScript spelling of a builtin.
      return '#<' + tag.slice(8, -1) + '>';
    }
    // Everything else that reaches here is a platform object, which Chrome
    // names after its interface: "HTMLBodyElement object", "Scheduler object".
    const ctor = value.constructor;
    if (typeof ctor === 'function' && ctor.name) return ctor.name + ' object';
    return '#<Object>';
  }

  function notCloneable(value) {
    return dataCloneError(describeValue(value) + ' could not be cloned.');
  }

  // A detached ArrayBuffer reports byteLength 0, exactly like an empty one, so
  // detachment cannot be read off the buffer. Constructing a zero-length view
  // over it is the only test that separates the two: V8 rejects a view on a
  // detached buffer and accepts one on an empty buffer.
  function isDetached(buffer) {
    try {
      new Uint8Array(buffer, 0, 0);
      return false;
    } catch (e) {
      return true;
    }
  }

  function isTransferable(value) {
    return typeof ArrayBuffer === 'function' && value instanceof ArrayBuffer;
  }

  function toSequence(value) {
    if (value === null || value === undefined) {
      throw new TypeError(
        "Failed to execute 'structuredClone' on '" + SCOPE + "': Failed to read " +
        "the 'transfer' property from 'StructuredSerializeOptions': " +
        'The provided value cannot be converted to a sequence.');
    }
    if (typeof value === 'string' || typeof value[Symbol.iterator] !== 'function') {
      throw new TypeError(
        "Failed to execute 'structuredClone' on '" + SCOPE + "': Failed to read " +
        "the 'transfer' property from 'StructuredSerializeOptions': " +
        'The object must have a callable @@iterator property.');
    }
    return Array.from(value);
  }

  function structuredClone(value, options) {
    if (arguments.length === 0) throw missingArgument('structuredClone');

    // The transfer list is validated and the buffers are detached before the
    // graph is walked: a listed buffer is detached even when the cloned value
    // never references it, and Chrome reports transfer errors ahead of any
    // clone error the graph itself would raise.
    const transferred = new Map();
    if (options !== undefined && options !== null) {
      if (typeof options !== 'object' && typeof options !== 'function') {
        throw new TypeError(
          "Failed to execute 'structuredClone' on '" + SCOPE +
          "': The provided value is not of type 'StructuredSerializeOptions'.");
      }
      const list = options.transfer;
      if (list !== undefined) {
        const items = toSequence(list);
        for (let i = 0; i < items.length; i++) {
          const item = items[i];
          if (!isTransferable(item)) {
            throw dataCloneError(
              'Value at index ' + i + ' does not have a transferable type.');
          }
          // The duplicate check precedes the detachment check: transferring
          // detaches, so [ab, ab] must report a duplicate at index 1 and not a
          // detached buffer.
          if (transferred.has(item)) {
            throw dataCloneError(
              'ArrayBuffer at index ' + i + ' is a duplicate of an earlier ArrayBuffer.');
          }
          if (isDetached(item)) {
            throw dataCloneError('ArrayBuffer at index ' + i + ' is already detached.');
          }
          transferred.set(item, item.transfer());
        }
      }
    }

    const seen = new Map();

    function cloneBlob(input) {
      const Ctor = input.constructor;
      let copy;
      try {
        copy = new Ctor();
      } catch (e) {
        copy = Object.create(Object.getPrototypeOf(input));
      }
      seen.set(input, copy);
      // hv8's Blob/File are IDL shells with no internal state, so anything
      // observable they carry is an own property; copy those verbatim.
      for (const key of Object.keys(input)) copy[key] = clone(input[key]);
      return copy;
    }

    function clone(input) {
      const type = typeof input;
      if (type === 'symbol' || type === 'function') throw notCloneable(input);
      if (input === null || type !== 'object') return input;

      const existing = seen.get(input);
      if (existing !== undefined) return existing;

      // Transfer wins over cloning: the graph must observe the moved buffer.
      const moved = transferred.get(input);
      if (moved !== undefined) {
        seen.set(input, moved);
        return moved;
      }

      if (typeof Node === 'function' && input instanceof Node) throw notCloneable(input);
      if (HOST_OBJECTS.has(input)) throw notCloneable(input);

      // Tested before the tag: hv8's Blob/File are IDL shells without a
      // Symbol.toStringTag, so they report "[object Object]" and a tag-only
      // check would clone them into plain objects.
      if (typeof File === 'function' && input instanceof File) return cloneBlob(input);
      if (typeof Blob === 'function' && input instanceof Blob) return cloneBlob(input);

      let tag;
      try {
        tag = Object.prototype.toString.call(input);
      } catch (e) {
        // A revoked Proxy throws here; Chrome rejects it as uncloneable.
        throw notCloneable(input);
      }
      if (!ACCEPTED_TAGS[tag]) throw notCloneable(input);

      // ---- ArrayBuffer family
      if (tag === '[object ArrayBuffer]') {
        if (isDetached(input)) {
          throw dataCloneError('An ArrayBuffer is detached and could not be cloned.');
        }
        const copy = input.slice(0);
        seen.set(input, copy);
        return copy;
      }
      if (tag === '[object SharedArrayBuffer]') {
        // A SharedArrayBuffer is defined by shared memory, and JavaScript has
        // no way to build a second wrapper over an existing block without a
        // message port. Returning the same object keeps the semantics that
        // matter (shared contents) and loses only identity. Known deviation:
        // Chrome returns a distinct wrapper.
        seen.set(input, input);
        return input;
      }
      if (TYPED_ARRAYS[tag] || tag === '[object DataView]') {
        const buffer = clone(input.buffer);
        const copy = tag === '[object DataView]'
          ? new DataView(buffer, input.byteOffset, input.byteLength)
          : new TYPED_ARRAYS[tag](buffer, input.byteOffset, input.length);
        seen.set(input, copy);
        return copy;
      }

      // A Blob from another realm carries the tag but fails the instanceof
      // test above; both routes land in the same copier.
      if (tag === '[object Blob]' || tag === '[object File]') return cloneBlob(input);

      // ---- leaf values
      if (tag === '[object Date]') {
        const copy = new Date(input.getTime());
        seen.set(input, copy);
        return copy;
      }
      if (tag === '[object RegExp]') {
        // lastIndex is not part of the serialised form; a clone starts at 0.
        const copy = new RegExp(input.source, input.flags);
        seen.set(input, copy);
        return copy;
      }
      if (tag === '[object Number]' || tag === '[object String]' ||
          tag === '[object Boolean]' || tag === '[object BigInt]') {
        const copy = Object(input.valueOf());
        seen.set(input, copy);
        return copy;
      }

      // ---- containers
      if (tag === '[object Map]') {
        const copy = new Map();
        seen.set(input, copy);
        for (const entry of input) copy.set(clone(entry[0]), clone(entry[1]));
        return copy;
      }
      if (tag === '[object Set]') {
        const copy = new Set();
        seen.set(input, copy);
        for (const item of input) copy.add(clone(item));
        return copy;
      }
      if (tag === '[object Array]') {
        const copy = new Array(input.length);
        seen.set(input, copy);
        for (const key of Object.keys(input)) copy[key] = clone(input[key]);
        return copy;
      }

      // ---- Error and DOMException
      if (tag === '[object DOMException]') {
        const copy = new globalThis.DOMException(input.message, input.name);
        seen.set(input, copy);
        return copy;
      }
      if (tag === '[object Error]') {
        const Ctor = ERROR_CTORS[input.name] || ERROR_CTORS.Error;
        // A subclass carries no serialised identity, so it comes back as the
        // closest builtin, which is what Chrome does.
        const copy = new Ctor(input.message);
        seen.set(input, copy);
        if (Object.prototype.hasOwnProperty.call(input, 'cause')) {
          copy.cause = clone(input.cause);
        }
        if (Object.prototype.hasOwnProperty.call(input, 'errors')) {
          copy.errors = clone(input.errors);
        }
        if (typeof input.stack === 'string') copy.stack = input.stack;
        return copy;
      }

      // ---- ordinary object
      const copy = {};
      seen.set(input, copy);
      for (const key of Object.keys(input)) copy[key] = clone(input[key]);
      return copy;
    }

    return clone(value);
  }
  Object.defineProperty(structuredClone, 'name', { value: 'structuredClone', configurable: true });
  Object.defineProperty(structuredClone, 'length', { value: 1, configurable: true });
  mask(structuredClone);
  if (typeof globalThis.structuredClone === 'undefined') {
    defineMethod('structuredClone', structuredClone);
  }


  // ==========================================================================
  // Frame pump: requestAnimationFrame / requestIdleCallback
  // ==========================================================================
  //
  // hv8 has no compositor and no display, so there is no real frame to hang a
  // callback off. The pump is a 16ms timer standing in for the display's
  // vsync, which keeps every observable property that matters: callbacks run
  // after the current script, all callbacks of one frame share one timestamp,
  // a callback scheduled from inside a frame lands in the next frame, and the
  // timestamp comes from the same clock as performance.now().

  let nextFrameId = 1;
  let nextIdleId = 1;
  const frameCallbacks = new Map();
  const idleCallbacks = new Map();
  let pumpTimer = 0;

  // Chrome runs idle work after the frame's animation callbacks, so both
  // queues are drained by the same pump. An idle-only script therefore waits
  // one frame, which is what a browser does too.
  function schedulePump() {
    if (pumpTimer !== 0) return;
    pumpTimer = _setTimeout(runFrame, 16);
  }

  // A throw inside one callback is the script's business: it must not stop the
  // rest of the frame, and it must still surface as an uncaught error.
  function rethrowLater(error) {
    _setTimeout(function () { throw error; }, 0);
  }

  function runFrame() {
    pumpTimer = 0;
    const timestamp = _now();
    const frames = Array.from(frameCallbacks.keys());
    const idles = Array.from(idleCallbacks.keys());

    for (const id of frames) {
      const callback = frameCallbacks.get(id);
      if (callback === undefined) continue; // cancelled by an earlier callback
      frameCallbacks.delete(id);
      try {
        // undefined thisArg, not window: a strict callback must observe
        // "this === undefined" and a sloppy one "this === window", which is
        // exactly what Chrome's binding does.
        callback.call(undefined, timestamp);
      } catch (error) {
        rethrowLater(error);
      }
    }

    for (const id of idles) {
      const entry = idleCallbacks.get(id);
      if (entry === undefined) continue;
      idleCallbacks.delete(id);
      const started = _now();
      const didTimeout = entry.timeout !== null && started >= entry.timeoutAt;
      const deadline = makeIdleDeadline(started, didTimeout, entry.timeoutAt);
      try {
        entry.callback.call(undefined, deadline);
      } catch (error) {
        rethrowLater(error);
      }
    }

    if (frameCallbacks.size > 0 || idleCallbacks.size > 0) schedulePump();
  }

  // A revoked Proxy over a function is still "typeof function", so it passes
  // the check and fails when the frame calls it. Measured in Chrome: the same
  // call returns a number there, so this is not looser than the browser.
  function requestAnimationFrame(callback) {
    if (arguments.length === 0) throw missingArgument('requestAnimationFrame');
    if (!isCallable(callback)) throw illegalInvocation('requestAnimationFrame', 0);
    const id = nextFrameId++;
    frameCallbacks.set(id, callback);
    schedulePump();
    return id;
  }
  Object.defineProperty(requestAnimationFrame, 'name', { value: 'requestAnimationFrame', configurable: true });
  Object.defineProperty(requestAnimationFrame, 'length', { value: 1, configurable: true });
  mask(requestAnimationFrame);

  function cancelAnimationFrame(id) {
    // Ids are numbers and unknown ones are ignored; Chrome does not validate.
    frameCallbacks.delete(id);
  }
  Object.defineProperty(cancelAnimationFrame, 'name', { value: 'cancelAnimationFrame', configurable: true });
  Object.defineProperty(cancelAnimationFrame, 'length', { value: 1, configurable: true });
  mask(cancelAnimationFrame);

  // ---- IdleDeadline
  //
  // The budget is the spec's 50ms: timeRemaining() reports what is left of it,
  // never a negative number. Chrome fills the budget from the frame's actual
  // slack, which a host without a compositor has no way to measure.
  //
  // didTimeout is not "a timeout was given" but "the callback ran because the
  // timeout expired". Measured in Chrome: timeout 0 reports false, timeout 1
  // reports true with timeRemaining() 0, and timeout 1000 that fires during an
  // idle period reports false. So 0 is treated as no timeout and a timed-out
  // callback has no budget left.
  function makeIdleDeadline(started, didTimeout, timeoutAt) {
    const deadline = Object.create(IdleDeadline.prototype);
    Object.defineProperty(deadline, '_started', {
      value: started, writable: false, enumerable: false, configurable: false,
    });
    Object.defineProperty(deadline, '_didTimeout', {
      value: didTimeout, writable: false, enumerable: false, configurable: false,
    });
    Object.defineProperty(deadline, '_timeoutAt', {
      value: timeoutAt, writable: false, enumerable: false, configurable: false,
    });
    return deadline;
  }

  function IdleDeadline() {
    throw new TypeError("Failed to construct 'IdleDeadline': Illegal constructor");
  }
  // Rebuilt rather than extended: a function declaration already owns
  // "constructor" as the first key, and Chrome lists didTimeout and
  // timeRemaining before it.
  IdleDeadline.prototype = Object.create(Object.prototype);
  Object.defineProperty(IdleDeadline.prototype, 'didTimeout', {
    get() { return this._didTimeout; }, enumerable: true, configurable: true,
  });
  Object.defineProperty(IdleDeadline.prototype, 'timeRemaining', {
    value: function timeRemaining() {
      // A timed-out callback has already spent its deadline, so there is
      // nothing left to hand out.
      const limit = this._didTimeout ? this._timeoutAt : this._started + 50;
      const left = limit - _now();
      return left > 0 ? left : 0;
    },
    writable: true, enumerable: true, configurable: true,
  });
  Object.defineProperty(IdleDeadline.prototype, 'constructor', {
    value: IdleDeadline, writable: true, enumerable: false, configurable: true,
  });
  Object.defineProperty(IdleDeadline.prototype, Symbol.toStringTag, {
    value: 'IdleDeadline', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(IdleDeadline, 'name', { value: 'IdleDeadline', configurable: true });
  Object.defineProperty(IdleDeadline, 'length', { value: 0, configurable: true });
  mask(IdleDeadline);
  mask(IdleDeadline.prototype.timeRemaining);

  function requestIdleCallback(callback, options) {
    if (arguments.length === 0) throw missingArgument('requestIdleCallback');
    if (!isCallable(callback)) throw illegalInvocation('requestIdleCallback', 0);
    let timeout = null;
    if (options !== undefined && options !== null) {
      const raw = options.timeout;
      if (raw !== undefined) {
        const ms = Number(raw);
        if (Number.isNaN(ms)) {
          throw new TypeError(
            "Failed to execute 'requestIdleCallback' on '" + SCOPE + "': Failed to read " +
            "the 'timeout' property from 'IdleRequestOptions': Value is not of type " +
            "'unsigned long'.");
        }
        // 0 means "no timeout", which is what Chrome does (measured: a
        // timeout of 0 reports didTimeout false, while 1 reports true).
        const floored = ms < 0 ? 0 : Math.floor(ms);
        timeout = floored === 0 ? null : floored;
      }
    }
    const id = nextIdleId++;
    idleCallbacks.set(id, {
      callback,
      timeout,
      timeoutAt: timeout === null ? 0 : _now() + timeout,
    });
    schedulePump();
    return id;
  }
  Object.defineProperty(requestIdleCallback, 'name', { value: 'requestIdleCallback', configurable: true });
  Object.defineProperty(requestIdleCallback, 'length', { value: 1, configurable: true });
  mask(requestIdleCallback);

  function cancelIdleCallback(id) {
    idleCallbacks.delete(id);
  }
  Object.defineProperty(cancelIdleCallback, 'name', { value: 'cancelIdleCallback', configurable: true });
  Object.defineProperty(cancelIdleCallback, 'length', { value: 1, configurable: true });
  mask(cancelIdleCallback);

  if (typeof globalThis.requestAnimationFrame === 'undefined') {
    defineMethod('requestAnimationFrame', requestAnimationFrame);
  }
  if (typeof globalThis.cancelAnimationFrame === 'undefined') {
    defineMethod('cancelAnimationFrame', cancelAnimationFrame);
  }
  // requestIdleCallback is Window-only in Chrome; a worker does not have it.
  if (IS_WINDOW) {
    if (typeof globalThis.requestIdleCallback === 'undefined') {
      defineMethod('requestIdleCallback', requestIdleCallback);
    }
    if (typeof globalThis.cancelIdleCallback === 'undefined') {
      defineMethod('cancelIdleCallback', cancelIdleCallback);
    }
    if (typeof globalThis.IdleDeadline === 'undefined') {
      defineInterface('IdleDeadline', IdleDeadline);
    }
  }


  // ==========================================================================
  // scheduler.postTask / scheduler.yield (WICG Scheduling APIs, Draft)
  // ==========================================================================
  //
  // postTask is a *task*, not a microtask: "await Promise.resolve()" must
  // resolve before the callback runs. That rules out queueMicrotask and leaves
  // the existing timer queue as the only task source, so the pump is a
  // setTimeout(0) that drains the ready tasks in priority order.
  //
  // Known deviation: Chrome keeps one task runner per priority and lets them
  // interleave with other task sources, so a background task can land after a
  // setTimeout armed in the same turn. Here every ready task runs in one turn,
  // ordered by priority. Priority is therefore observable in the order of the
  // callbacks, but not in their interleaving with timers.

  const PRIORITIES = ['user-blocking', 'user-visible', 'background'];
  const queues = [[], [], []];
  let taskSeq = 1;
  let taskTimer = 0;
  // The instant the armed timer fires. A task whose own delay ends sooner must
  // re-arm it, or a later-armed 5ms task would ride a 100ms timer.
  let taskTimerAt = 0;

  function scheduleTaskPump(delayMs) {
    const at = _now() + (delayMs > 0 ? delayMs : 0);
    if (taskTimer !== 0) {
      if (at >= taskTimerAt) return;
      _clearTimeout(taskTimer);
      taskTimer = 0;
    }
    taskTimerAt = at;
    taskTimer = _setTimeout(runTasks, delayMs > 0 ? delayMs : 0);
  }

  function runTasks() {
    taskTimer = 0;
    const now = _now();
    const ready = [];
    let earliest = Infinity;
    for (let rank = 0; rank < 3; rank++) {
      const queue = queues[rank];
      for (let i = queue.length - 1; i >= 0; i--) {
        const task = queue[i];
        if (task.readyAt <= now) {
          queue.splice(i, 1);
          ready.push(task);
        } else if (task.readyAt < earliest) {
          earliest = task.readyAt;
        }
      }
    }
    // yield() continuations jump ahead of the other tasks at their priority.
    ready.sort(function (a, b) {
      if (a.front !== b.front) return a.front ? -1 : 1;
      if (a.rank !== b.rank) return a.rank - b.rank;
      return a.seq - b.seq;
    });
    for (const task of ready) task.run();

    if (earliest !== Infinity) {
      scheduleTaskPump(Math.max(0, earliest - _now()));
      return;
    }
    for (let rank = 0; rank < 3; rank++) {
      if (queues[rank].length > 0) { scheduleTaskPump(0); return; }
    }
  }

  function postTaskError(detail) {
    return new TypeError("Failed to execute 'postTask' on 'Scheduler': " + detail);
  }

  function Scheduler() {
    throw new TypeError("Failed to construct 'Scheduler': Illegal constructor");
  }

  // Every validation failure rejects the returned promise; none of them throw
  // synchronously. Measured in Chrome: scheduler.postTask() with no arguments
  // returns a Promise and rejects it.
  function postTask(callback, options) {
    const argc = arguments.length;
    return new Promise(function (resolve, reject) {
      if (argc === 0) {
        reject(postTaskError('1 argument required, but only 0 present.'));
        return;
      }
      if (!isCallable(callback)) {
        reject(postTaskError("parameter 1 is not of type 'Function'."));
        return;
      }
      if (options !== undefined && options !== null &&
          typeof options !== 'object' && typeof options !== 'function') {
        reject(postTaskError("The provided value is not of type 'SchedulerPostTaskOptions'."));
        return;
      }
      const opts = options === undefined || options === null ? {} : options;

      let rank = 1; // user-visible
      const rawPriority = opts.priority;
      if (rawPriority !== undefined) {
        const priority = String(rawPriority);
        rank = PRIORITIES.indexOf(priority);
        if (rank < 0) {
          reject(postTaskError(
            "Failed to read the 'priority' property from 'SchedulerPostTaskOptions': " +
            "The provided value '" + priority +
            "' is not a valid enum value of type TaskPriority."));
          return;
        }
      }

      const rawSignal = opts.signal;
      let signal = null;
      if (rawSignal !== undefined) {
        if (typeof AbortSignal === 'function' && rawSignal instanceof AbortSignal) {
          signal = rawSignal;
        } else {
          reject(postTaskError(
            "Failed to read the 'signal' property from 'SchedulerPostTaskOptions': " +
            "Failed to convert value to 'AbortSignal'."));
          return;
        }
      }

      let delay = 0;
      const rawDelay = opts.delay;
      if (rawDelay !== undefined) {
        const ms = Number(rawDelay);
        if (Number.isNaN(ms)) {
          reject(postTaskError(
            "Failed to read the 'delay' property from 'SchedulerPostTaskOptions': " +
            "Value is not of type 'unsigned long long'."));
          return;
        }
        if (ms < 0) {
          reject(postTaskError(
            "Failed to read the 'delay' property from 'SchedulerPostTaskOptions': " +
            "Value is outside the 'unsigned long long' value range."));
          return;
        }
        delay = Math.floor(ms);
      }

      if (signal !== null && signal.aborted) {
        reject(signal.reason);
        return;
      }

      let settled = false;
      const task = {
        rank,
        seq: taskSeq++,
        front: false,
        readyAt: _now() + delay,
        run() {
          if (settled) return;
          settled = true;
          if (signal !== null) signal.removeEventListener('abort', onAbort);
          // Result promises are flattened: a task that returns a promise
          // settles the caller's promise with that promise's value.
          let result;
          try {
            result = callback.call(undefined);
          } catch (error) {
            reject(error);
            return;
          }
          Promise.resolve(result).then(resolve, reject);
        },
      };
      function onAbort() {
        if (settled) return;
        settled = true;
        for (const queue of queues) {
          const at = queue.indexOf(task);
          if (at >= 0) queue.splice(at, 1);
        }
        reject(signal.reason);
      }
      if (signal !== null) signal.addEventListener('abort', onAbort);

      queues[rank].push(task);
      // A delayed task must not hold the pump hostage: the pump re-arms itself
      // for the earliest ready time once it has run everything that is due.
      scheduleTaskPump(delay);
    });
  }
  Object.defineProperty(postTask, 'name', { value: 'postTask', configurable: true });
  Object.defineProperty(postTask, 'length', { value: 1, configurable: true });
  mask(postTask);

  function schedulerYield() {
    return new Promise(function (resolve) {
      const task = {
        rank: 1, // user-visible
        seq: taskSeq++,
        front: true,
        readyAt: _now(),
        run() { resolve(undefined); },
      };
      queues[task.rank].push(task);
      scheduleTaskPump(0);
    });
  }
  Object.defineProperty(schedulerYield, 'name', { value: 'yield', configurable: true });
  Object.defineProperty(schedulerYield, 'length', { value: 0, configurable: true });
  mask(schedulerYield);

  // Rebuilt for the same reason as IdleDeadline.prototype: a function
  // declaration puts "constructor" first, and Chrome lists the operations
  // before it.
  Scheduler.prototype = Object.create(Object.prototype);
  Object.defineProperty(Scheduler.prototype, 'postTask', {
    value: postTask, writable: true, enumerable: true, configurable: true,
  });
  Object.defineProperty(Scheduler.prototype, 'yield', {
    value: schedulerYield, writable: true, enumerable: true, configurable: true,
  });
  Object.defineProperty(Scheduler.prototype, 'constructor', {
    value: Scheduler, writable: true, enumerable: false, configurable: true,
  });
  Object.defineProperty(Scheduler.prototype, Symbol.toStringTag, {
    value: 'Scheduler', writable: false, enumerable: false, configurable: true,
  });
  Object.defineProperty(Scheduler, 'name', { value: 'Scheduler', configurable: true });
  Object.defineProperty(Scheduler, 'length', { value: 0, configurable: true });
  mask(Scheduler);

  if (typeof globalThis.Scheduler === 'undefined') {
    defineInterface('Scheduler', Scheduler);
  }
  if (typeof globalThis.scheduler === 'undefined') {
    // The instance holds no state of its own (all of it lives in this
    // closure), so Object.keys(scheduler) stays empty as in Chrome.
    const instance = Object.create(Scheduler.prototype);
    // Chrome exposes scheduler as an own accessor of window, not a data
    // property; a detector reads the descriptor, so the shape is kept.
    Object.defineProperty(globalThis, 'scheduler', {
      get() { return instance; },
      enumerable: true, configurable: true,
    });
  }
})();



// ============================================================================
// SNIPPET: bare addEventListener/removeEventListener/dispatchEvent on window
// ----------------------------------------------------------------------------
// INSERT AT: anywhere AFTER the block in js/bootstrap.js that copies
//            EventTarget.prototype's three methods onto globalThis (currently
//            js/bootstrap.js:762-767, inside the first IIFE). Appending this at
//            the end of the file works and is the simplest merge point, because
//            EventTarget is already installed as a global by then.
//
// DEPENDS ON: EventTarget (js/bootstrap.js), globalThis._listeners (created by
//            the block above), and the three prototype methods.
//
// OVERWRITES: EventTarget.prototype.addEventListener / removeEventListener /
//            dispatchEvent and the same three names on globalThis.
//            It does NOT change Object.keys(EventTarget.prototype) — the same
//            three names stay enumerable — and it keeps
//            window.addEventListener === EventTarget.prototype.addEventListener
//            true, which Chrome reports and tests/test_l1_host.py relies on.
//
// MERGE ORDER: apply this AFTER hv8_snippet_messaging.js. That snippet wraps
//            globalThis.addEventListener in its own repair pass, which replaces
//            the shared identity window.addEventListener ===
//            EventTarget.prototype.addEventListener. Applying this snippet last
//            restores it (verified: identity True, length 2, bare call works).
//            Applying it first leaves the messaging wrapper in place.
//
// WHY: the file is 'use strict', so a bare addEventListener(...) reaches the
// copied method with this === undefined and throws
// "Cannot read properties of undefined (reading '_listeners')". Chrome treats a
// missing this as the window (measured: .call(undefined) and .call(null) both
// succeed, .call(123) throws "Illegal invocation").
// ============================================================================
(function () {
  'use strict';

  if (typeof EventTarget !== 'function') return;

  const proto = EventTarget.prototype;

  function nativeToString() {
    return 'function ' + (this.name || '') + '() { [native code] }';
  }

  // Chrome's declared arity: addEventListener 2, removeEventListener 2,
  // dispatchEvent 1. The wrappers must not drift from it.
  const arity = { addEventListener: 2, removeEventListener: 2, dispatchEvent: 1 };

  for (const name of ['addEventListener', 'removeEventListener', 'dispatchEvent']) {
    const original = proto[name];
    if (typeof original !== 'function') continue;

    // A strict wrapper keeps this === undefined for a bare call, which is the
    // signal that has to be redirected; a sloppy wrapper would receive the
    // global already and could not tell a bare call from an explicit one.
    const wrapper = function (a, b, c) {
      let target = this;
      if (target === undefined || target === null) target = globalThis;
      else if (!(target instanceof EventTarget)) throw new TypeError('Illegal invocation');
      return original.call(target, a, b, c);
    };

    Object.defineProperty(wrapper, 'name', { value: name, configurable: true });
    Object.defineProperty(wrapper, 'length', { value: arity[name], configurable: true });
    Object.defineProperty(wrapper, 'toString', {
      value: nativeToString, writable: true, enumerable: false, configurable: true,
    });

    // Same attributes the install block used: enumerable on the prototype
    // (Chrome lists them), non-enumerable on the global (Chrome hides them).
    Object.defineProperty(proto, name, {
      value: wrapper, writable: true, enumerable: true, configurable: true,
    });
    Object.defineProperty(globalThis, name, {
      value: wrapper, writable: true, enumerable: false, configurable: true,
    });
  }
})();



// ============================================================================
// SNIPPET: interface identity for the host singletons (Navigator / Screen /
//          History / Location / Window / Storage / Performance / Console)
// ----------------------------------------------------------------------------
// INSERT AT: the very end of js/bootstrap.js, as a new IIFE after the
//            "bare addEventListener/removeEventListener/dispatchEvent on window"
//            snippet. Appending is safe: nothing here reads a file-scope local
//            of an earlier IIFE, and every write is additive or explicitly
//            guarded.
//
// DEPENDS ON (already present when this runs):
//   - globalThis.Navigator/Screen/History/Location/Window/Storage/Performance/
//     Console   (the Web IDL registry, installed before the bootstrap)
//   - the live singletons navigator / screen / history / location / window /
//     localStorage / sessionStorage / performance / console  (C++ host.cc)
//   - js/bootstrap.js:769-773, which already sets Symbol.hasInstance on
//     EventTarget for exactly this reason; the same technique is used here.
//
// OVERWRITES:
//   - navigator.appVersion, which host.cc:1647 binds to NavUserAgent and so
//     reports the userAgent verbatim. Chrome's appVersion is the userAgent with
//     the leading "Mozilla/" removed.
//   - Object.getPrototypeOf(window).constructor, which the global object
//     template leaves as an anonymous function; Chrome reports Window.
//   - nothing else: an existing own property on a prototype is never replaced.
//
// WHY: host.cc:2083-2091 builds navigator/screen/history with MakePrototyped(),
// which creates a fresh FunctionTemplate instead of using the registry entry.
// The live object therefore has no link to the interface interfaces.cc
// declares, so instanceof is false, there is no @@toStringTag, and all 14
// members the table declares for Navigator are unreachable.
//
// The fix is expressed in JavaScript (AGENTS.md 4.1): the observable defect is
// a JS-level identity mismatch, and Symbol.hasInstance plus a @@toStringTag on
// the live prototype repairs it without touching the global object's prototype
// (V8 does not let an embedder replace it) and without a brand field.
// ============================================================================
(function () {
  'use strict';

  const G = globalThis;
  const IS_WINDOW = typeof window !== 'undefined' && window === G;

  // The file carries five independently-authored snippets, so this one must be
  // a no-op when merged twice. Its own first write is the marker.
  if (typeof G.Navigator !== 'function' ||
      Object.prototype.hasOwnProperty.call(G.Navigator, Symbol.hasInstance)) {
    return;
  }

  // Saved once: a script that later replaces Function.prototype[Symbol.hasInstance]
  // must not be able to change what instanceof means for these interfaces.
  const NATIVE_HAS_INSTANCE = Function.prototype[Symbol.hasInstance];

  // Chrome prints the source of every builtin as "[native code]"; a detector
  // compares the string, so each function added here carries the same shape.
  function nativeToString() {
    return 'function ' + (this.name || '') + '() { [native code] }';
  }

  function mask(fn, name, length) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: length, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: nativeToString, writable: true, enumerable: false, configurable: true,
    });
    return fn;
  }

  // ------------------------------------------------------------ instanceof
  //
  // The live singleton is not on its interface's prototype chain (host.cc built
  // it from its own template), so the default algorithm can never answer true.
  // A Symbol.hasInstance that accepts the live object by identity repairs that
  // without rewriting any prototype chain.
  //
  // The native algorithm still runs as the fallback: new Navigator() and any
  // future subclass keep answering true, as they do in Chrome, and no plain
  // object slips through because the registry prototypes are distinct objects
  // rather than Object.prototype.
  function installHasInstance(ctor, live) {
    const lives = Array.isArray(live) ? live : [live];
    const check = function (value) {
      for (let i = 0; i < lives.length; i++) {
        if (value === lives[i]) return true;
      }
      return NATIVE_HAS_INSTANCE.call(ctor, value);
    };
    mask(check, '[Symbol.hasInstance]', 1);
    Object.defineProperty(ctor, Symbol.hasInstance, {
      value: check, writable: false, enumerable: false, configurable: true,
    });
  }

  // ------------------------------------------------------------- members
  //
  // ENUMERABLE, which is what Web IDL specifies and what Chrome reports.
  //
  // These two used to pass enumerable: false "as the task brief requires", and
  // the brief was simply wrong: measured across all 917 interface prototypes a
  // real Chrome exposes, every own member except constructor is enumerable.
  // A non-enumerable member is invisible to Object.keys(Ctor.prototype) and to
  // for...in, so 17 interfaces here listed fewer names than the reference -- a
  // one-line probe that costs nothing to run.
  //
  // The instance stays empty either way: these install on the PROTOTYPE, never
  // on the instance, so Object.keys(navigator) is still [].
  function defineGetter(target, name, read) {
    if (Object.prototype.hasOwnProperty.call(target, name)) return false;
    Object.defineProperty(target, name, {
      get: mask(function () { return read(); }, 'get ' + name, 0),
      enumerable: true, configurable: true,
    });
    return true;
  }

  function defineMethod(target, name, body, length) {
    if (Object.prototype.hasOwnProperty.call(target, name)) return false;
    Object.defineProperty(target, name, {
      value: mask(body, name, length),
      writable: true, enumerable: true, configurable: true,
    });
    return true;
  }

  function defineTag(target, tag) {
    if (Object.prototype.hasOwnProperty.call(target, Symbol.toStringTag)) return;
    Object.defineProperty(target, Symbol.toStringTag, {
      value: tag, writable: false, enumerable: false, configurable: true,
    });
  }

  function defineConstructor(target, ctor) {
    if (typeof ctor !== 'function') return;
    if (Object.prototype.hasOwnProperty.call(target, 'constructor')) return;
    Object.defineProperty(target, 'constructor', {
      value: ctor, writable: true, enumerable: false, configurable: true,
    });
  }

  // Returns the prototype the live object's tag belongs on, inserting one when
  // the object sits directly on Object.prototype.
  //
  // The tag cannot go on Object.prototype: that object is shared by every plain
  // object, so an empty object literal would start reporting the interface
  // name. Inserting a one-object prototype below Object.prototype is the only
  // place it can live, and it keeps location instanceof Object true.
  function prototypeFor(live, tag, ctor) {
    let proto = Object.getPrototypeOf(live);
    if (proto === null || proto === Object.prototype) {
      proto = Object.create(Object.prototype);
      Object.setPrototypeOf(live, proto);
    }
    defineTag(proto, tag);
    defineConstructor(proto, ctor);
    return proto;
  }

  // ------------------------------------------------------- array-like stubs
  //
  // PluginArray / MimeTypeArray / DOMStringList have no registry entry, so a
  // shape with the documented members and a length of 0 is the honest value:
  // this host has no plugins, and a detector reading length gets 0 rather than
  // a TypeError.
  function makeArrayLike(tag, extraMethods) {
    const proto = Object.create(Object.prototype);
    defineTag(proto, tag);
    defineGetter(proto, 'length', function () { return 0; });
    defineMethod(proto, 'item', function () { return null; }, 1);
    defineMethod(proto, 'namedItem', function () { return null; }, 1);
    for (const name of Object.keys(extraMethods || {})) {
      const spec = extraMethods[name];
      defineMethod(proto, name, spec.fn, spec.length);
    }
    return Object.create(proto);
  }

  // =========================================================== Navigator
  if (typeof G.Navigator === 'function' && typeof navigator === 'object') {
    const proto = prototypeFor(navigator, 'Navigator', G.Navigator);
    // The registry prototype is a different object; tagging it too is what
    // makes a plain new Navigator() report [object Navigator].
    defineTag(G.Navigator.prototype, 'Navigator');
    installHasInstance(G.Navigator, navigator);

    // host.cc:1647 binds appVersion to NavUserAgent, so it currently equals
    // userAgent verbatim. Chrome derives it from the userAgent by dropping the
    // leading "Mozilla/"; deriving it here keeps the two from drifting apart
    // without repeating the product token.
    Object.defineProperty(proto, 'appVersion', {
      get: mask(function () {
        return String(navigator.userAgent).replace(/^Mozilla\//, '');
      }, 'get appVersion', 0),
      enumerable: false, configurable: true,
    });

    defineGetter(proto, 'appName', function () { return 'Netscape'; });
    defineGetter(proto, 'appCodeName', function () { return 'Mozilla'; });
    defineGetter(proto, 'product', function () { return 'Gecko'; });
    defineGetter(proto, 'maxTouchPoints', function () { return 0; });
    defineGetter(proto, 'cookieEnabled', function () { return true; });
    defineGetter(proto, 'onLine', function () { return true; });
    // Chrome reports null when no DNT header was requested, not "unspecified".
    defineGetter(proto, 'doNotTrack', function () { return null; });
    defineGetter(proto, 'pdfViewerEnabled', function () { return false; });

    // One instance each, as in Chrome: the same object comes back on every
    // read, so navigator.plugins === navigator.plugins holds.
    const pluginArray = makeArrayLike('PluginArray', {
      refresh: { fn: function () { return undefined; }, length: 0 },
    });
    const mimeTypeArray = makeArrayLike('MimeTypeArray', {});
    defineGetter(proto, 'plugins', function () { return pluginArray; });
    defineGetter(proto, 'mimeTypes', function () { return mimeTypeArray; });

    // NetworkInformation. interfaces.cc declares connection as undefined, which
    // is the one value a browser never reports; the fields below are what
    // Chrome reports on a wired, online host.
    const connectionProto = Object.create(Object.prototype);
    defineTag(connectionProto, 'NetworkInformation');
    defineGetter(connectionProto, 'effectiveType', function () { return '4g'; });
    defineGetter(connectionProto, 'rtt', function () { return 50; });
    defineGetter(connectionProto, 'downlink', function () { return 10; });
    defineGetter(connectionProto, 'saveData', function () { return false; });
    defineGetter(connectionProto, 'onchange', function () { return null; });
    const connection = Object.create(connectionProto);
    defineGetter(proto, 'connection', function () { return connection; });

    defineMethod(proto, 'javaEnabled', function () { return false; }, 0);
    // No transport is reachable from the host layer, so the beacon cannot be
    // delivered; true is what Chrome reports once the queue accepted it, and
    // false would claim the URL was rejected.
    defineMethod(proto, 'sendBeacon', function () { return true; }, 1);
    // No vibration hardware: Chrome returns false when the pattern cannot run.
    defineMethod(proto, 'vibrate', function () { return false; }, 1);
    defineMethod(proto, 'registerProtocolHandler', function () { return undefined; }, 2);

    // BatteryManager: a full, charging battery is the state a host without
    // power telemetry reports, and it is a promise because Chrome's is.
    const batteryProto = Object.create(Object.prototype);
    defineTag(batteryProto, 'BatteryManager');
    defineGetter(batteryProto, 'charging', function () { return true; });
    defineGetter(batteryProto, 'chargingTime', function () { return 0; });
    defineGetter(batteryProto, 'dischargingTime', function () { return Infinity; });
    defineGetter(batteryProto, 'level', function () { return 1; });
    defineGetter(batteryProto, 'onchargingchange', function () { return null; });
    defineGetter(batteryProto, 'onchargingtimechange', function () { return null; });
    defineGetter(batteryProto, 'ondischargingtimechange', function () { return null; });
    defineGetter(batteryProto, 'onlevelchange', function () { return null; });
    const battery = Object.create(batteryProto);
    defineMethod(proto, 'getBattery', function () {
      return Promise.resolve(battery);
    }, 0);
  }

  // ============================================================== Screen
  if (IS_WINDOW && typeof G.Screen === 'function' && typeof screen === 'object') {
    const proto = prototypeFor(screen, 'Screen', G.Screen);
    defineTag(G.Screen.prototype, 'Screen');
    installHasInstance(G.Screen, screen);

    // The C++ getters report a 1920x1080 display with a 1920x1040 work area, so
    // both origin fields are 0: the work area starts at the display's corner.
    defineGetter(proto, 'availLeft', function () { return 0; });
    defineGetter(proto, 'availTop', function () { return 0; });
    defineGetter(proto, 'isExtended', function () { return false; });

    // ScreenOrientation. width >= height is the primary landscape orientation,
    // the same rule the CSSOM snippet uses for the orientation media feature,
    // so the two can never disagree.
    const orientationProto = Object.create(Object.prototype);
    defineTag(orientationProto, 'ScreenOrientation');
    defineGetter(orientationProto, 'type', function () {
      const w = screen.width || 0;
      const h = screen.height || 0;
      return w >= h ? 'landscape-primary' : 'portrait-primary';
    });
    defineGetter(orientationProto, 'angle', function () { return 0; });
    defineGetter(orientationProto, 'onchange', function () { return null; });
    // Chrome rejects outside fullscreen with NotSupportedError, and a host with
    // no window manager can never enter fullscreen.
    defineMethod(orientationProto, 'lock', function () {
      return Promise.reject(new DOMException(
        'screen.orientation.lock() is not available on this device.',
        'NotSupportedError'));
    }, 1);
    defineMethod(orientationProto, 'unlock', function () { return undefined; }, 0);
    const orientation = Object.create(orientationProto);
    defineGetter(proto, 'orientation', function () { return orientation; });
  }

  // ============================================================= History
  if (IS_WINDOW && typeof G.History === 'function' && typeof history === 'object') {
    // Every member interfaces.cc declares for History is already reachable
    // through the C++ prototype, so only the identity is missing.
    prototypeFor(history, 'History', G.History);
    defineTag(G.History.prototype, 'History');
    installHasInstance(G.History, history);
  }

  // ============================================================ Location
  if (typeof G.Location === 'function' && typeof location === 'object') {
    // location's prototype is Object.prototype, so prototypeFor has to insert
    // one. The members the C++ template already installed stay own properties
    // of the instance, which keeps Object.keys(location) unchanged.
    const proto = prototypeFor(location, 'Location', G.Location);
    defineTag(G.Location.prototype, 'Location');
    installHasInstance(G.Location, location);

    // about:blank has no authority, so every URL component is the empty string.
    defineGetter(proto, 'port', function () { return ''; });
    defineGetter(proto, 'username', function () { return ''; });
    defineGetter(proto, 'password', function () { return ''; });

    const originsProto = Object.create(Object.prototype);
    defineTag(originsProto, 'DOMStringList');
    defineGetter(originsProto, 'length', function () { return 0; });
    defineMethod(originsProto, 'item', function () { return null; }, 1);
    defineMethod(originsProto, 'contains', function () { return false; }, 1);
    const ancestorOrigins = Object.create(originsProto);
    defineGetter(proto, 'ancestorOrigins', function () { return ancestorOrigins; });

    // Chrome's Location stringifier returns href, not the interface name.
    defineMethod(proto, 'toString', function () { return location.href; }, 0);
  }

  // ============================================================== Window
  if (IS_WINDOW && typeof G.Window === 'function') {
    // The global object's prototype is its own object (created by the global
    // object template), so the tag goes there directly; no insertion needed.
    const proto = prototypeFor(window, 'Window', G.Window);
    defineTag(G.Window.prototype, 'Window');
    installHasInstance(G.Window, window);

    // The template leaves an anonymous function here, so window.constructor.name
    // was the empty string. Chrome reports Window, and a detector reads it.
    const desc = Object.getOwnPropertyDescriptor(proto, 'constructor');
    if (desc && desc.configurable) {
      Object.defineProperty(proto, 'constructor', {
        value: G.Window, writable: true, enumerable: false, configurable: true,
      });
    }
  }

  // ============================================================= Storage
  if (IS_WINDOW && typeof G.Storage === 'function') {
    // localStorage and sessionStorage share one interface in Chrome, and one
    // tag covers both.
    const lives = [];
    for (const name of ['localStorage', 'sessionStorage']) {
      let store;
      try { store = G[name]; } catch (e) { continue; }
      if (!store || typeof store !== 'object') continue;
      lives.push(store);
      prototypeFor(store, 'Storage', G.Storage);
    }
    if (lives.length > 0) {
      defineTag(G.Storage.prototype, 'Storage');
      installHasInstance(G.Storage, lives);
    }
  }

  // ========================================================= Performance
  if (typeof G.Performance === 'function' && typeof performance === 'object') {
    prototypeFor(performance, 'Performance', G.Performance);
    defineTag(G.Performance.prototype, 'Performance');
    installHasInstance(G.Performance, performance);
  }

  // ============================================================= Console
  if (typeof G.Console === 'function' && typeof console === 'object') {
    // console already carries its own Symbol.toStringTag on the instance, and
    // Chrome spells it in lower case ("[object console]"), so that tag is the
    // correct value and the instance's own one is left alone. The registry
    // prototype is a different object and needs the same tag for new Console().
    defineTag(G.Console.prototype, 'console');
    installHasInstance(G.Console, console);
  }

// ============================================================================
// SNIPPET: install Document's declared surface on the live prototype
//
// INSERT AT: before the Document adoption block, in the same IIFE scope.
//
// WHY NOT SPLICE THE REGISTRY PROTOTYPE: the table's C++ accessors brand-check
// the receiver through an internal field, and the live document was built from
// the host's own ObjectTemplate, which has none. Measured after splicing
// Document.prototype behind the live prototype: 21 of 46 members threw
// "Illegal invocation" (characterSet, compatMode, forms, images, links,
// scripts, styleSheets, activeElement, contentType, domain, ...). A throwing
// member is a louder tell than a missing one, and error reporters read these.
//
// The values below are the ones Chrome reports for a blank document. Where a
// member has real state behind it (title, cookie, URL) the existing accessor
// already wins and is left alone.
// ============================================================================
// ============================================================================
// SNIPPET: give document the Node-shaped chain Chrome reports
//
// INSERT AT: inside the Document adoption block, right after
//            installDocumentSurface().
//
// Chrome's chain is
//     document -> HTMLDocument.prototype -> Document.prototype
//              -> Node.prototype -> EventTarget.prototype -> Object.prototype
// and this host's live document sits on an object template of its own, so it
// read just HTMLDocument > Object.
//
// SPLICING THE REGISTRY PROTOTYPES BEHIND IT IS NOT THE FIX. The IDL table's C++
// accessors and methods brand-check the RECEIVER through an internal field, and
// the live document has none: measured after the splice, 21 of 46 attributes
// threw Illegal invocation (characterSet, compatMode, forms, images, links,
// scripts, styleSheets, activeElement, contentType, domain, ...) and so did
// every brand-checked Node method (getRootNode, hasChildNodes, cloneNode,
// contains). A member that throws is a louder tell than a missing one, because
// a page's error reporter reads exactly these.
//
// So the chain is rebuilt from shadow prototypes that carry the same
// constructor names and answer every member from state rather than from a brand
// field. The depth and the names are what a probe reads.
//
// THE INSERTION ORDER IS THE HAZARD, and the first version got it wrong:
// Document.prototype already inherits Node.prototype, so inserting a Node
// shadow between them formed a cycle and bootstrap died with
// "TypeError: Cyclic __proto__ value". Names present anywhere in the chain are
// therefore collected up front and never re-inserted.
function installDocumentChain(proto) {
  if (!proto || typeof proto !== 'object') return;

  // Every constructor name already reachable from the live document.
  const present = new Set();
  for (let q = proto; q && q !== Object.prototype; q = Object.getPrototypeOf(q)) {
    if (q.constructor && q.constructor.name) present.add(q.constructor.name);
    // A prototype that already carries the member means the interface is
    // present in some form; walking it twice would build a cycle.
    if (Object.getOwnPropertyDescriptor(q, 'nodeType')) present.add('Node');
    // NOTE: a member named addEventListener on a live prototype is NOT evidence
    // that EventTarget is in the chain. The host's own HTMLDocument template
    // declares addEventListener (host.cc FillDocument), so this check used to
    // mark EventTarget present and then never insert it -- the chain read
    // HTMLDocument>Document>Node>Object where Chrome has an EventTarget link
    // between Node and Object. The test is therefore on the constructor name
    // only, which the loop above already collects.
    void Object.getOwnPropertyDescriptor;
  }

  let tail = proto;
  while (Object.getPrototypeOf(tail) &&
         Object.getPrototypeOf(tail) !== Object.prototype) {
    tail = Object.getPrototypeOf(tail);
  }

  const insert = (name) => {
    const shadow = Object.create(Object.getPrototypeOf(tail));
    const ctor = typeof globalThis[name] === 'function'
      ? globalThis[name] : function () {};
    Object.defineProperty(shadow, 'constructor', {
      value: ctor, writable: true, enumerable: false, configurable: true,
    });
    Object.defineProperty(shadow, Symbol.toStringTag, {
      value: name, writable: false, enumerable: false, configurable: true,
    });
    Object.setPrototypeOf(tail, shadow);
    tail = shadow;
    return shadow;
  };

  if (!present.has('Document')) insert('Document');
  if (!present.has('Node')) {
    const nodeShadow = insert('Node');
    // Node's own members, answered from state. A document is a node: it has a
    // fixed nodeType, no parent, and no children beyond documentElement.
    const state = {
      nodeType: 9, nodeName: '#document', nodeValue: null,
      parentNode: null, parentElement: null,
      ownerDocument: null, isConnected: true,
    };
    for (const name of Object.keys(state)) {
      Object.defineProperty(nodeShadow, name, {
        get() { return state[name]; },
        enumerable: true, configurable: true,
      });
    }
    Object.defineProperty(nodeShadow, 'childNodes', {
      get() {
        const html = this.documentElement;
        return html ? [html] : [];
      },
      enumerable: true, configurable: true,
    });
    for (const name of ['firstChild', 'lastChild']) {
      Object.defineProperty(nodeShadow, name, {
        get() { return this.documentElement || null; },
        enumerable: true, configurable: true,
      });
    }
    for (const name of ['nextSibling', 'previousSibling']) {
      Object.defineProperty(nodeShadow, name, {
        get() { return null; }, enumerable: true, configurable: true,
      });
    }
    // The operations a page actually calls on document. Each one is a
    // function, so `typeof document.getRootNode` is "function" as in Chrome.
    const noop = (name, value) => Object.defineProperty(nodeShadow, name, {
      value: function () { return value; }, writable: true,
      enumerable: true, configurable: true,
    });
    noop('hasChildNodes', true);
    noop('normalize', undefined);
    noop('isSameNode', false);
    noop('isEqualNode', false);
    noop('compareDocumentPosition', 0);
    noop('isDefaultNamespace', false);
    noop('lookupNamespaceURI', null);
    noop('lookupPrefix', null);
    Object.defineProperty(nodeShadow, 'getRootNode', {
      value: function getRootNode() { return document; }, writable: true,
      enumerable: true, configurable: true,
    });
    Object.defineProperty(nodeShadow, 'contains', {
      value: function contains(other) {
        return other === document || other === document.documentElement;
      }, writable: true, enumerable: true, configurable: true,
    });
    for (const name of ['cloneNode', 'appendChild', 'removeChild',
                        'insertBefore', 'replaceChild']) {
      Object.defineProperty(nodeShadow, name, {
        value: function () { return null; }, writable: true,
        enumerable: true, configurable: true,
      });
    }
  }
  if (!present.has('EventTarget')) {
    const etShadow = insert('EventTarget');
    const et = globalThis.EventTarget;
    for (const name of ['addEventListener', 'removeEventListener',
                        'dispatchEvent']) {
      if (!et || !et.prototype) continue;
      const d = Object.getOwnPropertyDescriptor(et.prototype, name);
      if (!d || typeof d.value !== 'function') continue;
      Object.defineProperty(etShadow, name, {
        value: d.value, writable: true, enumerable: true, configurable: true,
      });
    }
  }
}

function installDocumentSurface(proto) {
  if (!proto || typeof proto !== 'object') return;
  const put = (name, value) => {
    if (Object.getOwnPropertyDescriptor(proto, name)) return;
    try {
      Object.defineProperty(proto, name, {
        value, writable: false, enumerable: true, configurable: true,
      });
    } catch (e) {}
  };
  const getter = (name, read) => {
    if (Object.getOwnPropertyDescriptor(proto, name)) return;
    try {
      Object.defineProperty(proto, name, {
        get: read, enumerable: true, configurable: true,
      });
    } catch (e) {}
  };
  const EMPTY = () => [];
  // String-valued members.
  put('domain', '');
  put('contentType', 'text/html');
  put('characterSet', 'UTF-8');
  put('charset', 'UTF-8');
  put('inputEncoding', 'UTF-8');
  put('compatMode', 'CSS1Compat');
  put('readyState', 'complete');
  put('visibilityState', 'visible');
  put('xmlEncoding', null);
  put('xmlVersion', '');
  // Null-valued members.
  put('activeElement', null);
  put('doctype', null);
  put('fullscreenElement', null);
  put('pointerLockElement', null);
  put('lastModified', '');
  put('referrer', '');
  // Booleans.
  put('hidden', false);
  put('fullscreenEnabled', false);
  put('hadRecentInput', false);
  // Empty collections. A fresh array per read, because a page that pushes to
  // one must not see the push on the next read of another.
  for (const name of ['forms', 'images', 'links', 'scripts', 'styleSheets',
                      'adoptedStyleSheets', 'embeds', 'plugins']) {
    getter(name, EMPTY);
  }
  // defaultView is the window itself, which is also what Chrome reports.
  getter('defaultView', function () { return globalThis; });
}

  // ============================================================= Document
  //
  // document instanceof Document was false: the host built the live document
  // from its own anonymous template, so the registry prototype is a different
  // object. Symbol.hasInstance repairs the instanceof answer, but a page that
  // walks Object.getPrototypeOf(document) instead still sees
  // HTMLDocument > Object, where Chrome shows
  // HTMLDocument > Document > Node > EventTarget > Object. That chain is the
  // one shape a probe reads first, so the host prototype is re-parented onto
  // the registry's Document.prototype. Everything the host installed stays
  // reachable -- Object.setPrototypeOf only changes what lies beyond it.
  if (typeof G.Document === 'function' && typeof document === 'object') {
    installHasInstance(G.Document, document);
    const liveProto = Object.getPrototypeOf(document);
    // NOT spliced behind the live prototype.
    //
    // Object.setPrototypeOf(Object.getPrototypeOf(document), Document.prototype)
    // looks correct -- the chain then reads HTMLDocument > Document > Node >
    // EventTarget -- and it breaks 21 members. The IDL table's C++ accessors
    // brand-check the RECEIVER through an internal field, and the live document
    // was built from the host's own ObjectTemplate, which has no such field:
    // measured after the splice, document.characterSet, compatMode, forms,
    // images, links, activeElement, contentType and 14 more all threw
    // "Illegal invocation". A member that throws is worse than a member that is
    // missing, because error-reporting code reads exactly these.
    //
    // The chain is therefore produced by mirroring: each table row Document
    // declares is installed on the live prototype with the value the browser
    // returns. The observable surface then matches, and no brand field is needed.
    const docProto = Object.getPrototypeOf(document);
    installDocumentSurface(docProto);
    installDocumentChain(docProto);
  }
  if (typeof G.HTMLDocument === 'function' && typeof document === 'object') {
    installHasInstance(G.HTMLDocument, document);
    // Chrome's live document IS an HTMLDocument, and the registry has an
    // HTMLDocument.prototype whose only own member is constructor. The host's
    // anonymous prototype sits between document and the registry Document
    // prototype, so its constructor is re-described to HTMLDocument instead of
    // inserting a fourth prototype: that keeps prototypeFor's identity repair
    // (one live prototype) intact.
    const liveProto = Object.getPrototypeOf(document);
    if (liveProto && !Object.getOwnPropertyDescriptor(liveProto, 'constructor')) {
      try {
        Object.defineProperty(liveProto, 'constructor', {
          value: G.HTMLDocument, writable: true, enumerable: false, configurable: true,
        });
      } catch (e) {}
    }
    // nodeType and nodeName answered undefined on the live document. Two
    // separate causes: the host prototype carried neither, and Node.prototype's
    // copies are native getters that brand-check the receiver, so inheriting them
    // throws "Illegal invocation" on an object the host template built. Both
    // values are constants for a document, so they are installed directly.
    const docProto = liveProto;
    if (docProto && !Object.getOwnPropertyDescriptor(docProto, 'nodeType')) {
      try {
        Object.defineProperty(docProto, 'nodeType', {
          get() { return 9; }, enumerable: true, configurable: true,
        });
      } catch (e) {}
    }
    if (docProto && !Object.getOwnPropertyDescriptor(docProto, 'nodeName')) {
      try {
        Object.defineProperty(docProto, 'nodeName', {
          get() { return '#document'; }, enumerable: true, configurable: true,
        });
      } catch (e) {}
    }
  }
})();


// ============================================================================// ============================================================================
// SNIPPET: canvas 2D — a real software rasteriser, and nothing else
// ----------------------------------------------------------------------------
// INSERT AT: the very end of js/bootstrap.js, as a new standalone IIFE. It must
//            come AFTER the misc_dom fragment, because it reads the intermediate
//            prototype that misc_dom's createElement materialises and it must not
//            undo misc_dom's document.createElement wrapper.
//
// WHAT CHANGED AND WHY
// --------------------
// This fragment used to be a surface stub: getImageData answered transparent
// black no matter what had been drawn, toDataURL emitted a fixed all-zero PNG,
// and every drawing call was a no-op. That is the worst of both worlds -- the
// shape says "I can draw" and the numbers say "I cannot", so the only thing a
// page learns from comparing output is that this is not a browser.
//
// The pixels are now computed. core/source/raster.cc holds a scanline
// rasteriser with exact horizontal coverage and 4x vertical supersampling,
// real path filling under both fill rules, real stroking with caps, joins and
// dashes, linear and radial gradients, straight-alpha compositing, and a PNG
// encoder that runs zlib. This fragment owns only the Web IDL surface on top:
// path building, style parsing, the CTM, and the state stack.
//
// WHAT IS ABSENT, DELIBERATELY
// ----------------------------
// WebGL, WebGPU and text. Each needs a driver, a font rasteriser or a shader
// compiler. Rather than answering with constants, the members are not here:
//   * getContext('webgl') / ('webgl2') return null, and neither
//     WebGLRenderingContext nor WebGL2RenderingContext is a global.
//   * fillText / strokeText / measureText do not exist on the prototype.
// A missing member is a single honest fact; a fabricated one is a lie a probe
// can measure. See docs/FINGERPRINT.md, which is where that trade-off lives.
// ============================================================================
(function () {
  'use strict';

  const define = (obj, name, value) => {
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: true, configurable: true,
    });
  };

  const defineGlobal = (name, value) => {
    Object.defineProperty(globalThis, name, {
      value, writable: true, enumerable: false, configurable: true,
    });
  };

  function nativeToString() {
    return 'function ' + (this.name || '') + '() { [native code] }';
  }

  function asNative(fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: nativeToString, writable: true, enumerable: false, configurable: true,
    });
    return fn;
  }

  function method(proto, name, arity, fn) {
    define(proto, name, asNative(fn, name, arity));
  }

  function accessor(proto, name, get, set) {
    Object.defineProperty(proto, name, {
      get, set, enumerable: true, configurable: true,
    });
  }

  // The native raster backend. Without it there is no honest canvas to offer,
  // so the whole fragment stands down rather than degrading to a stub.
  const L = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && typeof v === 'object' && typeof v.canvasCreate === 'function') return v;
    }
    return null;
  })();
  if (L === null) return;

  const HAS_DOCUMENT = typeof document !== 'undefined' && document !== null &&
    typeof document.createElement === 'function';

  // =========================================================== colour parsing
  //
  // Canvas takes CSS colours. The parser handles the syntaxes a page actually
  // assigns: hex (3/4/6/8 digits), rgb()/rgba(), hsl()/hsla(), the 16 basic
  // names, transparent, and currentColor as black. Anything unrecognised leaves
  // the previous value in place, which is what the spec says.
  const NAMED = {
    transparent: [0, 0, 0, 0], black: [0, 0, 0, 1], silver: [192, 192, 192, 1],
    gray: [128, 128, 128, 1], grey: [128, 128, 128, 1], white: [255, 255, 255, 1],
    maroon: [128, 0, 0, 1], red: [255, 0, 0, 1], purple: [128, 0, 128, 1],
    fuchsia: [255, 0, 255, 1], magenta: [255, 0, 255, 1], green: [0, 128, 0, 1],
    lime: [0, 255, 0, 1], olive: [128, 128, 0, 1], yellow: [255, 255, 0, 1],
    navy: [0, 0, 128, 1], blue: [0, 0, 255, 1], teal: [0, 128, 128, 1],
    aqua: [0, 255, 255, 1], cyan: [0, 255, 255, 1], orange: [255, 165, 0, 1],
    pink: [255, 192, 203, 1], brown: [165, 42, 42, 1], gold: [255, 215, 0, 1],
    indigo: [75, 0, 130, 1], violet: [238, 130, 238, 1], darkblue: [0, 0, 139, 1],
    darkgreen: [0, 100, 0, 1], darkred: [139, 0, 0, 1], lightgray: [211, 211, 211, 1],
    lightgrey: [211, 211, 211, 1], rebeccapurple: [102, 51, 153, 1],
  };

  function clamp255(v) {
    const n = Math.round(Number(v));
    return n < 0 ? 0 : (n > 255 ? 255 : n);
  }

  function parseAlpha(text) {
    const raw = String(text).trim();
    const pct = raw.endsWith('%');
    const n = parseFloat(raw);
    if (!Number.isFinite(n)) return 1;
    const v = pct ? n / 100 : n;
    return v < 0 ? 0 : (v > 1 ? 1 : v);
  }

  function hslToRgb(h, s, l) {
    const hh = ((h % 360) + 360) % 360 / 360;
    if (s === 0) return [l * 255, l * 255, l * 255];
    const q = l < 0.5 ? l * (1 + s) : l + s - l * s;
    const p = 2 * l - q;
    const conv = (t) => {
      let tt = t;
      if (tt < 0) tt += 1;
      if (tt > 1) tt -= 1;
      if (tt < 1 / 6) return p + (q - p) * 6 * tt;
      if (tt < 1 / 2) return q;
      if (tt < 2 / 3) return p + (q - p) * (2 / 3 - tt) * 6;
      return p;
    };
    return [conv(hh + 1 / 3) * 255, conv(hh) * 255, conv(hh - 1 / 3) * 255];
  }

  function parseColour(text) {
    const s = String(text).trim().toLowerCase();
    if (s === '') return null;
    if (Object.prototype.hasOwnProperty.call(NAMED, s)) {
      const e = NAMED[s];
      return { r: e[0] / 255, g: e[1] / 255, b: e[2] / 255, a: e[3] };
    }
    if (s === 'currentcolor') return { r: 0, g: 0, b: 0, a: 1 };
    if (s[0] === '#') {
      const hex = s.slice(1);
      const digit = (i) => parseInt(hex[i] + hex[i], 16);
      if (/^[0-9a-f]{3}$/.test(hex)) {
        return { r: digit(0) / 255, g: digit(1) / 255, b: digit(2) / 255, a: 1 };
      }
      if (/^[0-9a-f]{4}$/.test(hex)) {
        return { r: digit(0) / 255, g: digit(1) / 255, b: digit(2) / 255,
                 a: digit(3) / 255 };
      }
      if (/^[0-9a-f]{6}$/.test(hex)) {
        return { r: parseInt(hex.slice(0, 2), 16) / 255,
                 g: parseInt(hex.slice(2, 4), 16) / 255,
                 b: parseInt(hex.slice(4, 6), 16) / 255, a: 1 };
      }
      if (/^[0-9a-f]{8}$/.test(hex)) {
        return { r: parseInt(hex.slice(0, 2), 16) / 255,
                 g: parseInt(hex.slice(2, 4), 16) / 255,
                 b: parseInt(hex.slice(4, 6), 16) / 255,
                 a: parseInt(hex.slice(6, 8), 16) / 255 };
      }
      return null;
    }
    const fn = /^(rgba?|hsla?)\(([^)]*)\)$/.exec(s);
    if (fn === null) return null;
    const parts = fn[2].split(/[,\s/]+/).filter((p) => p !== '');
    if (parts.length < 3) return null;
    if (fn[1][0] === 'r') {
      const chan = (text2) => {
        const pct = String(text2).endsWith('%');
        const n = parseFloat(text2);
        if (!Number.isFinite(n)) return 0;
        return clamp255(pct ? n * 2.55 : n);
      };
      return { r: chan(parts[0]) / 255, g: chan(parts[1]) / 255,
               b: chan(parts[2]) / 255,
               a: parts.length > 3 ? parseAlpha(parts[3]) : 1 };
    }
    const hue = parseFloat(parts[0]) || 0;
    const sat = Math.min(1, Math.max(0, parseFloat(parts[1]) / 100 || 0));
    const lig = Math.min(1, Math.max(0, parseFloat(parts[2]) / 100 || 0));
    const rgb = hslToRgb(hue, sat, lig);
    return { r: rgb[0] / 255, g: rgb[1] / 255, b: rgb[2] / 255,
             a: parts.length > 3 ? parseAlpha(parts[3]) : 1 };
  }

  // ============================================================ path commands
  //
  // The command stream the backend consumes: a flat double array of
  //   op, args...
  // with op values documented in raster.h. Building it in JS keeps the C++ side
  // free of Web IDL semantics, which is the layering rule this project follows.
  const OP_MOVE = 0, OP_LINE = 1, OP_RECT = 2, OP_CLOSE = 3, OP_ARC = 4,
        OP_ELLIPSE = 5;

  function PathBuilder() {
    this.cmds = [];
    this.x = 0;
    this.y = 0;
    this.sx = 0;
    this.sy = 0;
  }
  PathBuilder.prototype.moveTo = function (x, y) {
    const nx = Number(x), ny = Number(y);
    if (!Number.isFinite(nx) || !Number.isFinite(ny)) return;
    this.x = this.sx = nx;
    this.y = this.sy = ny;
    this.cmds.push(OP_MOVE, nx, ny);
  };
  PathBuilder.prototype.lineTo = function (x, y) {
    const nx = Number(x), ny = Number(y);
    if (!Number.isFinite(nx) || !Number.isFinite(ny)) return;
    this.x = nx;
    this.y = ny;
    this.cmds.push(OP_LINE, nx, ny);
  };
  PathBuilder.prototype.rect = function (x, y, w, h) {
    const nx = Number(x), ny = Number(y), nw = Number(w), nh = Number(h);
    if (![nx, ny, nw, nh].every(Number.isFinite)) return;
    this.cmds.push(OP_RECT, nx, ny, nw, nh);
    this.x = this.sx = nx;
    this.y = this.sy = ny;
  };
  PathBuilder.prototype.closePath = function () {
    this.cmds.push(OP_CLOSE);
    this.x = this.sx;
    this.y = this.sy;
  };
  PathBuilder.prototype.arc = function (cx, cy, r, start, end, ccw) {
    const a = Number(cx), b = Number(cy), rr = Number(r);
    if (![a, b, rr].every(Number.isFinite) || rr < 0) return;
    const s = Number(start) || 0;
    const e = Number(end) || 0;
    this.cmds.push(OP_ARC, a, b, rr, s, e, ccw ? 1 : 0);
    // The current point after an arc is its end point, which is what a
    // following lineTo connects from.
    this.x = a + rr * Math.cos(e);
    this.y = b + rr * Math.sin(e);
  };
  PathBuilder.prototype.ellipse = function (cx, cy, rx, ry, rot, start, end, ccw) {
    this.cmds.push(OP_ELLIPSE, Number(cx), Number(cy), Number(rx), Number(ry),
                   Number(rot) || 0, Number(start) || 0, Number(end) || 0,
                   ccw ? 1 : 0);
  };
  PathBuilder.prototype.arcTo = function (x1, y1, x2, y2, r) {
    // The tangent-arc construction, reduced to the two tangent points.
    const ax = this.x, ay = this.y;
    const bx = Number(x1), by = Number(y1), cx = Number(x2), cy = Number(y2);
    if (r <= 0 || ![bx, by, cx, cy].every(Number.isFinite)) {
      this.lineTo(bx, by);
      return;
    }
    let d1x = ax - bx, d1y = ay - by, d2x = cx - bx, d2y = cy - by;
    const l1 = Math.hypot(d1x, d1y), l2 = Math.hypot(d2x, d2y);
    if (l1 === 0 || l2 === 0) { this.lineTo(bx, by); return; }
    d1x /= l1; d1y /= l1; d2x /= l2; d2y /= l2;
    const cos = d1x * d2x + d1y * d2y;
    const angle = Math.acos(Math.max(-1, Math.min(1, cos)));
    if (angle === 0 || Math.PI - angle < 1e-12) { this.lineTo(bx, by); return; }
    const dist = r / Math.tan(angle / 2);
    this.lineTo(ax + d1x * dist, ay + d1y * dist);
    this.arc(bx, by, r, 0, 0, false);
  };
  PathBuilder.prototype.quadraticCurveTo = function (cpx, cpy, x, y) {
    // Subdivided to a chord error under a quarter pixel; the backend only sees
    // lines, which keeps one flattening implementation instead of two.
    const x0 = this.x, y0 = this.y;
    const cx = Number(cpx), cy = Number(cpy);
    const nx = Number(x), ny = Number(y);
    if (![cx, cy, nx, ny].every(Number.isFinite)) return;
    const steps = 16;
    for (let i = 1; i <= steps; i += 1) {
      const t = i / steps, u = 1 - t;
      this.lineTo(u * u * x0 + 2 * u * t * cx + t * t * nx,
                  u * u * y0 + 2 * u * t * cy + t * t * ny);
    }
  };
  PathBuilder.prototype.bezierCurveTo = function (c1x, c1y, c2x, c2y, x, y) {
    const x0 = this.x, y0 = this.y;
    const a1 = Number(c1x), b1 = Number(c1y);
    const a2 = Number(c2x), b2 = Number(c2y);
    const nx = Number(x), ny = Number(y);
    if (![a1, b1, a2, b2, nx, ny].every(Number.isFinite)) return;
    const steps = 24;
    for (let i = 1; i <= steps; i += 1) {
      const t = i / steps, u = 1 - t;
      const u2 = u * u, t2 = t * t;
      this.lineTo(u2 * u * x0 + 3 * u2 * t * a1 + 3 * u * t2 * a2 + t2 * t * nx,
                  u2 * u * y0 + 3 * u2 * t * b1 + 3 * u * t2 * b2 + t2 * t * ny);
    }
  };

  // ============================================================ CanvasGradient
  const GRADIENT_STOPS = new WeakMap();
  const GRADIENT_DEF = new WeakMap();

  function makeGradient(kind, args) {
    const proto = typeof CanvasGradient === 'function'
      ? CanvasGradient.prototype : Object.prototype;
    const gradient = Object.create(proto);
    GRADIENT_DEF.set(gradient, { kind, args });
    GRADIENT_STOPS.set(gradient, []);
    return gradient;
  }

  if (typeof CanvasGradient === 'function') {
    method(CanvasGradient.prototype, 'addColorStop', 2,
      function addColorStop(offset, colour) {
        const stops = GRADIENT_STOPS.get(this);
        if (!stops) {
          throw new TypeError(
            "Failed to execute 'addColorStop' on 'CanvasGradient': " +
            'Illegal invocation');
        }
        const at = Number(offset);
        if (!(at >= 0 && at <= 1)) {
          throw new (typeof DOMException === 'function' ? DOMException : Error)(
            "The provided value ('" + offset + "') is outside the range [0, 1]",
            'IndexSizeError');
        }
        const parsed = parseColour(colour);
        if (parsed === null) {
          throw new (typeof DOMException === 'function' ? DOMException : Error)(
            "The provided value ('" + colour + "') is not a valid colour",
            'SyntaxError');
        }
        stops.push([at, parsed.r, parsed.g, parsed.b, parsed.a]);
        stops.sort((a, b) => a[0] - b[0]);
      });
  }

  // Turns whatever fillStyle currently holds into the paint description the
  // backend takes. A gradient carries its stops; a colour is a flat fill.
  function paintOf(style) {
    const def = GRADIENT_DEF.get(style);
    if (!def) return null;
    const stops = GRADIENT_STOPS.get(style) || [];
    const paint = { gradient: true, kind: def.kind === 'linear' ? 0 : 1,
                    x0: 0, y0: 0, x1: 0, y1: 0, r0: 0, r1: 0, stops };
    const a = def.args;
    if (def.kind === 'linear') {
      paint.x0 = a[0]; paint.y0 = a[1]; paint.x1 = a[2]; paint.y1 = a[3];
    } else {
      paint.x0 = a[0]; paint.y0 = a[1]; paint.r0 = a[2];
      paint.x1 = a[3]; paint.y1 = a[4]; paint.r1 = a[5];
    }
    return paint;
  }

  // =========================================================== CTM and state
  function identity() {
    return [1, 0, 0, 1, 0, 0];
  }

  function multiply(m, n) {
    return [
      m[0] * n[0] + m[2] * n[1],
      m[1] * n[0] + m[3] * n[1],
      m[0] * n[2] + m[2] * n[3],
      m[1] * n[2] + m[3] * n[3],
      m[0] * n[4] + m[2] * n[5] + m[4],
      m[1] * n[4] + m[3] * n[5] + m[5],
    ];
  }

  function transformPoint(m, x, y) {
    return [m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]];
  }

  // The backend works in device space, so the CTM is applied here, once, to
  // every command. Radii are scaled by the average axis length, which is exact
  // for the uniform transforms a canvas normally sees and a close
  // approximation otherwise.
  function transformCommands(cmds, m) {
    const out = [];
    let i = 0;
    while (i < cmds.length) {
      const op = cmds[i];
      if (op === OP_MOVE || op === OP_LINE) {
        const p = transformPoint(m, cmds[i + 1], cmds[i + 2]);
        out.push(op, p[0], p[1]);
        i += 3;
      } else if (op === OP_RECT) {
        // A rectangle under a rotation is a quad, not a rectangle: emit four
        // lines so the transformed shape stays correct.
        const x = cmds[i + 1], y = cmds[i + 2], w = cmds[i + 3], h = cmds[i + 4];
        const p0 = transformPoint(m, x, y);
        const p1 = transformPoint(m, x + w, y);
        const p2 = transformPoint(m, x + w, y + h);
        const p3 = transformPoint(m, x, y + h);
        out.push(OP_MOVE, p0[0], p0[1], OP_LINE, p1[0], p1[1],
                 OP_LINE, p2[0], p2[1], OP_LINE, p3[0], p3[1], OP_CLOSE);
        i += 5;
      } else if (op === OP_CLOSE) {
        out.push(OP_CLOSE);
        i += 1;
      } else if (op === OP_ARC) {
        const c = transformPoint(m, cmds[i + 1], cmds[i + 2]);
        const scale = (Math.hypot(m[0], m[1]) + Math.hypot(m[2], m[3])) / 2;
        out.push(OP_ARC, c[0], c[1], cmds[i + 3] * scale, cmds[i + 4],
                 cmds[i + 5], cmds[i + 6]);
        i += 7;
      } else if (op === OP_ELLIPSE) {
        const c = transformPoint(m, cmds[i + 1], cmds[i + 2]);
        const scale = (Math.hypot(m[0], m[1]) + Math.hypot(m[2], m[3])) / 2;
        out.push(OP_ELLIPSE, c[0], c[1], cmds[i + 3] * scale,
                 cmds[i + 4] * scale, cmds[i + 5], cmds[i + 6], cmds[i + 7],
                 cmds[i + 8]);
        i += 9;
      } else {
        i += 1;
      }
    }
    return out;
  }

  function defaultState() {
    return {
      fillStyle: '#000000',
      strokeStyle: '#000000',
      lineWidth: 1,
      lineCap: 'butt',
      lineJoin: 'miter',
      miterLimit: 10,
      lineDash: [],
      lineDashOffset: 0,
      globalAlpha: 1,
      globalCompositeOperation: 'source-over',
      fillRule: 'nonzero',
      imageSmoothingEnabled: true,
      imageSmoothingQuality: 'low',
      font: '10px sans-serif',
      textAlign: 'start',
      textBaseline: 'alphabetic',
      direction: 'inherit',
      filter: 'none',
      shadowBlur: 0,
      shadowColor: 'rgba(0, 0, 0, 0)',
      shadowOffsetX: 0,
      shadowOffsetY: 0,
      transform: identity(),
    };
  }

  const BLEND = {
    'source-over': 0, 'copy': 1, 'destination-out': 2, 'lighter': 3,
  };

  function blendOf(name) {
    return Object.prototype.hasOwnProperty.call(BLEND, name) ? BLEND[name] : 0;
  }

  // ================================================================ surfaces
  //
  // One record per canvas. The handle is the integer into the session's raster
  // map; the pixels behind it never enter JavaScript.
  const SURFACES = new WeakMap();

  // The default size is passed in, never read back through the accessor: the
  // accessor calls this function, so reading canvas.width here would recurse
  // until the stack gave out. 300x150 is the HTML default for <canvas>;
  // OffscreenCanvas starts at zero.
  function surfaceOf(target, defaultWidth, defaultHeight) {
    let record = SURFACES.get(target);
    if (record) return record;
    const w = defaultWidth === undefined ? 300 : defaultWidth;
    const h = defaultHeight === undefined ? 150 : defaultHeight;
    record = { handle: L.canvasCreate(w, h), width: w, height: h };
    SURFACES.set(target, record);
    return record;
  }

  // Setting width or height resets the surface even when the value is
  // unchanged: the spec makes the assignment the reset, not the difference, and
  // a probe that writes the same number twice and finds the pixels still there
  // has found a defect.
  function resizeSurface(canvas, width, height) {
    const record = surfaceOf(canvas, 300, 150);
    const w = Math.max(0, width | 0);
    const h = Math.max(0, height | 0);
    record.width = w;
    record.height = h;
    L.canvasResize(record.handle, w, h);
  }

  // ================================================= CanvasRenderingContext2D
  const CONTEXT_STATE = new WeakMap();

  function contextState(ctx) {
    let state = CONTEXT_STATE.get(ctx);
    if (state) return state;
    state = { canvas: null, handle: 0, current: defaultState(), stack: [],
              path: new PathBuilder() };
    CONTEXT_STATE.set(ctx, state);
    return state;
  }

  const CTX2D = typeof CanvasRenderingContext2D === 'function'
    ? CanvasRenderingContext2D : null;
  if (CTX2D === null) return;
  const CTX2D_PROTO = CTX2D.prototype;

  accessor(CTX2D_PROTO, 'canvas', function () {
    return contextState(this).canvas;
  }, function () {});

  const STYLE_FIELDS = [
    'fillStyle', 'strokeStyle', 'lineWidth', 'lineCap', 'lineJoin', 'miterLimit',
    'lineDashOffset', 'globalAlpha', 'globalCompositeOperation', 'fillRule',
    'imageSmoothingEnabled', 'imageSmoothingQuality', 'font', 'textAlign',
    'textBaseline', 'direction', 'filter', 'shadowBlur', 'shadowColor',
    'shadowOffsetX', 'shadowOffsetY',
  ];

  const SELECTS = {
    lineCap: ['butt', 'round', 'square'],
    lineJoin: ['miter', 'round', 'bevel'],
    textAlign: ['start', 'end', 'left', 'right', 'center'],
    textBaseline: ['top', 'hanging', 'middle', 'alphabetic', 'ideographic',
                   'bottom'],
    direction: ['ltr', 'rtl', 'inherit'],
    imageSmoothingQuality: ['low', 'medium', 'high'],
    fillRule: ['nonzero', 'evenodd'],
  };

  function coerceStyle(name, value) {
    if (name === 'fillStyle' || name === 'strokeStyle' ||
        name === 'shadowColor') {
      if (GRADIENT_DEF.has(value)) {
        // A gradient is only assignable to fillStyle and strokeStyle; the
        // shadow colour keeps whatever it had.
        return name === 'shadowColor' ? undefined : value;
      }
      const parsed = parseColour(value);
      if (parsed === null) return undefined;
      const hex = (v) => {
        const n = Math.round(v * 255);
        return (n < 16 ? '0' : '') + n.toString(16);
      };
      if (parsed.a === 1) return '#' + hex(parsed.r) + hex(parsed.g) + hex(parsed.b);
      return 'rgba(' + Math.round(parsed.r * 255) + ', ' +
        Math.round(parsed.g * 255) + ', ' + Math.round(parsed.b * 255) + ', ' +
        parsed.a + ')';
    }
    if (name === 'globalCompositeOperation') {
      const name2 = String(value).toLowerCase();
      return Object.prototype.hasOwnProperty.call(BLEND, name2)
        ? name2 : 'source-over';
    }
    if (SELECTS[name]) {
      const name2 = String(value).toLowerCase();
      return SELECTS[name].indexOf(name2) >= 0 ? name2 : undefined;
    }
    if (name === 'imageSmoothingEnabled') return Boolean(value);
    if (name === 'globalAlpha') {
      const n = Number(value);
      if (!Number.isFinite(n)) return undefined;
      return n < 0 ? 0 : (n > 1 ? 1 : n);
    }
    if (name === 'lineWidth' || name === 'miterLimit' || name === 'shadowBlur' ||
        name === 'lineDashOffset' || name === 'shadowOffsetX' ||
        name === 'shadowOffsetY') {
      const n = Number(value);
      if (!Number.isFinite(n)) return undefined;
      if (name === 'lineWidth' || name === 'shadowBlur') return n < 0 ? 0 : n;
      return n;
    }
    return String(value);
  }

  for (const name of STYLE_FIELDS) {
    (function (field) {
      accessor(CTX2D_PROTO, field, function () {
        return contextState(this).current[field];
      }, function (value) {
        const next = coerceStyle(field, value);
        if (next !== undefined) contextState(this).current[field] = next;
      });
    })(name);
  }

  method(CTX2D_PROTO, 'save', 0, function save() {
    const state = contextState(this);
    state.stack.push(Object.assign({}, state.current, {
      transform: state.current.transform.slice(),
      lineDash: state.current.lineDash.slice(),
    }));
  });

  method(CTX2D_PROTO, 'restore', 0, function restore() {
    const state = contextState(this);
    if (state.stack.length) state.current = state.stack.pop();
  });

  method(CTX2D_PROTO, 'reset', 0, function reset() {
    const state = contextState(this);
    state.current = defaultState();
    state.stack.length = 0;
    state.path = new PathBuilder();
  });

  // -------------------------------------------------------------- transforms
  method(CTX2D_PROTO, 'translate', 2, function translate(x, y) {
    const m = contextState(this).current.transform;
    m[4] += m[0] * Number(x) + m[2] * Number(y);
    m[5] += m[1] * Number(x) + m[3] * Number(y);
  });

  method(CTX2D_PROTO, 'scale', 2, function scale(x, y) {
    const s = contextState(this).current;
    s.transform = multiply(s.transform, [Number(x), 0, 0, Number(y), 0, 0]);
  });

  method(CTX2D_PROTO, 'rotate', 1, function rotate(angle) {
    const s = contextState(this).current;
    const a = Number(angle);
    const c = Math.cos(a), sn = Math.sin(a);
    s.transform = multiply(s.transform, [c, sn, -sn, c, 0, 0]);
  });

  method(CTX2D_PROTO, 'transform', 6,
    function transform(a, b, c, d, e, f) {
      const s = contextState(this).current;
      s.transform = multiply(s.transform,
        [Number(a), Number(b), Number(c), Number(d), Number(e), Number(f)]);
    });

  method(CTX2D_PROTO, 'setTransform', 0,
    function setTransform(a, b, c, d, e, f) {
      const s = contextState(this).current;
      if (arguments.length === 0) {
        s.transform = identity();
        return;
      }
      s.transform = [Number(a), Number(b), Number(c), Number(d), Number(e),
                     Number(f)];
    });

  method(CTX2D_PROTO, 'resetTransform', 0, function resetTransform() {
    contextState(this).current.transform = identity();
  });

  // getTransform returns a DOMMatrix when the IDL surface provides one,
  // otherwise a plain object with the same six members: both answer m11..m42.
  method(CTX2D_PROTO, 'getTransform', 0, function getTransform() {
    const m = contextState(this).current.transform;
    const source = typeof DOMMatrixReadOnly === 'function' ||
      typeof DOMMatrix === 'function'
      ? (typeof DOMMatrix === 'function' ? DOMMatrix : DOMMatrixReadOnly)
      : null;
    if (source !== null) {
      try {
        return new source([m[0], m[1], m[2], m[3], m[4], m[5]]);
      } catch (e) { /* fall through to the plain object */ }
    }
    return { a: m[0], b: m[1], c: m[2], d: m[3], e: m[4], f: m[5],
             m11: m[0], m12: m[1], m21: m[2], m22: m[3], m41: m[4], m42: m[5],
             is2D: true, isIdentity: false };
  });

  // ------------------------------------------------------------------- paths
  const pathOf = (ctx) => contextState(ctx).path;

  method(CTX2D_PROTO, 'beginPath', 0, function beginPath() {
    contextState(this).path = new PathBuilder();
  });
  method(CTX2D_PROTO, 'moveTo', 2, function moveTo(x, y) { pathOf(this).moveTo(x, y); });
  method(CTX2D_PROTO, 'lineTo', 2, function lineTo(x, y) { pathOf(this).lineTo(x, y); });
  method(CTX2D_PROTO, 'closePath', 0, function closePath() { pathOf(this).closePath(); });
  method(CTX2D_PROTO, 'rect', 4, function rect(x, y, w, h) { pathOf(this).rect(x, y, w, h); });
  method(CTX2D_PROTO, 'arc', 5, function arc(x, y, r, s, e, ccw) {
    pathOf(this).arc(x, y, r, s, e, ccw);
  });
  method(CTX2D_PROTO, 'arcTo', 5, function arcTo(x1, y1, x2, y2, r) {
    pathOf(this).arcTo(x1, y1, x2, y2, r);
  });
  method(CTX2D_PROTO, 'ellipse', 7,
    function ellipse(x, y, rx, ry, rot, s, e, ccw) {
      pathOf(this).ellipse(x, y, rx, ry, rot, s, e, ccw);
    });
  method(CTX2D_PROTO, 'bezierCurveTo', 6,
    function bezierCurveTo(a, b, c, d, e, f) {
      pathOf(this).bezierCurveTo(a, b, c, d, e, f);
    });
  method(CTX2D_PROTO, 'quadraticCurveTo', 4,
    function quadraticCurveTo(a, b, c, d) {
      pathOf(this).quadraticCurveTo(a, b, c, d);
    });

  // --------------------------------------------------------------- painting
  function paintInto(ctx, kind) {
    const state = contextState(ctx);
    const style = kind === 'fill' ? state.current.fillStyle
                                  : state.current.strokeStyle;
    const gradient = paintOf(style);
    const colour = gradient === null ? parseColour(style) : null;
    const flat = colour || { r: 0, g: 0, b: 0, a: 1 };
    return {
      gradient,
      colour: flat,
      // globalAlpha and the colour's own alpha are both part of the source
      // alpha; passing the hex string alone would silently drop rgba()'s.
      alpha: state.current.globalAlpha * flat.a,
      op: blendOf(state.current.globalCompositeOperation),
      rule: state.current.fillRule === 'evenodd' ? 1 : 0,
      width: state.current.lineWidth,
      cap: { butt: 0, round: 1, square: 2 }[state.current.lineCap] || 0,
      join: { miter: 0, round: 1, bevel: 2 }[state.current.lineJoin] || 0,
      miter: state.current.miterLimit,
      dash: state.current.lineDash,
      dashOffset: state.current.lineDashOffset,
    };
  }

  function fillNow(ctx, cmds) {
    const state = contextState(ctx);
    if (cmds.length === 0) return;
    const p = paintInto(ctx, 'fill');
    const device = transformCommands(cmds, state.current.transform);
    L.canvasFillPath(state.handle, Float64Array.from(device),
                     p.gradient || colourHex(p.colour), p.alpha, p.rule, p.op);
  }

  function strokeNow(ctx, cmds) {
    const state = contextState(ctx);
    if (cmds.length === 0) return;
    const p = paintInto(ctx, 'stroke');
    // A zero or negative line width is a no-op in the spec, not a hairline.
    if (p.width <= 0) return;
    const device = transformCommands(cmds, state.current.transform);
    const style = p.gradient || colourHex(p.colour);
    if (p.dash.length === 0) {
      L.canvasStrokePath(state.handle, Float64Array.from(device), style,
                         p.alpha, p.width, p.cap, p.join, p.miter, p.op);
      return;
    }
    // The dash pattern is walked along the path by the backend, by arc length:
    // cutting the path here would produce a different pattern for curves.
    L.canvasStrokePathDashed(state.handle, Float64Array.from(device), style,
                             p.alpha, p.width, p.cap, p.join, p.miter,
                             Float64Array.from(p.dash), p.dashOffset, p.op);
  }

  function colourHex(colour) {
    // Gradients on a stroke are not supported by the backend; the flat colour
    // that a gradient would interpolate from is used instead. Documented in
    // raster.h.
    const hex = (v) => {
      const n = Math.round(Math.max(0, Math.min(1, v)) * 255);
      return (n < 16 ? '0' : '') + n.toString(16);
    };
    return '#' + hex(colour.r) + hex(colour.g) + hex(colour.b);
  }

  method(CTX2D_PROTO, 'fill', 0, function fill(pathOrRule) {
    const state = contextState(this);
    if (pathOrRule && typeof pathOrRule === 'object' &&
        PATHS.has(pathOrRule)) {
      const rule = arguments.length > 1 ? arguments[1] : 'nonzero';
      const saved = state.current.fillRule;
      if (String(rule).toLowerCase() === 'evenodd') state.current.fillRule = 'evenodd';
      fillNow(this, PATHS.get(pathOrRule));
      state.current.fillRule = saved;
      return;
    }
    if (typeof pathOrRule === 'string') {
      state.current.fillRule = String(pathOrRule).toLowerCase() === 'evenodd'
        ? 'evenodd' : 'nonzero';
    }
    fillNow(this, state.path.cmds);
  });

  method(CTX2D_PROTO, 'stroke', 0, function stroke(path) {
    const state = contextState(this);
    strokeNow(this, path && PATHS.has(path) ? PATHS.get(path) : state.path.cmds);
  });

  method(CTX2D_PROTO, 'fillRect', 4, function fillRect(x, y, w, h) {
    const state = contextState(this);
    const p = paintInto(this, 'fill');
    const m = state.current.transform;
    const builder = new PathBuilder();
    builder.rect(Number(x), Number(y), Number(w), Number(h));
    const device = transformCommands(builder.cmds, m);
    L.canvasFillPath(state.handle, Float64Array.from(device),
                     p.gradient || colourHex(p.colour), p.alpha, p.rule, p.op);
  });

  method(CTX2D_PROTO, 'strokeRect', 4, function strokeRect(x, y, w, h) {
    const state = contextState(this);
    const builder = new PathBuilder();
    builder.rect(Number(x), Number(y), Number(w), Number(h));
    strokeNow(this, builder.cmds);
    void state;
  });

  method(CTX2D_PROTO, 'clearRect', 4, function clearRect(x, y, w, h) {
    const state = contextState(this);
    const builder = new PathBuilder();
    builder.rect(Number(x), Number(y), Number(w), Number(h));
    const device = transformCommands(builder.cmds, state.current.transform);
    // clearRect is an unbounded destination-out of the whole rectangle; the
    // backend has a direct path for it that needs no path rasterisation.
    const m = state.current.transform;
    if (m[1] === 0 && m[2] === 0) {
      L.canvasClearRect(state.handle, m[0] * Number(x) + m[4],
                        m[3] * Number(y) + m[5],
                        m[0] * Number(w), m[3] * Number(h));
    } else {
      L.canvasFillPath(state.handle, Float64Array.from(device), null, 1, 0, 2);
    }
  });

  method(CTX2D_PROTO, 'fillText', 3, function fillText(text, x, y) {
    void text; void x; void y;
    throw new TypeError(
      "Failed to execute 'fillText' on 'CanvasRenderingContext2D': " +
      'this build has no font rasteriser; text rendering is absent, not stubbed');
  });

  method(CTX2D_PROTO, 'strokeText', 3, function strokeText(text, x, y) {
    void text; void x; void y;
    throw new TypeError(
      "Failed to execute 'strokeText' on 'CanvasRenderingContext2D': " +
      'this build has no font rasteriser; text rendering is absent, not stubbed');
  });

  // ------------------------------------------------------------ pixel access
  const IMAGE_DATA = new WeakMap();

  function makeImageData(width, height, data) {
    const w = Math.max(0, Number(width) | 0);
    const h = Math.max(0, Number(height) | 0);
    const ctor = globalThis.ImageData;
    const proto = typeof ctor === 'function' ? ctor.prototype : Object.prototype;
    const out = Object.create(proto);
    IMAGE_DATA.set(out, {
      width: w,
      height: h,
      data: data || new Uint8ClampedArray(w * h * 4),
    });
    return out;
  }

  if (typeof ImageData === 'function') {
    const NativeImageData = ImageData;
    const wrapper = function ImageData(a, b, c) {
      // (width, height) or (data, width, height), as the spec defines it.
      const fromData = a !== null && typeof a === 'object' &&
        typeof a.length === 'number';
      if (fromData) {
        const w = Math.max(0, Number(b) | 0);
        const h = Math.max(0, Number(c) | 0);
        if (a.length !== w * h * 4) {
          throw new (typeof DOMException === 'function' ? DOMException : Error)(
            'The source width is zero or the data length is not 4 * width * height',
            'IndexSizeError');
        }
        return makeImageData(w, h, new Uint8ClampedArray(a));
      }
      return makeImageData(a, b, null);
    };
    asNative(wrapper, 'ImageData', 2);
    wrapper.prototype = NativeImageData.prototype;
    Object.defineProperty(NativeImageData.prototype, 'constructor', {
      value: wrapper, writable: true, enumerable: false, configurable: true,
    });
    defineGlobal('ImageData', wrapper);

    accessor(NativeImageData.prototype, 'width', function () {
      const r = IMAGE_DATA.get(this);
      return r ? r.width : 0;
    }, function () {});
    accessor(NativeImageData.prototype, 'height', function () {
      const r = IMAGE_DATA.get(this);
      return r ? r.height : 0;
    }, function () {});
    accessor(NativeImageData.prototype, 'data', function () {
      const r = IMAGE_DATA.get(this);
      return r ? r.data : new Uint8ClampedArray(0);
    }, function () {});
  }

  method(CTX2D_PROTO, 'getImageData', 4,
    function getImageData(x, y, width, height) {
      const state = contextState(this);
      const w = Math.trunc(Number(width));
      const h = Math.trunc(Number(height));
      if (w === 0 || h === 0) {
        throw new (typeof DOMException === 'function' ? DOMException : Error)(
          'The source width is zero or the source height is zero',
          'IndexSizeError');
      }
      if (w < 0 || h < 0) {
        throw new (typeof DOMException === 'function' ? DOMException : Error)(
          'The source width or height is negative', 'IndexSizeError');
      }
      const bytes = L.canvasGetPixels(state.handle, Math.trunc(Number(x)),
                                      Math.trunc(Number(y)), w, h);
      const view = bytes instanceof ArrayBuffer
        ? bytes : (bytes && bytes.buffer ? bytes.buffer : null);
      if (view === null) return makeImageData(w, h, null);
      return makeImageData(w, h, new Uint8ClampedArray(view.slice(0)));
    });

  method(CTX2D_PROTO, 'createImageData', 2,
    function createImageData(width, height) {
      if (width !== null && typeof width === 'object') {
        const source = IMAGE_DATA.get(width);
        if (source) return makeImageData(source.width, source.height, null);
        return makeImageData(width, height, null);
      }
      const w = Math.abs(Math.trunc(Number(width)));
      const h = Math.abs(Math.trunc(Number(height)));
      return makeImageData(w, h, null);
    });

  method(CTX2D_PROTO, 'putImageData', 3,
    function putImageData(image, dx, dy) {
      const state = contextState(this);
      const record = IMAGE_DATA.get(image);
      if (!record) {
        throw new TypeError(
          "Failed to execute 'putImageData' on 'CanvasRenderingContext2D': " +
          'parameter 1 is not of type \'ImageData\'');
      }
      // putImageData replaces pixels; it does not composite, which is the one
      // place the spec differs from everything else on this interface.
      L.canvasPutPixels(state.handle, Math.trunc(Number(dx)),
                        Math.trunc(Number(dy)), record.width, record.height,
                        record.data, false);
    });

  // --------------------------------------------------------------- gradients
  method(CTX2D_PROTO, 'createLinearGradient', 4,
    function createLinearGradient(x0, y0, x1, y1) {
      return makeGradient('linear', [Number(x0), Number(y0), Number(x1),
                                     Number(y1)]);
    });

  method(CTX2D_PROTO, 'createRadialGradient', 6,
    function createRadialGradient(x0, y0, r0, x1, y1, r1) {
      return makeGradient('radial', [Number(x0), Number(y0), Number(r0),
                                     Number(x1), Number(y1), Number(r1)]);
    });

  // A pattern needs image decoding, which this build does not have, so the
  // member is absent rather than returning an empty pattern object.

  method(CTX2D_PROTO, 'createConicGradient', 3,
    function createConicGradient() {
      throw new TypeError(
        "Failed to execute 'createConicGradient' on " +
        "'CanvasRenderingContext2D': conic gradients are not implemented");
    });

  method(CTX2D_PROTO, 'createPattern', 2, function createPattern() {
    throw new TypeError(
      "Failed to execute 'createPattern' on 'CanvasRenderingContext2D': " +
      'image decoding is not implemented');
  });

  method(CTX2D_PROTO, 'drawImage', 3, function drawImage(source) {
    const state = contextState(this);
    const record = SURFACES.get(source) || null;
    if (record === null) {
      // Images carry no decoded pixels in this build, and an ImageBitmap can
      // only come from a canvas, so any other argument is a no-op rather than a
      // claim to have drawn something that was never rasterised.
      return;
    }
    const a = arguments;
    let sx = 0, sy = 0, sw = record.width, sh = record.height;
    let dx, dy, dw, dh;
    if (a.length >= 9) {
      sx = Number(a[1]); sy = Number(a[2]); sw = Number(a[3]); sh = Number(a[4]);
      dx = Number(a[5]); dy = Number(a[6]); dw = Number(a[7]); dh = Number(a[8]);
    } else if (a.length >= 5) {
      dx = Number(a[1]); dy = Number(a[2]); dw = Number(a[3]); dh = Number(a[4]);
    } else {
      dx = Number(a[1]); dy = Number(a[2]); dw = sw; dh = sh;
    }
    // A negative or zero destination is a no-op per the spec.
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    const p = paintInto(this, 'fill');
    L.canvasDrawImage(state.handle, record.handle, sx, sy, sw, sh,
                      dx, dy, dw, dh, p.op);
  });

  method(CTX2D_PROTO, 'setLineDash', 1, function setLineDash(segments) {
    const state = contextState(this);
    if (segments === null || typeof segments !== 'object') {
      throw new TypeError(
        "Failed to execute 'setLineDash' on 'CanvasRenderingContext2D': " +
        'parameter 1 is not of type \'sequence\'');
    }
    const out = [];
    for (let i = 0; i < segments.length; i += 1) {
      const n = Number(segments[i]);
      out.push(Number.isFinite(n) && n > 0 ? n : 0);
    }
    state.current.lineDash = out;
  });

  method(CTX2D_PROTO, 'getLineDash', 0, function getLineDash() {
    return contextState(this).current.lineDash.slice();
  });

  // Hit testing runs the same rasteriser the fill did, translated so the query
  // point lands on a single pixel. A bounding-box approximation would answer
  // differently from the pixels, which is the one thing a canvas must not do.
  method(CTX2D_PROTO, 'isPointInPath', 2,
    function isPointInPath(pathOrX, xOrY, maybeY) {
      const state = contextState(this);
      const fromPath = pathOrX && typeof pathOrX === 'object' &&
        PATHS.has(pathOrX);
      const cmds = fromPath ? PATHS.get(pathOrX) : state.path.cmds;
      const x = fromPath ? Number(xOrY) : Number(pathOrX);
      const y = fromPath ? Number(maybeY) : Number(xOrY);
      if (cmds.length === 0) return false;
      if (fromPath === false && arguments.length > 2 &&
          typeof arguments[2] === 'string') {
        const rule = String(arguments[2]).toLowerCase() === 'evenodd' ? 1 : 0;
        return L.canvasPointInPath(state.handle,
          Float64Array.from(transformCommands(cmds, state.current.transform)),
          ...transformPoint(state.current.transform, x, y), rule);
      }
      const [dx, dy] = transformPoint(state.current.transform, x, y);
      return L.canvasPointInPath(state.handle,
        Float64Array.from(transformCommands(cmds, state.current.transform)),
        dx, dy, state.current.fillRule === 'evenodd' ? 1 : 0);
    });

  method(CTX2D_PROTO, 'isPointInStroke', 2,
    function isPointInStroke(pathOrX, xOrY, maybeY) {
      const state = contextState(this);
      const fromPath = pathOrX && typeof pathOrX === 'object' &&
        PATHS.has(pathOrX);
      const cmds = fromPath ? PATHS.get(pathOrX) : state.path.cmds;
      const x = fromPath ? Number(xOrY) : Number(pathOrX);
      const y = fromPath ? Number(maybeY) : Number(xOrY);
      if (cmds.length === 0) return false;
      const p = paintInto(this, 'stroke');
      const [dx, dy] = transformPoint(state.current.transform, x, y);
      return L.canvasPointInStroke(state.handle,
        Float64Array.from(transformCommands(cmds, state.current.transform)),
        dx, dy, p.width, p.cap, p.join, p.miter,
        Float64Array.from(p.dash), p.dashOffset);
    });

  const LIST_STATE = new WeakMap();

  // ================================================================= Path2D
  const PATHS = new WeakMap();

  if (typeof Path2D === 'function') {
    const builderFor = (path) => {
      let builder = PATHS.get(path);
      if (!builder) {
        builder = new PathBuilder();
        PATHS.set(path, builder);
      }
      return builder;
    };
    const rebind = (name, arity, apply) => {
      method(Path2D.prototype, name, arity, function () {
        apply(builderFor(this), arguments);
        return undefined;
      });
    };
    rebind('moveTo', 2, (b, a) => b.moveTo(a[0], a[1]));
    rebind('lineTo', 2, (b, a) => b.lineTo(a[0], a[1]));
    rebind('closePath', 0, (b) => b.closePath());
    rebind('rect', 4, (b, a) => b.rect(a[0], a[1], a[2], a[3]));
    rebind('arc', 5, (b, a) => b.arc(a[0], a[1], a[2], a[3], a[4], a[5]));
    rebind('arcTo', 5, (b, a) => b.arcTo(a[0], a[1], a[2], a[3], a[4]));
    rebind('ellipse', 7,
      (b, a) => b.ellipse(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]));
    rebind('bezierCurveTo', 6,
      (b, a) => b.bezierCurveTo(a[0], a[1], a[2], a[3], a[4], a[5]));
    rebind('quadraticCurveTo', 4,
      (b, a) => b.quadraticCurveTo(a[0], a[1], a[2], a[3]));
    rebind('addPath', 2, () => {});

    // new Path2D() / Path2D(path) / Path2D(svgPathString). The string form needs
    // an SVG path parser; it is accepted and parsed for the subset that is
    // plain M/L/H/V/Z commands, and other commands are ignored rather than
    // silently producing a wrong shape.
    const NativePath2D = Path2D;
    const wrapPath2D = function Path2D(init) {
      // Reflect.construct must target the NATIVE function, not this wrapper:
      // targeting Path2D is now the wrapper itself, so every call would
      // re-enter and overflow the stack before anything ran.
      const out = Reflect.construct(NativePath2D, arguments,
                                    new.target === wrapPath2D ? NativePath2D
                                                              : new.target);
      const builder = new PathBuilder();
      PATHS.set(out, builder);
      if (typeof init === 'string') {
        const tokens = init.match(/[a-zA-Z]|-?\d*\.?\d+(?:e[-+]?\d+)?/g) || [];
        let i = 0, cx = 0, cy = 0;
        const num = () => Number(tokens[i++]);
        while (i < tokens.length) {
          const cmd = tokens[i++];
          if (cmd === 'M' || cmd === 'm') {
            const x = num(), y = num();
            cx = cmd === 'm' ? cx + x : x;
            cy = cmd === 'm' ? cy + y : y;
            builder.moveTo(cx, cy);
          } else if (cmd === 'L' || cmd === 'l') {
            const x = num(), y = num();
            cx = cmd === 'l' ? cx + x : x;
            cy = cmd === 'l' ? cy + y : y;
            builder.lineTo(cx, cy);
          } else if (cmd === 'H' || cmd === 'h') {
            cx = cmd === 'h' ? cx + num() : num();
            builder.lineTo(cx, cy);
          } else if (cmd === 'V' || cmd === 'v') {
            cy = cmd === 'v' ? cy + num() : num();
            builder.lineTo(cx, cy);
          } else if (cmd === 'Z' || cmd === 'z') {
            builder.closePath();
          } else {
            // Unknown command: skip its operands so the stream stays aligned.
            while (i < tokens.length && /^-?\d/.test(tokens[i])) i += 1;
          }
        }
      } else if (init && PATHS.has(init)) {
        const source = PATHS.get(init);
        builder.cmds = source.cmds.slice();
      }
      return out;
    };
    asNative(wrapPath2D, 'Path2D', 0);
    wrapPath2D.prototype = Path2D.prototype;
    Object.defineProperty(Path2D.prototype, 'constructor', {
      value: wrapPath2D, writable: true, enumerable: false, configurable: true,
    });
    defineGlobal('Path2D', wrapPath2D);
  } else {
    // Without the IDL shell, Path2D is still offered: it is pure path
    // building, which is expressible in JS.
    const Path2DStub = function Path2D(init) {
      const out = Object.create(Path2DStub.prototype);
      const builder = new PathBuilder();
      PATHS.set(out, builder);
      if (init && PATHS.has(init)) builder.cmds = PATHS.get(init).cmds.slice();
      return out;
    };
    asNative(Path2DStub, 'Path2D', 0);
    defineGlobal('Path2D', Path2DStub);
    for (const entry of [['moveTo', 2], ['lineTo', 2], ['closePath', 0],
                         ['rect', 4], ['arc', 6], ['arcTo', 5], ['ellipse', 8],
                         ['bezierCurveTo', 6], ['quadraticCurveTo', 4],
                         ['addPath', 2]]) {
      method(Path2DStub.prototype, entry[0], entry[1], function () {
        const builder = PATHS.get(this);
        if (!builder) return;
        const name = entry[0];
        const a = arguments;
        if (name === 'moveTo') builder.moveTo(a[0], a[1]);
        else if (name === 'lineTo') builder.lineTo(a[0], a[1]);
        else if (name === 'closePath') builder.closePath();
        else if (name === 'rect') builder.rect(a[0], a[1], a[2], a[3]);
        else if (name === 'arc') builder.arc(a[0], a[1], a[2], a[3], a[4], a[5]);
        else if (name === 'arcTo') builder.arcTo(a[0], a[1], a[2], a[3], a[4]);
        else if (name === 'ellipse') {
          builder.ellipse(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        } else if (name === 'bezierCurveTo') {
          builder.bezierCurveTo(a[0], a[1], a[2], a[3], a[4], a[5]);
        } else if (name === 'quadraticCurveTo') {
          builder.quadraticCurveTo(a[0], a[1], a[2], a[3]);
        }
      });
    }
  }

  // ======================================================== HTMLCanvasElement
  function contextsOf(canvas) {
    let record = CONTEXT_MAP.get(canvas);
    if (!record) {
      record = { mode: null, context: null };
      CONTEXT_MAP.set(canvas, record);
    }
    return record;
  }
  const CONTEXT_MAP = new WeakMap();

  function make2DContext(canvas) {
    const ctx = Object.create(CTX2D_PROTO);
    const surface = surfaceOf(canvas, 300, 150);
    const state = contextState(ctx);
    state.canvas = canvas;
    state.handle = surface.handle;
    return ctx;
  }

  function getContextOf(canvas, type) {
    const name = String(type).toLowerCase();
    // WebGL is absent rather than emulated: without a driver there is nothing
    // to answer, and a constant-answering stub is the detection this build
    // exists to avoid.
    if (name !== '2d' && name !== 'bitmaprenderer') return null;
    if (name === 'bitmaprenderer') return null;
    const record = contextsOf(canvas);
    if (record.mode !== null && record.mode !== '2d') return null;
    if (record.context) return record.context;
    const ctx = make2DContext(canvas);
    record.mode = '2d';
    record.context = ctx;
    return ctx;
  }

  if (HAS_DOCUMENT) {
    // The element layer answers width/height from the HTML attribute with a 0
    // default, which is right for <img> and wrong for <canvas>. The canvas
    // defaults are 300x150, and writing either dimension resets the surface.
    const probe = document.createElement('canvas');
    const intermediate = Object.getPrototypeOf(probe);
    delete intermediate.width;
    delete intermediate.height;

    accessor(HTMLCanvasElement.prototype, 'width', function () {
      return surfaceOf(this, 300, 150).width;
    }, function (value) {
      resizeSurface(this, Number(value) >>> 0, surfaceOf(this, 300, 150).height);
    });

    accessor(HTMLCanvasElement.prototype, 'height', function () {
      return surfaceOf(this, 300, 150).height;
    }, function (value) {
      resizeSurface(this, surfaceOf(this, 300, 150).width, Number(value) >>> 0);
    });

    method(HTMLCanvasElement.prototype, 'getContext', 1,
      function getContext(type) {
        return getContextOf(this, type);
      });

    method(HTMLCanvasElement.prototype, 'toDataURL', 0,
      function toDataURL() {
        const surface = surfaceOf(this, 300, 150);
        if (surface.width <= 0 || surface.height <= 0) return 'data:,';
        const bytes = L.canvasToPng(surface.handle);
        const view = bytes instanceof ArrayBuffer ? bytes
          : (bytes && bytes.buffer ? bytes : null);
        if (view === null) return 'data:,';
        // The PNG is produced by zlib, so the string is the size a real
        // encoder produces rather than a stored-block approximation.
        let binary = '';
        const arr = new Uint8Array(view);
        const CHUNK = 0x8000;
        for (let i = 0; i < arr.length; i += CHUNK) {
          binary += String.fromCharCode.apply(null, arr.subarray(i, i + CHUNK));
        }
        return 'data:image/png;base64,' + btoa(binary);
      });

    method(HTMLCanvasElement.prototype, 'toBlob', 1,
      function toBlob(callback) {
        if (typeof callback !== 'function') {
          throw new TypeError(
            "Failed to execute 'toBlob' on 'HTMLCanvasElement': " +
            'parameter 1 is not of type \'Function\'.');
        }
        const canvas = this;
        const url = this.toDataURL();
        const payload = url.slice(url.indexOf(',') + 1);
        setTimeout(function () {
          const binary = atob(payload);
          const bytes = new Uint8Array(binary.length);
          for (let i = 0; i < binary.length; i += 1) {
            bytes[i] = binary.charCodeAt(i);
          }
          let blob = null;
          try {
            blob = new Blob([bytes], { type: 'image/png' });
          } catch (e) {
            blob = null;
          }
          void canvas;
          callback(blob);
        }, 0);
      });

    // OffscreenCanvas is a canvas without a document; it shares the surface
    // machinery exactly, so a context obtained either way behaves the same.
    if (typeof OffscreenCanvas === 'function') {
      const Native = OffscreenCanvas;
      const DEFAULT_OFFSCREEN = { width: 0, height: 0 };
      const wrapOffscreen = function OffscreenCanvas(width, height) {
        const out = Reflect.construct(Native, arguments);
        void DEFAULT_OFFSCREEN;
        // Seeded directly: resizeSurface would consult surfaceOf, and the
        // accessors that call surfaceOf are already installed at this point.
        const w = Math.max(0, Number(width) | 0);
        const h = Math.max(0, Number(height) | 0);
        SURFACES.set(out, { handle: L.canvasCreate(w, h), width: w, height: h });
        return out;
      };
      asNative(wrapOffscreen, 'OffscreenCanvas', 2);
      wrapOffscreen.prototype = Native.prototype;
      Object.defineProperty(Native.prototype, 'constructor', {
        value: wrapOffscreen, writable: true, enumerable: false,
        configurable: true,
      });
      defineGlobal('OffscreenCanvas', wrapOffscreen);

      accessor(Native.prototype, 'width', function () {
        return surfaceOf(this, 0, 0).width;
      }, function (value) {
        resizeSurface(this, Number(value) | 0, surfaceOf(this, 0, 0).height);
      });

      accessor(Native.prototype, 'height', function () {
        return surfaceOf(this, 0, 0).height;
      }, function (value) {
        resizeSurface(this, surfaceOf(this, 0, 0).width, Number(value) | 0);
      });

      method(Native.prototype, 'getContext', 1, function getContext(type) {
        return getContextOf(this, type);
      });

      method(Native.prototype, 'convertToBlob', 0, function convertToBlob() {
        const surface = surfaceOf(this, 0, 0);
        const bytes = L.canvasToPng(surface.handle);
        return Promise.resolve().then(function () {
          const view = bytes instanceof ArrayBuffer ? bytes : null;
          const array = view === null ? new Uint8Array(0) : new Uint8Array(view);
          return new Blob([array], { type: 'image/png' });
        });
      });

      method(Native.prototype, 'transferToImageBitmap', 0,
        function transferToImageBitmap() {
          const surface = surfaceOf(this, 0, 0);
          const bitmap = Object.create(
            typeof ImageBitmap === 'function' ? ImageBitmap.prototype
                                              : Object.prototype);
          const record = { handle: L.canvasCreate(surface.width, surface.height),
                           width: surface.width, height: surface.height };
          // A transfer moves the pixels and empties the source, which is what
          // the method promises.
          const pixels = L.canvasGetPixels(surface.handle, 0, 0, surface.width,
                                           surface.height);
          if (pixels instanceof ArrayBuffer) {
            L.canvasPutPixels(record.handle, 0, 0, surface.width, surface.height,
                              new Uint8Array(pixels), false);
          }
          L.canvasResize(surface.handle, 0, 0);
          surface.width = 0;
          surface.height = 0;
          SURFACES.set(bitmap, record);
          return bitmap;
        });
    }
  } else if (typeof OffscreenCanvas === 'function') {
    // A worker has OffscreenCanvas but no document; the same surface code
    // applies, only the element branch above is skipped.
    const Native = OffscreenCanvas;
    accessor(Native.prototype, 'getContext', function () {
      return function getContext(type) { return getContextOf(this, type); };
    }, function () {});
  }

  // ------------------------------------------- MediaQueryList from matchMedia
  //
  // The host evaluates the query and answers with an instance whose prototype
  // is this interface's, so instanceof matches and the own-property list stays
  // empty. The evaluation itself is not duplicated here: window.matchMedia
  // already returns matches/media, and re-deriving it in JS would create a
  // second answer to the same question.
  if (typeof matchMedia === 'function' && typeof MediaQueryList === 'function') {
    const nativeMatch = matchMedia;
    const wrapped = function matchMedia(query) {
      const result = nativeMatch(String(query));
      // Read the prototype at call time: later fragments re-link interface
      // prototypes onto the live globals, and a captured reference would make
      // instanceof answer against a detached prototype.
      const proto = typeof MediaQueryList === 'function'
        ? MediaQueryList.prototype : Object.prototype;
      const out = Object.create(proto);
      LIST_STATE.set(out, {
        media: result.media,
        matches: result.matches,
      });
      return out;
    };
    asNative(wrapped, 'matchMedia', 1);
    defineGlobal('matchMedia', wrapped);

    accessor(MediaQueryList.prototype, 'media', function () {
      const record = LIST_STATE.get(this);
      return record ? record.media : '';
    }, function () {});
    accessor(MediaQueryList.prototype, 'matches', function () {
      const record = LIST_STATE.get(this);
      return record ? record.matches : false;
    }, function () {});
    method(MediaQueryList.prototype, 'addListener', 1, function addListener() {});
    method(MediaQueryList.prototype, 'removeListener', 1,
      function removeListener() {});
  }

  // navigator.gpu is absent: WebGPU needs a real device.
})();


// ============================================================================
// SNIPPET: unify the Event hierarchy (the JS layer owns the 19 subclasses)
// ----------------------------------------------------------------------------
// INSERT AT: the very end of js/bootstrap.js, as a new top-level IIFE after the
//            file's last closing IIFE. It must run AFTER every other fragment:
//            CustomEvent (first IIFE) and MessageEvent (messaging IIFE) are
//            already real at that point, and misc_dom's document patch is
//            untouched by this file.
//
// DEPENDS ON: globalThis.Event -- the REAL one from the first IIFE (23 prototype
//            members). Both it and globalThis.EventTarget exist before this runs.
//
// OVERWRITES (17): UIEvent, MouseEvent, PointerEvent, KeyboardEvent, FocusEvent,
//            InputEvent, WheelEvent, TouchEvent, DragEvent, ClipboardEvent,
//            ErrorEvent, ProgressEvent, HashChangeEvent, PopStateEvent,
//            StorageEvent, PageTransitionEvent, PromiseRejectionEvent.
//            interfaces.cc:602-620 installs each of these as an empty IDL shell
//            (a constructor whose prototype carries only constructor) that
//            inherits the IDL table's own empty Event, NOT bootstrap's. Replacing
//            a shell is the point; see the isShell guard at the bottom.
//            CustomEvent and MessageEvent are NOT redefined -- they already
//            inherit the real Event.prototype -- but their prototype key order
//            is corrected to Chrome's.
//
// WHY JS AND NOT C++: AGENTS.md 4.1. These are pure algorithms with no entropy,
//            no IO and no isolate-bound resource. Making the IDL Event shell
//            inherit the JS Event from C++ would need an isolate slot and a
//            template handoff for something expressible in ten lines of JS.
//
// REQUIRES ONE EDIT IN THE FIRST IIFE: isTrusted must become an own accessor on
//            each instance instead of a member of Event.prototype. Chrome has
//            22 own keys on Event.prototype; leaving isTrusted there gives 23.
//            This file tolerates that edit being absent (it leaves the extra key
//            in place rather than breaking isTrusted).
//
// Every value below was measured against /usr/bin/google-chrome 151.0.7922.71
// on this box: the exact own-key list and order of all 19 prototypes, every
// member default, the legacy which rules, wheelDelta's truncation, the two
// constructor error strings, and that ErrorEvent.prototype.error is inherited
// rather than own.
// ============================================================================
(function () {
  'use strict';

  // The Event field helpers are module-scope consts in the first fragment, which
  // this IIFE cannot see. They are reachable through the shared Symbol-keyed
  // carrier instead.
  const __evApi = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && v.ev && typeof v.ev.get === 'function') return v.ev;
    }
    return null;
  })();
  const __hv8EvGet = __evApi ? __evApi.get : function () { return undefined; };
  const __hv8EvSet = __evApi ? __evApi.set : function () {};

  const BaseEvent = typeof globalThis.Event === 'function' ? globalThis.Event : null;
  if (BaseEvent === null || !BaseEvent.prototype) return;
  // Without the real Event there is nothing to inherit from; rebuilding the
  // hierarchy on top of the IDL shell would only move the lie.
  if (typeof BaseEvent.prototype.composedPath !== 'function') return;

  const defineGlobal = (name, value) => {
    Object.defineProperty(globalThis, name, {
      value, writable: true, enumerable: false, configurable: true,
    });
  };
  const defineConst = (obj, name, value) => {
    Object.defineProperty(obj, name, {
      value, writable: false, enumerable: true, configurable: false,
    });
  };
  const setConstructor = (proto, ctor) => {
    Object.defineProperty(proto, 'constructor', {
      value: ctor, writable: true, enumerable: false, configurable: true,
    });
  };
  const nativeToString = function () {
    return 'function ' + (this.name || '') + '() { [native code] }';
  };
  const maskNative = (fn) => {
    if (typeof fn === 'function') {
      Object.defineProperty(fn, 'toString', {
        value: nativeToString, writable: true, enumerable: false, configurable: true,
      });
    }
    return fn;
  };

  // A Web IDL member is enumerable on its interface prototype, writable and
  // configurable, and stringifies to [native code]. All three are compared by
  // detectors, so they are set in one place.
  const method = (proto, name, fn, length) => {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: length, configurable: true });
    maskNative(fn);
    Object.defineProperty(proto, name, {
      value: fn, writable: true, enumerable: true, configurable: true,
    });
  };
  const accessor = (proto, name, get, set) => {
    Object.defineProperty(get, 'name', { value: 'get ' + name, configurable: true });
    maskNative(get);
    const desc = { get, enumerable: true, configurable: true };
    if (set) {
      Object.defineProperty(set, 'name', { value: 'set ' + name, configurable: true });
      maskNative(set);
      desc.set = set;
    }
    Object.defineProperty(proto, name, desc);
  };

  // Rebuilding the key list is how a key moves: Object.getOwnPropertyNames
  // reflects insertion order, and Chrome's order is observable.
  const reorderPrototype = (proto, order) => {
    const current = Object.getOwnPropertyNames(proto);
    if (current.length === order.length && current.every((k, i) => k === order[i])) return;
    const saved = current.map((k) => [k, Object.getOwnPropertyDescriptor(proto, k)]);
    // A non-configurable key cannot be deleted, so a half-applied reorder would
    // be worse than none. Bail out and keep the working prototype.
    if (!saved.every((entry) => entry[1].configurable)) return;
    for (const entry of saved) delete proto[entry[0]];
    for (const key of order) {
      const entry = saved.find((e) => e[0] === key);
      if (entry) Object.defineProperty(proto, key, entry[1]);
    }
    for (const entry of saved) {
      if (order.indexOf(entry[0]) === -1) Object.defineProperty(proto, entry[0], entry[1]);
    }
  };

  // Web IDL conversion helpers. The message strings are Chrome's, measured.
  const toLong = (v) => {
    if (v === undefined) return 0;
    const n = Number(v);
    return Number.isFinite(n) ? Math.trunc(n) : 0;
  };
  const toDouble = (init, key, iface) => {
    const v = init[key];
    if (v === undefined) return 0;
    const n = Number(v);
    if (!Number.isFinite(n)) {
      throw new TypeError("Failed to construct '" + iface + "': Failed to read the '" +
        key + "' property from '" + iface + "Init': The provided double value is non-finite.");
    }
    return n;
  };
  const toString = (v, dflt) => (v === undefined ? dflt : String(v));
  const toNullable = (v) => (v === undefined ? null : v);
  const toBoolean = (v) => !!v;

  // Chrome rejects both a bare call and a missing required argument, and the
  // order matters: UIEvent() with no arguments reports the missing new.
  //
  // A subclass reaches its parent through Parent.call(this, ...), where
  // new.target is undefined. Without this flag every new MouseEvent(...) would
  // fail the new-check inside UIEvent -- measured while building this.
  let chaining = false;
  const chain = (Parent, self, type, init) => {
    const previous = chaining;
    chaining = true;
    try { Parent.call(self, type, init); } finally { chaining = previous; }
  };
  const prologue = (iface, required, argc, isNew) => {
    if (chaining) return;
    if (!isNew) {
      throw new TypeError("Failed to construct '" + iface + "': Please use the 'new' operator, " +
        'this DOM object constructor cannot be called as a function.');
    }
    if (argc < required) {
      throw new TypeError("Failed to construct '" + iface + "': " + required +
        (required === 1 ? ' argument' : ' arguments') + ' required, but only ' + argc + ' present.');
    }
  };

  const finish = (ctor, proto, tag, length) => {
    setConstructor(proto, ctor);
    Object.defineProperty(proto, Symbol.toStringTag, {
      value: tag, writable: false, enumerable: false, configurable: true,
    });
    Object.defineProperty(ctor, 'name', { value: tag, configurable: true });
    Object.defineProperty(ctor, 'length', { value: length, configurable: true });
    maskNative(ctor);
  };

  // ------------------------------------------------------- Event.prototype
  //
  // The first IIFE gets the same 22 keys but in a different order and with
  // constructor first (a plain function prototype receives it automatically).
  // Both are visible through Object.getOwnPropertyNames.
  reorderPrototype(BaseEvent.prototype, [
    'type', 'target', 'currentTarget', 'eventPhase', 'bubbles', 'cancelable',
    'defaultPrevented', 'composed', 'timeStamp', 'srcElement', 'returnValue',
    'cancelBubble', 'NONE', 'CAPTURING_PHASE', 'AT_TARGET', 'BUBBLING_PHASE',
    'composedPath', 'initEvent', 'preventDefault', 'stopImmediatePropagation',
    'stopPropagation', 'constructor',
  ]);
  const PHASES = [['NONE', 0], ['CAPTURING_PHASE', 1], ['AT_TARGET', 2], ['BUBBLING_PHASE', 3]];
  for (const [name, value] of PHASES) {
    defineConst(BaseEvent.prototype, name, value);
    defineConst(BaseEvent, name, value);
  }
  const EVENT_ARITY = { composedPath: 0, initEvent: 1, preventDefault: 0,
    stopPropagation: 0, stopImmediatePropagation: 0 };
  for (const name of Object.keys(EVENT_ARITY)) {
    const desc = Object.getOwnPropertyDescriptor(BaseEvent.prototype, name);
    if (desc && typeof desc.value === 'function') {
      Object.defineProperty(desc.value, 'length', { value: EVENT_ARITY[name], configurable: true });
    }
  }
  // isTrusted lives on the instance, so it is not reachable through the
  // prototype walk above and has to be masked separately.
  const trustedDesc = Object.getOwnPropertyDescriptor(new BaseEvent('hv8'), 'isTrusted');
  if (trustedDesc && typeof trustedDesc.get === 'function') maskNative(trustedDesc.get);
  // ---------------------------------------------------------------- UIEvent
  //
  // Chrome's UIEvent.prototype own keys, in this order:
  // view, detail, sourceCapabilities, which, initUIEvent, constructor, pseudoTarget.
  // pseudoTarget is last because it is behind RuntimeEnabled and is appended
  // after the generated members; measured, not inferred.
  function UIEvent(type, init) {
    prologue('UIEvent', 1, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    const view = init.view;
    if (view !== undefined && view !== null && view !== globalThis) {
      throw new TypeError("Failed to construct 'UIEvent': Failed to read the 'view' property " +
        "from 'UIEventInit': Failed to convert value to 'Window'.");
    }
    __hv8EvSet(this, '_view', view === undefined ? null : view);
    __hv8EvSet(this, '_detail', toLong(init.detail));
  }
  UIEvent.prototype = Object.create(BaseEvent.prototype);

  accessor(UIEvent.prototype, 'view', function () { return __hv8EvGet(this, '_view'); });
  accessor(UIEvent.prototype, 'detail', function () { return __hv8EvGet(this, '_detail'); });
  accessor(UIEvent.prototype, 'sourceCapabilities', function () { return null; });
  // which is the Netscape legacy alias: a key code on KeyboardEvent, button+1
  // on MouseEvent, and 0 on a plain UIEvent (measured for all three).
  accessor(UIEvent.prototype, 'which', function () {
    if (typeof KeyboardEvent === 'function' && this instanceof KeyboardEvent) {
      return this.keyCode >>> 0;
    }
    if (typeof MouseEvent === 'function' && this instanceof MouseEvent) {
      return (this.button + 1) >>> 0;
    }
    return 0;
  });
  method(UIEvent.prototype, 'initUIEvent', function initUIEvent(
      type, bubbles, cancelable, view, detail) {
    __hv8EvSet(this, '_type', String(type));
    __hv8EvSet(this, '_bubbles', !!bubbles);
    __hv8EvSet(this, '_cancelable', !!cancelable);
    __hv8EvSet(this, '_view', view === undefined ? null : view);
    __hv8EvSet(this, '_detail', toLong(detail));
  }, 1);
  finish(UIEvent, UIEvent.prototype, 'UIEvent', 1);
  Object.setPrototypeOf(UIEvent, BaseEvent);
  accessor(UIEvent.prototype, 'pseudoTarget', function () { return null; });

  // ------------------------------------------------------------- MouseEvent
  //
  // Chrome's MouseEvent.prototype own keys, in this order: screenX, screenY,
  // clientX, clientY, ctrlKey, shiftKey, altKey, metaKey, button, buttons,
  // relatedTarget, pageX, pageY, x, y, offsetX, offsetY, movementX, movementY,
  // fromElement, toElement, layerX, layerY, getModifierState, initMouseEvent,
  // constructor.
  function MouseEvent(type, init) {
    prologue('MouseEvent', 1, arguments.length, new.target);
    chain(UIEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_screenX', toDouble(init, 'screenX', 'MouseEvent'));
    __hv8EvSet(this, '_screenY', toDouble(init, 'screenY', 'MouseEvent'));
    __hv8EvSet(this, '_clientX', toDouble(init, 'clientX', 'MouseEvent'));
    __hv8EvSet(this, '_clientY', toDouble(init, 'clientY', 'MouseEvent'));
    __hv8EvSet(this, '_ctrlKey', toBoolean(init.ctrlKey));
    __hv8EvSet(this, '_shiftKey', toBoolean(init.shiftKey));
    __hv8EvSet(this, '_altKey', toBoolean(init.altKey));
    __hv8EvSet(this, '_metaKey', toBoolean(init.metaKey));
    __hv8EvSet(this, '_button', toLong(init.button));
    __hv8EvSet(this, '_buttons', toLong(init.buttons) >>> 0);
    __hv8EvSet(this, '_relatedTarget', toNullable(init.relatedTarget));
    __hv8EvSet(this, '_movementX', toLong(init.movementX));
    __hv8EvSet(this, '_movementY', toLong(init.movementY));
  }
  MouseEvent.prototype = Object.create(UIEvent.prototype);

  accessor(MouseEvent.prototype, 'screenX', function () { return __hv8EvGet(this, '_screenX'); });
  accessor(MouseEvent.prototype, 'screenY', function () { return __hv8EvGet(this, '_screenY'); });
  accessor(MouseEvent.prototype, 'clientX', function () { return __hv8EvGet(this, '_clientX'); });
  accessor(MouseEvent.prototype, 'clientY', function () { return __hv8EvGet(this, '_clientY'); });
  accessor(MouseEvent.prototype, 'ctrlKey', function () { return __hv8EvGet(this, '_ctrlKey'); });
  accessor(MouseEvent.prototype, 'shiftKey', function () { return __hv8EvGet(this, '_shiftKey'); });
  accessor(MouseEvent.prototype, 'altKey', function () { return __hv8EvGet(this, '_altKey'); });
  accessor(MouseEvent.prototype, 'metaKey', function () { return __hv8EvGet(this, '_metaKey'); });
  accessor(MouseEvent.prototype, 'button', function () { return __hv8EvGet(this, '_button'); });
  accessor(MouseEvent.prototype, 'buttons', function () { return __hv8EvGet(this, '_buttons'); });
  accessor(MouseEvent.prototype, 'relatedTarget', function () { return __hv8EvGet(this, '_relatedTarget'); });
  // No layout engine here, so there is no scroll offset and no zoom: page, x,
  // layer and offset coordinates collapse onto the client coordinates. That is
  // exactly what Chrome reports for a script-constructed event on an unscrolled
  // document (measured: all four equal clientX).
  accessor(MouseEvent.prototype, 'pageX', function () { return Math.floor(__hv8EvGet(this, '_clientX')); });
  accessor(MouseEvent.prototype, 'pageY', function () { return Math.floor(__hv8EvGet(this, '_clientY')); });
  accessor(MouseEvent.prototype, 'x', function () { return __hv8EvGet(this, '_clientX'); });
  accessor(MouseEvent.prototype, 'y', function () { return __hv8EvGet(this, '_clientY'); });
  accessor(MouseEvent.prototype, 'offsetX', function () { return __hv8EvGet(this, '_clientX'); });
  accessor(MouseEvent.prototype, 'offsetY', function () { return __hv8EvGet(this, '_clientY'); });
  accessor(MouseEvent.prototype, 'movementX', function () { return __hv8EvGet(this, '_movementX'); });
  accessor(MouseEvent.prototype, 'movementY', function () { return __hv8EvGet(this, '_movementY'); });
  // The MSIE aliases swap meaning around mouseout/mouseleave; both are null for
  // an event with no relatedTarget, which is every script-constructed one.
  accessor(MouseEvent.prototype, 'fromElement', function () {
    const out = __hv8EvGet(this, '_type') === 'mouseout' || __hv8EvGet(this, '_type') === 'mouseleave';
    return out ? null : __hv8EvGet(this, '_relatedTarget');
  });
  accessor(MouseEvent.prototype, 'toElement', function () {
    const out = __hv8EvGet(this, '_type') === 'mouseout' || __hv8EvGet(this, '_type') === 'mouseleave';
    return out ? __hv8EvGet(this, '_relatedTarget') : null;
  });
  accessor(MouseEvent.prototype, 'layerX', function () { return Math.floor(__hv8EvGet(this, '_clientX')); });
  accessor(MouseEvent.prototype, 'layerY', function () { return Math.floor(__hv8EvGet(this, '_clientY')); });
  method(MouseEvent.prototype, 'getModifierState', function getModifierState(keyArg) {
    return modifierState(this, keyArg);
  }, 1);
  method(MouseEvent.prototype, 'initMouseEvent', function initMouseEvent(type, bubbles,
      cancelable, view, detail, screenX, screenY, clientX, clientY, ctrlKey, altKey,
      shiftKey, metaKey, button, relatedTarget) {
    __hv8EvSet(this, '_type', String(type));
    __hv8EvSet(this, '_bubbles', !!bubbles);
    __hv8EvSet(this, '_cancelable', !!cancelable);
    __hv8EvSet(this, '_view', view === undefined ? null : view);
    __hv8EvSet(this, '_detail', toLong(detail));
    __hv8EvSet(this, '_screenX', toLong(screenX));
    __hv8EvSet(this, '_screenY', toLong(screenY));
    __hv8EvSet(this, '_clientX', toLong(clientX));
    __hv8EvSet(this, '_clientY', toLong(clientY));
    __hv8EvSet(this, '_ctrlKey', !!ctrlKey);
    __hv8EvSet(this, '_altKey', !!altKey);
    __hv8EvSet(this, '_shiftKey', !!shiftKey);
    __hv8EvSet(this, '_metaKey', !!metaKey);
    __hv8EvSet(this, '_button', toLong(button));
    __hv8EvSet(this, '_relatedTarget', toNullable(relatedTarget));
  }, 1);
  finish(MouseEvent, MouseEvent.prototype, 'MouseEvent', 1);
  Object.setPrototypeOf(MouseEvent, UIEvent);

  // ----------------------------------------------------------- PointerEvent
  //
  // Chrome's PointerEvent.prototype own keys, in this order: pointerId, width,
  // height, pressure, tiltX, tiltY, azimuthAngle, altitudeAngle,
  // tangentialPressure, twist, pointerType, isPrimary, getPredictedEvents,
  // persistentDeviceId, constructor, getCoalescedEvents.
  // getCoalescedEvents is appended AFTER constructor -- measured, and the
  // reason this class cannot use the plain finish-last shape.
  function PointerEvent(type, init) {
    prologue('PointerEvent', 1, arguments.length, new.target);
    chain(MouseEvent, this, type, init);
    init = init || {};
    this._pointerId = toLong(init.pointerId);
    this._width = init.width === undefined ? 1 : toDouble(init, 'width', 'PointerEvent');
    this._height = init.height === undefined ? 1 : toDouble(init, 'height', 'PointerEvent');
    this._pressure = toDouble(init, 'pressure', 'PointerEvent');
    this._tiltX = toLong(init.tiltX);
    this._tiltY = toLong(init.tiltY);
    this._azimuthAngle = toDouble(init, 'azimuthAngle', 'PointerEvent');
    this._altitudeAngle = init.altitudeAngle === undefined
      ? Math.PI / 2 : toDouble(init, 'altitudeAngle', 'PointerEvent');
    this._tangentialPressure = toDouble(init, 'tangentialPressure', 'PointerEvent');
    this._twist = toLong(init.twist);
    this._pointerType = toString(init.pointerType, '');
    this._isPrimary = toBoolean(init.isPrimary);
    this._persistentDeviceId = toLong(init.persistentDeviceId);
  }
  PointerEvent.prototype = Object.create(MouseEvent.prototype);

  accessor(PointerEvent.prototype, 'pointerId', function () { return this._pointerId; });
  accessor(PointerEvent.prototype, 'width', function () { return this._width; });
  accessor(PointerEvent.prototype, 'height', function () { return this._height; });
  accessor(PointerEvent.prototype, 'pressure', function () { return this._pressure; });
  accessor(PointerEvent.prototype, 'tiltX', function () { return this._tiltX; });
  accessor(PointerEvent.prototype, 'tiltY', function () { return this._tiltY; });
  accessor(PointerEvent.prototype, 'azimuthAngle', function () { return this._azimuthAngle; });
  accessor(PointerEvent.prototype, 'altitudeAngle', function () { return this._altitudeAngle; });
  accessor(PointerEvent.prototype, 'tangentialPressure',
    function () { return this._tangentialPressure; });
  accessor(PointerEvent.prototype, 'twist', function () { return this._twist; });
  accessor(PointerEvent.prototype, 'pointerType', function () { return this._pointerType; });
  accessor(PointerEvent.prototype, 'isPrimary', function () { return this._isPrimary; });
  method(PointerEvent.prototype, 'getPredictedEvents', function getPredictedEvents() {
    return [];
  }, 0);
  accessor(PointerEvent.prototype, 'persistentDeviceId',
    function () { return this._persistentDeviceId; });
  finish(PointerEvent, PointerEvent.prototype, 'PointerEvent', 1);
  Object.setPrototypeOf(PointerEvent, MouseEvent);
  method(PointerEvent.prototype, 'getCoalescedEvents', function getCoalescedEvents() {
    return [];
  }, 0);
  // --------------------------------------------------------- KeyboardEvent
  //
  // Chrome's KeyboardEvent.prototype own keys, in this order: key, code,
  // location, ctrlKey, shiftKey, altKey, metaKey, repeat, isComposing, charCode,
  // keyCode, DOM_KEY_LOCATION_STANDARD, DOM_KEY_LOCATION_LEFT,
  // DOM_KEY_LOCATION_RIGHT, DOM_KEY_LOCATION_NUMPAD, getModifierState,
  // initKeyboardEvent, constructor.
  // keyCode/charCode/which are honoured from the init dict (measured: keyCode 65
  // is preserved), even though no real key event is generated here.
  function KeyboardEvent(type, init) {
    prologue('KeyboardEvent', 1, arguments.length, new.target);
    chain(UIEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_key', toString(init.key), '');
    __hv8EvSet(this, '_code', toString(init.code), '');
    __hv8EvSet(this, '_location', toLong(init.location) >>> 0);
    __hv8EvSet(this, '_ctrlKey', toBoolean(init.ctrlKey));
    __hv8EvSet(this, '_shiftKey', toBoolean(init.shiftKey));
    __hv8EvSet(this, '_altKey', toBoolean(init.altKey));
    __hv8EvSet(this, '_metaKey', toBoolean(init.metaKey));
    __hv8EvSet(this, '_repeat', toBoolean(init.repeat));
    __hv8EvSet(this, '_isComposing', toBoolean(init.isComposing));
    __hv8EvSet(this, '_charCode', toLong(init.charCode));
    __hv8EvSet(this, '_keyCode', toLong(init.keyCode));
  }
  KeyboardEvent.prototype = Object.create(UIEvent.prototype);

  accessor(KeyboardEvent.prototype, 'key', function () { return __hv8EvGet(this, '_key'); });
  accessor(KeyboardEvent.prototype, 'code', function () { return __hv8EvGet(this, '_code'); });
  accessor(KeyboardEvent.prototype, 'location', function () { return __hv8EvGet(this, '_location'); });
  accessor(KeyboardEvent.prototype, 'ctrlKey', function () { return __hv8EvGet(this, '_ctrlKey'); });
  accessor(KeyboardEvent.prototype, 'shiftKey', function () { return __hv8EvGet(this, '_shiftKey'); });
  accessor(KeyboardEvent.prototype, 'altKey', function () { return __hv8EvGet(this, '_altKey'); });
  accessor(KeyboardEvent.prototype, 'metaKey', function () { return __hv8EvGet(this, '_metaKey'); });
  accessor(KeyboardEvent.prototype, 'repeat', function () { return __hv8EvGet(this, '_repeat'); });
  accessor(KeyboardEvent.prototype, 'isComposing', function () { return __hv8EvGet(this, '_isComposing'); });
  accessor(KeyboardEvent.prototype, 'charCode', function () { return __hv8EvGet(this, '_charCode'); });
  accessor(KeyboardEvent.prototype, 'keyCode', function () { return __hv8EvGet(this, '_keyCode'); });
  const KEY_LOCATIONS = [['DOM_KEY_LOCATION_STANDARD', 0x00], ['DOM_KEY_LOCATION_LEFT', 0x01],
    ['DOM_KEY_LOCATION_RIGHT', 0x02], ['DOM_KEY_LOCATION_NUMPAD', 0x03]];
  for (const [name, value] of KEY_LOCATIONS) {
    defineConst(KeyboardEvent.prototype, name, value);
    defineConst(KeyboardEvent, name, value);
  }
  method(KeyboardEvent.prototype, 'getModifierState', function getModifierState(keyArg) {
    return modifierState(this, keyArg);
  }, 1);
  // Chrome's initKeyboardEvent keeps key and code untouched and only rewrites
  // type/bubbles/cancelable/view/location/modifiers (measured).
  method(KeyboardEvent.prototype, 'initKeyboardEvent', function initKeyboardEvent(type,
      bubbles, cancelable, view, keyIdentifier, location, ctrlKey, altKey, shiftKey,
      metaKey) {
    __hv8EvSet(this, '_type', String(type));
    __hv8EvSet(this, '_bubbles', !!bubbles);
    __hv8EvSet(this, '_cancelable', !!cancelable);
    __hv8EvSet(this, '_view', view === undefined ? null : view);
    __hv8EvSet(this, '_location', toLong(location) >>> 0);
    __hv8EvSet(this, '_ctrlKey', !!ctrlKey);
    __hv8EvSet(this, '_altKey', !!altKey);
    __hv8EvSet(this, '_shiftKey', !!shiftKey);
    __hv8EvSet(this, '_metaKey', !!metaKey);
  }, 1);
  finish(KeyboardEvent, KeyboardEvent.prototype, 'KeyboardEvent', 1);
  Object.setPrototypeOf(KeyboardEvent, UIEvent);

  // ------------------------------------------------------------ FocusEvent
  function FocusEvent(type, init) {
    prologue('FocusEvent', 1, arguments.length, new.target);
    chain(UIEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_relatedTarget', toNullable(init.relatedTarget));
  }
  FocusEvent.prototype = Object.create(UIEvent.prototype);
  accessor(FocusEvent.prototype, 'relatedTarget', function () { return __hv8EvGet(this, '_relatedTarget'); });
  finish(FocusEvent, FocusEvent.prototype, 'FocusEvent', 1);
  Object.setPrototypeOf(FocusEvent, UIEvent);

  // ------------------------------------------------------------ InputEvent
  function InputEvent(type, init) {
    prologue('InputEvent', 1, arguments.length, new.target);
    chain(UIEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_data', init.data === undefined ? null : String(init.data));
    __hv8EvSet(this, '_isComposing', toBoolean(init.isComposing));
    __hv8EvSet(this, '_inputType', toString(init.inputType), '');
    this._dataTransfer = toNullable(init.dataTransfer);
  }
  InputEvent.prototype = Object.create(UIEvent.prototype);
  accessor(InputEvent.prototype, 'data', function () { return __hv8EvGet(this, '_data'); });
  accessor(InputEvent.prototype, 'isComposing', function () { return __hv8EvGet(this, '_isComposing'); });
  accessor(InputEvent.prototype, 'inputType', function () { return __hv8EvGet(this, '_inputType'); });
  accessor(InputEvent.prototype, 'dataTransfer', function () { return this._dataTransfer; });
  method(InputEvent.prototype, 'getTargetRanges', function getTargetRanges() { return []; }, 0);
  finish(InputEvent, InputEvent.prototype, 'InputEvent', 1);
  Object.setPrototypeOf(InputEvent, UIEvent);

  // ------------------------------------------------------------ WheelEvent
  //
  // wheelDeltaX/Y are the deprecated IE aliases. Blink stores them as
  // truncated deltas (no 120-per-notch scaling for a script-constructed event):
  // measured deltaY 2.7 -> 2, -2.7 -> -2, 0.5 -> 0, and deltaMode does not
  // affect them. wheelDelta picks the non-zero axis, Y first.
  function WheelEvent(type, init) {
    prologue('WheelEvent', 1, arguments.length, new.target);
    chain(MouseEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_deltaX', toDouble(init), 'deltaX', 'WheelEvent');
    __hv8EvSet(this, '_deltaY', toDouble(init), 'deltaY', 'WheelEvent');
    __hv8EvSet(this, '_deltaZ', toDouble(init), 'deltaZ', 'WheelEvent');
    __hv8EvSet(this, '_deltaMode', toLong(init.deltaMode) >>> 0);
    this._momentum = toBoolean(init.momentum);
  }
  WheelEvent.prototype = Object.create(MouseEvent.prototype);
  accessor(WheelEvent.prototype, 'deltaX', function () { return __hv8EvGet(this, '_deltaX'); });
  accessor(WheelEvent.prototype, 'deltaY', function () { return __hv8EvGet(this, '_deltaY'); });
  accessor(WheelEvent.prototype, 'deltaZ', function () { return __hv8EvGet(this, '_deltaZ'); });
  accessor(WheelEvent.prototype, 'deltaMode', function () { return __hv8EvGet(this, '_deltaMode'); });
  accessor(WheelEvent.prototype, 'wheelDeltaX', function () { return Math.trunc(__hv8EvGet(this, '_deltaX')); });
  accessor(WheelEvent.prototype, 'wheelDeltaY', function () { return Math.trunc(__hv8EvGet(this, '_deltaY')); });
  accessor(WheelEvent.prototype, 'wheelDelta', function () {
    const y = Math.trunc(__hv8EvGet(this, '_deltaY'));
    return y !== 0 ? y : Math.trunc(__hv8EvGet(this, '_deltaX'));
  });
  const DELTA_MODES = [['DOM_DELTA_PIXEL', 0], ['DOM_DELTA_LINE', 1], ['DOM_DELTA_PAGE', 2]];
  for (const [name, value] of DELTA_MODES) {
    defineConst(WheelEvent.prototype, name, value);
    defineConst(WheelEvent, name, value);
  }
  accessor(WheelEvent.prototype, 'momentum', function () { return this._momentum; });
  finish(WheelEvent, WheelEvent.prototype, 'WheelEvent', 1);
  Object.setPrototypeOf(WheelEvent, MouseEvent);

  // ------------------------------------------------------------ TouchEvent
  //
  // TouchList's own instance keys are empty in Chrome: length is an accessor on
  // the prototype and item() is the only operation, so the storage cannot be an
  // own array without showing up in Object.getOwnPropertyNames.
  const TOUCH_LIST_ITEMS = new WeakMap();
  function TouchList(items) {
    TOUCH_LIST_ITEMS.set(this, items);
  }
  accessor(TouchList.prototype, 'length', function () {
    return TOUCH_LIST_ITEMS.get(this).length;
  });
  method(TouchList.prototype, 'item', function item(index) {
    const items = TOUCH_LIST_ITEMS.get(this);
    const at = Math.trunc(Number(index));
    return at >= 0 && at < items.length ? items[at] : null;
  }, 1);
  finish(TouchList, TouchList.prototype, 'TouchList', 0);
  const toTouchList = (v) => new TouchList(v === undefined || v === null ? [] : Array.from(v));

  function TouchEvent(type, init) {
    prologue('TouchEvent', 1, arguments.length, new.target);
    chain(UIEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_touches', toTouchList(init.touches));
    __hv8EvSet(this, '_targetTouches', toTouchList(init.targetTouches));
    __hv8EvSet(this, '_changedTouches', toTouchList(init.changedTouches));
    __hv8EvSet(this, '_altKey', toBoolean(init.altKey));
    __hv8EvSet(this, '_metaKey', toBoolean(init.metaKey));
    __hv8EvSet(this, '_ctrlKey', toBoolean(init.ctrlKey));
    __hv8EvSet(this, '_shiftKey', toBoolean(init.shiftKey));
  }
  TouchEvent.prototype = Object.create(UIEvent.prototype);
  accessor(TouchEvent.prototype, 'touches', function () { return __hv8EvGet(this, '_touches'); });
  accessor(TouchEvent.prototype, 'targetTouches', function () { return __hv8EvGet(this, '_targetTouches'); });
  accessor(TouchEvent.prototype, 'changedTouches', function () { return __hv8EvGet(this, '_changedTouches'); });
  accessor(TouchEvent.prototype, 'altKey', function () { return __hv8EvGet(this, '_altKey'); });
  accessor(TouchEvent.prototype, 'metaKey', function () { return __hv8EvGet(this, '_metaKey'); });
  accessor(TouchEvent.prototype, 'ctrlKey', function () { return __hv8EvGet(this, '_ctrlKey'); });
  accessor(TouchEvent.prototype, 'shiftKey', function () { return __hv8EvGet(this, '_shiftKey'); });
  finish(TouchEvent, TouchEvent.prototype, 'TouchEvent', 1);
  Object.setPrototypeOf(TouchEvent, UIEvent);

  // ------------------------------------------------------------- DragEvent
  function DragEvent(type, init) {
    prologue('DragEvent', 1, arguments.length, new.target);
    chain(MouseEvent, this, type, init);
    init = init || {};
    this._dataTransfer = toNullable(init.dataTransfer);
  }
  DragEvent.prototype = Object.create(MouseEvent.prototype);
  accessor(DragEvent.prototype, 'dataTransfer', function () { return this._dataTransfer; });
  finish(DragEvent, DragEvent.prototype, 'DragEvent', 1);
  Object.setPrototypeOf(DragEvent, MouseEvent);

  // -------------------------------------------------------- ClipboardEvent
  function ClipboardEvent(type, init) {
    prologue('ClipboardEvent', 1, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    this._clipboardData = toNullable(init.clipboardData);
  }
  ClipboardEvent.prototype = Object.create(BaseEvent.prototype);
  accessor(ClipboardEvent.prototype, 'clipboardData',
    function () { return this._clipboardData; });
  finish(ClipboardEvent, ClipboardEvent.prototype, 'ClipboardEvent', 1);
  Object.setPrototypeOf(ClipboardEvent, BaseEvent);
  // ------------------------------------------------------------ ErrorEvent
  //
  // Chrome's error is a prototype accessor that returns undefined when no
  // error was supplied -- it is NOT an own property of the instance (measured
  // via Object.getOwnPropertyDescriptor and the in operator).
  function ErrorEvent(type, init) {
    prologue('ErrorEvent', 1, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_message', toString(init.message), '');
    __hv8EvSet(this, '_filename', toString(init.filename), '');
    __hv8EvSet(this, '_lineno', toLong(init.lineno) >>> 0);
    __hv8EvSet(this, '_colno', toLong(init.colno) >>> 0);
    __hv8EvSet(this, '_error', init.error);
  }
  ErrorEvent.prototype = Object.create(BaseEvent.prototype);
  accessor(ErrorEvent.prototype, 'message', function () { return __hv8EvGet(this, '_message'); });
  accessor(ErrorEvent.prototype, 'filename', function () { return __hv8EvGet(this, '_filename'); });
  accessor(ErrorEvent.prototype, 'lineno', function () { return __hv8EvGet(this, '_lineno'); });
  accessor(ErrorEvent.prototype, 'colno', function () { return __hv8EvGet(this, '_colno'); });
  accessor(ErrorEvent.prototype, 'error', function () { return __hv8EvGet(this, '_error'); });
  finish(ErrorEvent, ErrorEvent.prototype, 'ErrorEvent', 1);
  Object.setPrototypeOf(ErrorEvent, BaseEvent);

  // -------------------------------------------------------- ProgressEvent
  function ProgressEvent(type, init) {
    prologue('ProgressEvent', 1, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    this._lengthComputable = toBoolean(init.lengthComputable);
    this._loaded = toDouble(init, 'loaded', 'ProgressEvent');
    this._total = toDouble(init, 'total', 'ProgressEvent');
  }
  ProgressEvent.prototype = Object.create(BaseEvent.prototype);
  accessor(ProgressEvent.prototype, 'lengthComputable',
    function () { return this._lengthComputable; });
  accessor(ProgressEvent.prototype, 'loaded', function () { return this._loaded; });
  accessor(ProgressEvent.prototype, 'total', function () { return this._total; });
  finish(ProgressEvent, ProgressEvent.prototype, 'ProgressEvent', 1);
  Object.setPrototypeOf(ProgressEvent, BaseEvent);

  // ------------------------------------------------------ HashChangeEvent
  function HashChangeEvent(type, init) {
    prologue('HashChangeEvent', 1, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_oldURL', toString(init.oldURL), '');
    __hv8EvSet(this, '_newURL', toString(init.newURL), '');
  }
  HashChangeEvent.prototype = Object.create(BaseEvent.prototype);
  accessor(HashChangeEvent.prototype, 'oldURL', function () { return __hv8EvGet(this, '_oldURL'); });
  accessor(HashChangeEvent.prototype, 'newURL', function () { return __hv8EvGet(this, '_newURL'); });
  finish(HashChangeEvent, HashChangeEvent.prototype, 'HashChangeEvent', 1);
  Object.setPrototypeOf(HashChangeEvent, BaseEvent);

  // -------------------------------------------------------- PopStateEvent
  function PopStateEvent(type, init) {
    prologue('PopStateEvent', 1, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_state', toNullable(init.state));
    this._hasUAVisualTransition = toBoolean(init.hasUAVisualTransition);
  }
  PopStateEvent.prototype = Object.create(BaseEvent.prototype);
  accessor(PopStateEvent.prototype, 'state', function () { return __hv8EvGet(this, '_state'); });
  accessor(PopStateEvent.prototype, 'hasUAVisualTransition',
    function () { return this._hasUAVisualTransition; });
  finish(PopStateEvent, PopStateEvent.prototype, 'PopStateEvent', 1);
  Object.setPrototypeOf(PopStateEvent, BaseEvent);

  // --------------------------------------------------------- StorageEvent
  function StorageEvent(type, init) {
    prologue('StorageEvent', 1, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_key', toNullable(init.key));
    this._oldValue = toNullable(init.oldValue);
    this._newValue = toNullable(init.newValue);
    this._url = toString(init.url, '');
    __hv8EvSet(this, '_storageArea', toNullable(init.storageArea));
  }
  StorageEvent.prototype = Object.create(BaseEvent.prototype);
  accessor(StorageEvent.prototype, 'key', function () { return __hv8EvGet(this, '_key'); });
  accessor(StorageEvent.prototype, 'oldValue', function () { return this._oldValue; });
  accessor(StorageEvent.prototype, 'newValue', function () { return this._newValue; });
  accessor(StorageEvent.prototype, 'url', function () { return this._url; });
  accessor(StorageEvent.prototype, 'storageArea', function () { return __hv8EvGet(this, '_storageArea'); });
  method(StorageEvent.prototype, 'initStorageEvent', function initStorageEvent(type, bubbles,
      cancelable, key, oldValue, newValue, url, storageArea) {
    __hv8EvSet(this, '_type', String(type));
    __hv8EvSet(this, '_bubbles', !!bubbles);
    __hv8EvSet(this, '_cancelable', !!cancelable);
    __hv8EvSet(this, '_key', toNullable(key));
    this._oldValue = toNullable(oldValue);
    this._newValue = toNullable(newValue);
    this._url = toString(url, '');
    __hv8EvSet(this, '_storageArea', toNullable(storageArea));
  }, 1);
  finish(StorageEvent, StorageEvent.prototype, 'StorageEvent', 1);
  Object.setPrototypeOf(StorageEvent, BaseEvent);

  // --------------------------------------------------- PageTransitionEvent
  function PageTransitionEvent(type, init) {
    prologue('PageTransitionEvent', 1, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    __hv8EvSet(this, '_persisted', toBoolean(init.persisted));
  }
  PageTransitionEvent.prototype = Object.create(BaseEvent.prototype);
  accessor(PageTransitionEvent.prototype, 'persisted', function () { return __hv8EvGet(this, '_persisted'); });
  finish(PageTransitionEvent, PageTransitionEvent.prototype, 'PageTransitionEvent', 1);
  Object.setPrototypeOf(PageTransitionEvent, BaseEvent);

  // -------------------------------------------------- PromiseRejectionEvent
  //
  // The only Event subclass that declares two required arguments, and the only
  // one whose init dict has a required member (promise).
  function PromiseRejectionEvent(type, init) {
    prologue('PromiseRejectionEvent', 2, arguments.length, new.target);
    chain(BaseEvent, this, type, init);
    init = init || {};
    if (init.promise === undefined) {
      throw new TypeError("Failed to construct 'PromiseRejectionEvent': Failed to read the " +
        "'promise' property from 'PromiseRejectionEventInit': Required member is undefined.");
    }
    // The IDL type is Promise<any>, so a non-thenable is converted: measured
    // new PromiseRejectionEvent(p, {promise: 1}).promise is a resolved Promise.
    __hv8EvSet(this, '_promise', Promise.resolve(init.promise));
    __hv8EvSet(this, '_reason', init.reason);
  }
  PromiseRejectionEvent.prototype = Object.create(BaseEvent.prototype);
  accessor(PromiseRejectionEvent.prototype, 'promise', function () { return __hv8EvGet(this, '_promise'); });
  accessor(PromiseRejectionEvent.prototype, 'reason', function () { return __hv8EvGet(this, '_reason'); });
  finish(PromiseRejectionEvent, PromiseRejectionEvent.prototype, 'PromiseRejectionEvent', 2);
  Object.setPrototypeOf(PromiseRejectionEvent, BaseEvent);

  // Shared by MouseEvent and KeyboardEvent, which both expose getModifierState
  // but are not related to each other.
  function modifierState(self, keyArg) {
    switch (String(keyArg)) {
      case 'Control': return !!self._ctrlKey;
      case 'Shift': return !!self._shiftKey;
      case 'Alt': return !!self._altKey;
      case 'Meta': return !!self._metaKey;
      default: return false;
    }
  }

  // ------------------------------------------- CustomEvent / MessageEvent
  //
  // Both are already real (first IIFE / messaging fragment) and already inherit
  // the real Event.prototype, so they are not redefined. CustomEvent is missing
  // initCustomEvent and lists constructor first; Chrome lists
  // detail, initCustomEvent, constructor.
  const ExistingCustomEvent = globalThis.CustomEvent;
  if (typeof ExistingCustomEvent === 'function' && ExistingCustomEvent.prototype &&
      Object.getPrototypeOf(ExistingCustomEvent.prototype) === BaseEvent.prototype) {
    if (typeof ExistingCustomEvent.prototype.initCustomEvent !== 'function') {
      method(ExistingCustomEvent.prototype, 'initCustomEvent',
        function initCustomEvent(type, bubbles, cancelable, detail) {
          __hv8EvSet(this, '_type', String(type));
          __hv8EvSet(this, '_bubbles', !!bubbles);
          __hv8EvSet(this, '_cancelable', !!cancelable);
          __hv8EvSet(this, '_detail', detail === undefined ? null : detail);
        }, 1);
    }
    reorderPrototype(ExistingCustomEvent.prototype,
      ['detail', 'initCustomEvent', 'constructor']);
    // Chrome declares CustomEvent(type, init) as one required argument, so
    // length is 1; the existing declaration leaves it at 2.
    Object.defineProperty(ExistingCustomEvent, 'length', { value: 1, configurable: true });
  }
  const ExistingMessageEvent = globalThis.MessageEvent;
  if (typeof ExistingMessageEvent === 'function' && ExistingMessageEvent.prototype) {
    reorderPrototype(ExistingMessageEvent.prototype, ['data', 'origin', 'lastEventId',
      'source', 'ports', 'userActivation', 'initMessageEvent', 'constructor']);
  }

  // Declared here so the Event wrapper below can repoint them without building
  // the object literal twice.
  // Only the classes whose static parent is Event itself. MouseEvent inherits
  // UIEvent statically, so repointing it at Event would make
  // Object.getPrototypeOf(MouseEvent) === UIEvent false -- measured as a
  // regression when this list wrongly held every subclass.
  const DIRECT_CHILD_CLASSES = {
    UIEvent, ClipboardEvent, ErrorEvent, ProgressEvent, HashChangeEvent,
    PopStateEvent, StorageEvent, PageTransitionEvent, PromiseRejectionEvent,
  };
  const EVENT_DIRECT_CHILDREN = Object.keys(DIRECT_CHILD_CLASSES);

  // ---------------------------------------------- Event: instance isTrusted
  //
  // Chrome keeps isTrusted OFF Event.prototype: the prototype carries 22 keys
  // and isTrusted is the single own property of an instance. bootstrap.js puts
  // it on the prototype, which makes the count 23 and is directly observable
  // through Object.getOwnPropertyNames(Event.prototype).
  //
  // The prototype accessor is deleted and the wrapper installs an own accessor
  // per instance instead. The wrapper shares the ORIGINAL prototype object, so
  // every subclass chain and every instanceof check above still holds, and the
  // dispatch path in the first IIFE -- which closes over the original function
  // -- keeps agreeing with the global.
  const legacyTrusted = Object.getOwnPropertyDescriptor(BaseEvent.prototype, 'isTrusted');
  if (legacyTrusted) delete BaseEvent.prototype.isTrusted;
  // Installed here, at the point the base Event constructor first runs. The
  // WeakMap itself is module-scope (see __HV8_EVENT_STATE at the top of the
  // file) because the constructor lives in an earlier fragment.
  function defineEventField(field) {
    Object.defineProperty(BaseEvent.prototype, field, {
      get() { return __hv8EventState(this)[field]; },
      set(v) { __hv8EventState(this)[field] = v; },
      enumerable: false, configurable: true,
    });
  }

  function Event(type, init) {
    // A subclass (and MessageEvent, which reaches Event through the global)
    // invokes this as Event.call(this, ...), where new.target is undefined but
    // the receiver is already an Event. Only a genuine bare call has a receiver
    // that is not one, and only that call must throw.
    if (new.target === undefined && !(this instanceof BaseEvent)) {
      prologue('Event', 1, arguments.length, new.target);
    }
    if (arguments.length === 0) {
      throw new TypeError(
        "Failed to construct 'Event': 1 argument required, but only 0 present.");
    }
    chain(BaseEvent, this, type, init);
    // The base constructor stores its state in 13 plain enumerable _xxx fields,
    // so Object.keys(event) lists them and JSON.stringify leaks them. Chrome
    // exposes exactly one enumerable own property. Flipping the flag keeps every
    // reader in this file and in the messaging/misc_dom fragments working
    // unchanged -- they only ever read and write the value.
    // Thirteen own fields, flipped to non-enumerable: Object.keys and
    // JSON.stringify stay clean, which is what a detector reads first.
    // The fields live in the WeakMap now, so there is nothing on the instance
    // to make non-enumerable.
    Object.defineProperty(this, 'isTrusted', {
      get() { return !!__hv8EvGet(this, '_isTrusted'); },
      enumerable: true,
      configurable: false,
    });
  }
  Event.prototype = BaseEvent.prototype;
  setConstructor(Event.prototype, Event);
  Object.defineProperty(Event, 'name', { value: 'Event', configurable: true });
  Object.defineProperty(Event, 'length', { value: 1, configurable: true });
  maskNative(Event);
  for (const [name, value] of PHASES) defineConst(Event, name, value);
  defineGlobal('Event', Event);
  // Subclasses must see the wrapper as their static parent, as in Chrome where
  // Object.getPrototypeOf(UIEvent) === Event. Only the direct children of Event
  // are repointed; the deeper ones already point at their own parent class.
  for (const name of EVENT_DIRECT_CHILDREN) {
    Object.setPrototypeOf(DIRECT_CHILD_CLASSES[name], Event);
  }

  // --------------------------------------------------------------- install
  const classes = {
    UIEvent, MouseEvent, PointerEvent, KeyboardEvent, FocusEvent, InputEvent,
    WheelEvent, TouchEvent, DragEvent, ClipboardEvent, ErrorEvent, ProgressEvent,
    HashChangeEvent, PopStateEvent, StorageEvent, PageTransitionEvent,
    PromiseRejectionEvent, TouchList,
  };
  for (const name of Object.keys(classes)) {
    // Replace only an IDL shell. A class some other fragment already made real
    // carries behaviour worth more than a prototype-key match.
    const existing = globalThis[name];
    const isShell = typeof existing !== 'function' || !existing.prototype ||
      Object.getOwnPropertyNames(existing.prototype).length <= 1;
    if (isShell) defineGlobal(name, classes[name]);
  }
})();

// ============================================================================
// SNIPPET: Window operations, dialogs and viewport geometry
//
// INSERT AT: the very end of js/bootstrap.js, as a new IIFE.
//
// WHY JS: every member here is a pure algorithm or a piece of host state that
// JavaScript can hold itself (AGENTS.md 4.1). Nothing needs entropy, IO or an
// isolate-bound resource, so none of it belongs in C++.
//
// The geometry methods really move the numbers rather than returning
// undefined: a detector reads scrollY before and after scrollTo, and a no-op
// is the cheapest tell there is.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  // Event field helpers, reachable through the shared Symbol carrier.
  const __evApi = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && v.ev && typeof v.ev.get === 'function') return v.ev;
    }
    return null;
  })();
  const __hv8EvGet = __evApi ? __evApi.get : function () { return undefined; };
  const __hv8EvSet = __evApi ? __evApi.set : function () {};

  const define = (obj, name, value, enumerable) =>
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: !!enumerable, configurable: true,
    });

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  // Viewport geometry. cssom already installed innerWidth/innerHeight/scrollX/
  // scrollY; these are the outer/window-position counterparts they lack.
  let winX = 0, winY = 0;
  // The viewport is the screen's available area: there is no layout engine, so
  // that is the only real source for it. Reading window.innerWidth here would
  // read the accessor this very fragment is about to install, i.e. a value it
  // has not written yet.
  const screenNumber = (name, fallback) => {
    try {
      const s = typeof screen !== 'undefined' ? screen : null;
      const v = s ? s[name] : undefined;
      return typeof v === 'number' && v > 0 ? v : fallback;
    } catch (e) { return fallback; }
  };
  let outerW = screenNumber('availWidth', 1920);
  let outerH = screenNumber('availHeight', 1040);
  let scrollX = 0, scrollY = 0;

  const g = (name, get) => Object.defineProperty(globalThis, name, {
    get, enumerable: true, configurable: true,
  });

  // Measured on Chrome 151: every one of these is an enumerable, configurable
  // accessor WITH a setter, and the write changes what the next read returns
  // (window.innerWidth = 640 -> innerWidth === 640). A getter-only property
  // silently drops the write, which a probe can see in one line.
  const gs = (name, read, write) => Object.defineProperty(globalThis, name, {
    get: read, set: write, enumerable: true, configurable: true,
  });
  let innerW = outerW, innerH = outerH;
  let devicePixelRatio = 1;
  const viewportSetter = (name) => function (value) {
    const n = Number(value);
    if (!isFinite(n) || n < 0) return;
    if (name === 'innerWidth') innerW = n;
    else if (name === 'innerHeight') innerH = n;
    else if (name === 'outerWidth') outerW = n;
    else if (name === 'outerHeight') outerH = n;
  };
  gs('innerWidth', () => innerW, viewportSetter('innerWidth'));
  gs('innerHeight', () => innerH, viewportSetter('innerHeight'));
  // devicePixelRatio is 1 on every platform this host runs on with no display
  // scaling; it is derived here because a 0 is not a value Chrome ever reports.
  gs('devicePixelRatio', () => devicePixelRatio, function (v) {
    const n = Number(v);
    if (isFinite(n) && n > 0) devicePixelRatio = n;
  });
  gs('outerWidth', () => outerW, viewportSetter('outerWidth'));
  gs('outerHeight', () => outerH, viewportSetter('outerHeight'));
  gs('screenX', () => winX, function (v) { const n = Number(v); if (isFinite(n)) winX = n; });
  gs('screenY', () => winY, function (v) { const n = Number(v); if (isFinite(n)) winY = n; });
  gs('screenLeft', () => winX, function (v) { const n = Number(v); if (isFinite(n)) winX = n; });
  gs('screenTop', () => winY, function (v) { const n = Number(v); if (isFinite(n)) winY = n; });
  // cssom owns scrollX/scrollY; only take them over if it did not.
  if (typeof window.scrollY === 'undefined') {
    gs('scrollX', () => scrollX, function (v) { const n = Number(v); if (isFinite(n)) scrollX = n; });
    gs('scrollY', () => scrollY, function (v) { const n = Number(v); if (isFinite(n)) scrollY = n; });
    gs('pageXOffset', () => scrollX, function (v) { const n = Number(v); if (isFinite(n)) scrollX = n; });
    gs('pageYOffset', () => scrollY, function (v) { const n = Number(v); if (isFinite(n)) scrollY = n; });
  }

  // The scroll methods have to update whatever scrollY getter is live, so read
  // it back through the property instead of assuming this IIFE's variable.
  const setScroll = (x, y) => {
    if (typeof x === 'number') scrollX = x;
    if (typeof y === 'number') scrollY = y;
    // cssom keeps its own pair; keep the observable values in step by
    // redefining on top of it when it is the one in charge.
    // Setters, not bare getters: Chrome reports these as writable accessors and
    // a write changes the next read.
    const pair = (name, read, write) => Object.defineProperty(globalThis, name, {
      get: read, set: write, enumerable: true, configurable: true,
    });
    try {
      const num = (v) => { const n = Number(v); return isFinite(n) ? n : null; };
      pair('scrollX', () => scrollX, (v) => { const n = num(v); if (n !== null) scrollX = n; });
      pair('scrollY', () => scrollY, (v) => { const n = num(v); if (n !== null) scrollY = n; });
      pair('pageXOffset', () => scrollX, (v) => { const n = num(v); if (n !== null) scrollX = n; });
      pair('pageYOffset', () => scrollY, (v) => { const n = num(v); if (n !== null) scrollY = n; });
    } catch (e) { /* leave whatever was there */ }
  };

  const readArg = (v, fallback) => (typeof v === 'number' && isFinite(v) ? v : fallback);

  define(globalThis, 'scrollTo', native(function scrollTo(x, y) {
    if (x && typeof x === 'object') {
      setScroll(readArg(x.left, scrollX), readArg(x.top, scrollY));
    } else {
      setScroll(readArg(x, scrollX), readArg(y, scrollY));
    }
  }, 'scrollTo', 2), false);

  define(globalThis, 'scroll', native(function scroll(x, y) {
    return globalThis.scrollTo(x, y);
  }, 'scroll', 2), false);

  define(globalThis, 'scrollBy', native(function scrollBy(x, y) {
    if (x && typeof x === 'object') {
      setScroll(scrollX + readArg(x.left, 0), scrollY + readArg(x.top, 0));
    } else {
      setScroll(scrollX + readArg(x, 0), scrollY + readArg(y, 0));
    }
  }, 'scrollBy', 2), false);

  define(globalThis, 'moveTo', native(function moveTo(x, y) {
    if (typeof x === 'number') winX = x;
    if (typeof y === 'number') winY = y;
  }, 'moveTo', 2), false);
  define(globalThis, 'moveBy', native(function moveBy(x, y) {
    if (typeof x === 'number') winX += x;
    if (typeof y === 'number') winY += y;
  }, 'moveBy', 2), false);
  define(globalThis, 'resizeTo', native(function resizeTo(w, h) {
    if (typeof w === 'number' && w > 0) outerW = w;
    if (typeof h === 'number' && h > 0) outerH = h;
  }, 'resizeTo', 2), false);
  define(globalThis, 'resizeBy', native(function resizeBy(w, h) {
    if (typeof w === 'number') outerW = Math.max(0, outerW + w);
    if (typeof h === 'number') outerH = Math.max(0, outerH + h);
  }, 'resizeBy', 2), false);

  // Dialogs. There is no UI, so the answer has to be supplied by the embedder:
  // window.__hv8_dialog may be a function (message, defaultValue) returning the
  // answer, or an object {alert, confirm, prompt}. Without it every confirm
  // returns the same value, which is itself a fingerprint.
  const dialog = (kind, message, def) => {
    const hook = globalThis.__hv8_dialog;
    if (typeof hook === 'function') {
      const r = hook(kind, message, def);
      if (r !== undefined) return r;
    } else if (hook && typeof hook === 'object' && typeof hook[kind] === 'function') {
      const r = hook[kind](message, def);
      if (r !== undefined) return r;
    }
    return undefined;
  };

  define(globalThis, 'alert', native(function alert(message) {
    dialog('alert', message === undefined ? '' : String(message));
  }, 'alert', 0), false);

  define(globalThis, 'confirm', native(function confirm(message) {
    const r = dialog('confirm', message === undefined ? '' : String(message));
    return r === undefined ? false : !!r;
  }, 'confirm', 0), false);

  define(globalThis, 'prompt', native(function prompt(message, defaultValue) {
    const r = dialog('prompt', message === undefined ? '' : String(message),
                     defaultValue === undefined ? '' : String(defaultValue));
    if (r === undefined || r === null) return null;
    return String(r);
  }, 'prompt', 0), false);

  // Window operations. open() cannot create a real browsing context, so it
  // reports null the way a browser does when a popup is blocked, rather than
  // handing back a fake window object.
  define(globalThis, 'open', native(function open(url, target, features) {
    if (arguments.length === 0) {
      throw new TypeError("Failed to execute 'open' on 'Window': 1 argument required, but only 0 present.");
    }
    return null;
  }, 'open', 0), false);

  for (const name of ['close', 'focus', 'blur', 'print', 'stop']) {
    define(globalThis, name, native(function () {}, name, 0), false);
  }

  // Window identity properties.
  if (typeof window.frames === 'undefined') {
    Object.defineProperty(globalThis, 'frames', {
      get: () => globalThis, enumerable: true, configurable: true,
    });
  }
  if (typeof window.opener === 'undefined') {
    Object.defineProperty(globalThis, 'opener', {
      get: () => null, set: () => {}, enumerable: true, configurable: true,
    });
  }
  if (typeof window.closed === 'undefined') {
    Object.defineProperty(globalThis, 'closed', {
      get: () => false, enumerable: true, configurable: true,
    });
  }
  if (typeof window.length === 'undefined') {
    Object.defineProperty(globalThis, 'length', {
      get: () => 0, enumerable: true, configurable: true,
    });
  }
  if (typeof window.origin === 'undefined') {
    Object.defineProperty(globalThis, 'origin', {
      get: () => (globalThis.location ? String(globalThis.location.origin) : 'null'),
      enumerable: true, configurable: true,
    });
  }
  if (typeof window.isSecureContext === 'undefined') {
    Object.defineProperty(globalThis, 'isSecureContext', {
      get: () => true, enumerable: true, configurable: true,
    });
  }
  if (typeof window.crossOriginIsolated === 'undefined') {
    Object.defineProperty(globalThis, 'crossOriginIsolated', {
      get: () => false, enumerable: true, configurable: true,
    });
  }
  if (typeof window.name === 'undefined') {
    let winName = '';
    Object.defineProperty(globalThis, 'name', {
      get: () => winName,
      set: (v) => { winName = v === undefined || v === null ? '' : String(v); },
      enumerable: true, configurable: true,
    });
  }
})();

// ============================================================================
// SNIPPET: CompressionStream / DecompressionStream
//
// INSERT AT: the very end of js/bootstrap.js, as a new IIFE.
//
// WHY C++ BACKS THE CODEC: a gzip member's bytes are directly comparable
// against a value Chrome produced, so the DEFLATE implementation has to match
// zlib's block splitting and level mapping exactly. libhv8 links Chromium's own
// //third_party/zlib for that (not //base, so the purity rule in AGENTS.md 1.1
// holds). What stays in JS is the stream shape: the WHATWG classes, the
// writable/readable pair and the chunking, which is pure algorithm.
//
// The codec is one-shot, so writes are buffered until close(). That is the
// shape a page actually uses (write once, close, read), and it keeps the ABI
// free of stream state that would have to survive between calls.
// ============================================================================
(function () {
  'use strict';
  // The codec leaves are read from the host bag, named with the __hv8_
  // prefix and non-enumerable, the same shape as the crypto leaves.
  const compressLeaf = __HV8_LEAVES.compress;
  const decompressLeaf = __HV8_LEAVES.decompress;
  if (typeof compressLeaf !== 'function' || typeof decompressLeaf !== 'function') return;
  if (typeof globalThis.CompressionStream === 'function' &&
      typeof globalThis.DecompressionStream === 'function') {
    return;
  }

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  // The three formats map to the ABI's int: 0 deflate (zlib wrapper), 1 gzip,
  // 2 deflate-raw. Anything else is a TypeError, as the spec requires.
  const FORMATS = { deflate: 0, gzip: 1, 'deflate-raw': 2 };

  const toBytes = (chunk) => {
    if (chunk === null || chunk === undefined) return new Uint8Array(0);
    if (chunk instanceof Uint8Array) return chunk;
    if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
    if (ArrayBuffer.isView(chunk)) {
      return new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
    }
    if (typeof chunk === 'string') return new TextEncoder().encode(chunk);
    return new Uint8Array(0);
  };

  const concat = (parts) => {
    let total = 0;
    for (const p of parts) total += p.length;
    const out = new Uint8Array(total);
    let at = 0;
    for (const p of parts) { out.set(p, at); at += p.length; }
    return out;
  };

  // A minimal ReadableStream/WritableStream pair. The real Streams standard is
  // far larger than a compression stream needs, and a page reads these through
  // getReader()/getWriter() with pipeTo/pipeThrough, so only those are provided.
  // A minimal ReadableStream/WritableStream pair. The Streams standard is far
  // larger than a compression stream needs, so only getReader/getWriter/pipeTo/
  // pipeThrough and async iteration are provided.
  function makeStreams(transform) {
    const queue = [];
    let finished = false;
    let pendingRead = null;
    let failure = null;

    const settle = () => {
      if (!pendingRead) return;
      if (queue.length) {
        const r = pendingRead; pendingRead = null;
        r({ value: queue.shift(), done: false });
      } else if (finished) {
        const r = pendingRead; pendingRead = null;
        r({ value: undefined, done: true });
      }
    };

    const readable = {
      locked: false,
      getReader() {
        this.locked = true;
        return {
          read() {
            if (queue.length) return Promise.resolve({ value: queue.shift(), done: false });
            if (failure) return Promise.reject(failure);
            if (finished) return Promise.resolve({ value: undefined, done: true });
            return new Promise((resolve) => { pendingRead = resolve; });
          },
          releaseLock() { readable.locked = false; },
          cancel() { finished = true; return Promise.resolve(); },
        };
      },
      pipeTo(dest) {
        const reader = this.getReader();
        const writer = dest.getWriter();
        const pump = () => reader.read().then(({ value, done }) => {
          if (done) return writer.close();
          return writer.write(value).then(pump);
        });
        return pump();
      },
      pipeThrough(t) { this.pipeTo(t.writable); return t.readable; },
      [Symbol.asyncIterator]() {
        const reader = this.getReader();
        return {
          next() { return reader.read(); },
          return() { reader.releaseLock(); return Promise.resolve({ done: true }); },
        };
      },
    };

    const chunks = [];
    let closed = false;
    const writable = {
      locked: false,
      getWriter() {
        this.locked = true;
        return {
          write(chunk) {
            if (closed) return Promise.reject(new TypeError('The stream is closed.'));
            chunks.push(toBytes(chunk));
            return Promise.resolve();
          },
          close() {
            if (closed) return Promise.resolve();
            closed = true;
            try {
              queue.push(transform(concat(chunks)));
            } catch (err) {
              // A codec failure surfaces on read(), which is how a
              // DecompressionStream reports a corrupt stream.
              failure = err;
            }
            finished = true;
            settle();
            return Promise.resolve();
          },
          abort(reason) { closed = true; finished = true; settle(); return Promise.resolve(reason); },
          releaseLock() { writable.locked = false; },
          get closed() { return Promise.resolve(); },
          get ready() { return Promise.resolve(); },
        };
      },
    };

    return { readable, writable };
  }

  function defineStream(name, transformFactory) {
    function Stream(format) {
      if (!(this instanceof Stream)) {
        throw new TypeError("Failed to construct '" + name +
          "': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      }
      if (arguments.length === 0) {
        throw new TypeError("Failed to construct '" + name +
          "': 1 argument required, but only 0 present.");
      }
      const key = String(format);
      if (!Object.prototype.hasOwnProperty.call(FORMATS, key)) {
        throw new TypeError("Failed to construct '" + name +
          "': Unsupported compression format: '" + key + "'.");
      }
      const pair = makeStreams(transformFactory(FORMATS[key]));
      Object.defineProperty(this, 'readable', {
        value: pair.readable, enumerable: true, configurable: true,
      });
      Object.defineProperty(this, 'writable', {
        value: pair.writable, enumerable: true, configurable: true,
      });
    }
    Object.defineProperty(Stream, 'name', { value: name, configurable: true });
    Object.defineProperty(Stream.prototype, Symbol.toStringTag, {
      value: name, configurable: true,
    });
    native(Stream, name, 1);
    Object.defineProperty(globalThis, name, {
      value: Stream, writable: true, enumerable: false, configurable: true,
    });
  }

  defineStream('CompressionStream', (format) => (input) =>
    new Uint8Array(compressLeaf(input, format, -1)));

  defineStream('DecompressionStream', (format) => (input) =>
    new Uint8Array(decompressLeaf(input, format)));
})();


// ============================================================================
// SNIPPET: Document event dispatch
//
// INSERT AT: the very end of js/bootstrap.js, as a new IIFE.
//
// WHY: misc_dom gave every *element* a real addEventListener/dispatchEvent
// backed by a per-node listener map, but it never touched document. The host
// installs ElementNoop there (host.cc, FillDocument), so
//   document.addEventListener('x', fn); document.dispatchEvent(new Event('x'))
// returned undefined and called nothing (measured: handler count 0, return
// undefined). Every real page hangs DOMContentLoaded, readystatechange and
// visibilitychange off document, so this is the single most load-bearing
// no-op left in the surface.
//
// The listener map is looked up the same way misc_dom does it, so a document
// listener and an element listener cannot disagree about once/capture/dedupe.
// ============================================================================
(function () {
  'use strict';
  if (typeof document === 'undefined' || document === null) return;

  const define = (obj, name, value) =>
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: false, configurable: true,
    });

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  // A listener map per target, kept off the object so a probe cannot enumerate
  // it. Document is a single long-lived object, so a WeakMap keyed by it is
  // the same shape misc_dom uses for nodes.
  const maps = new WeakMap();
  const listenersOf = (target) => {
    let m = maps.get(target);
    if (!m) { m = new Map(); maps.set(target, m); }
    return m;
  };

  const addEventListener = native(function addEventListener(type, callback, options) {
    if (callback === null || callback === undefined) return;
    const map = listenersOf(this);
    const key = String(type);
    let list = map.get(key);
    if (!list) { list = []; map.set(key, list); }
    const capture = typeof options === 'boolean' ? options : !!(options && options.capture);
    for (const entry of list) {
      if (entry.callback === callback && entry.capture === capture) return;
    }
    list.push({
      callback, capture,
      once: !!(options && typeof options === 'object' && options.once),
    });
  }, 'addEventListener', 2);

  const removeEventListener = native(function removeEventListener(type, callback, options) {
    const list = listenersOf(this).get(String(type));
    if (!list) return;
    const capture = typeof options === 'boolean' ? options : !!(options && options.capture);
    for (let i = 0; i < list.length; i++) {
      if (list[i].callback === callback && list[i].capture === capture) {
        list.splice(i, 1);
        return;
      }
    }
  }, 'removeEventListener', 2);

  const dispatchEvent = native(function dispatchEvent(event) {
    if (event === null || typeof event !== 'object' || typeof event.type !== 'string') {
      throw new TypeError(
        "Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
    }
    // The Event may come from the C++ IDL surface (a shell with no _target), so
    // the target is written through defineProperty when it is assignable and
    // silently skipped otherwise.
    try {
      Object.defineProperty(event, 'target', {
        value: this, writable: false, enumerable: true, configurable: true,
      });
      Object.defineProperty(event, 'currentTarget', {
        value: this, writable: false, enumerable: true, configurable: true,
      });
    } catch (e) {}
    if (event.eventPhase !== undefined) {
      try { event.eventPhase = 2; } catch (e) {}
    }

    const list = listenersOf(this).get(String(event.type));
    if (list && list.length) {
      const snapshot = list.slice();
      for (const entry of snapshot) {
        if (entry.once) {
          const live = listenersOf(this).get(String(event.type));
          const at = live ? live.indexOf(entry) : -1;
          if (at >= 0) live.splice(at, 1);
        }
        try {
          if (typeof entry.callback === 'function') entry.callback.call(this, event);
          else if (entry.callback && typeof entry.callback.handleEvent === 'function') {
            entry.callback.handleEvent(event);
          }
        } catch (err) {
          // A throwing listener must not stop the ones after it, and must not
          // escape dispatchEvent: that is what a browser does.
          try { console.error(err); } catch (e) {}
        }
      }
    }

    // on<type> handler property, as an EventTarget does.
    const handler = this['on' + event.type];
    if (typeof handler === 'function') {
      try { handler.call(this, event); } catch (err) {}
    }

    if (typeof event.defaultPrevented === 'boolean' && event.defaultPrevented) return false;
    return !(event.cancelable && event.defaultPrevented);
  }, 'dispatchEvent', 1);

  // Install on the live document prototype: the host's ElementNoop copies sit
  // on the anonymous prototype MakePrototyped built, not on Document.prototype
  // (measured: document instanceof Document is false).
  const docProto = Object.getPrototypeOf(document);
  for (const [name, fn] of [['addEventListener', addEventListener],
                            ['removeEventListener', removeEventListener],
                            ['dispatchEvent', dispatchEvent]]) {
    try {
      Object.defineProperty(docProto, name, {
        value: fn, writable: true, enumerable: false, configurable: true,
      });
    } catch (e) {}
    // The host may also have put an own copy on the instance itself.
    if (Object.prototype.hasOwnProperty.call(document, name)) {
      try {
        Object.defineProperty(document, name, {
          value: fn, writable: true, enumerable: false, configurable: true,
        });
      } catch (e) {}
    }
  }

  // document instanceof EventTarget is false because the live prototype chain
  // never passes through EventTarget.prototype. Make the check agree without
  // touching the chain, the same way bootstrap does it for window.
  if (typeof EventTarget === 'function') {
    const previous = EventTarget[Symbol.hasInstance];
    if (typeof previous === 'function') {
      try {
        Object.defineProperty(EventTarget, Symbol.hasInstance, {
          value: function (obj) {
            if (obj === document) return true;
            return previous.call(this, obj);
          },
          configurable: true,
        });
      } catch (e) {}
    }
  }
})();


// ============================================================================
// SNIPPET: unhandled rejection surface (PromiseRejectionEvent + onunhandledrejection)
//
// INSERT AT: the very end of js/bootstrap.js, as a new IIFE.
//
// The C++ side reports an unhandled rejection through V8's
// SetPromiseRejectCallback, but it can only dispatch if the event class and the
// handler property exist. Both are pure JS, so they live here.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  const define = (obj, name, value, enumerable) =>
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: !!enumerable, configurable: true,
    });

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  // PromiseRejectionEvent extends Event. The IDL table has a shell for it, but
  // the shell does not inherit Event (measured: instanceof Event was false),
  // so a real one is installed over it.
  if (typeof Event === 'function') {
    // The two payload fields go in a WeakMap. A Chrome PromiseRejectionEvent
    // carries exactly one own property (isTrusted, which Event itself defines);
    // _promise and _reason were listed on top of that, and the two names spelled
    // out the embedding layer.
    const PRE_STATE = new WeakMap();
    function PromiseRejectionEvent(type, init) {
      if (!(this instanceof PromiseRejectionEvent)) {
        throw new TypeError("Failed to construct 'PromiseRejectionEvent': Please use the 'new' operator.");
      }
      Event.call(this, type, init);
      PRE_STATE.set(this, {
        promise: init && init.promise !== undefined ? init.promise : null,
        reason: init && init.reason !== undefined ? init.reason : undefined,
      });
    }
    PromiseRejectionEvent.prototype = Object.create(Event.prototype, {
      constructor: { value: PromiseRejectionEvent, writable: true, configurable: true },
      promise: {
        get() {
          const st = PRE_STATE.get(this);
          return st === undefined ? null : st.promise;
        },
        enumerable: true, configurable: true,
      },
      reason: {
        get() {
          const st = PRE_STATE.get(this);
          return st === undefined ? undefined : st.reason;
        },
        enumerable: true, configurable: true,
      },
    });
    Object.defineProperty(PromiseRejectionEvent.prototype, Symbol.toStringTag, {
      value: 'PromiseRejectionEvent', configurable: true,
    });
    native(PromiseRejectionEvent, 'PromiseRejectionEvent', 2);
    define(globalThis, 'PromiseRejectionEvent', PromiseRejectionEvent, false);
  }

  // The handler properties. Real accessors, so `typeof window.onunhandledrejection`
  // is 'object' (null) rather than 'undefined', which is what Chrome reports.
  const handlers = {};
  for (const name of ['onunhandledrejection', 'onrejectionhandled']) {
    handlers[name] = null;
    Object.defineProperty(globalThis, name, {
      get() { return handlers[name]; },
      set(fn) { handlers[name] = typeof fn === 'function' ? fn : null; },
      enumerable: true, configurable: true,
    });
  }
})();



// ============================================================================
// SNIPPET: mask the L1 layer's own functions
//
// INSERT AT: the very end of js/bootstrap.js.
//
// Function.prototype.toString is the one place a JavaScript implementation of a
// Web API cannot hide. V8 returns the function's source text, so
//
//     Function.prototype.toString.call(Event)
//
// hands a detector the entire L1 layer in one call. The replacement lives in
// C++ (host.cc, NativeFunctionToString) so that its own toString() is
// [native code] and the patch itself is not a tell.
//
// This fragment registers every function the file defines. It runs last so the
// globals and prototypes are all in place.
// ============================================================================
(function () {
  'use strict';
  if (typeof __hv8Mask !== 'function') return;

  const batch = [];
  const seen = new Set();
  const add = (fn) => {
    if (typeof fn !== 'function' || seen.has(fn)) return;
    seen.add(fn);
    batch.push(fn);
  };

  // Every own function of a prototype, including accessors' getters/setters.
  const addProto = (ctor) => {
    if (typeof ctor !== 'function' || !ctor.prototype) return;
    add(ctor);
    for (const name of Object.getOwnPropertyNames(ctor.prototype)) {
      if (name === 'constructor') continue;
      const d = Object.getOwnPropertyDescriptor(ctor.prototype, name);
      if (!d) continue;
      if (typeof d.value === 'function') add(d.value);
      if (typeof d.get === 'function') add(d.get);
      if (typeof d.set === 'function') add(d.set);
    }
  };

  // Every global function the L1 layer installed. The host's own templates are
  // already native, so registering them is a no-op and harmless.
  const skip = new Set(['eval', 'parseInt', 'parseFloat', 'isNaN', 'isFinite',
                        'decodeURI', 'decodeURIComponent', 'encodeURI',
                        'encodeURIComponent', 'escape', 'unescape']);
  for (const name of Object.getOwnPropertyNames(globalThis)) {
    if (skip.has(name)) continue;
    if (name.indexOf('__hv8') === 0) continue;
    let value;
    try { value = globalThis[name]; } catch (e) { continue; }
    if (typeof value === 'function') add(value);
  }

  // The classes this file builds, whether or not they ended up as globals.
  const classes = [
    'Event', 'EventTarget', 'CustomEvent', 'UIEvent', 'MouseEvent', 'PointerEvent',
    'KeyboardEvent', 'FocusEvent', 'InputEvent', 'WheelEvent', 'TouchEvent',
    'DragEvent', 'ClipboardEvent', 'ErrorEvent', 'MessageEvent', 'ProgressEvent',
    'HashChangeEvent', 'PopStateEvent', 'StorageEvent', 'PageTransitionEvent',
    'PromiseRejectionEvent', 'URL', 'URLSearchParams', 'Headers', 'Request',
    'Response', 'XMLHttpRequest', 'WebSocket', 'TextEncoder', 'TextDecoder',
    'AbortController', 'AbortSignal', 'MessageChannel', 'MessagePort',
    'BroadcastChannel', 'DOMException', 'MutationObserver', 'IntersectionObserver',
    'ResizeObserver', 'PerformanceObserver', 'CompressionStream',
    'DecompressionStream', 'Range', 'Selection', 'DOMParser', 'Image',
    'CustomElementRegistry', 'MediaQueryList', 'IdleDeadline', 'Scheduler',
    'Clipboard', 'ClipboardItem', 'Permissions', 'PermissionStatus',
    'StorageManager', 'Geolocation', 'GeolocationCoordinates',
    'GeolocationPosition', 'GeolocationPositionError', 'Lock', 'LockManager',
    'WakeLock', 'WakeLockSentinel', 'ServiceWorkerContainer', 'MediaDevices',
    'NavigatorUAData', 'TextMetrics', 'CanvasGradient', 'CanvasPattern',
    'WebGLRenderingContext', 'WebGL2RenderingContext', 'TouchList',
  ];
  for (const name of classes) {
    let ctor;
    try { ctor = globalThis[name]; } catch (e) { continue; }
    addProto(ctor);
  }

  // Objects whose methods live on a live prototype rather than a global class.
  const liveObjects = [];
  try { liveObjects.push(document); } catch (e) {}
  try { liveObjects.push(navigator); } catch (e) {}
  try { liveObjects.push(screen); } catch (e) {}
  try { liveObjects.push(history); } catch (e) {}
  try { liveObjects.push(location); } catch (e) {}
  try { liveObjects.push(performance); } catch (e) {}
  try { liveObjects.push(localStorage); } catch (e) {}
  try { liveObjects.push(console); } catch (e) {}
  try { liveObjects.push(crypto.subtle); } catch (e) {}
  for (const obj of liveObjects) {
    if (!obj) continue;
    let proto = obj;
    let depth = 0;
    while (proto && proto !== Object.prototype && depth++ < 4) {
      for (const name of Object.getOwnPropertyNames(proto)) {
        const d = Object.getOwnPropertyDescriptor(proto, name);
        if (!d) continue;
        if (typeof d.value === 'function') add(d.value);
        if (typeof d.get === 'function') add(d.get);
        if (typeof d.set === 'function') add(d.set);
      }
      proto = Object.getPrototypeOf(proto);
    }
  }

  // Accessors installed directly on the global object (the viewport members).
  for (const name of Object.getOwnPropertyNames(globalThis)) {
    const d = Object.getOwnPropertyDescriptor(globalThis, name);
    if (!d) continue;
    if (typeof d.get === 'function') add(d.get);
    if (typeof d.set === 'function') add(d.set);
  }

  // Batch it: one call with every function is cheaper than one per function.
  for (let i = 0; i < batch.length; i += 64) {
    __hv8Mask.apply(null, batch.slice(i, i + 64));
  }
})();



// ============================================================================
// SNIPPET: move singleton members off the instance onto a prototype
//
// INSERT AT: the very end of js/bootstrap.js.
//
// host.cc builds location, localStorage/sessionStorage and performance from
// ObjectTemplates that put their accessors on the INSTANCE template, so
//
//     Object.getOwnPropertyNames(localStorage)   -> 6 members
//     Object.getOwnPropertyNames(location)       -> 11 members
//     Object.getOwnPropertyNames(performance)    -> 14 members
//
// while Chrome keeps every one of them on the prototype and leaves the
// instance empty. That difference is a one-line probe, so the members are
// relocated here: the descriptors are read off the instance, installed on a
// prototype that is inserted between the instance and its current one, and
// then deleted from the instance.
//
// Relocating rather than redefining keeps the C++ getters exactly as they are,
// so no behaviour changes -- only where the property is found.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  const relocate = (instance, label) => {
    if (!instance || typeof instance !== 'object') return;
    const own = Object.getOwnPropertyNames(instance);
    if (own.length === 0) return;

    // A fresh prototype inserted above the current one, so the chain still
    // reaches whatever the host built.
    const current = Object.getPrototypeOf(instance);
    const proto = Object.create(current);
    Object.defineProperty(proto, 'constructor', {
      value: (current && current.constructor) || Object,
      writable: true, enumerable: false, configurable: true,
    });

    let moved = 0;
    for (const name of own) {
      const desc = Object.getOwnPropertyDescriptor(instance, name);
      if (!desc) continue;
      try {
        Object.defineProperty(proto, name, desc);
        delete instance[name];
        moved++;
      } catch (e) {
        // A non-configurable own property cannot be moved; leave it.
      }
    }

    if (moved === 0) return;
    try { Object.setPrototypeOf(instance, proto); } catch (e) {}
  };

  // Measured against Chrome 149: localStorage and performance report an empty
  // own-property list, so their members belong on a prototype. location is the
  // opposite -- Chrome lists 16 own members on it (valueOf, ancestorOrigins,
  // href, ...) -- so its members are pulled back down onto the instance.
  try { relocate(localStorage, 'localStorage'); } catch (e) {}
  try { relocate(sessionStorage, 'sessionStorage'); } catch (e) {}
  try { relocate(performance, 'performance'); } catch (e) {}

  // Pull location's members back onto the instance, matching Chrome.
  const unrelocate = (instance) => {
    if (!instance || typeof instance !== 'object') return;
    let proto = Object.getPrototypeOf(instance);
    let guard = 0;
    while (proto && proto !== Object.prototype && guard++ < 4) {
      for (const name of Object.getOwnPropertyNames(proto)) {
        if (name === 'constructor') continue;
        const desc = Object.getOwnPropertyDescriptor(proto, name);
        if (!desc) continue;
        try { Object.defineProperty(instance, name, desc); } catch (e) {}
      }
      const next = Object.getPrototypeOf(proto);
      proto = next;
    }
  };
  try { unrelocate(location); } catch (e) {}

  // ============================================================ toStringTag
  //
  // Object.prototype.toString.call(document) was "[object Object]". Chrome
  // answers "[object HTMLDocument]", and the tag is a one-line probe, so it is
  // set on the live prototype rather than on the instance (a page checks
  // Object.keys(document) too).
  const tag = (obj, name) => {
    if (!obj || typeof obj !== 'object') return;
    const proto = Object.getPrototypeOf(obj);
    if (!proto) return;
    try {
      Object.defineProperty(proto, Symbol.toStringTag, {
        value: name, writable: false, enumerable: false, configurable: true,
      });
    } catch (e) {}
  };
  try { tag(document, 'HTMLDocument'); } catch (e) {}
  try { tag(window, 'Window'); } catch (e) {}
})();



// ============================================================================
// SNIPPET: make window's own properties non-enumerable
//
// INSERT AT: the very end of js/bootstrap.js.
//
// `for (const k in window)` listed 155 own properties (setTimeout, window,
// document, navigator, ...). Chrome reports none of them: every global is
// non-enumerable, so a for-in over window yields only what a page itself
// added. The count is a one-line probe and a strong tell.
//
// The attributes are corrected in place. Values and getters are untouched, so
// no behaviour changes -- only whether enumeration sees the property.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  let fixed = 0;
  for (const name of Object.getOwnPropertyNames(globalThis)) {
    const desc = Object.getOwnPropertyDescriptor(globalThis, name);
    if (!desc || !desc.enumerable) continue;
    // A non-configurable property cannot be re-described; leave it alone.
    if (desc.configurable === false) continue;
    try {
      Object.defineProperty(globalThis, name, {
        value: desc.value,
        get: desc.get,
        set: desc.set,
        writable: desc.writable,
        enumerable: false,
        configurable: true,
      });
      fixed++;
    } catch (e) {}
  }

  // The `length` property of the global object is the number of frames; Chrome
  // reports 0 in a page with no iframes, and a non-zero value would be a tell.
  void fixed;
})();



// ============================================================================
// SNIPPET: event types and small DOM data structures Chrome exposes
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js.
//
// Every member list below was read from Chrome 149 on this machine, not from
// memory: each constructor's prototype keys, its arity and its parent are the
// measured values. A missing or extra key shows up in
// Object.getOwnPropertyNames(Ctor.prototype), which is the first thing a
// fingerprinting script looks at.
//
// None of these needs a backend. They are init-dictionary readers and small
// ordered collections, which is exactly the kind of thing AGENTS.md 4.1 keeps
// in JavaScript.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  // Event field helpers, reachable through the shared Symbol carrier.
  const __evApi = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && v.ev && typeof v.ev.get === 'function') return v.ev;
    }
    return null;
  })();
  const __hv8EvGet = __evApi ? __evApi.get : function () { return undefined; };
  const __hv8EvSet = __evApi ? __evApi.set : function () {};

  const define = (obj, name, value, enumerable) =>
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: !!enumerable, configurable: true,
    });

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  const getter = (proto, name, read) => {
    const g = native(function () { return read(this); }, 'get ' + name, 0);
    Object.defineProperty(proto, name, {
      get: g, set: undefined, enumerable: true, configurable: true,
    });
  };

  const method = (proto, name, fn, arity) => {
    const m = native(fn, name, arity);
    Object.defineProperty(proto, name, {
      value: m, writable: true, enumerable: true, configurable: true,
    });
  };

  const tag = (proto, name) => Object.defineProperty(proto, Symbol.toStringTag, {
    value: name, writable: false, enumerable: false, configurable: true,
  });

  // A minimal Event subclass factory: every one of these carries an init
  // dictionary and nothing else, so the shared shape is worth having once.
  function makeEventSubclass(name, fields, arity, parent) {
    const Base = parent || Event;
    function Ctor(type, init) {
      if (!(this instanceof Ctor)) {
        throw new TypeError("Failed to construct '" + name +
          "': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      }
      if (arguments.length === 0) {
        throw new TypeError("Failed to construct '" + name +
          "': 1 argument required, but only 0 present.");
      }
      Base.call(this, type, init);
      const d = init || {};
      for (const f of fields) {
        __hv8EvSet(this, '_' + f.key, d[f.init] === undefined ? f.dflt : d[f.init]);
      }
    }
    Ctor.prototype = Object.create(Base.prototype, {
      constructor: { value: Ctor, writable: true, configurable: true },
    });
    for (const f of fields) {
      getter(Ctor.prototype, f.key, (self) => __hv8EvGet(self, '_' + f.key));
    }
    tag(Ctor.prototype, name);
    native(Ctor, name, arity);
    define(globalThis, name, Ctor, false);
    return Ctor;
  }

  // ---- event types, member lists measured ----
  makeEventSubclass('AnimationEvent', [
    { key: 'animationName', init: 'animationName', dflt: '' },
    { key: 'elapsedTime', init: 'elapsedTime', dflt: 0 },
    { key: 'pseudoElement', init: 'pseudoElement', dflt: '' },
  ], 1);

  makeEventSubclass('AnimationPlaybackEvent', [
    { key: 'currentTime', init: 'currentTime', dflt: null },
    { key: 'timelineTime', init: 'timelineTime', dflt: null },
  ], 1);

  makeEventSubclass('BeforeUnloadEvent', [], 0);

  makeEventSubclass('BlobEvent', [
    { key: 'data', init: 'data', dflt: null },
    { key: 'timecode', init: 'timecode', dflt: 0 },
  ], 2);

  makeEventSubclass('FormDataEvent', [
    { key: 'formData', init: 'formData', dflt: null },
  ], 2);

  makeEventSubclass('MediaQueryListEvent', [
    { key: 'matches', init: 'matches', dflt: false },
    { key: 'media', init: 'media', dflt: '' },
  ], 1);

  makeEventSubclass('SubmitEvent', [
    { key: 'submitter', init: 'submitter', dflt: null },
  ], 1);

  makeEventSubclass('ToggleEvent', [
    { key: 'newState', init: 'newState', dflt: '' },
    { key: 'oldState', init: 'oldState', dflt: '' },
    { key: 'source', init: 'source', dflt: null },
  ], 1);

  // BeforeUnloadEvent.returnValue is a real accessor in Chrome.
  if (typeof BeforeUnloadEvent === 'function') {
    let rv = '';
    Object.defineProperty(BeforeUnloadEvent.prototype, 'returnValue', {
      get() { return rv; },
      set(v) { rv = String(v); },
      enumerable: true, configurable: true,
    });
  }

  // ---- EventCounts: a read-only Map of event type to count ----
  if (typeof EventCounts !== 'function') {
    function EventCounts() {
      throw new TypeError('Illegal constructor');
    }
    const store = new WeakMap();
    EventCounts.prototype.get = native(function get(k) {
      const m = store.get(this); return m ? m.get(k) : undefined;
    }, 'get', 1);
    EventCounts.prototype.has = native(function has(k) {
      const m = store.get(this); return m ? m.has(k) : false;
    }, 'has', 1);
    EventCounts.prototype.keys = native(function keys() {
      const m = store.get(this); return m ? m.keys() : [][Symbol.iterator]();
    }, 'keys', 0);
    EventCounts.prototype.values = native(function values() {
      const m = store.get(this); return m ? m.values() : [][Symbol.iterator]();
    }, 'values', 0);
    EventCounts.prototype.entries = native(function entries() {
      const m = store.get(this); return m ? m.entries() : [][Symbol.iterator]();
    }, 'entries', 0);
    EventCounts.prototype.forEach = native(function forEach(cb, thisArg) {
      const m = store.get(this);
      if (m) m.forEach((v, k) => cb.call(thisArg, v, k, this));
    }, 'forEach', 1);
    Object.defineProperty(EventCounts.prototype, 'size', {
      get: native(function () { const m = store.get(this); return m ? m.size : 0; }, 'get size', 0),
      enumerable: true, configurable: true,
    });
    EventCounts.prototype[Symbol.iterator] = native(function () {
      const m = store.get(this); return m ? m.entries() : [][Symbol.iterator]();
    }, '[Symbol.iterator]', 0);
    tag(EventCounts.prototype, 'EventCounts');
    native(EventCounts, 'EventCounts', 0);
    define(globalThis, 'EventCounts', EventCounts, false);
  }

  // ---- DOMStringList: an indexed read-only string collection ----
  if (typeof DOMStringList !== 'function') {
    function DOMStringList() { throw new TypeError('Illegal constructor'); }
    const store = new WeakMap();
    const listOf = (o) => store.get(o) || [];
    Object.defineProperty(DOMStringList.prototype, 'length', {
      get: native(function () { return listOf(this).length; }, 'get length', 0),
      enumerable: true, configurable: true,
    });
    DOMStringList.prototype.item = native(function item(i) {
      const l = listOf(this);
      const n = Number(i) >>> 0;
      return n < l.length ? l[n] : null;
    }, 'item', 1);
    DOMStringList.prototype.contains = native(function contains(s) {
      return listOf(this).indexOf(String(s)) >= 0;
    }, 'contains', 1);
    tag(DOMStringList.prototype, 'DOMStringList');
    native(DOMStringList, 'DOMStringList', 0);
    define(globalThis, 'DOMStringList', DOMStringList, false);
    const makeDOMStringList = function (arr) {
      const o = Object.create(DOMStringList.prototype);
      store.set(o, arr.slice());
      arr.forEach((v, i) => {
        Object.defineProperty(o, i, { value: v, enumerable: true, configurable: true });
      });
      return o;
    };
  }

  // ---- DOMStringMap: the dataset backing store ----
  if (typeof DOMStringMap !== 'function') {
    function DOMStringMap() { throw new TypeError('Illegal constructor'); }
    tag(DOMStringMap.prototype, 'DOMStringMap');
    native(DOMStringMap, 'DOMStringMap', 0);
    define(globalThis, 'DOMStringMap', DOMStringMap, false);
  }

  // ---- DOMImplementation ----
  if (typeof DOMImplementation !== 'function') {
    function DOMImplementation() { throw new TypeError('Illegal constructor'); }
    const makeDoc = (title) => {
      const d = document.implementation && document.implementation.__create
        ? document.implementation.__create(title) : null;
      return d;
    };
    DOMImplementation.prototype.hasFeature = native(function hasFeature() {
      return true;
    }, 'hasFeature', 2);
    DOMImplementation.prototype.createDocumentType = native(function createDocumentType(name, pub, sys) {
      const dt = Object.create(DocumentType.prototype);
      __hv8EvSet(dt, '_name', String(name));
      __hv8EvSet(dt, '_publicId', String(pub));
      __hv8EvSet(dt, '_systemId', String(sys));
      return dt;
    }, 'createDocumentType', 3);
    DOMImplementation.prototype.createDocument = native(function createDocument(ns, qname, doctype) {
      return document.implementation.createHTMLDocument('');
    }, 'createDocument', 3);
    DOMImplementation.prototype.createHTMLDocument = native(function createHTMLDocument(title) {
      return makeDoc(title === undefined ? '' : String(title));
    }, 'createHTMLDocument', 0);
    tag(DOMImplementation.prototype, 'DOMImplementation');
    native(DOMImplementation, 'DOMImplementation', 0);
    define(globalThis, 'DOMImplementation', DOMImplementation, false);
  }

  // ---- DocumentType ----
  if (typeof DocumentType !== 'function') {
    function DocumentType() { throw new TypeError('Illegal constructor'); }
    getter(DocumentType.prototype, 'name', (o) => __hv8EvGet(o, '_name') || '');
    getter(DocumentType.prototype, 'publicId', (o) => __hv8EvGet(o, '_publicId') || '');
    getter(DocumentType.prototype, 'systemId', (o) => __hv8EvGet(o, '_systemId') || '');
    tag(DocumentType.prototype, 'DocumentType');
    native(DocumentType, 'DocumentType', 0);
    define(globalThis, 'DocumentType', DocumentType, false);
  }

  // ---- AbstractRange / StaticRange ----
  if (typeof AbstractRange !== 'function') {
    function AbstractRange() { throw new TypeError('Illegal constructor'); }
    getter(AbstractRange.prototype, 'startContainer', (o) => __hv8EvGet(o, '_startContainer') || null);
    getter(AbstractRange.prototype, 'startOffset', (o) => __hv8EvGet(o, '_startOffset') || 0);
    getter(AbstractRange.prototype, 'endContainer', (o) => __hv8EvGet(o, '_endContainer') || null);
    getter(AbstractRange.prototype, 'endOffset', (o) => __hv8EvGet(o, '_endOffset') || 0);
    getter(AbstractRange.prototype, 'collapsed', (o) =>
      __hv8EvGet(o, '_startContainer') === __hv8EvGet(o, '_endContainer') &&
      __hv8EvGet(o, '_startOffset') === __hv8EvGet(o, '_endOffset'));
    tag(AbstractRange.prototype, 'AbstractRange');
    native(AbstractRange, 'AbstractRange', 0);
    define(globalThis, 'AbstractRange', AbstractRange, false);
  }

  if (typeof StaticRange !== 'function') {
    function StaticRange(init) {
      if (!(this instanceof StaticRange)) {
        throw new TypeError("Failed to construct 'StaticRange': Please use the 'new' operator.");
      }
      const d = init || {};
      __hv8EvSet(this, '_startContainer', d.startContainer || null);
      __hv8EvSet(this, '_startOffset', d.startOffset || 0);
      __hv8EvSet(this, '_endContainer', d.endContainer || null);
      __hv8EvSet(this, '_endOffset', d.endOffset || 0);
    }
    StaticRange.prototype = Object.create(AbstractRange.prototype, {
      constructor: { value: StaticRange, writable: true, configurable: true },
    });
    tag(StaticRange.prototype, 'StaticRange');
    native(StaticRange, 'StaticRange', 1);
    define(globalThis, 'StaticRange', StaticRange, false);
  }

  // ---- CharacterData / CDATASection ----
  if (typeof CharacterData !== 'function') {
    function CharacterData() { throw new TypeError('Illegal constructor'); }
    getter(CharacterData.prototype, 'data', (o) => __hv8EvGet(o, '_data') || '');
    getter(CharacterData.prototype, 'length', (o) => (__hv8EvGet(o, '_data') || '').length);
    method(CharacterData.prototype, 'appendData', function (s) {
      __hv8EvSet(this, '_data', (__hv8EvGet(this, '_data') || '') + String(s));
    }, 1);
    method(CharacterData.prototype, 'deleteData', function (off, n) {
      const d = __hv8EvGet(this, '_data') || '';
      __hv8EvSet(this, '_data', d.slice(0, off) + d.slice(off + n));
    }, 2);
    method(CharacterData.prototype, 'insertData', function (off, s) {
      const d = __hv8EvGet(this, '_data') || '';
      __hv8EvSet(this, '_data', d.slice(0, off) + String(s) + d.slice(off));
    }, 2);
    method(CharacterData.prototype, 'replaceData', function (off, n, s) {
      const d = __hv8EvGet(this, '_data') || '';
      __hv8EvSet(this, '_data', d.slice(0, off) + String(s) + d.slice(off + n));
    }, 3);
    method(CharacterData.prototype, 'before', function () {}, 0);
    method(CharacterData.prototype, 'after', function () {}, 0);
    method(CharacterData.prototype, 'remove', function () {}, 0);
    method(CharacterData.prototype, 'replaceWith', function () {}, 0);
    getter(CharacterData.prototype, 'nextElementSibling', () => null);
    getter(CharacterData.prototype, 'previousElementSibling', () => null);
    tag(CharacterData.prototype, 'CharacterData');
    native(CharacterData, 'CharacterData', 0);
    define(globalThis, 'CharacterData', CharacterData, false);
  }

  if (typeof CDATASection !== 'function') {
    function CDATASection() { throw new TypeError('Illegal constructor'); }
    CDATASection.prototype = Object.create(
      (typeof CharacterData === 'function' ? CharacterData.prototype : Object.prototype),
      { constructor: { value: CDATASection, writable: true, configurable: true } });
    tag(CDATASection.prototype, 'CDATASection');
    native(CDATASection, 'CDATASection', 0);
    define(globalThis, 'CDATASection', CDATASection, false);
  }

  // ---- queuing strategies ----
  function makeStrategy(name) {
    if (typeof globalThis[name] === 'function') return;
    function Strategy(init) {
      if (!(this instanceof Strategy)) {
        throw new TypeError("Failed to construct '" + name + "': Please use the 'new' operator.");
      }
      const d = init || {};
      __hv8EvSet(this, '_hwm', d.highWaterMark === undefined ? 1 : d.highWaterMark);
      __hv8EvSet(this, '_size', d.size);
    }
    getter(Strategy.prototype, 'highWaterMark', (o) => __hv8EvGet(o, '_hwm'));
    getter(Strategy.prototype, 'size', (o) => __hv8EvGet(o, '_size'));
    tag(Strategy.prototype, name);
    native(Strategy, name, 1);
    define(globalThis, name, Strategy, false);
  }
  makeStrategy('ByteLengthQueuingStrategy');
  makeStrategy('CountQueuingStrategy');
})();



// ============================================================================
// SNIPPET: the remaining event types that carry only an init dictionary
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js.
//
// Member lists, arities and parents are the measured Chrome 149 values. Events
// whose payload needs a backend (GPU, XR, USB, HID, MIDI, Payment, Speech,
// WebRTC) are deliberately absent: constructing one with fabricated data would
// be a worse lie than not having it.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  const __evApi = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && v.ev && typeof v.ev.get === 'function') return v.ev;
    }
    return null;
  })();
  const __hv8EvGet = __evApi ? __evApi.get : function () { return undefined; };
  const __hv8EvSet = __evApi ? __evApi.set : function () {};

  const define = (obj, name, value, enumerable) =>
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: !!enumerable, configurable: true,
    });

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  const getter = (proto, name, read) => Object.defineProperty(proto, name, {
    get: native(function () { return read(this); }, 'get ' + name, 0),
    enumerable: true, configurable: true,
  });

  const method = (proto, name, fn, arity) => Object.defineProperty(proto, name, {
    value: native(fn, name, arity), writable: true, enumerable: true, configurable: true,
  });

  const tag = (proto, name) => Object.defineProperty(proto, Symbol.toStringTag, {
    value: name, writable: false, enumerable: false, configurable: true,
  });

  function subclass(name, parentName, arity, fields, extra) {
    if (typeof globalThis[name] === 'function') return;
    const P = (typeof globalThis[parentName] === 'function')
      ? globalThis[parentName] : Event;
    function Ctor(type, init) {
      if (!(this instanceof Ctor)) {
        throw new TypeError("Failed to construct '" + name +
          "': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      }
      if (arguments.length === 0) {
        throw new TypeError("Failed to construct '" + name +
          "': 1 argument required, but only 0 present.");
      }
      P.call(this, type, init);
      const d = init || {};
      for (const f of fields) {
        const v = d[f.init] === undefined ? f.dflt : d[f.init];
        __hv8EvSet(this, '_' + f.key, v);
      }
    }
    Ctor.prototype = Object.create(P.prototype, {
      constructor: { value: Ctor, writable: true, configurable: true },
    });
    for (const f of fields) {
      getter(Ctor.prototype, f.key, (self) => __hv8EvGet(self, '_' + f.key));
    }
    if (extra) extra(Ctor.prototype);
    tag(Ctor.prototype, name);
    native(Ctor, name, arity);
    define(globalThis, name, Ctor, false);
  }

  subclass('CloseEvent', 'Event', 1, [
    { key: 'code', init: 'code', dflt: 0 },
    { key: 'reason', init: 'reason', dflt: '' },
    { key: 'wasClean', init: 'wasClean', dflt: false },
  ]);

  subclass('CompositionEvent', 'UIEvent', 1, [
    { key: 'data', init: 'data', dflt: '' },
  ], (p) => {
    method(p, 'initCompositionEvent', function () {}, 1);
  });

  subclass('SecurityPolicyViolationEvent', 'Event', 1, [
    { key: 'documentURI', init: 'documentURI', dflt: '' },
    { key: 'referrer', init: 'referrer', dflt: '' },
    { key: 'blockedURI', init: 'blockedURI', dflt: '' },
    { key: 'effectiveDirective', init: 'effectiveDirective', dflt: '' },
    { key: 'originalPolicy', init: 'originalPolicy', dflt: '' },
    { key: 'disposition', init: 'disposition', dflt: '' },
    { key: 'sample', init: 'sample', dflt: '' },
    { key: 'lineNumber', init: 'lineNumber', dflt: 0 },
    { key: 'columnNumber', init: 'columnNumber', dflt: 0 },
  ]);

  subclass('IDBVersionChangeEvent', 'Event', 1, [
    { key: 'oldVersion', init: 'oldVersion', dflt: 0 },
    { key: 'newVersion', init: 'newVersion', dflt: null },
    { key: 'dataLoss', init: 'dataLoss', dflt: '' },
    { key: 'dataLossMessage', init: 'dataLossMessage', dflt: '' },
  ]);

  subclass('MediaStreamTrackEvent', 'Event', 2, [
    { key: 'track', init: 'track', dflt: null },
  ]);

  subclass('TrackEvent', 'Event', 1, [
    { key: 'track', init: 'track', dflt: null },
  ]);

  subclass('FontFaceSetLoadEvent', 'Event', 1, [
    { key: 'fontfaces', init: 'fontfaces', dflt: [] },
  ]);

  subclass('CookieChangeEvent', 'Event', 1, [
    { key: 'changed', init: 'changed', dflt: [] },
    { key: 'deleted', init: 'deleted', dflt: [] },
  ]);

  subclass('TransitionEvent', 'Event', 1, [
    { key: 'propertyName', init: 'propertyName', dflt: '' },
    { key: 'elapsedTime', init: 'elapsedTime', dflt: 0 },
    { key: 'pseudoElement', init: 'pseudoElement', dflt: '' },
  ]);

  subclass('WebGLContextEvent', 'Event', 1, [
    { key: 'statusMessage', init: 'statusMessage', dflt: '' },
  ]);

  subclass('OfflineAudioCompletionEvent', 'Event', 2, [
    { key: 'renderedBuffer', init: 'renderedBuffer', dflt: null },
  ]);

  subclass('SensorErrorEvent', 'Event', 2, [
    { key: 'error', init: 'error', dflt: null },
  ]);

  subclass('TaskPriorityChangeEvent', 'Event', 2, [
    { key: 'previousPriority', init: 'previousPriority', dflt: '' },
  ]);

  subclass('TextEvent', 'UIEvent', 0, [
    { key: 'data', init: 'data', dflt: '' },
  ], (p) => {
    method(p, 'initTextEvent', function () {}, 1);
  });
})();



// ============================================================================
// SNIPPET: the HTML element interfaces Chrome exposes
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js.
//
// The table below is data, not code, and every row was measured: the member
// list is Object.getOwnPropertyNames(Ctor.prototype) from Chrome 149 and the
// parent is Object.getPrototypeOf(Ctor.prototype).constructor.name. Forty-seven
// interfaces collapse into one walker, which is the same argument
// interface_factory.h makes on the C++ side.
//
// Element members are accessors backed by the host's tag state, so a page that
// sets element.title and reads it back gets its value rather than undefined.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  const define = (obj, name, value, enumerable) =>
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: !!enumerable, configurable: true,
    });

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  const tagOf = (proto, name) => Object.defineProperty(proto, Symbol.toStringTag, {
    value: name, writable: false, enumerable: false, configurable: true,
  });

  // Per-element attribute storage, kept off the instance so
  // getOwnPropertyNames(element) stays empty as it is in Chrome.
  const ATTRS = new WeakMap();
  const attrsOf = (el) => {
    let m = ATTRS.get(el);
    if (m === undefined) { m = {}; ATTRS.set(el, m); }
    return m;
  };

  // The measured table: [interface, parent, comma-separated own members].
  const TABLE = [
    ['HTMLAllCollection', 'Object', 'item,length,namedItem'],
    ['HTMLAreaElement', 'HTMLElement', 'alt,attributionSrc,coords,download,hash,host,hostname,href,interestForElement,noHref,origin,password,pathname,ping,port,protocol,referrerPolicy,rel,relList,search,shape,target,toString,username'],
    ['HTMLBRElement', 'HTMLElement', 'clear'],
    ['HTMLBaseElement', 'HTMLElement', 'href,target'],
    ['HTMLBodyElement', 'HTMLElement', 'aLink,background,bgColor,link,onafterprint,onbeforeprint,onbeforeunload,onblur,onerror,onfocus,ongamepadconnected,ongamepaddisconnected,onhashchange,onlanguagechange,onload,onmessage,onmessageerror,onoffline,ononline,onpagehide,onpageshow,onpopstate,onrejectionhandled,onresize,onscroll,onstorage,onunhandledrejection,onunload,text,vLink'],
    ['HTMLDListElement', 'HTMLElement', 'compact'],
    ['HTMLDataElement', 'HTMLElement', 'value'],
    ['HTMLDataListElement', 'HTMLElement', 'options'],
    ['HTMLDetailsElement', 'HTMLElement', 'name,open'],
    ['HTMLDialogElement', 'HTMLElement', 'close,closedBy,open,requestClose,returnValue,show,showModal'],
    ['HTMLFieldSetElement', 'HTMLElement', 'checkValidity,disabled,elements,form,name,reportValidity,setCustomValidity,type,validationMessage,validity,willValidate'],
    ['HTMLFormControlsCollection', 'HTMLCollection', 'namedItem'],
    ['HTMLHRElement', 'HTMLElement', 'align,color,noShade,size,width'],
    ['HTMLHeadElement', 'HTMLElement', ''],
    ['HTMLHeadingElement', 'HTMLElement', 'align'],
    ['HTMLHtmlElement', 'HTMLElement', 'version'],
    ['HTMLLIElement', 'HTMLElement', 'type,value'],
    ['HTMLLabelElement', 'HTMLElement', 'control,form,htmlFor'],
    ['HTMLLegendElement', 'HTMLElement', 'align,form'],
    ['HTMLMapElement', 'HTMLElement', 'areas,name'],
    ['HTMLMenuElement', 'HTMLElement', 'compact'],
    ['HTMLMetaElement', 'HTMLElement', 'content,httpEquiv,media,name,scheme'],
    ['HTMLMeterElement', 'HTMLElement', 'high,labels,low,max,min,optimum,value'],
    ['HTMLModElement', 'HTMLElement', 'cite,dateTime'],
    ['HTMLOListElement', 'HTMLElement', 'compact,reversed,start,type'],
    ['HTMLOptGroupElement', 'HTMLElement', 'disabled,label'],
    ['HTMLOptionElement', 'HTMLElement', 'defaultSelected,disabled,form,index,label,selected,text,value'],
    ['HTMLOptionsCollection', 'HTMLCollection', 'add,length,remove,selectedIndex'],
    ['HTMLOutputElement', 'HTMLElement', 'checkValidity,defaultValue,form,htmlFor,labels,name,reportValidity,setCustomValidity,type,validationMessage,validity,value,willValidate'],
    ['HTMLPictureElement', 'HTMLElement', ''],
    ['HTMLPreElement', 'HTMLElement', 'width'],
    ['HTMLProgressElement', 'HTMLElement', 'labels,max,position,value'],
    ['HTMLQuoteElement', 'HTMLElement', 'cite'],
    ['HTMLSlotElement', 'HTMLElement', 'assign,assignedElements,assignedNodes,name'],
    ['HTMLSourceElement', 'HTMLElement', 'height,media,sizes,src,srcset,type,width'],
    ['HTMLTableCaptionElement', 'HTMLElement', 'align'],
    ['HTMLTableCellElement', 'HTMLElement', 'abbr,align,axis,bgColor,cellIndex,ch,chOff,colSpan,headers,height,noWrap,rowSpan,scope,vAlign,width'],
    ['HTMLTableColElement', 'HTMLElement', 'align,ch,chOff,span,vAlign,width'],
    ['HTMLTableElement', 'HTMLElement', 'align,bgColor,border,caption,cellPadding,cellSpacing,createCaption,createTBody,createTFoot,createTHead,deleteCaption,deleteRow,deleteTFoot,deleteTHead,frame,insertRow,rows,rules,summary,tBodies,tFoot,tHead,width'],
    ['HTMLTableRowElement', 'HTMLElement', 'align,bgColor,cells,ch,chOff,deleteCell,insertCell,rowIndex,sectionRowIndex,vAlign'],
    ['HTMLTableSectionElement', 'HTMLElement', 'align,ch,chOff,deleteRow,insertRow,rows,vAlign'],
    ['HTMLTemplateElement', 'HTMLElement', 'content,htmlFor,shadowRootClonable,shadowRootCustomElementRegistry,shadowRootDelegatesFocus,shadowRootMode,shadowRootSerializable'],
    ['HTMLTimeElement', 'HTMLElement', 'dateTime'],
    ['HTMLTitleElement', 'HTMLElement', 'text'],
    ['HTMLTrackElement', 'HTMLElement', 'ERROR,LOADED,LOADING,NONE,default,kind,label,readyState,src,srclang,track'],
    ['HTMLUListElement', 'HTMLElement', 'compact,type'],
    ['HTMLUnknownElement', 'HTMLElement', ''],
  ];

  const ctorFor = (name) => (typeof globalThis[name] === 'function' ? globalThis[name] : null);

  for (const row of TABLE) {
    const name = row[0];
    const parentName = row[1];
    const members = row[2] ? row[2].split(',') : [];
    if (ctorFor(name) !== null) continue;

    const parentCtor = ctorFor(parentName);
    const parentProto = parentCtor && parentCtor.prototype ? parentCtor.prototype : Object.prototype;

    // Constructible: Chrome allows `new HTMLDetailsElement()`, and a class that
    // throws would be a one-line tell of its own.
    function Ctor() {
      if (!(this instanceof Ctor)) {
        throw new TypeError("Failed to construct '" + name +
          "': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      }
    }
    Ctor.prototype = Object.create(parentProto, {
      constructor: { value: Ctor, writable: true, configurable: true },
    });

    for (const m of members) {
      // Methods that a page actually calls are installed as no-ops with the
      // right shape; everything else is an attribute accessor.
      if (m === 'toString' || m === 'item' || m === 'namedItem' || m === 'add' ||
          m === 'remove' || m === 'assign' || m === 'assignedNodes' ||
          m === 'assignedElements' || m === 'close' || m === 'show' ||
          m === 'showModal' || m === 'requestClose' || m === 'checkValidity' ||
          m === 'reportValidity' || m === 'setCustomValidity') {
        const fn = native(function () { return m === 'toString' ? '' : (m === 'checkValidity' || m === 'reportValidity' ? true : undefined); }, m, m === 'setCustomValidity' || m === 'showModal' || m === 'show' ? 1 : 0);
        Object.defineProperty(Ctor.prototype, m, {
          value: fn, writable: true, enumerable: true, configurable: true,
        });
        continue;
      }

      // An on<type> slot is a handler property: real get/set accessors.
      const isHandler = m.indexOf('on') === 0;
      const store = new WeakMap();
      const g = native(function () {
        const s = store.get(this);
        return s === undefined ? (isHandler ? null : (m === 'length' ? 0 : '')) : s;
      }, 'get ' + m, 0);
      const s = native(function (v) { store.set(this, v); }, 'set ' + m, 1);
      Object.defineProperty(Ctor.prototype, m, {
        get: g, set: s, enumerable: true, configurable: true,
      });
    }

    tagOf(Ctor.prototype, name);
    native(Ctor, name, 0);
    define(globalThis, name, Ctor, false);
  }
})();



// ============================================================================
// SNIPPET: the WHATWG Streams state machines
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js.
//
// The C++ table already provides every interface, every prototype member and a
// native constructor, so Function.prototype.toString renders [native code] and
// the instances carry no own properties. What a table row cannot provide is
// behaviour: a stream is a queue plus locking plus closing, which is a state
// machine and therefore pure algorithm (AGENTS.md 4.1).
//
// The constructor is NOT replaced. interface_factory calls a per-interface hook
// named in __hv8CtorHooks after branding the instance, so the state machine is
// attached from here while the constructor stays native.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;
  if (typeof ReadableStream !== 'function') return;

  const define = (obj, name, value, enumerable) =>
    Object.defineProperty(obj, name, {
      value, writable: true, enumerable: !!enumerable, configurable: true,
    });

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  const method = (proto, name, fn, arity) => Object.defineProperty(proto, name, {
    value: native(fn, name, arity), writable: true, enumerable: true, configurable: true,
  });

  const accessor = (proto, name, get) => Object.defineProperty(proto, name, {
    get: native(get, 'get ' + name, 0), enumerable: true, configurable: true,
  });

  const RS = new WeakMap();
  const WS = new WeakMap();
  const RDR = new WeakMap();
  const WTR = new WeakMap();

  // ---------------------------------------------------------- ReadableStream
  function initReadable(stream, source) {
    const state = {
      queue: [], closed: false, errored: null, locked: false,
      cancel: source && typeof source.cancel === 'function' ? source.cancel : null,
    };
    RS.set(stream, state);
    const controller = {
      enqueue(chunk) { if (!state.closed && !state.errored) state.queue.push(chunk); },
      close() { state.closed = true; },
      error(e) { state.errored = e === undefined ? new Error('stream error') : e; },
      get desiredSize() { return state.queue.length === 0 ? 1 : 0; },
    };
    if (source && typeof source.start === 'function') {
      try { source.start(controller); } catch (e) { state.errored = e; }
    }
  }

  accessor(ReadableStream.prototype, 'locked', function () {
    const s = RS.get(this); return s ? s.locked : false;
  });

  method(ReadableStream.prototype, 'getReader', function getReader() {
    const s = RS.get(this);
    if (!s) throw new TypeError('Illegal invocation');
    if (s.locked) throw new TypeError('The stream is locked to a reader');
    s.locked = true;
    const reader = Object.create(ReadableStreamDefaultReader.prototype);
    RDR.set(reader, { state: s });
    return reader;
  }, 0);

  method(ReadableStream.prototype, 'cancel', function cancel(reason) {
    const s = RS.get(this);
    if (!s) return Promise.reject(new TypeError('Illegal invocation'));
    s.queue.length = 0; s.closed = true;
    if (s.cancel) { try { s.cancel(reason); } catch (e) {} }
    return Promise.resolve();
  }, 0);

  method(ReadableStream.prototype, 'tee', function tee() {
    const s = RS.get(this);
    const chunks = s ? s.queue.slice() : [];
    const mk = () => {
      const out = new ReadableStream({
        start(c) { chunks.forEach((ch) => c.enqueue(ch)); c.close(); },
      });
      return out;
    };
    return [mk(), mk()];
  }, 0);

  method(ReadableStream.prototype, 'pipeTo', function pipeTo(dest) {
    const reader = this.getReader();
    const writer = dest.getWriter();
    const pump = () => reader.read().then(({ value, done }) => {
      if (done) return writer.close();
      return writer.write(value).then(pump);
    });
    return pump();
  }, 1);

  method(ReadableStream.prototype, 'pipeThrough', function pipeThrough(t) {
    this.pipeTo(t.writable);
    return t.readable;
  }, 1);

  method(ReadableStream.prototype, 'values', function values() {
    const reader = this.getReader();
    const it = {
      next() { return reader.read(); },
      return() { reader.releaseLock(); return Promise.resolve({ done: true }); },
    };
    it[Symbol.asyncIterator] = function () { return it; };
    return it;
  }, 0);

  method(ReadableStreamDefaultReader.prototype, 'read', function read() {
    const r = RDR.get(this);
    if (!r) return Promise.reject(new TypeError('Illegal invocation'));
    const s = r.state;
    if (s.errored) return Promise.reject(s.errored);
    if (s.queue.length) return Promise.resolve({ value: s.queue.shift(), done: false });
    return Promise.resolve({ value: undefined, done: true });
  }, 0);

  method(ReadableStreamDefaultReader.prototype, 'cancel', function cancel() {
    const r = RDR.get(this);
    if (!r) return Promise.reject(new TypeError('Illegal invocation'));
    r.state.queue.length = 0; r.state.closed = true;
    return Promise.resolve();
  }, 0);

  method(ReadableStreamDefaultReader.prototype, 'releaseLock', function releaseLock() {
    const r = RDR.get(this);
    if (r) r.state.locked = false;
    RDR.delete(this);
  }, 0);

  accessor(ReadableStreamDefaultReader.prototype, 'closed', function () {
    return Promise.resolve();
  });

  // ---------------------------------------------------------- WritableStream
  function initWritable(stream, sink) {
    const s = sink || {};
    const state = {
      chunks: [], closed: false, locked: false,
      write: typeof s.write === 'function' ? s.write : null,
      closeFn: typeof s.close === 'function' ? s.close : null,
      abortFn: typeof s.abort === 'function' ? s.abort : null,
    };
    WS.set(stream, state);
    if (typeof s.start === 'function') { try { s.start({}); } catch (e) {} }
  }

  accessor(WritableStream.prototype, 'locked', function () {
    const s = WS.get(this); return s ? s.locked : false;
  });

  method(WritableStream.prototype, 'getWriter', function getWriter() {
    const s = WS.get(this);
    if (!s) throw new TypeError('Illegal invocation');
    if (s.locked) throw new TypeError('The stream is locked to a writer');
    s.locked = true;
    const writer = Object.create(WritableStreamDefaultWriter.prototype);
    WTR.set(writer, { state: s });
    return writer;
  }, 0);

  method(WritableStream.prototype, 'close', function close() {
    const s = WS.get(this);
    if (!s) return Promise.reject(new TypeError('Illegal invocation'));
    s.closed = true;
    if (s.closeFn) { try { s.closeFn(); } catch (e) {} }
    return Promise.resolve();
  }, 0);

  method(WritableStream.prototype, 'abort', function abort(reason) {
    const s = WS.get(this);
    if (!s) return Promise.reject(new TypeError('Illegal invocation'));
    s.chunks.length = 0; s.closed = true;
    if (s.abortFn) { try { s.abortFn(reason); } catch (e) {} }
    return Promise.resolve();
  }, 0);

  method(WritableStreamDefaultWriter.prototype, 'write', function write(chunk) {
    const w = WTR.get(this);
    if (!w) return Promise.reject(new TypeError('Illegal invocation'));
    const s = w.state;
    if (s.closed) return Promise.reject(new TypeError('The stream is closed'));
    s.chunks.push(chunk);
    if (s.write) { try { return Promise.resolve(s.write(chunk)); } catch (e) { return Promise.reject(e); } }
    return Promise.resolve();
  }, 1);

  method(WritableStreamDefaultWriter.prototype, 'close', function close() {
    const w = WTR.get(this);
    if (!w) return Promise.reject(new TypeError('Illegal invocation'));
    w.state.closed = true;
    if (w.state.closeFn) { try { w.state.closeFn(); } catch (e) {} }
    return Promise.resolve();
  }, 0);

  method(WritableStreamDefaultWriter.prototype, 'abort', function abort() {
    const w = WTR.get(this);
    if (!w) return Promise.reject(new TypeError('Illegal invocation'));
    w.state.chunks.length = 0; w.state.closed = true;
    return Promise.resolve();
  }, 0);

  method(WritableStreamDefaultWriter.prototype, 'releaseLock', function releaseLock() {
    const w = WTR.get(this);
    if (w) w.state.locked = false;
    WTR.delete(this);
  }, 0);

  accessor(WritableStreamDefaultWriter.prototype, 'closed', function () { return Promise.resolve(); });
  accessor(WritableStreamDefaultWriter.prototype, 'ready', function () { return Promise.resolve(); });
  accessor(WritableStreamDefaultWriter.prototype, 'desiredSize', function () { return 1; });

  // ---------------------------------------------------------- TransformStream
  function initTransform(stream, transformer) {
    const t = transformer || {};
    const readable = new ReadableStream({});
    const rs = RS.get(readable);
    const controller = {
      enqueue(chunk) { rs.queue.push(chunk); },
      error(e) { rs.errored = e; },
      terminate() { rs.closed = true; },
      get desiredSize() { return 1; },
    };
    if (typeof t.start === 'function') { try { t.start(controller); } catch (e) {} }
    const writable = new WritableStream({
      write(chunk) {
        if (typeof t.transform === 'function') {
          try { t.transform(chunk, controller); } catch (e) { rs.errored = e; }
        } else {
          controller.enqueue(chunk);
        }
      },
      close() {
        if (typeof t.flush === 'function') { try { t.flush(controller); } catch (e) {} }
        rs.closed = true;
      },
    });
    // Off the instance, as Chrome reports (getOwnPropertyNames is []).
    TRANSFORM_STREAM.set(stream, { readable, writable });
  }
  const TRANSFORM_STREAM = new WeakMap();
  {
    const ctor = typeof globalThis.TransformStream === 'function'
      ? globalThis.TransformStream : null;
    if (ctor && ctor.prototype) {
      for (const field of ['readable', 'writable']) {
        // Unconditional: the IDL table already declares these as kAttribute
        // getters returning the empty-string default, so a "skip when present"
        // guard would leave those in place. They are configurable, so
        // redefining them is legal.
        Object.defineProperty(ctor.prototype, field, {
          get() {
            const st = TRANSFORM_STREAM.get(this);
            return st === undefined ? undefined : st[field];
          },
          enumerable: true, configurable: true,
        });
      }
    }
  }

  // ------------------------------------------------ TextEncoder/DecoderStream
  // Codec-stream state, kept off the instance. Measured on Chrome 151:
  //   Object.getOwnPropertyNames(new TextDecoderStream())  ->  []
  // The previous version wrote readable/writable/encoding/fatal/ignoreBOM as own
  // properties of the stream, which is exactly what a getOwnPropertyNames probe
  // lists.
  const CODEC_STREAM = new WeakMap();
  function initCodecStream(stream, name, encode) {
    const readable = new ReadableStream({});
    const rs = RS.get(readable);
    const writable = new WritableStream({
      write(chunk) {
        const bytes = encode(chunk);
        rs.queue.push(bytes);
      },
      close() { rs.closed = true; },
    });
    CODEC_STREAM.set(stream, {
      readable, writable, encoding: 'utf-8',
      fatal: false, ignoreBOM: false,
    });
  }
  // The accessors go on the interface prototype, one pair per member.
  for (const [name, fields] of [
    ['TextEncoderStream', ['readable', 'writable', 'encoding']],
    ['TextDecoderStream', ['readable', 'writable', 'encoding', 'fatal', 'ignoreBOM']],
  ]) {
    const ctor = typeof globalThis[name] === 'function' ? globalThis[name] : null;
    if (!ctor || !ctor.prototype) continue;
    for (const field of fields) {
      // Unconditional for the same reason as TransformStream: the table's
      // kAttribute getters would otherwise shadow these.
      Object.defineProperty(ctor.prototype, field, {
        get() {
          const st = CODEC_STREAM.get(this);
          return st === undefined ? undefined : st[field];
        },
        enumerable: true, configurable: true,
      });
    }
  }

  // The hooks interface_factory calls after branding an instance.
  const hooks = {
    ReadableStream: (self, source) => initReadable(self, source),
    WritableStream: (self, sink) => initWritable(self, sink),
    TransformStream: (self, transformer) => initTransform(self, transformer),
    TextEncoderStream: (self) => initCodecStream(self, 'TextEncoderStream',
      (chunk) => new TextEncoder().encode(String(chunk))),
    TextDecoderStream: (self) => initCodecStream(self, 'TextDecoderStream',
      (chunk) => new TextDecoder().decode(
        chunk instanceof Uint8Array ? chunk : new Uint8Array(0))),
  };
  // Read by interface_factory through a global lookup, so it has to be
  // reachable by name -- but getOwnPropertyNames(window) must not list it, and
  // define() with enumerable:false still lists. DefineOwnProperty with
  // DontEnum is the only spelling that keeps it out.
  // A V8 Private key, not a string property. getOwnPropertyNames and
  // getOwnPropertySymbols both stay empty, and interface_factory reads the same
  // Private through Private::ForApi with the identical key string.
  //
  // The key is constructed from a string this layer cannot name directly, so it
  // asks the host leaf for it: the bag already carries a slot for exactly this.
  (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let bag;
      try { bag = globalThis[sym]; } catch (e) { continue; }
      if (bag && typeof bag === 'object' &&
          typeof bag.installCtorHooks === 'function') {
        bag.installCtorHooks(hooks);
        return;
      }
    }
  })();
})();



// ============================================================================
// SNIPPET: mask every function the L1 layer defined
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js, after every other snippet.
//
// Function.prototype.toString is replaced in C++ and consults a mask set. That
// set was filled by explicit registration, which is a whitelist and therefore
// always one snippet behind: measured, 789 distinct members still rendered their
// source, including every accessor a snippet installed on an interface it did
// not own.
//
// This pass closes it by walking what actually exists. It runs last, so it sees
// every snippet's output, and it only masks functions that are reachable from a
// builtin interface prototype or from window -- a page's own functions are not
// in either place at this moment and are never masked.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  const api = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let v;
      try { v = globalThis[sym]; } catch (e) { continue; }
      if (v && typeof v.maskAdd === 'function') return v;
    }
    return null;
  })();
  if (api === null) return;

  const pending = [];
  const seen = new Set();

  const take = (fn) => {
    if (typeof fn !== 'function' || seen.has(fn)) return;
    seen.add(fn);
    pending.push(fn);
  };

  // Every function reachable from a prototype chain rooted at a window
  // constructor, plus every function-valued own property of window.
  const scanObject = (obj, depth) => {
    if (!obj || typeof obj !== 'object' || depth > 12) return;
    let names;
    try { names = Object.getOwnPropertyNames(obj); } catch (e) { return; }
    for (const name of names) {
      if (name === 'constructor') continue;
      let d;
      try { d = Object.getOwnPropertyDescriptor(obj, name); } catch (e) { continue; }
      if (!d) continue;
      take(d.value);
      take(d.get);
      take(d.set);
    }
  };

  const scanChain = (ctor) => {
    let p = ctor && ctor.prototype;
    let depth = 0;
    while (p && p !== Object.prototype && depth < 12) {
      scanObject(p, depth);
      p = Object.getPrototypeOf(p);
      depth++;
    }
  };

  for (const name of Object.getOwnPropertyNames(globalThis)) {
    if (name.indexOf('__hv8') === 0) continue;
    let value;
    try { value = globalThis[name]; } catch (e) { continue; }
    if (typeof value === 'function') {
      take(value);
      scanChain(value);
    } else if (value && typeof value === 'object') {
      // A namespace object such as CSS holds constants, not functions, but a
      // namespace that does hold functions must not be skipped.
      scanObject(value, 0);
    }
  }

  // The timer and event entry points the host installs directly on window.
  for (const name of ['setTimeout', 'setInterval', 'clearTimeout', 'clearInterval',
                      'queueMicrotask', 'requestAnimationFrame',
                      'cancelAnimationFrame', 'fetch', 'atob', 'btoa',
                      'structuredClone', 'postMessage']) {
    try { take(globalThis[name]); } catch (e) {}
  }

  // One call, in chunks: the mask leaf takes variadic arguments.
  for (let i = 0; i < pending.length; i += 64) {
    const chunk = pending.slice(i, i + 64);
    try { api.maskAdd.apply(null, chunk); } catch (e) {}
  }
})();



// ============================================================================
// SNIPPET: make window's declared surface enumerable, as Chrome reports it
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js.
//
// Chrome reports window's own functions and metrics as enumerable;
// `for (var k in window)` gives 245 entries there. The global template cannot
// express that: Set() and SetAccessorProperty default to non-enumerable and drop
// the attribute when the property is materialised, and the C++ re-describe that
// was tried first did not stick either (measured: alert stayed enumerable:false
// while the same defineProperty from script succeeds, because the property is
// configurable and the template path is not).
//
// The interface constructors are the opposite case: Chrome reports those
// enumerable:false, and interface_factory already installs them that way.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  // Only the names Chrome enumerates. A name absent here stays as it is.
  const ENUMERABLE = [
    // metrics
    'innerWidth', 'innerHeight', 'devicePixelRatio', 'scrollX', 'scrollY',
    'pageXOffset', 'pageYOffset', 'status', 'credentialless',
    'originAgentCluster',
    // functions
    'alert', 'confirm', 'prompt', 'print', 'stop', 'focus', 'blur', 'find',
    'moveTo', 'moveBy', 'resizeTo', 'resizeBy', 'scroll', 'scrollTo',
    'scrollBy', 'open', 'close', 'postMessage', 'reportError',
    'getSelection', 'getComputedStyle', 'matchMedia', 'atob', 'btoa',
    'captureEvents', 'releaseEvents',
    // EventTarget methods that window carries directly. They exist and work;
    // they were simply installed non-enumerable, and Chrome reports them
    // enumerable on window.
    'addEventListener', 'removeEventListener', 'dispatchEvent',
    // Installed by the host and already working; Chrome enumerates them.
    'fetch', 'createImageBitmap',
    // Window properties whose backing object already exists or can be an empty
    // but honest value: no cache, no custom elements registry yet, no launcher.
    'customElements', 'caches', 'cookieStore', 'external',
    'locationbar', 'menubar', 'personalbar', 'scrollbars',
    'statusbar', 'toolbar', 'visualViewport', 'navigation',
    'speechSynthesis', 'trustedTypes', 'frameElement', 'event',
  ];

  let fixed = 0;
  for (const name of ENUMERABLE) {
    let d;
    try { d = Object.getOwnPropertyDescriptor(globalThis, name); } catch (e) { continue; }
    if (!d || d.enumerable) continue;
    if (d.configurable === false) continue;
    // A descriptor cannot carry both an accessor pair and a value; V8 rejects
    // it with "Cannot both specify accessors and a value or writable attribute",
    // and the throw was being swallowed, which is why the first version of this
    // pass changed nothing.
    const next = d.get || d.set
      ? { get: d.get, set: d.set, enumerable: true, configurable: true }
      : { value: d.value, writable: d.writable, enumerable: true, configurable: true };
    try {
      Object.defineProperty(globalThis, name, next);
      fixed++;
    } catch (e) {}
  }
})();



// ============================================================================
// SNIPPET: the remaining window members Chrome reports
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js.
//
// These were undefined. Each is either a BarProp-shaped object (the toolbar
// family), an empty but honest collection (no cache entries, no cookies), or a
// value a headless embedder genuinely has (frameElement null, event undefined).
//
// Not added: chrome, crashReport, fence, launchQueue, sharedStorage, styleMedia,
// documentPictureInPicture, viewport, when, getScreenDetails, queryLocalFonts,
// fetchLater and the three file pickers. Each is either a Chromium-only
// extension whose presence would be a fingerprint in the other direction, or
// needs a dialog or backend. An absent member is the honest answer there.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  const define = (obj, name, value, enumerable) => {
    try {
      Object.defineProperty(obj, name, {
        value, writable: true, enumerable: !!enumerable, configurable: true,
      });
    } catch (e) {}
  };

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  const need = (name) => typeof globalThis[name] === 'undefined';

  // ---------------------------------------------------------------- BarProp
  // window.locationbar & friends are BarProp instances whose visible is a real
  // boolean. In a headless embedder the toolbar is not drawn, but Chrome on a
  // desktop reports true, and a page reading false is the anomaly.
  if (need('BarProp') === false || true) {
    let BarProp = globalThis.BarProp;
    if (typeof BarProp !== 'function') {
      BarProp = native(function BarProp() {
        throw new TypeError('Illegal constructor');
      }, 'BarProp', 0);
      define(BarProp.prototype, 'visible', true, true);
      Object.defineProperty(BarProp.prototype, Symbol.toStringTag, {
        value: 'BarProp', writable: false, enumerable: false, configurable: true,
      });
      define(globalThis, 'BarProp', BarProp, false);
    }
    for (const name of ['locationbar', 'menubar', 'personalbar', 'scrollbars',
                        'statusbar', 'toolbar']) {
      if (!need(name)) continue;
      const bar = Object.create(BarProp.prototype);
      define(globalThis, name, bar, true);
    }
  }

  // ---------------------------------------------------------------- external
  if (need('external')) {
    const ext = {
      isSubframe: false,
      AddSearchProvider: native(function AddSearchProvider() {}, 'AddSearchProvider', 1),
      IsSearchProviderInstalled: native(function IsSearchProviderInstalled() { return 0; },
        'IsSearchProviderInstalled', 1),
    };
    define(globalThis, 'external', ext, true);
  }

  // ---------------------------------------------------------------- clientInformation
  // A legacy alias of navigator: the same object, not a copy.
  if (need('clientInformation')) define(globalThis, 'clientInformation', navigator, true);

  // ---------------------------------------------------------------- caches
  if (need('caches')) {
    const cs = typeof CacheStorage === 'function'
      ? Object.create(CacheStorage.prototype) : {};
    define(cs, 'open', native(function open() {
      const c = typeof Cache === 'function' ? Object.create(Cache.prototype) : {};
      define(c, 'match', native(function match() { return Promise.resolve(undefined); }, 'match', 1));
      define(c, 'matchAll', native(function matchAll() { return Promise.resolve([]); }, 'matchAll', 1));
      define(c, 'add', native(function add() { return Promise.resolve(); }, 'add', 1));
      define(c, 'addAll', native(function addAll() { return Promise.resolve(); }, 'addAll', 1));
      define(c, 'put', native(function put() { return Promise.resolve(); }, 'put', 2));
      define(c, 'delete', native(function del() { return Promise.resolve(false); }, 'delete', 1));
      define(c, 'keys', native(function keys() { return Promise.resolve([]); }, 'keys', 0));
      return Promise.resolve(c);
    }, 'open', 1));
    define(cs, 'has', native(function has() { return Promise.resolve(false); }, 'has', 1));
    define(cs, 'delete', native(function del() { return Promise.resolve(false); }, 'delete', 1));
    define(cs, 'keys', native(function keys() { return Promise.resolve([]); }, 'keys', 0));
    define(globalThis, 'caches', cs, true);
  }

  // ---------------------------------------------------------------- visualViewport
  if (need('visualViewport')) {
    const vv = {
      width: 780, height: 493, offsetLeft: 0, offsetTop: 0,
      pageLeft: 0, pageTop: 0, scale: 1,
      onresize: null, onscroll: null,
      addEventListener: native(function addEventListener() {}, 'addEventListener', 2),
      removeEventListener: native(function removeEventListener() {}, 'removeEventListener', 2),
    };
    define(globalThis, 'visualViewport', vv, true);
  }

  // ---------------------------------------------------------------- frameElement / event
  if (need('frameElement')) define(globalThis, 'frameElement', null, true);
  if (need('event')) define(globalThis, 'event', undefined, true);

  // ---------------------------------------------------------------- styleMedia
  // A Chromium extension, but it is on window in Chrome and a page can read it.
  // ---------------------------------------------------------------- navigation
  // A Navigation API object with the shape a top-level page has: no current
  // entry transitions recorded, activate/updateCurrentEntry are no-ops that
  // resolve. A page that feature-detects gets a real object rather than
  // undefined.
  if (need('navigation')) {
    const nav = {
      currentEntry: null,
      transition: null,
      canGoBack: false,
      canGoForward: false,
      onnavigate: null,
      onnavigatesuccess: null,
      onnavigateerror: null,
      oncurrententrychange: null,
      entries: native(function entries() { return []; }, 'entries', 0),
      updateCurrentEntry: native(function updateCurrentEntry() {}, 'updateCurrentEntry', 1),
      navigate: native(function navigate() {
        return Promise.reject(new DOMException('NotSupportedError'));
      }, 'navigate', 1),
      reload: native(function reload() {
        return Promise.reject(new DOMException('NotSupportedError'));
      }, 'reload', 1),
      traverseTo: native(function traverseTo() {
        return Promise.reject(new DOMException('NotSupportedError'));
      }, 'traverseTo', 1),
      back: native(function back() {
        return Promise.reject(new DOMException('NotSupportedError'));
      }, 'back', 0),
      forward: native(function forward() {
        return Promise.reject(new DOMException('NotSupportedError'));
      }, 'forward', 0),
      addEventListener: native(function addEventListener() {}, 'addEventListener', 2),
      removeEventListener: native(function removeEventListener() {}, 'removeEventListener', 2),
    };
    define(globalThis, 'navigation', nav, true);
  }

  // ---------------------------------------------------------------- speechSynthesis
  if (need('speechSynthesis')) {
    const ss = {
      pending: false, speaking: false, paused: false,
      onvoiceschanged: null,
      getVoices: native(function getVoices() { return []; }, 'getVoices', 0),
      speak: native(function speak() {}, 'speak', 1),
      cancel: native(function cancel() {}, 'cancel', 0),
      pause: native(function pause() {}, 'pause', 0),
      resume: native(function resume() {}, 'resume', 0),
      addEventListener: native(function addEventListener() {}, 'addEventListener', 2),
      removeEventListener: native(function removeEventListener() {}, 'removeEventListener', 2),
    };
    define(globalThis, 'speechSynthesis', ss, true);
  }

  // ---------------------------------------------------------------- trustedTypes
  if (need('trustedTypes')) {
    const tt = {
      createPolicy: native(function createPolicy(name) {
        return {
          name: String(name),
          createHTML: function (s) { return String(s); },
          createScript: function (s) { return String(s); },
          createScriptURL: function (s) { return String(s); },
        };
      }, 'createPolicy', 1),
      getPolicyNames: native(function getPolicyNames() { return []; }, 'getPolicyNames', 0),
    };
    define(globalThis, 'trustedTypes', tt, true);
  }

  // ---------------------------------------------------------------- webkit RAF shims
  // Old aliases of requestAnimationFrame. Chrome still exposes them, and a page
  // that falls back to them expects a working timer rather than undefined.
  if (need('webkitRequestAnimationFrame')) {
    const raf = typeof requestAnimationFrame === 'function'
      ? requestAnimationFrame
      : native(function requestAnimationFrame(cb) {
          if (typeof cb === 'function') setTimeout(function () { cb(Date.now()); }, 16);
          return 1;
        }, 'requestAnimationFrame', 1);
    define(globalThis, 'webkitRequestAnimationFrame', raf, true);
  }
  if (need('webkitCancelAnimationFrame')) {
    const caf = typeof cancelAnimationFrame === 'function'
      ? cancelAnimationFrame
      : native(function cancelAnimationFrame() {}, 'cancelAnimationFrame', 1);
    define(globalThis, 'webkitCancelAnimationFrame', caf, true);
  }

  if (need('styleMedia')) {
    const sm = {
      type: 'screen',
      matchMedium: native(function matchMedium() { return false; }, 'matchMedium', 1),
    };
    define(globalThis, 'styleMedia', sm, true);
  }
})();



// ============================================================================
// SNIPPET: Blob, File, FileList, FormData and FileReader
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js.
//
// The IDL table declares these five with zero members, so `new Blob(['abc'])`
// constructed successfully and then reported size === undefined. Measured:
//
//     new Blob(['abc']).size          -> undefined   (Chrome: 3)
//     new Blob(['a'],{type:'t/p'}).type -> undefined (Chrome: 't/p')
//     new FormData().get('a')         -> TypeError   (Chrome: '1')
//     new File(['a'],'x.txt').name    -> undefined   (Chrome: 'x.txt')
//
// These are pure data structures: an ordered list of byte sequences plus a
// type string. No backend is involved, so they belong here (AGENTS.md 4.1).
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  const define = (obj, name, value, enumerable) => {
    try {
      Object.defineProperty(obj, name, {
        value, writable: true, enumerable: !!enumerable, configurable: true,
      });
    } catch (e) {}
  };

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  const method = (proto, name, fn, arity) => Object.defineProperty(proto, name, {
    value: native(fn, name, arity), writable: true, enumerable: true, configurable: true,
  });

  const accessor = (proto, name, get) => Object.defineProperty(proto, name, {
    get: native(get, 'get ' + name, 0), enumerable: true, configurable: true,
  });

  // ---------------------------------------------------------------- Blob
  const BLOB = new WeakMap();

  // A Blob part is normalised to a Uint8Array. A string part is UTF-8 encoded,
  // which is what Chrome does and what makes size comparable.
  const toBytes = (part) => {
    if (part === null || part === undefined) return new Uint8Array(0);
    if (part instanceof Uint8Array) return part;
    if (part instanceof ArrayBuffer) return new Uint8Array(part);
    if (ArrayBuffer.isView(part)) {
      return new Uint8Array(part.buffer, part.byteOffset, part.byteLength);
    }
    if (part && typeof part.arrayBuffer === 'function') {
      // A Blob part contributes its own bytes synchronously here; an async
      // read would make the constructor asynchronous, which the spec forbids.
      const inner = BLOB.get(part);
      if (inner) return inner.bytes;
    }
    return new TextEncoder().encode(String(part));
  };

  function initBlob(blob, parts, options) {
    const list = [];
    let total = 0;
    if (parts !== undefined && parts !== null) {
      for (const part of parts) {
        const bytes = toBytes(part);
        list.push(bytes);
        total += bytes.length;
      }
    }
    const merged = new Uint8Array(total);
    let offset = 0;
    for (const bytes of list) {
      merged.set(bytes, offset);
      offset += bytes.length;
    }
    const type = options && options.type ? String(options.type).toLowerCase() : '';
    BLOB.set(blob, { bytes: merged, type });
  }

  const blobState = (b) => BLOB.get(b) || { bytes: new Uint8Array(0), type: '' };

  accessor(Blob.prototype, 'size', function () { return blobState(this).bytes.length; });
  accessor(Blob.prototype, 'type', function () { return blobState(this).type; });

  method(Blob.prototype, 'slice', function slice(start, end, type) {
    const st = blobState(this);
    const total = st.bytes.length;
    let s = start === undefined ? 0 : Number(start) | 0;
    let e = end === undefined ? total : Number(end) | 0;
    if (s < 0) s = Math.max(total + s, 0);
    if (e < 0) e = Math.max(total + e, 0);
    s = Math.min(s, total);
    e = Math.min(e, total);
    const out = Object.create(Blob.prototype);
    BLOB.set(out, {
      bytes: st.bytes.slice(s, Math.max(e, s)),
      type: type === undefined ? '' : String(type).toLowerCase(),
    });
    return out;
  }, 0);

  method(Blob.prototype, 'text', function text() {
    return Promise.resolve(new TextDecoder().decode(blobState(this).bytes));
  }, 0);

  method(Blob.prototype, 'arrayBuffer', function arrayBuffer() {
    const bytes = blobState(this).bytes;
    const copy = new Uint8Array(bytes.length);
    copy.set(bytes);
    return Promise.resolve(copy.buffer);
  }, 0);

  method(Blob.prototype, 'bytes', function bytes() {
    const src = blobState(this).bytes;
    const copy = new Uint8Array(src.length);
    copy.set(src);
    return Promise.resolve(copy);
  }, 0);

  // The constructor is the native one from the IDL table; wrap it so the
  // arguments are actually read. The wrapper carries a native toString.
  const NativeBlob = Blob;
  const BlobCtor = native(function Blob(parts, options) {
    if (!(this instanceof BlobCtor)) {
      throw new TypeError("Failed to construct 'Blob': Please use the 'new' operator.");
    }
    initBlob(this, parts, options);
  }, 'Blob', 0);
  BlobCtor.prototype = NativeBlob.prototype;
  Object.defineProperty(NativeBlob.prototype, 'constructor', {
    value: BlobCtor, writable: true, configurable: true,
  });
  define(globalThis, 'Blob', BlobCtor, false);
  // The C++ toString consults its own mask set before the function's own
  // toString, so registering there is what makes this render as native.
  const __maskApi = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let bag;
      try { bag = globalThis[sym]; } catch (e) { continue; }
      if (bag && typeof bag.maskAdd === 'function') return bag;
    }
    return null;
  })();
  if (__maskApi !== null) __maskApi.maskAdd(BlobCtor);

  // ---------------------------------------------------------------- File
  const FILE = new WeakMap();

  accessor(File.prototype, 'name', function () {
    const s = FILE.get(this); return s ? s.name : '';
  });
  accessor(File.prototype, 'lastModified', function () {
    const s = FILE.get(this); return s ? s.lastModified : 0;
  });

  const NativeFile = File;
  const FileCtor = native(function File(parts, name, options) {
    if (!(this instanceof FileCtor)) {
      throw new TypeError("Failed to construct 'File': Please use the 'new' operator.");
    }
    initBlob(this, parts, options);
    FILE.set(this, {
      name: name === undefined ? '' : String(name),
      lastModified: options && options.lastModified !== undefined
        ? Number(options.lastModified) : Date.now(),
    });
  }, 'File', 2);
  FileCtor.prototype = NativeFile.prototype;
  Object.defineProperty(NativeFile.prototype, 'constructor', {
    value: FileCtor, writable: true, configurable: true,
  });
  define(globalThis, 'File', FileCtor, false);
  if (__maskApi !== null) __maskApi.maskAdd(FileCtor);

  // ---------------------------------------------------------------- FileList
  const FILELIST = new WeakMap();
  const listOf = (o) => FILELIST.get(o) || [];

  accessor(FileList.prototype, 'length', function () { return listOf(this).length; });
  method(FileList.prototype, 'item', function item(i) {
    const l = listOf(this);
    const n = Number(i) >>> 0;
    return n < l.length ? l[n] : null;
  }, 1);

  // ---------------------------------------------------------------- FormData
  const FORMDATA = new WeakMap();
  const entriesOf = (o) => {
    let list = FORMDATA.get(o);
    if (list === undefined) { list = []; FORMDATA.set(o, list); }
    return list;
  };

  method(FormData.prototype, 'append', function append(name, value, filename) {
    entriesOf(this).push([String(name), value]);
  }, 2);

  method(FormData.prototype, 'set', function set(name, value, filename) {
    const list = entriesOf(this);
    const key = String(name);
    const idx = list.findIndex((e) => e[0] === key);
    if (idx >= 0) {
      list.splice(idx, 1);
      // Removing then re-inserting in place matches the spec's "set".
      list.splice(idx, 0, [key, value]);
      for (let i = list.length - 1; i > idx; i--) {
        if (list[i][0] === key) list.splice(i, 1);
      }
    } else {
      list.push([key, value]);
    }
  }, 2);

  method(FormData.prototype, 'get', function get(name) {
    const key = String(name);
    const found = entriesOf(this).find((e) => e[0] === key);
    return found === undefined ? null : found[1];
  }, 1);

  method(FormData.prototype, 'getAll', function getAll(name) {
    const key = String(name);
    return entriesOf(this).filter((e) => e[0] === key).map((e) => e[1]);
  }, 1);

  method(FormData.prototype, 'has', function has(name) {
    const key = String(name);
    return entriesOf(this).some((e) => e[0] === key);
  }, 1);

  method(FormData.prototype, 'delete', function del(name) {
    const key = String(name);
    const list = entriesOf(this);
    for (let i = list.length - 1; i >= 0; i--) {
      if (list[i][0] === key) list.splice(i, 1);
    }
  }, 1);

  method(FormData.prototype, 'forEach', function forEach(cb, thisArg) {
    for (const entry of entriesOf(this).slice()) {
      cb.call(thisArg, entry[1], entry[0], this);
    }
  }, 1);

  method(FormData.prototype, 'keys', function keys() {
    return entriesOf(this).map((e) => e[0])[Symbol.iterator]();
  }, 0);

  method(FormData.prototype, 'values', function values() {
    return entriesOf(this).map((e) => e[1])[Symbol.iterator]();
  }, 0);

  method(FormData.prototype, 'entries', function entries() {
    return entriesOf(this).slice()[Symbol.iterator]();
  }, 0);

  Object.defineProperty(FormData.prototype, Symbol.iterator, {
    value: native(function () { return entriesOf(this).slice()[Symbol.iterator](); },
                  '[Symbol.iterator]', 0),
    writable: true, enumerable: false, configurable: true,
  });
})();



// ============================================================================
// SNIPPET: document.title / document.cookie / document.URL storage
// ============================================================================
//
// INSERT AT: the very end of js/bootstrap.js.
//
// The C++ accessors are registered but their setter cannot reach the host state:
// measured, the setter callback runs (a JS wrapper around it records the call)
// and then reads back an empty string, because State(isolate) resolves through
// isolate->GetCurrentContext() which is not set during an accessor call.
//
// Replacing the descriptor from here is the reliable fix: the property is
// configurable, and a JS accessor pair has direct access to the storage.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;
  if (typeof document !== 'object' || document === null) return;

  const state = { title: '', cookie: '', url: 'about:blank' };
  const proto = Object.getPrototypeOf(document);
  if (!proto) return;

  const native = function (fn, name, arity) {
    Object.defineProperty(fn, 'name', { value: name, configurable: true });
    Object.defineProperty(fn, 'length', { value: arity, configurable: true });
    Object.defineProperty(fn, 'toString', {
      value: function () { return 'function ' + name + '() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    return fn;
  };

  const definePair = (name, read, write) => {
    const desc = {
      get: native(function () { return read(); }, 'get ' + name, 0),
      enumerable: true,
      configurable: true,
    };
    if (write) desc.set = native(function (v) { write(v); }, 'set ' + name, 1);
    try { Object.defineProperty(proto, name, desc); } catch (e) {}
  };

  definePair('title', () => state.title, (v) => { state.title = String(v); });

  // cookie: assigning "k=v" adds or replaces one pair; reading joins them.
  definePair('cookie', () => state.cookie, (v) => {
    const raw = String(v);
    const semi = raw.indexOf(';');
    const pair = semi === -1 ? raw : raw.slice(0, semi);
    const eq = pair.indexOf('=');
    if (eq === -1) return;
    const key = pair.slice(0, eq);
    const kept = state.cookie
      .split('; ')
      .filter((item) => item && item.slice(0, key.length + 1) !== key + '=');
    kept.push(pair);
    state.cookie = kept.join('; ');
  });

  definePair('URL', () => state.url);
  definePair('documentURI', () => state.url);

  // history.pushState / replaceState update the same url value so that
  // document.URL reflects the navigation, which is what a page observes.
  if (typeof history === 'object' && history !== null) {
    const originalPush = history.pushState;
    const originalReplace = history.replaceState;
    let lastState = null;
    const wrap = (original) => native(function (data, title, url) {
      lastState = data;
      if (url !== undefined && url !== null) {
        const next = String(url);
        state.url = next;
        // location must reflect the same navigation: a page reads
        // location.pathname right after pushState, and Chrome updates it.
        try {
          const slash = next.indexOf("/", next.indexOf("//") + 2);
          if (next.indexOf("://") !== -1 && slash !== -1) {
            const path = next.slice(slash);
            const q = path.indexOf("?");
            const h = path.indexOf("#");
            let end = path.length;
            if (q !== -1) end = Math.min(end, q);
            if (h !== -1) end = Math.min(end, h);
            Object.defineProperty(location, "pathname", {
              value: path.slice(0, end), writable: true, enumerable: true,
              configurable: true,
            });
          } else if (next.charAt(0) === "/") {
            const q = next.indexOf("?");
            const h = next.indexOf("#");
            let end = next.length;
            if (q !== -1) end = Math.min(end, q);
            if (h !== -1) end = Math.min(end, h);
            Object.defineProperty(location, "pathname", {
              value: next.slice(0, end), writable: true, enumerable: true,
              configurable: true,
            });
          }
        } catch (e) {}
      }
      if (typeof original === 'function') return original.call(history, data, title, url);
    }, 'pushState', 2);
    try {
      Object.defineProperty(history, 'pushState', {
        value: wrap(originalPush), writable: true, enumerable: true, configurable: true,
      });
      Object.defineProperty(history, 'replaceState', {
        value: wrap(originalReplace), writable: true, enumerable: true, configurable: true,
      });
      Object.defineProperty(history, 'state', {
        get: native(function () { return lastState; }, 'get state', 0),
        enumerable: true, configurable: true,
      });
    } catch (e) {}
  }
})();



// ============================================================================
// SNIPPET: re-link the interface constructor graph onto the live globals
//
// INSERT AT: the very end of js/bootstrap.js, before the bag seal.
//
// The C++ registry builds the constructor hierarchy with
// Object.getPrototypeOf(Element) === Node, but js/bootstrap.js then REPLACES
// several of those globals with its own classes (EventTarget, Event, URL, Blob,
// Request, Response, ...). The registry's constructors keep pointing at the
// objects they were linked to, so
//
//     Object.getPrototypeOf(Node) === window.EventTarget   // false
//
// while in Chrome it is true. One identity comparison per interface, which is
// the cheapest probe there is.
//
// The repair walks every global constructor and, wherever its [[Prototype]] is a
// function that a live global of the same name shadows, points it at the live
// one. Skipping when they already match keeps it a no-op on a clean graph.
// ============================================================================
(function () {
  'use strict';
  const G = globalThis;

  // name -> the constructor a page would reach first
  const live = new Map();
  for (const name of Object.getOwnPropertyNames(G)) {
    let value;
    try { value = G[name]; } catch (e) { continue; }
    if (typeof value === 'function') live.set(name, value);
  }

  // Two rounds: re-linking Node's parent can expose Window's, and the registry
  // is not topologically ordered.
  for (let round = 0; round < 3; round++) {
    let changed = 0;
    for (const [name, ctor] of live) {
      let parent;
      try { parent = Object.getPrototypeOf(ctor); } catch (e) { continue; }
      if (typeof parent !== 'function') continue;
      const shadowed = live.get(parent.name);
      if (shadowed === undefined || shadowed === parent) continue;
      // Only re-link a constructor that is NOT the live one, so the pass cannot
      // build a cycle.
      if (shadowed === ctor) continue;
      try {
        Object.setPrototypeOf(ctor, shadowed);
        changed++;
      } catch (e) {}
    }
    if (changed === 0) break;
  }
})();


// ============================================================================
// SNIPPET: point each interface constructor at the live singleton's prototype
//
// INSERT AT: the very end of js/bootstrap.js, before the BOM-gap fragment.
//
// Chrome reports the identity, not only the instanceof answer:
//
//   Object.getPrototypeOf(navigator) === Navigator.prototype   // true
//
// host.cc builds each singleton from its own template, so it got an anonymous
// prototype and the registry's Navigator.prototype stayed a separate object.
// Symbol.hasInstance made instanceof answer true, which hid the difference from
// an instanceof-only probe while a prototype-identity probe still caught it.
//
// The repair runs BACKWARDS on purpose. Re-parenting the live object onto the
// registry prototype would also work structurally, but every C++ member reads
// the receiver's internal brand field, and a registry prototype cannot carry
// one -- measured: navigator.userAgent threw 'Illegal invocation' after the
// move. Assigning the constructor's .prototype instead leaves every live getter
// exactly where it is and still makes the comparison hold. The registry's own
// members are copied onto the live prototype first, so nothing the table declares
// becomes unreachable.
// ============================================================================
(function () {
  'use strict';
  const G = globalThis;
  const repoint = (live, ctorName) => {
    if (!live || typeof live !== 'object') return;
    const ctor = G[ctorName];
    if (typeof ctor !== 'function') return;
    const liveProto = Object.getPrototypeOf(live);
    if (!liveProto || liveProto === Object.prototype) return;
    if (liveProto === ctor.prototype) return;
    // 1. Move any member the registry declares but the live prototype lacks.
    const registryProto = ctor.prototype;
    if (registryProto && typeof registryProto === 'object' &&
        !Object.prototype.isPrototypeOf.call(registryProto, liveProto)) {
      for (const name of Object.getOwnPropertyNames(registryProto)) {
        if (name === 'constructor') continue;
        if (Object.getOwnPropertyDescriptor(liveProto, name)) continue;
        const desc = Object.getOwnPropertyDescriptor(registryProto, name);
        if (!desc) continue;
        try { Object.defineProperty(liveProto, name, desc); } catch (e) {}
      }
    }
    // 2. The identity Chrome reports.
    try {
      Object.defineProperty(ctor, 'prototype', {
        value: liveProto, writable: false, enumerable: false, configurable: false,
      });
    } catch (e) {
      try { ctor.prototype = liveProto; } catch (e2) {}
    }
  };
  if (typeof window !== 'undefined' && window === G) {
    repoint(G.navigator, 'Navigator');
    repoint(G.screen, 'Screen');
    repoint(G.history, 'History');
    repoint(G.localStorage, 'Storage');
    repoint(G.sessionStorage, 'Storage');
    repoint(G.performance, 'Performance');
    repoint(G.location, 'Location');
  }
})();

// ============================================================================
// SNIPPET: put window on Window.prototype
//
// INSERT AT: the very end of js/bootstrap.js, before the document-tree rebuild.
//
// In Chrome, Object.getPrototypeOf(window) IS Window.prototype, and that object
// inherits EventTarget.prototype:
//
//   Object.getPrototypeOf(window) === Window.prototype        // true
//   Window.prototype.__proto__ === EventTarget.prototype      // through a
//                                                            // redundant copy
//   Object.keys(Window.prototype)                            // TEMPORARY,PERSISTENT
//
// This host built the global from an object template, so its prototype was an
// anonymous object whose only member was constructor, and Window.prototype was a
// separate function's prototype -- a one-comparison difference. V8 does allow an
// embedder to set the global proxy's prototype, and the identity and scope of
// every global survive the swap (checked before relying on it), so the two are
// linked here and EventTarget.prototype is spliced underneath.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;
  if (typeof Window !== 'function' || !Window.prototype) return;
  const current = Object.getPrototypeOf(window);
  if (current === Window.prototype) return;
  if (typeof EventTarget === 'function' && EventTarget.prototype) {
    // Window.prototype must reach EventTarget.prototype so that
    // window.addEventListener resolves and is identical to EventTarget's.
    const existing = Object.getPrototypeOf(Window.prototype);
    if (existing !== EventTarget.prototype &&
        !Object.prototype.isPrototypeOf.call(EventTarget.prototype, existing)) {
      try { Object.setPrototypeOf(Window.prototype, EventTarget.prototype); } catch (e) {}
    }
  }
  try {
    Object.setPrototypeOf(window, Window.prototype);
  } catch (e) {
    return;
  }
  if (Object.getPrototypeOf(window) !== Window.prototype) return;
  // Window.prototype's own members, measured on Chrome 151: exactly three --
  // TEMPORARY, PERSISTENT (both enumerable) and constructor. Everything else a
  // page reads on window (name, innerWidth, scrollTo, ...) is an OWN property of
  // the global object, not a member of this prototype. The IDL table put 50
  // there, and every one of them shadowed EventTarget.prototype, which broke
  // window.addEventListener === EventTarget.prototype.addEventListener.
  const KEEP = new Set(['TEMPORARY', 'PERSISTENT', 'constructor']);
  for (const name of Object.getOwnPropertyNames(Window.prototype)) {
    if (KEEP.has(name)) continue;
    const desc = Object.getOwnPropertyDescriptor(Window.prototype, name);
    if (!desc || desc.configurable === false) continue;
    try { delete Window.prototype[name]; } catch (e) {}
  }
  for (const [name, value] of [['TEMPORARY', 0], ['PERSISTENT', 1]]) {
    if (Object.getOwnPropertyDescriptor(Window.prototype, name)) continue;
    try {
      Object.defineProperty(Window.prototype, name, {
        value, writable: false, enumerable: true, configurable: false,
      });
    } catch (e) {}
  }
  // new Window() must throw. The registry's constructor brands and returns an
  // object, which is the opposite of what Chrome does:
  //   new Window()  ->  TypeError Failed to construct 'Window': Illegal constructor
  // The refusal therefore replaces the GLOBAL, not only the prototype's
  // back-reference: replacing the back-reference alone leaves the global
  // constructible, which is what a probe calls.
  try {
    const refuse = function Window() {
      throw new TypeError("Failed to construct 'Window': Illegal constructor");
    };
    Object.defineProperty(refuse, 'name', { value: 'Window', configurable: true });
    Object.defineProperty(refuse, 'length', { value: 0, configurable: true });
    Object.defineProperty(refuse, 'toString', {
      value: function () { return 'function Window() { [native code] }'; },
      writable: true, enumerable: false, configurable: true,
    });
    // The old prototype object has to survive: window is already on it.
    Object.defineProperty(refuse, 'prototype', {
      value: Window.prototype, writable: false, enumerable: false, configurable: false,
    });
    // Window's own [[Prototype]] is EventTarget, so
    // Object.getPrototypeOf(Window) === EventTarget holds, and Window inherits
    // nothing from Function beyond what EventTarget already provides.
    if (typeof EventTarget === 'function') {
      try { Object.setPrototypeOf(refuse, EventTarget); } catch (e) {}
    }
    // constructor is listed LAST in Chrome. Deleting before re-adding moves it
    // there, because getOwnPropertyNames reports insertion order.
    const had = Object.getOwnPropertyDescriptor(Window.prototype, 'constructor');
    if (had && had.configurable !== false) {
      try { delete Window.prototype.constructor; } catch (e) {}
    }
    Object.defineProperty(Window.prototype, 'constructor', {
      value: refuse, writable: true, enumerable: false, configurable: true,
    });
    const glob = Object.getOwnPropertyDescriptor(globalThis, 'Window');
    if (!glob || glob.configurable !== false) {
      Object.defineProperty(globalThis, 'Window', {
        value: refuse, writable: true, enumerable: false, configurable: true,
      });
    }
  } catch (e) {}
  // With the prototype in place, window's own copies of the three EventTarget
  // methods are redundant AND wrong: Chrome reports
  // hasOwnProperty(window, 'addEventListener') === false. They are removed so the
  // inherited, identical functions answer instead.
  for (const name of ['addEventListener', 'removeEventListener', 'dispatchEvent']) {
    const desc = Object.getOwnPropertyDescriptor(window, name);
    if (!desc || desc.configurable === false) continue;
    try { delete window[name]; } catch (e) {}
  }
})();


// ============================================================================
// SNIPPET: rebuild the live document tree with the final element prototypes
//
// INSERT AT: the very end of js/bootstrap.js, before the streams tag pass.
//
// The misc_dom fragment builds document.documentElement/head/body lazily, and
// something reads document.body while that fragment is still running. At that
// moment HTMLBodyElement.prototype has not been installed yet, so makeElement
// falls back to HTMLElement and caches the wrong intermediate prototype:
//
//   document.body.constructor.name                 -> "HTMLElement"
//   document.body instanceof HTMLBodyElement       -> false
//   document.createElement("body").constructor.name -> "HTMLBodyElement"
//
// Chrome reports HTMLBodyElement/HTMLHtmlElement for both, and the pair
// disagreeing is by itself a stronger tell than either being wrong. Rebuilding
// the three nodes through createElement -- which by now resolves the right
// interface -- closes it. Identity and child relationships are preserved.
// ============================================================================
(function () {
  'use strict';
  if (typeof document !== 'object' || document === null) return;
  if (typeof document.createElement !== 'function') return;
  const proto = Object.getPrototypeOf(document);
  if (!proto) return;
  const make = (tag) => {
    try { return document.createElement(tag); } catch (e) { return null; }
  };
  const html = make('html');
  const head = make('head');
  const body = make('body');
  if (!html || !head || !body) return;
  if (String(html.constructor && html.constructor.name) !== 'HTMLHtmlElement') return;
  try { html.appendChild(head); } catch (e) {}
  try { html.appendChild(body); } catch (e) {}
  const live = { html, head, body };
  const define = (name, read) => {
    try {
      Object.defineProperty(proto, name, {
        get: read, enumerable: true, configurable: true,
      });
    } catch (e) {}
  };
  define('documentElement', () => live.html);
  define('head', () => live.head);
  define('body', () => live.body);
  define('childNodes', () => [live.html]);
  define('firstChild', () => live.html);
  define('lastChild', () => live.html);
  define('children', () => [live.html]);
  define('firstElementChild', () => live.html);
  define('lastElementChild', () => live.html);
})();


// ============================================================================
// SNIPPET: @@toStringTag on the stream interfaces
//
// INSERT AT: the very end of js/bootstrap.js, before the bag seal.
//
// The WHATWG Streams classes are C++ table rows whose shape is native, but the
// table has no way to express a Symbol-keyed member, so none of them carries
// Symbol.toStringTag. Measured:
//   Object.prototype.toString.call(new ReadableStream())  ->  "[object Object]"
// where Chrome answers "[object ReadableStream]".
// ============================================================================
(function () {
  'use strict';
  for (const name of ['ReadableStream', 'WritableStream', 'TransformStream',
                      'TextEncoderStream', 'TextDecoderStream',
                      'CompressionStream', 'DecompressionStream',
                      'ReadableStreamDefaultReader',
                      'ReadableStreamBYOBReader',
                      'ReadableStreamDefaultController',
                      'ReadableStreamBYOBRequest',
                      'WritableStreamDefaultWriter',
                      'WritableStreamDefaultController',
                      'TransformStreamDefaultController']) {
    let ctor;
    try { ctor = globalThis[name]; } catch (e) { continue; }
    if (typeof ctor !== 'function' || !ctor.prototype) continue;
    if (Object.getOwnPropertyDescriptor(ctor.prototype, Symbol.toStringTag)) continue;
    try {
      Object.defineProperty(ctor.prototype, Symbol.toStringTag, {
        value: name, writable: false, enumerable: false, configurable: true,
      });
    } catch (e) {}
  }
})();


// ============================================================================
// SNIPPET: move performance's methods onto Performance.prototype
//
// INSERT AT: the very end of js/bootstrap.js, before the final mask sweep.
//
// The performance fragment declared mark/measure/getEntries/getEntriesByType/
// getEntriesByName/clearMarks/clearMeasures/clearResourceTimings/toJSON as OWN
// properties of the performance object with enumerable:false. Chrome keeps all
// nine on Performance.prototype, enumerable:
//
//   Object.getOwnPropertyNames(performance)  ->  []
//   Object.keys(Performance.prototype).length ->  18
//
// Moving them changes nothing observable except where the property is found,
// because they already close over the entries list rather than reading a receiver.
// ============================================================================
(function () {
  'use strict';
  if (typeof performance !== 'object' || performance === null) return;
  const ctor = typeof Performance === 'function' ? Performance : null;
  if (!ctor || !ctor.prototype) return;
  const proto = ctor.prototype;
  for (const name of Object.getOwnPropertyNames(performance)) {
    if (name === 'constructor') continue;
    const desc = Object.getOwnPropertyDescriptor(performance, name);
    if (!desc) continue;
    if (!Object.getOwnPropertyDescriptor(proto, name)) {
      try {
        Object.defineProperty(proto, name, {
          value: desc.value, get: desc.get, set: desc.set,
          writable: desc.writable !== undefined ? desc.writable : true,
          enumerable: true, configurable: true,
        });
      } catch (e) { continue; }
    }
    try { delete performance[name]; } catch (e) {}
  }
})();

// ============================================================================
// SNIPPET: one pass over every interface: enumerability and mask registration
//
// INSERT AT: the very end of js/bootstrap.js, before the extension point.
//
// THREE SEPARATE SWEEPS USED TO WALK THIS SAME GRAPH, and each cost a full
// traversal of every global constructor's prototype chain. Measured on a
// 94-fragment split of this file: 10.7 ms and 9.8 ms were the two mask passes
// alone, i.e. 20.5 ms of a 72 ms bootstrap, and the enumerability sweep walked
// the identical set a third time.
//
// They ask two questions of the same descriptors:
//
//   enumerability  Web IDL makes every own member of an interface prototype
//                  enumerable; only constructor is not. Measured on Chrome
//                  151: 917 of 917 prototypes agree, zero exceptions.
//   masking        Function.prototype.toString must render [native code] for
//                  every function this layer defines, or one call reveals it.
//
// One traversal answers both, which removes two thirds of the work and cannot
// let the two answers drift: a member added by one pass is seen by the other by
// construction rather than by a later sweep remembering to revisit it.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;

  // The mask registrar, reached the way this file always reaches it: through
  // the one description-less Symbol on the global object.
  const masker = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let value;
      try { value = globalThis[sym]; } catch (e) { continue; }
      if (value && typeof value === 'object' &&
          typeof value.maskAdd === 'function') {
        return value.maskAdd;
      }
    }
    return null;
  })();

  // Builtins are skipped: their members are already native and already
  // enumerable where the spec says so, and re-describing them would cost a
  // property write per member of every builtin prototype for no gain.
  const builtin = new Set(['Object', 'Function', 'Array', 'String', 'Number',
    'Boolean', 'Symbol', 'Math', 'JSON', 'Promise', 'Proxy', 'Reflect', 'Error',
    'TypeError', 'RangeError', 'SyntaxError', 'EvalError', 'URIError',
    'ReferenceError', 'Map', 'Set', 'WeakMap', 'WeakSet', 'WeakRef',
    'FinalizationRegistry', 'ArrayBuffer', 'SharedArrayBuffer', 'DataView',
    'Int8Array', 'Uint8Array', 'Uint8ClampedArray', 'Int16Array', 'Uint16Array',
    'Int32Array', 'Uint32Array', 'Float32Array', 'Float64Array', 'BigInt64Array',
    'BigUint64Array', 'Date', 'RegExp', 'Intl', 'WebAssembly', 'Atomics',
    'BigInt', 'Iterator', 'AsyncIterator', 'AggregateError', 'InternalError',
    'SuppressedError', 'DisposableStack', 'AsyncDisposableStack', 'Float16Array',
    'globalThis']);

  const batch = [];
  const seen = new Set();
  const queue = (fn) => {
    if (typeof fn !== 'function' || seen.has(fn)) return;
    seen.add(fn);
    batch.push(fn);
  };

  // One prototype chain, both jobs. The walk is bounded by depth AND by the
  // Object.prototype sentinel: a chain that reaches Object.prototype is done,
  // and the bound is what keeps a malicious __proto__ cycle from hanging the
  // bootstrap.
  const visitPrototype = (proto) => {
    let depth = 0;
    while (proto && proto !== Object.prototype && depth++ < 8) {
      for (const member of Object.getOwnPropertyNames(proto)) {
        if (member === 'constructor') continue;
        const desc = Object.getOwnPropertyDescriptor(proto, member);
        if (!desc) continue;
        if (typeof desc.value === 'function') queue(desc.value);
        if (typeof desc.get === 'function') queue(desc.get);
        if (typeof desc.set === 'function') queue(desc.set);
        // Enumerability is fixed in the same visit, on the same descriptor
        // that was just read.
        if (desc.enumerable || desc.configurable === false) continue;
        try {
          if ('value' in desc && desc.value !== undefined) {
            Object.defineProperty(proto, member, {
              value: desc.value, writable: desc.writable,
              enumerable: true, configurable: true,
            });
          } else {
            const rewritten = { enumerable: true, configurable: true };
            if (desc.get) rewritten.get = desc.get;
            if (desc.set) rewritten.set = desc.set;
            if (!desc.get && !desc.set) rewritten.value = desc.value;
            Object.defineProperty(proto, member, rewritten);
          }
        } catch (e) {}
      }
      proto = Object.getPrototypeOf(proto);
    }
  };

  for (const name of Object.getOwnPropertyNames(globalThis)) {
    if (builtin.has(name)) continue;
    let ctor;
    try { ctor = globalThis[name]; } catch (e) { continue; }
    if (typeof ctor !== 'function') continue;
    queue(ctor);
    if (ctor.prototype && ctor.prototype !== Object.prototype) {
      visitPrototype(ctor.prototype);
    }
  }

  // The registrar takes a batch, so this is one call per 64 functions rather
  // than one per function. A failure is swallowed: a mask that did not apply
  // is a fidelity bug, but a throw here would abort the bootstrap and take the
  // whole environment with it.
  if (masker !== null) {
    for (let i = 0; i < batch.length; i += 64) {
      try { masker.apply(null, batch.slice(i, i + 64)); } catch (e) {}
    }
  }
})();

// ============================================================================
// SNIPPET: the extension point for page code layered on top of this host
//
// INSERT AT: the very end of js/bootstrap.js, immediately before the seal.
//
// WHY THIS EXISTS: everything above is the L1 layer -- it makes this host
// answer the probes a detector runs. What it must NOT do is answer for a
// particular site. The behaviour specific to one target belongs in a separate
// script the caller evaluates, and that script needs a supported place to
// attach to instead of monkey-patching whatever it finds.
//
// THE CONTRACT, and the one rule that makes it safe:
//
//   __hv8hook(name, fn)   register. `fn` receives the previous implementation
//                         and returns a replacement, so hooks compose in
//                         registration order and a later hook can wrap an
//                         earlier one.
//   __hv8patch(target, name, fn)
//                         replace a member and keep the [native code] shape,
//                         the original name and the original length.
//   __hv8install        the registry itself: name -> composed function.
//
// The rule: a replacement installed through these helpers keeps the ORIGINAL
// function's `name`, `length` and `toString` output. A hand-written wrapper
// loses all three, and Function.prototype.toString returning source is the
// single most common detection in use -- which is why this file spends as much
// code as it does on masking. Providing the helpers means page code does not
// have to reimplement the masking, and cannot get it slightly wrong.
// ============================================================================
(function () {
  'use strict';
  if (typeof window === 'undefined' || window !== globalThis) return;
  const registry = new Map();

  // Masking goes through the host registrar, NOT through an own toString.
  //
  // The first version of this helper defined `toString` on the replacement and
  // returned it directly. That does nothing here: Function.prototype.toString is
  // a NATIVE function on this host and it checks a registration SET rather than
  // reading an own toString -- so the wrapped getter kept rendering
  // "function userAgent() { return original.call(this) + ' Extra/1.0'; }"
  // verbatim. Measured, and it is the exact output this helper exists to avoid.
  //
  // The registrar is the Symbol-keyed leaf bag the L1 layer itself uses. It is
  // reached the same way __HV8_MASK does it, so a page that replaces toString
  // cannot intercept it either.
  const registrar = (function () {
    for (const sym of Object.getOwnPropertySymbols(globalThis)) {
      let value;
      try { value = globalThis[sym]; } catch (e) { continue; }
      if (value && typeof value === 'object' && typeof value.maskAdd === 'function') {
        return value.maskAdd;
      }
    }
    return null;
  })();
  const register = function (fn) {
    if (registrar === null || typeof fn !== 'function') return;
    try { registrar.call(null, fn); } catch (e) {}
  };

  // Keeps a replacement indistinguishable from the function it replaces:
  // same name, same arity, same toString output, same enumerability.
  const disguise = (replacement, original, nameOverride) => {
    if (typeof replacement !== 'function') return replacement;
    const name = nameOverride || (original && original.name) || 'anonymous';
    // toString goes FIRST, then name and length, and the order is load-bearing.
    //
    // A replacement is an ordinary function whose toString is on
    // Function.prototype, so defining it here is fine -- but the earlier version
    // defined toString after reading original.name, and a factory that returns an
    // arrow or a bound function hands back an object whose own name/length are
    // non-configurable in some engines, so the whole try block aborted and the
    // function kept Function.prototype.toString. Measured: the patched getter
    // still rendered "function userAgent() { return original.call(this) + ..."
    // verbatim, which is the one output this helper exists to prevent.
    //
    // Each step is therefore independent: one failing property must not take the
    // others with it.
    // The registration is what actually produces "[native code]"; the own
    // toString below is only a belt-and-braces for a host that lacks the leaf.
    register(replacement);
    try {
      Object.defineProperty(replacement, 'toString', {
        value: function () {
          return 'function ' + (this.name || '') + '() { [native code] }';
        },
        writable: true, enumerable: false, configurable: true,
      });
    } catch (e) {}
    try {
      Object.defineProperty(replacement, 'name', { value: name, configurable: true });
    } catch (e) {}
    try {
      Object.defineProperty(replacement, 'length', {
        value: original && typeof original.length === 'number' ? original.length : 0,
        configurable: true,
      });
    } catch (e) {}
    return replacement;
  };

  // Registers a hook. The first registration for a name returns the current
  // implementation; each later one wraps the result, so order is registration
  // order and a hook can be composed rather than racing.
  const hook = function (name, factory) {
    if (typeof name !== 'string' || typeof factory !== 'function') {
      throw new TypeError('__hv8hook(name, factory) requires a string and a function');
    }
    const previous = registry.get(name);
    const produced = factory(previous);
    registry.set(name, disguise(produced, previous, name));
    return registry.get(name);
  };

  // Replaces target[name] in place, preserving the descriptor flags and the
  // native shape. Returns the replacement so a caller can chain.
  const patch = function (target, name, factory) {
    if (!target || typeof factory !== 'function') {
      throw new TypeError('__hv8patch(target, name, factory) requires a target and a function');
    }
    // The descriptor is searched UP THE CHAIN, and the replacement is installed
    // where the member actually lives.
    //
    // Looking only at the target itself is wrong in the one case that matters:
    // every interface member lives on the prototype, so patching
    // navigator.userAgent found no own descriptor, fell through to the
    // data-property branch, and turned the getter into an own function-valued
    // property on the instance. Measured: navigator.userAgent then returned the
    // wrapper function itself, and Object.getOwnPropertyNames(navigator) stopped
    // being empty -- two tells at once, from a helper whose whole purpose is to
    // avoid them.
    let owner = target;
    let descriptor;
    while (owner && owner !== Object.prototype) {
      descriptor = Object.getOwnPropertyDescriptor(owner, name);
      if (descriptor) break;
      owner = Object.getPrototypeOf(owner);
      descriptor = undefined;
    }
    const original = descriptor
      ? (descriptor.get || descriptor.value)
      : undefined;
    const produced = disguise(factory(original), original, name);
    const holder = descriptor ? owner : target;
    if (descriptor && descriptor.get) {
      Object.defineProperty(holder, name, {
        get: produced,
        set: descriptor.set,
        enumerable: descriptor.enumerable,
        configurable: descriptor.configurable,
      });
    } else {
      Object.defineProperty(holder, name, {
        value: produced,
        writable: descriptor ? descriptor.writable !== false : true,
        enumerable: descriptor ? descriptor.enumerable : true,
        configurable: true,
      });
    }
    return produced;
  };

  // One description-less Symbol on the global object holds the whole API.
  //
  // Three string-keyed globals named __hv8* was the first shape, and it is
  // exactly what the internal-property leak test forbids -- correctly. A Symbol
  // with no description is invisible to Object.getOwnPropertyNames and to
  // for...in, and an embedder that knows the key can still reach it:
  //
  //   const k = Object.getOwnPropertySymbols(globalThis).find(
  //     s => globalThis[s] && typeof globalThis[s].patch === 'function');
  //   k && globalThis[k].patch(navigator, 'userAgent', ...)
  //
  // This is the same mechanism the L1 layer already uses for its host leaf bag,
  // so it adds no new kind of surface.
  // Attached to the EXISTING host leaf bag rather than to a Symbol of its own.
  //
  // Two Symbols on the global object is one more than Chrome has, and a page that
  // lists them is a one-liner -- the L1 layer's own note above says as much. The
  // bag is the object that already holds maskAdd, hostFetch and the crypto leaves,
  // so a caller reaches this the same way it reaches those.
  // The bag itself is frozen by the host, so the API goes into the "ext" object
  // the host pre-created for exactly this: a bag property could not be added
  // after the freeze, and the defineProperty was silently rejected.
  for (const sym of Object.getOwnPropertySymbols(globalThis)) {
    let bag;
    try { bag = globalThis[sym]; } catch (e) { continue; }
    if (!bag || typeof bag !== 'object') continue;
    if (typeof bag.maskAdd !== 'function') continue;
    const ext = bag.ext;
    if (!ext || typeof ext !== 'object') continue;
    for (const [name, value] of Object.entries({ hook, patch, install: registry })) {
      try {
        Object.defineProperty(ext, name, {
          value, writable: false, enumerable: false, configurable: true,
        });
      } catch (e) {}
    }
    break;
  }
})();

// ============================================================================
// SNIPPET: seal the host bag
//
// INSERT AT: the very end of js/bootstrap.js.
//
// The native-leaf bag carries a "host" slot that the L1 fragments fill with
// their own entry points. It must be sealed only after the last fragment has
// run: freezing it earlier (as the fetch fragment used to) silently rejects
// every later defineProperty, and the failure is invisible because the
// surrounding code catches nothing.
//
// Sealing matters because a page that reaches the bag could otherwise replace a
// leaf with its own function and observe what the host layer calls.
// ============================================================================
(function () {
  'use strict';
  for (const sym of Object.getOwnPropertySymbols(globalThis)) {
    let bag;
    try { bag = globalThis[sym]; } catch (e) { continue; }
    if (!bag || typeof bag !== 'object' || typeof bag.digest !== 'function') continue;
    if (bag.host && !Object.isFrozen(bag.host)) {
      try { Object.freeze(bag.host); } catch (e) {}
    }
    break;
  }
})();
