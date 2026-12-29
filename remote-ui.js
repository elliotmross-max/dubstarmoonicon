/* DUBSTARMOONICON remote screen for Schwung.
 * A small panel engine followed by this module's formats and graphics. */
(function () {
'use strict';

/* Panel engine: an OLED-style screen, eight encoders and page keys over
 * Schwung's remote UI bridge. The module section below it supplies formats and
 * screen graphics; remote-ui-schema.json supplies the pages. */

var SW = 256, SH = 128;

/* 5x7 font, one byte per column, bit 0 at the top. */
var FONT = (function () {
  var g = ' 0000000000 !00005f0000 "0007000700 #147f147f14 $242a7f2a12 %2313086462' +
    ' &3649552250 \'0005030000 (001c224100 )0041221c00 *082a1c2a08 +08083e0808' +
    ' ,0050300000 -0808080808 .0060600000 /2010080402 03e5149453e 100427f4000' +
    ' 24261514946 32141454b31 41814127f10 52745454539 63c4a494930 70171090503' +
    ' 83649494936 9064949291e :0036360000 ;0056360000 <0008142241 =1414141414' +
    ' >4122140800 ?0201510906 A7e1111117e B7f49494936 C3e41414122 D7f4141221c' +
    ' E7f49494941 F7f09090101 G3e41415132 H7f0808087f I00417f4100 J2040413f01' +
    ' K7f08142241 L7f40404040 M7f0204027f N7f0408107f O3e4141413e P7f09090906' +
    ' Q3e4151215e R7f09192946 S4649494931 T01017f0101 U3f4040403f V1f2040201f' +
    ' W7f2018207f X6314081463 Y0304780403 Z6151494543 _4040404040';
  var map = {};
  var re = /(.)([0-9a-f]{10})(?: |$)/g, m;
  while ((m = re.exec(g))) {
    var cols = [];
    for (var i = 0; i < 10; i += 2) cols.push(parseInt(m[2].substr(i, 2), 16));
    map[m[1]] = cols;
  }
  return map;
})();

/* 3x5 face for dense screens: five rows of three bits, left bit first. */
var TINY = (function () {
  var g = '075557 126227 271747 371717 455711 574717 674757 771111 875757 975717 ' +
    'A25755 B65656 C34443 D65556 E74647 F74644 G34553 H55755 I72227 J11152 K55655 ' +
    'L44447 M57755 N65555 O25552 P65644 Q25573 R65655 S34216 T72222 U55557 V55552 ' +
    'W55775 X55255 Y55222 Z71247 &25253 +02720 -00700 .00002 %51245 /11244 :02020';
  var map = {};
  g.split(' ').forEach(function (s) { map[s[0]] = s.slice(1); });
  return map;
})();

function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v; }

/* A 1-bit framebuffer drawn to a canvas. */
function makeScreen(canvas) {
  var buf = new Uint8Array(SW * SH);
  var off = document.createElement('canvas');
  off.width = SW; off.height = SH;
  var octx = off.getContext('2d');
  var img = octx.createImageData(SW, SH);
  var ctx = canvas.getContext('2d');

  function px(x, y, on) {
    x = Math.round(x); y = Math.round(y);
    if (x >= 0 && x < SW && y >= 0 && y < SH) buf[y * SW + x] = on === 0 ? 0 : 1;
  }
  var s = {
    W: SW, H: SH, px: px,
    clear: function () { buf.fill(0); },
    fill: function (x, y, w, h, on) {
      for (var j = 0; j < h; j++) for (var i = 0; i < w; i++) px(x + i, y + j, on);
    },
    frame: function (x, y, w, h, on) {
      s.fill(x, y, w, 1, on); s.fill(x, y + h - 1, w, 1, on);
      s.fill(x, y, 1, h, on); s.fill(x + w - 1, y, 1, h, on);
    },
    /* dash: 0 solid, n draws every n-th pixel */
    line: function (x0, y0, x1, y1, dash, phase) {
      x0 = Math.round(x0); y0 = Math.round(y0); x1 = Math.round(x1); y1 = Math.round(y1);
      var dx = Math.abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
      var dy = -Math.abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
      var err = dx + dy, n = phase || 0;
      for (;;) {
        if (!dash || n % dash === 0) px(x0, y0, 1);
        n++;
        if (x0 === x1 && y0 === y1) break;
        var e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
      }
      return n;
    },
    curve: function (pts, dash) {
      var n = 0;
      for (var i = 1; i < pts.length; i++) {
        n = s.line(pts[i - 1][0], pts[i - 1][1], pts[i][0], pts[i][1], dash, n);
      }
    },
    width: function (str, k, gap) {
      str = String(str); k = k || 1; gap = gap === undefined ? k : gap;
      return str.length ? str.length * (5 * k + gap) - gap : 0;
    },
    tiny: function (x, y, str, on) {
      str = String(str).toUpperCase();
      for (var c = 0; c < str.length; c++) {
        var rows = TINY[str[c]];
        if (!rows) continue;
        for (var row = 0; row < 5; row++) {
          for (var col = 0; col < 3; col++) if (+rows[row] & (4 >> col)) px(x + c * 4 + col, y + row, on);
        }
      }
    },
    text: function (x, y, str, o) {
      o = o || {};
      var k = o.k || 1, on = o.on === 0 ? 0 : 1, gap = o.gap === undefined ? k : o.gap;
      str = String(str).toUpperCase();
      if (o.align === 'right') x -= s.width(str, k, gap);
      if (o.align === 'center') x -= Math.floor(s.width(str, k, gap) / 2);
      for (var c = 0; c < str.length; c++) {
        var glyph = FONT[str[c]] || FONT['?'];
        for (var col = 0; col < 5; col++) {
          for (var row = 0; row < 7; row++) {
            if (glyph[col] & (1 << row)) s.fill(x + c * (5 * k + gap) + col * k, y + row * k, k, k, on);
          }
        }
      }
    },
    present: function (ink, paper) {
      var d = img.data;
      for (var i = 0; i < buf.length; i++) {
        var c = buf[i] ? ink : paper, j = i * 4;
        d[j] = c[0]; d[j + 1] = c[1]; d[j + 2] = c[2]; d[j + 3] = 255;
      }
      octx.putImageData(img, 0, 0);
      var dpr = window.devicePixelRatio || 1;
      var k = Math.max(1, Math.ceil((canvas.clientWidth || SW) * dpr / SW));
      if (canvas.width !== SW * k) { canvas.width = SW * k; canvas.height = SH * k; }
      ctx.imageSmoothingEnabled = false;
      ctx.drawImage(off, 0, 0, canvas.width, canvas.height);
    }
  };
  return s;
}

/* Parameter metadata as the module publishes it in chain_params. */
function readMeta(list, into) {
  (Array.isArray(list) ? list : []).forEach(function (p) {
    if (!p || !p.key) return;
    var isEnum = p.type === 'enum' || Array.isArray(p.options);
    into[p.key] = {
      key: p.key,
      name: p.name || p.label || p.key,
      type: isEnum ? 'enum' : p.type === 'int' ? 'int' : 'float',
      options: isEnum ? (p.options || []).map(String) : null,
      min: isEnum ? 0 : Number(p.min !== undefined ? p.min : 0),
      max: isEnum ? (p.options || []).length - 1 : Number(p.max !== undefined ? p.max : 1),
      def: p.default !== undefined ? p.default : p.min !== undefined ? p.min : 0
    };
  });
  return into;
}

function decodeValue(meta, raw) {
  if (raw === undefined || raw === null || raw === '') return null;
  if (meta.type === 'enum') {
    /* A number is an index; anything else (or a number too big to be one) is a name. */
    var n = Number(raw);
    if (isFinite(n)) {
      n = Math.round(n);
      if (n >= 0 && n < meta.options.length) return n;
    }
    var i = meta.options.indexOf(String(raw));
    return i >= 0 ? i : null;
  }
  var v = Number(raw);
  return isFinite(v) ? clamp(v, meta.min, meta.max) : null;
}

function encodeValue(meta, v, enumWrite) {
  if (meta.type === 'enum') return enumWrite === 'name' ? meta.options[v] : String(v);
  if (meta.type === 'int') return String(Math.round(v));
  return String(Math.round(v * 10000) / 10000);
}

function el(tag, cls, text) {
  var e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text !== undefined) e.textContent = text;
  return e;
}

function svgEl(tag, attrs) {
  var e = document.createElementNS('http://www.w3.org/2000/svg', tag);
  for (var k in attrs) e.setAttribute(k, attrs[k]);
  return e;
}

/* Point on the knob ring; 0 degrees is twelve o'clock. */
function polar(deg, r) {
  var a = (deg - 90) * Math.PI / 180;
  return [32 + r * Math.cos(a), 32 + r * Math.sin(a)];
}

function arcPath(from, to, r) {
  if (Math.abs(to - from) < 0.5) return '';
  var a = polar(Math.min(from, to), r), b = polar(Math.max(from, to), r);
  var large = Math.abs(to - from) > 180 ? 1 : 0;
  return 'M' + a[0].toFixed(2) + ' ' + a[1].toFixed(2) + ' A' + r + ' ' + r + ' 0 ' +
    large + ' 1 ' + b[0].toFixed(2) + ' ' + b[1].toFixed(2);
}

function startPanel(MODULE, schema) {
  var api = window.schwungRemote;
  var component = (api && api.component) || 'synth';
  var meta = readMeta(schema.params, {});
  var values = {};
  var pending = new Map(), timers = new Map(), lastSent = new Map();
  var pages = schema.pages;
  var pageIndex = 0, subIndex = pages.map(function () { return 0; });
  var focusKey = null, peek = null, renderQueued = false, gotValues = false;
  var store = 'panel:' + schema.id;

  try {
    var saved = JSON.parse(localStorage.getItem(store) || '{}');
    if (saved.page >= 0 && saved.page < pages.length) pageIndex = saved.page;
    (saved.sub || []).forEach(function (s, i) {
      if (pages[i] && s >= 0 && s < pages[i].sub.length) subIndex[i] = s;
    });
  } catch (e) { /* storage is a convenience only */ }

  /* ---- DOM ------------------------------------------------------------- */
  var root = document.getElementById('app');
  root.textContent = '';
  document.documentElement.style.setProperty('--accent', schema.accent);

  var head = el('header', 'strip');
  head.appendChild(el('h1', '', schema.title));
  var statusEl = el('p', 'status');
  statusEl.setAttribute('role', 'status');
  head.appendChild(statusEl);
  head.appendChild(el('span', 'maker', schema.maker));

  var stage = el('div', 'stage');
  var canvas = el('canvas', 'oled');
  canvas.setAttribute('aria-hidden', 'true');
  var list = el('div', 'list');
  list.hidden = true;
  stage.appendChild(canvas);
  stage.appendChild(list);

  var keys = el('nav', 'pagekeys');
  keys.setAttribute('aria-label', 'Parameter pages');
  keys.style.setProperty('--keycols', pages.length > 5 ? Math.ceil(pages.length / 2) : pages.length);
  var keyEls = pages.map(function (p, i) {
    var b = el('button', 'pagekey');
    b.type = 'button';
    b.appendChild(el('span', 'cap', p.label));
    var leds = el('span', 'leds');
    p.sub.forEach(function () { leds.appendChild(el('i')); });
    b.appendChild(leds);
    b.addEventListener('click', function () { selectPage(i); });
    keys.appendChild(b);
    return b;
  });

  var encoders = el('div', 'encoders');
  var knobs = [];
  for (var i = 0; i < 8; i++) knobs.push(makeKnob(i));
  knobs.forEach(function (k) { encoders.appendChild(k.el); });

  root.appendChild(head);
  root.appendChild(stage);
  root.appendChild(encoders);
  root.appendChild(keys);

  var screen = makeScreen(canvas);

  /* ---- helpers --------------------------------------------------------- */
  function page() { return pages[pageIndex]; }
  function sub() { return page().sub[subIndex[pageIndex]]; }
  function cellKey(i) {
    var k = sub().cells[i];
    return k && meta[k] ? k : null;
  }
  function value(k) { return values[k] === undefined ? null : values[k]; }
  function shortName(k) { return (schema.short && schema.short[k]) || meta[k].name; }
  function longName(k) { return (schema.names && schema.names[k]) || meta[k].name; }

  function format(k, v) {
    var m = meta[k];
    if (v === null || v === undefined) return '--';
    var own = MODULE.format && MODULE.format(k, v, m, value);
    if (typeof own === 'string') return own;
    if (m.type === 'enum') {
      var s = MODULE.options && MODULE.options[k];
      return (s && s[v]) || m.options[v] || '--';
    }
    if (m.type === 'int') return String(Math.round(v));
    if (m.min < 0) {
      var b = Math.round(v / Math.max(-m.min, m.max) * 64);
      b = clamp(b, -64, 63);
      return (b > 0 ? '+' : '') + b;
    }
    return String(Math.round((v - m.min) / (m.max - m.min) * 127));
  }

  function stepOf(k) {
    var m = meta[k];
    if (m.type !== 'float') return 1;
    if (MODULE.steps && MODULE.steps[k]) return MODULE.steps[k];
    if (m.min < 0 && m.max === -m.min) return m.max / 64;
    return (m.max - m.min) / 127;
  }

  function snap(k, v, step) {
    var m = meta[k];
    if (m.type !== 'float') return clamp(Math.round(v), m.min, m.max);
    var base = m.min < 0 && m.max > 0 ? 0 : m.min;
    return clamp(base + Math.round((v - base) / step) * step, m.min, m.max);
  }

  /* ---- writing and reading values -------------------------------------- */
  function write(k, v) {
    if (values[k] === v) return;
    values[k] = v;
    pending.set(k, { v: v, until: Date.now() + 800 });
    queueSend(k);
    if (meta[k].type === 'enum') {
      peek = { key: k, until: Date.now() + 900 };
      setTimeout(requestRender, 950);
    }
    requestRender();
  }

  function queueSend(k) {
    if (timers.has(k)) return;
    var wait = Math.max(0, 30 - (Date.now() - (lastSent.get(k) || 0)));
    timers.set(k, setTimeout(function () {
      timers.delete(k);
      lastSent.set(k, Date.now());
      if (api) api.setParam(component + ':' + k, encodeValue(meta[k], values[k], schema.enumWrite));
    }, wait));
  }

  function receive(params) {
    var changed = false, prefix = component + ':';
    Object.keys(params || {}).forEach(function (full) {
      if (full.indexOf(prefix) !== 0) return;
      var k = full.slice(prefix.length);
      if (!meta[k]) return;
      var own = MODULE.decode && MODULE.decode(k, params[full], meta[k]);
      var v = own === null || own === undefined ? decodeValue(meta[k], params[full]) : own;
      if (v === null) return;
      gotValues = true;
      var p = pending.get(k);
      if (p) {
        /* Ignore echoes of earlier detents while the hand is still moving. */
        if (Date.now() < p.until && Math.abs(v - p.v) > 1e-3) return;
        pending.delete(k);
      }
      if (values[k] !== v) { values[k] = v; changed = true; }
    });
    if (gotValues) setStatus('');
    if (changed) requestRender();
  }

  function setStatus(t) { if (statusEl.textContent !== t) statusEl.textContent = t; }

  /* ---- pages ------------------------------------------------------------ */
  function selectPage(i) {
    if (i === pageIndex) subIndex[i] = (subIndex[i] + 1) % pages[i].sub.length;
    pageIndex = i;
    peek = null;
    focusKey = null;
    closeList();
    try { localStorage.setItem(store, JSON.stringify({ page: pageIndex, sub: subIndex })); } catch (e) { /* ignore */ }
    requestRender();
  }

  /* ---- the value list (tap on an enum) ---------------------------------- */
  var listOwner = null;
  function openList(k, owner) {
    var m = meta[k];
    list.textContent = '';
    list.setAttribute('role', 'listbox');
    list.setAttribute('aria-label', longName(k));
    var title = el('p', 'listtitle', longName(k));
    list.appendChild(title);
    var current = value(k);
    m.options.forEach(function (name, idx) {
      var b = el('button', 'option', name);
      b.type = 'button';
      b.setAttribute('role', 'option');
      b.setAttribute('aria-selected', String(idx === current));
      b.addEventListener('click', function () { write(k, idx); peek = null; closeList(true); });
      list.appendChild(b);
    });
    listOwner = owner;
    list.hidden = false;
    var sel = list.querySelector('[aria-selected="true"]') || list.querySelector('.option');
    if (sel) sel.focus();
  }
  function closeList(refocus) {
    if (list.hidden) return;
    list.hidden = true;
    if (refocus && listOwner) listOwner.focus();
    listOwner = null;
  }
  list.addEventListener('keydown', function (e) {
    var opts = Array.prototype.slice.call(list.querySelectorAll('.option'));
    var at = opts.indexOf(document.activeElement);
    if (e.key === 'Escape') { closeList(true); e.preventDefault(); }
    if (e.key === 'ArrowDown' || e.key === 'ArrowRight') { opts[(at + 1) % opts.length].focus(); e.preventDefault(); }
    if (e.key === 'ArrowUp' || e.key === 'ArrowLeft') { opts[(at - 1 + opts.length) % opts.length].focus(); e.preventDefault(); }
  });
  document.addEventListener('pointerdown', function (e) {
    if (!list.hidden && !list.contains(e.target)) closeList(false);
  });

  /* ---- encoders -------------------------------------------------------- */
  function makeKnob(index) {
    var box = el('div', 'encoder');
    var dial = el('div', 'dial');
    var svg = svgEl('svg', { viewBox: '0 0 64 64', 'aria-hidden': 'true' });
    var track = svgEl('path', { d: arcPath(-135, 135, 28), 'class': 'track' });
    var arc = svgEl('path', { d: '', 'class': 'arc' });
    var cap = svgEl('circle', { cx: 32, cy: 32, r: 21, 'class': 'knobcap' });
    var mark = svgEl('line', { x1: 32, y1: 32, x2: 32, y2: 14, 'class': 'mark' });
    svg.appendChild(track); svg.appendChild(arc); svg.appendChild(cap); svg.appendChild(mark);
    dial.appendChild(svg);
    box.appendChild(el('span', 'letter', 'ABCDEFGH'[index]));
    box.appendChild(dial);
    var label = el('span', 'name');
    box.appendChild(label);

    var drag = null, wheelAcc = 0;
    var knob = { el: box, dial: dial, arc: arc, mark: mark, label: label };

    function key() { return cellKey(index); }
    function focusCell(k) { if (focusKey !== k) { focusKey = k; requestRender(); } }
    function nudge(k, dir, coarse) {
      var m = meta[k], v = value(k);
      if (v === null) return;
      var step = stepOf(k);
      var count = coarse ? (m.type === 'float' ? 10 : 2) : 1;
      write(k, snap(k, v + dir * step * count, step));
    }
    function reset(k) {
      var d = decodeValue(meta[k], meta[k].def);
      if (d !== null && value(k) !== null) write(k, d);
    }

    dial.addEventListener('pointerdown', function (e) {
      var k = key();
      if (!k || value(k) === null || e.button > 0) return;
      e.preventDefault();
      dial.focus({ preventScroll: true });
      dial.setPointerCapture(e.pointerId);
      drag = { k: k, y: e.clientY, x: e.clientX, v: value(k), moved: false, t: Date.now(),
        fine: e.shiftKey, wasOpen: listOwner === dial };
      box.classList.add('turning');
      focusCell(k);
    });
    dial.addEventListener('pointermove', function (e) {
      if (!drag) return;
      var up = (drag.y - e.clientY) + (e.clientX - drag.x);
      if (Math.abs(up) > 3) drag.moved = true;
      if (!drag.moved) return;
      var m = meta[drag.k];
      if (e.shiftKey !== drag.fine) {
        drag.fine = e.shiftKey; drag.y = e.clientY; drag.x = e.clientX; drag.v = value(drag.k); return;
      }
      if (m.type !== 'float') {
        var per = m.options && m.options.length > 2 ? 22 : 32;
        write(drag.k, snap(drag.k, drag.v + Math.trunc(up / per), 1));
        return;
      }
      var travel = drag.fine ? 1400 : 180;
      var step = stepOf(drag.k) / (drag.fine ? 10 : 1);
      write(drag.k, snap(drag.k, drag.v + up / travel * (m.max - m.min), step));
    });
    function release(e) {
      if (!drag) return;
      var d = drag;
      drag = null;
      box.classList.remove('turning');
      var m = meta[d.k];
      if (e.type === 'pointerup' && !d.moved && !d.wasOpen && m.type === 'enum' && Date.now() - d.t < 600) {
        if (m.options.length === 2) write(d.k, value(d.k) ? 0 : 1);
        else openList(d.k, dial);
      }
    }
    dial.addEventListener('pointerup', release);
    dial.addEventListener('pointercancel', release);
    dial.addEventListener('dblclick', function () {
      var k = key();
      if (k && meta[k].type !== 'enum') reset(k);
    });
    /* The wheel turns only a focused encoder, so scrolling past does nothing. */
    dial.addEventListener('wheel', function (e) {
      var k = key();
      if (!k || document.activeElement !== dial) return;
      e.preventDefault();
      wheelAcc += e.deltaY * (e.deltaMode === 1 ? 33 : 1);
      var ticks = Math.trunc(wheelAcc / 50);
      if (!ticks) return;
      wheelAcc -= ticks * 50;
      for (var t = 0; t < Math.min(Math.abs(ticks), 4); t++) nudge(k, ticks < 0 ? 1 : -1, false);
    }, { passive: false });
    dial.addEventListener('keydown', function (e) {
      var k = key();
      if (!k) return;
      var m = meta[k];
      var dir = { ArrowUp: 1, ArrowRight: 1, ArrowDown: -1, ArrowLeft: -1, PageUp: 1, PageDown: -1 }[e.key];
      if (dir) nudge(k, dir, e.key.indexOf('Page') === 0);
      else if (e.key === 'Home' && value(k) !== null) write(k, m.min);
      else if (e.key === 'End' && value(k) !== null) write(k, m.max);
      else if (e.key === 'Delete' || e.key === 'Backspace') reset(k);
      else if ((e.key === 'Enter' || e.key === ' ') && m.type === 'enum' && value(k) !== null) {
        if (m.options.length === 2) write(k, value(k) ? 0 : 1);
        else openList(k, dial);
      } else return;
      e.preventDefault();
    });
    dial.addEventListener('focus', function () { var k = key(); if (k) focusCell(k); });
    dial.addEventListener('blur', function () { if (focusKey === key()) { focusKey = null; requestRender(); } });
    return knob;
  }

  function paintKnobs() {
    knobs.forEach(function (knob, i) {
      var k = cellKey(i), dial = knob.dial;
      knob.el.classList.toggle('empty', !k);
      if (!k) {
        dial.removeAttribute('tabindex');
        dial.removeAttribute('role');
        dial.removeAttribute('aria-label');
        dial.setAttribute('aria-hidden', 'true');
        knob.label.textContent = '';
        knob.arc.setAttribute('d', '');
        knob.mark.setAttribute('transform', 'rotate(-135 32 32)');
        return;
      }
      var m = meta[k], v = value(k);
      knob.label.textContent = longName(k);
      dial.tabIndex = 0;
      dial.removeAttribute('aria-hidden');
      dial.setAttribute('role', 'slider');
      dial.setAttribute('aria-label', longName(k));
      dial.setAttribute('aria-valuemin', m.min);
      dial.setAttribute('aria-valuemax', m.max);
      if (v === null) {
        dial.removeAttribute('aria-valuenow');
        dial.setAttribute('aria-valuetext', 'waiting');
      } else {
        dial.setAttribute('aria-valuenow', v);
        dial.setAttribute('aria-valuetext', m.type === 'enum' ? m.options[v] : format(k, v));
      }
      knob.el.classList.toggle('waiting', v === null);
      var t = v === null || m.max === m.min ? 0 : (v - m.min) / (m.max - m.min);
      var angle = -135 + 270 * t;
      var from = m.min < 0 && m.max > 0 ? -135 + 270 * (-m.min / (m.max - m.min)) : -135;
      knob.arc.setAttribute('d', v === null ? '' : arcPath(from, angle, 28));
      knob.mark.setAttribute('transform', 'rotate(' + angle + ' 32 32)');
    });
  }

  /* ---- screen ---------------------------------------------------------- */
  function paintScreen() {
    var p = page(), s = sub(), n = p.sub.length;
    screen.clear();
    var title = s.title || p.label;
    screen.fill(0, 0, screen.width(title) + 8, 11);
    screen.text(4, 2, title, { on: 0 });
    var right = (n > 1 ? (subIndex[pageIndex] + 1) + '/' + n + '  ' : '') + schema.badge;
    screen.text(SW - 1, 2, right, { align: 'right' });

    var g = s.graphic && MODULE.graphics[s.graphic];
    if (g) {
      g(screen, {
        value: value,
        num: function (k, d) { return value(k) === null ? d : value(k); },
        meta: meta, sub: s, format: format
      });
    }
    screen.line(0, 72, SW - 1, 72, 3);

    for (var i = 0; i < 8; i++) {
      var k = cellKey(i);
      if (!k) continue;
      var x = (i % 4) * 64, y = 75 + Math.floor(i / 4) * 27;
      var on = 1;
      if (k === focusKey) { screen.fill(x + 1, y, 62, 25); on = 0; }
      var label = shortName(k).slice(0, 10);
      screen.text(x + 4, y + 3, label, { on: on });
      var text = format(k, value(k));
      if (text.length <= 5) screen.text(x + 4, y + 12, text, { k: 2, gap: 1, on: on });
      else screen.text(x + 4, y + 16, text.slice(0, 10), { on: on });
    }

    if (peek && Date.now() < peek.until && meta[peek.key].options.length > 2) paintPeek(peek.key);
    screen.present([233, 244, 251], [4, 5, 6]);
  }

  /* Elektron-style: turning a list value shows the list over the graphic. */
  function paintPeek(k) {
    var m = meta[k], v = value(k), rows = Math.min(5, m.options.length);
    var first = clamp(v - 2, 0, m.options.length - rows);
    var w = 150, h = rows * 10 + 16, x = (SW - w) >> 1, y = 13;
    screen.fill(x - 2, y - 2, w + 4, h + 4, 0);
    screen.frame(x, y, w, h);
    screen.text(x + 4, y + 3, shortName(k));
    screen.line(x, y + 12, x + w - 1, y + 12);
    for (var r = 0; r < rows; r++) {
      var idx = first + r, ry = y + 14 + r * 10;
      var on = 1;
      if (idx === v) { screen.fill(x + 2, ry, w - 4, 9); on = 0; }
      screen.text(x + 6, ry + 1, m.options[idx].slice(0, 23), { on: on });
    }
  }

  function render() {
    renderQueued = false;
    keyEls.forEach(function (b, i) {
      b.setAttribute('aria-pressed', String(i === pageIndex));
      Array.prototype.forEach.call(b.querySelectorAll('i'), function (led, j) {
        led.className = i === pageIndex && j === subIndex[i] ? 'on' : '';
      });
    });
    paintKnobs();
    paintScreen();
  }
  function requestRender() {
    if (renderQueued) return;
    renderQueued = true;
    window.requestAnimationFrame(render);
  }
  window.addEventListener('resize', requestRender);

  /* ---- connect --------------------------------------------------------- */
  render();
  if (!api) {
    setStatus('Open this from Schwung Manager to control the module');
    return;
  }
  setStatus('Connecting');
  api.onParamChange(receive);

  /* The module's own metadata wins over the copy shipped in the schema. */
  var tries = 0;
  (function askMeta() {
    Promise.resolve(api.getChainParams()).then(function (data) {
      if (Array.isArray(data) && data.length) {
        readMeta(data, meta);
        requestRender();
      } else if (++tries < 4) {
        setTimeout(askMeta, 1500);
      }
    });
  })();

  setTimeout(function () {
    if (gotValues) return;
    setStatus('Waiting for values');
    api.resubscribe();
  }, 3000);
}

function boot(MODULE) {
  var app = document.getElementById('app');
  fetch('./remote-ui-schema.json')
    .then(function (r) { if (!r.ok) throw new Error(r.status); return r.json(); })
    .then(function (schema) { startPanel(MODULE, schema); })
    .catch(function (err) {
      app.textContent = 'The panel could not load its page list (remote-ui-schema.json). Reinstall the module.';
      if (window.console) console.error(err);
    });
}

/* DubStarMooniCon: value formats and screen graphics. The shapes and curves
 * use the same constants as src/suborg.c. */

var SR = 44100;
var DIVS = [1, 2, 3, 4, 6, 8, 9, 12];
var DIV_NAMES = ['1:1', '1:2', '1:3', '1:4', '1:6', '1:8', '1:9', '1:12'];
var ATK_S = [0.001, 0.005, 0.02, 0.08, 0.3, 1, 3];
var FALL_S = [0.005, 0.02, 0.08, 0.3, 1, 2, 4];
var ENV_AMT = [0, 0.25, 0.5, 0.75, 1];
var OCT_NAMES = ['2 OCT DOWN', '1 OCT DOWN', 'UNISON', '1 OCT UP', '2 OCT UP'];

function cutoffHz(c) { return Math.min(30 * Math.pow(2, 9 * clamp(c, 0, 1)), 0.45 * SR); }
function damping(res) { return Math.max(0.05, 2 - 1.95 * clamp(res, 0, 1)); }

function fmtHz(f) {
  if (f < 1000) return Math.round(f) + 'HZ';
  return (f / 1000).toFixed(f < 9950 ? 1 : 0) + 'K';
}

function waveSample(shape, p) {
  if (shape === 1) return p < 0.25 ? 1 : -1 / 3;
  if (shape === 2) return 2 * p - 1;
  if (shape === 3) return 4 * Math.abs(p - 0.5) - 1;
  if (shape === 4) return Math.sin(2 * Math.PI * p);
  return p < 0.5 ? 1 : -1;
}

/* One oscillator's three sources: how far down each one is, and how loud. */
function sources(env, o) {
  var oct = env.num('oct' + o, 2) - 2;
  var d1 = DIVS[env.num('div' + o + 'a', 2)], d2 = DIVS[env.num('div' + o + 'b', 0)];
  return [
    { div: 1, name: 'CORE', oct: oct, lvl: env.num('lvl' + o + '_osc', 0.7) },
    { div: d1, name: DIV_NAMES[env.num('div' + o + 'a', 2)], oct: oct, lvl: env.num('lvl' + o + '_sub1', 0) },
    { div: d2, name: DIV_NAMES[env.num('div' + o + 'b', 0)], oct: oct, lvl: env.num('lvl' + o + '_sub2', 0) }
  ];
}

/* Where every source sounds, in octaves from the key played. */
function pitchmap(scr, env) {
  var x0 = 22, x1 = 252, lo = -6, hi = 2;
  var X = function (oct) { return Math.round(x0 + (oct - lo) / (hi - lo) * (x1 - x0)); };
  var lanes = [{ o: 1, base: 37 }, { o: 2, base: 63 }];
  for (var t = lo; t <= hi; t++) {
    var x = X(t);
    scr.line(x, 14, x, 63, 4);
    scr.tiny(x - (t === 0 ? 5 : 3), 66, t === 0 ? 'KEY' : (t > 0 ? '+' : '') + t);
  }
  lanes.forEach(function (lane) {
    scr.text(2, lane.base - 16, 'VCO');
    scr.text(8, lane.base - 7, String(lane.o));
    scr.line(x0 - 2, lane.base, x1, lane.base);
    var used = [];
    sources(env, lane.o).forEach(function (s, i) {
      var x = X(s.oct - Math.log(s.div) / Math.LN2);
      var h = Math.round(s.lvl * 18);
      /* a silent tap on the core's own pitch has nothing to show */
      if (!h && i > 0 && s.div === 1) return;
      if (!h) scr.line(x, lane.base - 1, x, lane.base - 7, 2);
      else if (i === 0) scr.fill(x - 2, lane.base - h, 5, h);
      else scr.frame(x - 2, lane.base - h, 5, h + 1);
      var label = i === 0 ? '1' : s.name.slice(2);
      var w = label.length * 4 - 1;
      var at = { x: x, left: x - (w >> 1), top: Math.max(14, lane.base - (h || 7) - 7), w: w };
      /* taps a few pixels apart: move the later label out to its own side */
      used.forEach(function (u) {
        if (Math.abs(u.top - at.top) < 6 && at.left < u.left + u.w + 2 && u.left < at.left + at.w + 2) {
          at.left = x < u.x ? u.left - w - 3 : u.left + u.w + 3;
        }
      });
      used.push(at);
      scr.tiny(at.left, at.top, label);
    });
  });
}

/* The core and its two divided taps over the same stretch of time. */
function oscillator(o) {
  return function (scr, env) {
    var wave = env.num('wave' + o, 0), src = sources(env, o);
    var cycles = Math.max(2, Math.min(12, Math.max(src[1].div, src[2].div)));
    var x0 = 34, w = 218;
    scr.text(2, 14, OCT_NAMES[env.num('oct' + o, 2)]);
    scr.text(SW - 2, 14, cycles + ' CYCLES', { align: 'right' });
    src.forEach(function (s, i) {
      var mid = 30 + i * 16, pts = [];
      scr.text(2, mid - 3, s.name);
      for (var x = 0; x < w; x++) {
        var t = x / w * cycles / s.div;
        pts.push([x0 + x, mid - waveSample(wave, t % 1) * 6]);
      }
      scr.curve(pts, s.lvl > 0 ? 0 : 4);
    });
    for (var c = 1; c < cycles; c++) scr.line(x0 + Math.round(c / cycles * w), 23, x0 + Math.round(c / cycles * w), 68, 5);
  };
}

function mixer(scr, env) {
  var groups = [[1, 4], [2, 104]];
  groups.forEach(function (g) {
    var o = g[0], x0 = g[1];
    scr.text(x0 + 42, 14, 'VCO ' + o, { align: 'center' });
    sources(env, o).forEach(function (s, i) {
      var x = x0 + i * 30, h = Math.round(s.lvl * 34);
      scr.frame(x + 4, 24, 16, 38);
      scr.fill(x + 6, 60 - h, 12, h);
      scr.text(x + 12, 64, s.name, { align: 'center' });
    });
  });
  var v = env.num('volume', 0.8), h = Math.round(v * 34);
  scr.line(200, 14, 200, 70, 2);
  scr.text(228, 14, 'OUT', { align: 'center' });
  scr.frame(218, 24, 20, 38);
  scr.fill(220, 60 - h, 16, h);
  scr.text(228, 64, 'VOL', { align: 'center' });
}

/* The ADSR in a box, with the engine's exponential stages. */
function drawEnvelope(scr, box, env) {
  var Ta = ATK_S[env.num('env_attack', 2)] / 5, Td = FALL_S[env.num('env_decay', 3)] / 5;
  var Tr = FALL_S[env.num('env_release', 3)] / 5, S = env.num('env_sustain', 0.7);
  var tA = Ta * Math.log(1000), tD = Td * 4.6, tR = Tr * 4.6;
  var tH = 0.3 * (tA + tD + tR);
  var total = tA + tD + tH + tR;
  var end = S + (1 - S) * Math.exp(-tD / Td);
  function level(t) {
    if (t < tA) return Math.min(1, 1 - Math.exp(-t / Ta));
    if (t < tA + tD) return S + (1 - S) * Math.exp(-(t - tA) / Td);
    if (t < tA + tD + tH) return end;
    return end * Math.exp(-(t - tA - tD - tH) / Tr);
  }
  var pts = [];
  for (var x = 0; x < box.w; x++) {
    pts.push([box.x + x, box.y + box.h - 1 - level(x / (box.w - 1) * total) * (box.h - 1)]);
  }
  scr.curve(pts);
  [tA, tA + tD, tA + tD + tH].forEach(function (t) {
    var x = box.x + Math.round(t / total * (box.w - 1));
    scr.line(x, box.y, x, box.y + box.h - 1, 4);
  });
}

function ampenv(scr, env) {
  scr.text(2, 14, 'AMP ENV');
  scr.text(SW - 2, 14, 'PER VOICE', { align: 'right' });
  drawEnvelope(scr, { x: 4, y: 24, w: 248, h: 45 }, env);
}

/* Magnitude of the trapezoidal state variable filter at one frequency. */
function response(mode, fc, k, hz) {
  var g = Math.tan(Math.PI * fc / SR);
  var w = Math.tan(Math.PI * Math.min(hz, 0.499 * SR) / SR) / g;
  var den = Math.hypot(1 - w * w, k * w);
  return (mode === 1 ? w : mode === 2 ? w * w : 1) / Math.max(den, 1e-9);
}

function filter(scr, env) {
  var cut = env.num('cutoff', 0.85), res = env.num('resonance', 0.25);
  var mode = env.num('filt_mode', 0), amt = ENV_AMT[env.num('filt_env', 0)];
  var fc = cutoffHz(cut), k = damping(res);
  function toY(mag) { return 15 + (30 - clamp(20 * Math.log(mag + 1e-6) / Math.LN10, -36, 30)) / 66 * 54; }
  function hzAt(x) { return 20 * Math.pow(1000, x / 153); }
  function xAt(hz) { return 2 + Math.log(hz / 20) / Math.log(1000) * 153; }
  function curve(f, dash) {
    var pts = [];
    for (var x = 0; x < 154; x++) pts.push([2 + x, toY(response(mode, f, k, hzAt(x)))]);
    scr.curve(pts, dash);
  }
  scr.line(2, toY(1), 155, toY(1), 5);
  scr.line(xAt(fc), 24, xAt(fc), 69, 3);
  if (amt > 0) {
    /* the envelope multiplies the filter's g by up to 1 + 4 x amount */
    var g = Math.min(Math.tan(Math.PI * fc / SR) * (1 + 4 * amt), 6.3137515);
    curve(Math.atan(g) * SR / Math.PI, 3);
  }
  curve(fc);
  scr.text(2, 14, fmtHz(fc));
  scr.line(158, 14, 158, 70, 2);
  scr.text(207, 14, 'SHARED ENV', { align: 'center' });
  drawEnvelope(scr, { x: 162, y: 24, w: 92, h: 45 }, env);
}

var WAVES = ['PULSE', 'PLS25', 'SAW', 'TRI', 'SINE'];
var OCTS = ['-2', '-1', 'UNI', '+1', '+2'];
var ATK = ['1MS', '5MS', '20MS', '80MS', '300MS', '1S', '3S'];
var FALL = ['5MS', '20MS', '80MS', '300MS', '1S', '2S', '4S'];

var MODULE = {
  options: {
    wave1: WAVES, wave2: WAVES, oct1: OCTS, oct2: OCTS,
    div1a: DIV_NAMES, div1b: DIV_NAMES, div2a: DIV_NAMES, div2b: DIV_NAMES,
    env_attack: ATK, env_decay: FALL, env_release: FALL,
    filt_mode: ['LP', 'BP', 'HP'], filt_env: ['OFF', '25%', '50%', '75%', '100%']
  },
  format: function (k, v) {
    if (k === 'cutoff') return fmtHz(cutoffHz(v));
    return null;
  },
  graphics: {
    pitchmap: pitchmap, osc1: oscillator(1), osc2: oscillator(2), mixer: mixer,
    ampenv: ampenv, filter: filter
  }
};

boot(MODULE);
})();
