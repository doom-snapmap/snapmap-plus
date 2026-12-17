/* Asset Workbench stage "media" (Track 6): HUD icons, Toybox tile images and weapon reticles, DOOM fonts,
   cooked Flash movies (.bswf) and Bink videos. Every view is drawn from the backend's media actions
   (asset_stage_media.c): icon, font, swf (with draw data), swfatlas and video.

   Icons    the decoded icon image (or the material preview for virtual-texture-only icons) at Fit, 1:1 or
            2x over a checker, dark or light backdrop, with a HUD tint and, for reticles, a crosshair guide
            and the matching shape from the HUD reticle movie.
   Fonts    a live type tester that draws any text from the font's distance-field glyph atlas, and the
            atlas itself with a glyph readout under the pointer.
   Movies   the stage frame with the movie playing its timeline (scripts are not run), the text fields,
            fonts and frame labels, the named instances, and every character's bounds and atlas image.
   Videos   a fitted muted Bink player with metadata in the inspector.
   Pure ASCII; one IIFE; helpers exposed on the spec for tests. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;
  var wb = assetsWorkbench, esc = wb.esc, formatBytes = wb.formatBytes;

  var KIND_SWF = 15, KIND_FLAGS = 0x300;
  var ID = [1, 0, 0, 1, 0, 0];
  var SWF_FRAME_MS_MIN = 16;
  var SAMPLE_TEXT = 'RIP AND TEAR\nThe quick brown fox jumps over the lazy dog.\n0123456789 !?%&()+-=';

  /* ---------------------------------------------------------------- pure helpers */

  /* 2D affine matrices as canvas setTransform arguments [a, b, c, d, e, f]: x' = a x + c y + e, y' = b x + d y + f. */
  function mul(A, B) {
    return [A[0] * B[0] + A[2] * B[1], A[1] * B[0] + A[3] * B[1], A[0] * B[2] + A[2] * B[3], A[1] * B[2] + A[3] * B[3],
      A[0] * B[4] + A[2] * B[5] + A[4], A[1] * B[4] + A[3] * B[5] + A[5]];
  }
  function apply(M, x, y) { return [M[0] * x + M[2] * y + M[4], M[1] * x + M[3] * y + M[5]]; }
  /* A cooked fill matrix [m0..m5] maps fill space to shape space as x' = m0 u + m2 v + m4, y' = m3 u + m1 v + m5;
     a bitmap fill's linear part is in twentieths of a pixel. */
  function fillMatrix(m, bitmap) {
    var k = bitmap ? 1 / 20 : 1;
    return [m[0] * k, m[3] * k, m[2] * k, m[1] * k, m[4], m[5]];
  }
  /* Colour transforms: multiply (1 = unchanged) and add (0..255) per RGBA channel. */
  function cxFromPlace(x) {
    return x ? {m: [x[0] / 256, x[1] / 256, x[2] / 256, x[3] / 256], a: [x[4], x[5], x[6], x[7]]} : null;
  }
  function cxCompose(parent, child) {
    if (!child) return parent;
    if (!parent) return child;
    var m = [], a = [];
    for (var i = 0; i < 4; i++) { m.push(child.m[i] * parent.m[i]); a.push(child.a[i] * parent.m[i] + parent.a[i]); }
    return {m: m, a: a};
  }
  function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v; }
  /* An RGBA byte colour through a transform: [r, g, b] bytes and alpha 0..1. */
  function cxColor(cx, c) {
    var out = [c[0], c[1], c[2], c[3]];
    if (cx) for (var i = 0; i < 4; i++) out[i] = c[i] * cx.m[i] + cx.a[i];
    return [Math.round(clamp(out[0], 0, 255)), Math.round(clamp(out[1], 0, 255)), Math.round(clamp(out[2], 0, 255)),
      clamp(out[3] / 255, 0, 1)];
  }
  function cssColor(c) { return 'rgba(' + c[0] + ',' + c[1] + ',' + c[2] + ',' + (Math.round(c[3] * 1000) / 1000) + ')'; }
  function hexRgb(hex) {
    var m = /^#?([0-9a-f]{6})$/i.exec(String(hex || ''));
    if (!m) return [255, 255, 255];
    var n = parseInt(m[1], 16);
    return [(n >> 16) & 255, (n >> 8) & 255, n & 255];
  }
  function rgbHex(r, g, b) { return '#' + ((1 << 24) | (r << 16) | (g << 8) | b).toString(16).slice(1); }
  /* A computed CSS colour (rgb() or three- or six-digit hex) as six-digit hex; null when unreadable. */
  function cssToHex(s) {
    s = String(s || '').trim();
    var m = /^rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)/i.exec(s);
    if (m) return rgbHex(+m[1], +m[2], +m[3]);
    m = /^#([0-9a-f]{3})$/i.exec(s);
    if (m) return '#' + m[1].replace(/(.)/g, '$1$1').toLowerCase();
    m = /^#([0-9a-f]{6})$/i.exec(s);
    return m ? '#' + m[1].toLowerCase() : null;
  }
  function luminance(hex) { var c = hexRgb(hex); return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }
  /* SWF blend modes to canvas composite operations (the rest draw normally). */
  function blendOp(n) {
    return {3: 'multiply', 4: 'screen', 5: 'lighten', 6: 'darken', 7: 'difference', 8: 'lighter', 13: 'overlay',
      14: 'hard-light'}[n] || 'source-over';
  }
  function lerp(a, b, t) { return a + (b - a) * t; }
  function lerpArr(a, b, t) {
    if (!a) return b || [];
    if (!b || b.length !== a.length) return a;
    var out = new Array(a.length);
    for (var i = 0; i < a.length; i++) out[i] = a[i] + (b[i] - a[i]) * t;
    return out;
  }
  /* Interpolates a morph character (kind 3) at ratio 0..1 into a drawable shape object. */
  function morphShape(ch, ratio) {
    var t = clamp(ratio || 0, 0, 1);
    if (!ch || ch.k !== 'morph') return ch;
    return {
      k: 'shape',
      b: lerpArr(ch.b, ch.b2, t),
      f: (ch.f || []).map(function (f) {
        var gr = (f.gr || []).map(function (s, idx) {
          var e = f.gr2 && f.gr2[idx];
          return e ? lerpArr(s, e, t) : s;
        });
        return {t: f.t, s: f.s, c: lerpArr(f.c, f.c2, t), m: lerpArr(f.m, f.m2, t), gr: gr,
          fp: f.fp, bm: f.bm, v: lerpArr(f.v, f.v2, t), i: f.i || []};
      }),
      l: (ch.l || []).map(function (l) {
        return {w: l.w2 !== undefined ? lerp(l.w || 0, l.w2, t) : (l.w || 0),
          c: lerpArr(l.c, l.c2, t), v: lerpArr(l.v, l.v2, t), i: l.i || []};
      })
    };
  }
  /* Converts PlaceObject3 filter records into a Canvas 2D CSS filter string. */
  function filterCss(filters, cx) {
    if (!filters || !filters.length) return '';
    var parts = [];
    filters.forEach(function (f) {
      if (!f) return;
      var blur = Math.max(0, ((f.bx || 0) + (f.by || 0)) / 4);
      if (f.t === 1) {
        if (blur > 0) parts.push('blur(' + fmtNum(blur) + 'px)');
      } else if (f.t === 0 || f.t === 4 || f.t === 7) {
        var dx = Math.cos(f.an || 0) * (f.ds || 0), dy = Math.sin(f.an || 0) * (f.ds || 0);
        if (f.c) parts.push('drop-shadow(' + fmtNum(dx) + 'px ' + fmtNum(dy) + 'px ' + fmtNum(blur) + 'px ' + cssColor(cxColor(cx, f.c)) + ')');
      } else if (f.t === 2) {
        if (f.c) parts.push('drop-shadow(0px 0px ' + fmtNum(blur) + 'px ' + cssColor(cxColor(cx, f.c)) + ')');
      } else if (f.t === 3) {
        var bdx = Math.cos(f.an || 0) * (f.ds || 0), bdy = Math.sin(f.an || 0) * (f.ds || 0);
        if (f.c) parts.push('drop-shadow(' + fmtNum(bdx) + 'px ' + fmtNum(bdy) + 'px ' + fmtNum(blur) + 'px ' + cssColor(cxColor(cx, f.c)) + ')');
        if (f.hc) parts.push('drop-shadow(' + fmtNum(-bdx) + 'px ' + fmtNum(-bdy) + 'px ' + fmtNum(blur) + 'px ' + cssColor(cxColor(cx, f.hc)) + ')');
      }
    });
    return parts.join(' ');
  }
  /* Composes any PlaceObject3 ColorMatrix (t === 6) diagonal scale and offset into a colour transform. */
  function filterColorMatrix(cx, filters) {
    if (!filters || !filters.length) return cx;
    var out = cx;
    filters.forEach(function (f) {
      if (!f || f.t !== 6 || !f.m || f.m.length < 20) return;
      var m = f.m;
      out = cxCompose(out, {m: [m[0], m[6], m[12], m[18]], a: [m[4], m[9], m[14], m[19]]});
    });
    return out;
  }
  function normName(s) { return String(s || '').toLowerCase().replace(/[^a-z0-9]/g, ''); }
  /* The reticle movie's instance whose name best matches a RETICLE_STYLE_* value: equal names first, then the
     longest name contained in the style (or containing it). null when nothing shares a name. */
  function matchReticle(style, names) {
    var want = normName(String(style || '').replace(/^RETICLE_STYLE_/i, ''));
    if (!want || !names || !names.length) return null;
    var best = null, bestScore = 0;
    names.forEach(function (n) {
      var k = normName(n), score = 0;
      if (!k) return;
      if (k === want) score = 1000;
      else if (want.indexOf(k) >= 0) score = 100 + k.length;
      else if (k.indexOf(want) >= 0) score = 50 + want.length - (k.length - want.length) / 100;
      if (score > bestScore) { bestScore = score; best = n; }
    });
    return best ? {name: best, exact: bestScore === 1000} : null;
  }
  function fmtDuration(sec) {
    if (!(sec >= 0)) return '';
    var m = Math.floor(sec / 60), s = sec - m * 60;
    return m + ':' + (s < 10 ? '0' : '') + s.toFixed(2);
  }
  function fmtNum(v) { return (Math.round(v * 100) / 100).toString(); }
  function charLabel(code) {
    var ch = code >= 32 && code !== 127 ? String.fromCodePoint(code) : '';
    var hex = code.toString(16).toUpperCase();
    while (hex.length < 4) hex = '0' + hex;
    return (ch && ch !== ' ' ? '\'' + ch + '\' ' : code === 32 ? 'space ' : '') + 'U+' + hex;
  }

  /* ---- fonts ---- */

  /* The backend's glyph rows [code, w, h, top, left, xSkip, s, t] as objects, keyed by code. */
  function fontModel(d) {
    var map = {}, list = [];
    (d.glyphs || []).forEach(function (g) {
      var o = {code: g[0], w: g[1], h: g[2], top: g[3], left: g[4], xSkip: g[5], s: g[6], t: g[7]};
      map[o.code] = o;
      list.push(o);
    });
    return {point: d.pointSize || 64, asc: d.ascender || 0, desc: d.descender || 0, map: map, list: list,
      df: !!d.distanceField, atlasScale: d.atlas ? d.atlas.scale || 1 : 1};
  }
  /* Lays text out the way the game's text renderer places glyphs: a glyph's box starts at pen + left and
     baseline - top; the pen advances by xSkip; lines are ascender - descender apart. `px` is the drawn point
     size. Characters the font lacks advance by its space (or a quarter of the size). */
  function layoutText(font, text, px, align) {
    var k = px / font.point, lineH = Math.max(1, (font.asc - font.desc)) * k;
    var space = font.map[32] ? font.map[32].xSkip * k : px / 4;
    var lines = String(text).replace(/\r\n?/g, '\n').split('\n'), quads = [], widths = [], missing = 0;
    lines.forEach(function (line, li) {
      var pen = 0, base = font.asc * k + li * lineH, row = [];
      for (var i = 0; i < line.length; i++) {
        var code = line.codePointAt(i);
        if (code > 0xFFFF) i++;
        var g = font.map[code];
        if (!g) { if (code !== 32) missing++; pen += space; continue; }
        if (g.w && g.h) row.push({g: g, x: pen + g.left * k, y: base - g.top * k, w: g.w * k, h: g.h * k});
        pen += g.xSkip * k;
      }
      widths.push(pen);
      quads.push(row);
    });
    var w = Math.max.apply(null, widths.concat([1]));
    var flat = [];
    quads.forEach(function (row, li) {
      var shift = align === 'center' ? (w - widths[li]) / 2 : align === 'right' ? w - widths[li] : 0;
      row.forEach(function (q) { q.x += shift; flat.push(q); });
    });
    /* The ink can reach past the pen (a glyph's left bearing, the last glyph's width): grow the box to fit. */
    var minX = 0, maxX = w, maxY = lines.length * lineH;
    flat.forEach(function (q) { minX = Math.min(minX, q.x); maxX = Math.max(maxX, q.x + q.w); maxY = Math.max(maxY, q.y + q.h); });
    flat.forEach(function (q) { q.x -= minX; });
    return {quads: flat, w: Math.ceil(maxX - minX), h: Math.ceil(maxY), lineH: lineH, lines: lines.length, missing: missing};
  }
  /* The glyph whose atlas rectangle holds atlas pixel (x, y), or null. */
  function glyphAt(font, x, y) {
    for (var i = 0; i < font.list.length; i++) {
      var g = font.list[i];
      if (g.w && g.h && x >= g.s && x < g.s + g.w && y >= g.t && y < g.t + g.h) return g;
    }
    return null;
  }
  /* Distance-field coverage: 0..255 distance to 0..255 alpha around the 50% edge, softened by `soft`. */
  function sdfAlpha(v, soft) {
    var e = (v / 255 - 0.5) / soft + 0.5;
    e = clamp(e, 0, 1);
    return Math.round(255 * e * e * (3 - 2 * e));
  }

  /* ---- movies ---- */

  /* Rows for the strings table: text fields, fonts and frame labels (overview), or instance names and labels
     (symbols). Each row: {kind, name, text, detail, copy}. */
  function swfRows(d, view) {
    var rows = [];
    if (view === 'symbols') {
      (d.symbols || []).forEach(function (s) {
        rows.push({kind: 'Instance', name: s.name, text: s.kind + ' ' + s.id,
          detail: s.parent < 0 ? 'Main timeline' : 'Inside sprite ' + s.parent, copy: s.name});
      });
    } else {
      (d.texts || []).forEach(function (t) {
        rows.push({kind: 'Text field', name: t.var || ('#' + t.id), text: t.text,
          detail: fmtNum(t.size) + ' px, ' + (['left', 'right', 'center', 'justified'][t.align] || 'left'),
          copy: t.text || t.var});
      });
      (d.fonts || []).forEach(function (f) { rows.push({kind: 'Font', name: f.name, text: '', detail: 'Character ' + f.id, copy: f.name}); });
    }
    (d.labels || []).forEach(function (l) {
      rows.push({kind: 'Frame label', name: l.name, text: '', copy: l.name,
        detail: (l.sprite < 0 ? 'Main timeline' : 'Sprite ' + l.sprite) + ', frame ' + l.frame});
    });
    return rows;
  }
  function filterRows(rows, q) {
    q = String(q || '').trim().toLowerCase();
    if (!q) return rows;
    return rows.filter(function (r) {
      return [r.kind, r.name, r.text, r.detail].some(function (s) { return String(s || '').toLowerCase().indexOf(q) >= 0; });
    });
  }
  function stripMarkup(s) {
    return String(s || '').replace(/<br\s*\/?>/gi, '\n').replace(/<[^>]*>/g, '').replace(/&lt;/g, '<').replace(/&gt;/g, '>')
      .replace(/&quot;/g, '"').replace(/&apos;/g, '\'').replace(/&amp;/g, '&');
  }

  /* The movie as a scene: characters, the root timeline and per-instance timeline state. Scripts do not run;
     a timeline plays until a frame whose actions stop it. */
  function makeScene(draw, info) {
    return {chars: draw.chars || [], root: draw.root, width: info.width || 0, height: info.height || 0,
      fps: info.fps || 30, images: {}, atlas: null, atlasScale: 1, tinted: {}};
  }
  function newState(scene, sprite) {
    var st = {spr: sprite, frame: -1, list: {}, playing: true};
    gotoFrame(scene, st, 0);
    st.playing = !stopsAt(st, 0);
    return st;
  }
  function stopsAt(st, f) { return (st.spr.st || []).indexOf(f + 1) >= 0; }
  function childState(scene, id) {
    var ch = scene.chars[id];
    return ch && ch.k === 'sprite' ? newState(scene, ch) : null;
  }
  function applyFrame(scene, st, f) {
    var cmds = (st.spr.fr || [])[f] || [];
    cmds.forEach(function (c) {
      if (c.r !== undefined) { delete st.list[c.r]; return; }
      var cur = st.list[c.d];
      if (c.mv && cur) {
        if (c.c !== undefined && c.c !== cur.c) { cur.c = c.c; cur.child = childState(scene, c.c); }
        if (c.m) cur.m = c.m;
        if (c.x) cur.x = c.x;
        if (c.ra !== undefined) cur.ra = c.ra;
        if (c.n !== undefined) cur.n = c.n;
        if (c.cd !== undefined) cur.cd = c.cd;
        if (c.bl !== undefined) cur.bl = c.bl;
        if (c.fl !== undefined) cur.fl = c.fl;
      } else if (c.c !== undefined) {
        st.list[c.d] = {c: c.c, m: c.m || ID, x: c.x || null, ra: c.ra || 0, n: c.n || '', cd: c.cd || 0, bl: c.bl || 0,
          fl: c.fl || null, child: childState(scene, c.c)};
      }
    });
  }
  /* Moves a timeline to frame f (0-based), replaying from the start when going back. */
  function gotoFrame(scene, st, f) {
    var count = Math.max(1, st.spr.fc || 1);
    f = clamp(f, 0, count - 1);
    if (f < st.frame) { st.list = {}; st.frame = -1; }
    while (st.frame < f) { st.frame++; applyFrame(scene, st, st.frame); }
  }
  /* One tick: every playing timeline advances a frame (looping at its end), then its children tick. */
  function stepState(scene, st) {
    var count = Math.max(1, st.spr.fc || 1);
    if (st.playing && count > 1) {
      if (st.frame + 1 >= count) gotoFrame(scene, st, 0);
      else { st.frame++; applyFrame(scene, st, st.frame); }
      if (stopsAt(st, st.frame)) st.playing = false;
    }
    Object.keys(st.list).forEach(function (d) { var it = st.list[d]; if (it && it.child) stepState(scene, it.child); });
  }
  /* The 0-based frame of sprite `id`'s roll-on label (labels count frames from 1), preferring the front one;
     -1 without one. */
  function rollOnFrame(labels, id) {
    var best = null;
    (labels || []).forEach(function (l) {
      if (l.sprite !== id || !/^rollOn/i.test(l.name)) return;
      if (!best || (/front/i.test(l.name) && !/front/i.test(best.name))) best = l;
    });
    return best ? Math.max(0, best.frame - 1) : -1;
  }
  /* The named instances placed on the root timeline at its current frame, by name. */
  function rootInstances(st) {
    var out = {};
    Object.keys(st.list).forEach(function (d) { var it = st.list[d]; if (it.n) out[it.n] = it; });
    return out;
  }
  /* Axis-aligned bounds of a character drawn through M (shapes, morphs and text fields; null when empty). */
  function charBounds(scene, id, child, M, ratio) {
    var ch = scene.chars[id], box = null;
    function add(x, y) {
      var p = apply(M, x, y);
      if (!box) box = [p[0], p[1], p[0], p[1]];
      else { box[0] = Math.min(box[0], p[0]); box[1] = Math.min(box[1], p[1]); box[2] = Math.max(box[2], p[0]); box[3] = Math.max(box[3], p[1]); }
    }
    if (!ch) return null;
    if (ch.k === 'morph') {
      var mb = lerpArr(ch.b, ch.b2, clamp(ratio || 0, 0, 1));
      if (mb && mb.length >= 4) { add(mb[0], mb[1]); add(mb[2], mb[1]); add(mb[0], mb[3]); add(mb[2], mb[3]); }
    } else if ((ch.k === 'shape' || ch.k === 'edit' || ch.k === 'text') && ch.b) {
      add(ch.b[0], ch.b[1]); add(ch.b[2], ch.b[1]); add(ch.b[0], ch.b[3]); add(ch.b[2], ch.b[3]);
    } else if (ch.k === 'image') { add(0, 0); add(ch.w, ch.h); }
    else if (ch.k === 'sprite' && child) {
      Object.keys(child.list).forEach(function (d) {
        var it = child.list[d], b = charBounds(scene, it.c, it.child, mul(M, it.m), it.ra);
        if (b) { add(b[0], b[1]); add(b[2], b[3]); }
      });
    }
    return box;
  }

  /* ---------------------------------------------------------------- DOM helpers */

  function q(el, sel) { return el && el.querySelector ? el.querySelector(sel) : null; }
  function qa(el, sel) { return el && el.querySelectorAll ? Array.prototype.slice.call(el.querySelectorAll(sel)) : []; }
  function on(el, ev, fn) { if (el && el.addEventListener) el.addEventListener(ev, fn); }
  function token(name) {
    if (typeof getComputedStyle !== 'function' || typeof document === 'undefined' || !document.documentElement) return '';
    try { return getComputedStyle(document.documentElement).getPropertyValue(name).trim(); } catch (e) { return ''; }
  }
  function dpr() { return typeof window !== 'undefined' && window.devicePixelRatio ? window.devicePixelRatio : 1; }
  function sizeOf(el) {
    var w = el && el.clientWidth, h = el && el.clientHeight;
    return {w: w > 0 ? w : 640, h: h > 0 ? h : 400};
  }
  function newCanvas(w, h) {
    if (typeof document === 'undefined' || !document.createElement) return null;
    var c = document.createElement('canvas');
    if (!c || !c.getContext) return null;
    c.width = Math.max(1, Math.ceil(w)); c.height = Math.max(1, Math.ceil(h));
    return c;
  }
  function ctx2d(c) { try { return c && c.getContext ? c.getContext('2d') : null; } catch (e) { return null; } }
  /* Sizes a canvas to its box at device resolution; returns the 2D context (scaled to CSS pixels) or null. */
  function fitCanvas(cv, w, h) {
    var r = dpr();
    if (!cv) return null;
    cv.width = Math.max(1, Math.round(w * r));
    cv.height = Math.max(1, Math.round(h * r));
    if (cv.style) { cv.style.width = w + 'px'; cv.style.height = h + 'px'; }
    var g = ctx2d(cv);
    if (g && g.setTransform) g.setTransform(r, 0, 0, r, 0, 0);
    return g;
  }
  function loadImage(uri, ctx, done) {
    if (typeof Image === 'undefined' || !uri) { done(null); return; }
    var img = new Image();
    img.onload = function () { if (ctx.alive()) done(img); };
    img.onerror = function () { if (ctx.alive()) done(null); };
    img.src = uri;
  }
  /* An image (or a region of it) multiplied by an RGB colour, keeping its alpha. */
  function tintedCopy(src, sx, sy, sw, sh, rgb) {
    var c = newCanvas(sw, sh), g = ctx2d(c);
    if (!g) return null;
    g.drawImage(src, sx, sy, sw, sh, 0, 0, sw, sh);
    if (rgb && (rgb[0] !== 255 || rgb[1] !== 255 || rgb[2] !== 255)) {
      g.globalCompositeOperation = 'multiply';
      g.fillStyle = 'rgb(' + rgb[0] + ',' + rgb[1] + ',' + rgb[2] + ')';
      g.fillRect(0, 0, sw, sh);
      g.globalCompositeOperation = 'destination-in';
      g.drawImage(src, sx, sy, sw, sh, 0, 0, sw, sh);
      g.globalCompositeOperation = 'source-over';
    }
    return c;
  }
  function backdropValue(mode) {
    /* Dark and light come from the theme's own text and background colours, whichever is darker or lighter. */
    var text = cssToHex(token('--text')), bg = cssToHex(token('--bg'));
    var textDark = text && bg ? luminance(text) < luminance(bg) : false;
    if (mode === 'dark') return textDark ? 'var(--text)' : 'var(--bg)';
    if (mode === 'light') return textDark ? 'var(--bg)' : 'var(--text)';
    return '';
  }
  function toolButton(attr, value, label, title, pressed) {
    return '<button type="button" class="btn tl-tool" ' + attr + '="' + esc(value) + '" aria-pressed="' + (pressed ? 'true' : 'false')
      + '" title="' + esc(title) + '">' + label + '</button>';
  }
  function wireToggle(el, attr, ctx, set) {
    var buttons = qa(el, '[' + attr + ']');
    buttons.forEach(function (b) {
      on(b, 'click', function () {
        var v = b.getAttribute(attr);
        buttons.forEach(function (o) { o.setAttribute('aria-pressed', String(o === b)); });
        set(v);
      });
    });
  }
  function empty(strong, p) {
    return '<div class="ab-stage-empty">' + (strong ? '<strong>' + esc(strong) + '</strong>' : '') + (p ? '<p>' + esc(p) + '</p>' : '') + '</div>';
  }
  function kv(rows) {
    return '<dl class="ab-media-kv">' + rows.filter(function (r) { return r && r[1] !== undefined && r[1] !== ''; }).map(function (r) {
      return '<dt>' + esc(r[0]) + '</dt><dd' + (r[2] ? ' class="mono"' : '') + '>' + esc(r[1]) + '</dd>';
    }).join('') + '</dl>';
  }
  function copyButton(text, title) {
    return '<button type="button" class="btn icon icon-button" data-media-copy="' + esc(text) + '" title="' + esc(title)
      + '" aria-label="' + esc(title) + '">';
  }
  function wireCopies(el, ctx) {
    qa(el, '[data-media-copy]').forEach(function (b) {
      on(b, 'click', function (e) { if (e && e.stopPropagation) e.stopPropagation(); ctx.copy(b.getAttribute('data-media-copy')); });
    });
  }
  function relatedFlag(ctx) { return ctx.assetKind & KIND_FLAGS; }

  /* ---------------------------------------------------------------- the SWF renderer */

  /* The atlas image of character `id` multiplied by its channel scale and the instance's colour multiply. */
  function imageFor(scene, id, cx) {
    var ch = scene.chars[id];
    if (!ch || ch.k !== 'image' || !scene.atlas) return null;
    var k = scene.atlasScale || 1, cs = ch.cs || [1, 1, 1, 1];
    var rgb = [0, 1, 2].map(function (i) { return Math.round(clamp(255 * cs[i] * (cx ? cx.m[i] : 1), 0, 255)); });
    var key = id + '|' + rgb.join(',');
    if (scene.tinted[key] === undefined) {
      var w = Math.max(1, Math.round(ch.w / k)), h = Math.max(1, Math.round(ch.h / k));
      scene.tinted[key] = tintedCopy(scene.atlas, Math.round(ch.x / k), Math.round(ch.y / k), w, h, rgb) || null;
    }
    return scene.tinted[key];
  }
  function trianglePath(g, v, idx) {
    g.beginPath();
    for (var i = 0; i + 2 < idx.length; i += 3) {
      var a = idx[i] * 2, b = idx[i + 1] * 2, c = idx[i + 2] * 2;
      g.moveTo(v[a], v[a + 1]); g.lineTo(v[b], v[b + 1]); g.lineTo(v[c], v[c + 1]); g.closePath();
    }
  }
  function alphaOf(cx) { return cx ? clamp(cx.m[3] + cx.a[3] / 255, 0, 1) : 1; }
  function drawShape(g, scene, ch, M, cx) {
    (ch.f || []).forEach(function (f) {
      if (!f.i || f.i.length < 3) return;
      g.save();
      g.setTransform(M[0], M[1], M[2], M[3], M[4], M[5]);
      trianglePath(g, f.v, f.i);
      if (f.t === 0) {
        g.fillStyle = cssColor(cxColor(cx, f.c));
        g.fill();
      } else if (f.t === 1 && f.gr && f.gr.length) {
        var G = fillMatrix(f.m, false);
        g.transform(G[0], G[1], G[2], G[3], G[4], G[5]);
        var grad = f.s >= 2 ? g.createRadialGradient(0, 0, 0, 0, 0, 819.2) : g.createLinearGradient(-819.2, 0, 819.2, 0);
        f.gr.forEach(function (s) { grad.addColorStop(clamp(s[0] / 255, 0, 1), cssColor(cxColor(cx, [s[1], s[2], s[3], s[4]]))); });
        g.fillStyle = grad;
        g.fill();
      } else if (f.t === 4) {
        var img = imageFor(scene, f.bm, cx), ich = scene.chars[f.bm];
        if (img && ich) {
          var B = fillMatrix(f.m, true);
          g.clip();
          g.transform(B[0], B[1], B[2], B[3], B[4], B[5]);
          g.globalAlpha *= alphaOf(cx);
          g.imageSmoothingEnabled = f.s < 2;
          g.drawImage(img, 0, 0, ich.w, ich.h);
        }
      }
      g.restore();
    });
    (ch.l || []).forEach(function (l) {
      g.save();
      g.setTransform(M[0], M[1], M[2], M[3], M[4], M[5]);
      var col = cssColor(cxColor(cx, l.c));
      if (l.i && l.i.length >= 3) { trianglePath(g, l.v, l.i); g.fillStyle = col; g.fill(); }
      else if (l.v && l.v.length >= 4) {
        g.beginPath();
        g.moveTo(l.v[0], l.v[1]);
        for (var k = 2; k + 1 < l.v.length; k += 2) g.lineTo(l.v[k], l.v[k + 1]);
        g.strokeStyle = col; g.lineWidth = Math.max(l.w, 0.5); g.stroke();
      }
      g.restore();
    });
  }
  function drawEdit(g, ch, M, cx, font) {
    var b = ch.b || [0, 0, 0, 0], text = stripMarkup(ch.text);
    if (!text) return;
    g.save();
    g.setTransform(M[0], M[1], M[2], M[3], M[4], M[5]);
    g.beginPath(); g.rect(b[0], b[1], b[2] - b[0], b[3] - b[1]); g.clip();
    var size = Math.max(1, ch.size || 12);
    g.font = size + 'px ' + font;
    g.fillStyle = cssColor(cxColor(cx, ch.color || [255, 255, 255, 255]));
    g.textBaseline = 'top';
    var align = ['left', 'right', 'center', 'left'][ch.align] || 'left';
    g.textAlign = align;
    var x = align === 'center' ? (b[0] + b[2]) / 2 : align === 'right' ? b[2] - 2 : b[0] + 2;
    text.split(/\r\n?|\n/).forEach(function (line, i) { g.fillText(line, x, b[1] + 2 + i * size * 1.15); });
    g.restore();
  }
  function drawStaticText(g, scene, ch, M, cx, font) {
    var recs = ch.r || [], glys = ch.g || [];
    if (!recs.length || !glys.length) return;
    var T = ch.m ? mul(M, fillMatrix(ch.m, false)) : M;
    g.save();
    g.setTransform(T[0], T[1], T[2], T[3], T[4], T[5]);
    g.textBaseline = 'alphabetic';
    g.textAlign = 'left';
    recs.forEach(function (rec) {
      var fontCh = scene.chars[rec[0]], codes = (fontCh && fontCh.g) || [];
      var col = rec[1] || [255, 255, 255, 255], x = rec[2] || 0, y = rec[3] || 0;
      var size = Math.max(1, rec[4] || 12), first = rec[5] || 0, num = rec[6] || 0;
      g.font = size + 'px ' + font;
      g.fillStyle = cssColor(cxColor(cx, col));
      for (var i = 0; i < num && first + i < glys.length; i++) {
        var gl = glys[first + i], code = codes[gl[0]];
        if (code && code >= 32) g.fillText(String.fromCodePoint(code), x, y);
        x += gl[1] || 0;
      }
    });
    g.restore();
  }
  /* Draws a character through M; sprites draw their display list in depth order with clip layers. */
  function drawChar(g, scene, id, child, M, cx, depth, font, ratio) {
    var ch = scene.chars[id];
    if (!ch || depth > 24) return;
    if (ch.k === 'shape') drawShape(g, scene, ch, M, cx);
    else if (ch.k === 'morph') drawShape(g, scene, morphShape(ch, ratio), M, cx);
    else if (ch.k === 'edit') drawEdit(g, ch, M, cx, font);
    else if (ch.k === 'text') drawStaticText(g, scene, ch, M, cx, font);
    else if (ch.k === 'image') {
      var img = imageFor(scene, id, cx);
      if (img) { g.save(); g.setTransform(M[0], M[1], M[2], M[3], M[4], M[5]); g.globalAlpha *= alphaOf(cx); g.drawImage(img, 0, 0, ch.w, ch.h); g.restore(); }
    } else if (ch.k === 'sprite' && child) drawList(g, scene, child, M, cx, depth + 1, font);
  }
  function clipPath(g, scene, id, child, M, depth, ratio) {
    var ch = scene.chars[id];
    if (!ch || depth > 24) return;
    if (ch.k === 'morph') ch = morphShape(ch, ratio);
    if (ch.k === 'shape') {
      g.setTransform(M[0], M[1], M[2], M[3], M[4], M[5]);
      (ch.f || []).forEach(function (f) {
        for (var i = 0; f.i && i + 2 < f.i.length; i += 3) {
          var a = f.i[i] * 2, b = f.i[i + 1] * 2, c = f.i[i + 2] * 2;
          g.moveTo(f.v[a], f.v[a + 1]); g.lineTo(f.v[b], f.v[b + 1]); g.lineTo(f.v[c], f.v[c + 1]); g.closePath();
        }
      });
    } else if (ch.k === 'sprite' && child) {
      Object.keys(child.list).forEach(function (d) { var it = child.list[d]; clipPath(g, scene, it.c, it.child, mul(M, it.m), depth + 1, it.ra); });
    }
  }
  function drawList(g, scene, st, M, cx, depth, font) {
    var depths = Object.keys(st.list).map(Number).sort(function (a, b) { return a - b; }), clips = [];
    depths.forEach(function (d) {
      while (clips.length && d > clips[clips.length - 1]) { g.restore(); clips.pop(); }
      var it = st.list[d], Mi = mul(M, it.m), cxi = cxCompose(cx, cxFromPlace(it.x));
      if (it.fl) cxi = filterColorMatrix(cxi, it.fl);
      /* Show hidden parts: every level keeps full alpha, so parts the scripts would fade in are drawn too. */
      if (scene.reveal && cxi) cxi = {m: [cxi.m[0], cxi.m[1], cxi.m[2], 1], a: [cxi.a[0], cxi.a[1], cxi.a[2], 0]};
      if (it.cd) {
        g.save();
        g.beginPath();
        clipPath(g, scene, it.c, it.child, Mi, depth, it.ra);
        g.setTransform(1, 0, 0, 1, 0, 0);
        g.clip();
        clips.push(it.cd);
        return;
      }
      var op = blendOp(it.bl), fcss = it.fl ? filterCss(it.fl, cxi) : '';
      var needSave = op !== 'source-over' || !!fcss;
      if (needSave) {
        g.save();
        if (op !== 'source-over') g.globalCompositeOperation = op;
        if (fcss) g.filter = fcss;
      }
      drawChar(g, scene, it.c, it.child, Mi, cxi, depth, font, it.ra);
      if (needSave) g.restore();
    });
    while (clips.length) { g.restore(); clips.pop(); }
  }

  /* ---------------------------------------------------------------- shared stage state */

  function media(ctx) { return ctx.media || (ctx.media = {}); }
  /* Text fields draw in the page's own UI font stack: the movie's fonts are glyph shapes, not installed fonts. */
  var UI_FONT = '"Segoe UI", Tahoma, Arial, sans-serif';
  function uiFont() { return UI_FONT; }

  function pref(ctx, key, def) { return ctx && typeof ctx.getPref === 'function' ? ctx.getPref(key, def) : def; }
  function savePref(ctx, key, val) { if (ctx && typeof ctx.setPref === 'function') ctx.setPref(key, val); }
  function iconInit(ctx, s) {
    if (!s.zoom) { var z = pref(ctx, 'media.icon.zoom', 'fit'); s.zoom = (z === '1' || z === '2') ? z : 'fit'; }
    if (!s.bg) { var b = pref(ctx, 'media.icon.bg', 'checker'); s.bg = (b === 'dark' || b === 'light') ? b : 'checker'; }
    if (!s.tint) { var t = pref(ctx, 'media.icon.tint', '#ffffff'); s.tint = /^#[0-9a-f]{6}$/i.test(String(t)) ? t : '#ffffff'; }
    if (s.guide === undefined) s.guide = !!pref(ctx, 'media.icon.guide', false);
  }
  function fontInit(ctx, s) {
    if (!s.view) { var v = pref(ctx, 'media.font.view', 'tester'); s.view = v === 'atlas' ? 'atlas' : 'tester'; }
    if (!s.size) { var sz = pref(ctx, 'media.font.size', 'fit'); s.size = ['1','1.5','2'].indexOf(sz) >= 0 ? sz : 'fit'; }
    if (s.sample === undefined) { var smp = pref(ctx, 'media.font.sample', SAMPLE_TEXT); s.sample = typeof smp === 'string' ? smp : SAMPLE_TEXT; }
    if (!s.align) { var al = pref(ctx, 'media.font.align', 'left'); s.align = (al === 'center' || al === 'right') ? al : 'left'; }
    if (!s.color) { var col = pref(ctx, 'media.font.color', ''); s.color = /^#[0-9a-f]{6}$/i.test(String(col)) ? col : (cssToHex(token('--text')) || '#ffffff'); }
  }
  function swfInit(ctx, s) {
    if (!s.view) { s.view = 'overview'; s.list = 'overview'; s.folded = true; }
    if (s.reveal === undefined) s.reveal = !!pref(ctx, 'media.swf.reveal', false);
  }

  /* ================================================================ icons */

  function iconMount(canvas, ctx) {
    var s = media(ctx);
    iconInit(ctx, s);
    canvas.innerHTML = '<div class="ab-media-view ab-media-bg-checker" data-media="view" tabindex="0" role="img" aria-label="Icon preview">'
      + '<canvas class="ab-media-canvas" data-media="cv"></canvas>'
      + '<div class="ab-media-guide" data-media="guide" hidden aria-hidden="true"></div>'
      + '<span class="ab-dims" data-media="dims"></span>'
      + '<div class="ab-media-note" data-media="note">Reading the icon...</div></div>';
    s.viewEl = q(canvas, '[data-media="view"]'); s.cv = q(canvas, '[data-media="cv"]');
    s.note = q(canvas, '[data-media="note"]'); s.dims = q(canvas, '[data-media="dims"]'); s.guideEl = q(canvas, '[data-media="guide"]');
    iconBackdrop(ctx);
    iconRequest(ctx, '');
  }
  function iconRequest(ctx, role) {
    var s = media(ctx);
    ctx.request('inspect', {action: 'icon', args: role ? {role: role} : {}}, function (res) {
      if (!res.ok) { s.info = null; iconNote(ctx, res.error || 'This icon could not be read.'); ctx.refreshInspector(); return; }
      s.info = res.data || {};
      var imgs = s.info.images || [];
      var shown = imgs.filter(function (i) { return i.uri; })[0] || imgs.filter(function (i) { return i.vt; })[0] || null;
      s.role = shown ? shown.role : '';
      s.shown = shown;
      s.img = null;
      if (shown && shown.uri) {
        loadImage(shown.uri, ctx, function (img) { s.img = img; s.imgW = shown.w; s.imgH = shown.h; iconNote(ctx, img ? '' : 'This image could not be shown.'); iconDraw(ctx); });
      } else if (shown && shown.vt) {
        iconVtPreview(ctx, shown.material);
      } else if (!s.info.reticle) {
        iconNote(ctx, imgs.length ? 'This icon\'s image is not in the game\'s files.' : 'This icon names no image.');
      }
      if (s.info.reticle) reticleLoad(ctx);
      ctx.refreshInspector();
      ctx.refreshHeader();
    });
  }
  /* A virtual-texture-only icon: the page's material preview transport draws it. */
  function iconVtPreview(ctx, material) {
    var s = media(ctx);
    s.vtName = material;
    iconNote(ctx, 'Drawing the material preview...');
    ctx.post({cmd: 'requestPreview', name: material, assetKind: 0});
  }
  function iconMessage(msg, ctx) {
    var s = media(ctx);
    if (!s.vtName || msg.name !== s.vtName) return;
    if (msg.kind === 'previewRequested') {
      if (!msg.ok) { s.vtName = ''; iconNote(ctx, 'The material preview is not available for this icon.'); return; }
    } else if (msg.kind === 'previewImage') {
      if (msg.ok && msg.uri) {
        s.vtName = '';
        loadImage(msg.uri, ctx, function (img) {
          s.img = img;
          s.imgW = img ? img.naturalWidth || img.width : 0; s.imgH = img ? img.naturalHeight || img.height : 0;
          iconNote(ctx, img ? '' : 'This image could not be shown.');
          iconDraw(ctx);
          ctx.refreshInspector();
        });
      } else if (msg.reason) { s.vtName = ''; iconNote(ctx, msg.reason); }
    }
  }
  function iconNote(ctx, text) {
    var s = media(ctx);
    if (s.note) { s.note.textContent = text || ''; s.note.hidden = !text; }
  }
  function iconBackdrop(ctx) {
    var s = media(ctx);
    if (!s.viewEl) return;
    ['checker', 'dark', 'light'].forEach(function (m) { s.viewEl.classList.toggle('ab-media-bg-' + m, m === s.bg); });
    if (s.viewEl.style) s.viewEl.style.background = backdropValue(s.bg);
    if (s.guideEl) s.guideEl.hidden = !s.guide;
  }
  function iconDraw(ctx) {
    var s = media(ctx);
    if (!s.viewEl || !s.cv) return;
    var box = sizeOf(s.viewEl);
    if (s.reticle && s.reticle.scene && s.reticle.pick) { reticleDraw(ctx, box); return; }
    if (!s.img || !s.imgW) { fitCanvas(s.cv, 1, 1); if (s.dims) s.dims.textContent = ''; return; }
    var w = s.imgW, h = s.imgH, k = s.zoom === '2' ? 2 : s.zoom === '1' ? 1 : Math.max(0.05, Math.min((box.w - 24) / w, (box.h - 24) / h));
    var cw = Math.max(1, Math.round(w * k)), ch = Math.max(1, Math.round(h * k));
    var g = fitCanvas(s.cv, cw, ch);
    if (s.dims) s.dims.textContent = w + ' x ' + h + (s.shown && s.shown.fullW && s.shown.fullW !== w ? ' (of ' + s.shown.fullW + ' x ' + s.shown.fullH + ')' : '')
      + (k !== 1 ? ', ' + fmtNum(k * 100) + '%' : '');
    if (!g) return;
    var rgb = hexRgb(s.tint), key = s.tint + '|' + w + 'x' + h;
    if (s.tintKey !== key || !s.tintImg) { s.tintImg = tintedCopy(s.img, 0, 0, w, h, rgb); s.tintKey = key; }
    g.imageSmoothingEnabled = k < 1;
    g.clearRect(0, 0, cw, ch);
    g.drawImage(s.tintImg || s.img, 0, 0, cw, ch);
  }

  /* ---- reticles: the HUD reticle movie, matched by name ---- */
  function reticleLoad(ctx) {
    var s = media(ctx), r = s.info.reticle;
    s.reticle = {movie: r.movie, style: r.style, names: [], pick: null, exact: false, scene: null, note: 'Reading the reticle movie...'};
    iconNote(ctx, s.reticle.note);
    var params = {name: r.movie, assetKind: KIND_SWF | relatedFlag(ctx), action: 'swf', args: {draw: 1}};
    ctx.request('inspect', params, function (res) {
      if (!res.ok || !res.data || !res.data.draw) {
        s.reticle.note = res.ok ? 'The reticle movie is too large to draw here.' : res.error;
        iconNote(ctx, s.img ? '' : s.reticle.note);
        ctx.refreshInspector();
        return;
      }
      var d = res.data, scene = makeScene(d.draw, d);
      var root = newState(scene, scene.root), inst = rootInstances(root);
      s.reticle.scene = scene; s.reticle.root = root; s.reticle.inst = inst;
      s.reticle.names = Object.keys(inst).filter(function (n) { var it = inst[n]; return scene.chars[it.c] && scene.chars[it.c].k === 'sprite'; }).sort();
      var m = matchReticle(r.style, s.reticle.names);
      s.reticle.pick = m ? m.name : null; s.reticle.exact = !!(m && m.exact);
      s.reticle.labels = d.labels || [];
      reticleShow(s.reticle);
      s.reticle.note = m ? '' : 'No shape in the reticle movie carries this style\'s name. Pick one in the inspector.';
      iconNote(ctx, s.reticle.note);
      ctx.request('inspect', {name: r.movie, assetKind: KIND_SWF | relatedFlag(ctx), action: 'swfatlas'}, function (at) {
        if (!at.ok || !at.data) { iconDraw(ctx); return; }
        scene.atlasScale = at.data.scale || 1;
        loadImage(at.data.uri, ctx, function (img) { scene.atlas = img; scene.tinted = {}; iconDraw(ctx); });
      });
      iconDraw(ctx);
      /* A reticle shape with a timeline of its own keeps playing while it is shown. */
      reticlePlayback(ctx);
      ctx.refreshInspector();
    });
  }
  /* A reticle shape waits hidden on its first frame until the HUD jumps to its roll-on label; do the same so it
     fades in and stops where the game shows it. */
  function reticleShow(r) {
    var it = r.inst && r.inst[r.pick], child = it && it.child;
    if (!child) return;
    var frame = rollOnFrame(r.labels, it.c);
    if (frame < 0) return;
    gotoFrame(r.scene, child, 0);
    gotoFrame(r.scene, child, frame);
    child.playing = !stopsAt(child, child.frame);
  }
  function reticleDraw(ctx, box) {
    var s = media(ctx), r = s.reticle, it = r.inst[r.pick];
    var g = fitCanvas(s.cv, box.w, box.h);
    if (s.dims) s.dims.textContent = '';
    if (!g || !it) return;
    /* The shape at its own scale and rotation with its origin (the point the HUD centres on the screen) in the
       middle of the stage: the placement's translation is dropped. */
    var M0 = [it.m[0], it.m[1], it.m[2], it.m[3], 0, 0];
    var b = charBounds(r.scene, it.c, it.child, M0) || [-32, -32, 32, 32];
    var bw = Math.max(1, b[2] - b[0]), bh = Math.max(1, b[3] - b[1]);
    var ex = Math.max(1, Math.abs(b[0]), Math.abs(b[2])), ey = Math.max(1, Math.abs(b[1]), Math.abs(b[3]));
    var k = s.zoom === '2' ? 2 : s.zoom === '1' ? 1 : Math.max(0.1, Math.min((box.w / 2 - 12) / ex, (box.h / 2 - 12) / ey, 8));
    var r0 = dpr(), view = [r0 * k, 0, 0, r0 * k, r0 * box.w / 2, r0 * box.h / 2];
    var off = newCanvas(box.w * r0, box.h * r0), og = ctx2d(off) || g;
    if (og !== g) og.setTransform(1, 0, 0, 1, 0, 0);
    drawChar(og, r.scene, it.c, it.child, mul(view, M0), cxFromPlace(it.x), 0, uiFont());
    if (og !== g) {
      var rgb = hexRgb(s.tint), tinted = tintedCopy(off, 0, 0, off.width, off.height, rgb) || off;
      g.setTransform(1, 0, 0, 1, 0, 0);
      g.drawImage(tinted, 0, 0);
      g.setTransform(r0, 0, 0, r0, 0, 0);
    }
    if (s.dims) s.dims.textContent = fmtNum(bw) + ' x ' + fmtNum(bh) + (k !== 1 ? ', ' + fmtNum(k * 100) + '%' : '');
  }
  function reticlePlayback(ctx) {
    var s = media(ctx), scene = s.reticle && s.reticle.scene;
    if (s.tick) { clearInterval(s.tick); s.tick = 0; }
    var item = scene && s.reticle.inst[s.reticle.pick];
    if (s.hidden || !item || !item.child || item.child.spr.fc < 2 || !item.child.playing) return;
    s.tick = setInterval(function () { if (ctx.alive()) reticleTick(ctx); }, 1000 / Math.max(1, Math.min(60, scene.fps)));
  }
  function reticleTick(ctx) {
    var s = media(ctx), r = s.reticle;
    if (!r || !r.scene || !r.pick) return;
    var it = r.inst[r.pick];
    if (it && it.child && it.child.spr.fc > 1 && it.child.playing) { stepState(r.scene, it.child); iconDraw(ctx); }
    if (!it || !it.child || !it.child.playing) reticlePlayback(ctx);
  }

  function iconToolbar(el, ctx) {
    var s = media(ctx), reticle = ctx.path && /^weaponreticle\//i.test(ctx.path);
    iconInit(ctx, s);
    el.innerHTML = toolButton('data-media-zoom', 'fit', 'Fit', 'Scale the icon to the stage', s.zoom === 'fit')
      + toolButton('data-media-zoom', '1', '1:1', 'One texel per pixel', s.zoom === '1')
      + toolButton('data-media-zoom', '2', '2x', 'Two pixels per texel', s.zoom === '2')
      + '<span class="tl-tool-sep"></span>'
      + '<select data-media="background" aria-label="Background" title="Background">'
      + '<option value="checker">Transparent</option><option value="dark">Dark</option><option value="light">Light</option></select>'
      + (reticle ? '<span class="tl-tool-sep"></span>' + toolButton('data-media-guide', '1', ctx.iconSvg('crosshair') + '<span>Crosshair guide</span>',
        'Show the screen centre the reticle sits on', !!s.guide) : '');
    wireToggle(el, 'data-media-zoom', ctx, function (v) { s.zoom = v; savePref(ctx, 'media.icon.zoom', v); iconDraw(ctx); });
    var bg = q(el, '[data-media="background"]');
    if (bg) bg.value = s.bg;
    on(bg, 'change', function () { s.bg = bg.value; savePref(ctx, 'media.icon.bg', s.bg); iconBackdrop(ctx); });
    var gb = q(el, '[data-media-guide]');
    on(gb, 'click', function () { s.guide = !s.guide; savePref(ctx, 'media.icon.guide', s.guide); gb.setAttribute('aria-pressed', String(s.guide)); iconBackdrop(ctx); });
  }
  function iconInspector(el, ctx) {
    var s = media(ctx), d = s.info;
    var h = '<section class="ab-card ab-media-card"><h3>HUD tint</h3>'
      + '<label class="ab-field">'
      + '<span class="ab-media-row"><input type="color" data-media="tint" value="' + esc(s.tint || '#ffffff') + '" aria-label="Tint color">'
      + '<button type="button" class="btn" data-media="tintReset" title="Back to white">Reset</button></span></label></section>';
    if (d) {
      var imgs = d.images || [];
      if (imgs.length) {
        h += '<section class="ab-card ab-media-card"><h3>Images</h3>' + imgs.map(function (im) {
          var label = {paletteIcon: 'Palette icon', modelIcon: 'Model icon', image: 'Tile image'}[im.role] || im.role;
          var state = im.uri ? (im.w + ' x ' + im.h) : im.vt ? 'Virtual texture' : im.why || (im.hasMaterial ? 'No image' : 'Not in the game\'s files');
          if (imgs.length === 1) return kv([['Role', label], ['Image', state]]);
          return '<div class="ab-sect"><label class="ab-opt"><input type="radio" name="abMediaRole" value="' + esc(im.role) + '"'
            + (s.role === im.role ? ' checked' : '') + (im.image || im.vt ? '' : ' disabled') + '><span>' + esc(label)
            + '<span class="why mono">' + esc(im.material) + '</span><span class="why">' + esc(state) + '</span></span></label></div>';
        }).join('') + '</section>';
      }
      if (s.reticle) {
        var r = s.reticle;
        h += '<section class="ab-card ab-media-card"><h3>Reticle</h3>' + kv([['Style', r.style || 'None', true], ['Movie', r.movie, true]])
          + (r.names.length ? '<label class="ab-field"><span>Shape</span><select data-media="shape" aria-label="Reticle shape">'
            + '<option value="">None</option>' + r.names.map(function (n) {
              return '<option value="' + esc(n) + '"' + (n === r.pick ? ' selected' : '') + '>' + esc(n) + '</option>';
            }).join('') + '</select></label>' : '<p class="ab-description">' + esc(r.note || 'Reading the reticle movie...') + '</p>')
          + '</section>';
      }
      var fields = (d.fields || []).filter(function (f) { return f[0] !== 'paletteIcon' && f[0] !== 'modelIcon' && f[0] !== 'image'; });
      if (fields.length) {
        h += '<section class="ab-card ab-media-card"><h3>Settings</h3>' + kv(fields.map(function (f) { return [f[0], f[1], true]; })) + '</section>';
      }
    }
    el.innerHTML = h;
    var tint = q(el, '[data-media="tint"]');
    on(tint, 'input', function () { s.tint = tint.value; savePref(ctx, 'media.icon.tint', s.tint); iconDraw(ctx); });
    on(q(el, '[data-media="tintReset"]'), 'click', function () { s.tint = '#ffffff'; savePref(ctx, 'media.icon.tint', '#ffffff'); if (tint) tint.value = '#ffffff'; iconDraw(ctx); });
    qa(el, 'input[name="abMediaRole"]').forEach(function (r) {
      on(r, 'change', function () { if (r.checked && r.value !== s.role) { s.role = r.value; iconShowRole(ctx, r.value); } });
    });
    var shape = q(el, '[data-media="shape"]');
    on(shape, 'change', function () {
      if (!s.reticle) return;
      s.reticle.pick = shape.value || null; s.reticle.exact = false;
      reticleShow(s.reticle);
      reticlePlayback(ctx);
      iconDraw(ctx);
    });
  }
  function iconShowRole(ctx, role) {
    var s = media(ctx), im = ((s.info && s.info.images) || []).filter(function (i) { return i.role === role; })[0];
    if (!im) return;
    s.img = null; s.tintImg = null; iconDraw(ctx);
    if (im.uri) { s.shown = im; loadImage(im.uri, ctx, function (img) { s.img = img; s.imgW = im.w; s.imgH = im.h; iconDraw(ctx); }); }
    else if (im.vt) { s.shown = im; iconVtPreview(ctx, im.material); }
    else if (im.image) {
      iconNote(ctx, 'Decoding the image...');
      ctx.request('inspect', {action: 'icon', args: {role: role}}, function (res) {
        var got = res.ok && ((res.data.images || []).filter(function (i) { return i.role === role; })[0]);
        if (!got || !got.uri) { iconNote(ctx, (got && got.why) || res.error || 'This image could not be shown.'); return; }
        s.shown = got;
        loadImage(got.uri, ctx, function (img) { s.img = img; s.imgW = got.w; s.imgH = got.h; iconNote(ctx, ''); iconDraw(ctx); });
      });
    }
  }
  function iconRelated(ctx) {
    var s = media(ctx), out = [], seen = {};
    function add(type, path, label) { var k = type + '|' + path; if (!path || seen[k]) return; seen[k] = 1; out.push({type: type, path: path, label: label}); }
    ((s.info && s.info.images) || []).forEach(function (im) {
      if (im.hasMaterial) add('material', im.material, 'Material ' + im.material);
      if (im.image) add('image', im.image, 'Image ' + im.image);
    });
    if (s.info && s.info.reticle) add('swf', s.info.reticle.movie, 'Reticle movie ' + s.info.reticle.movie);
    return out;
  }

  /* ================================================================ fonts */

  function fontMount(canvas, ctx) {
    var s = media(ctx);
    fontInit(ctx, s);
    canvas.innerHTML = '<div class="ab-media-view ab-media-scroll" data-media="view" tabindex="0" role="img" aria-label="Font preview">'
      + '<canvas class="ab-media-canvas" data-media="cv"></canvas>'
      + '<div class="ab-media-note" data-media="note">Reading the font...</div></div>'
      + '<div class="ab-media-readout" data-media="readout" aria-live="polite"></div>';
    s.viewEl = q(canvas, '[data-media="view"]'); s.cv = q(canvas, '[data-media="cv"]');
    s.note = q(canvas, '[data-media="note"]'); s.readout = q(canvas, '[data-media="readout"]');
    on(s.cv, 'mousemove', function (e) { fontHover(ctx, e); });
    on(s.cv, 'mouseleave', function () { s.hover = null; fontReadout(ctx); if (s.view === 'atlas') fontDraw(ctx); });
    ctx.request('inspect', {action: 'font'}, function (res) {
      if (!res.ok) { s.data = null; noteOf(s, res.error || 'This font could not be read.'); ctx.refreshInspector(); return; }
      s.data = res.data || {};
      s.font = fontModel(s.data);
      ctx.refreshInspector();
      ctx.refreshHeader();
      if (!s.data.atlas || !s.data.atlas.uri) { noteOf(s, s.data.atlasWhy || 'This font\'s glyph image could not be shown.'); return; }
      noteOf(s, 'Drawing the glyphs...');
      loadImage(s.data.atlas.uri, ctx, function (img) {
        s.atlas = img;
        noteOf(s, img ? '' : 'This font\'s glyph image could not be shown.');
        fontDraw(ctx);
      });
    });
  }
  function noteOf(s, text) { if (s.note) { s.note.textContent = text || ''; s.note.hidden = !text; } }
  function fontScale(s) { return s.size === '2' ? 2 : s.size === '1.5' ? 1.5 : 1; }
  function fontDraw(ctx) {
    var s = media(ctx);
    if (!s.font || !s.atlas || !s.cv) return;
    if (s.view === 'atlas') { fontDrawAtlas(ctx); return; }
    fontReadout(ctx);
    var px = s.font.point * fontScale(s), lay = layoutText(s.font, s.sample, px, s.align), pad = 16;
    var box = sizeOf(s.viewEl);
    if (s.size === 'fit') {
      var scale = Math.min(1, (box.w - 2 * pad - 4) / Math.max(1, lay.w), (box.h - 2 * pad - 4) / Math.max(1, lay.h));
      px *= Math.max(0.05, scale);
      lay = layoutText(s.font, s.sample, px, s.align);
    }
    var w = Math.max(lay.w + pad * 2, box.w - 4), h = Math.max(lay.h + pad * 2, 40);
    // Keep an unbroken paste or a very tall sample inside a bounded backing store.
    w = Math.min(w, 8192 / dpr()); h = Math.min(h, 8192 / dpr(), 8388608 / (w * dpr() * dpr()));
    var g = fitCanvas(s.cv, w, h);
    if (!g) return;
    var r = dpr(), ox = s.align === 'center' ? (w - lay.w) / 2 : s.align === 'right' ? w - pad - lay.w : pad;
    var off = newCanvas(w * r, h * r), og = ctx2d(off);
    if (!og) return;
    /* Overlapping glyph boxes keep the larger distance, so neighbours never cut into each other. */
    og.globalCompositeOperation = 'lighten';
    og.imageSmoothingEnabled = true;
    var k = s.font.atlasScale || 1;
    lay.quads.forEach(function (qd) {
      var gl = qd.g;
      og.drawImage(s.atlas, gl.s / k, gl.t / k, gl.w / k, gl.h / k, (ox + qd.x) * r, (pad + qd.y) * r, qd.w * r, qd.h * r);
    });
    var img;
    try { img = og.getImageData(0, 0, off.width, off.height); } catch (e) { return; }
    var rgb = hexRgb(s.color), soft = clamp(0.12 * s.font.point / (px * r), 0.02, 0.2), p = img.data;
    for (var i = 0; i < p.length; i += 4) {
      var a = s.font.df ? sdfAlpha(p[i], soft) : p[i];
      p[i] = rgb[0]; p[i + 1] = rgb[1]; p[i + 2] = rgb[2]; p[i + 3] = a;
    }
    og.putImageData(img, 0, 0);
    g.setTransform(1, 0, 0, 1, 0, 0);
    g.clearRect(0, 0, s.cv.width, s.cv.height);
    g.drawImage(off, 0, 0);
    g.setTransform(r, 0, 0, r, 0, 0);
    if (lay.missing && s.readout) s.readout.textContent = lay.missing + ' character' + (lay.missing === 1 ? ' is' : 's are') + ' not in this font.';
  }
  function fontAtlasGeom(s) {
    var box = sizeOf(s.viewEl), aw = s.data.atlas.w, ah = s.data.atlas.h;
    var k = Math.min((box.w - 16) / aw, (box.h - 16) / ah) * fontScale(s);
    k = Math.max(0.05, k);
    return {k: k, w: Math.round(aw * k), h: Math.round(ah * k)};
  }
  function fontDrawAtlas(ctx) {
    var s = media(ctx), geo = fontAtlasGeom(s), g = fitCanvas(s.cv, geo.w, geo.h);
    if (!g) return;
    g.imageSmoothingEnabled = geo.k < 1;
    g.clearRect(0, 0, geo.w, geo.h);
    g.drawImage(s.atlas, 0, 0, geo.w, geo.h);
    g.lineWidth = 1;
    g.strokeStyle = token('--accent') || g.strokeStyle;
    g.globalAlpha = 0.35;
    s.font.list.forEach(function (gl) { if (gl.w && gl.h) g.strokeRect(gl.s * geo.k + 0.5, gl.t * geo.k + 0.5, gl.w * geo.k, gl.h * geo.k); });
    g.globalAlpha = 1;
    if (s.hover) {
      g.lineWidth = 2;
      g.strokeRect(s.hover.s * geo.k, s.hover.t * geo.k, s.hover.w * geo.k, s.hover.h * geo.k);
    }
    fontReadout(ctx);
  }
  function fontHover(ctx, e) {
    var s = media(ctx);
    if (s.view !== 'atlas' || !s.font || !s.data || !s.data.atlas || !s.cv.getBoundingClientRect) return;
    var r = s.cv.getBoundingClientRect(), geo = fontAtlasGeom(s);
    var g = glyphAt(s.font, (e.clientX - r.left) / geo.k, (e.clientY - r.top) / geo.k);
    if (g !== s.hover) { s.hover = g; fontDrawAtlas(ctx); }
  }
  function fontReadout(ctx) {
    var s = media(ctx);
    if (!s.readout) return;
    if (s.view !== 'atlas') { s.readout.textContent = ''; return; }
    var g = s.hover;
    s.readout.textContent = g ? charLabel(g.code) + '   ' + g.w + ' x ' + g.h + ' px   top ' + g.top + '   left ' + g.left
      + '   advance ' + g.xSkip + '   at ' + g.s + ', ' + g.t : '';
  }
  function fontToolbar(el, ctx) {
    var s = media(ctx);
    fontInit(ctx, s);
    el.innerHTML = toolButton('data-media-fview', 'tester', ctx.iconSvg('type') + '<span>Sample</span>', 'Type text in the inspector and see it in this font', s.view === 'tester')
      + toolButton('data-media-fview', 'atlas', ctx.iconSvg('grid') + '<span>Glyph atlas</span>', 'The glyph image, with each glyph\'s metrics under the pointer', s.view === 'atlas')
      + '<span class="tl-tool-sep"></span>'
      + toolButton('data-media-size', 'fit', 'Fit', 'Fit the sample to the preview', s.size === 'fit')
      + toolButton('data-media-size', '1', '1x', 'The font\'s own size', s.size === '1')
      + toolButton('data-media-size', '1.5', '1.5x', 'One and a half times the size', s.size === '1.5')
      + toolButton('data-media-size', '2', '2x', 'Twice the size', s.size === '2');
    wireToggle(el, 'data-media-fview', ctx, function (v) { s.view = v; savePref(ctx, 'media.font.view', v); s.hover = null; fontDraw(ctx); ctx.refreshInspector(); });
    wireToggle(el, 'data-media-size', ctx, function (v) { s.size = v; savePref(ctx, 'media.font.size', v); fontDraw(ctx); });
  }
  function fontInspector(el, ctx) {
    var s = media(ctx), d = s.data;
    var h = '<section class="ab-card ab-media-card"><h3>Type tester</h3>'
      + '<label class="ab-field"><span>Sample text</span><textarea class="ab-media-sample" data-media="sample" rows="4" spellcheck="false" aria-label="Sample text">'
      + esc(s.sample !== undefined ? s.sample : SAMPLE_TEXT) + '</textarea></label>'
      + '<label class="ab-field"><span>Color</span><input type="color" data-media="color" value="' + esc(s.color || '#ffffff') + '" aria-label="Text color"></label>'
      + '<div class="ab-media-row" role="radiogroup" aria-label="Alignment">' + ['left', 'center', 'right'].map(function (a) {
        return '<label class="ab-opt"><input type="radio" name="abMediaAlign" value="' + a + '"' + (s.align === a ? ' checked' : '') + '><span>'
          + {left: 'Left', center: 'Center', right: 'Right'}[a] + '</span></label>';
      }).join('') + '</div></section>';
    if (s.view === 'atlas') h = '';
    if (d) {
      h += '<section class="ab-card ab-media-card"><h3>Font</h3>' + kv([
        ['Point size', String(d.pointSize)], ['Ascender', String(d.ascender)], ['Descender', String(d.descender)],
        ['Glyphs', String(d.glyphCount)], ['Atlas', d.atlas ? d.atlas.w + ' x ' + d.atlas.h + (d.atlas.scale > 1 ? ' (shown at 1/' + d.atlas.scale + ')' : '') : 'Not found'],
        ['Rendering', d.distanceField ? 'Distance field' : 'Coverage'], ['Atlas image', d.atlas ? d.atlas.image : '', true]]) + '</section>';
    }
    el.innerHTML = h;
    var sample = q(el, '[data-media="sample"]'), color = q(el, '[data-media="color"]');
    on(sample, 'input', function () { s.sample = sample.value; savePref(ctx, 'media.font.sample', s.sample); if (s.view === 'tester') fontDraw(ctx); });
    on(color, 'input', function () { s.color = color.value; savePref(ctx, 'media.font.color', s.color); if (s.view === 'tester') fontDraw(ctx); });
    qa(el, 'input[name="abMediaAlign"]').forEach(function (r) {
      on(r, 'change', function () { if (r.checked) { s.align = r.value; savePref(ctx, 'media.font.align', s.align); if (s.view === 'tester') fontDraw(ctx); } });
    });
  }
  function fontRelated(ctx) {
    var s = media(ctx), d = s.data, out = [];
    if (!d) return out;
    if (d.atlas && d.atlas.image) out.push({type: 'image', path: d.atlas.image, label: 'Glyph atlas ' + d.atlas.image});
    (d.materials || []).forEach(function (m) { if (m.present) out.push({type: 'material', path: m.name, label: 'Material ' + m.name}); });
    return out;
  }

  /* ================================================================ movies */

  function swfMount(canvas, transport, ctx) {
    var s = media(ctx);
    swfInit(ctx, s);
    s.filter = s.filter || '';
    canvas.innerHTML = '<div class="ab-media-swf" data-media="swf">' + empty('', 'Reading the movie...') + '</div>';
    s.host = q(canvas, '[data-media="swf"]');
    s.transport = transport;
    ctx.request('inspect', {action: 'swf', args: {draw: 1}}, function (res) {
      if (!res.ok) { s.data = null; s.host.innerHTML = empty('No movie view', res.error); ctx.refreshInspector(); return; }
      s.data = res.data || {};
      if (s.data.draw && s.data.draw.root) {
        s.scene = makeScene(s.data.draw, s.data);
        s.scene.reveal = !!s.reveal;
        s.state = newState(s.scene, s.scene.root);
        if (s.data.atlas && s.data.atlas.present) swfAtlas(ctx);
      }
      swfRender(ctx);
      swfTransport(ctx);
      ctx.refreshInspector();
      ctx.refreshHeader();
    });
  }
  function swfAtlas(ctx) {
    var s = media(ctx);
    if (s.atlasRequested) return;
    s.atlasRequested = true;
    ctx.request('inspect', {action: 'swfatlas'}, function (res) {
      if (!res.ok || !res.data) { s.atlasWhy = res.error || ''; swfRender(ctx); return; }
      s.atlasInfo = res.data;
      loadImage(res.data.uri, ctx, function (img) {
        if (s.scene) { s.scene.atlas = img; s.scene.atlasScale = res.data.scale || 1; s.scene.tinted = {}; }
        s.atlasImg = img;
        swfRender(ctx);
      });
    });
  }
  function swfRender(ctx) {
    var s = media(ctx), d = s.data;
    if (!d || !s.host) return;
    if (s.view === 'bounds') { swfRenderBounds(ctx); return; }
    var text = swfRows(d, 'overview'), symbols = swfRows(d, 'symbols');
    if (!text.length) s.list = 'symbols';
    var tables = text.length || symbols.length;
    if (!s.scene) s.folded = false;
    function tab(key, label, count) {
      if (!count) return '';
      return '<button type="button" data-media-list="' + key + '" aria-expanded="' + (!s.folded && s.list === key)
        + '">' + label + '<span>' + count + '</span></button>';
    }
    s.host.innerHTML = (s.scene ? '<div class="ab-media-stagewrap" data-media="stagewrap"><div class="ab-media-frame ab-media-bg-checker" data-media="frame" role="img" aria-label="Movie preview">'
      + '<canvas class="ab-media-canvas" data-media="cv"></canvas></div>'
      + '<div class="ab-media-note" data-media="blank" hidden></div></div>'
      : empty('Preview unavailable', d.drawWhy || ''))
      + (tables ? '<section class="ab-movie-list' + (s.folded ? ' folded' : '') + '"><div class="ab-movie-tabs">'
      + tab('overview', 'Text', text.length) + tab('symbols', 'Symbols', symbols.length)
      + '<div class="search-field">' + ctx.iconSvg('search') + '<input type="text" data-media="filter" placeholder="Filter..." aria-label="Filter movie rows" value="' + esc(s.filter) + '"></div>'
      + (s.scene ? '<button type="button" class="icon-button" data-media="fold" aria-label="' + (s.folded ? 'Show' : 'Hide') + ' movie rows">' + ctx.iconSvg(s.folded ? 'chevron-right' : 'chevron-down') + '</button>' : '')
      + '</div><div class="ab-media-tablewrap" data-media="rows"></div></section>' : '');
    function change(key) {
      s.folded = !!s.scene && key === s.list && !s.folded;
      if (key !== s.list) s.filter = '';
      s.list = key;
      swfRender(ctx);
      var b = q(s.host, '[data-media-list="' + key + '"]');
      if (b && b.focus) b.focus({preventScroll:true});
    }
    qa(s.host, '[data-media-list]').forEach(function (b) { on(b, 'click', function () { change(b.getAttribute('data-media-list')); }); });
    on(q(s.host, '[data-media="fold"]'), 'click', function () { change(s.list); });
    function renderList() {
      var host = q(s.host, '[data-media="rows"]');
      if (!host || s.folded) return;
      var rows = filterRows(s.list === 'symbols' ? symbols : text, s.filter);
      host.innerHTML = rows.length ? '<table class="ab-media-table"><thead><tr><th>Name</th><th>Text</th><th>Where</th><th><span class="ab-media-sr">Copy</span></th></tr></thead><tbody>'
        + rows.map(function (r) {
          return '<tr><td class="mono" title="' + esc(r.kind) + '">' + esc(r.name) + '</td><td>' + esc(r.text) + '</td><td>' + esc(r.detail)
            + '</td><td>' + copyButton(r.copy || r.name, 'Copy ' + (r.copy || r.name)) + ctx.iconSvg('copy') + '</button></td></tr>';
        }).join('') + '</tbody></table>' : '<p class="ab-description ab-media-pad">No matches</p>';
      wireCopies(host, ctx);
    }
    var filter = q(s.host, '[data-media="filter"]');
    on(filter, 'input', function () { s.filter = filter.value; renderList(); });
    renderList();
    s.frameEl = q(s.host, '[data-media="frame"]'); s.wrapEl = q(s.host, '[data-media="stagewrap"]'); s.cv = q(s.host, '[data-media="cv"]');
    s.blankEl = q(s.host, '[data-media="blank"]');
    swfDraw(ctx);
    swfCompactPlay(ctx);
  }
  /* True when nothing drawn on the canvas has any alpha (sampled on a coarse grid). */
  function canvasBlank(g, w, h) {
    if (!g || !g.getImageData || w < 1 || h < 1) return false;
    var px;
    try { px = g.getImageData(0, 0, w, h).data; } catch (e) { return false; }
    var step = Math.max(1, Math.floor(Math.sqrt(w * h / 40000)));
    for (var y = 0; y < h; y += step) for (var x = 0; x < w; x += step) if (px[(y * w + x) * 4 + 3]) return false;
    return true;
  }
  function swfDraw(ctx) {
    var s = media(ctx), d = s.data;
    if (!d || !s.frameEl || !s.wrapEl) return;
    var box = sizeOf(s.wrapEl), fw = Math.max(1, d.width || 1), fh = Math.max(1, d.height || 1);
    var k = s.actual ? 1 : Math.max(0.02, Math.min(box.w / fw, box.h / fh));
    var w = Math.round(fw * k), h = Math.round(fh * k);
    if (s.frameEl.style) { s.frameEl.style.width = w + 'px'; s.frameEl.style.height = h + 'px'; }
    var g = fitCanvas(s.cv, w, h);
    if (!g || !s.scene || !s.state) return;
    var r = dpr();
    g.setTransform(1, 0, 0, 1, 0, 0);
    g.clearRect(0, 0, s.cv.width, s.cv.height);
    drawList(g, s.scene, s.state, [r * k, 0, 0, r * k, 0, 0], null, 0, uiFont());
    g.setTransform(r, 0, 0, r, 0, 0);
    if (s.blankEl && !s.timer) {
      var blank = canvasBlank(g, s.cv.width, s.cv.height);
      // A single-frame movie can start with every layer hidden by script.
      // Try revealing it once after the atlas arrives. Leave the toggle honest.
      if (blank && !s.reveal && !s.triedReveal && s.data.frames === 1 &&
          (!s.atlasRequested || s.atlasImg || s.atlasWhy)) {
        s.triedReveal = true;
        s.scene.reveal = true; s.scene.tinted = {};
        drawList(g, s.scene, s.state, [r * k, 0, 0, r * k, 0, 0], null, 0, uiFont());
        blank = canvasBlank(g, s.cv.width, s.cv.height);
        s.scene.reveal = s.reveal = !blank;
        if (s.revealButton) s.revealButton.setAttribute('aria-pressed', String(s.reveal));
      }
      s.blankEl.textContent = blank ? 'Empty frame' : '';
      s.blankEl.hidden = !blank;
    }
  }
  function swfRenderBounds(ctx) {
    var s = media(ctx), d = s.data, chars = (d.draw && d.draw.chars) || [], rows = [];
    chars.forEach(function (c, id) {
      if (!c) return;
      var size = '', detail = '';
      if ((c.k === 'shape' || c.k === 'morph') && c.b) { size = fmtNum(c.b[2] - c.b[0]) + ' x ' + fmtNum(c.b[3] - c.b[1]); detail = 'from ' + fmtNum(c.b[0]) + ', ' + fmtNum(c.b[1]) + '; ' + (c.f || []).length + ' fill' + ((c.f || []).length === 1 ? '' : 's'); }
      else if (c.k === 'text' && c.b) { size = fmtNum(c.b[2] - c.b[0]) + ' x ' + fmtNum(c.b[3] - c.b[1]); detail = (c.g || []).length + ' glyph' + ((c.g || []).length === 1 ? '' : 's'); }
      else if (c.k === 'edit' && c.b) { size = fmtNum(c.b[2] - c.b[0]) + ' x ' + fmtNum(c.b[3] - c.b[1]); detail = (c.var ? c.var + ', ' : '') + fmtNum(c.size) + ' px'; }
      else if (c.k === 'image') { size = c.w + ' x ' + c.h; detail = 'atlas ' + c.x + ', ' + c.y; }
      else if (c.k === 'sprite') { size = c.fc + ' frame' + (c.fc === 1 ? '' : 's'); detail = (c.st || []).length ? 'stops at ' + c.st.join(', ') : ''; }
      else if (c.k === 'font') { detail = c.name; }
      rows.push({id: id, kind: {shape: 'Shape', morph: 'Morph shape', text: 'Static text', edit: 'Text field', image: 'Image', sprite: 'Sprite', font: 'Font'}[c.k] || c.k, size: size, detail: detail});
    });
    var atlas = d.atlas || {};
    s.host.innerHTML = '<div class="ab-media-stagewrap ab-media-atlaswrap" data-media="stagewrap">'
      + (s.atlasImg ? '<div class="ab-media-frame ab-media-bg-checker" data-media="frame" role="img" aria-label="Movie atlas"><canvas class="ab-media-canvas" data-media="cv"></canvas>'
        + '<span class="ab-media-framecap">' + esc('Atlas ' + atlas.w + ' x ' + atlas.h) + '</span></div>'
        : empty('', atlas.present ? (s.atlasWhy || 'Reading the atlas...') : 'This movie has no atlas image.')) + '</div>'
      + '<div class="ab-media-tablewrap"><div class="ab-media-tablehead"><strong>Characters</strong><span class="ab-tool-note">' + rows.length + ' of ' + chars.length
      + '</span>' + (d.drawWhy ? '<span class="ab-tool-note ab-media-grow">' + esc(d.drawWhy) + '</span>' : '') + '</div>'
      + '<table class="ab-media-table"><thead><tr><th>Id</th><th>Kind</th><th>Size</th><th>Details</th></tr></thead><tbody>'
      + rows.slice(0, 4000).map(function (r) {
        return '<tr data-media-char="' + r.id + '"><td class="mono">' + r.id + '</td><td>' + esc(r.kind) + '</td><td class="mono">' + esc(r.size) + '</td><td>' + esc(r.detail) + '</td></tr>';
      }).join('') + '</tbody></table></div>';
    s.frameEl = q(s.host, '[data-media="frame"]'); s.wrapEl = q(s.host, '[data-media="stagewrap"]'); s.cv = q(s.host, '[data-media="cv"]');
    qa(s.host, '[data-media-char]').forEach(function (tr) {
      on(tr, 'mouseenter', function () { s.hoverChar = +tr.getAttribute('data-media-char'); swfDrawAtlas(ctx); });
      on(tr, 'mouseleave', function () { s.hoverChar = -1; swfDrawAtlas(ctx); });
    });
    swfDrawAtlas(ctx);
  }
  function swfDrawAtlas(ctx) {
    var s = media(ctx), d = s.data;
    if (!s.atlasImg || !s.frameEl || !s.wrapEl || !d.atlas) return;
    var box = sizeOf(s.wrapEl), aw = d.atlas.w || 1, ah = d.atlas.h || 1;
    var k = Math.max(0.02, Math.min((box.w - 16) / aw, (box.h - 16) / ah, 4));
    var w = Math.round(aw * k), h = Math.round(ah * k);
    if (s.frameEl.style) { s.frameEl.style.width = w + 'px'; s.frameEl.style.height = h + 'px'; }
    var g = fitCanvas(s.cv, w, h);
    if (!g) return;
    g.drawImage(s.atlasImg, 0, 0, w, h);
    g.strokeStyle = token('--accent') || g.strokeStyle;
    ((d.draw && d.draw.chars) || []).forEach(function (c, id) {
      if (!c || c.k !== 'image') return;
      g.globalAlpha = id === s.hoverChar ? 1 : 0.35;
      g.lineWidth = id === s.hoverChar ? 2 : 1;
      g.strokeRect(c.x * k + 0.5, c.y * k + 0.5, c.w * k, c.h * k);
    });
    g.globalAlpha = 1;
  }
  /* The transport: play/stop, a frame scrubber and the frame readout. */
  /* A static root may contain its own independently animated sprites. Seeking the
     root cannot seek those sprites. Offer playback alone in that case. */
  function childMotion(state) {
    return !!state && Object.keys(state.list).some(function (key) {
      var c = state.list[key].child;
      return c && ((c.playing && c.spr.fc > 1) || childMotion(c));
    });
  }
  function swfCompactPlay(ctx) {
    var s = media(ctx);
    if (!s.wrapEl || !s.scene || s.data.frames > 1 || !(s.timer || childMotion(s.state))) return;
    var button = document.createElement('button');
    button.type = 'button'; button.className = 'btn icon icon-button ab-movie-play';
    button.title = s.timer ? 'Pause' : 'Play';
    button.setAttribute('aria-label', button.title);
    button.innerHTML = ctx.iconSvg(s.timer ? 'pause' : 'play');
    s.playBtn = button;
    s.wrapEl.appendChild(button);
    on(button, 'click', function () { swfPlay(ctx, !s.timer); });
  }
  function swfTransport(ctx) {
    var s = media(ctx), d = s.data, t = s.transport;
    if (!t || !s.scene || !d || s.view === 'bounds') { ctx.showTransport(false); return; }
    var frames = Math.max(1, d.frames || 1);
    if (frames <= 1) { ctx.showTransport(false); s.frameNum = null; s.scrub = null; return; }
    ctx.showTransport(true);
    t.innerHTML = '<button type="button" class="btn icon icon-button" data-media="play" title="Play the timeline" aria-label="Play the timeline">'
      + ctx.iconSvg('play') + '</button>'
      + '<input type="range" class="ab-media-scrub" data-media="scrub" min="1" max="' + frames + '" value="' + (s.state.frame + 1) + '" step="1" aria-label="Frame"'
      + (frames > 1 ? '' : ' disabled') + '>'
      + '<span class="ab-tool-note ab-media-framenum" data-media="framenum"></span>';
    s.playBtn = q(t, '[data-media="play"]'); s.scrub = q(t, '[data-media="scrub"]'); s.frameNum = q(t, '[data-media="framenum"]');
    on(s.playBtn, 'click', function () { swfPlay(ctx, !s.timer); });
    on(s.scrub, 'input', function () {
      swfPlay(ctx, false);
      gotoFrame(s.scene, s.state, (+s.scrub.value || 1) - 1);
      swfFrameNote(ctx);
      swfDraw(ctx);
    });
    swfFrameNote(ctx);
  }
  function swfFrameNote(ctx) {
    var s = media(ctx), d = s.data;
    if (s.frameNum) s.frameNum.textContent = 'Frame ' + (s.state.frame + 1) + ' of ' + Math.max(1, d.frames || 1);
    if (s.scrub) s.scrub.value = String(s.state.frame + 1);
  }
  function swfPlay(ctx, play) {
    var s = media(ctx);
    if (s.timer) { clearInterval(s.timer); s.timer = 0; }
    if (s.playBtn) {
      s.playBtn.innerHTML = ctx.iconSvg(play ? 'pause' : 'play');
      s.playBtn.title = play ? 'Pause' : 'Play the timeline';
      s.playBtn.setAttribute('aria-label', s.playBtn.title);
    }
    if (!play || !s.scene) return;
    if (s.data.frames <= 1 && !childMotion(s.state)) s.state = newState(s.scene, s.scene.root);
    s.state.playing = true;
    s.timer = setInterval(function () {
      if (!ctx.alive()) { clearInterval(s.timer); s.timer = 0; return; }
      stepState(s.scene, s.state);
      if (s.view === 'overview') swfDraw(ctx);
      if ((s.state.spr.fc <= 1 || !s.state.playing) && !childMotion(s.state)) swfPlay(ctx, false);
      swfFrameNote(ctx);
    }, Math.max(SWF_FRAME_MS_MIN, 1000 / Math.max(1, s.scene.fps)));
  }
  function swfToolbar(el, ctx) {
    var s = media(ctx);
    swfInit(ctx, s);
    el.innerHTML = toolButton('data-media-scale', 'fit', 'Fit', 'Fit movie to the available space', !s.actual)
      + toolButton('data-media-scale', 'actual', '1:1', 'Original size', !!s.actual)
      + '<span class="tl-tool-sep"></span>'
      + toolButton('data-media-reveal', '1', ctx.iconSvg('layers') + '<span>Hidden parts</span>', 'Reveal hidden parts', !!s.reveal)
      + toolButton('data-media-bounds', '1', 'Bounds', 'Inspect character bounds and atlas', false);
    wireToggle(el, 'data-media-scale', ctx, function (v) {
      s.actual = v === 'actual';
      swfDraw(ctx);
    });
    var bounds = q(el, '[data-media-bounds]');
    on(bounds, 'click', function () {
      var on = s.view !== 'bounds';
      s.view = on ? 'bounds' : 'overview';
      bounds.setAttribute('aria-pressed', String(on));
      qa(el, '[data-media-scale], [data-media-reveal], .tl-tool-sep').forEach(function (n) { n.hidden = on; });
      if (on) { swfPlay(ctx, false); if (s.data && s.data.atlas && s.data.atlas.present) swfAtlas(ctx); }
      swfRender(ctx); swfTransport(ctx);
    });
    var rb = s.revealButton = q(el, '[data-media-reveal]');
    on(rb, 'click', function () {
      s.triedReveal = true;
      s.reveal = !s.reveal;
      savePref(ctx, 'media.swf.reveal', s.reveal);
      rb.setAttribute('aria-pressed', String(s.reveal));
      if (s.scene) { s.scene.reveal = s.reveal; s.scene.tinted = {}; }
      swfDraw(ctx);
    });
  }
  function swfInspector(el, ctx) {
    var s = media(ctx), d = s.data;
    var h = '';
    if (d) {
      var c = d.counts || {};
      h += '<section class="ab-card ab-media-card"><h3>Movie</h3>' + kv([
        ['Stage', fmtNum(d.width) + ' x ' + fmtNum(d.height)], ['Frame rate', d.frames > 1 || childMotion(s.state) ? fmtNum(d.fps) + ' fps' : ''], ['Frames', d.frames > 1 ? String(d.frames) : ''],
        ['Characters', String(d.dictionary)], ['Shapes', String((c.shape || 0) + (c.morph || 0))], ['Sprites', String(c.sprite || 0)],
        ['Text fields', String(c.editText || 0)], ['Static text', c.text ? String(c.text) : ''], ['Images', String(c.image || 0)],
        ['Fonts', String(c.font || 0)], ['Scripts', String(d.scripts || 0)],
        ['Atlas', d.atlas && d.atlas.present ? d.atlas.w + ' x ' + d.atlas.h : '']]) + '</section>';
    }
    el.innerHTML = h;
  }
  function swfRelated(ctx) {
    var s = media(ctx), d = s.data;
    return d && d.atlas && d.atlas.present ? [{type: 'image', path: d.atlas.image, label: 'Atlas ' + d.atlas.image}] : [];
  }

  /* ================================================================ videos */

  var VIDEO_MAX_EDGE = 640;

  function videoMount(canvas, transport, ctx) {
    var s = media(ctx);
    canvas.innerHTML = empty('', 'Reading the video...');
    s.host = canvas;
    s.transport = transport;
    s.vFrame = 0;
    s.vPending = -1;
    s.vBusy = false;
    ctx.request('inspect', {action: 'video'}, function (res) {
      if (!res.ok) { s.data = null; canvas.innerHTML = empty('No video view', res.error); ctx.refreshInspector(); return; }
      var d = s.data = res.data || {};
      var aspect = d.width && d.height ? d.height / d.width : 9 / 16;
      var canDecode = !!(d.canDecode || d.uri);
      var screenBody = d.uri
        ? '<canvas class="ab-media-canvas" data-media="vcv"></canvas>'
        : ctx.iconSvg('clapperboard') + '<strong>' + esc(d.width + ' x ' + d.height) + '</strong><span>'
          + esc(d.codec + (d.revision ? ' (' + d.revision + ')' : '')) + '</span>';
      canvas.innerHTML = '<div class="ab-media-cinema"><div class="ab-media-screen" data-media="screen" role="img" aria-label="'
        + esc(d.codec + ' video, ' + d.width + ' by ' + d.height) + '">' + screenBody + '</div></div>';
      s.screen = q(canvas, '[data-media="screen"]');
      s.vcv = q(canvas, '[data-media="vcv"]');
      s.aspect = aspect;
      s.vFrame = d.frame || 0;
      videoResize(ctx);
      if (d.uri) {
        loadImage(d.uri, ctx, function (img) { if (!s.vRevision) { s.vImg = img; videoDrawFrame(ctx); } });
      }
      if (canDecode && d.frames > 1) videoTransport(ctx);
      ctx.refreshInspector();
      ctx.refreshHeader();
    });
  }
  function videoResize(ctx) {
    var s = media(ctx);
    if (!s.screen || !s.host) return;
    var box = sizeOf(s.host), w = Math.min(box.w, s.data.width || box.w), h = w * (s.aspect || 9 / 16);
    if (h > box.h) { h = box.h; w = h / (s.aspect || 9 / 16); }
    s.screenW = Math.max(1, Math.round(w));
    s.screenH = Math.max(1, Math.round(h));
    if (s.screen.style) { s.screen.style.width = s.screenW + 'px'; s.screen.style.height = s.screenH + 'px'; }
    videoDrawFrame(ctx);
  }
  function videoDrawFrame(ctx) {
    var s = media(ctx);
    if (!s.vcv || !s.vImg) return;
    var w = s.screenW || 320, h = s.screenH || 180;
    var g = fitCanvas(s.vcv, w, h);
    if (!g) return;
    g.imageSmoothingEnabled = true;
    g.clearRect(0, 0, w, h);
    g.drawImage(s.vImg, 0, 0, w, h);
  }
  function videoTransport(ctx) {
    var s = media(ctx), d = s.data, t = s.transport;
    if (!t || !d) { ctx.showTransport(false); return; }
    var frames = Math.max(1, d.frames || 1);
    ctx.showTransport(true);
    t.innerHTML = '<button type="button" class="btn icon icon-button" data-media="vplay" title="Play" aria-label="Play">'
      + ctx.iconSvg('play') + '</button>'
      + '<input type="range" class="ab-media-scrub" data-media="vscrub" min="1" max="' + frames + '" value="' + (s.vFrame + 1)
      + '" step="1" aria-label="Video frame"' + (frames > 1 ? '' : ' disabled') + '>'
      + '<span class="ab-tool-note ab-media-framenum" data-media="vframenum"></span>';
    s.vPlayBtn = q(t, '[data-media="vplay"]'); s.vScrub = q(t, '[data-media="vscrub"]'); s.vFrameNum = q(t, '[data-media="vframenum"]');
    on(s.vPlayBtn, 'click', function () { videoPlay(ctx, !s.playback); });
    on(s.vScrub, 'input', function () {
      videoPlay(ctx, false);
      videoSeek(ctx, (+s.vScrub.value || 1) - 1);
    });
    videoFrameNote(ctx);
  }
  function videoFrameNote(ctx) {
    var s = media(ctx), d = s.data;
    if (!d) return;
    var frames = Math.max(1, d.frames || 1);
    var sec = d.fps > 0 ? s.vFrame / d.fps : 0;
    if (s.vFrameNum) s.vFrameNum.textContent = d.fps > 0 ? fmtDuration(sec) + ' / ' + fmtDuration(d.seconds) : (s.vFrame + 1) + ' / ' + frames;
    if (s.vScrub) s.vScrub.title = 'Frame ' + (s.vFrame + 1) + ' of ' + frames;
    if (s.vScrub) s.vScrub.value = String(s.vFrame + 1);
  }
  function closeStream(ctx) {
    var s = media(ctx);
    if (!s.streaming) return;
    s.streaming = false;
    ctx.request('inspect', {action: 'video_frame', args: {close: 1}}, function () {});
  }
  function videoPlay(ctx, play) {
    var s = media(ctx), d = s.data;
    if (s.playback) clearTimeout(s.playback.handle);
    s.playback = null;
    if (s.vPlayBtn) {
      s.vPlayBtn.innerHTML = ctx.iconSvg(play ? 'pause' : 'play');
      s.vPlayBtn.title = play ? 'Pause' : 'Play';
      s.vPlayBtn.setAttribute('aria-label', s.vPlayBtn.title);
    }
    if (!play || !d || !(d.frames > 1)) { closeStream(ctx); return; }
    s.playback = {first:s.vFrame, start:Date.now(), period:1000 / clamp(d.fps || 30, 1, 120), next:1};
    scheduleVideo(ctx);
  }
  // At most one outstanding decode or deadline. A slow reply advances
  // directly to the due frame. Paused and hidden players have neither.
  function scheduleVideo(ctx) {
    var s = media(ctx), clock = s.playback;
    if (!clock || s.vBusy || clock.handle) return;
    var until = clock.start + clock.next * clock.period - Date.now();
    clock.handle = setTimeout(function () {
      clock.handle = 0;
      if (!ctx.alive() || s.playback !== clock) return;
      var due = Math.max(clock.next, Math.floor((Date.now() - clock.start) / clock.period));
      clock.next = due + 1;
      videoSeek(ctx, (clock.first + due) % s.data.frames);
    }, Math.max(0, Math.ceil(until)));
  }
  function videoSeek(ctx, frameIdx) {
    var s = media(ctx), d = s.data;
    if (!d || !(d.frames > 0)) return;
    frameIdx = clamp(Math.floor(frameIdx), 0, d.frames - 1);
    s.vFrame = frameIdx;
    videoFrameNote(ctx);
    if (s.vBusy) { s.vPending = frameIdx; return; }
    s.vBusy = true;
    s.vPending = -1;
    var revision = s.vRevision = (s.vRevision || 0) + 1;
    var edge = s.playback ? clamp(Math.round(Math.max(s.screenW, s.screenH)), 384, VIDEO_MAX_EDGE) : Math.max(VIDEO_MAX_EDGE, Math.min(1280, s.screenW));
    if (s.playback) s.streaming = true;
    ctx.request('inspect', {action: 'video_frame', args: {frame: frameIdx, max: edge, stream: s.playback ? 1 : 0}}, function (res) {
      s.vBusy = false;
      if (s.vPending >= 0 && s.vPending !== frameIdx) { videoSeek(ctx, s.vPending); return; }
      if (!res.ok || !res.data || !res.data.uri) {
        videoPlay(ctx, false);
        ctx.toast(res.error || 'Unable to read this frame.', 'warn');
        return;
      }
      if (!s.vcv && s.screen) {
        s.screen.innerHTML = '<canvas class="ab-media-canvas" data-media="vcv"></canvas>';
        s.vcv = q(s.screen, '[data-media="vcv"]');
      }
      scheduleVideo(ctx);
      loadImage(res.data.uri, ctx, function (img) {
        if (img && revision > (s.painted || 0) && (s.playback || revision === s.vRevision)) {
          s.painted = revision; s.vImg = img; videoDrawFrame(ctx);
        }
      });
    });
  }
  function videoInspector(el, ctx) {
    var s = media(ctx), d = s.data;
    if (!d) { el.innerHTML = ''; return; }
    el.innerHTML = '<section class="ab-card ab-media-card"><h3>Video</h3>'
      + kv([['Codec', d.codec], ['Resolution', d.width + ' x ' + d.height], ['Frame rate', fmtNum(d.fps) + ' fps'],
          ['Duration', fmtDuration(d.seconds)], ['Frames', String(d.frames)], ['Audio tracks', String(d.audioTracks)],
          ['File size', formatBytes(d.bytes)]]) + '</section>';
  }

  /* ================================================================ the stage */

  var TITLES = {icon: 'Icon', font: 'Font', swf: 'Flash movie', video: 'Video'};

  /* The asset's own file in the game folder, when it differs from its listed name. */
  function filePath(ctx) {
    var s = media(ctx);
    if (ctx.type === 'swf') return String(ctx.path).replace(/^swf\//i, 'generated/swf/').replace(/\.swf$/i, '.bswf');
    if (ctx.type === 'video') return 'base/' + ctx.path;
    if (ctx.type === 'font' && s.data && s.data.atlas) return s.data.atlas.image;
    if (ctx.type === 'icon' && s.shown && s.shown.image) return s.shown.image;
    return '';
  }

  var spec = {
    types: ['icon', 'font', 'swf', 'video'],
    priority: 10,
    title: function (ctx) {
      if (ctx.type === 'icon') {
        var info = media(ctx).info, t = info ? info.type : (/^weaponreticle\//i.test(String(ctx.path)) ? 'weaponReticle' : '');
        return {weaponReticle: 'Weapon reticle', snapTileImage: 'Toybox tile image', snapCustomIcon: 'HUD icon'}[t] || 'Icon';
      }
      return TITLES[ctx.type] || 'Media';
    },
    badge: function (ctx) {
      var s = media(ctx), d = s.data;
      if (ctx.type === 'video' && d) return d.codec + ', ' + fmtDuration(d.seconds);
      if (ctx.type === 'font' && d) return d.glyphCount + ' glyphs';
      if (ctx.type === 'swf' && d) return fmtNum(d.width) + ' x ' + fmtNum(d.height);
      if (ctx.type === 'icon' && s.shown && s.shown.w) return s.shown.w + ' x ' + s.shown.h;
      if (ctx.type === 'icon' && s.shown && s.shown.vt) return 'Virtual texture';
      if (ctx.type === 'icon' && s.info && s.info.reticle) return 'HUD movie shape';
      return '';
    },
    renderToolbar: function (el, ctx) {
      if (ctx.type === 'icon') iconToolbar(el, ctx);
      else if (ctx.type === 'font') fontToolbar(el, ctx);
      else if (ctx.type === 'swf') swfToolbar(el, ctx);
      else el.innerHTML = '';
    },
    mountStage: function (canvas, transport, ctx) {
      if (ctx.type === 'icon') iconMount(canvas, ctx);
      else if (ctx.type === 'font') fontMount(canvas, ctx);
      else if (ctx.type === 'swf') swfMount(canvas, transport, ctx);
      else videoMount(canvas, transport, ctx);
    },
    beforeUnmount: function (ctx) { if (ctx.type === 'video') closeStream(ctx); },
    unmount: function (ctx) {
      var s = media(ctx);
      if (s.timer) clearInterval(s.timer);
      if (s.tick) clearInterval(s.tick);
      if (s.playback) clearTimeout(s.playback.handle);
      ctx.media = null;
    },
    onResize: function (ctx) {
      if (ctx.type === 'icon') iconDraw(ctx);
      else if (ctx.type === 'font') fontDraw(ctx);
      else if (ctx.type === 'swf') { if (media(ctx).view === 'bounds') swfDrawAtlas(ctx); else swfDraw(ctx); }
      else videoResize(ctx);
    },
    renderInspector: function (el, ctx) {
      if (ctx.type === 'icon') iconInspector(el, ctx);
      else if (ctx.type === 'font') fontInspector(el, ctx);
      else if (ctx.type === 'swf') swfInspector(el, ctx);
      else videoInspector(el, ctx);
    },
    /* Copy choices for the sticky footer's Copy icon: ID, archive/image path when different, and reticle style. */
    copyItems: function (ctx) {
      var s = media(ctx), path = filePath(ctx);
      var out = [{label: 'Copy ID', text: ctx.path, title: 'Copy ' + ctx.path, icon: 'copy'}];
      if (path && path !== ctx.path) out.push({label: 'Copy path', text: path, title: 'Copy ' + path, icon: 'copy'});
      if (ctx.type === 'icon' && s.info && s.info.reticle && s.info.reticle.style)
        out.push({label: 'Copy style', text: s.info.reticle.style, title: 'Copy ' + s.info.reticle.style, icon: 'copy'});
      return out;
    },
    onBackendMessage: function (msg, ctx) {
      if (ctx.type === 'icon' && msg && (msg.kind === 'abTabHidden' || msg.kind === 'abTabShown')) {
        media(ctx).hidden = msg.kind === 'abTabHidden';
        reticlePlayback(ctx);
      }
      if (msg && msg.kind === 'abTabHidden') {
        if (ctx.type === 'video') videoPlay(ctx, false);
        if (ctx.type === 'swf') swfPlay(ctx, false);
      }
      if (ctx.type === 'icon' && msg && (msg.kind === 'previewRequested' || msg.kind === 'previewImage')) iconMessage(msg, ctx);
    },
    related: function (ctx) {
      if (ctx.type === 'icon') return iconRelated(ctx);
      if (ctx.type === 'font') return fontRelated(ctx);
      if (ctx.type === 'swf') return swfRelated(ctx);
      var d = media(ctx).data;
      return ((d && d.materials) || []).map(function (m) { return {type: 'material', path: m, label: 'Material ' + m}; });
    },
    /* For tests. */
    helpers: {mul: mul, apply: apply, fillMatrix: fillMatrix, cxFromPlace: cxFromPlace, cxCompose: cxCompose, cxColor: cxColor,
      hexRgb: hexRgb, cssToHex: cssToHex, blendOp: blendOp, morphShape: morphShape, filterCss: filterCss,
      filterColorMatrix: filterColorMatrix, drawStaticText: drawStaticText, matchReticle: matchReticle, fmtDuration: fmtDuration,
      charLabel: charLabel, fontModel: fontModel, layoutText: layoutText, glyphAt: glyphAt, sdfAlpha: sdfAlpha,
      swfRows: swfRows, filterRows: filterRows, stripMarkup: stripMarkup, makeScene: makeScene, newState: newState,
      gotoFrame: gotoFrame, stepState: stepState, rootInstances: rootInstances, charBounds: charBounds, drawList: drawList,
      filePath: filePath, rollOnFrame: rollOnFrame, canvasBlank: canvasBlank}
  };
  wb.registerStage('media', spec);
})();
