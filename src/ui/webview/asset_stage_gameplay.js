/* Asset Workbench stage: Gameplay & Decl Workbench (Wave 2 Track 7).
   Owns the Workbench view for the Gameplay & Logic catalogs (every type in that folder but Skeletons).
   - Tables: the stored curve as a plot (grid, value range, hover crosshair, a pulse that walks the curve),
     the Snap / Clamp / Spline flags, and the source.
   - Editor tiles (snapDef): the tile's ID, its picture and key values, and a filterable table of the
     property sheet page IDs and property IDs the editor uses, each copied with one click; and the source.
   - Every other declaration: a strip of key values (its parent, numbers, links to the assets it uses) over
     the highlighted source, with search in the declaration and a copyable mod override.
   The drawer adds Key stats, the lists a declaration carries, and the mod override path; Related assets
   come from related(ctx). The backend half is src/backend/asset_stage_gameplay.c (action "analyze").
   Contract: STAGE_CONTRACT.md of the assets-tab-redesign campaign. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;

  var esc = assetsWorkbench.esc;
  var TYPES = ['snapDef', 'entityDef', 'perk', 'projectile', 'weapon', 'ammo', 'upgrade', 'damage', 'explosion',
    'statusEffect', 'throwable', 'inventory', 'lootDrop', 'encounter', 'callout', 'screenShake', 'rumble', 'table',
    'impact', 'breakable', 'sync', 'gore', 'ai'];
  var HIGHLIGHT_MAX = 262144;   /* the fallback view's ceiling: larger text is shown plain */
  var HITS_MAX = 2000;          /* search matches marked */
  var SEARCH_DELAY = 120;
  var PULSE_MS = 2400;          /* one pass of the pulse over the curve */
  var PREVIEW_TRIES = 12, PREVIEW_MS = 250;
  var STRIP_PILLS = 8, STRIP_CHIPS = 10;

  function modeOf(type) { return type === 'table' ? 'table' : type === 'snapDef' ? 'tile' : 'decl'; }
  function leaf(path) { path = String(path || ''); return path.slice(path.lastIndexOf('/') + 1) || path; }
  function state(ctx) {
    if (!ctx.gp) ctx.gp = {view: '', text: undefined, textErr: '', binary: false, info: null, hl: null,
      data: null, dataErr: '', q: '', hits: [], hit: -1, playing: false, frame: 0, start: 0, hover: null,
      tile: null, timers: {}, idq: ''};
    return ctx.gp;
  }
  function q(host, name) { return host && host.querySelector ? host.querySelector('[data-gp="' + name + '"]') : null; }
  function on(el, ev, fn) { if (el && el.addEventListener) el.addEventListener(ev, fn); }
  function later(ctx, key, fn, ms) {
    var g = state(ctx);
    if (g.timers[key]) clearTimeout(g.timers[key]);
    g.timers[key] = setTimeout(function () { g.timers[key] = 0; if (ctx.alive()) fn(); }, ms);
  }
  function fmt(v) {
    if (typeof v !== 'number' || !isFinite(v)) return String(v);
    var a = Math.abs(v);
    return a !== 0 && (a >= 100000 || a < 0.001) ? v.toExponential(3) : String(Math.round(v * 10000) / 10000);
  }
  function jumpAttrs(ref, attr) {
    return ' data-' + attr + '-jump="' + esc(ref.type) + '" data-' + attr + '-path="' + esc(ref.path) + '" title="Show ' + esc(ref.path) + '"';
  }
  function reducedMotion() {
    try { return typeof window !== 'undefined' && window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches; }
    catch (e) { return false; }
  }

  /* ---- the mod override ---- */
  function overridePath(ctx) {
    var g = state(ctx), d = g.data || g.info || {};
    if (d.overridePath) return d.overridePath;
    return d.type ? 'native/generated/decls/' + String(d.type).toLowerCase() + '/' + ctx.path + '.decl' : '';
  }
  function scaffold(ctx) {
    var g = state(ctx), path = overridePath(ctx);
    if (g.text === undefined || g.binary) return '';
    return '// Save as ' + (path || 'native/generated/decls/<type>/' + ctx.path + '.decl') + ' in your mod folder.\n'
      + '// Edit the values you want to change; Snapmap+ keeps only your differences from the game\'s copy.\n'
      + g.text + (/\n$/.test(g.text) ? '' : '\n');
  }
  function copyScaffold(ctx) {
    var text = scaffold(ctx);
    if (text) ctx.copy(text);
    else ctx.toast('The declaration is still loading.', 'warn');
  }

  /* ---- search in the declaration ---- */
  function findHits(text, query) {
    var hits = [];
    if (!query) return hits;
    var hay = text.toLowerCase(), needle = query.toLowerCase(), at = hay.indexOf(needle);
    while (at >= 0 && hits.length < HITS_MAX) {
      hits.push([at, at + needle.length]);
      at = hay.indexOf(needle, at + needle.length);
    }
    return hits;
  }
  /* Wraps the raw-text ranges `hits` in <mark>s inside highlighted HTML. A mark is closed before every tag and
     reopened after it, so marks never cross the highlighter's spans. Entities count as one character. */
  function markHtml(html, hits, cur) {
    var out = '', pos = 0, i = 0, k = 0, open = false, n = html.length;
    function tag() {
      return k === cur ? '<mark class="ab-gameplay-hit ab-gameplay-cur" data-gp="cur">' : '<mark class="ab-gameplay-hit">';
    }
    while (i < n) {
      if (open && pos >= hits[k][1]) { out += '</mark>'; open = false; k++; }
      if (!open && k < hits.length && pos >= hits[k][0] && pos < hits[k][1]) { out += tag(); open = true; }
      var c = html.charAt(i);
      if (c === '<') {
        var e = html.indexOf('>', i);
        if (e < 0) e = n - 1;
        out += open ? '</mark>' + html.slice(i, e + 1) + tag() : html.slice(i, e + 1);
        i = e + 1;
        continue;
      }
      if (c === '&') {
        var s = html.indexOf(';', i);
        if (s < 0 || s - i > 10) s = i;
        out += html.slice(i, s + 1);
        i = s + 1;
        pos++;
        continue;
      }
      out += c;
      i++;
      pos++;
    }
    if (open) out += '</mark>';
    return out;
  }
  function binaryHtml(b) {
    var head = 'Binary resource (' + esc(b.bytes) + ' bytes' + (b.magic && b.magic !== 'unknown' ? ', ' + esc(b.magic) : '') + ')';
    var body = head + '\n';
    if (b.magicHex) body += 'Header: ' + b.magicHex + '\n';
    if (b.strings && b.strings.length) {
      body += '\nStrings (' + b.strings.length + (b.stringsTruncated ? '+' : '') + '):\n' + b.strings.join('\n') + '\n';
    }
    if (b.hexPreview) {
      body += '\nHex preview (first ' + b.hexBytesShown + ' bytes' + (b.hexTruncated ? ', truncated' : '') + '):\n' + b.hexPreview + '\n';
    }
    return '<div class="ab-decl" role="region" aria-label="Binary resource summary">'
      + '<pre class="ab-decl-text" tabindex="0">' + esc(body) + '</pre></div>';
  }
  function declHtml(ctx) {
    var g = state(ctx);
    if (g.textErr) return '<div class="ab-stage-empty"><strong>No text view</strong><p>' + esc(g.textErr) + '</p></div>';
    if (g.binary || (g.data && g.data.binary)) {
      if (g.data && g.data.binaryInfo) return binaryHtml(g.data.binaryInfo);
      return '<div class="ab-stage-empty"><strong>Binary resource</strong><p>This asset is not declaration text.</p></div>';
    }
    if (g.text === undefined) return '<div class="ab-stage-empty"><p>Reading the declaration...</p></div>';
    var text = g.text;
    if (g.hl === null) g.hl = text.length <= HIGHLIGHT_MAX ? ctx.highlight(text) : esc(text);
    var lines = Math.max(1, text.split('\n').length - (/\n$/.test(text) ? 1 : 0)), gutter = '';
    for (var i = 1; i <= lines; i++) gutter += i + '\n';
    var body = g.hits.length ? markHtml(g.hl, g.hits, g.hit) : g.hl;
    return '<div class="ab-decl" role="region" aria-label="Declaration text">'
      + '<pre class="ab-decl-gutter" aria-hidden="true">' + gutter + '</pre>'
      + '<pre class="ab-decl-text" tabindex="0">' + body + '</pre></div>';
  }
  function searchCount(ctx) {
    var g = state(ctx), ui = g.ui || {};
    if (ui.count) ui.count.textContent = !g.q ? '' : g.hits.length
      ? (g.hit + 1) + ' of ' + g.hits.length + (g.hits.length >= HITS_MAX ? '+' : '') : 'No matches';
    if (ui.prev) ui.prev.disabled = g.hits.length < 2;
    if (ui.next) ui.next.disabled = g.hits.length < 2;
  }
  function runSearch(ctx, query) {
    var g = state(ctx);
    g.q = query;
    g.hits = g.text === undefined || g.binary ? [] : findHits(g.text, query);
    g.hit = g.hits.length ? 0 : -1;
    render(ctx);
    searchCount(ctx);
    showHit(ctx);
  }
  function stepHit(ctx, delta) {
    var g = state(ctx);
    if (!g.hits.length) return;
    g.hit = (g.hit + delta + g.hits.length) % g.hits.length;
    render(ctx);
    searchCount(ctx);
    showHit(ctx);
  }
  function showHit(ctx) {
    var cur = q(state(ctx).root, 'cur');
    if (cur && cur.scrollIntoView) cur.scrollIntoView({block: 'center', inline: 'nearest'});
  }

  /* ---- the key-value strip ---- */
  function stripHtml(ctx, tile) {
    var g = state(ctx), d = g.data;
    if (!d) return '<div class="ab-gameplay-strip"><span class="ab-tool-note">'
      + (g.dataErr ? 'Key values are not available: ' + esc(g.dataErr) : 'Reading key values...') + '</span></div>';
    var h = '', chips = [], seen = {}, pills = 0;
    if (d.inherit) {
      h += '<span class="ab-gameplay-inherit">Inherits '
        + (d.inherit.found
          ? '<button type="button" class="ab-gameplay-chip ab-gameplay-parent"' + jumpAttrs(d.inherit, 'gp') + '>' + esc(d.inherit.path) + '</button>'
          : '<code title="Not in the game\'s files">' + esc(d.inherit.name) + '</code>')
        + '</span>';
    }
    (d.stats || []).concat(d.derived || []).forEach(function (s) {
      if (s.ref) {
        var key = s.ref.type + '\n' + s.ref.path.toLowerCase();
        if (!seen[key] && !(tile && s.key === 'edit/previewImage')) { seen[key] = 1; chips.push(s); }
        return;
      }
      if (pills >= STRIP_PILLS || /^#str_/.test(s.value)) return;
      pills++;
      h += '<span class="ab-gameplay-pill" title="' + esc(s.key + (s.from ? ' (from ' + s.from + ')' : '')) + '">'
        + '<span class="ab-gameplay-pill-k">' + esc(s.label) + '</span>' + esc(s.value) + '</span>';
    });
    chips.slice(0, STRIP_CHIPS).forEach(function (s) {
      h += '<button type="button" class="ab-gameplay-chip"' + jumpAttrs(s.ref, 'gp') + '>'
        + '<span class="ab-gameplay-pill-k">' + esc(s.label) + '</span>' + esc(leaf(s.ref.path)) + '</button>';
    });
    if (!h) h = '<span class="ab-tool-note">No key values for this declaration.</span>';
    return '<div class="ab-gameplay-strip" role="region" aria-label="Key values">' + h + '</div>';
  }

  /* ---- tables: the curve ---- */
  function curveOf(t) {
    var vals = t.values || [], n = vals.length, xs = [];
    if (t.times && t.times.length === n) xs = t.times.slice();
    else for (var i = 0; i < n; i++) xs.push(n > 1 ? i / (n - 1) : 0);
    var x0 = n ? xs[0] : 0, x1 = n ? xs[n - 1] : 1;
    if (t.times && typeof t.left === 'number') x0 = Math.min(x0, t.left);
    if (t.times && typeof t.right === 'number') x1 = Math.max(x1, t.right);
    if (x1 <= x0) x1 = x0 + 1;
    var lo = n ? t.vmin : 0, hi = n ? t.vmax : 1;
    if (hi <= lo) { lo -= 0.5; hi += 0.5; }
    return {xs: xs, ys: vals, keyed: !!t.times, snap: !!t.snap, spline: !!t.spline, x0: x0, x1: x1, lo: lo, hi: hi};
  }
  /* The value drawn at x: a step (snap), a Catmull-Rom segment (spline) or a straight line between stored
     points; the ends hold outside the points. */
  function evalCurve(c, x) {
    var xs = c.xs, ys = c.ys, n = xs.length;
    if (!n) return 0;
    if (x <= xs[0]) return ys[0];
    if (x >= xs[n - 1]) return ys[n - 1];
    var a = 0, b = n - 1;
    while (b - a > 1) { var m = (a + b) >> 1; if (xs[m] <= x) a = m; else b = m; }
    if (c.snap) return ys[a];
    var span = xs[b] - xs[a], t = span > 0 ? (x - xs[a]) / span : 0;
    if (!c.spline) return ys[a] + (ys[b] - ys[a]) * t;
    var p0 = ys[Math.max(a - 1, 0)], p1 = ys[a], p2 = ys[b], p3 = ys[Math.min(b + 1, n - 1)];
    return 0.5 * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (3 * p1 - p0 - 3 * p2 + p3) * t * t * t);
  }
  function plotHtml(ctx) {
    var g = state(ctx), d = g.data;
    if (!d) return g.dataErr
      ? '<div class="ab-stage-empty"><strong>No curve</strong><p>' + esc(g.dataErr) + '</p></div>'
      : '<div class="ab-stage-empty"><p>Reading the curve...</p></div>';
    var t = d.table || {};
    if (!t.count) return '<div class="ab-stage-empty"><strong>No values</strong><p>This table stores no points.</p></div>';
    var c = curveOf(t);
    return '<div class="ab-gameplay-plotwrap">'
      + '<canvas class="ab-gameplay-plot" data-gp="plot" tabindex="0" role="img" aria-label="Curve of ' + t.count
      + ' points, values from ' + esc(fmt(t.vmin)) + ' to ' + esc(fmt(t.vmax)) + '. Arrow keys step through the points."></canvas></div>'
      + '<div class="ab-gameplay-plotfoot"><span class="ab-gameplay-readout" data-gp="readout" aria-live="polite">'
      + (c.keyed ? 'Point the curve to read a time and value.' : 'Point the curve to read a value.') + '</span>'
      + '<span class="ab-tool-note">Stored points as written. ' + (c.snap ? 'Snap draws steps.' : c.spline ? 'Spline draws a smooth curve.'
        : 'Straight lines join the points.') + (c.keyed ? '' : ' The points are evenly spaced.') + '</span></div>';
  }
  function colors(el) {
    var cs = null;
    try { cs = typeof getComputedStyle === 'function' ? getComputedStyle(el) : null; } catch (e) { cs = null; }
    function v(name, dflt) { var s = cs ? String(cs.getPropertyValue(name) || '').trim() : ''; return s || dflt; }
    return {text: v('--text', 'CanvasText'), muted: v('--muted', 'GrayText'), grid: v('--border', 'GrayText'),
      axis: v('--border2', 'GrayText'), line: v('--accent', 'Highlight'), pulse: v('--asset-gold', 'Highlight'),
      field: v('--field', 'Canvas'), cross: v('--link', 'LinkText')};
  }
  function drawPlot(ctx, now) {
    var g = state(ctx), cv = g.plot, d = g.data;
    if (!cv || !d || !d.table || !cv.getContext) return;
    var c2 = cv.getContext('2d');
    if (!c2) return;
    var dpr = (typeof window !== 'undefined' && window.devicePixelRatio) || 1;
    var w = Math.max(1, cv.clientWidth || 0), h = Math.max(1, cv.clientHeight || 0);
    if (cv.width !== Math.round(w * dpr) || cv.height !== Math.round(h * dpr)) { cv.width = Math.round(w * dpr); cv.height = Math.round(h * dpr); }
    c2.setTransform(dpr, 0, 0, dpr, 0, 0);
    var stamp = Date.now();
    if (!g.colors || now === undefined || stamp - g.colorsAt > 1000) { g.colors = colors(cv); g.colorsAt = stamp; }
    var col = g.colors, c = g.curve || (g.curve = curveOf(d.table));
    var L = 54, R = 14, T = 14, B = 24, pw = Math.max(1, w - L - R), ph = Math.max(1, h - T - B);
    var pad = (c.hi - c.lo) * 0.08, lo = c.lo - pad, hi = c.hi + pad;
    function X(x) { return L + (x - c.x0) / (c.x1 - c.x0) * pw; }
    function Y(y) { return T + (1 - (y - lo) / (hi - lo)) * ph; }
    c2.clearRect(0, 0, w, h);
    c2.fillStyle = col.field;
    c2.fillRect(L, T, pw, ph);
    c2.lineWidth = 1;
    c2.strokeStyle = col.grid;
    c2.beginPath();
    for (var i = 0; i <= 4; i++) {
      var gy = Math.round(T + ph * i / 4) + 0.5, gx = Math.round(L + pw * i / 4) + 0.5;
      c2.moveTo(L, gy); c2.lineTo(L + pw, gy);
      c2.moveTo(gx, T); c2.lineTo(gx, T + ph);
    }
    c2.stroke();
    c2.strokeStyle = col.axis;
    c2.strokeRect(L + 0.5, T + 0.5, pw - 1, ph - 1);
    c2.fillStyle = col.muted;
    c2.font = '10px Consolas, monospace';
    c2.textAlign = 'right';
    c2.textBaseline = 'middle';
    c2.fillText(fmt(c.hi), L - 6, Y(c.hi));
    c2.fillText(fmt(c.lo), L - 6, Y(c.lo));
    c2.textAlign = 'left';
    c2.textBaseline = 'top';
    c2.fillText(c.keyed ? fmt(c.x0) : 'first', L, T + ph + 6);
    c2.textAlign = 'right';
    c2.fillText(c.keyed ? fmt(c.x1) : 'last', L + pw, T + ph + 6);
    /* The curve, one sample per pixel column; the stored points over it. */
    c2.strokeStyle = col.line;
    c2.lineWidth = 2;
    c2.beginPath();
    for (var px = 0; px <= pw; px++) {
      var x = c.x0 + (c.x1 - c.x0) * px / pw, y = Y(evalCurve(c, x));
      if (px) c2.lineTo(L + px, y); else c2.moveTo(L + px, y);
    }
    c2.stroke();
    if (c.xs.length <= 256) {
      c2.fillStyle = col.line;
      for (var k = 0; k < c.xs.length; k++) { c2.beginPath(); c2.arc(X(c.xs[k]), Y(c.ys[k]), 2.5, 0, Math.PI * 2); c2.fill(); }
    }
    /* The pulse: where the curve is read at this moment of a loop. */
    if (g.playing && now !== undefined) {
      var f = ((now - g.start) % PULSE_MS) / PULSE_MS, xp = c.x0 + (c.x1 - c.x0) * f, yp = evalCurve(c, xp);
      c2.globalAlpha = 0.25;
      c2.fillStyle = col.pulse;
      c2.beginPath(); c2.arc(X(xp), Y(yp), 9, 0, Math.PI * 2); c2.fill();
      c2.globalAlpha = 1;
      c2.beginPath(); c2.arc(X(xp), Y(yp), 4.5, 0, Math.PI * 2); c2.fill();
    }
    /* The crosshair and its reading. */
    if (g.hover !== null) {
      var hx = g.hover, hy = evalCurve(c, hx);
      c2.strokeStyle = col.cross;
      c2.lineWidth = 1;
      if (c2.setLineDash) c2.setLineDash([3, 3]);
      c2.beginPath();
      c2.moveTo(Math.round(X(hx)) + 0.5, T); c2.lineTo(Math.round(X(hx)) + 0.5, T + ph);
      c2.moveTo(L, Math.round(Y(hy)) + 0.5); c2.lineTo(L + pw, Math.round(Y(hy)) + 0.5);
      c2.stroke();
      if (c2.setLineDash) c2.setLineDash([]);
      c2.fillStyle = col.cross;
      c2.beginPath(); c2.arc(X(hx), Y(hy), 3.5, 0, Math.PI * 2); c2.fill();
      var label = c.keyed ? '(' + fmt(hx) + ', ' + fmt(hy) + ')' : fmt(hy);
      c2.font = '11px Consolas, monospace';
      c2.textBaseline = 'bottom';
      c2.textAlign = X(hx) > L + pw / 2 ? 'right' : 'left';
      c2.fillStyle = col.text;
      c2.fillText(label, X(hx) + (X(hx) > L + pw / 2 ? -8 : 8), Math.max(T + 14, Y(hy) - 6));
    }
    g.geom = {L: L, pw: pw};
  }
  function readout(ctx) {
    var g = state(ctx), el = q(g.root, 'readout'), c = g.curve;
    if (!el || !c || g.hover === null) return;
    var y = evalCurve(c, g.hover);
    if (c.keyed) el.textContent = 'Time ' + fmt(g.hover) + ', value ' + fmt(y);
    else {
      var n = c.xs.length, idx = n > 1 ? Math.round(g.hover * (n - 1)) : 0;
      el.textContent = 'Point ' + (idx + 1) + ' of ' + n + ', value ' + fmt(y);
    }
  }
  function frame(ctx) {
    var g = state(ctx);
    g.frame = 0;
    if (!ctx.alive() || !g.playing || g.view !== 'curve') return;
    drawPlot(ctx, Date.now());
    g.frame = typeof requestAnimationFrame === 'function'
      ? requestAnimationFrame(function () { frame(ctx); }) : setTimeout(function () { frame(ctx); }, 33);
  }
  function stopFrames(g) {
    if (!g.frame) return;
    if (typeof cancelAnimationFrame === 'function') cancelAnimationFrame(g.frame);
    clearTimeout(g.frame);
    g.frame = 0;
  }
  function setPlaying(ctx, playing) {
    var g = state(ctx), ui = g.ui || {};
    g.playing = !!playing;
    if (ui.play) {
      ui.play.setAttribute('aria-pressed', g.playing ? 'true' : 'false');
      ui.play.setAttribute('title', g.playing ? 'Pause the pulse' : 'Play a pulse that walks the curve over time');
    }
    if (ui.playLabel) ui.playLabel.textContent = g.playing ? 'Pause' : 'Play';
    stopFrames(g);
    if (g.playing) { g.start = Date.now(); frame(ctx); } else drawPlot(ctx);
  }
  function wirePlot(ctx) {
    var g = state(ctx), cv = q(g.root, 'plot');
    g.plot = cv;
    g.colors = null;
    if (!cv) return;
    function toX(ev) {
      var r = cv.getBoundingClientRect ? cv.getBoundingClientRect() : {left: 0}, geom = g.geom, c = g.curve;
      if (!geom || !c) return null;
      var f = Math.max(0, Math.min(1, (ev.clientX - r.left - geom.L) / geom.pw));
      return c.x0 + (c.x1 - c.x0) * f;
    }
    on(cv, 'mousemove', function (ev) { g.hover = toX(ev); readout(ctx); if (!g.playing) drawPlot(ctx); });
    on(cv, 'mouseleave', function () { g.hover = null; if (!g.playing) drawPlot(ctx); });
    on(cv, 'keydown', function (ev) {
      var c = g.curve;
      if (!c || !c.xs.length) return;
      var xs = c.xs, i = 0, n = xs.length;
      if (g.hover !== null) while (i < n - 1 && xs[i] < g.hover - 1e-9) i++;
      if (ev.key === 'ArrowRight') i = g.hover === null ? 0 : Math.min(n - 1, xs[i] > g.hover + 1e-9 ? i : i + 1);
      else if (ev.key === 'ArrowLeft') i = g.hover === null ? n - 1 : Math.max(0, i - 1);
      else if (ev.key === 'Home') i = 0;
      else if (ev.key === 'End') i = n - 1;
      else if (ev.key === 'Escape') { g.hover = null; if (!g.playing) drawPlot(ctx); return; }
      else return;
      if (ev.preventDefault) ev.preventDefault();
      g.hover = xs[i];
      readout(ctx);
      if (!g.playing) drawPlot(ctx);
    });
    g.curve = g.data && g.data.table ? curveOf(g.data.table) : null;
    if (g.playing) frame(ctx); else drawPlot(ctx);
  }

  /* ---- editor tiles: the tile and its property IDs ---- */
  function idRows(ctx) {
    var g = state(ctx), sheets = (g.data && g.data.sheets) || [], f = g.idq.toLowerCase(), rows = '', shown = 0;
    sheets.forEach(function (page) {
      var props = page.properties || [];
      var pageHit = !f || String(page.id).toLowerCase().indexOf(f) >= 0;
      var hits = props.filter(function (p) { return pageHit || String(p).toLowerCase().indexOf(f) >= 0; });
      if (!pageHit && !hits.length) return;
      shown++;
      rows += '<tr><th scope="row"><button type="button" class="ab-gameplay-id" data-gp-copy="' + esc(page.id)
        + '" title="Copy page ID">' + esc(page.id) + '</button></th><td>'
        + (hits.length ? hits.map(function (p) {
          return '<button type="button" class="ab-gameplay-id" data-gp-copy="' + esc(p) + '" title="Copy property ID">' + esc(p) + '</button>';
        }).join('') : '<span class="ab-tool-note">No properties</span>') + '</td></tr>';
    });
    g.idShown = shown;
    return rows || '<tr><td colspan="2" class="ab-tool-note">' + (sheets.length ? 'No IDs match.' : 'No property sheets.') + '</td></tr>';
  }
  function tileImage(ctx) {
    var t = state(ctx).tile;
    if (t && t.uri) return '<img class="ab-gameplay-tileimg" src="' + esc(t.uri) + '" alt="Tile picture">';
    return '<div class="ab-gameplay-tileimg ab-gameplay-noimg">' + (t && t.state === 'loading' ? 'Loading...' : 'No picture') + '</div>';
  }
  function tileHtml(ctx) {
    var g = state(ctx), d = g.data, sheets = d && d.sheets;
    var h = '<div class="ab-gameplay-tile"><div class="ab-gameplay-tilehead"><div data-gp="tileimg">' + tileImage(ctx) + '</div>'
      + '<div class="ab-gameplay-tilemeta"><div class="ab-gameplay-tileid"><span class="ab-gameplay-pill-k">Editor tile ID</span>'
      + '<button type="button" class="ab-gameplay-id" data-gp-copy="' + esc(ctx.path) + '" title="Copy editor ID">' + esc(ctx.path) + '</button></div>'
      + stripHtml(ctx, true) + '</div></div>';
    if (!d) return h + '</div>';
    h += '<div class="ab-gameplay-idsbar"><h3>Property sheets</h3><input type="text" data-gp="idq" value="' + esc(g.idq)
      + '" placeholder="Filter IDs" aria-label="Filter page and property IDs" title="Show only the IDs that contain this text">'
      + '<span class="ab-tool-note">' + (sheets && sheets.length ? sheets.length + (sheets.length === 1 ? ' page' : ' pages') + '. Click an ID to copy it.' : '') + '</span></div>'
      + '<table class="ab-gameplay-ids"><thead><tr><th scope="col">Page ID</th><th scope="col">Property IDs</th></tr></thead>'
      + '<tbody data-gp="idrows">' + idRows(ctx) + '</tbody></table>'
      + '<p class="ab-tool-note ab-gameplay-tilenote">' + esc(d.sheetsNote || 'Read from the game\'s copy of this tile and the tiles it inherits. '
        + 'For a tile your mods change, use Show property IDs in the drawer.') + '</p>';
    return h + '</div>';
  }
  function requestTile(ctx) {
    var g = state(ctx), d = g.data;
    if (g.tile || !d) return;
    var img = (d.stats || []).filter(function (s) { return s.key === 'edit/previewImage' && s.ref && s.ref.type === 'material'; })[0];
    if (!img) { g.tile = {name: '', state: 'none'}; return; }
    g.tile = {name: img.ref.path, state: 'loading', tries: 0};
    ctx.post({cmd: 'requestPreview', name: img.ref.path, assetKind: 0});
  }
  function paintTile(ctx) {
    var host = q(state(ctx).root, 'tileimg');
    if (host) host.innerHTML = tileImage(ctx);
  }

  /* ---- the canvas ---- */
  function render(ctx) {
    var g = state(ctx);
    if (!g.root || !ctx.alive()) return;
    stopFrames(g);
    g.plot = null;
    if (g.view === 'curve') { g.root.innerHTML = plotHtml(ctx); wirePlot(ctx); }
    else if (g.view === 'tile') {
      g.root.innerHTML = tileHtml(ctx);
      var input = q(g.root, 'idq');
      on(input, 'input', function () {
        g.idq = String(input.value || '');
        var rows = q(g.root, 'idrows');
        if (rows) rows.innerHTML = idRows(ctx);
      });
    } else if (g.view === 'source') g.root.innerHTML = declHtml(ctx);
    else g.root.innerHTML = stripHtml(ctx, false) + declHtml(ctx);
  }
  function pref(ctx, key, def) { return ctx && typeof ctx.getPref === 'function' ? ctx.getPref(key, def) : def; }
  function savePref(ctx, key, val) { if (ctx && typeof ctx.setPref === 'function') ctx.setPref(key, val); }
  function initialView(ctx) {
    var m = modeOf(ctx.type);
    var def = m === 'table' ? 'curve' : m === 'tile' ? 'tile' : 'overview';
    var saved = pref(ctx, 'gameplay.' + m + '.view', def);
    return (saved === def || saved === 'source') ? saved : def;
  }

  function setView(ctx, view) {
    var g = state(ctx), ui = g.ui || {};
    g.view = view;
    savePref(ctx, 'gameplay.' + modeOf(ctx.type) + '.view', view);
    (ui.views || []).forEach(function (b) { b.setAttribute('aria-pressed', b.getAttribute('data-gp-view') === view ? 'true' : 'false'); });
    if (ui.source) ui.source.setAttribute('aria-pressed', view === 'source' ? 'true' : 'false');
    if (ui.play) ui.play.disabled = view !== 'curve' || !(g.data && g.data.table && g.data.table.count);
    render(ctx);
  }
  function flagsHtml(t) {
    function pill(on, label, why) {
      return '<span class="ab-gameplay-flag" data-on="' + (on ? 'true' : 'false') + '" title="' + esc(why) + '">'
        + esc(label) + (on ? ' on' : ' off') + '</span>';
    }
    return pill(t.snap, 'Snap', 'Snap: the table holds each value until the next point')
      + pill(t.clamp, 'Clamp', 'Clamp: the table is marked clamp')
      + pill(t.spline, 'Spline', 'Spline: the table is marked spline');
  }
  function updateToolbar(ctx) {
    var g = state(ctx), ui = g.ui || {}, d = g.data, t = d && d.table;
    if (ui.flags) ui.flags.innerHTML = t ? flagsHtml(t) : '';
    if (ui.play) ui.play.disabled = g.view !== 'curve' || !(t && t.count);
    if (ui.override) ui.override.disabled = g.text === undefined || g.binary || !!(d && d.binary);
    if (ui.note) ui.note.textContent = t ? t.count + (t.count === 1 ? ' point' : ' points') + (t.truncated ? ' (first ' + t.count + ')' : '')
      : d && d.binaryInfo ? d.binaryInfo.bytes + ' bytes (binary)'
      : d && typeof d.lines === 'number' ? d.lines + (d.lines === 1 ? ' line' : ' lines') : '';
  }

  var spec = {
    types: TYPES,
    priority: 10,
    title: function (ctx) {
      var m = modeOf(ctx.type);
      return m === 'table' ? 'Curve table' : m === 'tile' ? 'Editor tile' : 'Gameplay declaration';
    },
    badge: function (ctx) {
      var i = state(ctx).info;
      return i ? (i.source === 'campaign' ? 'Campaign' : 'SnapMap') + (i.patched ? ', patched' : '') : '';
    },
    renderToolbar: function (el, ctx) {
      var g = state(ctx), mode = modeOf(ctx.type), h = '';
      g.view = initialView(ctx);
      if (mode === 'table') {
        h = '<button type="button" class="btn tl-tool ab-gameplay-play" data-gp="play" aria-pressed="false" disabled'
          + ' title="Play a pulse that walks the curve over time"><span class="ab-gameplay-dot" aria-hidden="true"></span>'
          + '<span data-gp="playLabel">Play</span></button><span class="tl-tool-sep"></span>'
          + '<span class="ab-gameplay-flags" data-gp="flags"></span><span class="tl-tool-sep"></span>'
          + '<button type="button" class="btn tl-tool" data-gp="source" aria-pressed="' + (g.view === 'source' ? 'true' : 'false') + '" title="Show the declaration text instead of the plot">View source</button>';
      } else {
        var views = mode === 'tile' ? [['tile', 'Tile & IDs', 'The tile, its key values and its property IDs'], ['source', 'Source', 'The declaration text']]
          : [['overview', 'Overview + source', 'Key values above the declaration text'], ['source', 'Source only', 'Only the declaration text']];
        h = views.map(function (v) {
          return '<button type="button" class="btn tl-tool" data-gp-view="' + v[0] + '" aria-pressed="' + (v[0] === g.view ? 'true' : 'false')
            + '" title="' + esc(v[2]) + '">' + esc(v[1]) + '</button>';
        }).join('') + '<span class="tl-tool-sep"></span>';
        if (mode === 'decl') h += '<input type="text" class="ab-gameplay-search" data-gp="q" placeholder="Search in decl" aria-label="Search in the declaration"'
          + ' title="Find text in the declaration. Enter: next match, Shift+Enter: previous, Esc: clear.">'
          + '<span class="ab-tool-note" data-gp="count" aria-live="polite"></span>'
          + '<button type="button" class="btn tl-tool" data-gp="prev" disabled title="Previous match">Previous</button>'
          + '<button type="button" class="btn tl-tool" data-gp="next" disabled title="Next match">Next</button>'
          + '<span class="tl-tool-sep"></span>';
        h += '<button type="button" class="btn tl-tool" data-gp="override" disabled title="Copy this declaration with the mod folder path to save it under">Copy mod override</button>';
      }
      h += '<span class="ab-tool-note" data-gp="note"></span>';
      el.innerHTML = h;
      var ui = g.ui = {play: q(el, 'play'), playLabel: q(el, 'playLabel'), flags: q(el, 'flags'), source: q(el, 'source'),
        search: q(el, 'q'), count: q(el, 'count'), prev: q(el, 'prev'), next: q(el, 'next'), override: q(el, 'override'),
        note: q(el, 'note'), views: []};
      if (el.querySelectorAll) ui.views = Array.prototype.slice.call(el.querySelectorAll('[data-gp-view]') || []);
      ui.views.forEach(function (b) { on(b, 'click', function () { setView(ctx, b.getAttribute('data-gp-view')); }); });
      on(ui.play, 'click', function () { setPlaying(ctx, !g.playing); });
      on(ui.source, 'click', function () { setView(ctx, g.view === 'source' ? 'curve' : 'source'); });
      on(ui.override, 'click', function () { copyScaffold(ctx); });
      on(ui.prev, 'click', function () { stepHit(ctx, -1); });
      on(ui.next, 'click', function () { stepHit(ctx, 1); });
      on(ui.search, 'input', function () {
        var value = String(ui.search.value || '');
        later(ctx, 'search', function () { runSearch(ctx, value); }, SEARCH_DELAY);
      });
      on(ui.search, 'keydown', function (ev) {
        if (ev.key === 'Enter') {
          if (ev.preventDefault) ev.preventDefault();
          if (String(ui.search.value || '') !== g.q) runSearch(ctx, String(ui.search.value || ''));
          else stepHit(ctx, ev.shiftKey ? -1 : 1);
        } else if (ev.key === 'Escape' && ui.search.value) {
          ui.search.value = '';
          runSearch(ctx, '');
        }
      });
    },
    mountStage: function (canvas, transport, ctx) {
      var g = state(ctx);
      if (!g.view) g.view = initialView(ctx);
      g.playing = false;
      canvas.innerHTML = '<div class="ab-gameplay" data-gp="root"></div>';
      g.root = q(canvas, 'root');
      on(g.root, 'click', function (ev) {
        var t = ev.target, jump = t && t.closest ? t.closest('[data-gp-jump]') : null;
        if (jump) { ctx.jumpToAsset(jump.getAttribute('data-gp-jump'), jump.getAttribute('data-gp-path')); return; }
        var cp = t && t.closest ? t.closest('[data-gp-copy]') : null;
        if (cp) ctx.copy(cp.getAttribute('data-gp-copy'));
      });
      render(ctx);
      ctx.request('declText', {}, function (res) {
        var d = res.data || {};
        if (!res.ok) g.textErr = res.error || 'The declaration could not be read.';
        else if (d.binary) g.binary = true;
        else g.text = String(d.text || '');
        if (res.ok) g.info = d;
        g.hl = null;
        if (g.q) g.hits = g.binary || g.text === undefined ? [] : findHits(g.text, g.q);
        if (g.view !== 'curve' && g.view !== 'tile') render(ctx);
        updateToolbar(ctx);
        ctx.refreshHeader();
        ctx.refreshInspector();
      });
      ctx.request('inspect', {action: 'analyze'}, function (res) {
        if (res.ok && res.data && typeof res.data === 'object') g.data = res.data;
        else g.dataErr = res.error || 'This declaration could not be read.';
        if (g.data && g.data.table && g.data.table.count && g.view === 'curve' && !reducedMotion()) g.playing = true;
        if (modeOf(ctx.type) === 'tile') requestTile(ctx);
        render(ctx);
        updateToolbar(ctx);
        setPlaying(ctx, g.playing);
        ctx.refreshInspector();
      });
    },
    unmount: function (ctx) {
      var g = ctx.gp;
      if (!g) return;
      stopFrames(g);
      Object.keys(g.timers).forEach(function (k) { clearTimeout(g.timers[k]); });
      g.timers = {};
      g.root = g.plot = null;
      g.ui = null;
    },
    onResize: function (ctx) {
      var g = state(ctx);
      if (g.view === 'curve' && !g.playing) drawPlot(ctx);
    },
    onBackendMessage: function (msg, ctx) {
      var g = state(ctx), t = g.tile;
      if (!t || t.state !== 'loading' || !msg || msg.name !== t.name) return;
      if (msg.kind === 'previewRequested') {
        if (!msg.ok) { t.state = 'none'; paintTile(ctx); return; }
        var poll = function () {
          if (t.state !== 'loading') return;
          if (++t.tries > PREVIEW_TRIES) { t.state = 'none'; paintTile(ctx); return; }
          ctx.post({cmd: 'getPreview', name: t.name});
          later(ctx, 'tile', poll, PREVIEW_MS);
        };
        later(ctx, 'tile', poll, PREVIEW_MS);
      } else if (msg.kind === 'previewImage') {
        if (msg.ok && msg.uri) { t.state = 'ready'; t.uri = msg.uri; paintTile(ctx); }
        else if (msg.reason) { t.state = 'none'; paintTile(ctx); }
      }
    },
    renderInspector: function (el, ctx) {
      var g = state(ctx), d = g.data, h = '';
      function value(s) {
        return s.ref ? '<button type="button" class="ab-gameplay-link"' + jumpAttrs(s.ref, 'ab') + '>' + esc(s.value) + '</button>' : esc(s.value);
      }
      function row(s) {
        return '<dt>' + esc(s.label) + '</dt><dd>' + value(s)
          + (s.from ? '<span class="ab-gameplay-from" title="' + esc(s.from) + '">from ' + esc(leaf(s.from)) + '</span>' : '') + '</dd>';
      }
      if (!d) {
        h = '<section class="ab-card"><h3>Key stats</h3><p class="ab-description">'
          + (g.dataErr ? esc(g.dataErr) : 'Reading the declaration...') + '</p></section>';
      } else if (d.table) {
        var t = d.table, fields = [['Points', String(t.count)], ['Lowest value', fmt(t.vmin)], ['Highest value', fmt(t.vmax)]];
        ['min', 'max', 'left', 'right'].forEach(function (k) { if (typeof t[k] === 'number') fields.push(['Stated ' + k, fmt(t[k])]); });
        fields.push(['Flags', [t.snap ? 'snap' : '', t.clamp ? 'clamp' : '', t.spline ? 'spline' : ''].filter(Boolean).join(', ') || 'none']);
        h = '<section class="ab-card ab-gameplay-card"><h3>Curve</h3><dl class="ab-gameplay-kv">'
          + fields.map(function (f) { return '<dt>' + esc(f[0]) + '</dt><dd>' + esc(f[1]) + '</dd>'; }).join('') + '</dl>'
          + '<p class="ab-description">' + (t.form === 'keyed' ? 'Each point is a time and a value.' : 'The points are values in order, without times.')
          + ' The stated fields are shown as written.</p></section>';
      } else if (d.binary && d.binaryInfo) {
        var b = d.binaryInfo;
        var bfields = [['Format', b.magic || 'unknown'], ['Size', String(b.bytes) + ' bytes']];
        if (b.magicHex) bfields.push(['Header', b.magicHex]);
        bfields.push(['NUL bytes', String(b.nulCount || 0)],
          ['Strings', String((b.strings || []).length) + (b.stringsTruncated ? '+' : '')]);
        h = '<section class="ab-card ab-gameplay-card"><h3>Binary summary</h3><dl class="ab-gameplay-kv">'
          + bfields.map(function (f) { return '<dt>' + esc(f[0]) + '</dt><dd>' + esc(f[1]) + '</dd>'; }).join('') + '</dl></section>';
      } else {
        var stats = d.stats || [], derived = d.derived || [];
        h = '<section class="ab-card ab-gameplay-card"><h3>Key stats</h3>'
          + (stats.length ? '<dl class="ab-gameplay-kv">' + stats.map(row).join('') + '</dl>'
            : '<p class="ab-description">No key values for this declaration.</p>')
          + (derived.length ? '<div class="ab-sect"><div class="ab-gameplay-sub">Through its references</div><dl class="ab-gameplay-kv">'
            + derived.map(row).join('') + '</dl></div>' : '');
        if (d.inherit) {
          var chain = d.chain || [];
          h += '<div class="ab-sect"><div class="ab-gameplay-sub">Inherits</div>'
            + (chain.length ? chain.map(function (name) {
              return '<button type="button" class="ab-gameplay-link" data-ab-jump="' + esc(ctx.type) + '" data-ab-path="' + esc(name)
                + '" title="Show ' + esc(name) + '">' + esc(name) + '</button>';
            }).join('<span class="ab-gameplay-arrow" aria-hidden="true"> &gt; </span>') : '')
            + (d.chainMissing ? '<p class="ab-description">' + esc(d.chainMissing) + ' is not in the game\'s files.</p>' : '')
            + (d.chainLoop ? '<p class="ab-description">The parents inherit from each other in a loop.</p>' : '')
            + (d.chainCut ? '<p class="ab-description">Only the nearest parents are read.</p>' : '') + '</div>';
        }
        h += '</section>';
        (d.lists || []).forEach(function (list) {
          var cols = list.columns || [];
          h += '<section class="ab-card ab-gameplay-card"><h3>' + esc(list.title) + (typeof list.count === 'number' ? ' (' + list.count + ')' : '') + '</h3>'
            + (list.from ? '<p class="ab-description">From ' + esc(list.from) + '</p>' : '')
            + '<div class="ab-gameplay-tablewrap"><table class="ab-gameplay-list"><thead><tr>'
            + cols.map(function (c) { return '<th scope="col">' + esc(c) + '</th>'; }).join('') + '</tr></thead><tbody>'
            + (list.rows || []).map(function (r) {
              return '<tr>' + r.map(function (cell) {
                if (cell && typeof cell === 'object') return '<td>' + value({value: cell.value, ref: cell.ref}) + '</td>';
                return '<td>' + esc(cell) + '</td>';
              }).join('') + '</tr>';
            }).join('') + '</tbody></table></div>'
            + (list.truncated ? '<p class="ab-description">Showing the first ' + (list.rows || []).length + '.</p>' : '') + '</section>';
        });
      }
      var path = overridePath(ctx);
      h += '<section class="ab-card ab-gameplay-card"><h3>Mod override</h3>'
        + '<p class="ab-description">To change this declaration in a mod, save an edited copy in your mod folder as:</p>'
        + '<code class="ab-gameplay-path">' + esc(path || 'native/generated/decls/...') + '</code>'
        + '<p class="ab-description">Edit the values you want to change; Snapmap+ keeps only your differences from the game\'s copy.</p>'
        + '<div class="ab-sect"><button type="button" class="btn" data-gp="scaffold"' + (g.text === undefined || g.binary ? ' disabled' : '')
        + ' title="Copy this declaration with a header naming the file to save it as">Copy override scaffold</button></div></section>';
      el.innerHTML = h;
      on(q(el, 'scaffold'), 'click', function () { copyScaffold(ctx); });
    },
    copyItems: function (ctx) {
      var out = [ctx.type === 'snapDef'
        ? {label: 'Copy editor ID', text: ctx.path, title: 'Copy the editor tile ID', icon: 'copy'}
        : {label: 'Copy path', text: ctx.path, title: 'Copy path', icon: 'copy'}];
      var sc = scaffold(ctx);
      if (sc) out.push({label: 'Copy mod override', text: sc, title: 'Copy this declaration with a header naming the file to save it as', icon: 'braces'});
      return out;
    },
    related: function (ctx) {
      var d = ctx.gp && ctx.gp.data, out = [], seen = {};
      if (!d) return out;
      function add(type, path, label) {
        var key = type + '\n' + String(path).toLowerCase();
        if (!type || !path || seen[key]) return;
        seen[key] = 1;
        out.push({type: type, path: path, label: label || path});
      }
      if (d.inherit && d.inherit.found) add(d.inherit.type, d.inherit.path, 'Inherits ' + d.inherit.path);
      (d.related || []).forEach(function (r) { add(r.type, r.path); });
      return out;
    },
    /* Pure helpers, for tests. */
    helpers: {markHtml: markHtml, findHits: findHits, evalCurve: evalCurve, curveOf: curveOf, scaffold: scaffold}
  };
  assetsWorkbench.registerStage('gameplay', spec);
})();
