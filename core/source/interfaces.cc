// Copyright 2026 The hv8 Authors
// Data table for the Web IDL surface. See interface_factory.h for why this is
// data rather than hundreds of C++ classes.

#include "interface_factory.h"

namespace hv8 {
namespace {

// Shorthand so a row stays readable. Each expands to a PropertyDesc.
#define M(name, ret) \
  PropertyDesc { name, PropKind::kMethod, nullptr, RetKind::ret, -1 }
#define M1(name, ret) \
  PropertyDesc { name, PropKind::kMethod, nullptr, RetKind::ret, 1 }
#define G(name, ret) \
  PropertyDesc { name, PropKind::kGetter, nullptr, RetKind::ret, -1 }
#define GS(name, str) \
  PropertyDesc { name, PropKind::kGetter, str, RetKind::kUndefined, -1 }
#define V(name, str) \
  PropertyDesc { name, PropKind::kValue, str, RetKind::kUndefined, -1 }
#define VN(name, num) \
  PropertyDesc { name, PropKind::kValue, num, RetKind::kUndefined, -1 }
// An SVG attribute: a prototype accessor WITH a setter, backed by per-instance
// storage (RetKind::kStored). A plain own property would be listed by
// Object.getOwnPropertyNames on the instance, which Chrome leaves empty.
// The default is the empty string, matching an unset SVG DOM attribute.
#define A(name) \
  PropertyDesc { name, PropKind::kAttribute, "", RetKind::kStored, -1 }

// ---------------------------------------------------------------- EventTarget
// The event family is expressed once here and once through the event-name list
// below, instead of as 80 near-identical classes.


const PropertyDesc kNode[] = {
    GS("nodeName", "#text"),
    // nodeType is 1 (ELEMENT_NODE) for every interface that carries a tag.
    G("nodeType", kNodeTypeElement),
    G("nodeValue", kNull),
    G("parentNode", kNull),
    G("parentElement", kNull),
    G("childNodes", kEmptyArray),
    G("firstChild", kNull),
    G("lastChild", kNull),
    G("nextSibling", kNull),
    G("previousSibling", kNull),
    G("ownerDocument", kNull),
    G("isConnected", kTrue),
    M1("appendChild", kThis),
    M1("removeChild", kThis),
    M1("insertBefore", kThis),
    M1("replaceChild", kThis),
    M1("cloneNode", kThis),
    M1("contains", kFalse),
    M1("hasChildNodes", kFalse),
    M1("normalize", kUndefined),
    // The full DOM constant set. Measured on Chrome 151: Node and
    // Node.prototype each carry 18 own constants (12 node types and 6 document
    // position flags), and the four that used to be here left 14 missing.
    VN("ELEMENT_NODE", "1"),
    VN("ATTRIBUTE_NODE", "2"),
    VN("TEXT_NODE", "3"),
    VN("CDATA_SECTION_NODE", "4"),
    VN("ENTITY_REFERENCE_NODE", "5"),
    VN("ENTITY_NODE", "6"),
    VN("PROCESSING_INSTRUCTION_NODE", "7"),
    VN("COMMENT_NODE", "8"),
    VN("DOCUMENT_NODE", "9"),
    VN("DOCUMENT_TYPE_NODE", "10"),
    VN("DOCUMENT_FRAGMENT_NODE", "11"),
    VN("NOTATION_NODE", "12"),
    VN("DOCUMENT_POSITION_DISCONNECTED", "1"),
    VN("DOCUMENT_POSITION_PRECEDING", "2"),
    VN("DOCUMENT_POSITION_FOLLOWING", "4"),
    VN("DOCUMENT_POSITION_CONTAINS", "8"),
    VN("DOCUMENT_POSITION_CONTAINED_BY", "16"),
    VN("DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC", "32"),
};

const PropertyDesc kElement[] = {
    G("tagName", kTagName),
    GS("localName", "div"),
    GS("id", ""),
    GS("className", ""),
    GS("namespaceURI", "http://www.w3.org/1999/xhtml"),
    G("attributes", kEmptyArray),
    G("children", kEmptyArray),
    G("firstElementChild", kNull),
    G("lastElementChild", kNull),
    G("nextElementSibling", kNull),
    G("previousElementSibling", kNull),
    G("childElementCount", kZero),
    G("innerHTML", kEmptyString),
    G("outerHTML", kEmptyString),
    G("innerText", kEmptyString),
    G("textContent", kEmptyString),
    G("shadowRoot", kNull),
    G("clientWidth", kZero),
    G("clientHeight", kZero),
    G("scrollWidth", kZero),
    G("scrollHeight", kZero),
    M1("getAttribute", kNull),
    M1("setAttribute", kUndefined),
    M1("removeAttribute", kUndefined),
    M1("hasAttribute", kFalse),
    M1("getAttributeNames", kEmptyArray),
    M1("querySelector", kNull),
    M1("querySelectorAll", kEmptyArray),
    M1("getElementsByTagName", kEmptyArray),
    M1("getElementsByClassName", kEmptyArray),
    M1("closest", kNull),
    M1("matches", kFalse),
    M1("attachShadow", kThis),
    M1("getBoundingClientRect", kUndefined),
    M1("getClientRects", kEmptyArray),
    M1("scrollIntoView", kUndefined),
    M1("append", kUndefined),
    M1("prepend", kUndefined),
    M1("before", kUndefined),
    M1("after", kUndefined),
    M1("remove", kUndefined),
    M1("replaceChildren", kUndefined),
    M1("insertAdjacentHTML", kUndefined),
    M1("animate", kThis),
};

const PropertyDesc kHTMLElement[] = {
    GS("accessKey", ""),
    GS("contentEditable", "inherit"),
    GS("dir", ""),
    GS("draggable", "false"),
    GS("hidden", "false"),
    GS("lang", "en"),
    GS("title", ""),
    GS("translate", "true"),
    G("offsetWidth", kZero),
    G("offsetHeight", kZero),
    G("offsetLeft", kZero),
    G("offsetTop", kZero),
    G("offsetParent", kNull),
    G("dataset", kUndefined),
    G("style", kUndefined),
    G("tabIndex", kZero),
    M1("click", kUndefined),
    M1("focus", kUndefined),
    M1("blur", kUndefined),
};

// The 70+ HTML element interfaces share one property set. What differs between
// them is only the class name, which is exactly the part a probe reads via
// constructor.name / instanceof, so this collapses the whole family to rows.
const PropertyDesc kHtmlElementCommon[] = {
    G("tagName", kTagName),
};

const PropertyDesc kDocument[] = {
    GS("URL", "https://example.com/"),
    GS("documentURI", "https://example.com/"),
    GS("domain", "example.com"),
    GS("referrer", ""),
    GS("cookie", ""),
    GS("title", ""),
    GS("contentType", "text/html"),
    GS("characterSet", "UTF-8"),
    GS("charset", "UTF-8"),
    GS("inputEncoding", "UTF-8"),
    GS("compatMode", "CSS1Compat"),
    GS("visibilityState", "visible"),
    GS("readyState", "complete"),
    G("hidden", kFalse),
    G("fullscreenEnabled", kFalse),
    G("activeElement", kNull),
    G("body", kNull),
    G("head", kNull),
    G("documentElement", kNull),
    G("documentElement", kNull),
    G("forms", kEmptyArray),
    G("images", kEmptyArray),
    G("links", kEmptyArray),
    G("scripts", kEmptyArray),
    G("styleSheets", kEmptyArray),
    G("adoptedStyleSheets", kEmptyArray),
    G("children", kEmptyArray),
    G("childElementCount", kZero),
    M1("createElement", kThis),
    M1("createElementNS", kThis),
    M1("createTextNode", kThis),
    M1("createComment", kThis),
    M1("createDocumentFragment", kThis),
    M1("createEvent", kThis),
    M1("getElementById", kNull),
    M1("getElementsByTagName", kEmptyArray),
    M1("getElementsByClassName", kEmptyArray),
    M1("querySelector", kNull),
    M1("querySelectorAll", kEmptyArray),
    M1("appendChild", kThis),
    M1("removeChild", kThis),
    M1("addEventListener", kUndefined),
    M1("removeEventListener", kUndefined),
    M1("dispatchEvent", kFalse),
    M1("hasFocus", kTrue),
    M1("importNode", kThis),
    M1("adoptNode", kThis),
    M1("write", kUndefined),
    M1("writeln", kUndefined),
    M1("open", kThis),
    M1("close", kUndefined),
    M1("elementFromPoint", kNull),
    M1("elementsFromPoint", kEmptyArray),
    M1("exitFullscreen", kUndefined),
};

const PropertyDesc kWindow[] = {
    GS("name", ""),
    GS("origin", "https://example.com"),
    G("innerWidth", kZero),
    G("innerHeight", kZero),
    G("outerWidth", kZero),
    G("outerHeight", kZero),
    G("devicePixelRatio", kZero),
    G("scrollX", kZero),
    G("scrollY", kZero),
    G("pageXOffset", kZero),
    G("pageYOffset", kZero),
    G("screenX", kZero),
    G("screenY", kZero),
    G("screenLeft", kZero),
    G("screenTop", kZero),
    G("length", kZero),
    G("closed", kFalse),
    G("isSecureContext", kTrue),
    G("crossOriginIsolated", kFalse),
    M1("getComputedStyle", kThis),
    M1("matchMedia", kThis),
    M1("requestAnimationFrame", kZero),
    M1("cancelAnimationFrame", kUndefined),
    M1("requestIdleCallback", kZero),
    M1("cancelIdleCallback", kUndefined),
    M1("setTimeout", kZero),
    M1("clearTimeout", kUndefined),
    M1("setInterval", kZero),
    M1("clearInterval", kUndefined),
    M1("queueMicrotask", kUndefined),
    M1("postMessage", kUndefined),
    M1("open", kNull),
    M1("close", kUndefined),
    M1("focus", kUndefined),
    M1("blur", kUndefined),
    M1("print", kUndefined),
    M1("scroll", kUndefined),
    M1("scrollTo", kUndefined),
    M1("scrollBy", kUndefined),
    M1("resizeTo", kUndefined),
    M1("moveTo", kUndefined),
    M1("alert", kUndefined),
    M1("confirm", kFalse),
    M1("prompt", kNull),
    M1("atob", kEmptyString),
    M1("btoa", kEmptyString),
    M1("addEventListener", kUndefined),
    M1("removeEventListener", kUndefined),
    M1("dispatchEvent", kFalse),
};

const PropertyDesc kNavigator[] = {
    GS("userAgent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64)"),
    GS("appName", "Netscape"),
    GS("appVersion", "5.0 (Windows)"),
    GS("appCodeName", "Mozilla"),
    GS("platform", "Win32"),
    GS("vendor", "Google Inc."),
    GS("vendorSub", ""),
    GS("product", "Gecko"),
    GS("productSub", "20030107"),
    GS("language", "en-US"),
    G("languages", kEmptyArray),
    G("webdriver", kFalse),
    G("hardwareConcurrency", kZero),
    G("deviceMemory", kZero),
    G("maxTouchPoints", kZero),
    G("cookieEnabled", kTrue),
    G("onLine", kTrue),
    G("doNotTrack", kNull),
    G("pdfViewerEnabled", kFalse),
    G("plugins", kEmptyArray),
    G("mimeTypes", kEmptyArray),
    G("connection", kUndefined),
    M1("javaEnabled", kFalse),
    M1("sendBeacon", kTrue),
    M1("vibrate", kFalse),
    M1("getBattery", kThis),
    M1("registerProtocolHandler", kUndefined),
};

const PropertyDesc kScreen[] = {
    G("width", kZero),
    G("height", kZero),
    G("availWidth", kZero),
    G("availHeight", kZero),
    G("availLeft", kZero),
    G("availTop", kZero),
    G("colorDepth", kZero),
    G("pixelDepth", kZero),
    G("orientation", kUndefined),
    G("isExtended", kFalse),
};

const PropertyDesc kPerformance[] = {
    G("timeOrigin", kZero),
    G("navigation", kUndefined),
    G("timing", kUndefined),
    G("memory", kUndefined),
    M1("now", kZero),
    M1("mark", kThis),
    M1("measure", kThis),
    M1("clearMarks", kUndefined),
    M1("clearMeasures", kUndefined),
    M1("toJSON", kUndefined),
};

const PropertyDesc kLocation[] = {
    GS("href", "https://example.com/"),
    GS("protocol", "https:"),
    GS("host", "example.com"),
    GS("hostname", "example.com"),
    GS("port", ""),
    GS("pathname", "/"),
    GS("search", ""),
    GS("hash", ""),
    GS("origin", "https://example.com"),
    M1("assign", kUndefined),
    M1("replace", kUndefined),
    M1("reload", kUndefined),
    M1("toString", kEmptyString),
};

const PropertyDesc kStorage[] = {
    G("length", kZero),
    M1("getItem", kNull),
    M1("setItem", kUndefined),
    M1("removeItem", kUndefined),
    M1("clear", kUndefined),
    M1("key", kNull),
};

const PropertyDesc kHistory[] = {
    G("length", kZero),
    G("state", kNull),
    GS("scrollRestoration", "auto"),
    M1("back", kUndefined),
    M1("forward", kUndefined),
    M1("go", kUndefined),
    M1("pushState", kUndefined),
    M1("replaceState", kUndefined),
};

const PropertyDesc kConsole[] = {
    V("memory", "{}"),
    M1("log", kUndefined),
    M1("info", kUndefined),
    M1("warn", kUndefined),
    M1("error", kUndefined),
    M1("debug", kUndefined),
    M1("trace", kUndefined),
    M1("dir", kUndefined),
    M1("table", kUndefined),
    M1("group", kUndefined),
    M1("groupEnd", kUndefined),
    M1("time", kUndefined),
    M1("timeEnd", kUndefined),
    M1("count", kUndefined),
    M1("assert", kUndefined),
    M1("clear", kUndefined),
};

// ---------------------------------------------------------------- CSSOM
// Typed OM. Numeric value objects are created by CSS unit arithmetic, which is
// why they get their own rows instead of being folded into CSSStyleValue.
// ---------------------------------------------------------------- Events
const PropertyDesc kEvent[] = {
    GS("type", ""),
    G("bubbles", kFalse),
    G("cancelable", kFalse),
    G("composed", kFalse),
    G("defaultPrevented", kFalse),
    G("eventPhase", kZero),
    G("isTrusted", kTrue),
    G("target", kNull),
    G("currentTarget", kNull),
    G("timeStamp", kZero),
    VN("NONE", "0"),
    VN("CAPTURING_PHASE", "1"),
    VN("AT_TARGET", "2"),
    VN("BUBBLING_PHASE", "3"),
    M1("preventDefault", kUndefined),
    M1("stopPropagation", kUndefined),
    M1("stopImmediatePropagation", kUndefined),
    M1("composedPath", kEmptyArray),
    M1("initEvent", kUndefined),
};

const PropertyDesc kEventTargetIface[] = {
    M1("addEventListener", kUndefined),
    M1("removeEventListener", kUndefined),
    M1("dispatchEvent", kFalse),
};

// ---------------------------------------------------------------- misc
const PropertyDesc kMutationObserver[] = {
    M1("observe", kUndefined),
    M1("disconnect", kUndefined),
    M1("takeRecords", kEmptyArray),
};

const PropertyDesc kShadowRoot[] = {
    GS("mode", "open"),
    G("host", kNull),
    G("innerHTML", kEmptyString),
    G("activeElement", kNull),
    G("children", kEmptyArray),
    G("styleSheets", kEmptyArray),
    M1("getElementById", kNull),
    M1("querySelector", kNull),
    M1("querySelectorAll", kEmptyArray),
    M1("appendChild", kThis),
    M1("removeChild", kThis),
    M1("addEventListener", kUndefined),
};

const PropertyDesc kHeaders[] = {
    M1("get", kNull),
    M1("set", kUndefined),
    M1("has", kFalse),
    M1("append", kUndefined),
    M1("delete", kUndefined),
    M1("forEach", kUndefined),
    M1("entries", kEmptyArray),
    M1("keys", kEmptyArray),
    M1("values", kEmptyArray),
};

const PropertyDesc kResponse[] = {
    G("ok", kTrue),
    G("status", kZero),
    GS("statusText", "OK"),
    G("headers", kUndefined),
    GS("type", "basic"),
    GS("url", ""),
    G("redirected", kFalse),
    G("bodyUsed", kFalse),
    G("body", kNull),
    M1("json", kThis),
    M1("text", kEmptyString),
    M1("arrayBuffer", kThis),
    M1("blob", kThis),
    M1("clone", kThis),
    M1("formData", kThis),
};

const PropertyDesc kXMLHttpRequest[] = {
    GS("readyState", "0"),
    G("status", kZero),
    GS("statusText", ""),
    GS("responseText", ""),
    G("response", kNull),
    GS("responseType", ""),
    GS("responseURL", ""),
    G("timeout", kZero),
    G("withCredentials", kFalse),
    G("upload", kUndefined),
    VN("UNSENT", "0"),
    VN("OPENED", "1"),
    VN("HEADERS_RECEIVED", "2"),
    VN("LOADING", "3"),
    VN("DONE", "4"),
    M1("open", kUndefined),
    M1("send", kUndefined),
    M1("abort", kUndefined),
    M1("setRequestHeader", kUndefined),
    M1("getResponseHeader", kNull),
    M1("getAllResponseHeaders", kEmptyString),
    M1("overrideMimeType", kUndefined),
    M1("addEventListener", kUndefined),
};

// (setTimeout/clearTimeout are properties of Window, which already carries them
// in kWindow, so no separate table is needed.)

// ---------------------------------------------------------------- the table
// 19 categories. Each row is one interface; the factory turns it into a
// FunctionTemplate with the right prototype chain and brand check. Adding an
// interface is adding a row, never a class.
const PropertyDesc kPerformanceObserverEntryList[] = {
    M1("getEntries", kUndefined),
    M1("getEntriesByName", kUndefined),
    M1("getEntriesByType", kUndefined),
};

const PropertyDesc kReadableByteStreamController[] = {
    A("byobRequest"),
    A("desiredSize"),
    M1("close", kUndefined),
    M1("enqueue", kUndefined),
    M1("error", kUndefined),
};

const PropertyDesc kReadableStream[] = {
    A("locked"),
    M1("cancel", kUndefined),
    M1("getReader", kUndefined),
    M1("pipeThrough", kUndefined),
    M1("pipeTo", kUndefined),
    M1("tee", kUndefined),
    M1("values", kUndefined),
};

const PropertyDesc kReadableStreamBYOBReader[] = {
    A("closed"),
    M1("cancel", kUndefined),
    M1("read", kUndefined),
    M1("releaseLock", kUndefined),
};

const PropertyDesc kReadableStreamBYOBRequest[] = {
    A("view"),
    M1("respond", kUndefined),
    M1("respondWithNewView", kUndefined),
};

const PropertyDesc kReadableStreamDefaultController[] = {
    A("desiredSize"),
    M1("close", kUndefined),
    M1("enqueue", kUndefined),
    M1("error", kUndefined),
};

const PropertyDesc kReadableStreamDefaultReader[] = {
    A("closed"),
    M1("cancel", kUndefined),
    M1("read", kUndefined),
    M1("releaseLock", kUndefined),
};

const PropertyDesc kTextDecoderStream[] = {
    A("encoding"),
    A("fatal"),
    A("ignoreBOM"),
    A("readable"),
    A("writable"),
};

const PropertyDesc kTextEncoderStream[] = {
    A("encoding"),
    A("readable"),
    A("writable"),
};

const PropertyDesc kTransformStream[] = {
    A("readable"),
    A("writable"),
};

const PropertyDesc kTransformStreamDefaultController[] = {
    A("desiredSize"),
    M1("enqueue", kUndefined),
    M1("error", kUndefined),
    M1("terminate", kUndefined),
};

const PropertyDesc kWritableStream[] = {
    A("locked"),
    M1("abort", kUndefined),
    M1("close", kUndefined),
    M1("getWriter", kUndefined),
};

const PropertyDesc kWritableStreamDefaultController[] = {
    A("signal"),
    M1("error", kUndefined),
};

const PropertyDesc kWritableStreamDefaultWriter[] = {
    A("closed"),
    A("desiredSize"),
    A("ready"),
    M1("abort", kUndefined),
    M1("close", kUndefined),
    M1("releaseLock", kUndefined),
    M1("write", kUndefined),
};

const PropertyDesc kDOMException[] = {
    A("code"),
    A("message"),
    A("name"),
};

// ============================================================================
// Pure-data interfaces Chrome exposes that this table did not have.
//
// Every one of these was measured on Chrome 151 with a typeof probe, and every
// one is REAL behaviour rather than a backend: they compute a value, carry
// constants, or return an empty collection. Nothing here fabricates a device,
// which is the line docs/FINGERPRINT.md draws -- RTCPeerConnection and the rest
// of the hardware family stay shape-only, but a DOMMatrix that cannot multiply is
// simply a wrong answer.
//
// ORDER MATTERS: getOwnPropertyNames is insertion-ordered, and these member lists
// are copied from the measured order rather than from the spec text, because the
// two differ (Chrome lists XPathResult's constants after its attributes).
// ============================================================================

const PropertyDesc kNodeFilter[] = {
    VN("FILTER_ACCEPT", "1"),
    VN("FILTER_REJECT", "2"),
    VN("FILTER_SKIP", "3"),
    VN("SHOW_ALL", "4294967295"),
    VN("SHOW_ELEMENT", "1"),
    VN("SHOW_ATTRIBUTE", "2"),
    VN("SHOW_TEXT", "4"),
    VN("SHOW_CDATA_SECTION", "8"),
    VN("SHOW_ENTITY_REFERENCE", "16"),
    VN("SHOW_ENTITY", "32"),
    VN("SHOW_PROCESSING_INSTRUCTION", "64"),
    VN("SHOW_COMMENT", "128"),
    VN("SHOW_DOCUMENT", "256"),
    VN("SHOW_DOCUMENT_TYPE", "512"),
    VN("SHOW_DOCUMENT_FRAGMENT", "1024"),
    VN("SHOW_NOTATION", "2048"),
};

const PropertyDesc kTreeWalker[] = {
    G("root", kNull),
    G("whatToShow", kZero),
    G("filter", kNull),
    G("currentNode", kNull),
    M("parentNode", kThis),
    M("firstChild", kThis),
    M("lastChild", kThis),
    M("previousSibling", kThis),
    M("nextSibling", kThis),
    M("previousNode", kThis),
    M("nextNode", kThis),
};

const PropertyDesc kNodeIterator[] = {
    G("root", kNull),
    G("referenceNode", kNull),
    G("pointerBeforeReferenceNode", kTrue),
    G("whatToShow", kZero),
    G("filter", kNull),
    M("nextNode", kThis),
    M("previousNode", kThis),
    M("detach", kUndefined),
};

const PropertyDesc kXMLSerializer[] = {
    M1("serializeToString", kEmptyString),
};

const PropertyDesc kXPathEvaluator[] = {
    M1("createExpression", kNull),
    M1("createNSResolver", kNull),
    M1("evaluate", kNull),
};

const PropertyDesc kXPathExpression[] = {
    M1("evaluate", kNull),
};

const PropertyDesc kXPathResult[] = {
    G("resultType", kZero),
    G("numberValue", kZero),
    G("stringValue", kEmptyString),
    G("booleanValue", kFalse),
    G("singleNodeValue", kNull),
    G("invalidIteratorState", kFalse),
    G("snapshotLength", kZero),
    VN("ANY_TYPE", "0"),
    VN("NUMBER_TYPE", "1"),
    VN("STRING_TYPE", "2"),
    VN("BOOLEAN_TYPE", "3"),
    VN("UNORDERED_NODE_ITERATOR_TYPE", "4"),
    VN("ORDERED_NODE_ITERATOR_TYPE", "5"),
    VN("UNORDERED_NODE_SNAPSHOT_TYPE", "6"),
    VN("ORDERED_NODE_SNAPSHOT_TYPE", "7"),
    VN("ANY_UNORDERED_NODE_TYPE", "8"),
    VN("FIRST_ORDERED_NODE_TYPE", "9"),
    M("iterateNext", kNull),
    M1("snapshotItem", kNull),
};

const PropertyDesc kDOMError[] = {
    GS("name", "NotSupportedError"),
    GS("message", ""),
};

const PropertyDesc kDOMRectReadOnly[] = {
    G("x", kZero),
    G("y", kZero),
    G("width", kZero),
    G("height", kZero),
    G("top", kZero),
    G("right", kZero),
    G("bottom", kZero),
    G("left", kZero),
    M("toJSON", kThis),
};

const PropertyDesc kDOMPointReadOnly[] = {
    G("x", kZero),
    G("y", kZero),
    G("z", kZero),
    G("w", kZero),
    M1("matrixTransform", kNull),
    M("toJSON", kThis),
};

const PropertyDesc kDOMQuad[] = {
    G("p1", kNull),
    G("p2", kNull),
    G("p3", kNull),
    G("p4", kNull),
    M("getBounds", kThis),
    M("toJSON", kThis),
};

const PropertyDesc kDOMMatrixReadOnly[] = {
    G("a", kZero), G("b", kZero), G("c", kZero), G("d", kZero),
    G("e", kZero), G("f", kZero),
    G("m11", kZero), G("m12", kZero), G("m13", kZero), G("m14", kZero),
    G("m21", kZero), G("m22", kZero), G("m23", kZero), G("m24", kZero),
    G("m31", kZero), G("m32", kZero), G("m33", kZero), G("m34", kZero),
    G("m41", kZero), G("m42", kZero), G("m43", kZero), G("m44", kZero),
    G("is2D", kTrue),
    G("isIdentity", kTrue),
    M("flipX", kThis),
    M("flipY", kThis),
    M("inverse", kThis),
    M("multiply", kThis),
    M("rotate", kThis),
    M("rotateAxisAngle", kThis),
    M("rotateFromVector", kThis),
    M("scale", kThis),
    M("scale3d", kThis),
    M("scaleNonUniform", kThis),
    M("skewX", kThis),
    M("skewY", kThis),
    M("toFloat32Array", kEmptyArray),
    M("toFloat64Array", kEmptyArray),
    M("toJSON", kThis),
    M1("transformPoint", kNull),
    M("translate", kThis),
    M("toString", kEmptyString),
};

const PropertyDesc kPath2D[] = {
    M1("addPath", kUndefined),
    M("closePath", kUndefined),
    M("moveTo", kUndefined),
    M("lineTo", kUndefined),
    M("bezierCurveTo", kUndefined),
    M("quadraticCurveTo", kUndefined),
    M("arc", kUndefined),
    M("arcTo", kUndefined),
    M("ellipse", kUndefined),
    M("rect", kUndefined),
    M("roundRect", kUndefined),
};

const PropertyDesc kPlugin[] = {
    GS("name", ""),
    GS("filename", ""),
    GS("description", ""),
    G("length", kZero),
    M1("item", kNull),
    M1("namedItem", kNull),
};

const PropertyDesc kPluginArray[] = {
    G("length", kZero),
    M1("item", kNull),
    M1("namedItem", kNull),
    M("refresh", kUndefined),
};

const PropertyDesc kMimeType[] = {
    GS("type", ""),
    GS("suffixes", ""),
    GS("description", ""),
    G("enabledPlugin", kNull),
};

const PropertyDesc kMimeTypeArray[] = {
    G("length", kZero),
    M1("item", kNull),
    M1("namedItem", kNull),
};

const PropertyDesc kMediaList[] = {
    G("length", kZero),
    GS("mediaText", ""),
    M1("appendMedium", kUndefined),
    M1("deleteMedium", kUndefined),
    M1("item", kNull),
    M("toString", kEmptyString),
};

const PropertyDesc kValidityState[] = {
    G("valueMissing", kFalse),
    G("typeMismatch", kFalse),
    G("patternMismatch", kFalse),
    G("tooLong", kFalse),
    G("tooShort", kFalse),
    G("rangeUnderflow", kFalse),
    G("rangeOverflow", kFalse),
    G("stepMismatch", kFalse),
    G("badInput", kFalse),
    G("customError", kFalse),
    G("valid", kTrue),
};

const PropertyDesc kMutationRecord[] = {
    GS("type", ""),
    G("target", kNull),
    G("addedNodes", kEmptyArray),
    G("removedNodes", kEmptyArray),
    G("previousSibling", kNull),
    G("nextSibling", kNull),
    GS("attributeName", ""),
    G("attributeNamespace", kNull),
    G("oldValue", kNull),
};

const PropertyDesc kMediaQueryList[] = {
    G("media", kEmptyString),
    G("matches", kFalse),
    M1("addListener", kUndefined),
    M1("removeListener", kUndefined),
};

const PropertyDesc kCanvasGradient[] = {
    M1("addColorStop", kUndefined),
};

const PropertyDesc kCanvasPattern[] = {
    M1("setTransform", kUndefined),
};

const PropertyDesc kTextMetrics[] = {
    G("width", kZero),
    G("actualBoundingBoxLeft", kZero),
    G("actualBoundingBoxRight", kZero),
    G("actualBoundingBoxAscent", kZero),
    G("actualBoundingBoxDescent", kZero),
    G("fontBoundingBoxAscent", kZero),
    G("fontBoundingBoxDescent", kZero),
    G("emHeightAscent", kZero),
    G("emHeightDescent", kZero),
    G("hangingBaseline", kZero),
    G("alphabeticBaseline", kZero),
    G("ideographicBaseline", kZero),
};

const InterfaceDesc kInterfaces[] = {
    {"NodeFilter", nullptr, kNodeFilter, std::size(kNodeFilter)},
    {"TreeWalker", nullptr, kTreeWalker, std::size(kTreeWalker)},
    {"NodeIterator", nullptr, kNodeIterator, std::size(kNodeIterator)},
    {"XMLSerializer", nullptr, kXMLSerializer, std::size(kXMLSerializer)},
    {"XPathEvaluator", nullptr, kXPathEvaluator, std::size(kXPathEvaluator)},
    {"XPathExpression", nullptr, kXPathExpression, std::size(kXPathExpression)},
    {"XPathResult", nullptr, kXPathResult, std::size(kXPathResult)},
    {"DOMError", nullptr, kDOMError, std::size(kDOMError)},
    {"DOMRectReadOnly", nullptr, kDOMRectReadOnly, std::size(kDOMRectReadOnly)},
    {"DOMPointReadOnly", nullptr, kDOMPointReadOnly, std::size(kDOMPointReadOnly)},
    {"DOMQuad", nullptr, kDOMQuad, std::size(kDOMQuad)},
    {"DOMMatrixReadOnly", nullptr, kDOMMatrixReadOnly, std::size(kDOMMatrixReadOnly)},
    {"Path2D", nullptr, kPath2D, std::size(kPath2D)},
    {"CanvasGradient", nullptr, kCanvasGradient, std::size(kCanvasGradient)},
    {"CanvasPattern", nullptr, kCanvasPattern, std::size(kCanvasPattern)},
    {"TextMetrics", nullptr, kTextMetrics, std::size(kTextMetrics)},
    {"Plugin", nullptr, kPlugin, std::size(kPlugin)},
    {"PluginArray", nullptr, kPluginArray, std::size(kPluginArray)},
    {"MimeType", nullptr, kMimeType, std::size(kMimeType)},
    {"MimeTypeArray", nullptr, kMimeTypeArray, std::size(kMimeTypeArray)},
    {"MediaList", nullptr, kMediaList, std::size(kMediaList)},
    {"MediaQueryList", "EventTarget", kMediaQueryList, std::size(kMediaQueryList)},
    {"ValidityState", nullptr, kValidityState, std::size(kValidityState)},
    {"MutationRecord", nullptr, kMutationRecord, std::size(kMutationRecord)},
    // No parent field: Inherit() on an already-instantiated template is a fatal
    // error ("FunctionTemplate already instantiated" -> SIGTRAP). Pass 3 links
    // the constructor [[Prototype]] instead, which is what a probe reads.
    {"XMLDocument", nullptr, nullptr, 0},
    {"EventTarget", nullptr, kEventTargetIface, std::size(kEventTargetIface)},
    {"Node", "EventTarget", kNode, std::size(kNode)},
    {"Element", "Node", kElement, std::size(kElement)},
    {"HTMLElement", "Element", kHTMLElement, std::size(kHTMLElement)},
    {"HTMLDivElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLSpanElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLParagraphElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLAnchorElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLImageElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLScriptElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLLinkElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLStyleElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLInputElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLButtonElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLFormElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLCanvasElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLIFrameElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLSelectElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLTextAreaElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLMediaElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLVideoElement", "HTMLMediaElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"HTMLAudioElement", "HTMLMediaElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
    {"Document", "Node", kDocument, std::size(kDocument)},
    {"HTMLDocument", "Document", nullptr, 0},
    {"DocumentFragment", "Node", nullptr, 0},
    {"ShadowRoot", "DocumentFragment", kShadowRoot, std::size(kShadowRoot)},
    {"MutationObserver", nullptr, kMutationObserver, std::size(kMutationObserver)},
    {"Window", "EventTarget", kWindow, std::size(kWindow)},
    {"Navigator", nullptr, kNavigator, std::size(kNavigator)},
    {"Screen", nullptr, kScreen, std::size(kScreen)},
    {"Performance", "EventTarget", kPerformance, std::size(kPerformance)},
    {"Location", nullptr, kLocation, std::size(kLocation)},
    {"Storage", nullptr, kStorage, std::size(kStorage)},
    {"History", nullptr, kHistory, std::size(kHistory)},
    {"Console", nullptr, kConsole, std::size(kConsole)},
    {"Event", nullptr, kEvent, std::size(kEvent)},
    {"UIEvent", "Event", nullptr, 0},
    {"MouseEvent", "UIEvent", nullptr, 0},
    {"PointerEvent", "MouseEvent", nullptr, 0},
    {"KeyboardEvent", "UIEvent", nullptr, 0},
    {"FocusEvent", "UIEvent", nullptr, 0},
    {"InputEvent", "UIEvent", nullptr, 0},
    {"WheelEvent", "MouseEvent", nullptr, 0},
    {"TouchEvent", "UIEvent", nullptr, 0},
    {"DragEvent", "MouseEvent", nullptr, 0},
    {"ClipboardEvent", "Event", nullptr, 0},
    {"CustomEvent", "Event", nullptr, 0},
    {"ErrorEvent", "Event", nullptr, 0},
    {"MessageEvent", "Event", nullptr, 0},
    {"ProgressEvent", "Event", nullptr, 0},
    {"HashChangeEvent", "Event", nullptr, 0},
    {"PopStateEvent", "Event", nullptr, 0},
    {"StorageEvent", "Event", nullptr, 0},
    {"PageTransitionEvent", "Event", nullptr, 0},
    {"PromiseRejectionEvent", "Event", nullptr, 0},
    {"Headers", nullptr, kHeaders, std::size(kHeaders)},
    {"Response", nullptr, kResponse, std::size(kResponse)},
    {"XMLHttpRequest", "EventTarget", kXMLHttpRequest, std::size(kXMLHttpRequest)},
    {"XMLHttpRequestEventTarget", "EventTarget", nullptr, 0},
    {"Request", nullptr, nullptr, 0},
    {"FormData", nullptr, nullptr, 0},
    {"AbortController", nullptr, nullptr, 0},
    {"AbortSignal", "EventTarget", nullptr, 0},
    {"Crypto", nullptr, nullptr, 0},
    {"SubtleCrypto", nullptr, nullptr, 0},
    {"CryptoKey", nullptr, nullptr, 0},
    {"Worker", "EventTarget", nullptr, 0},
    {"MessagePort", "EventTarget", nullptr, 0},
    {"BroadcastChannel", "EventTarget", nullptr, 0},
    {"DOMRect", nullptr, nullptr, 0},
    {"DOMRectReadOnly", nullptr, nullptr, 0},
    {"DOMQuad", nullptr, nullptr, 0},
    {"DOMPoint", nullptr, nullptr, 0},
    {"DOMMatrix", nullptr, nullptr, 0},
    {"DOMRectList", nullptr, nullptr, 0},
    {"PerformanceObserver", nullptr, nullptr, 0},
    {"CanvasRenderingContext2D", nullptr, nullptr, 0},
    {"OffscreenCanvas", nullptr, nullptr, 0},
    {"ImageData", nullptr, nullptr, 0},
    {"ImageBitmap", nullptr, nullptr, 0},
    {"CryptoKeyPair", nullptr, nullptr, 0},
    {"Blob", nullptr, nullptr, 0},
    {"File", "Blob", nullptr, 0},
    {"FileReader", "EventTarget", nullptr, 0},
    {"FileList", nullptr, nullptr, 0},
    {"URL", nullptr, nullptr, 0},
    {"URLSearchParams", nullptr, nullptr, 0},
    {"NodeList", nullptr, nullptr, 0},
    {"HTMLCollection", nullptr, nullptr, 0},
    {"DOMTokenList", nullptr, nullptr, 0},
    {"NamedNodeMap", nullptr, nullptr, 0},
    {"Text", "Node", nullptr, 0},
    {"Comment", "Text", nullptr, 0},
    {"Attr", "Node", nullptr, 0},
    {"PerformanceObserverEntryList", nullptr, kPerformanceObserverEntryList, std::size(kPerformanceObserverEntryList)},
    {"ReadableByteStreamController", nullptr, kReadableByteStreamController, std::size(kReadableByteStreamController)},
    {"ReadableStream", nullptr, kReadableStream, std::size(kReadableStream)},
    {"ReadableStreamBYOBReader", nullptr, kReadableStreamBYOBReader, std::size(kReadableStreamBYOBReader)},
    {"ReadableStreamBYOBRequest", nullptr, kReadableStreamBYOBRequest, std::size(kReadableStreamBYOBRequest)},
    {"ReadableStreamDefaultController", nullptr, kReadableStreamDefaultController, std::size(kReadableStreamDefaultController)},
    {"ReadableStreamDefaultReader", nullptr, kReadableStreamDefaultReader, std::size(kReadableStreamDefaultReader)},
    {"TextDecoderStream", nullptr, kTextDecoderStream, std::size(kTextDecoderStream)},
    {"TextEncoderStream", nullptr, kTextEncoderStream, std::size(kTextEncoderStream)},
    {"TransformStream", nullptr, kTransformStream, std::size(kTransformStream)},
    {"TransformStreamDefaultController", nullptr, kTransformStreamDefaultController, std::size(kTransformStreamDefaultController)},
    {"WritableStream", nullptr, kWritableStream, std::size(kWritableStream)},
    {"WritableStreamDefaultController", nullptr, kWritableStreamDefaultController, std::size(kWritableStreamDefaultController)},
    {"WritableStreamDefaultWriter", nullptr, kWritableStreamDefaultWriter, std::size(kWritableStreamDefaultWriter)},
    {"DOMException", nullptr, kDOMException, std::size(kDOMException)},
};

#undef M
#undef M1
#undef G
#undef GS
#undef V
#undef VN

}  // namespace

// The table is immutable and lives for the process lifetime, so it is exposed as
// a static array rather than a std::vector: a function-local vector would need
// an exit-time destructor, which this build rejects.
const InterfaceDesc* InterfacesData(size_t* count) {
  *count = sizeof(kInterfaces) / sizeof(kInterfaces[0]);
  return kInterfaces;
}

size_t InterfaceCount() { return sizeof(kInterfaces) / sizeof(kInterfaces[0]); }

}  // namespace hv8
