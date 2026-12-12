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

// ---------------------------------------------------------------- EventTarget
// The event family is expressed once here and once through the event-name list
// below, instead of as 80 near-identical classes.
const PropertyDesc kEventTarget[] = {
    M1("addEventListener", kUndefined),
    M1("removeEventListener", kUndefined),
    M1("dispatchEvent", kFalse),
};

const PropertyDesc kNode[] = {
    GS("nodeName", "#text"),
    G("nodeType", kZero),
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
    VN("ELEMENT_NODE", "1"),
    VN("TEXT_NODE", "3"),
    VN("COMMENT_NODE", "8"),
    VN("DOCUMENT_NODE", "9"),
};

const PropertyDesc kElement[] = {
    GS("tagName", "DIV"),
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
    GS("tagName", "DIV"),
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
    M1("getEntries", kEmptyArray),
    M1("getEntriesByType", kEmptyArray),
    M1("getEntriesByName", kEmptyArray),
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
const PropertyDesc kCSSStyleDeclaration[] = {
    GS("cssText", ""),
    G("length", kZero),
    G("parentRule", kNull),
    M1("getPropertyValue", kEmptyString),
    M1("getPropertyPriority", kEmptyString),
    M1("setProperty", kUndefined),
    M1("removeProperty", kEmptyString),
    M1("item", kEmptyString),
};

const PropertyDesc kCSSRule[] = {
    GS("cssText", ""),
    G("type", kZero),
    G("parentRule", kNull),
    G("parentStyleSheet", kNull),
    VN("STYLE_RULE", "1"),
    VN("CHARSET_RULE", "2"),
    VN("IMPORT_RULE", "3"),
    VN("MEDIA_RULE", "4"),
    VN("FONT_FACE_RULE", "5"),
    VN("PAGE_RULE", "6"),
    VN("KEYFRAMES_RULE", "7"),
    VN("KEYFRAME_RULE", "8"),
    VN("NAMESPACE_RULE", "10"),
    VN("COUNTER_STYLE_RULE", "11"),
    VN("SUPPORTS_RULE", "12"),
    VN("FONT_FEATURE_VALUES_RULE", "14"),
};

const PropertyDesc kCSSStyleSheet[] = {
    G("cssRules", kEmptyArray),
    G("rules", kEmptyArray),
    G("ownerNode", kNull),
    G("ownerRule", kNull),
    G("parentStyleSheet", kNull),
    GS("title", ""),
    GS("type", "text/css"),
    GS("href", ""),
    G("disabled", kFalse),
    M1("insertRule", kZero),
    M1("deleteRule", kUndefined),
    M1("addRule", kZero),
    M1("removeRule", kUndefined),
};

// Typed OM. Numeric value objects are created by CSS unit arithmetic, which is
// why they get their own rows instead of being folded into CSSStyleValue.
const PropertyDesc kCSSStyleValue[] = {
    M1("parse", kThis),
    M1("toString", kEmptyString),
};

const PropertyDesc kCSSNumericValue[] = {
    G("value", kZero),
    G("unit", kEmptyString),
    M1("to", kThis),
    M1("add", kThis),
    M1("sub", kThis),
    M1("mul", kThis),
    M1("div", kThis),
    M1("min", kThis),
    M1("max", kThis),
    M1("equals", kFalse),
    M1("toSum", kEmptyString),
};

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

const PropertyDesc kEventLoopIface[] = {
    M1("setTimeout", kZero),
    M1("clearTimeout", kUndefined),
};

// ---------------------------------------------------------------- the table
// 19 categories. Each row is one interface; the factory turns it into a
// FunctionTemplate with the right prototype chain and brand check. Adding an
// interface is adding a row, never a class.
const InterfaceDesc kInterfaces[] = {
    // 1. EventTarget / Node / Element / HTMLElement
    {"EventTarget", nullptr, kEventTarget, std::size(kEventTarget)},
    {"Node", "EventTarget", kNode, std::size(kNode)},
    {"Element", "Node", kElement, std::size(kElement)},
    {"HTMLElement", "Element", kHTMLElement, std::size(kHTMLElement)},
    // 2. HTML elements. Same property set; the class name is what probes read.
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
    // 3. Document & DocumentFragment
    {"Document", "Node", kDocument, std::size(kDocument)},
    {"HTMLDocument", "Document", nullptr, 0},
    {"DocumentFragment", "Node", nullptr, 0},
    // 4. Shadow DOM
    {"ShadowRoot", "DocumentFragment", kShadowRoot, std::size(kShadowRoot)},
    // 5. MutationObserver
    {"MutationObserver", nullptr, kMutationObserver, std::size(kMutationObserver)},
    // 6. Window & friends
    {"Window", "EventTarget", nullptr, 0},
    {"Navigator", nullptr, kNavigator, std::size(kNavigator)},
    {"Screen", nullptr, kScreen, std::size(kScreen)},
    {"Performance", "EventTarget", kPerformance, std::size(kPerformance)},
    {"Location", nullptr, kLocation, std::size(kLocation)},
    {"Storage", nullptr, kStorage, std::size(kStorage)},
    {"History", nullptr, kHistory, std::size(kHistory)},
    {"Console", nullptr, kConsole, std::size(kConsole)},
    // 7. CSSOM
    {"CSSStyleDeclaration", nullptr, kCSSStyleDeclaration, std::size(kCSSStyleDeclaration)},
    {"CSSRule", nullptr, kCSSRule, std::size(kCSSRule)},
    {"CSSStyleRule", "CSSRule", nullptr, 0},
    {"CSSMediaRule", "CSSRule", nullptr, 0},
    {"CSSImportRule", "CSSRule", nullptr, 0},
    {"CSSFontFaceRule", "CSSRule", nullptr, 0},
    {"CSSKeyframesRule", "CSSRule", nullptr, 0},
    {"CSSKeyframeRule", "CSSRule", nullptr, 0},
    {"CSSNamespaceRule", "CSSRule", nullptr, 0},
    {"CSSSupportsRule", "CSSRule", nullptr, 0},
    {"CSSPageRule", "CSSRule", nullptr, 0},
    {"CSSLayerBlockRule", "CSSRule", nullptr, 0},
    {"CSSStyleSheet", nullptr, kCSSStyleSheet, std::size(kCSSStyleSheet)},
    // 8. Typed OM
    {"CSSStyleValue", nullptr, kCSSStyleValue, std::size(kCSSStyleValue)},
    {"CSSNumericValue", "CSSStyleValue", kCSSNumericValue, std::size(kCSSNumericValue)},
    {"CSSUnitValue", "CSSNumericValue", nullptr, 0},
    {"CSSKeywordValue", "CSSStyleValue", nullptr, 0},
    {"CSSMathValue", "CSSNumericValue", nullptr, 0},
    // 9. Events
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
    // 10. Network stubs
    {"Headers", nullptr, kHeaders, std::size(kHeaders)},
    {"Response", nullptr, kResponse, std::size(kResponse)},
    {"XMLHttpRequest", "EventTarget", kXMLHttpRequest, std::size(kXMLHttpRequest)},
    {"XMLHttpRequestEventTarget", "EventTarget", nullptr, 0},
    {"Request", nullptr, nullptr, 0},
    {"FormData", nullptr, nullptr, 0},
    {"AbortController", nullptr, nullptr, 0},
    {"AbortSignal", "EventTarget", nullptr, 0},
    // 11. Crypto (SubtleCrypto is data; the algorithms live in C++)
    {"Crypto", nullptr, nullptr, 0},
    {"SubtleCrypto", nullptr, nullptr, 0},
    {"CryptoKey", nullptr, nullptr, 0},
    // 12. Workers / messaging
    {"Worker", "EventTarget", nullptr, 0},
    {"MessagePort", "EventTarget", nullptr, 0},
    {"BroadcastChannel", "EventTarget", nullptr, 0},
    // 13. Geometry
    {"DOMRect", nullptr, nullptr, 0},
    {"DOMRectReadOnly", nullptr, nullptr, 0},
    {"DOMQuad", nullptr, nullptr, 0},
    {"DOMPoint", nullptr, nullptr, 0},
    {"DOMMatrix", nullptr, nullptr, 0},
    {"DOMRectList", nullptr, nullptr, 0},
    // 14. Observers & timing
    {"PerformanceObserver", nullptr, nullptr, 0},
    {"IntersectionObserver", nullptr, nullptr, 0},
    {"ResizeObserver", nullptr, nullptr, 0},
    // 15. Canvas & media objects
    {"CanvasRenderingContext2D", nullptr, nullptr, 0},
    {"OffscreenCanvas", nullptr, nullptr, 0},
    {"ImageData", nullptr, nullptr, 0},
    {"ImageBitmap", nullptr, nullptr, 0},
    {"AudioContext", "EventTarget", nullptr, 0},
    {"OfflineAudioContext", "EventTarget", nullptr, 0},
    // 16. Storage & crypto sources
    {"CookieStore", "EventTarget", nullptr, 0},
    {"CryptoKeyPair", nullptr, nullptr, 0},
    {"IDBFactory", nullptr, nullptr, 0},
    // 17. File & blob
    {"Blob", nullptr, nullptr, 0},
    {"File", "Blob", nullptr, 0},
    {"FileReader", "EventTarget", nullptr, 0},
    {"FileList", nullptr, nullptr, 0},
    {"URL", nullptr, nullptr, 0},
    {"URLSearchParams", nullptr, nullptr, 0},
    // 18. Navigation & history entries
    {"PerformanceNavigationTiming", "PerformanceEntry", nullptr, 0},
    {"PerformanceEntry", nullptr, nullptr, 0},
    {"PerformanceResourceTiming", "PerformanceEntry", nullptr, 0},
    {"NavigationHistoryEntry", "EventTarget", nullptr, 0},
    // 19. Misc platform objects
    {"NodeList", nullptr, nullptr, 0},
    {"HTMLCollection", nullptr, nullptr, 0},
    {"DOMTokenList", nullptr, nullptr, 0},
    {"NamedNodeMap", nullptr, nullptr, 0},
    {"Text", "Node", nullptr, 0},
    {"Comment", "Text", nullptr, 0},
    {"Attr", "Node", nullptr, 0},
    {"SVGElement", "Element", nullptr, 0},
    {"SVGSVGElement", "SVGElement", nullptr, 0},
    {"SVGGraphicsElement", "SVGElement", nullptr, 0},
    {"SVGGeometryElement", "SVGGraphicsElement", nullptr, 0},
    {"SVGPathElement", "SVGGeometryElement", nullptr, 0},
    {"SVGRectElement", "SVGGeometryElement", nullptr, 0},
    {"SVGCircleElement", "SVGGeometryElement", nullptr, 0},
    {"SVGEllipseElement", "SVGGeometryElement", nullptr, 0},
    {"SVGLineElement", "SVGGeometryElement", nullptr, 0},
    {"SVGPolygonElement", "SVGGeometryElement", nullptr, 0},
    {"SVGPolylineElement", "SVGGeometryElement", nullptr, 0},
    {"SVGTextElement", "SVGGraphicsElement", nullptr, 0},
    {"SVGDefsElement", "SVGGraphicsElement", nullptr, 0},
    {"SVGGElement", "SVGGraphicsElement", nullptr, 0},
    {"SVGUseElement", "SVGGraphicsElement", nullptr, 0},
    {"SVGImageElement", "SVGGraphicsElement", nullptr, 0},
    {"SVGSymbolElement", "SVGElement", nullptr, 0},
    {"SVGStyleElement", "SVGElement", nullptr, 0},
    {"SVGTitleElement", "SVGElement", nullptr, 0},
    {"SVGFilterElement", "SVGElement", nullptr, 0},
    {"SVGMaskElement", "SVGElement", nullptr, 0},
    {"SVGPatternElement", "SVGElement", nullptr, 0},
    {"SVGMarkerElement", "SVGElement", nullptr, 0},
    {"SVGClipPathElement", "SVGElement", nullptr, 0},
    {"SVGForeignObjectElement", "SVGElement", nullptr, 0},
    {"SVGSwitchElement", "SVGElement", nullptr, 0},
    {"SVGViewElement", "SVGElement", nullptr, 0},
};

#undef M
#undef M1
#undef G
#undef GS
#undef V
#undef VN

}  // namespace

const std::vector<InterfaceDesc>& Interfaces() {
  static const std::vector<InterfaceDesc> table(
      std::begin(kInterfaces), std::end(kInterfaces));
  return table;
}

}  // namespace hv8
