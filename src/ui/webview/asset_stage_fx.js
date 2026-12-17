/* Asset Workbench effects. The preview and the optional action timeline share
   one clock. Component records and material images are read on demand. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;

  var TYPES = ['fx', 'particle', 'ribbon', 'flare', 'ebolt'];
  var LANES = ['Particles', 'Sounds', 'Lights', 'Ribbons', 'Decals, flares and shakes', 'Screen, render and other'];
  var TITLES = {fx: 'Effect', particle: 'Particle system', ribbon: 'Ribbon', flare: 'Lens flare', ebolt: 'Electric bolt'};
  var KIND_NAMES = {fx: 'Effect', particle: 'Particle system', ribbon: 'Ribbon', flare: 'Lens flare', ebolt: 'Electric bolt'};
  var MAX_PARTICLES = 600;          // drawn per stage; a larger count is thinned evenly
  var MAX_TOTAL = 4000;             // drawn per frame across stages
  var GUTTER = 150, RULER = 26, LANE_HEAD = 20, ROW = 18;
  var DECL_HIGHLIGHT_MAX = 262144;

  /* ---- numbers ---- */

  function num(v, d) { v = Number(v); return isFinite(v) ? v : (d === undefined ? 0 : d); }
  function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v; }
  function fmtTime(s) { return (isFinite(s) ? Math.max(0, s) : 0).toFixed(2) + 's'; }
  function fmtNum(v) { return String(Math.round(num(v) * 1000) / 1000); }
  /* A small, fast seeded generator (mulberry32): the same particle draws the same numbers every frame, so a
     scrubbed frame always looks the same. */
  function rng(seed) {
    var a = seed >>> 0;
    return function () {
      a = (a + 0x6D2B79F5) >>> 0;
      var t = a;
      t = Math.imul(t ^ (t >>> 15), t | 1);
      t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
      return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
  }
  function hash3(a, b, c) {
    var h = Math.imul(a + 0x9E3779B1, 0x85EBCA6B) ^ Math.imul(b + 0x7F4A7C15, 0xC2B2AE35) ^ Math.imul(c + 0x165667B1, 0x27D4EB2F);
    h ^= h >>> 16; h = Math.imul(h, 0x85EBCA6B); h ^= h >>> 13;
    return h >>> 0;
  }

  /* ---- particle parms (the backend's {val0, val1, variance, calc, table}) ---- */

  /* A table curve [[x, y], ...] sampled at x (clamped to its ends); a missing table reads as a straight ramp. */
  function tableAt(tables, index, x) {
    var pts = tables && index >= 0 ? tables[index] : null;
    if (!pts || !pts.length) return clamp(x, 0, 1);
    if (x <= pts[0][0]) return num(pts[0][1]);
    for (var i = 1; i < pts.length; i++) {
      if (x <= pts[i][0]) {
        var x0 = num(pts[i - 1][0]), x1 = num(pts[i][0]), y0 = num(pts[i - 1][1]), y1 = num(pts[i][1]);
        return x1 > x0 ? y0 + (y1 - y0) * (x - x0) / (x1 - x0) : y1;
      }
    }
    return num(pts[pts.length - 1][1]);
  }
  /* A parm's value at life fraction f for one particle (u: its random draw in 0..1, v: its variance draw in
     -1..1). generic and minmax pick once between val0 and val1; eval and integrate run from val0 to val1 over
     the life; curve is val0 * table(f) + val1. Variance scales by 1 + variance * v. */
  function parmAt(p, f, u, v, tables) {
    if (!p) return 0;
    var a = num(p.val0), b = num(p.val1), k = 1 + num(p.variance) * (v || 0);
    switch (p.calc) {
      case 'eval': case 'integrate': return (a + (b - a) * f) * k;
      case 'curve': return (a * tableAt(tables, num(p.table, -1), f) + b) * k;
      case 'accel': return a;
      default: return (a + (b - a) * (u || 0)) * k;
    }
  }
  /* How far a speed parm has carried a particle after age = f * life seconds: a constant speed times the age,
     a speed that runs from val0 to val1 integrated over the life, or a curve read as the distance itself. */
  function distanceAt(p, f, life, u, v, tables) {
    if (!p) return 0;
    var a = num(p.val0), b = num(p.val1), k = 1 + num(p.variance) * (v || 0), age = f * life;
    switch (p.calc) {
      case 'eval': case 'integrate': return life * ((b - a) * f * 0.5 + a) * f * k;
      case 'curve': return (a * tableAt(tables, num(p.table, -1), f) + b) * k;
      case 'accel': return 0.5 * a * age * age;
      default: return (a + (b - a) * (u || 0)) * k * age;
    }
  }
  function parmMax(p) {
    if (!p) return 0;
    return Math.max(Math.abs(num(p.val0)), Math.abs(num(p.val1))) * (1 + Math.abs(num(p.variance)));
  }

  /* One stage's timing: the longest life, the cycle (life plus dead time), how its births spread and when
     it ends (Infinity for an endless stage). */
  function stageTiming(s) {
    var life = Math.max(0.01, parmMax(s.life));
    var dead = Math.max(0, num(s.deadTime && s.deadTime.val0), num(s.deadTime && s.deadTime.val1));
    var cycle = life + dead;
    var spread = clamp(num(s.bunching, 1), 0, 1) * life;
    var start = Math.max(0, num(s.timeOffset));
    var cycles = Math.max(0, Math.floor(num(s.cycles)));
    var end = cycles > 0 ? start + (cycles - 1) * cycle + spread + life : Infinity;
    return {life: life, cycle: cycle, spread: spread, start: start, cycles: cycles, end: end};
  }
  /* The preview length of a particle system: its maxSystemDuration when written, else until its last finite
     stage ends, else two cycles of its longest endless stage. */
  function systemDuration(d) {
    var stages = (d && d.stages) || [], finite = 0, endless = 0;
    var msd = num(d && d.maxSystemDuration);
    stages.forEach(function (s) {
      var tm = stageTiming(s);
      if (isFinite(tm.end)) finite = Math.max(finite, tm.end);
      else endless = Math.max(endless, tm.start + tm.spread + tm.cycle * 2);
    });
    var dur = msd > 0 ? Math.max(msd, finite) : Math.max(finite, endless);
    return clamp(dur || 1, 0.1, 60);
  }

  function unitDir(R) {
    var z = R() * 2 - 1, a = R() * Math.PI * 2, r = Math.sqrt(Math.max(0, 1 - z * z));
    return [r * Math.cos(a), r * Math.sin(a), z];
  }
  /* A particle's birth place inside its distribution. */
  function distribute(dist, R, tables) {
    var type = String((dist && dist.type) || 'PDIST_RECT'), sz = (dist && dist.size) || [];
    var u = R(), v = R() * 2 - 1;
    var sx = Math.abs(parmAt(sz[0], 0, u, v, tables)), sy = Math.abs(parmAt(sz[1], 0, u, v, tables)), sz2 = Math.abs(parmAt(sz[2], 0, u, v, tables));
    var surface = type.indexOf('SURFACE') >= 0;
    if (type.indexOf('SPHERE') >= 0) {
      var d = unitDir(R), r = surface ? 1 : Math.cbrt(R());
      return [d[0] * sx * r, d[1] * sy * r, d[2] * sz2 * r];
    }
    if (type.indexOf('CYLINDER') >= 0) {
      var ang = R() * Math.PI * 2, rr = surface ? 1 : Math.sqrt(R());
      return [Math.cos(ang) * sx * rr, Math.sin(ang) * sy * rr, (R() * 2 - 1) * sz2];
    }
    if (type.indexOf('CORNERS') >= 0) return [(R() < 0.5 ? -1 : 1) * sx, (R() < 0.5 ? -1 : 1) * sy, (R() < 0.5 ? -1 : 1) * sz2];
    var p = [(R() * 2 - 1) * sx, (R() * 2 - 1) * sy, (R() * 2 - 1) * sz2];
    if (surface) { var ax = Math.floor(R() * 3); p[ax] = (R() < 0.5 ? -1 : 1) * [sx, sy, sz2][ax]; }
    return p;
  }
  /* A particle's launch direction: a cone of the given half-angle around up, or outward from the emitter
     with an upward bias. */
  function launchDir(dir, origin, R) {
    var type = String((dir && dir.type) || 'PDIR_CONE'), angle = num(dir && dir.angle, 90);
    if (type.indexOf('OUTWARD') >= 0) {
      var l = Math.sqrt(origin[0] * origin[0] + origin[1] * origin[1] + origin[2] * origin[2]);
      var d = l > 1e-4 ? [origin[0] / l, origin[1] / l, origin[2] / l] : unitDir(R);
      d[2] += angle;
      var m = Math.sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) || 1;
      return [d[0] / m, d[1] / m, d[2] / m];
    }
    var th = (R() * 2 - 1) * angle * Math.PI / 180, ph = R() * Math.PI * 2;
    return [Math.sin(th) * Math.cos(ph), Math.sin(th) * Math.sin(ph), Math.cos(th)];
  }

  /* One particle of stage s (index si) at system time t: null when it is not alive, else its place, colour,
     size, angle, life fraction and the place it had a moment before (for aimed and trail quads). */
  function particleAt(s, si, i, n, t, tables, tm) {
    tm = tm || stageTiming(s);
    var local = t - tm.start;
    if (local < 0) return null;
    var birth = n > 1 ? i * tm.spread / n : 0;
    if (local < birth) return null;
    var c = Math.floor((local - birth) / tm.cycle);
    if (tm.cycles > 0 && c >= tm.cycles) return null;
    var age = local - birth - c * tm.cycle;
    var R = rng(hash3(si, i, c));
    var u = R(), v = R() * 2 - 1;
    var life = Math.max(0.01, parmAt(s.life, 0, u, v, tables));
    if (age > life) return null;
    var origin = distribute(s.distribution, R, tables);
    var dir = launchDir(s.direction, origin, R);
    var su = R(), sv = R() * 2 - 1, samples = [[su, sv], [R(), R() * 2 - 1], [R(), R() * 2 - 1]];
    function placeAt(a) {
      var f = clamp(a / life, 0, 1), p = origin.slice(), speed = s.speed || [];
      var type = String((s.direction && s.direction.type) || 'PDIR_CONE');
      for (var k = 0; k < 3; k++) {
        var r = samples[k], dist = distanceAt(speed[k], f, life, r[0], r[1], tables);
        p[k] += type === 'PDIR_SPEED' ? dist : dir[k] * dist;
        if (s.spawn) p[k] += parmAt(s.spawn[k], f, r[0], r[1], tables);
        if (speed[k] && speed[k].bias) p[k] += num(speed[k].bias) * a;
        p[k] += parmAt((s.offset || [])[k], f, su, sv, tables);
        var acc = (s.acceleration || [])[k];
        if (acc) p[k] += parmAt(acc, f, r[0], r[1], tables) * a * (s.gpu ? 0.5 * a : 1);
      }
      p[2] -= parmAt(s.gravity, f, su, sv, tables) * a * a;
      return p;
    }
    var f = age / life;
    var col = [], fade = s.fadeColor || [0, 0, 0, 0];
    for (var k = 0; k < 4; k++) col.push(clamp(parmAt((s.color || [])[k], f, u, v, tables), 0, 1));
    var br = parmAt(s.brightness, f, u, v, tables);
    if (!s.brightness) br = 1;
    var fk = 1, fi = num(s.fadeIn), fo = num(s.fadeOut);
    if (fi > 0 && f < fi) fk = f / fi;
    if (fo > 0 && f > 1 - fo) fk = Math.min(fk, (1 - f) / fo);
    fk = clamp(fk, 0, 1);
    var rgba = [];
    for (k = 0; k < 4; k++) rgba.push(num(fade[k]) + (col[k] - num(fade[k])) * fk);
    var size = Math.abs(parmAt(s.size, f, u, v, tables));
    var aspect = Math.abs(parmAt(s.aspect, f, u, v, tables)) || 1;
    var angle = parmAt(s.initialAngle, 0, R(), v, tables) + parmAt(s.rotation, f, su, sv, tables) * age;
    return {pos: placeAt(age), prev: placeAt(Math.max(0, age - Math.min(0.05, life * 0.2))), rgba: rgba, bright: br,
      size: size, aspect: aspect, angle: angle, f: f, age: age, life: life, frameSeed: u};
  }

  /* ---- ribbon, bolt and flare geometry ---- */

  /* Sample in emitter space, then orbit the camera independently. A beam
     has two fixed endpoints. A trail keeps the owner's earlier positions. */
  function emitter(st, t, span) {
    var path = st && st.path, w = span * 0.38, travel = (st && st.travel) || 2;
    if (path === 'beam') return [w * (1 - 2 * t), 0, 0];
    if (path === 'line') return [w * (2 * clamp(t / travel, 0, 1) - 1), 0, 0];
    if (path === 'orbit') return [w * Math.cos(t * 2), w * Math.sin(t * 2), w * 0.32 * Math.sin(t * 3)];
    if (path === 'draw' && st.stroke && st.stroke.length > 1) {
      var a = st.stroke, f = clamp(t / travel, 0, 1) * (a.length - 1);
      var i = Math.min(a.length - 2, Math.floor(f)), u = f - i;
      return [(a[i][0] * (1 - u) + a[i+1][0] * u - 0.5) * span, 0,
              (0.5 - a[i][1] * (1 - u) - a[i+1][1] * u) * span * st.h / st.w];
    }
    return [Math.sin(t * 1.7) * w, Math.sin(t * 3.4) * w * 0.46, Math.cos(t * 1.7) * w * 0.42];
  }
  function ribbonNodes(r, t, span, st) {
    var beam = st && st.path === 'beam', line = st && (st.path === 'line' || st.path === 'draw');
    var life = num(r.duration) > 0 ? num(r.duration) : 0.5;
    var end = line ? Math.min(st.travel || 2, t) : t;
    var travel = beam ? 1 : Math.max(0, end - Math.max(0, t - life));
    var steps = clamp(Math.max(Math.round(travel * 60), num(r.nodeSubdivision) | 0), 8, 192);
    var out = [], last, length = 0, gap = Math.max(0, num(r.minNodeDistance));
    var vel = r.velocity || [], grav = r.gravity || [], tb = r.turbulence || {}, hx = r.helix || {};
    for (var k = 0; k <= steps; k++) {
      var u = k / steps, born = end - travel * u, age = beam ? 0 : t - born;
      if (age > life + 0.00001) break;
      var p = emitter(st, beam ? u : born, span);
      var drag = Math.max(0, num(r.drag)), delta = drag > 0 ? -Math.expm1(-drag * age) / drag : age;
      for (var j = 0; j < 3; j++) p[j] += num(vel[j]) * delta + 0.5 * num(grav[j]) * age * delta;
      if (num(tb.magnitude)) {
        var phase = tb.electric ? Math.floor(t / Math.max(0.02, num(tb.electricMin) || 0.05)) : t;
        var freq = num(tb.frequency), drift = num(tb.velocity) * 0.01 * age;
        for (j = 0; j < 3; j++) p[j] += (Math.sin(p[(j + 1) % 3] * freq + phase + j) +
          Math.sin(p[(j + 2) % 3] * freq - phase * 2)) * num(tb.magnitude) * (0.5 + drift);
      }
      if (num(hx.radius)) {
        var angle = born * 12 + num(hx.velocity) * t;
        p[1] += Math.sin(angle) * hx.radius;
        p[2] += Math.cos(angle) * hx.radius;
      }
      if (last) {
        var dist = Math.hypot(p[0]-last[0], p[1]-last[1], p[2]-last[2]);
        if (dist < gap && k < steps) continue;
        if (r.maxLength > 0 && length + dist > r.maxLength) {
          var ratio = (r.maxLength - length) / dist;
          for (j = 0; j < 3; j++) p[j] = last[j] + ratio * (p[j] - last[j]);
          dist = r.maxLength - length;
        }
        length += dist;
      }
      out.push({pos:p, age:age, f:beam ? u : age/life, length:length});
      last = p;
      if (r.maxLength > 0 && length >= r.maxLength) break;
    }
    return out;
  }
  /* A bolt from a to b as points, displaced by midpoint subdivision; branches hang off its points. */
  function boltPoints(b, a, z, seed) {
    var R = rng(seed), levels = clamp(Math.round(num(b.subdivisions, 4)), 1, 8);
    var pts = [a, z], dev = Math.max(1, num(b.maxDeviation, 20));
    for (var l = 0; l < levels; l++) {
      var next = [pts[0]];
      for (var i = 1; i < pts.length; i++) {
        var p = pts[i - 1], q = pts[i], dx = q[0] - p[0], dy = q[1] - p[1], len = Math.sqrt(dx * dx + dy * dy) || 1;
        var off = (R() * 2 - 1) * dev / Math.pow(1.6, l);
        next.push([(p[0] + q[0]) / 2 - dy / len * off, (p[1] + q[1]) / 2 + dx / len * off]);
        next.push(q);
      }
      pts = next;
    }
    var branches = [], prob = clamp(num(b.branchProbability), 0, 1), levelsMax = clamp(Math.round(num(b.maxBranchLevels, 1)), 0, 2);
    if (prob > 0 && levelsMax > 0) {
      var bl = b.branchLength || [0, 0], maxA = num(b.maxBranchAngle, 30) * Math.PI / 180;
      for (var j = 1; j < pts.length - 1; j++) {
        if (R() >= prob * 0.35) continue;
        var p0 = pts[j], p1 = pts[j + 1], base = Math.atan2(p1[1] - p0[1], p1[0] - p0[0]) + (R() * 2 - 1) * maxA;
        var length = num(bl[0]) + (num(bl[1]) - num(bl[0])) * R() || 20;
        var end = [p0[0] + Math.cos(base) * length, p0[1] + Math.sin(base) * length];
        var sub = boltPoints({subdivisions: num(b.branchSubdivisions, 2) || 2, maxDeviation: num(b.maxBranchDeviation, dev / 2) || dev / 2,
          branchProbability: 0}, p0, end, hash3(seed, j, 7)).points;
        branches.push(sub);
      }
    }
    return {points: pts, branches: branches};
  }
  /* Where each subflare sits on the axis from the light through the stage's centre: position 0 on the
     light, 0.5 at the centre, 1 mirrored across it. */
  function flarePoints(f, light, centre) {
    return ((f && f.subflares) || []).map(function (s) {
      var k = num(s.position) * 2;
      return {x: light[0] + (centre[0] - light[0]) * k, y: light[1] + (centre[1] - light[1]) * k, s: s};
    });
  }

  /* ---- fx timeline layout ---- */

  function rulerStep(pxPerSec) {
    var steps = [0.01, 0.02, 0.05, 0.1, 0.2, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60];
    for (var i = 0; i < steps.length; i++) if (steps[i] * pxPerSec >= 64) return steps[i];
    return 120;
  }
  function timelineSpan(d) { return Math.max(num(d && d.span), num(d && d.duration), 0.1); }
  /* The lanes in use, each with its actions' rows, and every row's y. */
  function timelineLayout(d) {
    var lanes = [], byLane = {}, y = RULER;
    ((d && d.actions) || []).forEach(function (a) {
      var l = clamp(Math.floor(num(a.lane, 5)), 0, 5);
      (byLane[l] = byLane[l] || []).push(a);
    });
    for (var l = 0; l < 6; l++) {
      if (!byLane[l]) continue;
      var lane = {lane: l, label: LANES[l], y: y, rows: []};
      y += LANE_HEAD;
      byLane[l].forEach(function (a) { lane.rows.push({action: a, y: y}); y += ROW; });
      lanes.push(lane);
      y += 4;
    }
    return {lanes: lanes, height: y + 8};
  }
  function actionEnd(a, span) {
    if (a.infinite) return span;
    return num(a.startMax, num(a.start)) + Math.max(0, num(a.duration)) + Math.max(0, num(a.fadeOut));
  }
  function actionLabel(a) { return a.name || a.label || a.type || 'Action'; }

  /* ---- state ---- */

  function pref(ctx, key, def) { return ctx && typeof ctx.getPref === 'function' ? ctx.getPref(key, def) : def; }
  function savePref(ctx, key, val) { if (ctx && typeof ctx.setPref === 'function') ctx.setPref(key, val); }

  function state(ctx) {
    if (!ctx.fx) {
      var bg = pref(ctx, 'fx.backdrop', 'dark');
      var bl = pref(ctx, 'fx.blend', '');
      ctx.fx = {type: ctx.type, data: null, error: '', loading: true, playing: false, loop: pref(ctx, 'fx.loop', true) !== false, time: 0,
        duration: 1, speed: 1, raf: 0, last: 0, sel: -1, backdrop: bg === 'light' ? 'light' : 'dark', blend: (bl === 'add' || bl === 'alpha') ? bl : '',
        declText: null, declError: '', declOpen: !!pref(ctx, 'fx.declOpen', false),
        ui: {}, mode: 'preview', yaw: 0.32, pitch: 0.28, zoom: 1, path: 'loop',
        sprites: new Map(), queue: [], pending: 0, layers: [], sprite: null, tints: {}, hits: [], flareLight: null, dragging: null, palette: null, paletteKey: '', listeners: []};
    }
    return ctx.fx;
  }
  function reducedMotion() {
    try { return typeof window !== 'undefined' && window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches; }
    catch (e) { return false; }
  }
  function listen(st, target, ev, fn, opt) {
    if (!target || !target.addEventListener) return;
    target.addEventListener(ev, fn, opt);
    st.listeners.push(function () { if (target.removeEventListener) target.removeEventListener(ev, fn, opt); });
  }

  /* Colours come from the theme's tokens, read again when the theme changes. */
  function palette(st) {
    var root = typeof document !== 'undefined' ? document.documentElement : null;
    var key = root ? String(root.className) : '';
    if (st.palette && st.paletteKey === key) return st.palette;
    var cs = null;
    try { cs = root && typeof getComputedStyle === 'function' ? getComputedStyle(root) : null; } catch (e) { cs = null; }
    function tok(n) { return cs ? String(cs.getPropertyValue(n) || '').trim() : ''; }
    var p = {text: tok('--text'), muted: tok('--muted'), border: tok('--border'), border2: tok('--border2'), accent: tok('--accent'),
      panel: tok('--panel'), panel2: tok('--panel2'), sel: tok('--sel'), lanes: [], font: 'sans-serif'};
    try {
      var body = typeof document !== 'undefined' && document.body && typeof getComputedStyle === 'function' ? getComputedStyle(document.body) : null;
      if (body && body.fontFamily) p.font = body.fontFamily;
    } catch (e) { p.font = 'sans-serif'; }
    for (var i = 0; i < 6; i++) p.lanes.push(tok('--tlLane' + i) || p.accent);
    st.palette = p; st.paletteKey = key;
    return p;
  }

  /* ---- playback ---- */

  function setTime(ctx, t, keepPlaying) {
    var st = state(ctx);
    st.time = clamp(t, 0, st.duration);
    if (!keepPlaying && st.playing) setPlaying(ctx, false);
    syncTransport(ctx);
    draw(ctx);
  }
  function setPlaying(ctx, on) {
    var st = state(ctx);
    on = !!on && !!st.data;
    if (on && st.time >= st.duration - 1e-6) st.time = 0;
    st.playing = on;
    st.last = 0;
    if (on) schedule(ctx);
    else if (st.raf && typeof cancelAnimationFrame === 'function') { cancelAnimationFrame(st.raf); st.raf = 0; }
    syncControls(ctx);
  }
  function schedule(ctx) {
    var st = state(ctx);
    if (st.hidden || st.raf || typeof requestAnimationFrame !== 'function') return;
    st.raf = requestAnimationFrame(function (ts) { st.raf = 0; tick(ctx, ts); });
  }
  /* Advance one animation frame: the playhead moves with the clock and wraps (Loop) or stops at the end. */
  function tick(ctx, ts) {
    var st = state(ctx);
    if (!ctx.alive() || !st.playing) return;
    var dt = st.last ? Math.min(0.1, Math.max(0, (ts - st.last) / 1000)) : 0;
    st.last = ts;
    var t = st.time + dt * st.speed;
    if (t >= st.duration) {
      if (st.loop) t = st.duration > 0 ? t % st.duration : 0;
      else { st.time = st.duration; setPlaying(ctx, false); syncTransport(ctx); draw(ctx); return; }
    }
    st.time = t;
    syncTransport(ctx);
    draw(ctx);
    schedule(ctx);
  }
  function syncControls(ctx) {
    var st = state(ctx), ui = st.ui, ready = !!st.data;
    if (ui.play) {
      var label = st.playing ? 'Pause' : 'Play';
      ui.play.innerHTML = ctx.iconSvg(st.playing ? 'pause' : 'play');
      ui.play.title = label + ' (Space)';
      ui.play.setAttribute('aria-label', label);
      ui.play.disabled = !ready;
    }
    if (ui.loop) { ui.loop.setAttribute('aria-pressed', st.loop ? 'true' : 'false'); ui.loop.disabled = !ready; }
    if (ui.restart) ui.restart.disabled = !ready;
    if (ui.bg) ui.bg.value = st.backdrop;
    if (ui.blend) ui.blend.value = st.blend;
    if (ui.paths) ui.paths.value = st.path;
    if (ui.mode) {
      ui.mode.setAttribute('aria-pressed', String(st.mode === 'timeline'));
      ui.mode.disabled = !ready;
    }
    [ui.bg, ui.blend, ui.reset, ui.paths].forEach(function (b) { if (b) b.hidden = st.mode === 'timeline'; });
    if (ui.trigger && st.type === 'fx') ui.trigger.hidden = st.mode === 'timeline' || !st.multipleEvents;
    if (ui.range) ui.range.disabled = !ready;
  }
  function syncTransport(ctx) {
    var st = state(ctx), ui = st.ui;
    if (ui.range) ui.range.value = String(st.duration > 0 ? Math.round(st.time / st.duration * 1000) : 0);
    if (ui.time) ui.time.textContent = fmtTime(st.time) + ' / ' + fmtTime(st.duration);
    if (ui.range) ui.range.setAttribute('aria-valuetext', fmtTime(st.time) + ' of ' + fmtTime(st.duration));
  }

  /* ---- drawing ---- */

  function sizeCanvas(ctx) {
    var st = state(ctx), cv = st.canvas, host = st.stageEl;
    if (!cv || !host) return false;
    var dpr = (typeof window !== 'undefined' && window.devicePixelRatio) || 1;
    var w = Math.max(1, Math.floor(host.clientWidth || 0)), h = Math.max(1, Math.floor(host.clientHeight || 0));
    if (st.mode === 'timeline' && st.data) h = Math.max(h - 1, timelineLayout(st.data).height);
    if (st.mode === 'timeline' && st.data && host.clientHeight && h > host.clientHeight) w = Math.max(1, w - 14);
    if (cv.width !== Math.round(w * dpr) || cv.height !== Math.round(h * dpr)) {
      cv.width = Math.round(w * dpr); cv.height = Math.round(h * dpr);
      if (cv.style) { cv.style.width = w + 'px'; cv.style.height = h + 'px'; }
    }
    st.w = w; st.h = h; st.dpr = dpr;
    return true;
  }
  // Composite all refractive sprites in one pass. A neutral vector leaves
  // the scene intact. Never show an unshaded vector field as a color sprite.
  function distortionTarget(st, g) {
    var root = st.parent || st;
    if (!g.getTransform || !root.canvas) return null;
    if (!root.vectors) root.vectors = makeCanvas(1, 1);
    var cv = root.vectors, dst = cv.getContext('2d');
    if (!root.refract) {
      var w = root.canvas.width, h = root.canvas.height;
      if (cv.width !== w || cv.height !== h) { cv.width = w; cv.height = h; }
      dst.setTransform(1, 0, 0, 1, 0, 0);
      dst.globalAlpha = 1; dst.fillStyle = 'rgb(128,128,0)'; dst.fillRect(0, 0, w, h);
      root.refract = true;
    }
    dst.setTransform(g.getTransform());
    return dst;
  }
  function createRefraction() {
    var cv = makeCanvas(1, 1), gl = cv && cv.getContext('webgl2', {alpha:false, antialias:false});
    if (!gl || !gl.createShader) return null;
    var program = gl.createProgram();
    function shader(type, src) {
      var sh = gl.createShader(type);
      gl.shaderSource(sh, '#version 300 es\n' + src);
      gl.compileShader(sh); gl.attachShader(program, sh); gl.deleteShader(sh);
    }
    shader(gl.VERTEX_SHADER, 'out vec2 uv; void main(){ vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2); uv=vec2(p.x,1.-p.y); gl_Position=vec4(p*2.-1.,0.,1.); }');
    shader(gl.FRAGMENT_SHADER, 'precision highp float; in vec2 uv; uniform sampler2D scene,field; out vec4 col; void main(){ vec2 d=texture(field,uv).rg-vec2(128./255.); col=texture(scene,uv+d*0.04); }');
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) { gl.deleteProgram(program); return null; }
    gl.useProgram(program);
    var textures = ['scene', 'field'].map(function (name, i) {
      var t = gl.createTexture();
      gl.activeTexture(gl.TEXTURE0 + i); gl.bindTexture(gl.TEXTURE_2D, t);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      gl.uniform1i(gl.getUniformLocation(program, name), i);
      return t;
    });
    return {
      draw:function (scene, field, g) {
        if (cv.width !== scene.width || cv.height !== scene.height) {
          cv.width = scene.width; cv.height = scene.height;
          gl.viewport(0, 0, cv.width, cv.height);
        }
        [scene, field].forEach(function (src, i) {
          gl.activeTexture(gl.TEXTURE0 + i);
          gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, src);
        });
        gl.drawArrays(gl.TRIANGLES, 0, 3);
        if (!gl.isContextLost()) {
          g.save(); g.setTransform(1, 0, 0, 1, 0, 0); g.drawImage(cv, 0, 0); g.restore();
        }
      },
      dispose:function () {
        textures.forEach(function (t) { gl.deleteTexture(t); });
        gl.deleteProgram(program);
        var ext = gl.getExtension('WEBGL_lose_context');
        if (ext) ext.loseContext();
      }
    };
  }
  function draw(ctx) {
    var st = state(ctx);
    if (!st.g || !st.data || !sizeCanvas(ctx)) return;
    var g = st.g;
    g.setTransform(st.dpr, 0, 0, st.dpr, 0, 0);
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
    st.refract = false;
    g.clearRect(0, 0, st.w, st.h);
    if (st.mode === 'timeline') drawTimeline(ctx, g);
    else {
      var bg = '';
      try { bg = typeof getComputedStyle === 'function' ? getComputedStyle(st.stageEl).backgroundColor : ''; } catch (e) { bg = ''; }
      if (bg) { g.fillStyle = bg; g.fillRect(0, 0, st.w, st.h); }
      if (st.type === 'fx') drawEffect(ctx, g);
      else if (st.type === 'particle') drawParticles(ctx, g);
      else if (st.type === 'ribbon') drawRibbon(ctx, g);
      else if (st.type === 'flare') drawFlare(ctx, g);
      else if (st.type === 'ebolt') drawBolt(ctx, g);
      if (st.refract) {
        if (st.warp === undefined) st.warp = createRefraction();
        if (st.warp) st.warp.draw(st.canvas, st.vectors, g);
      }
    }
  }

  function drawTimeline(ctx, g) {
    var st = state(ctx), d = st.data, p = palette(st), lay = timelineLayout(d), span = timelineSpan(d);
    var x0 = GUTTER, x1 = st.w - 12, pps = (x1 - x0) / span, step = rulerStep(pps);
    st.hits = [];
    st.tl = {x0: x0, x1: x1, pps: pps, span: span};
    g.font = '10.5px ' + p.font;
    g.textBaseline = 'middle';
    /* ruler and grid */
    g.fillStyle = p.panel2; g.fillRect(0, 0, st.w, RULER);
    g.strokeStyle = p.border; g.lineWidth = 1;
    for (var s = 0; s <= span + 1e-9; s += step) {
      var x = Math.round(x0 + s * pps) + 0.5;
      g.globalAlpha = 0.9; g.beginPath(); g.moveTo(x, RULER - 6); g.lineTo(x, RULER); g.stroke();
      g.globalAlpha = 0.45; g.beginPath(); g.moveTo(x, RULER); g.lineTo(x, lay.height); g.stroke();
      g.globalAlpha = 1; g.fillStyle = p.muted; g.textAlign = 'left';
      g.fillText((Math.round(s * 1000) / 1000) + 's', x + 3, RULER / 2 - 1);
    }
    g.strokeStyle = p.border2; g.beginPath(); g.moveTo(0, RULER + 0.5); g.lineTo(st.w, RULER + 0.5); g.stroke();
    /* lanes */
    lay.lanes.forEach(function (lane) {
      var col = p.lanes[lane.lane];
      g.fillStyle = col; g.globalAlpha = 0.1; g.fillRect(0, lane.y, st.w, LANE_HEAD + lane.rows.length * ROW); g.globalAlpha = 1;
      g.fillStyle = col; g.fillRect(0, lane.y, 3, LANE_HEAD + lane.rows.length * ROW);
      g.fillStyle = p.text; g.textAlign = 'left'; g.font = '600 11px ' + p.font;
      g.fillText(lane.label + ' (' + lane.rows.length + ')', 9, lane.y + LANE_HEAD / 2);
      g.font = '10.5px ' + p.font;
      lane.rows.forEach(function (row) {
        var a = row.action, sel = st.sel === a.index;
        var start = num(a.start), startMax = Math.max(start, num(a.startMax, start));
        var end = actionEnd(a, span);
        var bx = x0 + start * pps, bw = Math.max(3, (end - start) * pps), by = row.y + 3, bh = ROW - 6;
        var live = st.time >= start && st.time <= end;
        if (sel) { g.fillStyle = p.sel; g.fillRect(0, row.y, st.w, ROW); }
        g.fillStyle = sel ? p.text : p.muted;
        g.save(); g.beginPath(); g.rect(0, row.y, GUTTER - 8, ROW); g.clip();
        g.fillText(actionLabel(a), 14, row.y + ROW / 2);
        g.restore();
        /* the delay window (a random start between start and startMax), then the action itself */
        if (startMax > start) { g.fillStyle = col; g.globalAlpha = 0.28; g.fillRect(bx, by, (startMax - start) * pps, bh); }
        var fi = Math.max(0, num(a.fadeIn)) * pps, fo = a.infinite ? 0 : Math.max(0, num(a.fadeOut)) * pps;
        var sx = x0 + startMax * pps, sw = Math.max(3, x0 + end * pps - sx);
        g.fillStyle = col; g.globalAlpha = live ? 0.95 : 0.7;
        g.fillRect(sx + Math.min(fi, sw / 2), by, Math.max(1, sw - Math.min(fi, sw / 2) - Math.min(fo, sw / 2)), bh);
        g.globalAlpha = live ? 0.55 : 0.35;
        if (fi > 0) g.fillRect(sx, by, Math.min(fi, sw / 2), bh);
        if (fo > 0) g.fillRect(sx + sw - Math.min(fo, sw / 2), by, Math.min(fo, sw / 2), bh);
        g.globalAlpha = 1;
        if (a.infinite) {
          g.strokeStyle = col; g.setLineDash && g.setLineDash([3, 3]);
          g.beginPath(); g.moveTo(x1, by); g.lineTo(x1, by + bh); g.stroke();
          g.setLineDash && g.setLineDash([]);
        }
        if (a.looping) {
          g.strokeStyle = p.panel; g.globalAlpha = 0.8;
          for (var lx = sx + 8; lx < sx + sw - 2; lx += 10) { g.beginPath(); g.moveTo(lx, by + bh - 2); g.lineTo(lx + 3, by + 2); g.stroke(); }
          g.globalAlpha = 1;
        }
        if (sel) { g.strokeStyle = p.accent; g.lineWidth = 2; g.strokeRect(bx - 1, by - 1, Math.max(bw, sw + (sx - bx)) + 2, bh + 2); g.lineWidth = 1; }
        st.hits.push({x: bx - 2, y: row.y, w: Math.max(bw, sx + sw - bx) + 4, h: ROW, index: a.index});
      });
    });
    /* the playhead */
    var px = Math.round(x0 + st.time * pps) + 0.5;
    g.strokeStyle = p.accent; g.lineWidth = 1.5;
    g.beginPath(); g.moveTo(px, 0); g.lineTo(px, lay.height); g.stroke();
    g.fillStyle = p.accent;
    g.beginPath(); g.moveTo(px - 5, 0); g.lineTo(px + 5, 0); g.lineTo(px, 7); g.closePath(); g.fill();
    g.lineWidth = 1;
  }

  /* The sprite as a canvas (decoded once), or a soft round glow when the material has none. */
  function makeCanvas(w, h) {
    if (typeof document === 'undefined' || !document.createElement) return null;
    var c = document.createElement('canvas');
    if (!c || !c.getContext) return null;
    c.width = w; c.height = h;
    return c;
  }
  function decodeSprite(sp) {
    if (!sp || !sp.rgba || typeof atob !== 'function') return null;
    var w = num(sp.w), h = num(sp.h);
    var bin;
    try { bin = atob(sp.rgba); } catch (e) { return null; }
    if (!w || !h || bin.length < w * h * 4) return null;
    var c = makeCanvas(w, h), g = c && c.getContext('2d');
    if (!g || !g.createImageData) return null;
    var img = g.createImageData(w, h), opaque = true;
    for (var i = 0; i < w * h * 4; i++) img.data[i] = bin.charCodeAt(i);
    for (i = 3; i < w * h * 4; i += 4) if (img.data[i] < 250) { opaque = false; break; }
    /* An opaque texture drawn with alpha blending would show its square: use its brightness as coverage. */
    if (sp.blend === 'distort') {
      // Liquid sheets store signed refraction and coverage in RG. Other
      // distortion sheets carry a 2D vector around neutral grey.
      var liquid = /liquid/i.test(sp.program);
      for (i = 0; i < w * h * 4; i += 4) {
        if (liquid) {
          img.data[i + 3] = img.data[i + 3] * img.data[i + 1] / 255;
          img.data[i + 1] = 128;
        }
      }
    } else if (opaque && sp.blend !== 'add') {
      for (i = 0; i < w * h * 4; i += 4) img.data[i + 3] = Math.max(img.data[i], img.data[i + 1], img.data[i + 2]);
    }
    c.pixels = img.data;
    g.putImageData(img, 0, 0);
    c.bands = spriteBands(img.data, w, h);
    return c;
  }
  /* The sprite's horizontal bands: runs of rows with coverage, split by (nearly) empty rows. An electric-bolt
     texture stacks several bolt variants this way; a bolt draws one of them across its width. */
  function spriteBands(data, w, h) {
    var rows = [], peak = 0, bands = [], start = -1;
    for (var y = 0; y < h; y++) {
      var sum = 0;
      for (var x = 0; x < w; x++) {
        var o = (y * w + x) * 4;
        sum += Math.max(data[o], data[o + 1], data[o + 2]) * data[o + 3] / 255;
      }
      rows.push(sum / w);
      if (sum / w > peak) peak = sum / w;
    }
    for (y = 0; y <= h; y++) {
      var on = y < h && rows[y] > peak * 0.12;
      if (on && start < 0) start = y;
      if (!on && start >= 0) { bands.push([Math.max(0, start - 1), Math.min(h, y + 1)]); start = -1; }
    }
    return bands.length ? bands : [[0, h]];
  }
  function glowSprite() {
    var n = 64, c = makeCanvas(n, n), g = c && c.getContext('2d');
    if (!g || !g.createImageData) return null;
    var img = g.createImageData(n, n);
    for (var y = 0; y < n; y++) for (var x = 0; x < n; x++) {
      var dx = (x + 0.5) / n * 2 - 1, dy = (y + 0.5) / n * 2 - 1, r = Math.sqrt(dx * dx + dy * dy);
      var a = r >= 1 ? 0 : Math.pow(1 - r, 2.2), o = (y * n + x) * 4;
      img.data[o] = img.data[o + 1] = img.data[o + 2] = 255;
      img.data[o + 3] = Math.round(a * 255);
    }
    c.pixels = img.data;
    g.putImageData(img, 0, 0);
    return c;
  }
  /* The browser has one shared asset worker. Bound both outstanding reads and
     retained decoded sheets, and discard old trigger results on a switch. */
  function pump(ctx) {
    var st = ctx.fx;
    if (!st || !ctx.alive()) return;
    while (st.pending < 3 && st.queue.length) {
      var job = st.queue.shift();
      st.pending++;
      ctx.request('inspect', job.params, complete(job));
    }
    function complete(job) {
      return function (reply) {
        st.pending--;
        if (job.generation === st.generation) job.done(reply.ok && reply.data);
        pump(ctx);
      };
    }
  }
  function read(ctx, params, done) {
    var st = ctx.fx;
    st.queue.push({generation:st.generation, params:params, done:done});
    pump(ctx);
  }
  function loadMaterials(ctx, layer) {
    var st = ctx.fx, data = layer.data;
    layer.sprites = st.sprites;
    layer.materials = new Map();
    (data.materials || []).forEach(function (m) {
      layer.materials.set(m.name, m);
      if (m.mask) request(m.mask, 128);
      if (!m.sprite) return;
      var sheet = (data.stages || []).some(function (s) {
        return s.material === m.name && s.tex && s.tex.columns * s.tex.rows > 1;
      });
      request(m.name, sheet ? 512 : 128);
    });
    function request(name, edge) {
      if (st.sprites.has(name) || st.sprites.size >= 80) return;
      st.sprites.set(name, null);
      read(ctx, {action:'sprite', args:{material:name, size:edge}}, function (s) {
        var c = decodeSprite(s);
        if (!c) return;
        c.assetKey = name;
        st.sprites.set(name, c);
        if (!st.playing) draw(ctx);
      });
    }
  }
  function texture(st, name) {
    return st.sprites.get(name) || (st.data.sprite && name === st.data.sprite.material ? st.spriteCanvas : null);
  }
  var PARTS = {particle:5, ribbon:22, flare:23, ebolt:24};
  function visualRefs(d, a) {
    return (a.refs || []).map(function (i) { return d.assets && d.assets[i]; })
      .filter(function (r) { return r && PARTS[r.type] && r.path; });
  }
  // A sound cue is playable in its own right. Keep the FX selection (and its
  // declaration, placement and export), but route reads to the sound stage.
  function mountCue(ctx, sound) {
    var st = ctx.fx;
    if (!st.toolbar || !st.transport) return false;
    st.cue = assetsWorkbench.embeddedStage(ctx, 'audio', 'sound', 3, sound.path);
    if (!st.cue) return false;
    var audio = st.cue.stage, child = st.cue.ctx;
    st.toolbar.innerHTML = st.host.innerHTML = st.transport.innerHTML = '';
    ctx.showTransport(true);
    audio.renderToolbar(st.toolbar, child);
    audio.mountStage(st.host, st.transport, child);
    return true;
  }
  // Extra conditions are variants of an event, not simultaneous layers.
  function conditions(a) {
    return (a.extra || []).filter(function (k) { return k && k !== 'FX_EXTRA_COND_NONE'; }).sort().join('+');
  }
  function triggerOptions(actions, triggers) {
    var choices = [];
    (triggers.length ? triggers : ['']).forEach(function (trigger) {
      var variants = new Set();
      actions.forEach(function (a) {
        if (!trigger || (a.startOn || []).indexOf(trigger) >= 0) variants.add(conditions(a));
      });
      function title(s) {
        var label = s.replace(/^FX_(EXTRA_COND_)?/, '').replace(/_/g, ' ').toLowerCase();
        return label ? label.charAt(0).toUpperCase() + label.slice(1) : 'Default';
      }
      Array.from(variants).sort().forEach(function (c) {
        choices.push({value:trigger + (c ? '|' + c : ''), label:title(trigger) + (c ? ' / ' + c.split('+').map(title).join(', ') : '')});
      });
    });
    return choices;
  }
  function prepareEffect(ctx) {
    var st = state(ctx), d = st.data, events = new Set(), visual = false;
    d.actions.forEach(function (a) {
      if (!visualRefs(d, a).length && a.type !== 'FX_LIGHT') return;
      visual = true;
      (a.startOn || []).forEach(function (v) { if (v && v !== 'FX_NONE') events.add(v); });
    });
    if (!visual && d.actions.length === 1) {
      var cue = (d.assets || []).find(function (ref) { return ref.type === 'sound' && ref.path; });
      if (cue && mountCue(ctx, cue)) return;
    }
    if (!visual) { st.mode = 'timeline'; st.onlyTiming = true; st.ui.mode.hidden = true; return; }
    var options = triggerOptions(d.actions.filter(function (a) {
      return visualRefs(d, a).length || a.type === 'FX_LIGHT';
    }), Array.from(events));
    var initial = options.find(function (o) { return /PROJECTILE_TRAIL|WEAPON_START_FIRE/.test(o.value); }) || options[0];
    st.trigger = initial ? initial.value : '';
    var sel = st.ui.trigger;
    st.multipleEvents = options.length > 1;
    sel.hidden = !st.multipleEvents;
    sel.innerHTML = options.map(function (o) {
      return '<option value="' + ctx.esc(o.value) + '">' + ctx.esc(o.label) + '</option>';
    }).join('');
    sel.value = st.trigger;
    startLayers(ctx);
  }
  function startLayers(ctx) {
    var st = state(ctx), records = new Map();
    st.generation = (st.generation || 0) + 1;
    st.layers = []; st.queue = []; st.sprites = new Map();
    st.projectile = /PROJECTILE_TRAIL/.test(st.trigger);
    st.visualEnd = 0;
    var choice = st.trigger.split('|'), trigger = choice[0], variant = choice[1] || '';
    var actions = st.data.actions.filter(function (a) {
      return !trigger || !a.startOn || !a.startOn.length || a.startOn.indexOf(trigger) >= 0 || a.startOn.indexOf('FX_NONE') >= 0;
    });
    actions.forEach(function (a) {
      var extra = conditions(a);
      if (extra && !extra.split('+').every(function (key) { return variant.split('+').indexOf(key) >= 0; })) return;
      if (!extra && variant && actions.some(function (other) {
        // A conditional replacement at the same attachment supersedes the default.
        return conditions(other) === variant && other.type === a.type && other.group === a.group &&
          (other.tags || []).join('/') === (a.tags || []).join('/') && other.start === a.start &&
          String(other.offset) === String(a.offset);
      })) return;
      if (!visualRefs(st.data, a).length && a.type !== 'FX_LIGHT') return;
      st.visualEnd = Math.max(st.visualEnd, actionEnd(a, timelineSpan(st.data)));
      if (a.type === 'FX_LIGHT') st.layers.push({action:a, type:'light'});
      visualRefs(st.data, a).forEach(function (ref) {
        var key = ref.type + '/' + ref.path;
        if (st.layers.length >= 64) return;
        var layer = {type:ref.type, action:a, ui:{}, parent:st, sel:-1, tints:{}, backdrop:st.backdrop, path:'line'};
        st.layers.push(layer);
        function attach(d) {
          if (!d) return;
          layer.data = d;
          layer.duration = ref.type === 'particle' ? systemDuration(d) : Math.max(num(d.duration), 0.1);
          if (layer.type === 'particle') layer.fit = particleFit(layer);
          spriteOf(layer);
          loadMaterials(ctx, layer);
        }
        var owner = records.get(key);
        if (owner) { owner.push(attach); return; }
        var watchers = [attach];
        records.set(key, watchers);
        read(ctx, {assetKind:PARTS[ref.type], action:'parse', name:ref.path}, function (d) {
          watchers.forEach(function (fn) { fn(d); });
          if (d && !st.playing) draw(ctx);
          if (!d && !st.layers.some(function (l) { return l.type === 'light' || l.data; })
              && !st.pending && !st.queue.length) {
            st.ui.mode.hidden = true; st.onlyTiming = true; setMode(ctx, 'timeline');
          }
        });
      });
    });
    st.duration = st.visualEnd || timelineSpan(st.data);
  }
  // Fit the projected bounds of the whole effect, including attachments.
  // Sample each system once, so the camera stays put as particles expire.
  function effectView(st) {
    var bounds, unit = camera({w:0, h:0, yaw:st.yaw, pitch:st.pitch}, 1, 0, 0);
    if (!st.projectile) st.layers.forEach(function (part) {
      var a = part.action, f = part.fit;
      if (!f || (st.sel >= 0 && st.sel !== a.index)) return;
      var off = st.sel < 0 && a.offset || [], k = num(a.size, 1) || 1;
      var p = project([num(off[0]), num(off[1]), num(off[2])], unit);
      var box = [p[0] + f.minX * k, p[1] + f.minY * k, p[0] + f.maxX * k, p[1] + f.maxY * k];
      if (!bounds) bounds = box;
      else for (var j = 0; j < 4; ++j) bounds[j] = (j < 2 ? Math.min : Math.max)(bounds[j], box[j]);
    });
    var x = 0, y = 0;
    st.worldSpan = 256;
    if (bounds) {
      x = (bounds[0] + bounds[2]) / 2; y = (bounds[1] + bounds[3]) / 2;
      var extent = Math.max((bounds[2] - bounds[0]) / st.w, (bounds[3] - bounds[1]) / st.h);
      st.worldSpan = clamp(extent * Math.min(st.w, st.h) * 1.32, 12, 4096);
    }
    return camera(st, st.zoom * Math.min(st.w, st.h) / st.worldSpan, x, y);
  }
  function drawEffect(ctx, g) {
    var st = ctx.fx, flares = new Set();
    st.remaining = MAX_TOTAL;
    // Use one camera and clock for all of a trigger's visual layers. A ribbon
    // samples the owner's history while particles originate at the head.
    var view = effectView(st);
    st.travel = st.projectile ? Math.max(0.1, st.layers.reduce(function (end, layer) {
      return Math.max(end, num(layer.action.start) + num(layer.action.duration));
    }, 0)) : st.duration;
    st.layers.forEach(function (part) {
      var a = part.action, age = st.time - num(a.start);
      if (age < 0 || (!a.infinite && a.duration > 0 && st.time > actionEnd(a, st.duration))) return;
      if (st.sel >= 0 && a.index !== st.sel) return;
      if (part.type === 'flare') {
        var stamp = part.data && part.data.name + '/' + (a.offset || []).join(',');
        if (!stamp || flares.has(stamp)) return;
        flares.add(stamp);
      }
      var off = st.sel < 0 && a.offset || [];
      if (st.projectile && part.type !== 'ribbon') {
        var head = emitter({path:'line', travel:st.travel}, st.time, st.worldSpan);
        off = [num(off[0]) + head[0], num(off[1]), num(off[2])];
      }
      var o = project([num(off[0]), num(off[1]), num(off[2])], view);
      g.save();
      g.translate(o[0] - st.w / 2, o[1] - st.h / 2);
      var fade = a.fadeIn > 0 ? Math.min(1, age / a.fadeIn) : 1;
      if (a.fadeOut > 0 && !a.infinite) fade = Math.min(fade, (actionEnd(a, st.duration) - st.time) / a.fadeOut);
      part.opacity = clamp(fade * (a.hasColor ? num(a.color[3], 1) : 1), 0, 1);
      g.globalAlpha = part.opacity;
      if (part.type === 'light') {
        var c = a.hasColor && a.color || [1, 1, 1], radius = Math.max(8, Math.min(st.w, st.h) * 0.3 * st.zoom);
        var x = st.w / 2, y = st.h / 2, gradient = g.createRadialGradient(x, y, 0, x, y, radius);
        gradient.addColorStop(0, 'rgba(' + c.slice(0, 3).map(function (v) { return Math.round(clamp(v, 0, 1) * 255); }).join(',') + ',0.25)');
        gradient.addColorStop(1, 'rgba(0,0,0,0)');
        g.globalCompositeOperation = 'lighter'; g.fillStyle = gradient;
        g.fillRect(x - radius, y - radius, 2 * radius, 2 * radius);
      } else if (part.data) {
        part.travel = st.travel;
        part.time = part.type === 'ribbon' ? st.time : (a.looping || a.infinite) ? age % part.duration : age;
        part.w = st.w; part.h = st.h; part.stageEl = st.stageEl; part.blend = st.blend;
        part.yaw = st.yaw; part.pitch = st.pitch; part.zoom = st.zoom * (num(a.size, 1) || 1);
        var sub = {fx:part};
        if (part.type === 'particle') drawParticles(sub, g);
        if (part.type === 'ribbon') drawRibbon(sub, g);
        if (part.type === 'flare') drawFlare(sub, g);
        if (part.type === 'ebolt') drawBolt(sub, g);
      }
      g.restore();
    });
  }
  function spriteOf(st) {
    if (st.spriteCanvas === undefined) {
      st.spriteCanvas = decodeSprite(st.data && st.data.sprite);
      st.glowCanvas = glowSprite();
    }
    return st.spriteCanvas || st.glowCanvas;
  }
  /* The sprite tinted by an RGB colour (cached in 1/16 steps), alpha kept. */
  function tinted(st, rgb, which) {
    var src = which || texture(st, st.data.material) || spriteOf(st);
    if (!src) return null;
    if (st.action && st.action.hasColor) {
      // Event colors are linear multipliers. Encode for the sRGB preview after multiplication.
      rgb = rgb.map(function (v, i) { return v * Math.pow(Math.max(0, num(st.action.color[i], 1)), 1 / 2.2); });
    }
    var q = [Math.round(clamp(rgb[0], 0, 1) * 15), Math.round(clamp(rgb[1], 0, 1) * 15), Math.round(clamp(rgb[2], 0, 1) * 15)];
    var key = (src.assetKey || (src === st.glowCanvas ? 'g' : 's')) + ':' + q.join(',');
    if (st.tints[key]) return st.tints[key];
    var c = makeCanvas(src.width, src.height), g = c && c.getContext('2d');
    if (!g) return src;
    // Multiply straight RGB. Canvas multiply over translucent pixels adds the tint
    // itself to the transparent part and makes dark edges glow.
    if (!src.pixels) return src;
    var out = g.createImageData(src.width, src.height), raw = src.pixels;
    for (var i = 0; i < raw.length; i += 4) {
      out.data[i] = raw[i] * q[0] / 15;
      out.data[i + 1] = raw[i + 1] * q[1] / 15;
      out.data[i + 2] = raw[i + 2] * q[2] / 15;
      out.data[i + 3] = raw[i + 3];
    }
    g.putImageData(out, 0, 0);
    var area = c.width * c.height;
    st.tintPixels = (st.tintPixels || 0) + area;
    if (st.tintPixels > (st.parent ? 524288 : 4194304)) { st.tints = {}; st.tintPixels = area; }
    st.tints[key] = c;
    return c;
  }
  function blendOf(st, authored) {
    var b = st.blend || authored || 'alpha';
    return (b === 'add' || b === 'distort') ? 'lighter' : 'source-over';
  }

  /* Orbit around the emitter. Each particle remains a camera-facing quad. */
  function camera(st, scale, x, y) {
    var yaw = num(st.yaw), pitch = num(st.pitch), pan = st.pan || [0, 0];
    return {cx:st.w / 2 + pan[0], cy:st.h / 2 + pan[1], ox:x, oy:y, scale:scale,
      c:Math.cos(yaw), s:Math.sin(yaw), cp:Math.cos(pitch), sp:Math.sin(pitch)};
  }
  function project(v, view) {
    var x = v[0] * view.c - v[1] * view.s;
    var y = -v[2] * view.cp - (v[0] * view.s + v[1] * view.c) * view.sp;
    return [view.cx + (x - view.ox) * view.scale, view.cy + (y - view.oy) * view.scale];
  }
  /* The middle 94% of where the particles actually go over the whole preview (16 moments, up to 60
     particles a stage), in the unit side view: the decl's bounds include rare far debris and would shrink
     everything else to a dot. */
  function particleFit(st) {
    var d = st.data, xs = [], ys = [], unit = camera({w:0, h:0, yaw:0.32, pitch:0.28}, 1, 0, 0), tables = d.tableCurves || [];
    (d.stages || []).forEach(function (s, si) {
      var tm = stageTiming(s), count = Math.max(0, Math.floor(num(s.count))), n = Math.min(count, 60);
      for (var k = 0; k < 16; k++) {
        var t = st.duration * (k + 0.5) / 16;
        for (var i = 0; i < n; i++) {
          var pa = particleAt(s, si, Math.floor(i * count / n), count, t, tables, tm);
          if (!pa) continue;
          var at = project(pa.pos, unit), r = Math.min(pa.size, 4096) * 0.5;
          xs.push(at[0] - r, at[0] + r); ys.push(at[1] - r, at[1] + r);
        }
      }
    });
    if (xs.length < 4) return null;
    xs.sort(function (a, b) { return a - b; }); ys.sort(function (a, b) { return a - b; });
    var lo = Math.floor(xs.length * 0.03), hi = Math.ceil(xs.length * 0.97) - 1;
    return {minX: xs[lo], maxX: xs[hi], minY: ys[lo], maxY: ys[hi]};
  }
  function particleView(st) {
    if (st.parent) return camera(st, Math.min(st.w, st.h) * st.zoom / st.parent.worldSpan, 0, 0);
    if (st.fit === undefined) st.fit = particleFit(st);
    if (st.fit) {
      var f = st.fit, sc = Math.min(st.w * 0.8 / Math.max(8, f.maxX - f.minX), st.h * 0.8 / Math.max(8, f.maxY - f.minY));
      return camera(st, sc * st.zoom, (f.minX + f.maxX) / 2, (f.minY + f.maxY) / 2);
    }
    var d = st.data, b = d.bounds;
    function ok(bb) { return bb && bb[0] && bb[1] && (Math.abs(bb[1][0] - bb[0][0]) + Math.abs(bb[1][1] - bb[0][1]) + Math.abs(bb[1][2] - bb[0][2])) > 1; }
    if (!ok(b)) {
      b = null;
      (d.stages || []).forEach(function (s) {
        if (!ok(s.bounds)) return;
        if (!b) b = [s.bounds[0].slice(), s.bounds[1].slice()];
        else for (var k = 0; k < 3; k++) { b[0][k] = Math.min(b[0][k], s.bounds[0][k]); b[1][k] = Math.max(b[1][k], s.bounds[1][k]); }
      });
    }
    if (!b) b = [[-32, -32, -16], [32, 32, 64]];
    var xs = [], ys = [], unit = camera({w:0, h:0, yaw:0.32, pitch:0.28}, 1, 0, 0);
    for (var i = 0; i < 8; i++) {
      var p = project([b[i & 1][0], b[(i >> 1) & 1][1], b[(i >> 2) & 1][2]], unit);
      xs.push(p[0]); ys.push(p[1]);
    }
    var minX = Math.min.apply(null, xs), maxX = Math.max.apply(null, xs), minY = Math.min.apply(null, ys), maxY = Math.max.apply(null, ys);
    var scale = Math.min(st.w * 0.8 / Math.max(8, maxX - minX), st.h * 0.8 / Math.max(8, maxY - minY));
    return camera(st, scale * st.zoom, (minX + maxX) / 2, (minY + maxY) / 2);
  }
  function drawGround(st, g, view) {
    var p = palette(st), o = project([0, 0, 0], view);
    g.globalAlpha = 0.5; g.strokeStyle = p.border2; g.lineWidth = 1;
    g.beginPath(); g.moveTo(o[0] - 10, o[1]); g.lineTo(o[0] + 10, o[1]); g.moveTo(o[0], o[1] - 10); g.lineTo(o[0], o[1] + 10); g.stroke();
    g.globalAlpha = 1;
  }
  function drawParticles(ctx, g) {
    var st = state(ctx), d = st.data, view = particleView(st), tables = d.tableCurves || [];
    var stages = d.stages || [], budget = st.parent ? st.parent.remaining : MAX_TOTAL, src = spriteOf(st);
    if (!st.parent) drawGround(st, g, view);
    stages.forEach(function (s, si) {
      var tm = stageTiming(s), count = Math.max(0, Math.floor(num(s.count)));
      if (st.time < tm.start || st.time > tm.end) return;
      var n = Math.min(count, MAX_PARTICLES, budget);
      if (n <= 0) return;
      budget -= n;
      if (st.parent) st.parent.remaining -= n;
      var stride = count / n, dim = st.sel >= 0 && st.sel !== si;
      var useSprite = texture(st, s.material);
      var distort = s.blend === 'distort';
      var target = distort ? (useSprite && distortionTarget(st, g)) : g;
      if (!target) return;
      var tex = s.tex || {}, frames = Math.max(1, num(tex.columns, 1) * num(tex.rows, 1));
      target.globalCompositeOperation = distort ? 'source-over' : blendOf(st, s.blend);
      for (var i = 0; i < n; i++) {
        var pa = particleAt(s, si, Math.floor(i * stride), count, st.time, tables, tm);
        if (!pa) continue;
        var a = clamp(pa.rgba[3] * num(st.opacity, 1) * (dim ? 0.18 : 1), 0, 1);
        if (a <= 0.004) continue;
        var rgb = [pa.rgba[0] * pa.bright, pa.rgba[1] * pa.bright, pa.rgba[2] * pa.bright];
        var img = distort ? useSprite : tinted(st, rgb, useSprite || st.glowCanvas || src);
        var at = project(pa.pos, view), size = Math.max(1.5, pa.size * view.scale), w = size * pa.aspect, h = size;
        var orient = String((s.orientation && s.orientation.type) || 'POR_VIEW');
        if (st.parent && st.parent.projectile) {
          var past = Math.max(0, st.parent.time - pa.age);
          var shift = 0.76 * st.parent.worldSpan * (past - st.parent.time) / st.parent.travel;
          at[0] += shift * view.c * view.scale;
          at[1] -= shift * view.s * view.sp * view.scale;
        }
        target.globalAlpha = a;
        target.save();
        target.translate(at[0], at[1]);
        if (orient.indexOf('AIMED') >= 0 || orient.indexOf('TRAIL') >= 0) {
          var pr = project(pa.prev, view), dx = at[0] - pr[0], dy = at[1] - pr[1], len = Math.sqrt(dx * dx + dy * dy);
          target.rotate(Math.atan2(dy, dx));
          w = Math.max(w, len + h * 0.5);
        } else {
          if (orient === 'POR_Z' || orient === 'POR_XYZ' || orient === 'POR_X' || orient === 'POR_Y') target.scale(1, orient === 'POR_Z' ? 0.4 : 0.75);
          target.rotate(pa.angle * Math.PI / 180);
        }
        if (s.flipS || s.flipT) target.scale(s.flipS ? -1 : 1, s.flipT ? -1 : 1);
        var left = /AIMED|TRAIL/.test(orient) ? -w + h * 0.25 : -w / 2;
        if (img && useSprite && frames > 1) {
          var cols = Math.max(1, num(tex.columns, 1)), rows = Math.max(1, num(tex.rows, 1));
          /* Some packed flipbooks write a frame count in numColumns and
             omit numRows. Only fold a strip when square cells tile exactly. */
          var across = Math.round(Math.sqrt(frames * img.width / img.height));
          if (rows === 1 && cols >= 8 && across > 1 && across < cols && !(frames % across)
              && across * across * img.height === frames * img.width) {
            cols = across; rows = frames / across;
          }
          var rate = parmAt(tex.rate, pa.f, pa.frameSeed, 0, tables);
          var start = num(tex.startFrame) < 0 ? Math.floor(pa.frameSeed * frames) : num(tex.startFrame);
          var fr = String(tex.type || '').indexOf('RANDOM') >= 0 ? Math.floor(pa.frameSeed * frames)
            : rate > 0 ? Math.floor(start + pa.age * rate) : /CYLE_RATE|CYCLE_RATE/.test(tex.type) ? start : Math.floor(pa.f * frames);
          fr = /SINGLE/.test(tex.type) ? clamp(fr, 0, frames - 1) : ((fr % frames) + frames) % frames;
          var fw = img.width / cols, fh = img.height / rows;
          target.drawImage(img, (fr % cols) * fw, Math.floor(fr / cols) * fh, fw, fh, left, -h / 2, w, h);
        } else if (img) target.drawImage(img, left, -h / 2, w, h);
        target.restore();
      }
    });
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
  }
  /* The affine map [a, b, c, d, e, f] (canvas transform order) that takes three texture points t0..t2 to
     three stage points p0..p2; null when the texture triangle is degenerate. */
  function triMatrix(p0, p1, p2, t0, t1, t2) {
    var den = t0[0] * (t2[1] - t1[1]) - t1[0] * t2[1] + t2[0] * t1[1] + (t1[0] - t2[0]) * t0[1];
    if (!den) return null;
    var a = -(t0[1] * (p2[0] - p1[0]) - t1[1] * p2[0] + t2[1] * p1[0] + (t1[1] - t2[1]) * p0[0]) / den;
    var b = (t1[1] * p2[1] + t0[1] * (p1[1] - p2[1]) - t2[1] * p1[1] + (t2[1] - t1[1]) * p0[1]) / den;
    var c = (t0[0] * (p2[0] - p1[0]) - t1[0] * p2[0] + t2[0] * p1[0] + (t1[0] - t2[0]) * p0[0]) / den;
    var d = -(t1[0] * p2[1] + t0[0] * (p1[1] - p2[1]) - t2[0] * p1[1] + (t2[0] - t1[0]) * p0[1]) / den;
    var e = (t0[0] * (t2[1] * p1[0] - t1[1] * p2[0]) + t0[1] * (t1[0] * p2[0] - t2[0] * p1[0]) + (t2[0] * t1[1] - t1[0] * t2[1]) * p0[0]) / den;
    var f = (t0[0] * (t2[1] * p1[1] - t1[1] * p2[1]) + t0[1] * (t1[0] * p2[1] - t2[0] * p1[1]) + (t2[0] * t1[1] - t1[0] * t2[1]) * p0[1]) / den;
    return [a, b, c, d, e, f];
  }
  /* A strip through points with a width per point: each segment is the quad between its two nodes' edge
     points, so neighbours share edges. The quad is clipped once and filled with the texture laid on a frame
     along the segment that is wider and longer than the quad, so mitred corners are covered and no inner
     edge is drawn twice (a doubled edge shows as a bright line under additive blending). The texture runs
     along the strip once every uScale pixels; band [y0, y1] picks rows of it across the width. */
  function drawStrip(st, g, pts, widths, alphas, rgb, img, uScale, band, us, uv) {
    var n = pts.length;
    if (n < 2 || !img) return;
    var L = [], R = [];
    var pattern = us && g.createPattern ? g.createPattern(img, 'repeat') : null;
    for (var i = 0; i < n; i++) {
      var a = pts[Math.max(0, i - 1)], b = pts[Math.min(n - 1, i + 1)];
      var tx = b[0] - a[0], ty = b[1] - a[1], tl = Math.sqrt(tx * tx + ty * ty) || 1, h = widths[i] / 2;
      L.push([pts[i][0] - ty / tl * h, pts[i][1] + tx / tl * h]);
      R.push([pts[i][0] + ty / tl * h, pts[i][1] - tx / tl * h]);
    }
    var u = 0, sw = img.width, v0 = band ? band[0] : 0, v1 = band ? band[1] : img.height;
    for (i = 1; i < n; i++) {
      var p0 = pts[i - 1], p1 = pts[i], dx = p1[0] - p0[0], dy = p1[1] - p0[1], len = Math.sqrt(dx * dx + dy * dy);
      var al = clamp((alphas[i - 1] + alphas[i]) / 2, 0, 1);
      var ua = ((u / uScale) % 1 + 1) % 1 * sw, du = sw / uScale;
      u += len;
      if (len < 0.01 || al <= 0.004) continue;
      if (ua + len * du > sw) ua = Math.max(0, sw - len * du);   /* a segment that wraps the texture keeps its end */
      if (us) {
        ua = (us[i-1] % 1) * sw;
        du = (us[i] - us[i-1]) * sw / len;
        v0 = (st.time * uv[3] % 1) * img.height;
        v1 = v0 + img.height * (uv[1] || 1);
      }
      var ux = dx / len, uy = dy / len, nx = -uy, ny = ux;
      var hw = Math.max(widths[i - 1], widths[i]) / 2, ext = hw + 1;
      /* the frame: from ext before p0 to ext past p1 along the segment, hw either side of it */
      var o = [p0[0] - ux * ext + nx * hw, p0[1] - uy * ext + ny * hw];
      var oX = [o[0] + ux * (len + 2 * ext), o[1] + uy * (len + 2 * ext)];
      var oY = [o[0] - nx * 2 * hw, o[1] - ny * 2 * hw];
      var s0 = ua - ext * du, s1 = ua + (len + ext) * du;
      var m = triMatrix(o, oX, oY, [s0, v0], [s1, v0], [s0, v1]);
      if (!m) continue;
      var l0 = L[i - 1], l1 = L[i], r0 = R[i - 1], r1 = R[i];
      g.save();
      g.beginPath(); g.moveTo(l0[0], l0[1]); g.lineTo(l1[0], l1[1]); g.lineTo(r1[0], r1[1]); g.lineTo(r0[0], r0[1]); g.closePath();
      g.clip();
      g.globalAlpha = al;
      g.transform(m[0], m[1], m[2], m[3], m[4], m[5]);
      var c0 = clamp(s0, 0, sw), c1 = clamp(s1, 0, sw);
      if (pattern) {
        g.fillStyle = pattern;
        g.fillRect(s0, v0, s1 - s0, v1 - v0);
      } else if (c1 - c0 > 0.01) g.drawImage(img, c0, v0, c1 - c0, v1 - v0, c0, v0, c1 - c0, v1 - v0);
      g.restore();
    }
  }
  function drawRibbon(ctx, g) {
    var st = state(ctx), r = st.data, sw = Math.max(num(r.startWidth), num(r.endWidth), 1);
    var span = st.parent ? st.parent.worldSpan : Math.max(200, sw * 7, Math.min(num(r.maxLength), 1600));
    var scale = Math.min(st.w, st.h * (st.parent ? 1 : 1.25)) * st.zoom / span;
    if (st.path === 'draw') scale = st.w / span;
    var view = camera(st, scale, 0, 0), nodes = ribbonNodes(r, st.time, span, st);
    var mat = st.materials && st.materials.get(r.material) || {}, tint = mat.tint || [1,1,1,1];
    var col = (r.color || [1,1,1,1]).map(function (c, i) { return c * tint[i] * (i === 3 ? 1 : num(mat.factor,1)); });
    var pts = [], widths = [], alphas = [], fi = num(r.fadeIn), fo = num(r.fadeOut);
    nodes.forEach(function (nd) {
      pts.push(project(nd.pos, view));
      widths.push(Math.max(1, (num(r.startWidth) + (num(r.endWidth) - num(r.startWidth)) * nd.f) * scale));
      var a = nd.f < fi ? nd.f / fi : fo > 0 ? Math.min(1, (1 - nd.f) / fo) : 1;
      alphas.push(clamp(a * num(st.opacity, 1) * num(col[3], 1), 0, 1));
    });
    g.globalCompositeOperation = blendOf(st, r.blend);
    var img = tinted(st, col, null);
    var mask = mat.mask && st.sprites.get(mat.mask);
    if (mask && img && st.maskedSource !== img) {
      var masked = makeCanvas(img.width, img.height), mg = masked.getContext('2d');
      mg.drawImage(img, 0, 0); mg.globalCompositeOperation = 'destination-in';
      mg.drawImage(mask, 0, 0, img.width, img.height);
      st.maskedSource = img; st.masked = masked;
    }
    var uv = mat.tiling || [1,1,0,0];
    var us = nodes.map(function (node, i) {
      var u = r.textureRepeat && r.textureRepeatDistance > 0 ? node.length / r.textureRepeatDistance : i / Math.max(1, nodes.length - 1);
      return u * (uv[0] || 1) + st.time * uv[2];
    });
    drawStrip(st, g, pts, widths, alphas, col, mask ? st.masked : img, 1, null, us, uv);
    g.globalCompositeOperation = 'source-over'; g.globalAlpha = 1;
  }
  function drawBolt(ctx, g) {
    var st = state(ctx), b = st.data, col = b.color || [1, 1, 1, 1];
    var len = Math.max(256, num(b.startWidth) * 6), scale = st.w * 0.7 * st.zoom / len;
    var view = camera(st, scale, 0, 0), a = project([-len/2,0,0], view), z = project([len/2,0,0], view);
    var period = 0.05 / Math.max(0.1, num(b.jitterSpeed, 1) || 1);
    var dur = num(b.duration) > 0 ? num(b.duration) : st.duration;
    var flash = st.time % dur, seed = Math.floor(st.time / period) + 1;
    var geo = boltPoints({subdivisions: b.subdivisions, maxDeviation: num(b.maxDeviation, 20) * scale, branchProbability: b.branchProbability,
      maxBranchLevels: b.maxBranchLevels, branchLength: [num((b.branchLength || [])[0]) * scale, num((b.branchLength || [])[1]) * scale],
      branchSubdivisions: b.branchSubdivisions, maxBranchDeviation: num(b.maxBranchDeviation) * scale, maxBranchAngle: b.maxBranchAngle}, a, z, seed);
    var additive = blendOf(st, b.blend) === 'lighter';
    var passes = additive ? clamp(Math.round(num(b.brightness, 1) / 2), 1, 4) : 1;
    var bright = additive ? 1 : clamp(num(b.brightness, 1) / 4, 0.3, 1);
    var life = clamp(1 - flash / dur * 0.6, 0.4, 1);
    g.globalCompositeOperation = blendOf(st, b.blend);
    var src = texture(st, b.material) || spriteOf(st);
    var mat = st.materials.get(b.material) || {}, tint = mat.tint || [1, 1, 1, 1];
    var img = tinted(st, col.map(function (v, i) { return v * tint[i]; }), src);
    var bands = (src && src.bands) || null;
    var band = bands ? bands[seed % bands.length] : null;
    function run(points, w0, w1) {
      var widths = [], alphas = [], total = 0;
      for (var i = 1; i < points.length; i++) total += Math.sqrt(Math.pow(points[i][0] - points[i - 1][0], 2) + Math.pow(points[i][1] - points[i - 1][1], 2));
      points.forEach(function (p, i) {
        var f = points.length > 1 ? i / (points.length - 1) : 0;
        widths.push(Math.max(1.5, (w0 + (w1 - w0) * f) * scale));
        alphas.push(clamp(num(col[3], 1) * num(st.opacity, 1) * bright * life * (b.gradient ? 1 - f * 0.8 : 1), 0, 1));
      });
      for (var k = 0; k < passes; k++) drawStrip(st, g, points, widths, alphas, col, img, Math.max(1, total + 0.01), band);
    }
    run(geo.points, num(b.startWidth, 8) || 8, num(b.endWidth, 8) || 8);
    geo.branches.forEach(function (br) { run(br, num(b.branchStartWidth) || num(b.endWidth, 4) * 0.5 || 4, num(b.branchEndWidth) || 2); });
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
  }
  function flareLight(st) {
    if (st.flareLight) return [st.flareLight[0] * st.w, st.flareLight[1] * st.h];
    if (st.parent) return [st.w / 2, st.h / 2];
    var t = st.time;
    return [st.w / 2 + Math.cos(t * 0.8) * st.w * 0.32, st.h / 2 + Math.sin(t * 1.1) * st.h * 0.28];
  }
  function drawFlare(ctx, g) {
    var st = state(ctx), f = st.data, light = flareLight(st), centre = [st.w / 2, st.h / 2];
    var base = Math.min(st.w, st.h) * (st.parent ? 0.32 : 1.15) * st.zoom, bright = clamp(num(f.brightness, 1), 0, 4);
    var p = palette(st);
    g.globalAlpha = 0.6; g.strokeStyle = p.border2; g.lineWidth = 1;
    if (!st.parent) { g.beginPath(); g.arc(light[0], light[1], 6, 0, Math.PI * 2); g.stroke(); }
    g.globalAlpha = 1;
    flarePoints(f, light, centre).forEach(function (fp, i) {
      var s = fp.s, col = s.color || [1, 1, 1, 1];
      var w = Math.max(2, num(s.width) * base), h = Math.max(2, num(s.height) * base);
      // Full-screen flare coordinates are normalized to the authored widescreen viewport.
      if (Math.abs(w / h - 9 / 16) < 0.001) h = w;
      var mat = st.materials.get(s.material) || {}, tint = mat.tint || [1, 1, 1, 1];
      var img = tinted(st, col.map(function (v, j) { return v * bright * tint[j]; }), texture(st, s.material) || st.glowCanvas);
      if (!img) return;
      g.globalCompositeOperation = blendOf(st, s.blend);
      g.globalAlpha = clamp(num(col[3], 1) * num(st.opacity, 1) * (st.parent ? 0.36 : 1) * (st.sel >= 0 && st.sel !== i ? 0.2 : 1), 0, 1);
      g.drawImage(img, fp.x - w / 2, fp.y - h / 2, w, h);
    });
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
  }

  /* ---- mounting ---- */

  function fxButton(ctx, key, icon, label) {
    return '<button type="button" class="btn icon icon-button tl-tool" data-fx="' + key + '" title="' + label
      + '" aria-label="' + label + '">' + ctx.iconSvg(icon) + '</button>';
  }
  function renderToolbar(el, ctx) {
    var st = state(ctx), ui = st.ui, fx = st.type === 'fx';
    st.toolbar = el;
    var paths = st.type === 'ribbon';
    el.innerHTML = (fx ? '<button type="button" class="btn tl-tool" data-fx="mode" aria-pressed="false">Timeline</button>'
        + '<select data-fx="trigger" aria-label="Trigger" title="Trigger" hidden></select>' : '')
      + (paths ? '<select data-fx="paths" aria-label="Emitter path" title="Emitter path"><option value="loop">Figure eight</option>'
        + '<option value="line">Projectile</option><option value="beam">Beam</option><option value="orbit">Orbit</option>'
        + '<option value="draw">Draw path</option></select>' : '')
      + '<select data-fx="bg" aria-label="Background" title="Background"><option value="dark">Dark</option><option value="light">Light</option></select>'
      + '<select data-fx="blend" aria-label="Blend mode" title="Blend mode"><option value="">Original blend</option>'
      + '<option value="alpha">Alpha</option><option value="add">Additive</option></select>'
      + fxButton(ctx, 'reset', 'rotate-ccw', 'Reset view');
    ['mode','trigger','paths','bg','blend','reset'].forEach(function (k) { ui[k] = el.querySelector('[data-fx="' + k + '"]'); });
    listen(st, ui.mode, 'click', function () { setMode(ctx, st.mode === 'timeline' ? 'preview' : 'timeline'); });
    listen(st, ui.trigger, 'change', function () { st.trigger = ui.trigger.value; st.sel = -1; startLayers(ctx); setTime(ctx, 0, true); ctx.refreshInspector(); });
    listen(st, ui.paths, 'change', function () { st.path = ui.paths.value; st.stroke = null;
      if (st.data) st.duration = /^(line|draw)$/.test(st.path) ? 2 + clamp(num(st.data.duration, 0.5), 0.05, 20)
        : clamp(Math.max(4, num(st.data.duration) * 3), 1, 30);
      setTime(ctx, 0, true); });
    listen(st, ui.bg, 'change', function () { setBackdrop(ctx, ui.bg.value); });
    listen(st, ui.blend, 'change', function () { st.blend = ui.blend.value; savePref(ctx, 'fx.blend', st.blend); draw(ctx); });
    listen(st, ui.reset, 'click', function () {
      st.yaw = 0.32; st.pitch = 0.28; st.zoom = 1; st.pan = null; st.flareLight = null; st.stroke = null;
      draw(ctx);
    });
    syncControls(ctx);
  }
  function setMode(ctx, mode) {
    var st = state(ctx);
    if (!st.stageEl) return;
    st.mode = mode;
    st.duration = mode === 'timeline' ? timelineSpan(st.data) : st.visualEnd || timelineSpan(st.data);
    if (st.time >= st.duration) st.time = 0;
    if (mode === 'preview') st.sel = -1;
    syncTransport(ctx);
    st.stageEl.className = 'ab-fx-stage ' + (mode === 'timeline' ? 'ab-fx-timeline' : 'ab-fx-sim ab-fx-' + st.backdrop);
    st.stageEl.scrollTop = 0;
    st.canvas.setAttribute('aria-label', canvasLabel(st));
    ctx.refreshInspector();
    syncControls(ctx);
    draw(ctx);
  }
  function setBackdrop(ctx, which) {
    var st = state(ctx);
    st.backdrop = which;
    savePref(ctx, 'fx.backdrop', which);
    if (st.stageEl && st.stageEl.classList) {
      st.stageEl.classList.toggle('ab-fx-dark', which === 'dark');
      st.stageEl.classList.toggle('ab-fx-light', which === 'light');
    }
    syncControls(ctx);
    draw(ctx);
  }

  function canvasLabel(st) {
    var d = st.data;
    if (st.type === 'fx' && st.mode !== 'timeline') return 'Effect preview. Drag to orbit, scroll to zoom, Space to play or pause.';
    if (st.type === 'fx') return 'FX timeline with ' + ((d && d.actions) || []).length
      + ' actions. Left and right arrows choose an action, Enter opens its asset, Space plays or pauses.';
    if (st.type === 'flare') return 'Lens flare preview. Drag or use the arrow keys to move the light; Space plays or pauses.';
    return KIND_NAMES[st.type] + ' preview. Space plays or pauses, the left and right arrows step through time, Home restarts.';
  }

  function mountStage(canvas, transport, ctx) {
    var st = state(ctx);
    canvas.innerHTML = '<div class="ab-stage-empty"><p>Reading the effect...</p></div>';
    if (transport) {
      transport.innerHTML = fxButton(ctx, 'play', 'play', 'Play') + fxButton(ctx, 'restart', 'rotate-ccw', 'Replay')
        + fxButton(ctx, 'loop', 'repeat', 'Loop')
        + '<input type="range" class="ab-fx-scrub" data-fx="range" min="0" max="1000" step="1" value="0" disabled aria-label="Preview time" title="Drag to move through the effect">'
        + '<select class="ab-fx-speed" data-fx="speed" title="Playback speed" aria-label="Playback speed">'
        + '<option value="0.25">0.25x</option><option value="0.5">0.5x</option><option value="1" selected>1x</option><option value="2">2x</option></select>'
        + '<span class="ab-fx-time" data-fx="time" aria-live="off">0.00s / 0.00s</span>';
      ['play','restart','loop'].forEach(function (key) { st.ui[key] = transport.querySelector('[data-fx="' + key + '"]'); });
      listen(st, st.ui.loop, 'click', function () { st.loop = !st.loop; savePref(ctx, 'fx.loop', st.loop); syncControls(ctx); });
      listen(st, st.ui.restart, 'click', function () { setTime(ctx, 0); setPlaying(ctx, true); });
      st.ui.speed = transport.querySelector('[data-fx="speed"]');
      listen(st, st.ui.speed, 'change', function () { st.speed = Number(st.ui.speed.value) || 1; });
      st.ui.range = transport.querySelector('[data-fx="range"]');
      st.ui.time = transport.querySelector('[data-fx="time"]');
      listen(st, st.ui.play, 'click', function () { setPlaying(ctx, !st.playing); });
      listen(st, st.ui.range, 'input', function () { setTime(ctx, num(st.ui.range.value) / 1000 * st.duration); });
    }
    st.host = canvas; st.transport = transport;
    ctx.request('inspect', {action: 'parse', args: {}}, function (res) {
      st.loading = false;
      if (!res.ok) {
        st.error = res.error || 'This effect could not be read.';
        canvas.innerHTML = '<div class="ab-stage-empty"><strong>No preview</strong><p>' + ctx.esc(st.error) + '</p></div>';
        ctx.showTransport(false);
        ctx.refreshInspector();
        return;
      }
      st.data = res.data || {};
      build(ctx);
      ctx.refreshHeader();
      ctx.refreshInspector();
    });
    ctx.request('declText', {}, function (res) {
      if (!res.ok) { st.declError = res.error || ''; ctx.refreshInspector(); return; }
      st.declText = res.data && !res.data.binary ? String(res.data.text || '') : '';
      ctx.refreshInspector();
    });
  }

  function emptyReason(st) {
    var d = st.data;
    if (st.type === 'fx' && !(d.actions || []).length) return 'This effect has no timed actions.';
    if (st.type === 'particle' && !(d.stages || []).length) return 'This particle system has no stages.';
    if (st.type === 'flare' && !(d.subflares || []).length) return 'This flare has no subflares.';
    return '';
  }

  function build(ctx) {
    var st = state(ctx), d = st.data, canvas = st.host;
    var why = emptyReason(st);
    if (why) {
      canvas.innerHTML = '<div class="ab-stage-empty"><strong>Nothing to play</strong><p>' + ctx.esc(why) + '</p></div>';
      ctx.showTransport(false);
      syncControls(ctx);
      return;
    }
    st.duration = st.type === 'fx' ? timelineSpan(d)
      : st.type === 'particle' ? systemDuration(d)
      : st.type === 'ribbon' ? clamp(Math.max(4, num(d.duration) * 3), 1, 30)
      : st.type === 'ebolt' ? clamp(num(d.duration) > 0 ? Math.max(num(d.duration), 1) : 2, 0.2, 30)
      : 8;
    if (st.type === 'ribbon' && (num(d.duration) < 0.05 || /laser|beam|fence/.test(ctx.path))) st.path = 'beam';
    if (st.type === 'fx') prepareEffect(ctx);
    if (st.cue) return;
    var cls = st.mode === 'timeline' ? 'ab-fx-stage ab-fx-timeline' : 'ab-fx-stage ab-fx-sim ab-fx-' + st.backdrop;
    var role = st.type === 'fx' ? 'application' : 'img';
    canvas.innerHTML = '<div class="' + cls + '" data-fx="stage"><canvas class="ab-fx-canvas" data-fx="canvas" tabindex="0" role="' + role
      + '" aria-label="' + ctx.esc(canvasLabel(st)) + '"></canvas></div>';
    st.stageEl = canvas.querySelector('[data-fx="stage"]');
    st.canvas = canvas.querySelector('[data-fx="canvas"]');
    st.g = st.canvas && st.canvas.getContext ? st.canvas.getContext('2d') : null;
    if (st.type !== 'fx') { spriteOf(st); loadMaterials(ctx, st); }
    bindCanvas(ctx);
    if (typeof ResizeObserver === 'function' && st.stageEl) {
      st.ro = new ResizeObserver(function () { if (ctx.alive()) draw(ctx); });
      st.ro.observe(st.stageEl);
    }
    ctx.showTransport(true);
    syncControls(ctx);
    syncTransport(ctx);
    draw(ctx);
    setPlaying(ctx, !reducedMotion());
  }

  function hitAction(st, x, y) {
    for (var i = st.hits.length - 1; i >= 0; i--) {
      var h = st.hits[i];
      if (x >= h.x && x <= h.x + h.w && y >= h.y && y <= h.y + h.h) return h.index;
    }
    return -1;
  }
  function actionByIndex(d, index) {
    var list = (d && d.actions) || [];
    for (var i = 0; i < list.length; i++) if (list[i].index === index) return list[i];
    return null;
  }
  /* The asset an action, stage or subflare opens: its first reference that the Assets tab lists. */
  function primaryRef(st, item) {
    var d = st.data || {}, assets = d.assets || [];
    if (!item) return null;
    if (st.type === 'fx') return (item.refs || []).length ? assets[item.refs[0]] || null : null;
    if (item.material) return {type: 'material', path: item.material};
    return null;
  }
  function select(ctx, index) {
    var st = state(ctx);
    st.sel = st.sel === index ? -1 : index;
    if (st.type === 'fx' && st.sel >= 0 && st.mode !== 'timeline') {
      var a = actionByIndex(st.data, index);
      if (!a || (!visualRefs(st.data, a).length && a.type !== 'FX_LIGHT')) setMode(ctx, 'timeline');
      else {
        if ((a.startOn || []).length && a.startOn.indexOf(st.trigger.split('|')[0]) < 0 && a.startOn.indexOf('FX_NONE') < 0) {
          st.trigger = a.startOn[0] + (conditions(a) ? '|' + conditions(a) : ''); st.ui.trigger.value = st.trigger;
          startLayers(ctx);
        }
        setTime(ctx, num(a.start) + Math.min(0.1, num(a.duration, 1) * 0.3), true);
      }
    }
    draw(ctx);
    ctx.refreshInspector();
  }
  function jump(ctx, ref) {
    if (ref && ref.type && ref.path) ctx.jumpToAsset(ref.type, ref.path);
  }
  function itemsOf(st) {
    var d = st.data || {};
    return st.type === 'fx' ? d.actions || [] : st.type === 'particle' ? d.stages || [] : st.type === 'flare' ? d.subflares || [] : [];
  }
  function localPoint(st, e) {
    var r = st.canvas && st.canvas.getBoundingClientRect ? st.canvas.getBoundingClientRect() : {left: 0, top: 0};
    return [num(e.clientX) - num(r.left), num(e.clientY) - num(r.top)];
  }

  function bindCanvas(ctx) {
    var st = state(ctx), cv = st.canvas;
    if (!cv) return;
    function scrubTo(x) { if (st.tl) setTime(ctx, (x - st.tl.x0) / st.tl.pps); }
    listen(st, cv, 'mousedown', function (e) {
      var p = localPoint(st, e);
      if (st.mode === 'timeline') {
        if (p[1] < RULER) { st.dragging = 'scrub'; scrubTo(p[0]); return; }
        var i = hitAction(st, p[0], p[1]);
        if (i >= 0) select(ctx, i);
      } else if (st.type === 'flare') {
        st.dragging = 'light';
        st.flareLight = [clamp(p[0] / st.w, 0, 1), clamp(p[1] / st.h, 0, 1)];
        draw(ctx);
      } else {
        st.dragging = e.shiftKey ? 'pan' : st.path === 'draw' ? 'stroke' : 'orbit';
        st.dragFrom = p;
        if (st.dragging === 'stroke') {
          st.yaw = st.pitch = 0; st.zoom = 1; st.pan = null;
          st.stroke = [[p[0] / st.w, p[1] / st.h]];
          setTime(ctx, 2);
        }
        if (e.preventDefault) e.preventDefault();
      }
    });
    var win = typeof window !== 'undefined' ? window : null;
    listen(st, win, 'mousemove', function (e) {
      if (!st.dragging || !ctx.alive()) return;
      var p = localPoint(st, e);
      if (st.dragging === 'scrub') scrubTo(p[0]);
      else if (st.dragging === 'light') { st.flareLight = [clamp(p[0] / st.w, 0, 1), clamp(p[1] / st.h, 0, 1)]; draw(ctx); }
      else {
        var dx = p[0] - st.dragFrom[0], dy = p[1] - st.dragFrom[1];
        if (st.dragging === 'stroke') {
          if (st.stroke.length < 512) st.stroke.push([p[0] / st.w, p[1] / st.h]);
        } else if (st.dragging === 'pan') {
          st.pan = [(st.pan || [0, 0])[0] + dx, (st.pan || [0, 0])[1] + dy];
        } else {
          st.yaw += dx * 0.01; st.pitch = clamp(st.pitch + dy * 0.01, -1.54, 1.54);
        }
        st.dragFrom = p;
        draw(ctx);
      }
    });
    listen(st, win, 'mouseup', function () {
      if (st.dragging === 'stroke') { setTime(ctx, 0); setPlaying(ctx, true); }
      st.dragging = null;
    });
    listen(st, cv, 'wheel', function (e) {
      if (st.mode === 'timeline') return;
      e.preventDefault();
      st.zoom = clamp(st.zoom * Math.exp(-e.deltaY * 0.001), 0.2, 12);
      draw(ctx);
    }, {passive: false});
    listen(st, cv, 'dblclick', function (e) {
      if (st.mode !== 'timeline') return;
      var p = localPoint(st, e), i = hitAction(st, p[0], p[1]);
      if (i >= 0) jump(ctx, primaryRef(st, actionByIndex(st.data, i)));
    });
    listen(st, cv, 'keydown', function (e) { onKey(ctx, e); });
  }
  function onKey(ctx, e) {
    var st = state(ctx), key = e.key, handled = true;
    if (key === ' ' || key === 'Spacebar') setPlaying(ctx, !st.playing);
    else if (key === 'Home') setTime(ctx, 0, true);
    else if (key === 'End') setTime(ctx, st.duration);
    else if (st.type === 'fx' && (key === 'ArrowRight' || key === 'ArrowDown' || key === 'ArrowLeft' || key === 'ArrowUp')) {
      var list = timelineLayout(st.data).lanes.reduce(function (acc, l) { return acc.concat(l.rows.map(function (r) { return r.action.index; })); }, []);
      if (list.length) {
        var at = list.indexOf(st.sel), fwd = key === 'ArrowRight' || key === 'ArrowDown';
        var next = list[at < 0 ? (fwd ? 0 : list.length - 1) : clamp(at + (fwd ? 1 : -1), 0, list.length - 1)];
        if (next !== st.sel) select(ctx, next);
      }
    } else if (st.type === 'fx' && key === 'Enter') jump(ctx, primaryRef(st, actionByIndex(st.data, st.sel)));
    else if (st.type === 'flare' && /^Arrow/.test(key)) {
      var l = st.flareLight || [flareLight(st)[0] / st.w, flareLight(st)[1] / st.h];
      var dx = key === 'ArrowLeft' ? -0.03 : key === 'ArrowRight' ? 0.03 : 0, dy = key === 'ArrowUp' ? -0.03 : key === 'ArrowDown' ? 0.03 : 0;
      st.flareLight = [clamp(l[0] + dx, 0, 1), clamp(l[1] + dy, 0, 1)];
      draw(ctx);
    } else if (key === 'ArrowRight' || key === 'ArrowLeft') setTime(ctx, st.time + (key === 'ArrowRight' ? 1 : -1) * Math.max(0.01, st.duration / 100));
    else handled = false;
    if (handled && e.preventDefault) e.preventDefault();
  }

  function unmount(ctx) {
    var st = ctx.fx;
    if (!st) return;
    if (st.warp) st.warp.dispose();
    if (st.cue) st.cue.stage.unmount(st.cue.ctx);
    if (st.raf && typeof cancelAnimationFrame === 'function') cancelAnimationFrame(st.raf);
    st.raf = 0; st.playing = false;
    if (st.ro && st.ro.disconnect) st.ro.disconnect();
    st.listeners.forEach(function (off) { off(); });
    st.listeners = [];
    st.tints = {}; st.layers = []; st.queue = []; st.sprites.clear();
    st.g = null; st.canvas = null; st.stageEl = null; st.ui = {};
  }

  /* ---- the drawer ---- */

  function swatch(ctx, rgba, title) {
    var c = (rgba || [1, 1, 1, 1]).map(function (v) { return clamp(num(v, 1), 0, 1); });
    var css = 'rgba(' + Math.round(c[0] * 255) + ',' + Math.round(c[1] * 255) + ',' + Math.round(c[2] * 255) + ',' + (Math.round(c[3] * 100) / 100) + ')';
    return '<span class="ab-fx-swatch" style="--fx-swatch:' + css + '" title="' + ctx.esc(title || '') + '"></span>';
  }
  function metric(ctx, label, html) {
    return '<dt>' + ctx.esc(label) + '</dt><dd>' + html + '</dd>';
  }
  function parmText(p, unit) {
    if (!p) return '';
    var a = num(p.val0), b = num(p.val1), u = unit || '';
    var core = a === b ? fmtNum(a) + u : fmtNum(a) + u + ' to ' + fmtNum(b) + u;
    var how = {eval: ' over the life', integrate: ' over the life', curve: ' along a curve', minmax: ' (random)', generic: a === b ? '' : ' (random)'}[p.calc] || '';
    return core + how + (num(p.variance) ? ', +/-' + Math.round(num(p.variance) * 100) + '%' : '');
  }
  function blendName(b) { return b === 'add' ? 'Additive' : b === 'distort' ? 'Distortion' : 'Alpha'; }
  function jumpButton(ctx, ref, text) {
    if (!ref || !ref.type || !ref.path) return '';
    return '<button type="button" class="ab-related-link ab-fx-jump" data-fx-jump="' + ctx.esc(ref.type) + '" data-fx-path="' + ctx.esc(ref.path)
      + '" title="Show ' + ctx.esc(ref.path) + ' in the Assets tab">' + ctx.iconSvg('link') + '<span>' + ctx.esc(text || ref.path) + '</span></button>';
  }

  function summaryCard(ctx, st) {
    var d = st.data, h = '<section class="ab-card ab-fx-summary"><h3>' + ctx.esc(KIND_NAMES[st.type]) + '</h3><dl class="ab-fx-metrics">';
    if (st.type === 'fx') {
      h += metric(ctx, 'Duration', ctx.esc(fmtTime(st.mode === 'timeline' ? num(d.duration) : st.duration)) + (st.mode === 'timeline' && num(d.span) > num(d.duration) ? ' <span class="ab-description">(' + ctx.esc(fmtTime(num(d.span))) + ' with its endless actions)</span>' : ''));
      h += metric(ctx, 'Looping', d.looping ? 'Yes' : 'No');
      var lanes = timelineLayout(d).lanes;
      if (st.mode === 'timeline') h += metric(ctx, 'Tracks', lanes.map(function (l) { return '<span class="ab-fx-lane tl-lane-' + l.lane + '">' + ctx.esc(l.label) + ' ' + l.rows.length + '</span>'; }).join(' '));
    } else if (st.type === 'particle') {
      var stages = d.stages || [], total = 0, endless = false, blends = {};
      stages.forEach(function (s) { total += num(s.count); if (!num(s.cycles)) endless = true; blends[s.blend || 'alpha'] = 1; });
      h += metric(ctx, 'Duration', ctx.esc(fmtTime(st.duration)) + (num(d.maxSystemDuration) > 0 ? '' : ' <span class="ab-description">(estimated)</span>'));
      h += metric(ctx, 'Looping', endless ? 'Yes' : 'No');
      h += metric(ctx, 'Stages', stages.length + ', ' + total + ' particles');
      h += metric(ctx, 'Blend', Object.keys(blends).map(blendName).join(', '));
      h += metric(ctx, 'Colors', stages.slice(0, 12).map(function (s) {
        return swatch(ctx, (s.color || []).map(function (p) { return num(p && p.val0, 1); }), s.name || ('Stage ' + (s.index + 1)));
      }).join(''));
    } else if (st.type === 'ribbon') {
      h += metric(ctx, 'Lifetime', ctx.esc(fmtTime(num(d.duration))));
      h += metric(ctx, 'Width', fmtNum(d.startWidth) + (d.startWidth === d.endWidth ? '' : ' to ' + fmtNum(d.endWidth)) + ' units');
      if (num(d.maxLength)) h += metric(ctx, 'Length', 'At most ' + fmtNum(d.maxLength) + ' units');
      h += metric(ctx, 'Color', swatch(ctx, d.color, 'Color'));
      if (num(d.fadeIn)) h += metric(ctx, 'Fade in', Math.round(d.fadeIn * 100) + '%');
      if (num(d.fadeOut)) h += metric(ctx, 'Fade out', Math.round(d.fadeOut * 100) + '%');
      h += metric(ctx, 'Blend', blendName(d.blend));
      var tb = d.turbulence || {};
      if (num(tb.magnitude)) h += metric(ctx, 'Turbulence', fmtNum(tb.magnitude) + ' at ' + fmtNum(tb.frequency) + (tb.electric ? ', as electricity' : ''));
      if (num((d.helix || {}).radius)) h += metric(ctx, 'Helix', 'Radius ' + fmtNum(d.helix.radius));
    } else if (st.type === 'flare') {
      h += metric(ctx, 'Subflares', String((d.subflares || []).length));
      h += metric(ctx, 'Brightness', fmtNum(d.brightness));
      h += metric(ctx, 'Colors', (d.subflares || []).slice(0, 16).map(function (s) { return swatch(ctx, s.color, 'Subflare ' + (s.index + 1)); }).join(''));
    } else if (st.type === 'ebolt') {
      h += metric(ctx, 'Lifetime', num(d.duration) > 0 ? ctx.esc(fmtTime(num(d.duration))) : 'Until its owner stops it');
      h += metric(ctx, 'Width', fmtNum(d.startWidth) + (d.startWidth === d.endWidth ? '' : ' to ' + fmtNum(d.endWidth)) + ' units');
      h += metric(ctx, 'Arc', 'Up to ' + fmtNum(d.maxDeviation) + ' units off line, ' + fmtNum(d.subdivisions) + ' subdivisions');
      if (num(d.branchProbability)) h += metric(ctx, 'Branches', Math.round(num(d.branchProbability) * 100) + '% chance, ' + fmtNum((d.branchLength || [])[0]) + ' to ' + fmtNum((d.branchLength || [])[1]) + ' units');
      h += metric(ctx, 'Color', swatch(ctx, d.color, 'Color') + ' brightness ' + fmtNum(d.brightness));
      h += metric(ctx, 'Blend', blendName(d.blend));
    }
    (d.inherit || []).forEach(function (parent, i) {
      h += metric(ctx, i ? 'Ancestor' : 'Inherits', jumpButton(ctx, {type: st.type, path: parent}, parent));
    });
    return h + '</dl></section>';
  }

  function itemLine(ctx, st, it) {
    var d = st.data, sub = '', name = '', lane = 0;
    if (st.type === 'fx') {
      lane = clamp(num(it.lane, 5), 0, 5);
      name = actionLabel(it);
      sub = (it.label || it.type) + ', ' + fmtTime(num(it.start)) + (it.infinite ? ', endless' : ' for ' + fmtTime(num(it.duration)));
    } else if (st.type === 'particle') {
      name = it.name || 'Stage ' + (it.index + 1);
      sub = num(it.count) + ' x ' + parmText(it.life, 's').replace(' (random)', '') + (it.gpu ? ', GPU' : '') + ', ' + blendName(it.blend);
    } else {
      name = 'Subflare ' + (it.index + 1);
      sub = 'At ' + fmtNum(it.position) + ', ' + fmtNum(it.width) + ' x ' + fmtNum(it.height);
    }
    var ref = primaryRef(st, it), sel = st.sel === it.index;
    var dot = st.type === 'fx' ? '<span class="ab-fx-dot tl-lane-' + lane + '" aria-hidden="true"></span>'
      : swatch(ctx, st.type === 'particle' ? (it.color || []).map(function (p) { return num(p && p.val0, 1); }) : it.color, 'Color');
    return '<li class="ab-fx-row' + (sel ? ' ab-fx-selected' : '') + '"><button type="button" class="ab-fx-item" data-fx-item="' + it.index + '" aria-pressed="'
      + (sel ? 'true' : 'false') + '" title="' + (sel ? 'Show every layer again' : 'Highlight this on the stage') + '">' + dot
      + '<span class="ab-fx-item-text"><span class="ab-fx-item-name">' + ctx.esc(name) + '</span><span class="ab-fx-item-sub">' + ctx.esc(sub) + '</span></span></button>'
      + (ref ? '<button type="button" class="icon-button ab-fx-open" data-fx-jump="' + ctx.esc(ref.type) + '" data-fx-path="' + ctx.esc(ref.path)
        + '" title="Show ' + ctx.esc(ref.path) + '" aria-label="Show ' + ctx.esc(ref.path) + '">' + ctx.iconSvg('link') + '</button>' : '') + '</li>';
  }

  function detailsOf(ctx, st, it) {
    var d = st.data, h = '<div class="ab-sect"><dl class="ab-fx-metrics">';
    if (st.type === 'fx') {
      h += metric(ctx, 'Type', ctx.esc(it.label || it.type));
      if (it.group) h += metric(ctx, 'Group', ctx.esc(it.group));
      h += metric(ctx, 'Starts', ctx.esc(num(it.startMax) > num(it.start) ? fmtTime(num(it.start)) + ' to ' + fmtTime(num(it.startMax)) + ' (random)' : fmtTime(num(it.start))));
      h += metric(ctx, 'Runs', it.infinite ? 'Until the effect is stopped' : ctx.esc(fmtTime(num(it.duration))) + (it.looping ? ', looping' : ''));
      if (num(it.fadeIn) || num(it.fadeOut)) h += metric(ctx, 'Fades', 'In ' + ctx.esc(fmtTime(num(it.fadeIn))) + ', out ' + ctx.esc(fmtTime(num(it.fadeOut))));
      if (it.hasColor) h += metric(ctx, 'Color', swatch(ctx, it.color, 'Color') + ' ' + (it.color || []).map(fmtNum).join(', '));
      if (num(it.size) !== 1) h += metric(ctx, 'Size', fmtNum(it.size));
      if ((it.startOn || []).length) h += metric(ctx, 'Starts on', ctx.esc(it.startOn.join(', ')));
      if ((it.stopOn || []).length) h += metric(ctx, 'Stops on', ctx.esc(it.stopOn.join(', ')));
      if ((it.tags || []).length) h += metric(ctx, 'Joints', ctx.esc(it.tags.join(', ')));
      if (it.origin) h += metric(ctx, 'Follows', ctx.esc(it.origin));
      h += '</dl>';
      var refs = (it.refs || []).map(function (r) { return (d.assets || [])[r]; }).filter(Boolean);
      if (refs.length) h += '<div class="ab-fx-links">' + refs.map(function (a) { return jumpButton(ctx, a, a.key + ': ' + a.path); }).join('') + '</div>';
      if ((it.params || []).length) h += '<table class="ab-fx-params"><caption>Parameters</caption><tbody>' + it.params.map(function (p) {
        return '<tr><th scope="row">' + ctx.esc(p[0]) + '</th><td>' + ctx.esc(p[1]) + '</td></tr>';
      }).join('') + '</tbody></table>';
      return h + '</div>';
    }
    if (st.type === 'particle') {
      h += metric(ctx, 'Particles', num(it.count) + (num(it.cycles) ? ', ' + num(it.cycles) + ' cycle' + (num(it.cycles) === 1 ? '' : 's') : ', endless'));
      h += metric(ctx, 'Life', ctx.esc(parmText(it.life, 's')));
      if (num(it.timeOffset)) h += metric(ctx, 'Starts at', ctx.esc(fmtTime(num(it.timeOffset))));
      h += metric(ctx, 'Births', num(it.bunching) <= 0 ? 'All at once' : 'Spread over ' + Math.round(clamp(num(it.bunching), 0, 1) * 100) + '% of the life');
      h += metric(ctx, 'Size', ctx.esc(parmText(it.size, ' units')));
      h += metric(ctx, 'Color', swatch(ctx, (it.color || []).map(function (p) { return num(p && p.val0, 1); }), 'Start')
        + swatch(ctx, (it.color || []).map(function (p) { return num(p && p.val1, 1); }), 'End')
        + ' fades ' + Math.round(num(it.fadeIn) * 100) + '% in, ' + Math.round(num(it.fadeOut) * 100) + '% out to ' + swatch(ctx, it.fadeColor, 'Fade colour'));
      var sp = (it.speed || []).map(function (p) { return parmText(p, ''); });
      if (sp.some(function (t) { return t !== '0'; })) h += metric(ctx, 'Speed', ctx.esc(sp.join('; ')) + ' units/s');
      if (num(it.gravity && it.gravity.val0) || num(it.gravity && it.gravity.val1)) h += metric(ctx, 'Gravity', ctx.esc(parmText(it.gravity, '')));
      h += metric(ctx, 'Shape', ctx.esc(String((it.distribution || {}).type || '').replace('PDIST_', '').toLowerCase().replace(/_/g, ' ')) + ', ' + ctx.esc(String((it.direction || {}).type || '').replace('PDIR_', '').toLowerCase()));
      h += metric(ctx, 'Facing', ctx.esc(String((it.orientation || {}).type || '').replace('POR_', '').toLowerCase().replace(/_/g, ' ')));
      h += metric(ctx, 'Blend', ctx.esc(blendName(it.blend) + (it.program ? ' (' + it.program + ')' : '')));
      h += '</dl>';
      var links = jumpButton(ctx, it.material ? {type: 'material', path: it.material} : null, 'Material: ' + it.material)
        + jumpButton(ctx, it.mesh ? {type: 'model', path: it.mesh} : null, 'Mesh: ' + it.mesh);
      return h + (links ? '<div class="ab-fx-links">' + links + '</div>' : '') + '</div>';
    }
    h += metric(ctx, 'Position', fmtNum(it.position) + ' along the axis');
    h += metric(ctx, 'Size', fmtNum(it.width) + ' x ' + fmtNum(it.height) + ' of the screen');
    h += metric(ctx, 'Color', swatch(ctx, it.color, 'Color') + ' ' + (it.color || []).map(fmtNum).join(', '));
    h += metric(ctx, 'Blend', blendName(it.blend));
    h += '</dl>';
    return h + (it.material ? '<div class="ab-fx-links">' + jumpButton(ctx, {type: 'material', path: it.material}, 'Material: ' + it.material) + '</div>' : '') + '</div>';
  }

  function listCard(ctx, st) {
    var items = itemsOf(st);
    if (!items.length) return '';
    var title = st.type === 'fx' ? 'Actions' : st.type === 'particle' ? 'Stages' : 'Subflares';
    if (st.type === 'fx' && st.mode === 'preview') {
      title = 'Layers';
      items = items.filter(function (a) { return st.layers.some(function (part) { return part.action === a; }); });
    }
    var ordered = st.type === 'fx' && st.mode === 'timeline' ? timelineLayout(st.data).lanes.reduce(function (acc, l) {
      return acc.concat(l.rows.map(function (r) { return r.action; }));
    }, []) : items;
    var h = '<section class="ab-card"><h3>' + title + ' <span class="ab-description">' + items.length + '</span></h3>'
      + '<ul class="ab-fx-list">' + ordered.map(function (it) { return itemLine(ctx, st, it); }).join('') + '</ul>';
    var sel = null;
    for (var i = 0; i < items.length; i++) if (items[i].index === st.sel) sel = items[i];
    if (sel) h += detailsOf(ctx, st, sel);
    return h + '</section>';
  }

  function materialsCard(ctx, st) {
    var mats = st.data.materials || [];
    if (!mats.length) return '';
    return '<section class="ab-card"><h3>Materials</h3>' + mats.map(function (m) {
      return m.found ? jumpButton(ctx, {type:'material', path:m.name}, m.name)
        : '<span class="ab-fx-missing" title="Material unavailable">' + ctx.esc(m.name) + '</span>';
    }).join('') + '</section>';
  }

  function declCard(ctx, st) {
    var body;
    if (st.declText === null && !st.declError) body = '<p class="ab-description">Reading the declaration...</p>';
    else if (st.declError) body = '<p class="ab-description">' + ctx.esc(st.declError) + '</p>';
    else if (!st.declText) body = '<p class="ab-description">This record is not text.</p>';
    else body = '<div class="ab-decl ab-fx-decl-text"><pre class="ab-decl-text" tabindex="0">'
      + (st.declText.length <= DECL_HIGHLIGHT_MAX ? ctx.highlight(st.declText) : ctx.esc(st.declText)) + '</pre></div>';
    return '<section class="ab-card"><details class="ab-fx-decl" data-fx-decl="1"' + (st.declOpen ? ' open' : '') + '><summary>Declaration</summary>'
      + body
      + (st.declText ? '<button type="button" class="btn" data-fx-copy="1" title="Copy the declaration text">Copy text</button>' : '') + '</details></section>';
  }

  function renderInspector(el, ctx) {
    var st = state(ctx);
    el._fxCtx = ctx;
    if (!el._fxBound) {
      el._fxBound = true;
      el.addEventListener('click', onInspectorClick);
      el.addEventListener('toggle', onInspectorToggle, true);
    }
    if (st.loading) { el.innerHTML = ''; return; }
    if (st.error) { el.innerHTML = declCard(ctx, st); return; }
    if (st.cue) {
      el.innerHTML = '';
      st.cue.stage.renderInspector(el, st.cue.ctx);
      el.insertAdjacentHTML('beforeend', declCard(ctx, st));
      return;
    }
    el.innerHTML = summaryCard(ctx, st) + listCard(ctx, st)
      + materialsCard(ctx, st) + declCard(ctx, st);
  }
  function onInspectorClick(e) {
    var ctx = this._fxCtx;
    if (!ctx || !ctx.alive() || !ctx.fx) return;
    var t = e.target, st = ctx.fx;
    var j = t && t.closest ? t.closest('[data-fx-jump]') : null;
    if (j) { jump(ctx, {type: j.getAttribute('data-fx-jump'), path: j.getAttribute('data-fx-path')}); return; }
    var it = t && t.closest ? t.closest('[data-fx-item]') : null;
    if (it) { select(ctx, num(it.getAttribute('data-fx-item'), -1)); return; }
    var c = t && t.closest ? t.closest('[data-fx-copy]') : null;
    if (c && st.declText) ctx.copy(st.declText);
  }
  function onInspectorToggle(e) {
    var ctx = this._fxCtx, t = e.target;
    if (!ctx || !ctx.alive() || !ctx.fx || !t || !t.getAttribute || !t.getAttribute('data-fx-decl')) return;
    ctx.fx.declOpen = !!t.open;
    savePref(ctx, 'fx.declOpen', ctx.fx.declOpen);
  }

  function related(ctx) {
    var st = ctx.fx, d = st && st.data;
    if (!d) return [];
    var out = [];
    (d.assets || []).forEach(function (a) {
      if (a.type === 'material' || a.type === ctx.type && (d.inherit || []).indexOf(a.path) >= 0) return;
      out.push({type: a.type, path: a.path, label: a.path + (a.count > 1 ? ' (' + a.count + ' uses)' : '')});
    });
    return out;
  }

  var spec = {
    types: TYPES,
    priority: 10,
    transport: true,
    title: function (ctx) { return TITLES[ctx.type] || 'Effect'; },
    badge: function (ctx) {
      var st = ctx.fx, d = st && st.data;
      if (!d) return '';
      if (st.type === 'fx') return (d.actions || []).length + ' actions, ' + fmtTime(timelineSpan(d));
      if (st.type === 'particle') return (d.stages || []).length + ' stages, ' + fmtTime(st.duration);
      if (st.type === 'flare') return (d.subflares || []).length + ' subflares';
      return blendName(d.blend);
    },
    renderToolbar: renderToolbar,
    mountStage: mountStage,
    unmount: unmount,
    onBackendMessage: function (msg, ctx) {
      var st = ctx.fx;
      if (st.cue) return st.cue.stage.onBackendMessage(msg, st.cue.ctx);
      if (msg.kind === 'abTabHidden') st.hidden = true;
      if (msg.kind === 'abTabShown') { st.hidden = false; st.last = 0; if (st.playing) schedule(ctx); }
    },
    onResize: function (ctx) { var cue = ctx.fx.cue; if (cue) cue.stage.onResize(cue.ctx); else draw(ctx); },
    renderInspector: renderInspector,
    related: related,
    /* Pure helpers, for tests. */
    lib: {effectView: effectView, triggerOptions: triggerOptions, parmAt: parmAt, distanceAt: distanceAt, tableAt: tableAt, stageTiming: stageTiming, systemDuration: systemDuration,
      particleAt: particleAt, triMatrix: triMatrix, ribbonNodes: ribbonNodes, boltPoints: boltPoints, flarePoints: flarePoints, timelineLayout: timelineLayout,
      timelineSpan: timelineSpan, rulerStep: rulerStep, fmtTime: fmtTime, rng: rng, onKey: onKey, select: select}
  };
  assetsWorkbench.registerStage('fx', spec);
})();
