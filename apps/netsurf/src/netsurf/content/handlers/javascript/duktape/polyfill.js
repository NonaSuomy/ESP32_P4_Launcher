/* Polyfiller for Duktape for NetSurf
 *
 * This JavaScript will be loaded into heaps before the generics
 *
 * We only care for the side-effects of this, be careful.
 */

// Production steps of ECMA-262, Edition 6, 22.1.2.1
if (!Array.from) {
  Array.from = (function () {
    var toStr = Object.prototype.toString;
    var isCallable = function (fn) {
      return typeof fn === 'function' || toStr.call(fn) === '[object Function]';
    };
    var toInteger = function (value) {
      var number = Number(value);
      if (isNaN(number)) { return 0; }
      if (number === 0 || !isFinite(number)) { return number; }
      return (number > 0 ? 1 : -1) * Math.floor(Math.abs(number));
    };
    var maxSafeInteger = Math.pow(2, 53) - 1;
    var toLength = function (value) {
      var len = toInteger(value);
      return Math.min(Math.max(len, 0), maxSafeInteger);
    };

    // The length property of the from method is 1.
    return function from(arrayLike/*, mapFn, thisArg */) {
      // 1. Let C be the this value.
      var C = this;

      // 2. Let items be ToObject(arrayLike).
      var items = Object(arrayLike);

      // 3. ReturnIfAbrupt(items).
      if (arrayLike == null) {
        throw new TypeError('Array.from requires an array-like object - not null or undefined');
      }

      // 4. If mapfn is undefined, then let mapping be false.
      var mapFn = arguments.length > 1 ? arguments[1] : void undefined;
      var T;
      if (typeof mapFn !== 'undefined') {
        // 5. else
        // 5. a If IsCallable(mapfn) is false, throw a TypeError exception.
        if (!isCallable(mapFn)) {
          throw new TypeError('Array.from: when provided, the second argument must be a function');
        }

        // 5. b. If thisArg was supplied, let T be thisArg; else let T be undefined.
        if (arguments.length > 2) {
          T = arguments[2];
        }
      }

      // 10. Let lenValue be Get(items, "length").
      // 11. Let len be ToLength(lenValue).
      var len = toLength(items.length);

      // 13. If IsConstructor(C) is true, then
      // 13. a. Let A be the result of calling the [[Construct]] internal method 
      // of C with an argument list containing the single item len.
      // 14. a. Else, Let A be ArrayCreate(len).
      var A = isCallable(C) ? Object(new C(len)) : new Array(len);

      // 16. Let k be 0.
      var k = 0;
      // 17. Repeat, while k < len… (also steps a - h)
      var kValue;
      while (k < len) {
        kValue = items[k];
        if (mapFn) {
          A[k] = typeof T === 'undefined' ? mapFn(kValue, k) : mapFn.call(T, kValue, k);
        } else {
          A[k] = kValue;
        }
        k += 1;
      }
      // 18. Let putStatus be Put(A, "length", len, true).
      A.length = len;
      // 20. Return A.
      return A;
    };
  }());
}

// DOMTokenList formatter, in theory we can remove this if we do the stringifier IDL support

DOMTokenList.prototype.toString = function () {
  if (this.length == 0) {
    return "";
  }

  var ret = this.item(0);
  for (var index = 1; index < this.length; index++) {
    ret = ret + " " + this.item(index);
  }

  return ret;
}

// Inherit the same toString for settable lists
DOMSettableTokenList.prototype.toString = DOMTokenList.prototype.toString;

// NETSURF_PAPP: "load" and "DOMContentLoaded" listeners on window and document. NetSurf itself calls only
// window.onload / <body onload>; these are kept here and called by __papp_fire_load (dukky.c js_fire_event,
// when the document has been parsed: DOMContentLoaded first, then load).
(function () {
  var waiting = { load: [], DOMContentLoaded: [] };
  var fired = false;
  var proto = window;
  while (proto && !Object.prototype.hasOwnProperty.call(proto, 'addEventListener'))
    proto = Object.getPrototypeOf(proto);
  if (!proto) return;
  var add = proto.addEventListener, remove = proto.removeEventListener;
  function ours(t, type) {
    return waiting[type] && (t === window || (t && t.nodeType === 9));
  }
  var addw = function (type, fn, opt) {
    if (ours(this, type)) {
      if (!fired && fn) waiting[type].push({ t: this, f: fn });
      return;
    }
    return add.apply(this, arguments);
  };
  var removew = function (type, fn, opt) {
    if (ours(this, type)) {
      var l = waiting[type];
      for (var i = 0; i < l.length; i++) if (l[i].f === fn) { l.splice(i, 1); break; }
      return;
    }
    return remove.apply(this, arguments);
  };
  // the bindings' methods are read-only: defined over them (on the shared prototype when it lets us,
  // else on window and document themselves)
  function put(o) {
    try {
      Object.defineProperty(o, 'addEventListener', { value: addw, writable: true, configurable: true });
      Object.defineProperty(o, 'removeEventListener', { value: removew, writable: true, configurable: true });
    } catch (x) {}
    return o.addEventListener === addw;
  }
  if (!put(proto)) {
    put(window);
    if (typeof document !== 'undefined' && document) put(document);
  }
  function run(type) {
    var l = waiting[type].slice();
    for (var i = 0; i < l.length; i++) {
      var e = { type: type, target: document, currentTarget: l[i].t, bubbles: false, cancelable: false,
                timeStamp: Date.now(), preventDefault: function () {}, stopPropagation: function () {},
                stopImmediatePropagation: function () {} };
      try {
        if (typeof l[i].f === 'function') l[i].f.call(l[i].t, e);
        else if (l[i].f.handleEvent) l[i].f.handleEvent(e);
      } catch (x) {
        console.error(type + ' listener: ' + x);
      }
    }
  }
  try { Object.defineProperty(window, '__papp_ready', { value: 'loading', writable: true }); } catch (x) {}
  window.__papp_fire_load = function () {
    if (fired) return;
    fired = true;
    try { window.__papp_ready = 'interactive'; } catch (x) {}
    run('DOMContentLoaded');
    try { window.__papp_ready = 'complete'; } catch (x) {}
    run('load');
    waiting.load = [];
    waiting.DOMContentLoaded = [];
  };
})();

// NETSURF_PAPP: DOM members NetSurf's bindings leave empty (they return undefined): selectors
// (querySelector / querySelectorAll / matches / closest, a CSS selector engine below), tagName,
// children, getElementsByClassName, the ChildNode / ParentNode methods, insertAdjacent*, and
// document readyState / title / URL ... Built on the Node calls that work (nodeName, parentNode,
// first/next sibling, getAttribute, insertBefore ...). ES5, so the --duktape build reads it too.
// The QuickJS build makes the bindings' properties configurable (qjs/duk_qjs.c duk_def_prop), so
// these replace the stubs on the prototypes themselves; under Duktape they go on HTMLElement /
// SVGElement and on document, which shadow them.
(function () {
  var G = window;
  function iface(n) { try { var f = G[n]; return f && f.prototype ? f.prototype : null; } catch (x) { return null; } }
  var EP = iface('Element'), DP = iface('Document'), FP = iface('DocumentFragment'),
      CP = iface('CharacterData');
  var elFallback = [iface('HTMLElement'), iface('SVGElement')];
  var docFallback = [];
  try { if (typeof document !== 'undefined' && document) docFallback.push(document); } catch (x) {}

  function defOn(o, name, desc) {
    if (!o) return false;
    try { Object.defineProperty(o, name, desc); } catch (x) { return false; }
    var d = Object.getOwnPropertyDescriptor(o, name);
    return !!d && (desc.value ? d.value === desc.value : d.get === desc.get);
  }
  function def(primary, fallback, name, desc) {
    desc.enumerable = true; desc.configurable = true;
    if (defOn(primary, name, desc)) return;
    for (var i = 0; i < fallback.length; i++) defOn(fallback[i], name, desc);
  }
  function method(p, fb, name, fn) { def(p, fb, name, { value: fn, writable: true }); }
  function getter(p, fb, name, get, set) { def(p, fb, name, { get: get, set: set }); }

  function list(a) { a.item = function (i) { return this[i] === undefined ? null : this[i]; }; return a; }
  function isEl(n) { return !!n && n.nodeType === 1; }
  function parentEl(e) { var p = e.parentNode; return isEl(p) ? p : null; }
  function firstEl(n) {
    if (isEl(n)) return n.firstElementChild;
    for (var c = n.firstChild; c; c = c.nextSibling) if (isEl(c)) return c;
    return null;
  }
  function nextEl(e) { return e.nextElementSibling; }
  function tagOf(e) { return String(e.nodeName).toLowerCase(); }
  function attr(e, n) { return e.hasAttribute(n) ? String(e.getAttribute(n)) : null; }
  function docOf(n) { return n.nodeType === 9 ? n : n.ownerDocument; }
  var WS = ' \t\n\r\f';

  // ---- matching tables ----
  var PLAIN = {
    'first-child': 1, 'last-child': 1, 'only-child': 1, 'first-of-type': 1, 'last-of-type': 1,
    'only-of-type': 1, 'empty': 1, 'root': 1, 'scope': 1, 'checked': 1, 'disabled': 1, 'enabled': 1,
    'link': 1, 'any-link': 1, 'visited': 1, 'hover': 1, 'active': 1, 'focus': 1, 'focus-within': 1,
    'focus-visible': 1, 'target': 1, 'required': 1, 'optional': 1, 'read-only': 1, 'read-write': 1,
    'placeholder-shown': 1, 'defined': 1, 'indeterminate': 1, 'default': 1
  };
  var FORM = { input: 1, button: 1, select: 1, textarea: 1, optgroup: 1, option: 1, fieldset: 1 };

  // ---- parser: a selector list = [complex]; complex = [{c: compound, comb}] left to right,
  // comb = the combinator between the part before and this one (' ', '>', '+', '~') ----
  function bad(s) { return new SyntaxError("'" + s + "' is not a valid selector"); }
  var cache = {}, cached = 0;
  function parse(src) {
    src = String(src);
    if (Object.prototype.hasOwnProperty.call(cache, src)) return cache[src];
    var s = src, i = 0, n = s.length;
    function ws() { var st = i; while (i < n && WS.indexOf(s.charAt(i)) >= 0) i++; return i > st; }
    function ident() {
      var out = '';
      while (i < n) {
        var c = s.charAt(i);
        if (/[A-Za-z0-9_\-]/.test(c) || s.charCodeAt(i) >= 0x80) { out += c; i++; }
        else if (c === '\\' && i + 1 < n) {
          i++;
          var h = /^[0-9a-fA-F]{1,6}/.exec(s.slice(i));
          if (h) {
            out += String.fromCharCode(parseInt(h[0], 16));
            i += h[0].length;
            if (i < n && WS.indexOf(s.charAt(i)) >= 0) i++;
          } else { out += s.charAt(i); i++; }
        } else break;
      }
      return out;
    }
    function quoted() {
      var q = s.charAt(i++), out = '';
      while (i < n && s.charAt(i) !== q) { if (s.charAt(i) === '\\') i++; out += s.charAt(i++); }
      if (i >= n) throw bad(src);
      i++;
      return out;
    }
    function nth(a) {
      a = a.replace(/\s+/g, '').toLowerCase();
      if (a === 'odd') return [2, 1];
      if (a === 'even') return [2, 0];
      var m = /^([+-]?\d*)n([+-]\d+)?$/.exec(a);
      if (m) return [m[1] === '' || m[1] === '+' ? 1 : m[1] === '-' ? -1 : parseInt(m[1], 10), m[2] ? parseInt(m[2], 10) : 0];
      if (/^[+-]?\d+$/.test(a)) return [0, parseInt(a, 10)];
      throw bad(src);
    }
    function compound() {
      var c = { tag: null, id: null, cls: [], at: [], ps: [] }, any = false, v;
      if (s.charAt(i) === '*') { i++; any = true; }
      else { v = ident(); if (v) { c.tag = v.toLowerCase(); any = true; } }
      for (;;) {
        var ch = s.charAt(i);
        if (ch === '#') { i++; v = ident(); if (!v) throw bad(src); c.id = v; }
        else if (ch === '.') { i++; v = ident(); if (!v) throw bad(src); c.cls.push(v); }
        else if (ch === '[') {
          i++; ws();
          var name = ident(); if (!name) throw bad(src);
          ws();
          var op = null, val = null, ci = false;
          ch = s.charAt(i);
          if (ch !== ']') {
            if (ch === '=') { op = '='; i++; }
            else if (ch !== '' && '~|^$*'.indexOf(ch) >= 0 && s.charAt(i + 1) === '=') { op = ch; i += 2; }
            else throw bad(src);
            ws();
            ch = s.charAt(i);
            val = (ch === '"' || ch === "'") ? quoted() : ident();
            ws();
            ch = s.charAt(i);
            if (ch === 'i' || ch === 'I' || ch === 's' || ch === 'S') { ci = ch === 'i' || ch === 'I'; i++; ws(); }
            if (s.charAt(i) !== ']') throw bad(src);
          }
          i++;
          c.at.push({ n: name.toLowerCase(), op: op, v: val, ci: ci });
        }
        else if (ch === ':') {
          i++;
          if (s.charAt(i) === ':') throw bad(src);       // pseudo-elements are never elements
          var p = ident().toLowerCase(); if (!p) throw bad(src);
          var ps = { p: p };
          if (s.charAt(i) === '(') {
            i++; ws();
            if (p === 'not' || p === 'is' || p === 'where' || p === 'matches' || p === '-webkit-any') {
              ps.sel = sellist(true, false);
            } else if (p === 'has') {
              ps.sel = sellist(true, true);
            } else if (p === 'nth-child' || p === 'nth-last-child' || p === 'nth-of-type' || p === 'nth-last-of-type') {
              var end = s.indexOf(')', i); if (end < 0) throw bad(src);
              ps.ab = nth(s.slice(i, end)); i = end;
            } else throw bad(src);
            ws();
            if (s.charAt(i) !== ')') throw bad(src);
            i++;
          } else if (!PLAIN[p]) throw bad(src);
          c.ps.push(ps);
        }
        else break;
        any = true;
      }
      return any ? c : null;
    }
    function complex(relative) {
      var parts = [], comb = null;
      if (relative) {          // :has(> a): the scope element, then the given combinator
        var r = s.charAt(i);
        if (r === '>' || r === '+' || r === '~') { i++; ws(); comb = r; } else comb = ' ';
        parts.push({ c: { tag: null, id: null, cls: [], at: [], ps: [{ p: 'scope' }] }, comb: null });
      }
      for (;;) {
        var c = compound();
        if (!c) throw bad(src);
        parts.push({ c: c, comb: comb });
        var had = ws(), ch = s.charAt(i);
        if (ch === '>' || ch === '+' || ch === '~') { comb = ch; i++; ws(); continue; }
        if (had && i < n && ch !== ',' && ch !== ')') { comb = ' '; continue; }
        return parts;
      }
    }
    function sellist(inParen, relative) {
      var out = [];
      for (;;) {
        ws();
        out.push(complex(relative));
        ws();
        if (s.charAt(i) === ',') { i++; continue; }
        if (inParen ? s.charAt(i) === ')' : i >= n) return out;
        throw bad(src);
      }
    }
    var res = sellist(false, false);
    if (cached++ > 200) { cache = {}; cached = 0; }
    cache[src] = res;
    return res;
  }

  // ---- matching ----
  function nthOk(ab, pos) {
    var a = ab[0], b = ab[1];
    if (a === 0) return pos === b;
    var k = (pos - b) / a;
    return k >= 0 && k === Math.floor(k);
  }
  function position(e, ofType, fromEnd) {
    var pos = 1, t = ofType ? tagOf(e) : null;
    for (var q = fromEnd ? e.nextElementSibling : e.previousElementSibling; q;
         q = fromEnd ? q.nextElementSibling : q.previousElementSibling)
      if (!t || tagOf(q) === t) pos++;
    return pos;
  }
  function hasMatch(e, cx) {
    var comb = cx[1].comb, found = false;
    function test(d) { if (matchFrom(d, cx, cx.length - 1, e)) { found = true; return true; } return false; }
    if (comb === ' ' || comb === '>') walk(e, test);
    else for (var sib = e.nextElementSibling; sib && !found; sib = sib.nextElementSibling)
      if (!test(sib)) walk(sib, test);
    return found;
  }
  function pseudo(e, ps, scope) {
    var t;
    switch (ps.p) {
    case 'first-child': return !e.previousElementSibling;
    case 'last-child': return !e.nextElementSibling;
    case 'only-child': return !e.previousElementSibling && !e.nextElementSibling;
    case 'first-of-type': return position(e, true, false) === 1;
    case 'last-of-type': return position(e, true, true) === 1;
    case 'only-of-type': return position(e, true, false) === 1 && position(e, true, true) === 1;
    case 'nth-child': return nthOk(ps.ab, position(e, false, false));
    case 'nth-last-child': return nthOk(ps.ab, position(e, false, true));
    case 'nth-of-type': return nthOk(ps.ab, position(e, true, false));
    case 'nth-last-of-type': return nthOk(ps.ab, position(e, true, true));
    case 'empty':
      for (var c = e.firstChild; c; c = c.nextSibling)
        if (c.nodeType === 1 || ((c.nodeType === 3 || c.nodeType === 4) && String(c.nodeValue).length)) return false;
      return true;
    case 'root': return !parentEl(e) && !!e.parentNode && e.parentNode.nodeType === 9;
    case 'scope': return scope ? e === scope : !parentEl(e);
    case 'checked':
      t = tagOf(e);
      if (t === 'option') return e.hasAttribute('selected');
      return t === 'input' && !!e.checked;
    case 'disabled': return !!FORM[tagOf(e)] && e.hasAttribute('disabled');
    case 'enabled': return !!FORM[tagOf(e)] && !e.hasAttribute('disabled');
    case 'link': case 'any-link':
      t = tagOf(e); return (t === 'a' || t === 'area' || t === 'link') && e.hasAttribute('href');
    case 'required': return !!FORM[tagOf(e)] && e.hasAttribute('required');
    case 'optional': return !!FORM[tagOf(e)] && !e.hasAttribute('required');
    case 'read-write': t = tagOf(e); return (t === 'input' || t === 'textarea') && !e.hasAttribute('readonly');
    case 'read-only': t = tagOf(e); return !((t === 'input' || t === 'textarea') && !e.hasAttribute('readonly'));
    case 'defined': return true;
    case 'not': return !anyMatch(e, ps.sel, scope);
    case 'is': case 'where': case 'matches': case '-webkit-any': return anyMatch(e, ps.sel, scope);
    case 'has':
      for (var k = 0; k < ps.sel.length; k++) if (hasMatch(e, ps.sel[k])) return true;
      return false;
    default: return false;   // visited hover active focus target placeholder-shown indeterminate default
    }
  }
  function compoundOk(e, c, scope) {
    if (c.tag && c.tag !== tagOf(e)) return false;
    if (c.id !== null && attr(e, 'id') !== c.id) return false;
    var i;
    if (c.cls.length) {
      var cn = ' ' + (attr(e, 'class') || '').replace(/[\t\n\r\f]+/g, ' ') + ' ';
      for (i = 0; i < c.cls.length; i++) if (cn.indexOf(' ' + c.cls[i] + ' ') < 0) return false;
    }
    for (i = 0; i < c.at.length; i++) {
      var a = c.at[i], v = attr(e, a.n);
      if (v === null) return false;
      if (!a.op) continue;
      var w = a.v;
      if (a.ci) { v = v.toLowerCase(); w = w.toLowerCase(); }
      switch (a.op) {
      case '=': if (v !== w) return false; break;
      case '~': if (!w || (' ' + v.replace(/[\t\n\r\f]+/g, ' ') + ' ').indexOf(' ' + w + ' ') < 0) return false; break;
      case '|': if (v !== w && v.indexOf(w + '-') !== 0) return false; break;
      case '^': if (!w || v.indexOf(w) !== 0) return false; break;
      case '$': if (!w || v.length < w.length || v.lastIndexOf(w) !== v.length - w.length) return false; break;
      case '*': if (!w || v.indexOf(w) < 0) return false; break;
      }
    }
    for (i = 0; i < c.ps.length; i++) if (!pseudo(e, c.ps[i], scope)) return false;
    return true;
  }
  function matchFrom(e, parts, k, scope) {
    if (!compoundOk(e, parts[k].c, scope)) return false;
    if (k === 0) return true;
    var comb = parts[k].comb, p;
    if (comb === '>') { p = parentEl(e); return !!p && matchFrom(p, parts, k - 1, scope); }
    if (comb === ' ') {
      for (p = parentEl(e); p; p = parentEl(p)) if (matchFrom(p, parts, k - 1, scope)) return true;
      return false;
    }
    if (comb === '+') { p = e.previousElementSibling; return !!p && matchFrom(p, parts, k - 1, scope); }
    for (p = e.previousElementSibling; p; p = p.previousElementSibling)
      if (matchFrom(p, parts, k - 1, scope)) return true;
    return false;
  }
  function anyMatch(e, sel, scope) {
    for (var i = 0; i < sel.length; i++) if (matchFrom(e, sel[i], sel[i].length - 1, scope)) return true;
    return false;
  }
  // the elements under root in document order; fn returning true stops
  function walk(root, fn) {
    var e = firstEl(root);
    while (e) {
      if (fn(e)) return true;
      var d = e.firstElementChild;
      if (d) { e = d; continue; }
      for (;;) {
        var nx = nextEl(e);
        if (nx) { e = nx; break; }
        e = e.parentNode;
        if (!e || e === root || !isEl(e)) return false;
      }
    }
    return false;
  }
  function query(root, s, all) {
    var sel = parse(s), scope = isEl(root) ? root : null, out = [];
    if (!all && root.nodeType === 9 && sel.length === 1 && sel[0].length === 1) {   // "#id"
      var c = sel[0][0].c;
      if (c.id !== null && !c.tag && !c.cls.length && !c.at.length && !c.ps.length) return root.getElementById(c.id);
    }
    walk(root, function (e) {
      if (anyMatch(e, sel, scope)) { out.push(e); return !all; }
      return false;
    });
    return all ? list(out) : (out[0] || null);
  }
  function need(a) { if (!a.length) throw new TypeError('1 argument required'); }
  function qs(s) { need(arguments); return query(this, s, false); }
  function qsa(s) { need(arguments); return query(this, s, true); }
  function byClass(names) {
    var want = String(names).split(/[ \t\n\r\f]+/).filter(function (x) { return x; }), out = [];
    if (want.length) walk(this, function (e) {
      var cn = ' ' + (attr(e, 'class') || '').replace(/[\t\n\r\f]+/g, ' ') + ' ';
      for (var i = 0; i < want.length; i++) if (cn.indexOf(' ' + want[i] + ' ') < 0) return false;
      out.push(e);
      return false;
    });
    return list(out);
  }
  function kids() { var out = []; for (var e = firstEl(this); e; e = nextEl(e)) out.push(e); return list(out); }
  function firstKid() { return firstEl(this); }
  function lastKid() { var l = null; for (var e = firstEl(this); e; e = nextEl(e)) l = e; return l; }
  function kidCount() { var k = 0; for (var e = firstEl(this); e; e = nextEl(e)) k++; return k; }

  // ---- ParentNode / ChildNode ----
  function nodes(ctx, args) {
    var d = docOf(ctx), out = [];
    for (var i = 0; i < args.length; i++)
      out.push(args[i] !== null && typeof args[i] === 'object' ? args[i] : d.createTextNode(String(args[i])));
    return out;
  }
  function insertAll(parent, l, before) {
    for (var i = 0; i < l.length; i++) {
      if (before) parent.insertBefore(l[i], before); else parent.appendChild(l[i]);
    }
  }
  function append() { insertAll(this, nodes(this, arguments), null); }
  function prepend() { insertAll(this, nodes(this, arguments), this.firstChild); }
  function before() { var p = this.parentNode; if (p) insertAll(p, nodes(this, arguments), this); }
  function after() { var p = this.parentNode; if (p) insertAll(p, nodes(this, arguments), this.nextSibling); }
  function replaceWith() {
    var p = this.parentNode; if (!p) return;
    var l = nodes(this, arguments), nx = this.nextSibling;
    p.removeChild(this);
    insertAll(p, l, nx);
  }
  function remove() { var p = this.parentNode; if (p) p.removeChild(this); }
  function adjacent(el, where, l) {
    where = String(where).toLowerCase();
    var p = el.parentNode;
    if (where === 'beforebegin') { if (p) insertAll(p, l, el); }
    else if (where === 'afterbegin') insertAll(el, l, el.firstChild);
    else if (where === 'beforeend') insertAll(el, l, null);
    else if (where === 'afterend') { if (p) insertAll(p, l, el.nextSibling); }
    else throw new SyntaxError('insertAdjacent: bad position ' + where);
  }

  function matches(s) { return anyMatch(this, parse(s), this); }
  method(EP, elFallback, 'querySelector', qs);
  method(EP, elFallback, 'querySelectorAll', qsa);
  method(EP, elFallback, 'matches', matches);
  method(EP, elFallback, 'webkitMatchesSelector', matches);
  method(EP, elFallback, 'closest', function (s) {
    var sel = parse(s);
    for (var e = this; e; e = parentEl(e)) if (anyMatch(e, sel, this)) return e;
    return null;
  });
  method(EP, elFallback, 'getElementsByClassName', byClass);
  method(EP, elFallback, 'append', append);
  method(EP, elFallback, 'prepend', prepend);
  method(EP, elFallback, 'before', before);
  method(EP, elFallback, 'after', after);
  method(EP, elFallback, 'replaceWith', replaceWith);
  method(EP, elFallback, 'remove', remove);
  method(EP, elFallback, 'hasAttributes', function () { var a = this.attributes; return !!a && a.length > 0; });
  method(EP, elFallback, 'insertAdjacentElement', function (w, el) { adjacent(this, w, [el]); return el; });
  method(EP, elFallback, 'insertAdjacentText', function (w, t) { adjacent(this, w, [docOf(this).createTextNode(String(t))]); });
  method(EP, elFallback, 'insertAdjacentHTML', function (w, html) {
    var t = docOf(this).createElement('div'), l = [];
    t.innerHTML = String(html);
    for (var c = t.firstChild; c; c = c.nextSibling) l.push(c);
    for (var i = 0; i < l.length; i++) t.removeChild(l[i]);
    adjacent(this, w, l);
  });
  getter(EP, elFallback, 'tagName', function () { return String(this.nodeName); });
  getter(EP, elFallback, 'localName', function () { return String(this.nodeName).toLowerCase(); });
  getter(EP, elFallback, 'children', kids);

  if (CP) {
    var cfb = [iface('Text'), iface('Comment')];
    method(CP, cfb, 'before', before);
    method(CP, cfb, 'after', after);
    method(CP, cfb, 'replaceWith', replaceWith);
    method(CP, cfb, 'remove', remove);
  }

  if (FP) {
    method(FP, [], 'querySelector', qs);
    method(FP, [], 'querySelectorAll', qsa);
    method(FP, [], 'getElementById', function (id) {
      var want = String(id), r = null;
      walk(this, function (e) { if (attr(e, 'id') === want) { r = e; return true; } return false; });
      return r;
    });
    method(FP, [], 'append', append);
    method(FP, [], 'prepend', prepend);
    getter(FP, [], 'children', kids);
    getter(FP, [], 'firstElementChild', firstKid);
    getter(FP, [], 'lastElementChild', lastKid);
    getter(FP, [], 'childElementCount', kidCount);
  }

  method(DP, docFallback, 'querySelector', qs);
  method(DP, docFallback, 'querySelectorAll', qsa);
  method(DP, docFallback, 'getElementsByClassName', byClass);
  method(DP, docFallback, 'getElementsByName', function (nm) {
    var out = [], want = String(nm);
    walk(this, function (e) { if (attr(e, 'name') === want) out.push(e); return false; });
    return list(out);
  });
  method(DP, docFallback, 'hasFocus', function () { return true; });
  getter(DP, docFallback, 'children', kids);
  getter(DP, docFallback, 'firstElementChild', firstKid);
  getter(DP, docFallback, 'lastElementChild', lastKid);
  getter(DP, docFallback, 'childElementCount', kidCount);
  getter(DP, docFallback, 'readyState', function () { return G.__papp_ready || 'complete'; });
  getter(DP, docFallback, 'title', function () {
    var t = query(this, 'title', false);
    return t ? String(t.textContent).replace(/[ \t\n\r\f]+/g, ' ').replace(/^ | $/g, '') : '';
  }, function (v) {
    var t = query(this, 'title', false);
    if (!t) { var h = this.head; if (!h) return; t = this.createElement('title'); h.appendChild(t); }
    t.textContent = String(v);
  });
  function href() { try { return String(G.location.href); } catch (x) { return ''; } }
  getter(DP, docFallback, 'URL', href);
  getter(DP, docFallback, 'documentURI', href);
  getter(DP, docFallback, 'location', function () { return G.location; }, function (v) { G.location.href = String(v); });
  getter(DP, docFallback, 'domain', function () { try { return String(G.location.hostname); } catch (x) { return ''; } });
  getter(DP, docFallback, 'referrer', function () { return ''; });
  getter(DP, docFallback, 'characterSet', function () { return 'UTF-8'; });
  getter(DP, docFallback, 'inputEncoding', function () { return 'UTF-8'; });
  getter(DP, docFallback, 'contentType', function () { return 'text/html'; });
  getter(DP, docFallback, 'compatMode', function () { return 'CSS1Compat'; });
  getter(DP, docFallback, 'defaultView', function () { return G; });
  getter(DP, docFallback, 'currentScript', function () { return null; });
  getter(DP, docFallback, 'activeElement', function () { return this.body || this.documentElement; });
  getter(DP, docFallback, 'images', function () { return this.getElementsByTagName('img'); });
  getter(DP, docFallback, 'forms', function () { return this.getElementsByTagName('form'); });
  getter(DP, docFallback, 'scripts', function () { return this.getElementsByTagName('script'); });
  getter(DP, docFallback, 'embeds', function () { return this.getElementsByTagName('embed'); });
  getter(DP, docFallback, 'links', function () { return query(this, 'a[href],area[href]', true); });
  getter(DP, docFallback, 'anchors', function () { return query(this, 'a[name]', true); });
})();
