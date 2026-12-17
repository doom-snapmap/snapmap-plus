/* Asset Workbench stage: Environment & Lighting Studio (Wave 2 Track 5).
   Owns the Workbench view for env (Environment FX presets) and light (lights/, lights_blended/ and
   atlas-only light images). Everything here is a WebView sandbox: nothing is sent to the editor.
   - env: a mood scene (corridor, arena or swatch card) drawn through the preset's fog, colour grading,
     bloom, vignette, chromatic aberration and film grain, with a draggable split against the SnapMap
     editor's default environment (snapmap/base). Values come from the backend's env_info action,
     resolved through the preset's inherit chain.
   - light: the light's decoded projection image (light_cookie) cast on a wall or floor with a sandbox
     colour, intensity and beam size, animated by the light's own colour expression (light_info's
     flicker) or by any table decl (table_samples), with a live waveform of the multiplier.
   The backend half is src/backend/asset_stage_env.c (stage id "env"). Contract: STAGE_CONTRACT.md of
   the assets-tab-redesign campaign. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;

  var RENDER_MAX_W = 480;          // env scenes render at most this wide, then scale to the stage
  var COOKIE_MAX = 256;            // light images are decoded at most this large
  var GRAIN_FPS = 15;
  var RESIZE_SETTLE_MS = 150;
  var BASELINE = 'snapmap/base';
  var DECL_HIGHLIGHT_MAX = 200000; // longer declarations show as plain text
  var host = typeof window !== 'undefined' ? window : null;
  var esc = assetsWorkbench.esc;

  /* ---- small helpers ---- */

  function isNum(v) { return typeof v === 'number' && isFinite(v); }
  function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v; }
  function clamp01(v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
  function fmt(v) {
    if (!isNum(v)) return String(v);
    if (v === 0) return '0';
    var a = Math.abs(v);
    if (a >= 1000) return String(Math.round(v));
    return String(parseFloat(v.toPrecision(4)));
  }
  function fmtValue(v) {
    if (Array.isArray(v)) return v.map(fmt).join(', ');
    return isNum(v) ? fmt(v) : String(v);
  }
  function sameValue(a, b) {
    if (Array.isArray(a) && Array.isArray(b)) {
      if (a.length !== b.length) return false;
      for (var i = 0; i < a.length; i++) if (Math.abs(a[i] - b[i]) > 1e-6) return false;
      return true;
    }
    if (isNum(a) && isNum(b)) return Math.abs(a - b) <= 1e-6;
    return a === b;
  }
  function raf(fn) {
    if (host && host.requestAnimationFrame) return host.requestAnimationFrame(fn);
    return setTimeout(function () { fn(Date.now()); }, 1000 / GRAIN_FPS);
  }
  function cancelRaf(id) {
    if (!id) return;
    if (host && host.cancelAnimationFrame) host.cancelAnimationFrame(id);
    else clearTimeout(id);
  }
  function nowMs() { return host && host.performance && host.performance.now ? host.performance.now() : Date.now(); }
  function makeCanvas(w, h) {
    if (typeof document === 'undefined' || !document.createElement) return null;
    var c = document.createElement('canvas');
    if (!c || !c.getContext) return null;
    c.width = Math.max(1, w | 0);
    c.height = Math.max(1, h | 0);
    return c;
  }
  function ctx2d(canvas) {
    try { return canvas && canvas.getContext ? canvas.getContext('2d') : null; } catch (e) { return null; }
  }
  /* A theme token's value, for text and strokes drawn on a canvas. */
  function token(name) {
    try {
      if (!host || !host.getComputedStyle || typeof document === 'undefined') return '';
      return String(host.getComputedStyle(document.documentElement).getPropertyValue(name) || '').trim();
    } catch (e) { return ''; }
  }
  function rgbCss(c, scale) {
    var k = scale === undefined ? 1 : scale;
    return 'rgb(' + Math.round(clamp01(c[0] * k) * 255) + ',' + Math.round(clamp01(c[1] * k) * 255) + ','
      + Math.round(clamp01(c[2] * k) * 255) + ')';
  }
  function hexToRgb(hex) {
    var m = /^#?([0-9a-f]{6})$/i.exec(String(hex || ''));
    if (!m) return [1, 1, 1];
    var n = parseInt(m[1], 16);
    return [(n >> 16 & 255) / 255, (n >> 8 & 255) / 255, (n & 255) / 255];
  }
  function decodeBase64(s) {
    var A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
    var str = String(s || '').replace(/[^A-Za-z0-9+/]/g, '');
    var out = new Uint8Array(Math.floor(str.length * 3 / 4));
    var o = 0;
    for (var i = 0; i + 1 < str.length; i += 4) {
      var a = A.indexOf(str[i]), b = A.indexOf(str[i + 1]);
      var c = i + 2 < str.length ? A.indexOf(str[i + 2]) : -1, d = i + 3 < str.length ? A.indexOf(str[i + 3]) : -1;
      var v = (a << 18) | (b << 12) | ((c < 0 ? 0 : c) << 6) | (d < 0 ? 0 : d);
      if (o < out.length) out[o++] = v >> 16 & 255;
      if (c >= 0 && o < out.length) out[o++] = v >> 8 & 255;
      if (d >= 0 && o < out.length) out[o++] = v & 255;
    }
    return out.subarray(0, o);
  }

  /* ---- env: the model the scene and the cards read ---- */

  function pNum(p, key, def) {
    var v = p ? p[key] : undefined;
    if (Array.isArray(v)) v = v[0];
    return isNum(v) ? v : def;
  }
  function pVec(p, key, def) {
    var v = p ? p[key] : undefined;
    if (isNum(v)) return [v, v, v];
    if (Array.isArray(v) && v.length >= 3 && isNum(v[0]) && isNum(v[1]) && isNum(v[2])) return [v[0], v[1], v[2]];
    return def.slice();
  }
  function band(p, name) {
    var k = 'colorCorrection' + name;
    var b = {saturation: pNum(p, k + 'Saturation', 1), gamma: pNum(p, k + 'Gamma', 1), gain: pNum(p, k + 'Gain', 1),
      offset: pNum(p, k + 'Offset', 0), color: pVec(p, k + 'Color', [1, 1, 1])};
    b.neutral = b.saturation === 1 && b.gamma === 1 && b.gain === 1 && b.offset === 0 && b.color[0] === 1 && b.color[1] === 1
      && b.color[2] === 1;
    return b;
  }
  /* The values the sandbox draws with. Missing keys take DOOM's env/default values. */
  function envModel(p) {
    p = p || {};
    var weights = [], scales = [];
    for (var i = 0; i < 6; i++) weights.push(pNum(p, 'bloomWeight' + i, 1));
    for (var j = 1; j < 6; j++) scales.push(pNum(p, 'bloomScale' + j, 0));
    return {
      fog: {color: pVec(p, 'fogColor', [0, 0, 0]), start: pNum(p, 'fogStart', 0), end: pNum(p, 'fogEnd', 32000),
        scale: pNum(p, 'fogScale', 0), density: pNum(p, 'fogDensity', 0), maxOpacity: pNum(p, 'fogMaxOpacity', 0)},
      light: {sun: pVec(p, 'sunLightColor', [1, 1, 1]), ambient: pVec(p, 'cloudAmbLight', [0.5, 0.5, 0.5]),
        /* DOOM's world is Z up; the scene is Y up and looks down +Z, so world Y is depth. */
        sunDir: [pNum(p, 'sunLightVectorX', 0.7), pNum(p, 'sunLightVectorZ', -0.7), pNum(p, 'sunLightVectorY', 0.7)]},
      hdr: {saturation: pNum(p, 'HDRSaturation', 1), filter: pVec(p, 'HDRColorFilter', [1, 1, 1]),
        white: pNum(p, 'filmicCurveWhitePoint', 1)},
      exposure: {min: pNum(p, 'autoExposureMin', 1), max: pNum(p, 'autoExposureMax', 16)},
      ranges: [pNum(p, 'colorCorrectionShadowMidtoneStart', 0.3), pNum(p, 'colorCorrectionShadowMidtoneEnd', 0.4),
        pNum(p, 'colorCorrectionMidtoneHighlightStart', 0.6), pNum(p, 'colorCorrectionMidtoneHighlightEnd', 0.7)],
      master: band(p, 'Master'), shadows: band(p, 'Shadows'), midtones: band(p, 'Midtones'), highlights: band(p, 'Highlights'),
      bloom: {weights: weights, scales: scales},
      lens: {vignette: pNum(p, 'vignetteScale', 0), vignetteCurve: pNum(p, 'vignetteCurve', 1),
        vignetteColor: pVec(p, 'vignetteColor', [0, 0, 0]), grain: pNum(p, 'filmGrain', 0),
        aberration: pNum(p, 'chromaticAberrationScale', 0)},
      maxView: pNum(p, 'maxViewDistance', 8192)
    };
  }

  /* Distance fog. The renderer packs fogStart, fogEnd and fogScale into fogParms; the shader's exact curve was not
     read, so the sandbox saturates exponentially at fogScale per unit from fogStart, up to fogEnd. The density fog
     shows only with a nonzero fogMaxOpacity, which caps it. */
  function fogAmount(d, fog) {
    var f = 0;
    if (fog.scale > 0 && d > fog.start) {
      var far = fog.end > fog.start ? Math.min(d, fog.end) : d;
      f = 1 - Math.exp(-fog.scale * (far - fog.start));
    }
    if (fog.maxOpacity > 0 && fog.density > 0) {
      var g = fog.maxOpacity * (1 - Math.exp(-fog.density * d / 256));
      f = 1 - (1 - f) * (1 - g);
    }
    return clamp01(f);
  }

  function luma(c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }
  function smooth(a, b, x) {
    if (b <= a) return x >= b ? 1 : 0;
    var t = clamp01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
  }
  /* Grades c in place by one band at weight w. */
  function applyBand(c, b, w) {
    if (w <= 0 || b.neutral) return;
    var l = luma(c), inv = b.gamma > 0 ? 1 / b.gamma : 1;
    var r = c[0], g = c[1], bl = c[2];
    for (var k = 0; k < 3; k++) {
      var src = k === 0 ? r : k === 1 ? g : bl;
      var v = Math.max((l + (src - l) * b.saturation) * b.color[k] * b.gain, 0);
      if (inv !== 1) v = Math.pow(v, inv);
      c[k] = src + (v + b.offset - src) * w;
    }
  }
  /* Linear scene colour -> displayed colour (0..1): HDR filter and saturation, a filmic shoulder at the white point,
     the master grade, then the shadow / midtone / highlight grades weighted by their luminance ranges. */
  function grade(c, m, into) {
    var h = m.hdr, out = into || [0, 0, 0];
    out[0] = c[0] * h.filter[0]; out[1] = c[1] * h.filter[1]; out[2] = c[2] * h.filter[2];
    var l = luma(out), w2 = Math.max(h.white, 0.05) * Math.max(h.white, 0.05);
    for (var k = 0; k < 3; k++) {
      var v = Math.max(l + (out[k] - l) * h.saturation, 0);
      out[k] = v * (1 + v / w2) / (1 + v);
    }
    applyBand(out, m.master, 1);
    if (!m.shadows.neutral || !m.midtones.neutral || !m.highlights.neutral) {
      l = luma(out);
      var ws = 1 - smooth(m.ranges[0], m.ranges[1], l), wh = smooth(m.ranges[2], m.ranges[3], l);
      var wm = Math.max(0, 1 - ws - wh);
      applyBand(out, m.shadows, ws);
      applyBand(out, m.midtones, wm);
      applyBand(out, m.highlights, wh);
    }
    out[0] = clamp01(out[0]); out[1] = clamp01(out[1]); out[2] = clamp01(out[2]);
    return out;
  }
  /* Display encoding (gamma 2.2) through a table. */
  var ENCODE = (function () {
    var t = new Uint8Array(4097);
    for (var i = 0; i <= 4096; i++) t[i] = Math.round(Math.pow(i / 4096, 1 / 2.2) * 255);
    return t;
  })();
  function encode(v) { return ENCODE[(clamp01(v) * 4096 + 0.5) | 0]; }

  /* ---- env: the scenes ----
     A scene is drawn in two steps. The geometry (what each pixel sees: surface colour, normal, distance, glow) does not
     depend on the env and is cached per scene and size; shading, fog, grading and the lens run per env. */

  var K_LIT = 0, K_SKY = 1, K_FLAT = 2, K_STRIP = 3;
  function norm3(a) { var l = Math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) || 1; return [a[0] / l, a[1] / l, a[2] / l]; }

  function sceneCorridor(sx, sy, aspect, p) {
    var dx = sx * aspect * 0.9, dy = sy * 0.9, len = Math.sqrt(dx * dx + dy * dy + 1);
    var halfW = 192, halfH = 128, endZ = 9000;
    var tF = dy < 0 ? -halfH / dy : Infinity, tC = dy > 0 ? halfH / dy : Infinity;
    var tW = dx !== 0 ? halfW / Math.abs(dx) : Infinity, t = Math.min(tF, tC, tW, endZ), x = dx * t, y = dy * t, z = t;
    var pool = Math.pow(0.5 + 0.5 * Math.cos(2 * Math.PI * (z - 120) / 768), 4);
    p.kind = K_LIT; p.emit = 0; p.nx = 0; p.ny = 0; p.nz = 0;
    if (t === endZ) {
      p.nz = -1;
      p.refl = Math.abs(x) < 96 && y < 64 ? 0.06 : 0.2;
      if (Math.abs(x) < 100 && Math.abs(y - 64) < 4) p.emit = 4;
    } else if (t === tF) {
      p.ny = 1;
      p.refl = ((x + 4096) % 64 < 4 || z % 64 < 4) ? 0.1 : 0.22;
    } else if (t === tC) {
      p.ny = -1;
      p.refl = 0.14;
      if (Math.abs(x) < 36 && (z % 768) < 160) p.emit = 6;
    } else {
      p.nx = x > 0 ? -1 : 1;
      p.refl = (z % 384) < 10 ? 0.07 : (y > -44 && y < -32) ? 0.1 : 0.26;
      if ((z % 1536) > 700 && (z % 1536) < 740 && y > 20 && y < 70) p.emit = 3;
    }
    p.extra = 0.9 * pool * (t === tC ? 0.3 : 1);
    p.r = p.g = p.b = p.refl;
    p.depth = t * len;
  }
  var PILLARS = [[-900, 1600], [900, 1600], [-1500, 3600], [1500, 3600], [-700, 6200], [700, 6200], [-2600, 9500], [2600, 9500],
    [-5200, 16000], [5200, 16000]];
  function sceneArena(sx, sy, aspect, p) {
    var dx = sx * aspect * 0.9, dy = sy * 0.9 + 0.08, len = Math.sqrt(dx * dx + dy * dy + 1);
    var camH = 180, t = Infinity, floor = false, pillarY = 0, px = 0, pz = 0;
    if (dy < 0) { t = -camH / dy; floor = true; }
    for (var i = 0; i < PILLARS.length; i++) {
      var cx = PILLARS[i][0], cz = PILLARS[i][1], r = 90;
      var a = dx * dx + 1, b = -2 * (dx * cx + cz), c = cx * cx + cz * cz - r * r, disc = b * b - 4 * a * c;
      if (disc < 0) continue;
      var tp = (-b - Math.sqrt(disc)) / (2 * a), py = dy * tp;
      if (tp > 0 && tp < t && py > -camH && py < 1100) { t = tp; floor = false; pillarY = py; px = dx * tp - cx; pz = tp - cz; }
    }
    p.emit = 0; p.extra = 0; p.nx = 0; p.ny = 0; p.nz = 0;
    if (t === Infinity) {
      p.kind = K_SKY;
      p.r = p.g = p.b = 0.35 + 0.4 * clamp01(dy * 2);
      p.depth = -1;                         // the far clip, per env
      return;
    }
    p.kind = K_LIT;
    var x = dx * t, z = t, refl;
    if (floor) {
      p.ny = 1;
      refl = (Math.floor((x + 65536) / 512) + Math.floor(z / 512)) % 2 ? 0.2 : 0.16;
      if (((x + 65536) % 512) < 6 || (z % 512) < 6) refl = 0.08;
    } else {
      var l = Math.sqrt(px * px + pz * pz) || 1;
      p.nx = px / l; p.nz = pz / l;
      refl = 0.24;
      if (pillarY > 900 && pillarY < 960) p.emit = 5;
    }
    p.r = p.g = p.b = refl;
    p.depth = t * len;
  }
  /* The swatch card: a fog strip from near to far (top), a grey ramp and a hue sweep (middle), a bloom bar (bottom). */
  function sceneSwatch(u, v, p) {
    var top = 0.38, mid = 0.74;
    p.emit = 0; p.extra = 0; p.nx = 0; p.ny = 0; p.nz = 0; p.depth = 0;
    if (v < top) {
      p.kind = K_STRIP;
      p.r = p.g = p.b = v < top * 0.5 ? 0.35 : 0.18;
      p.depth = u * u;                      // a fraction of the strip's length, per env
      return;
    }
    p.kind = K_FLAT;
    if (v < mid) {
      if (v < (top + mid) / 2) {
        p.r = p.g = p.b = Math.pow(u, 2.2) * 1.2;
      } else {
        var hue = u * 6, i = Math.floor(hue) % 6, f = hue - Math.floor(hue), q = 1 - f;
        var rgb = [[1, f, 0], [q, 1, 0], [0, 1, f], [0, q, 1], [f, 0, 1], [1, 0, q]][i];
        p.r = rgb[0] * 0.6; p.g = rgb[1] * 0.6; p.b = rgb[2] * 0.6;
      }
      return;
    }
    var bar = Math.abs(v - (mid + 1) / 2) < 0.02 && u > 0.2 && u < 0.8;
    p.r = p.g = p.b = bar ? 0 : 0.04;
    p.emit = bar ? 6 : 0;
  }

  var geometryCache = {key: '', geo: null};
  function sceneGeometry(mode, w, h) {
    var key = mode + ':' + w + 'x' + h;
    if (geometryCache.key === key) return geometryCache.geo;
    var n = w * h, geo = {kind: new Uint8Array(n), alb: new Float32Array(n * 3), nrm: new Float32Array(n * 3),
      extra: new Float32Array(n), emit: new Float32Array(n), depth: new Float32Array(n)};
    var p = {kind: 0, r: 0, g: 0, b: 0, refl: 0, nx: 0, ny: 0, nz: 0, extra: 0, emit: 0, depth: 0}, aspect = w / h;
    for (var y = 0; y < h; y++) {
      var sy = 1 - 2 * (y + 0.5) / h;
      for (var x = 0; x < w; x++) {
        var sx = 2 * (x + 0.5) / w - 1, i = y * w + x;
        if (mode === 'arena') sceneArena(sx, sy, aspect, p);
        else if (mode === 'swatch') sceneSwatch((x + 0.5) / w, (y + 0.5) / h, p);
        else sceneCorridor(sx, sy, aspect, p);
        geo.kind[i] = p.kind;
        geo.alb[i * 3] = p.r; geo.alb[i * 3 + 1] = p.g; geo.alb[i * 3 + 2] = p.b;
        geo.nrm[i * 3] = p.nx; geo.nrm[i * 3 + 1] = p.ny; geo.nrm[i * 3 + 2] = p.nz;
        geo.extra[i] = p.extra; geo.emit[i] = p.emit; geo.depth[i] = p.depth;
      }
    }
    geometryCache = {key: key, geo: geo};
    return geo;
  }

  /* The colour grade as a 3D table over compressed radiance (x / (1 + x)), filled once per env and read trilinearly. */
  var LUT_N = 33;
  function gradeLut(m) {
    var N = LUT_N, lut = new Float32Array(N * N * N * 3), c = [0, 0, 0], o = [0, 0, 0];
    function expand(t) { return t >= 0.9999 ? 9999 : t / (1 - t); }
    for (var b = 0; b < N; b++) {
      for (var g = 0; g < N; g++) {
        for (var r = 0; r < N; r++) {
          c[0] = expand(r / (N - 1)); c[1] = expand(g / (N - 1)); c[2] = expand(b / (N - 1));
          grade(c, m, o);
          var i = ((b * N + g) * N + r) * 3;
          lut[i] = o[0]; lut[i + 1] = o[1]; lut[i + 2] = o[2];
        }
      }
    }
    return lut;
  }
  function lutLookup(lut, r, g, b, out) {
    var N1 = LUT_N - 1;
    var fr = r / (1 + r) * N1, fg = g / (1 + g) * N1, fb = b / (1 + b) * N1;
    var r0 = fr | 0, g0 = fg | 0, b0 = fb | 0;
    if (r0 >= N1) r0 = N1 - 1;
    if (g0 >= N1) g0 = N1 - 1;
    if (b0 >= N1) b0 = N1 - 1;
    var tr = fr - r0, tg = fg - g0, tb = fb - b0, N = LUT_N, sR = 3, sG = N * 3, sB = N * N * 3;
    var i000 = ((b0 * N + g0) * N + r0) * 3;
    for (var k = 0; k < 3; k++) {
      var i = i000 + k;
      var c00 = lut[i] + (lut[i + sR] - lut[i]) * tr;
      var c10 = lut[i + sG] + (lut[i + sG + sR] - lut[i + sG]) * tr;
      var c01 = lut[i + sB] + (lut[i + sB + sR] - lut[i + sB]) * tr;
      var c11 = lut[i + sB + sG] + (lut[i + sB + sG + sR] - lut[i + sB + sG]) * tr;
      var c0 = c00 + (c10 - c00) * tg, c1 = c01 + (c11 - c01) * tg;
      out[k] = c0 + (c1 - c0) * tb;
    }
  }

  /* Renders one env into RGBA bytes (and the bright pass for bloom). Pure: no DOM. */
  function renderEnvPixels(m, mode, w, h) {
    var geo = sceneGeometry(mode, w, h), n = w * h;
    var px = new Uint8ClampedArray(n * 4), bright = new Uint8ClampedArray(n * 4), lin = new Float32Array(n * 3);
    var lut = gradeLut(m), o = [0, 0, 0];
    var dir = norm3(m.light.sunDir), amb = m.light.ambient, sun = m.light.sun, fc = m.fog.color;
    var far = Math.max(m.maxView, 2000), strip = Math.max(far, m.fog.end * 1.2, 2000);
    /* fogAmount, inlined: this loop runs for every pixel. */
    var fScale = m.fog.scale, fStart = m.fog.start, fEnd = m.fog.end > m.fog.start ? m.fog.end : Infinity;
    var gOn = m.fog.maxOpacity > 0 && m.fog.density > 0, gMax = m.fog.maxOpacity, gK = m.fog.density / 256;
    for (var i = 0; i < n; i++) {
      var kind = geo.kind[i], ar = geo.alb[i * 3], ag = geo.alb[i * 3 + 1], ab = geo.alb[i * 3 + 2], r, g, b, d = geo.depth[i];
      if (kind === K_LIT) {
        var s = -(geo.nrm[i * 3] * dir[0] + geo.nrm[i * 3 + 1] * dir[1] + geo.nrm[i * 3 + 2] * dir[2]);
        s = (s > 0 ? s : 0) * 0.6;
        var ex = geo.extra[i];
        r = ar * (amb[0] * 0.55 + sun[0] * s + ex);
        g = ag * (amb[1] * 0.55 + sun[1] * s + ex);
        b = ab * (amb[2] * 0.55 + sun[2] * s + ex);
      } else if (kind === K_SKY) {
        r = amb[0] * ar; g = amb[1] * ag; b = amb[2] * ab;
        d = far;
      } else {
        r = ar; g = ag; b = ab;
        if (kind === K_STRIP) d = d * strip;
      }
      var e = geo.emit[i];
      r += e; g += e; b += e;
      var f = 0;
      if (fScale > 0 && d > fStart) f = 1 - Math.exp(-fScale * ((d < fEnd ? d : fEnd) - fStart));
      if (gOn) f = 1 - (1 - f) * (1 - gMax * (1 - Math.exp(-gK * d)));
      f = f < 0 ? 0 : f > 1 ? 1 : f;
      var k1 = 1 - f;
      r = r * k1 + fc[0] * f; g = g * k1 + fc[1] * f; b = b * k1 + fc[2] * f;
      if (e > 0) {
        bright[i * 4] = bright[i * 4 + 1] = bright[i * 4 + 2] = Math.min(255, e * k1 * 40);
        bright[i * 4 + 3] = 255;
      }
      lutLookup(lut, r, g, b, o);
      lin[i * 3] = o[0]; lin[i * 3 + 1] = o[1]; lin[i * 3 + 2] = o[2];
    }
    /* Lens: chromatic aberration shifts red out and blue in along the radius; the vignette pulls the edge towards
       its colour. */
    var ca = m.lens.aberration * 6, vig = m.lens.vignette, curve = 1 / Math.max(m.lens.vignetteCurve, 0.05), vc = m.lens.vignetteColor;
    for (var yy = 0; yy < h; yy++) {
      for (var xx = 0; xx < w; xx++) {
        var j = yy * w + xx, nx = (xx + 0.5) / w * 2 - 1, ny = (yy + 0.5) / h * 2 - 1;
        var rr = lin[j * 3], gg = lin[j * 3 + 1], bb = lin[j * 3 + 2];
        if (ca > 0.01) {
          var rx = clamp(Math.round(xx + nx * ca), 0, w - 1), ry = clamp(Math.round(yy + ny * ca), 0, h - 1);
          var bx = clamp(Math.round(xx - nx * ca), 0, w - 1), by = clamp(Math.round(yy - ny * ca), 0, h - 1);
          rr = lin[(ry * w + rx) * 3];
          bb = lin[(by * w + bx) * 3 + 2];
        }
        if (vig > 0) {
          var radius = Math.sqrt((nx * nx + ny * ny) * 0.7);
          var a = clamp01(vig * Math.pow(clamp01(radius), curve) * 0.9);
          rr += (vc[0] - rr) * a;
          gg += (vc[1] - gg) * a;
          bb += (vc[2] - bb) * a;
        }
        px[j * 4] = encode(rr);
        px[j * 4 + 1] = encode(gg);
        px[j * 4 + 2] = encode(bb);
        px[j * 4 + 3] = 255;
      }
    }
    return {pixels: px, bright: bright, width: w, height: h};
  }

  /* ---- env: the cards ---- */

  var ENV_GROUPS = [
    {title: 'Fog', keys: [['fogColor', 'Color'], ['fogStart', 'Starts at'], ['fogEnd', 'Full at'], ['fogScale', 'Thickness'],
      ['fogDensity', 'Density'], ['fogMaxOpacity', 'Density cap'], ['heightfogStart', 'Height fog from'],
      ['maxViewDistance', 'View distance']]},
    {title: 'Color Grading', keys: [['HDRColorFilter', 'Color filter'], ['HDRSaturation', 'HDR saturation'],
      ['colorCorrectionMasterColor', 'Tint'], ['colorCorrectionMasterSaturation', 'Saturation'],
      ['colorCorrectionMasterGain', 'Gain'], ['colorCorrectionMasterGamma', 'Gamma'], ['colorCorrectionMasterOffset', 'Offset'],
      ['filmicCurveWhitePoint', 'White point']], bands: true},
    {title: 'Bloom & Exposure', keys: [['bloomWeights', 'Bloom weights'], ['bloomScales', 'Bloom sizes'],
      ['bloomDustMap', 'Lens dirt'], ['autoExposureMin', 'Darkest exposure'], ['autoExposureMax', 'Brightest exposure']]},
    {title: 'Lens Effects', keys: [['vignetteScale', 'Vignette'], ['vignetteCurve', 'Vignette curve'],
      ['vignetteColor', 'Vignette color'], ['filmGrain', 'Film grain'], ['chromaticAberrationScale', 'Color fringe'],
      ['chromaticAberrationCurve', 'Fringe curve']]}
  ];
  var BAND_KEYS = ['Saturation', 'Gain', 'Gamma', 'Offset', 'Color'];
  var COLOR_KEY = /Color$|ColorFilter$|AmbLight$/;

  /* Rows for one parm set: {key, label, value, own, base, color}. Composite rows read several keys. */
  function envValue(p, key) {
    if (!p) return undefined;
    if (key === 'bloomWeights') {
      var w = [];
      for (var i = 0; i < 6; i++) if (p['bloomWeight' + i] !== undefined) w.push(p['bloomWeight' + i]);
      return w.length ? w : undefined;
    }
    if (key === 'bloomScales') {
      var s = [], any = false;
      for (var j = 1; j < 6; j++) if (p['bloomScale' + j] !== undefined) { s.push(p['bloomScale' + j]); any = any || p['bloomScale' + j] !== 0; }
      return any ? s : undefined;
    }
    return p[key];
  }
  function envOwns(own, key) {
    if (!own) return false;
    if (key === 'bloomWeights') return Object.keys(own).some(function (k) { return /^bloomWeight\d$/.test(k); });
    if (key === 'bloomScales') return Object.keys(own).some(function (k) { return /^bloomScale\d$/.test(k); });
    return own[key] !== undefined;
  }
  function envRows(info, group) {
    var eff = info.effective || {}, own = info.own || {}, base = info.baseline ? info.baseline.effective : null;
    var rows = [];
    group.keys.forEach(function (k) {
      var v = envValue(eff, k[0]);
      if (v === undefined) return;
      rows.push({key: k[0], label: k[1], value: v, own: envOwns(own, k[0]), base: base ? envValue(base, k[0]) : undefined,
        color: COLOR_KEY.test(k[0]) && Array.isArray(v)});
    });
    if (group.bands) {
      ['Shadows', 'Midtones', 'Highlights'].forEach(function (b) {
        BAND_KEYS.forEach(function (f) {
          var key = 'colorCorrection' + b + f, v = eff[key];
          if (v === undefined) return;
          var neutral = f === 'Color' ? [1, 1, 1] : f === 'Offset' ? 0 : 1;
          var bv = base ? base[key] : undefined;
          if (sameValue(v, neutral) && (bv === undefined || sameValue(bv, neutral))) return;
          rows.push({key: key, label: b + ' ' + f.toLowerCase(), value: v, own: own[key] !== undefined, base: bv,
            color: f === 'Color' && Array.isArray(v)});
        });
      });
    }
    return rows;
  }

  function rowHtml(r, showBase) {
    var sw = r.color ? '<span class="ab-env-swatch" style="background:' + rgbCss(r.value) + '" aria-hidden="true"></span>' : '';
    var base = showBase && r.base !== undefined && !sameValue(r.base, r.value)
      ? '<span class="ab-env-base">Default: ' + esc(fmtValue(r.base)) + '</span>' : '';
    return '<div class="ab-env-row' + (r.own ? ' ab-env-own' : '') + '" title="' + esc(r.key)
      + (r.own ? ' (set here)' : ' (inherited)') + '"><span class="ab-env-key">' + esc(r.label) + '</span>'
      + '<span class="ab-env-val">' + sw + esc(fmtValue(r.value)) + '</span>' + base + '</div>';
  }

  /* ---- light: flicker ---- */

  /* Linear sample of a looping array at phase 0..1. */
  function sampleWrap(arr, phase) {
    if (!arr || !arr.length) return 1;
    var n = arr.length, p = (phase - Math.floor(phase)) * n, i = Math.floor(p) % n, f = p - Math.floor(p);
    return arr[i] * (1 - f) + arr[(i + 1) % n] * f;
  }
  /* The light's colour multiplier at time t (seconds): [r, g, b] and the mean. */
  function flickerAt(st, t) {
    var fl = st.flicker;
    if (fl.source === 'none') return {r: 1, g: 1, b: 1, m: 1};
    if (fl.source === 'table') {
      if (!fl.table || !fl.table.samples) return {r: 1, g: 1, b: 1, m: 1};
      var v = sampleWrap(fl.table.samples, t * fl.speed);
      return {r: v, g: v, b: v, m: v};
    }
    var own = st.info && st.info.flicker;
    if (!own || !own.samples) return {r: 1, g: 1, b: 1, m: 1};
    var ph = t / (own.duration || 1);
    var mean = sampleWrap(own.samples, ph);
    if (own.r && own.g && own.b) return {r: sampleWrap(own.r, ph), g: sampleWrap(own.g, ph), b: sampleWrap(own.b, ph), m: mean};
    return {r: mean, g: mean, b: mean, m: mean};
  }
  function flickerSeries(st) {
    var fl = st.flicker;
    if (fl.source === 'table') return fl.table && fl.table.samples ? fl.table.samples : null;
    if (fl.source === 'light') return st.info && st.info.flicker ? st.info.flicker.samples : null;
    return null;
  }
  function defaultFlicker(info) {
    return {source: info && info.flicker ? 'light' : 'none', tableName: '', table: null, speed: info && info.flicker && info.flicker.rate ? info.flicker.rate : 1};
  }

  /* ---- shared mount state ---- */

  function pref(ctx, key, def) { return ctx && typeof ctx.getPref === 'function' ? ctx.getPref(key, def) : def; }
  function savePref(ctx, key, val) { if (ctx && typeof ctx.setPref === 'function') ctx.setPref(key, val); }
  function numPref(ctx, key, def, lo, hi) {
    var v = Number(pref(ctx, key, def));
    return isFinite(v) ? clamp(v, lo, hi) : def;
  }

  function state(ctx) {
    if (!ctx.env) {
      var em = pref(ctx, 'env.mode', 'corridor');
      if (em !== 'corridor' && em !== 'arena' && em !== 'swatch') em = 'corridor';
      var lm = pref(ctx, 'light.lmode', 'wall');
      if (lm !== 'wall' && lm !== 'floor' && lm !== 'raw') lm = 'wall';
      var tint = pref(ctx, 'light.tint', '#ffffff');
      if (!/^#[0-9a-f]{6}$/i.test(String(tint))) tint = '#ffffff';
      ctx.env = {
        kind: ctx.type === 'env' ? 'env' : 'light',
        info: null, error: '', declText: null,
        /* env */
        mode: em, split: !!pref(ctx, 'env.split', false), divider: numPref(ctx, 'env.divider', 0.5, 0, 1), images: null, dragging: false,
        /* light */
        lmode: lm, animate: pref(ctx, 'light.animate', true) !== false, tint: tint,
        intensity: numPref(ctx, 'light.intensity', 1, 0, 4), beam: numPref(ctx, 'light.beam', 1, 0.25, 3), flicker: defaultFlicker(null),
        cookie: null, cookieError: '', tableNames: null,
        /* both */
        ui: {}, frame: 0, t0: nowMs(), renderQueued: 0
      };
    }
    return ctx.env;
  }

  function toolButton(id, label, title, pressed, icon) {
    return '<button type="button" class="btn tl-tool" data-env="' + id + '" title="' + esc(title) + '" aria-pressed="'
      + (pressed ? 'true' : 'false') + '">' + (icon || '') + esc(label) + '</button>';
  }
  function setPressed(el, on) { if (el && el.setAttribute) el.setAttribute('aria-pressed', on ? 'true' : 'false'); }
  function on(el, ev, fn) { if (el && el.addEventListener) el.addEventListener(ev, fn); }

  /* ---- env stage ---- */

  function envToolbar(el, ctx, st) {
    el.innerHTML = toolButton('split', 'Compare', 'Compare with the SnapMap editor\'s default environment', st.split)
      + '<span class="tl-tool-sep"></span>'
      + toolButton('corridor', 'Corridor', 'Show a corridor', st.mode === 'corridor')
      + toolButton('arena', 'Arena', 'Show an open arena with distant fog', st.mode === 'arena')
      + toolButton('swatch', 'Swatches', 'Show the fog, color and bloom swatches', st.mode === 'swatch')
      + '<span class="tl-tool-sep"></span>'
      + '<button type="button" class="btn icon tl-tool icon-button" data-env="reset" title="Reset the view" aria-label="Reset the view">'
      + ctx.iconSvg('refresh-cw') + '</button>'
      + '<span class="ab-tool-note" data-env="note"></span>';
    var ui = st.ui;
    ['split', 'corridor', 'arena', 'swatch', 'reset', 'note'].forEach(function (k) { ui[k] = el.querySelector('[data-env="' + k + '"]'); });
    on(ui.split, 'click', function () { st.split = !st.split; savePref(ctx, 'env.split', st.split); envSync(ctx, st); ctx.refreshInspector(); });
    ['corridor', 'arena', 'swatch'].forEach(function (k) {
      on(ui[k], 'click', function () { st.mode = k; savePref(ctx, 'env.mode', k); st.images = null; envSync(ctx, st); });
    });
    on(ui.reset, 'click', function () {
      st.split = false; st.mode = 'corridor'; st.divider = 0.5; st.images = null;
      savePref(ctx, 'env.split', false); savePref(ctx, 'env.mode', 'corridor'); savePref(ctx, 'env.divider', 0.5);
      envSync(ctx, st);
    });
  }
  function envSync(ctx, st) {
    var ui = st.ui;
    setPressed(ui.split, st.split);
    setPressed(ui.corridor, st.mode === 'corridor');
    setPressed(ui.arena, st.mode === 'arena');
    setPressed(ui.swatch, st.mode === 'swatch');
    if (ui.split) ui.split.disabled = !(st.info && st.info.baseline);
    envCanvasRole(st);
    envRender(ctx, st);
  }
  function envCanvasRole(st) {
    var c = st.ui.view;
    if (!c || !c.setAttribute) return;
    if (st.split) {
      c.setAttribute('role', 'slider');
      c.setAttribute('aria-label', 'Divider between the default environment and this one');
      c.setAttribute('aria-valuemin', '0');
      c.setAttribute('aria-valuemax', '100');
      c.setAttribute('aria-valuenow', String(Math.round(st.divider * 100)));
      c.setAttribute('title', 'Drag, or use the arrow keys, to move the divider');
    } else {
      c.setAttribute('role', 'img');
      c.setAttribute('aria-label', 'Environment preview');
      c.removeAttribute('aria-valuenow');
      c.setAttribute('title', 'Environment preview');
    }
  }

  function envMount(canvas, ctx, st) {
    canvas.innerHTML = '<div class="ab-stage-empty" data-env="status"><p>Reading the environment...</p></div>'
      + '<canvas class="ab-env-view" data-env="view" tabindex="0" hidden></canvas>';
    st.ui.status = canvas.querySelector('[data-env="status"]');
    st.ui.view = canvas.querySelector('[data-env="view"]');
    st.ui.host = canvas;
    var view = st.ui.view;
    function moveTo(clientX) {
      if (!view.getBoundingClientRect) return;
      var r = view.getBoundingClientRect();
      if (!r.width) return;
      st.divider = clamp((clientX - r.left) / r.width, 0, 1);
      savePref(ctx, 'env.divider', st.divider);
      envCanvasRole(st);
      envCompose(ctx, st);
    }
    on(view, 'pointerdown', function (e) {
      if (!st.split) return;
      st.dragging = true;
      if (view.setPointerCapture && e.pointerId !== undefined) { try { view.setPointerCapture(e.pointerId); } catch (x) { /* already released */ } }
      moveTo(e.clientX);
    });
    on(view, 'pointermove', function (e) { if (st.dragging) moveTo(e.clientX); });
    on(view, 'pointerup', function () { st.dragging = false; });
    on(view, 'pointercancel', function () { st.dragging = false; });
    on(view, 'keydown', function (e) {
      if (!st.split) return;
      var step = e.shiftKey ? 0.1 : 0.02;
      if (e.key === 'ArrowLeft') st.divider = clamp(st.divider - step, 0, 1);
      else if (e.key === 'ArrowRight') st.divider = clamp(st.divider + step, 0, 1);
      else if (e.key === 'Home') st.divider = 0;
      else if (e.key === 'End') st.divider = 1;
      else return;
      if (e.preventDefault) e.preventDefault();
      savePref(ctx, 'env.divider', st.divider);
      envCanvasRole(st);
      envCompose(ctx, st);
    });
    ctx.request('inspect', {action: 'env_info'}, function (res) {
      if (!res.ok) {
        st.error = res.error;
        if (st.ui.status) st.ui.status.innerHTML = '<strong>No preview</strong><p>' + esc(res.error) + '</p>';
        ctx.refreshInspector();
        return;
      }
      st.info = res.data || {};
      if (st.ui.status) st.ui.status.hidden = true;
      view.hidden = false;
      if (st.ui.note) {
        var parents = (st.info.inherits || []).join(', ');
        st.ui.note.textContent = parents ? 'Inherits ' + parents : '';
      }
      envSync(ctx, st);
      ctx.refreshInspector();
    });
    requestDecl(ctx, st);
  }

  function envSize(st) {
    var view = st.ui.view, hostEl = st.ui.host;
    var cw = (hostEl && hostEl.clientWidth) || (view && view.clientWidth) || 640;
    var ch = (hostEl && hostEl.clientHeight) || (view && view.clientHeight) || 360;
    cw = Math.max(cw, 64); ch = Math.max(ch, 48);
    var rw = Math.min(RENDER_MAX_W, Math.round(cw)), rh = Math.max(32, Math.round(rw * ch / cw));
    return {cw: cw, ch: ch, rw: rw, rh: rh};
  }
  function imageToCanvas(img) {
    var c = makeCanvas(img.width, img.height), g = ctx2d(c);
    if (!g || !g.createImageData) return null;
    var id = g.createImageData(img.width, img.height);
    id.data.set(img.pixels);
    g.putImageData(id, 0, 0);
    var b = makeCanvas(img.width, img.height), bg = ctx2d(b);
    if (bg && bg.createImageData) {
      var bd = bg.createImageData(img.width, img.height);
      bd.data.set(img.bright);
      bg.putImageData(bd, 0, 0);
    }
    return {canvas: c, bright: b};
  }
  /* Renders this env (and the baseline when comparing) at stage size, then composes. */
  function envRender(ctx, st, keepImages) {
    if (!ctx.alive() || !st.info || !st.ui.view) return;
    var sz = envSize(st), view = st.ui.view;
    var dpr = host && host.devicePixelRatio ? Math.min(host.devicePixelRatio, 2) : 1;
    view.width = Math.round(sz.cw * dpr);
    view.height = Math.round(sz.ch * dpr);
    var key = [st.mode, sz.rw, sz.rh].join(':');
    if (!st.images || (st.images.key !== key && !keepImages)) {
      var model = envModel(st.info.effective);
      st.images = {key: key, model: model, self: imageToCanvas(renderEnvPixels(model, st.mode, sz.rw, sz.rh)), base: null, baseModel: null};
    }
    if (st.split && st.info.baseline && !st.images.base) {
      st.images.baseModel = envModel(st.info.baseline.effective);
      st.images.base = imageToCanvas(renderEnvPixels(st.images.baseModel, st.mode, sz.rw, sz.rh));
    }
    envCompose(ctx, st);
    envAnimate(ctx, st);
  }
  function drawBloom(g, img, model, w, h) {
    if (!img.bright || !('filter' in g)) return;
    var weights = model.bloom.weights, radii = [1, 2, 4, 8, 16, 32], scale = w / 560;
    g.save();
    g.globalCompositeOperation = 'lighter';
    for (var i = 0; i < 6; i++) {
      var a = clamp(weights[i] * (i ? 0.14 : 0.3), 0, 1);
      if (a <= 0.001) continue;
      g.globalAlpha = a;
      g.filter = 'blur(' + Math.max(1, radii[i] * scale * 2).toFixed(1) + 'px)';
      g.drawImage(img.bright, 0, 0, w, h);
    }
    g.restore();
  }
  function drawSide(g, img, model, x0, x1, w, h) {
    if (!img) return;
    g.save();
    g.beginPath();
    g.rect(x0, 0, x1 - x0, h);
    g.clip();
    g.imageSmoothingEnabled = true;
    g.drawImage(img.canvas, 0, 0, w, h);
    drawBloom(g, img, model, w, h);
    g.restore();
  }
  function label(g, text, x, y, alignRight) {
    var fg = token('--text'), bg = token('--panel');
    var size = Math.max(11, Math.round(g.canvas.height / 40));
    g.save();
    g.font = '600 ' + size + 'px "Segoe UI", sans-serif';
    var w = g.measureText ? g.measureText(text).width : text.length * size * 0.6;
    var px = alignRight ? x - w - 12 : x;
    if (bg) { g.globalAlpha = 0.82; g.fillStyle = bg; g.fillRect(px, y, w + 12, size + 10); }
    g.globalAlpha = 1;
    if (fg) g.fillStyle = fg;
    g.fillText(text, px + 6, y + size + 2);
    g.restore();
  }
  function envCompose(ctx, st) {
    var view = st.ui.view, g = ctx2d(view);
    if (!g || !st.images || !st.images.self) return;
    var w = view.width, h = view.height, split = st.split && st.images.base;
    var cut = split ? Math.round(st.divider * w) : 0;
    if (split) drawSide(g, st.images.base, st.images.baseModel, 0, cut, w, h);
    drawSide(g, st.images.self, st.images.model, cut, w, w, h);
    drawGrain(g, st, split ? cut : 0, w, h);
    if (split) {
      g.save();
      var accent = token('--accent');
      if (accent) g.fillStyle = accent;
      g.fillRect(cut - 1, 0, 2, h);
      g.beginPath();
      if (g.arc) g.arc(cut, h / 2, 9, 0, Math.PI * 2);
      g.fill();
      g.restore();
      label(g, 'Default (' + ((st.info.baseline && st.info.baseline.name) || BASELINE) + ')', 8, 8, false);
      label(g, 'This environment', w - 8, 8, true);
    }
  }
  function grainTile(st) {
    if (st.grainTile !== undefined) return st.grainTile;
    var c = makeCanvas(96, 96), g = ctx2d(c);
    if (!g || !g.createImageData) { st.grainTile = null; return null; }
    var id = g.createImageData(96, 96), d = id.data, seed = 1234567;
    for (var i = 0; i < d.length; i += 4) {
      seed = (seed * 1103515245 + 12345) & 0x7fffffff;
      var v = seed >> 23 & 255;
      d[i] = d[i + 1] = d[i + 2] = v;
      d[i + 3] = 255;
    }
    g.putImageData(id, 0, 0);
    st.grainTile = c;
    return c;
  }
  function drawGrain(g, st, cut, w, h) {
    var sides = [];
    if (st.split && st.images.base && st.images.baseModel.lens.grain > 0) sides.push([0, cut, st.images.baseModel.lens.grain]);
    if (st.images.model.lens.grain > 0) sides.push([st.split && st.images.base ? cut : 0, w, st.images.model.lens.grain]);
    if (!sides.length) return;
    var tile = grainTile(st);
    if (!tile || !g.createPattern) return;
    var pat = g.createPattern(tile, 'repeat');
    if (!pat) return;
    var ox = (st.frame * 37) % 96, oy = (st.frame * 61) % 96;
    sides.forEach(function (s) {
      g.save();
      g.beginPath();
      g.rect(s[0], 0, s[1] - s[0], h);
      g.clip();
      g.globalCompositeOperation = 'overlay';
      g.globalAlpha = clamp(s[2] * 3, 0, 0.45);
      g.translate(-ox, -oy);
      g.fillStyle = pat;
      g.fillRect(ox, oy, w, h);
      g.restore();
    });
  }
  /* Film grain moves; nothing else needs frames. */
  function envAnimate(ctx, st) {
    var needs = st.images && (st.images.model.lens.grain > 0 || (st.split && st.images.baseModel && st.images.baseModel.lens.grain > 0));
    if (st.hidden || !needs || st.raf) return;
    var last = 0;
    function tick(ts) {
      st.raf = 0;
      if (!ctx.alive() || !st.images) return;
      var now = isNum(ts) ? ts : nowMs();
      if (now - last >= 1000 / GRAIN_FPS) { last = now; st.frame++; envCompose(ctx, st); }
      var still = st.images.model.lens.grain > 0 || (st.split && st.images.baseModel && st.images.baseModel.lens.grain > 0);
      if (still) st.raf = raf(tick);
    }
    st.raf = raf(tick);
  }

  function envInspector(el, ctx, st) {
    var info = st.info, h = '';
    if (!info) {
      el.innerHTML = st.error ? '<section class="ab-card"><h3>Environment</h3><p class="ab-description">' + esc(st.error) + '</p></section>' : '';
      return;
    }
    var showBase = st.split && !!info.baseline && info.name !== (info.baseline && info.baseline.name);
    var showInfo = (info.chain && info.chain.length > 1) || info.allowOverride === false || info.missingParent;
    if (showInfo) h += '<section class="ab-card ab-env-card"><h3>Environment</h3>';
    if (info.chain && info.chain.length > 1) h += rowHtml({key: 'inherit', label: 'Inherits', value: info.chain.slice(1).join(' > '), own: true}, false);
    if (info.allowOverride === false) h += rowHtml({key: 'allowOverride', label: 'Override', value: 'Not allowed', own: true}, false);
    if (info.missingParent) h += '<p class="ab-description">A preset it inherits is not in the game\'s files; its values are left out.</p>';
    if (showInfo) h += '</section>';
    ENV_GROUPS.forEach(function (gr) {
      var rows = envRows(info, gr);
      if (!rows.length) return;
      h += '<section class="ab-card ab-env-card"><h3>' + esc(gr.title) + '</h3>' + rows.map(function (r) { return rowHtml(r, showBase); }).join('') + '</section>';
    });
    var keys = Object.keys(info.effective || {});
    h += '<section class="ab-card ab-env-card"><details class="ab-env-details"><summary>All settings (' + keys.length + ')</summary>'
      + keys.map(function (k) {
        var v = info.effective[k];
        return rowHtml({key: k, label: k, value: v, own: (info.own || {})[k] !== undefined,
          base: showBase ? info.baseline.effective[k] : undefined, color: COLOR_KEY.test(k) && Array.isArray(v)}, showBase);
      }).join('') + '</details></section>';
    if (info.blocks) {
      Object.keys(info.blocks).forEach(function (blk) {
        if (blk.toLowerCase() === 'renderparms') return;
        var bp = info.blocks[blk] || {}, bkeys = Object.keys(bp), obp = (info.ownBlocks && info.ownBlocks[blk]) || {};
        if (!bkeys.length) return;
        h += '<section class="ab-card ab-env-card"><h3>' + esc(blk) + '</h3>'
          + bkeys.map(function (k) {
            return rowHtml({key: blk + '.' + k, label: k, value: bp[k], own: obp[k] !== undefined,
              color: COLOR_KEY.test(k) && Array.isArray(bp[k])}, false);
          }).join('') + '</section>';
      });
    }
    h += declCard(ctx, st);
    el.innerHTML = h;
  }

  /* ---- light stage ---- */

  function lightToolbar(el, ctx, st) {
    el.innerHTML = toolButton('wall', 'Wall', 'Project the light on a wall', st.lmode === 'wall')
      + toolButton('floor', 'Floor', 'Shine the light down on a floor', st.lmode === 'floor')
      + toolButton('raw', 'Cookie', 'Show the light\'s projection image', st.lmode === 'raw')
      + '<span class="tl-tool-sep"></span>'
      + toolButton('animate', 'Animate Flicker', 'Play the light\'s flicker', st.animate)
      + '<span class="tl-tool-sep"></span>'
      + '<button type="button" class="btn icon tl-tool icon-button" data-env="reset" title="Reset the sandbox" aria-label="Reset the sandbox">'
      + ctx.iconSvg('refresh-cw') + '</button>'
      + '<span class="ab-tool-note" data-env="note"></span>';
    var ui = st.ui;
    ['wall', 'floor', 'raw', 'animate', 'reset', 'note'].forEach(function (k) { ui[k] = el.querySelector('[data-env="' + k + '"]'); });
    ['wall', 'floor', 'raw'].forEach(function (k) { on(ui[k], 'click', function () { st.lmode = k; savePref(ctx, 'light.lmode', k); st.scene = null; lightSync(ctx, st); }); });
    on(ui.animate, 'click', function () { st.animate = !st.animate; savePref(ctx, 'light.animate', st.animate); st.t0 = nowMs(); lightSync(ctx, st); });
    on(ui.reset, 'click', function () {
      st.lmode = 'wall'; st.tint = '#ffffff'; st.intensity = 1; st.beam = 1; st.scene = null;
      st.flicker = defaultFlicker(st.info);
      st.animate = true; st.t0 = nowMs();
      savePref(ctx, 'light.lmode', 'wall'); savePref(ctx, 'light.tint', '#ffffff');
      savePref(ctx, 'light.intensity', 1); savePref(ctx, 'light.beam', 1); savePref(ctx, 'light.animate', true);
      lightSync(ctx, st);
      ctx.refreshInspector();
    });
  }
  function lightSync(ctx, st) {
    var ui = st.ui;
    setPressed(ui.wall, st.lmode === 'wall');
    setPressed(ui.floor, st.lmode === 'floor');
    setPressed(ui.raw, st.lmode === 'raw');
    setPressed(ui.animate, st.animate);
    if (ui.animate) ui.animate.disabled = !flickerSeries(st);
    lightFrame(ctx, st, nowMs());
    lightAnimate(ctx, st);
  }

  function lightMount(canvas, ctx, st) {
    canvas.innerHTML = '<div class="ab-stage-empty" data-env="status"><p>Reading the light...</p></div>'
      + '<canvas class="ab-env-view" data-env="view" role="img" aria-label="Light projection preview" tabindex="0" hidden></canvas>'
      + '<canvas class="ab-env-wave" data-env="wave" width="220" height="64" role="img" aria-label="Flicker multiplier" hidden></canvas>';
    st.ui.status = canvas.querySelector('[data-env="status"]');
    st.ui.view = canvas.querySelector('[data-env="view"]');
    st.ui.wave = canvas.querySelector('[data-env="wave"]');
    st.ui.host = canvas;
    ctx.request('inspect', {action: 'light_info'}, function (res) {
      if (!res.ok) {
        st.error = res.error;
        if (st.ui.status) st.ui.status.innerHTML = '<strong>No preview</strong><p>' + esc(res.error) + '</p>';
        ctx.refreshInspector();
        return;
      }
      st.info = res.data || {};
      st.flicker = defaultFlicker(st.info);
      if (st.ui.note) st.ui.note.textContent = st.info.blend === 'blended' ? 'Blended light (adds color only)' : '';
      ctx.refreshInspector();
      ctx.request('inspect', {action: 'light_cookie', args: {max: COOKIE_MAX}}, function (ck) {
        if (st.ui.status) st.ui.status.hidden = true;
        if (st.ui.view) st.ui.view.hidden = false;
        if (!ck.ok) st.cookieError = ck.error;
        else st.cookie = cookieCanvas(ck.data);
        if (!st.cookie && !st.cookieError) st.cookieError = 'This light\'s image could not be shown.';
        lightSync(ctx, st);
        ctx.refreshInspector();
      });
    });
    requestDecl(ctx, st);
  }
  function cookieCanvas(d) {
    if (!d || !d.w || !d.h || !d.pixels) return null;
    var bytes = decodeBase64(d.pixels), ch = d.channels === 4 ? 4 : 1;
    if (bytes.length < d.w * d.h * ch) return null;
    var c = makeCanvas(d.w, d.h), g = ctx2d(c);
    if (!g || !g.createImageData) return {canvas: null, w: d.w, h: d.h, data: d};
    var id = g.createImageData(d.w, d.h), px = id.data;
    for (var i = 0; i < d.w * d.h; i++) {
      if (ch === 1) { px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = bytes[i]; px[i * 4 + 3] = 255; }
      else { px[i * 4] = bytes[i * 4]; px[i * 4 + 1] = bytes[i * 4 + 1]; px[i * 4 + 2] = bytes[i * 4 + 2]; px[i * 4 + 3] = 255; }
    }
    g.putImageData(id, 0, 0);
    return {canvas: c, w: d.w, h: d.h, data: d};
  }

  /* The surface the light lands on, drawn once per size and mode: dark panels (wall) or tiles (floor). */
  function lightScene(st, w, h) {
    var key = st.lmode + ':' + w + 'x' + h;
    if (st.scene && st.scene.key === key) return st.scene;
    var c = makeCanvas(w, h), g = ctx2d(c);
    st.scene = {key: key, canvas: c};
    if (!g) return st.scene;
    var grey = function (v) { var n = Math.round(clamp01(v) * 255); return 'rgb(' + n + ',' + n + ',' + n + ')'; };
    g.fillStyle = grey(0.32);
    g.fillRect(0, 0, w, h);
    if (st.lmode === 'floor') {
      var horizon = Math.round(h * 0.38);
      g.fillStyle = grey(0.2);
      g.fillRect(0, 0, w, horizon);
      g.strokeStyle = grey(0.16);
      g.lineWidth = 1;
      for (var i = -12; i <= 12; i++) {
        g.beginPath(); g.moveTo(w / 2 + i * w * 0.02, horizon); g.lineTo(w / 2 + i * w * 0.22, h); g.stroke();
      }
      for (var k = 1; k < 14; k++) {
        var y = horizon + (h - horizon) * Math.pow(k / 14, 1.8);
        g.beginPath(); g.moveTo(0, y); g.lineTo(w, y); g.stroke();
      }
    } else {
      var pw = Math.max(40, Math.round(w / 9)), ph = Math.max(30, Math.round(h / 6));
      g.strokeStyle = grey(0.18);
      g.lineWidth = 2;
      for (var x = 0; x <= w; x += pw) { g.beginPath(); g.moveTo(x, 0); g.lineTo(x, h); g.stroke(); }
      for (var yy = 0; yy <= h; yy += ph) { g.beginPath(); g.moveTo(0, yy); g.lineTo(w, yy); g.stroke(); }
      g.fillStyle = grey(0.24);
      g.fillRect(0, h - Math.round(h * 0.12), w, Math.round(h * 0.12));
    }
    return st.scene;
  }
  /* The light layer for one frame: the cookie tinted by colour x flicker. */
  function tintedCookie(st, f) {
    var ck = st.cookie;
    if (!ck || !ck.canvas) return null;
    if (!st.tintCanvas) st.tintCanvas = makeCanvas(ck.w, ck.h);
    var g = ctx2d(st.tintCanvas);
    if (!g) return null;
    var tint = hexToRgb(st.tint);
    g.globalCompositeOperation = 'copy';
    g.globalAlpha = 1;
    g.drawImage(ck.canvas, 0, 0);
    g.globalCompositeOperation = 'multiply';
    g.fillStyle = rgbCss([tint[0] * clamp01(f.r), tint[1] * clamp01(f.g), tint[2] * clamp01(f.b)]);
    g.fillRect(0, 0, ck.w, ck.h);
    g.globalCompositeOperation = 'source-over';
    return st.tintCanvas;
  }
  function lightFrame(ctx, st, ts) {
    var view = st.ui.view, g = ctx2d(view);
    if (!g || !st.info) return;
    var hostEl = st.ui.host;
    var cw = Math.max(64, (hostEl && hostEl.clientWidth) || 640), ch = Math.max(48, (hostEl && hostEl.clientHeight) || 360);
    if (view.width !== Math.round(cw) || view.height !== Math.round(ch)) { view.width = Math.round(cw); view.height = Math.round(ch); }
    var w = view.width, h = view.height;
    var t = st.animate ? (ts - st.t0) / 1000 : 0, f = flickerAt(st, t);
    if (!st.cookie || !st.cookie.canvas) {
      g.clearRect(0, 0, w, h);
      if (st.cookieError) label(g, st.cookieError, 8, 8, false);
      lightWave(st, t, f);
      return;
    }
    var ck = st.cookie;
    if (st.lmode === 'raw') {
      g.clearRect(0, 0, w, h);
      var scale = Math.max(1, Math.floor(Math.min((w - 24) / ck.w, (h - 24) / ck.h)));
      g.imageSmoothingEnabled = false;
      var dw = ck.w * scale, dh = ck.h * scale;
      g.drawImage(ck.canvas, Math.round((w - dw) / 2), Math.round((h - dh) / 2), dw, dh);
      label(g, ck.data.name + '  ' + ck.data.width + ' x ' + ck.data.height + '  ' + ck.data.format
        + (ck.data.cubemap ? '  cubemap' : ''), 8, 8, false);
      lightWave(st, t, f);
      return;
    }
    var scene = lightScene(st, w, h);
    var layer = tintedCookie(st, f);
    g.save();
    g.globalCompositeOperation = 'source-over';
    g.globalAlpha = 1;
    g.imageSmoothingEnabled = true;
    if (scene.canvas) g.drawImage(scene.canvas, 0, 0);
    /* A dark room: the surface at a quarter of its colour, then the light added on top. */
    g.fillStyle = 'rgba(0,0,0,0.72)';
    g.fillRect(0, 0, w, h);
    var size = Math.min(w, h) * 0.78 * st.beam, cx = w / 2, cy = st.lmode === 'floor' ? h * 0.7 : h / 2;
    var sx = size, sy = st.lmode === 'floor' ? size * 0.42 : size;
    var energy = st.intensity * f.m;
    if (layer) {
      if (!st.litCanvas || st.litCanvas.width !== w || st.litCanvas.height !== h) st.litCanvas = makeCanvas(w, h);
      var lg = ctx2d(st.litCanvas);
      if (lg) {
        lg.globalCompositeOperation = 'copy';
        lg.globalAlpha = 1;
        lg.fillStyle = 'rgb(0,0,0)';
        lg.fillRect(0, 0, w, h);
        lg.globalCompositeOperation = 'lighter';
        lg.drawImage(layer, cx - sx / 2, cy - sy / 2, sx, sy);
        if (st.info.blend !== 'blended' && scene.canvas) {
          /* A standard light shows the surface it lands on; a blended light only adds colour. */
          lg.globalCompositeOperation = 'multiply';
          lg.drawImage(scene.canvas, 0, 0);
          lg.globalCompositeOperation = 'lighter';
          lg.globalAlpha = 0.18;
          lg.drawImage(layer, cx - sx / 2, cy - sy / 2, sx, sy);
        }
        g.globalCompositeOperation = 'lighter';
        var passes = st.info.blend === 'blended' ? energy : energy * 2.6;
        for (var p = 0; p < 8 && passes > 0.001; p++) {
          g.globalAlpha = Math.min(1, passes);
          g.drawImage(st.litCanvas, 0, 0);
          passes -= 1;
        }
      }
    }
    g.restore();
    lightWave(st, t, f);
  }
  /* The mini waveform: the multiplier's cycle with a playhead and the current value. */
  function lightWave(st, t, f) {
    var wave = st.ui.wave, series = flickerSeries(st);
    if (!wave) return;
    wave.hidden = !series;
    var g = ctx2d(wave);
    if (!g || !series) return;
    var w = wave.width, h = wave.height, pad = 6, lo = Infinity, hi = -Infinity;
    for (var i = 0; i < series.length; i++) { if (series[i] < lo) lo = series[i]; if (series[i] > hi) hi = series[i]; }
    if (hi - lo < 1e-4) { hi = lo + 0.5; lo -= 0.5; }
    var panel = token('--panel'), border = token('--border2'), accent = token('--accent'), text = token('--text');
    g.clearRect(0, 0, w, h);
    if (panel) { g.globalAlpha = 0.9; g.fillStyle = panel; g.fillRect(0, 0, w, h); g.globalAlpha = 1; }
    if (border) { g.strokeStyle = border; g.lineWidth = 1; g.strokeRect(0.5, 0.5, w - 1, h - 1); }
    var top = 16, bottom = h - pad;
    g.beginPath();
    for (var k = 0; k < series.length; k++) {
      var x = pad + (w - 2 * pad) * k / Math.max(1, series.length - 1);
      var y = bottom - (bottom - top) * (series[k] - lo) / (hi - lo);
      if (k) g.lineTo(x, y); else g.moveTo(x, y);
    }
    if (accent) g.strokeStyle = accent;
    g.lineWidth = 1.5;
    g.stroke();
    var phase = st.flicker.source === 'table' ? t * st.flicker.speed : t / ((st.info.flicker && st.info.flicker.duration) || 1);
    phase -= Math.floor(phase);
    var px = pad + (w - 2 * pad) * phase;
    if (text) { g.strokeStyle = text; g.fillStyle = text; }
    g.beginPath(); g.moveTo(px, top - 2); g.lineTo(px, bottom); g.stroke();
    g.font = '600 10px "Segoe UI", sans-serif';
    var name = st.flicker.source === 'table' ? st.flicker.tableName : 'light';
    g.fillText('x' + f.m.toFixed(2) + '  ' + name, pad, 11);
    if (wave.setAttribute) wave.setAttribute('aria-label', 'Flicker multiplier ' + f.m.toFixed(2));
  }
  function lightAnimate(ctx, st) {
    if (st.hidden) return;
    if (!st.animate || !flickerSeries(st) || st.raf) return;
    function tick(ts) {
      st.raf = 0;
      if (!ctx.alive()) return;
      lightFrame(ctx, st, isNum(ts) ? ts : nowMs());
      if (st.animate && flickerSeries(st)) st.raf = raf(tick);
    }
    st.raf = raf(tick);
  }

  function lightFacts(st) {
    var i = st.info, rows = [];
    if (!i) return '';
    function img(m) { return m ? m.name + ' (' + m.width + ' x ' + m.height + ' ' + m.format + ', ' + m.mips + ' mips' + (m.cubemap ? ', cubemap' : '') + ')' : ''; }
    rows.push({key: 'blend', label: 'Blend', value: i.blend === 'blended' ? 'Blended (adds color only)' : 'Standard', own: true});
    if (i.rowKind === 'lightatlas') rows.push({key: 'lightatlas', label: 'Kind', value: 'Atlas image with no light material', own: true});
    if (i.stageProgram) rows.push({key: 'stageprogram', label: 'Program', value: i.stageProgram, own: true});
    if (i.projection) rows.push({key: 'lightprojectmap', label: 'Projection', value: i.image ? img(i.image) : i.projection + ' (not in the files)', own: true});
    if (i.projectionFlags) rows.push({key: 'lightprojectmap', label: 'Sampling', value: i.projectionFlags, own: true});
    if (i.falloff) rows.push({key: 'lightfalloffmap', label: 'Falloff', value: i.falloffImage ? img(i.falloffImage) : i.falloff, own: true});
    if (i.atlas && isNum(i.atlas.atlasWidth)) {
      rows.push({key: 'lightprojatlasscalebias', label: 'Atlas slot', value: i.atlas.x + ', ' + i.atlas.y + ' in '
        + i.atlas.atlasWidth + ' x ' + i.atlas.atlasHeight, own: true});
    }
    if (i.animation) rows.push({key: 'lightcoloranimation_table', label: 'Animation', value: i.animation.table
      + (isNum(i.animation.timescale) ? ' at ' + fmt(i.animation.timescale) + ' per second' : ''), own: true});
    var color = i.soundDriven ? 'Sound-driven (simulated)'
      : {animated: 'Animated by its tables', steady: 'Steady', unreadable: 'Uses values the sandbox cannot play', none: 'Fixed'}[i.colorExpression];
    if (i.rowKind !== 'lightatlas' && color) rows.push({key: 'lightcolor', label: 'Color', value: color, own: true});
    if (i.flicker) rows.push({key: 'flicker', label: 'Cycle', value: fmt(i.flicker.duration) + ' s', own: true});
    if (i.animatesTransform) rows.push({key: 'lightrotation', label: 'Motion', value: 'Moves or rotates its projection', own: true});
    return rows.map(function (r) { return rowHtml(r, false); }).join('');
  }
  function lightInspector(el, ctx, st) {
    if (!st.info) {
      el.innerHTML = st.error ? '<section class="ab-card"><h3>Light</h3><p class="ab-description">' + esc(st.error) + '</p></section>' : '';
      return;
    }
    var fl = st.flicker, hasOwn = !!st.info.flicker;
    var h = '<section class="ab-card ab-env-card"><h3>Preview</h3>'
      + '<label class="ab-field"><span>Color tint</span><input type="color" data-env="tint" value="' + esc(st.tint) + '" title="Color tint"></label>'
      + '<label class="ab-field"><span>Intensity <b data-env="intensityVal">' + fmt(st.intensity) + '</b></span>'
      + '<input type="range" data-env="intensity" min="0" max="4" step="0.05" value="' + st.intensity + '" title="Intensity"></label>'
      + '<label class="ab-field"><span>Beam size <b data-env="beamVal">' + fmt(st.beam) + '</b></span>'
      + '<input type="range" data-env="beam" min="0.25" max="3" step="0.05" value="' + st.beam + '" title="Beam size"></label>'
      + '<label class="ab-field"><span>Flicker</span><select data-env="flickerSource" title="Flicker">'
      + (hasOwn ? '<option value="light"' + (fl.source === 'light' ? ' selected' : '') + '>This light\'s own</option>' : '')
      + '<option value="none"' + (fl.source === 'none' ? ' selected' : '') + '>Steady</option>'
      + '<option value="table"' + (fl.source === 'table' ? ' selected' : '') + '>A table...</option></select>'
      + '</label>';
    if (fl.source === 'table') {
      h += '<label class="ab-field"><span>Table</span><input type="text" data-env="table" list="abEnvTables" spellcheck="false" '
        + 'placeholder="flaretable_01_light" value="' + esc(fl.tableName) + '" title="A table decl to flicker with">'
        + '<span class="why" data-env="tableWhy">' + esc(fl.tableError || (fl.table ? tableNote(fl.table) : 'Type a table name, then press Enter.')) + '</span></label>'
        + '<datalist id="abEnvTables">' + (st.tableNames || []).map(function (n) { return '<option value="' + esc(n) + '"></option>'; }).join('') + '</datalist>'
        + '<label class="ab-field"><span>Speed <b data-env="speedVal">' + fmt(fl.speed) + '</b> cycles per second</span>'
        + '<input type="range" data-env="speed" min="0.05" max="4" step="0.01" value="' + fl.speed + '" title="Flicker speed"></label>';
    }
    h += '</section>';
    h += '<section class="ab-card ab-env-card"><h3>Light</h3>' + lightFacts(st) + '</section>';
    if (st.info.tables && st.info.tables.length) {
      h += '<section class="ab-card ab-env-card"><h3>Tables it reads</h3>' + st.info.tables.map(function (t) {
        return rowHtml({key: t.name, label: t.name, value: tableNote(t), own: true}, false);
      }).join('') + '</section>';
    }
    h += declCard(ctx, st);
    el.innerHTML = h;
    lightWire(el, ctx, st);
  }
  function tableNote(t) {
    var kind = t.empty ? 'empty' : t.spline ? 'spline' : t.snap ? 'steps' : 'linear';
    return fmt(t.lo) + ' to ' + fmt(t.hi) + ', ' + kind + (t.clamp ? ', clamped' : '') + ', ' + (t.points ? t.points.length : 0) + ' points';
  }
  function lightWire(el, ctx, st) {
    function q(k) { return el.querySelector('[data-env="' + k + '"]'); }
    on(q('tint'), 'input', function (e) { st.tint = e.target.value; savePref(ctx, 'light.tint', st.tint); lightFrame(ctx, st, nowMs()); });
    on(q('intensity'), 'input', function (e) {
      st.intensity = clamp(parseFloat(e.target.value) || 0, 0, 4);
      savePref(ctx, 'light.intensity', st.intensity);
      var v = q('intensityVal'); if (v) v.textContent = fmt(st.intensity);
      lightFrame(ctx, st, nowMs());
    });
    on(q('beam'), 'input', function (e) {
      st.beam = clamp(parseFloat(e.target.value) || 1, 0.25, 3);
      savePref(ctx, 'light.beam', st.beam);
      var v = q('beamVal'); if (v) v.textContent = fmt(st.beam);
      lightFrame(ctx, st, nowMs());
    });
    on(q('flickerSource'), 'change', function (e) {
      st.flicker.source = e.target.value;
      if (st.flicker.source === 'table' && !st.tableNames) loadTableNames(ctx, st);
      st.t0 = nowMs();
      ctx.refreshInspector();
      lightSync(ctx, st);
    });
    on(q('table'), 'change', function (e) { chooseTable(ctx, st, String(e.target.value || '').trim()); });
    on(q('speed'), 'input', function (e) {
      st.flicker.speed = clamp(parseFloat(e.target.value) || 1, 0.05, 4);
      var v = q('speedVal'); if (v) v.textContent = fmt(st.flicker.speed);
    });
  }
  function loadTableNames(ctx, st) {
    st.tableNames = [];
    ctx.request('inspect', {action: 'table_list', args: {}}, function (res) {
      if (!res.ok) return;
      st.tableNames = (res.data && res.data.names) || [];
      ctx.refreshInspector();
    });
  }
  function chooseTable(ctx, st, name) {
    var fl = st.flicker;
    fl.tableName = name;
    fl.tableError = '';
    if (!name) { fl.table = null; ctx.refreshInspector(); lightSync(ctx, st); return; }
    ctx.request('inspect', {action: 'table_samples', args: {table: name, count: 128}}, function (res) {
      if (fl !== st.flicker || fl.tableName !== name) return;
      if (!res.ok) { fl.table = null; fl.tableError = res.error; ctx.toast(res.error, 'warn'); }
      else { fl.table = res.data; st.t0 = nowMs(); st.animate = true; }
      ctx.refreshInspector();
      lightSync(ctx, st);
    });
  }

  /* ---- both: the declaration card ---- */

  function requestDecl(ctx, st) {
    ctx.request('declText', {}, function (res) {
      st.declText = res.ok && res.data && !res.data.binary ? String(res.data.text || '') : '';
      ctx.refreshInspector();
    });
  }
  function declCard(ctx, st) {
    if (!st.declText) return '';
    return '<section class="ab-card ab-env-card"><details class="ab-env-details ab-env-decl"><summary>Declaration</summary>'
      + '<div class="ab-decl" role="region" aria-label="Declaration text"><pre class="ab-decl-text" tabindex="0">'
      + (st.declText.length <= DECL_HIGHLIGHT_MAX ? ctx.highlight(st.declText) : esc(st.declText)) + '</pre></div></details></section>';
  }

  /* ---- related assets ---- */

  function related(ctx) {
    var st = ctx.env, out = [];
    if (!st || !st.info) return out;
    var i = st.info;
    if (st.kind === 'env') {
      (i.inherits || []).forEach(function (p) { out.push({type: 'env', path: p, label: 'Inherits ' + p}); });
      if (i.baseline && i.name !== i.baseline.name && (i.inherits || []).indexOf(i.baseline.name) < 0)
        out.push({type: 'env', path: i.baseline.name, label: 'SnapMap default environment'});
      (i.images || []).forEach(function (im) { if (im.listed) out.push({type: 'image', path: im.name, label: im.name}); });
      return out;
    }
    if (i.image && i.image.name && i.image.name !== i.name) out.push({type: 'light', path: i.image.name, label: 'Projection ' + i.image.name});
    if (i.falloffImage && i.falloffImage.name && i.falloffImage.name !== i.name)
      out.push({type: 'light', path: i.falloffImage.name, label: 'Falloff ' + i.falloffImage.name});
    (i.tables || []).forEach(function (t) { out.push({type: 'table', path: t.name, label: 'Table ' + t.name}); });
    return out;
  }

  var spec = {
    types: ['env', 'light'],
    priority: 10,
    title: function (ctx) { return ctx.type === 'env' ? 'Environment FX' : 'Light'; },
    badge: function () { return ''; },
    renderToolbar: function (el, ctx) {
      var st = state(ctx);
      if (st.kind === 'env') envToolbar(el, ctx, st); else lightToolbar(el, ctx, st);
    },
    mountStage: function (canvas, transport, ctx) {
      var st = state(ctx);
      if (st.kind === 'env') envMount(canvas, ctx, st); else lightMount(canvas, ctx, st);
    },
    onBackendMessage: function (msg, ctx) {
      var st = ctx.env;
      if (!st) return;
      if (msg.kind === 'abTabHidden') { st.hidden = true; cancelRaf(st.raf); st.raf = 0; }
      if (msg.kind === 'abTabShown' && st.hidden) {
        st.hidden = false;
        if (st.info) { if (st.kind === 'env') envAnimate(ctx, st); else lightAnimate(ctx, st); }
      }
    },
    unmount: function (ctx) {
      var st = ctx.env;
      if (!st) return;
      cancelRaf(st.raf);
      st.raf = 0;
      clearTimeout(st.resizeTimer);
      st.resizeTimer = 0;
      st.images = null; st.cookie = null; st.scene = null; st.tintCanvas = null; st.litCanvas = null;
      st.ui = {};
    },
    onResize: function (ctx) {
      var st = ctx.env;
      if (!st || !st.info) return;
      if (st.kind === 'env') {
        /* Stretch the current images at once; render at the new size once the resizing settles. */
        envRender(ctx, st, true);
        clearTimeout(st.resizeTimer);
        st.resizeTimer = setTimeout(function () { st.resizeTimer = 0; if (ctx.alive()) envRender(ctx, st); }, RESIZE_SETTLE_MS);
      }
      else { st.scene = null; lightFrame(ctx, st, nowMs()); }
    },
    renderInspector: function (el, ctx) {
      var st = state(ctx);
      if (st.kind === 'env') envInspector(el, ctx, st); else lightInspector(el, ctx, st);
    },
    related: related,
    /* Pure pieces, for tests. */
    helpers: {envModel: envModel, fogAmount: fogAmount, grade: grade, renderEnvPixels: renderEnvPixels, envRows: envRows,
      ENV_GROUPS: ENV_GROUPS, decodeBase64: decodeBase64, sampleWrap: sampleWrap, flickerAt: flickerAt,
      hexToRgb: hexToRgb, fmt: fmt, tableNote: tableNote}
  };
  assetsWorkbench.registerStage('env', spec);
})();
