/* Asset Workbench stage: Material / Virtual Texture sandbox (Wave 2 Track 1).
   Owns the Workbench view for: material, image, decal. The backend half is src/backend/asset_stage_material.c
   (stage id "material": actions meta and channel). Contract: STAGE_CONTRACT.md of the assets-tab-redesign
   campaign.

   The center stage is a canvas the author handles directly: a flat tiled surface (drag pans the tile offset,
   the wheel zooms) or a lit box, sphere or proxy of the selected entity (drag orbits, Shift+drag slides the
   tiling across the surface, Alt+drag moves the light). Tiling follows the page's Tile every (ramp) setting
   with the atlas rectangle's aspect correction, and the glow follows Bloom mask. Changing either here writes
   it back to the page's Apply settings, so Apply and Place in map carry what the sandbox shows.

   Drawing is a small CPU renderer on a 2D canvas: textures are the backend's decoded channel PNGs (or the
   page's own preview for an atlas-only material), lighting is per pixel. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;

  /* Fallbacks used only when the page does not supply its mapping helpers (tests, other hosts). The page's
     AB_RAMP_* and AB_BLOOM_* values win whenever ctx.getMapping exists. */
  var RAMP_CONST = 426;
  var RAMP_RATES = [4, 16, 32, 64, 80, 128, 192, 256, 384, 512, 768, 1024];
  var RAMP_DEFAULT = 80;
  var BLOOM_DEFAULT = 100;
  var BLOOM_SLIDER_MAX = 300;
  var SURFACE_UNITS = 512;       /* world units across the flat surface at zoom 1 */
  var BOX_UNITS = 256;           /* edge of the preview box and diameter of the sphere */
  var ZOOM_MIN = 0.25, ZOOM_MAX = 8;
  var PIXELS_IDLE = 300000, PIXELS_DRAG = 90000;   /* CPU raster budget for the 3D surfaces */
  var CHANNEL_EDGE = 512;        /* decoded channel size asked of the backend */

  var SURFACES = [
    {id: 'tile', label: '2D Tile', title: 'Show the texture tiled on a flat surface'},
    {id: 'box', label: '3D Box', title: 'Wrap the texture on a lit box'},
    {id: 'sphere', label: '3D Sphere', title: 'Wrap the texture on a lit sphere'},
    {id: 'mesh', label: 'Selected Mesh', title: 'Wrap the texture on a proxy shaped like the selected entity'}
  ];
  var CHANNELS = [
    {id: 'lit', label: 'Lit'}, {id: 'albedo', label: 'Albedo'}, {id: 'normal', label: 'Normal'},
    {id: 'specular', label: 'Specular'}, {id: 'smoothness', label: 'Smoothness'}, {id: 'alpha', label: 'Alpha'},
    {id: 'emissive', label: 'Emissive'}
  ];
  var FACES = [
    {id: 'cross', label: 'Cross'}, {id: '0', label: '+X'}, {id: '1', label: '-X'},
    {id: '2', label: '+Y'}, {id: '3', label: '-Y'}, {id: '4', label: '+Z'}, {id: '5', label: '-Z'}
  ];

  /* ---- small helpers ---- */

  function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v; }
  function frac(v) { return v - Math.floor(v); }
  function round3(n) { return Math.round(n * 1000) / 1000; }
  function leaf(path) { path = String(path || ''); return path.slice(path.lastIndexOf('/') + 1); }
  function el(tag, attrs, text) {
    var e = document.createElement(tag);
    if (attrs) for (var k in attrs) if (Object.prototype.hasOwnProperty.call(attrs, k)) {
      var v = attrs[k];
      if (v === false || v === null || v === undefined) continue;
      if (k === 'className') e.className = v;
      else e.setAttribute(k, v === true ? '' : String(v));
    }
    if (text !== undefined) e.textContent = text;
    return e;
  }
  function on(ctx, target, type, fn, opts) {
    target.addEventListener(type, fn, opts);
    ctx.mat.listeners.push(function () { target.removeEventListener(type, fn, opts); });
  }
  function css(name) {
    try {
      if (typeof getComputedStyle !== 'function' || typeof document === 'undefined' || !document.documentElement) return '';
      return String(getComputedStyle(document.documentElement).getPropertyValue(name) || '').trim();
    } catch (e) { return ''; }
  }
  function makeCanvas(w, h) {
    var c = document.createElement('canvas');
    c.width = Math.max(1, w | 0); c.height = Math.max(1, h | 0);
    return c;
  }

  /* Tile periods (Nx, Ny) for a base rate, aspect-corrected by the atlas rectangle: the page's
     abRampPeriods, so the preview is exactly what Virtual Mapping writes. */
  function rampPeriods(rect, base) {
    if (!rect || !rect.w || !rect.h || rect.w === rect.h) return {x: base, y: base};
    return rect.w > rect.h ? {x: base, y: base * (rect.h / rect.w)} : {x: base * (rect.w / rect.h), y: base};
  }

  /* ---- textures: decoded pixels plus a canvas for patterns ---- */

  function texFromImageData(data, w, h) {
    return {w: w, h: h, data: data, canvas: null};
  }
  function texCanvas(tex) {
    if (!tex.canvas) {
      var c = makeCanvas(tex.w, tex.h), g = c.getContext && c.getContext('2d');
      if (g && g.createImageData) {
        var id = g.createImageData(tex.w, tex.h);
        id.data.set(tex.data);
        g.putImageData(id, 0, 0);
      }
      tex.canvas = c;
    }
    return tex.canvas;
  }
  /* Reads an <img> (decoded) into a texture. */
  function texFromImage(img) {
    var w = img.naturalWidth || img.width, h = img.naturalHeight || img.height;
    if (!w || !h) return null;
    var c = makeCanvas(w, h), g = c.getContext && c.getContext('2d');
    if (!g || !g.getImageData) return null;
    g.drawImage(img, 0, 0);
    var id = g.getImageData(0, 0, w, h);
    var tex = texFromImageData(id.data, w, h);
    tex.canvas = c;
    return tex;
  }
  /* Channel isolation on the client, for a single loaded image: albedo (opaque RGB), alpha (grey), emissive
     (a bright pass, as a stand-in when the asset has no bloom mask), smoothness (first channel, grey). */
  function isolate(tex, channel) {
    var n = tex.w * tex.h, src = tex.data, out = new Uint8ClampedArray(n * 4);
    for (var i = 0, p = 0; i < n; i++, p += 4) {
      var r = src[p], g = src[p + 1], b = src[p + 2], a = src[p + 3];
      if (channel === 'alpha') { out[p] = out[p + 1] = out[p + 2] = a; }
      else if (channel === 'smoothness') { out[p] = out[p + 1] = out[p + 2] = r; }
      else if (channel === 'emissive') {
        var l = (r * 0.299 + g * 0.587 + b * 0.114) / 255, k = clamp((l - 0.62) / 0.38, 0, 1);
        out[p] = r * k; out[p + 1] = g * k; out[p + 2] = b * k;
      } else { out[p] = r; out[p + 1] = g; out[p + 2] = b; }
      out[p + 3] = 255;
    }
    return texFromImageData(out, tex.w, tex.h);
  }
  /* Nearest texel of `tex` at tile coordinates (tu, tv), wrapping; writes r,g,b,a (0..255) into o. */
  function sample(tex, tu, tv, o) {
    var x = (frac(tu) * tex.w) | 0, y = (frac(tv) * tex.h) | 0;
    if (x >= tex.w) x = tex.w - 1;
    if (y >= tex.h) y = tex.h - 1;
    var p = (y * tex.w + x) * 4, d = tex.data;
    o[0] = d[p]; o[1] = d[p + 1]; o[2] = d[p + 2]; o[3] = d[p + 3];
  }

  /* ---- shading ---- */

  function normalize3(v) {
    var l = Math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) || 1;
    return [v[0] / l, v[1] / l, v[2] / l];
  }
  /* The light, in view space: upper left, in front; Alt+drag turns it. */
  function lightDir(st) {
    var y = st.lightYaw, p = st.lightPitch;
    return normalize3([Math.sin(y) * Math.cos(p), Math.sin(p), Math.cos(y) * Math.cos(p)]);
  }
  var tmpA = [0, 0, 0, 0], tmpN = [0, 0, 0, 0], tmpS = [0, 0, 0, 0], tmpG = [0, 0, 0, 0], tmpE = [0, 0, 0, 0];

  /* One shaded texel: albedo a (0..255), unit normal n, light l, half vector hv, specular and smoothness 0..1. */
  function shade(o, a, n, l, hv, spec, smooth) {
    var nl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
    var diff = nl > 0 ? nl : 0;
    var nh = n[0] * hv[0] + n[1] * hv[1] + n[2] * hv[2];
    var power = 2 + smooth * 126;
    var sp = nh > 0 && diff > 0 ? spec * Math.pow(nh, power) * (power + 8) / 40 : 0;
    var k = 0.2 + 0.8 * diff;
    o[0] = a[0] * k + sp * 255; o[1] = a[1] * k + sp * 255; o[2] = a[2] * k + sp * 255;
  }

  /* ---- the stage state ---- */

  function mapping(ctx) {
    var m = ctx.getMapping ? ctx.getMapping() : null;
    m = m || {};
    return {
      carrier: m.carrier || '',
      ramp: m.ramp === undefined ? RAMP_DEFAULT : m.ramp,
      bloom: m.bloom === undefined ? BLOOM_DEFAULT : m.bloom,
      rect: m.rect || null,
      rates: Array.isArray(m.rates) && m.rates.length ? m.rates : RAMP_RATES,
      rampConst: m.rampConst || RAMP_CONST,
      rampDefault: m.rampDefault || RAMP_DEFAULT,
      bloomDefault: m.bloomDefault === undefined ? BLOOM_DEFAULT : m.bloomDefault,
      canApply: m.canApply === true,
      hooked: !!ctx.getMapping
    };
  }
  /* The tile period and bloom the sandbox previews for the current Apply settings. */
  function previewRate(st, map) {
    if (typeof st.rate === 'number') return st.rate;
    if (map.ramp === 'none') return map.rampConst;
    if (map.ramp === 'keep' || typeof map.ramp !== 'number') return map.rampDefault;
    return map.ramp;
  }
  function previewBloom(st, map) {
    if (typeof st.bloom === 'number') return st.bloom;
    if (map.bloom === 'none') return 0;
    return typeof map.bloom === 'number' ? map.bloom : map.bloomDefault;
  }
  function rectOf(ctx) {
    var st = ctx.mat, map = mapping(ctx);
    return map.rect || (st.meta && st.meta.rect) || st.rect || null;
  }

  function isMaterial(ctx) { return ctx.type === 'material'; }
  /* Which channels the selection can show; Lit and Albedo always. */
  function channelAvailable(ctx, id) {
    var st = ctx.mat, meta = st.meta;
    if (id === 'lit' || id === 'albedo' || id === 'alpha') return true;
    if (id === 'emissive') return true;   /* a bloom mask, or the simulated bright pass */
    if (!meta || !Array.isArray(meta.channels)) return false;
    return meta.channels.some(function (c) { return c.channel === id; });
  }
  function channelEntry(ctx, id) {
    var meta = ctx.mat.meta;
    if (!meta || !Array.isArray(meta.channels)) return null;
    for (var i = 0; i < meta.channels.length; i++) if (meta.channels[i].channel === id) return meta.channels[i];
    return null;
  }

  /* ---- loading channel textures ---- */

  function loadUri(ctx, uri, done) {
    if (typeof Image === 'undefined') return;
    var img = new Image();
    img.onload = function () {
      if (!ctx.alive() || !ctx.mat) return;
      var tex = null;
      try { tex = texFromImage(img); } catch (e) { tex = null; }
      done(tex);
    };
    img.onerror = function () { if (ctx.alive() && ctx.mat) done(null); };
    img.src = uri;
  }

  /* Ask the backend for one channel (once); cb is told when its texture is ready. */
  function requestChannel(ctx, channel) {
    var st = ctx.mat;
    if (!st || st.tex[channel] || st.pending[channel] || st.failed[channel]) return;
    var args = {channel: channel, max: CHANNEL_EDGE};
    if (st.meta && st.meta.cube && channel === 'full') {
      args.face = st.face === 'cross' ? 'cross' : parseInt(st.face, 10);
    }
    if (ctx.type === 'decal' && channel !== 'full') {
      var sib = channelEntry(ctx, channel);
      if (!sib) { st.failed[channel] = 'This decal has no ' + channel + ' map.'; return; }
      args.image = sib.image;
    } else if (ctx.type === 'image' && channel !== 'full') {
      return;   /* a single image isolates its channels on the client */
    }
    st.pending[channel] = true;
    ctx.request('inspect', {action: 'channel', args: args}, function (res) {
      if (!ctx.mat) return;
      delete st.pending[channel];
      if (!res.ok || !res.data || !res.data.uri) {
        st.failed[channel] = res.error || 'This channel could not be decoded.';
        st.derived = {};
        refresh(ctx);
        return;
      }
      st.info[channel] = res.data;
      loadUri(ctx, res.data.uri, function (tex) {
        if (!tex) { st.failed[channel] = 'This channel could not be decoded.'; refresh(ctx); return; }
        st.tex[channel] = tex;
        st.derived = {};
        refresh(ctx);
      });
    });
  }

  /* The albedo source: the decoded channel, else the page's preview (atlas-only materials and VTs). */
  function albedoTex(ctx) {
    var st = ctx.mat;
    return st.tex.full || st.tex.preview || null;
  }
  function derived(ctx, key, make) {
    var st = ctx.mat;
    if (!st.derived[key]) st.derived[key] = make();
    return st.derived[key];
  }
  /* The texture a channel view shows (null while it loads). */
  function channelTex(ctx, channel) {
    var st = ctx.mat, base = albedoTex(ctx);
    if (!base) return null;
    if (channel === 'albedo') return derived(ctx, 'albedo', function () { return isolate(base, 'albedo'); });
    if (channel === 'alpha') {
      if (isMaterial(ctx) && channelEntry(ctx, 'alpha')) {
        requestChannel(ctx, 'alpha');
        return st.tex.alpha || null;
      }
      return derived(ctx, 'alpha', function () { return isolate(base, 'alpha'); });
    }
    if (channel === 'emissive') return emissiveTex(ctx);
    if (channel === 'lit') return litTex(ctx);
    /* normal, specular, smoothness: decoded maps */
    if (!channelAvailable(ctx, channel)) return null;
    requestChannel(ctx, channel);
    return st.tex[channel] || null;
  }
  /* The glow source: a bloom mask times the albedo, or a bright pass of the albedo. */
  function emissiveTex(ctx) {
    var st = ctx.mat, base = albedoTex(ctx);
    if (!base) return null;
    if (channelEntry(ctx, 'emissive')) {
      requestChannel(ctx, 'emissive');
      var mask = st.tex.emissive;
      if (!mask) return null;
      return derived(ctx, 'emissive', function () {
        var out = new Uint8ClampedArray(base.w * base.h * 4);
        for (var y = 0; y < base.h; y++) for (var x = 0; x < base.w; x++) {
          var p = (y * base.w + x) * 4;
          sample(mask, (x + 0.5) / base.w, (y + 0.5) / base.h, tmpE);
          var k = (tmpE[0] * 0.299 + tmpE[1] * 0.587 + tmpE[2] * 0.114) / 255;
          out[p] = base.data[p] * k; out[p + 1] = base.data[p + 1] * k; out[p + 2] = base.data[p + 2] * k; out[p + 3] = 255;
        }
        return texFromImageData(out, base.w, base.h);
      });
    }
    return derived(ctx, 'emissive', function () { return isolate(base, 'emissive'); });
  }
  /* The flat surface's lit texture: normal, specular and smoothness maps under the sandbox light. */
  function litTex(ctx) {
    var st = ctx.mat, base = albedoTex(ctx);
    if (!base) return null;
    var maps = litMaps(ctx);
    var l = lightDir(st), hv = normalize3([l[0], l[1], l[2] + 1]);
    var key = 'lit:' + round3(st.lightYaw) + ':' + round3(st.lightPitch) + ':' + (maps.normal ? 1 : 0) + (maps.spec ? 1 : 0) + (maps.smooth ? 1 : 0);
    return derived(ctx, key, function () {
      var w = base.w, h = base.h, out = new Uint8ClampedArray(w * h * 4), n = [0, 0, 1], o = [0, 0, 0];
      var useAlpha = transparent(ctx);
      for (var y = 0; y < h; y++) for (var x = 0; x < w; x++) {
        var p = (y * w + x) * 4, u = (x + 0.5) / w, v = (y + 0.5) / h;
        tmpA[0] = base.data[p]; tmpA[1] = base.data[p + 1]; tmpA[2] = base.data[p + 2];
        if (maps.normal) {
          sample(maps.normal, u, v, tmpN);
          n = normalize3([tmpN[0] / 127.5 - 1, 1 - tmpN[1] / 127.5, tmpN[2] / 127.5 - 1]);
        }
        var spec = 0.06, smooth = 0.3;
        if (maps.spec) { sample(maps.spec, u, v, tmpS); spec = (tmpS[0] * 0.299 + tmpS[1] * 0.587 + tmpS[2] * 0.114) / 255; }
        if (maps.smooth) { sample(maps.smooth, u, v, tmpG); smooth = tmpG[0] / 255; }
        shade(o, tmpA, n, l, hv, spec, smooth);
        out[p] = o[0]; out[p + 1] = o[1]; out[p + 2] = o[2]; out[p + 3] = useAlpha ? base.data[p + 3] : 255;
      }
      return texFromImageData(out, w, h);
    });
  }
  /* The maps lighting uses, requested on demand. */
  function litMaps(ctx) {
    var st = ctx.mat, out = {normal: null, spec: null, smooth: null};
    if (ctx.type === 'image') return out;
    if (channelEntry(ctx, 'normal')) { requestChannel(ctx, 'normal'); out.normal = st.tex.normal || null; }
    if (channelEntry(ctx, 'specular')) { requestChannel(ctx, 'specular'); out.spec = st.tex.specular || null; }
    if (channelEntry(ctx, 'smoothness')) { requestChannel(ctx, 'smoothness'); out.smooth = st.tex.smoothness || null; }
    return out;
  }
  /* Alpha shows through where the asset is meant to be see-through: images, decals, translucent materials. */
  function transparent(ctx) {
    if (ctx.type !== 'material') return true;
    var meta = ctx.mat.meta;
    return !!(meta && meta.flags && meta.flags.translucent);
  }

  /* ---- drawing ---- */

  function refresh(ctx) {
    if (!ctx.mat) return;
    schedule(ctx);
    updateStatus(ctx);
    updateToolbar(ctx);
  }
  function schedule(ctx) {
    var st = ctx.mat;
    if (!st || st.frame) return;
    var run = function () { if (ctx.mat) { ctx.mat.frame = 0; draw(ctx); } };
    if (typeof requestAnimationFrame === 'function') st.frame = requestAnimationFrame(run);
    else { st.frame = -1; run(); }
  }

  function sizeCanvas(ctx, budget) {
    var st = ctx.mat, c = st.canvas, box = st.stage;
    var rect = box.getBoundingClientRect ? box.getBoundingClientRect() : {width: 0, height: 0};
    var cw = rect.width || c.clientWidth || 0, ch = rect.height || c.clientHeight || 0;
    if (cw < 2 || ch < 2) return false;
    var dpr = Math.min((typeof window !== 'undefined' && window.devicePixelRatio) || 1, 2);
    var w = Math.round(cw * dpr), h = Math.round(ch * dpr);
    if (budget && w * h > budget) { var s = Math.sqrt(budget / (w * h)); w = Math.max(1, Math.round(w * s)); h = Math.max(1, Math.round(h * s)); }
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
    st.cssW = cw; st.cssH = ch;
    return true;
  }

  function draw(ctx) {
    var st = ctx.mat;
    if (st.movie) return;
    st.draws++;
    var base = albedoTex(ctx);
    var tex = base ? channelTex(ctx, st.channel) : null;
    if (!base) setNote(ctx, st.loadError ? 'No picture' : 'Loading the texture...', st.loadError || '');
    else if (!tex && st.failed[st.channel]) setNote(ctx, 'No ' + st.channel + ' view', st.failed[st.channel]);
    else if (!tex) setNote(ctx, 'Decoding the ' + st.channel + ' map...', '');
    else st.note.hidden = true;
    var budget = st.surface === 'tile' ? 0 : (st.dragging ? PIXELS_DRAG : PIXELS_IDLE);
    if (!sizeCanvas(ctx, budget) || !st.g) return;
    var c = st.canvas, g = st.g;
    g.setTransform(1, 0, 0, 1, 0, 0);
    g.clearRect(0, 0, c.width, c.height);
    if (!tex) return;
    var glow = !(ctx.localFile && st.surface === 'tile' && !st.grid) && glowStrength(ctx) > 0 && st.channel !== 'emissive' ? emissiveTex(ctx) : null;
    if (st.surface === 'tile') drawTile(ctx, g, tex, glow);
    else draw3d(ctx, g, tex, glow);
  }
  function setNote(ctx, title, text) {
    var st = ctx.mat;
    st.noteTitle.textContent = title;
    st.noteText.textContent = text;
    st.note.hidden = false;
  }
  function glowStrength(ctx) {
    var st = ctx.mat, b = previewBloom(st, mapping(ctx));
    return clamp(b / 100, 0, 3);
  }

  /* The flat surface: a repeating pattern scaled to one tile per period, offset by the UV slide. */
  function tileGeometry(ctx) {
    var st = ctx.mat, c = st.canvas, map = mapping(ctx);
    var per = rampPeriods(rectOf(ctx), previewRate(st, map));
    if (ctx.localFile && !st.grid && albedoTex(ctx)) {
      var t = albedoTex(ctx), scale = Math.min(c.width / t.w, c.height / t.h) * st.zoom;
      return {tw:t.w * scale, th:t.h * scale};
    }
    var pxPerUnit = c.width / (SURFACE_UNITS / st.zoom);
    return {tw: per.x * pxPerUnit, th: per.y * pxPerUnit, per: per, pxPerUnit: pxPerUnit};
  }
  function drawTile(ctx, g, tex, glow) {
    var st = ctx.mat, c = st.canvas, geo = tileGeometry(ctx);
    var ox = c.width / 2 - st.uv.u * geo.tw, oy = c.height / 2 - st.uv.v * geo.th;
    if (ctx.localFile && !st.grid) {
      g.drawImage(texCanvas(tex), ox - geo.tw / 2, oy - geo.th / 2, geo.tw, geo.th);
      return;
    }
    fillPattern(g, texCanvas(tex), tex, geo, ox, oy, c.width, c.height, st.channel === 'lit' && nearest(ctx));
    if (glow && st.channel !== 'emissive') {
      var gc = st.glowCanvas || (st.glowCanvas = makeCanvas(c.width, c.height));
      if (gc.width !== c.width || gc.height !== c.height) { gc.width = c.width; gc.height = c.height; }
      var gg = gc.getContext('2d');
      if (gg) {
        gg.setTransform(1, 0, 0, 1, 0, 0);
        gg.clearRect(0, 0, gc.width, gc.height);
        fillPattern(gg, texCanvas(glow), glow, geo, ox, oy, gc.width, gc.height, false);
        compositeGlow(ctx, g, gc);
      }
    }
    if (st.grid) drawGrid(ctx, g, geo, ox, oy);
  }
  function nearest(ctx) { return /\$nearest/i.test(ctx.path) || /\$nearest/i.test((ctx.mat.info.full || {}).image || ''); }
  function fillPattern(g, canvas, tex, geo, ox, oy, w, h, pixelated) {
    var pat = g.createPattern ? g.createPattern(canvas, 'repeat') : null;
    if (!pat) return;
    g.save();
    if ('imageSmoothingEnabled' in g) g.imageSmoothingEnabled = !pixelated;
    var sx = geo.tw / tex.w, sy = geo.th / tex.h;
    g.translate(ox, oy);
    g.scale(sx, sy);
    g.fillStyle = pat;
    g.fillRect(-ox / sx, -oy / sy, w / sx, h / sy);
    g.restore();
  }
  function compositeGlow(ctx, g, gc) {
    var s = glowStrength(ctx), r = Math.max(2, Math.round(Math.min(gc.width, gc.height) / 60));
    g.save();
    g.globalCompositeOperation = 'lighter';
    g.globalAlpha = clamp(s * 0.55, 0, 1);
    if ('filter' in g) g.filter = 'blur(' + (r * 3) + 'px)';
    g.drawImage(gc, 0, 0);
    g.globalAlpha = clamp(s * 0.45, 0, 1);
    if ('filter' in g) g.filter = 'blur(' + r + 'px)';
    g.drawImage(gc, 0, 0);
    g.restore();
  }
  function drawGrid(ctx, g, geo, ox, oy) {
    var c = ctx.mat.canvas, color = css('--accent');
    if (!color || geo.tw < 4 || geo.th < 4) return;
    g.save();
    g.strokeStyle = color;
    g.globalAlpha = 0.7;
    g.lineWidth = 1;
    g.beginPath();
    for (var x = ox - Math.ceil(ox / geo.tw) * geo.tw; x <= c.width; x += geo.tw) { g.moveTo(Math.round(x) + 0.5, 0); g.lineTo(Math.round(x) + 0.5, c.height); }
    for (var y = oy - Math.ceil(oy / geo.th) * geo.th; y <= c.height; y += geo.th) { g.moveTo(0, Math.round(y) + 0.5); g.lineTo(c.width, Math.round(y) + 0.5); }
    g.stroke();
    g.restore();
  }

  /* The proxy for the selected entity: a wall for volumes and triggers, a slab for movers and platforms, a
     block for everything else. Half extents in box units (1 = BOX_UNITS / 2). */
  function proxyExtents(target) {
    var cls = (target && target.className) || '';
    if (/Volume|Trigger|Blocking/i.test(cls)) return [1.6, 1.0, 0.12];
    if (/Mover|Platform|Lift|Door/i.test(cls)) return [1.6, 0.18, 1.2];
    return [1, 1, 1];
  }
  /* Rotation from object space to view space: yaw about Y, then pitch about X. Returns its 3x3 rows. */
  function viewMatrix(st) {
    var cy = Math.cos(st.yaw), sy = Math.sin(st.yaw), cp = Math.cos(st.pitch), sp = Math.sin(st.pitch);
    return [[cy, 0, sy], [sp * sy, cp, -sp * cy], [-cp * sy, sp, cp * cy]];
  }
  function mulT(m, v) {   /* m^T v: view space -> object space */
    return [m[0][0] * v[0] + m[1][0] * v[1] + m[2][0] * v[2],
            m[0][1] * v[0] + m[1][1] * v[1] + m[2][1] * v[2],
            m[0][2] * v[0] + m[1][2] * v[1] + m[2][2] * v[2]];
  }

  /* The 3D surfaces, ray cast per pixel. The texture runs across each face (or, on the sphere, the three
     axis projections blended) in world units, divided by the tile period, plus the UV slide. */
  function draw3d(ctx, g, tex, glow) {
    var st = ctx.mat, c = st.canvas, w = c.width, h = c.height, map = mapping(ctx);
    var per = rampPeriods(rectOf(ctx), previewRate(st, map));
    var su = (BOX_UNITS / 2) / per.x, sv = (BOX_UNITS / 2) / per.y, u0 = st.uv.u, v0 = st.uv.v;
    var mx = viewMatrix(st);
    var dist = 4.4 / st.zoom, focal = 2.2;
    var eye = mulT(mx, [0, 0, dist]), ex = eye[0], ey = eye[1], ez = eye[2];
    var lit = st.channel === 'lit';
    var l = mulT(mx, lightDir(st)), lx = l[0], ly = l[1], lz = l[2];
    var maps = lit ? litMaps(ctx) : {};
    var albedo = lit ? albedoTex(ctx) : tex;
    var useAlpha = lit && transparent(ctx);
    var sphere = st.surface === 'sphere';
    var ext = st.surface === 'mesh' ? proxyExtents(ctx.getTarget()) : [1, 1, 1];
    var img = g.createImageData(w, h), out = img.data;
    var glowData = glow ? new Uint8ClampedArray(w * h * 4) : null;
    var s = Math.min(w, h) / 2, o = [0, 0, 0], a = [0, 0, 0, 0], e = [0, 0, 0, 0], nn = [0, 0, 1], hv = [0, 0, 1];
    /* Ray direction (before normalizing) = col0 * x + col1 * y + col2 * -focal, columns of m^T. */
    var c0x = mx[0][0], c0y = mx[0][1], c0z = mx[0][2], c1x = mx[1][0], c1y = mx[1][1], c1z = mx[1][2];
    var fx = -focal * mx[2][0], fy = -focal * mx[2][1], fz = -focal * mx[2][2];
    var weights = [0, 0, 0], us = [0, 0, 0], vs = [0, 0, 0];
    for (var py = 0; py < h; py++) {
      var yv = -(py + 0.5 - h / 2) / s;
      for (var px = 0; px < w; px++) {
        var xv = (px + 0.5 - w / 2) / s;
        var dx = c0x * xv + c1x * yv + fx, dy = c0y * xv + c1y * yv + fy, dz = c0z * xv + c1z * yv + fz;
        var dl = Math.sqrt(dx * dx + dy * dy + dz * dz);
        dx /= dl; dy /= dl; dz /= dl;
        var t, nx, ny, nz, hx, hy, hz;
        if (sphere) {
          var b = ex * dx + ey * dy + ez * dz, disc = b * b - (ex * ex + ey * ey + ez * ez - 1);
          if (disc < 0) continue;
          t = -b - Math.sqrt(disc);
          if (t <= 0) continue;
          hx = ex + dx * t; hy = ey + dy * t; hz = ez + dz * t;
          nx = hx; ny = hy; nz = hz;
        } else {
          var i0 = 1 / dx, i1 = 1 / dy, i2 = 1 / dz;
          var ax0 = (-ext[0] - ex) * i0, bx0 = (ext[0] - ex) * i0;
          var ay0 = (-ext[1] - ey) * i1, by0 = (ext[1] - ey) * i1;
          var az0 = (-ext[2] - ez) * i2, bz0 = (ext[2] - ez) * i2;
          var nX = ax0 < bx0 ? ax0 : bx0, fX = ax0 < bx0 ? bx0 : ax0;
          var nY = ay0 < by0 ? ay0 : by0, fY = ay0 < by0 ? by0 : ay0;
          var nZ = az0 < bz0 ? az0 : bz0, fZ = az0 < bz0 ? bz0 : az0;
          var tmin = nX, axis = 0;
          if (nY > tmin) { tmin = nY; axis = 1; }
          if (nZ > tmin) { tmin = nZ; axis = 2; }
          var tmax = fX < fY ? fX : fY;
          if (fZ < tmax) tmax = fZ;
          if (tmax < tmin || tmin <= 0) continue;
          t = tmin;
          hx = ex + dx * t; hy = ey + dy * t; hz = ez + dz * t;
          nx = axis === 0 ? (dx > 0 ? -1 : 1) : 0;
          ny = axis === 1 ? (dy > 0 ? -1 : 1) : 0;
          nz = axis === 2 ? (dz > 0 ? -1 : 1) : 0;
        }
        /* Texture coordinates per axis projection; the box uses its face's, the sphere blends all three. */
        var ax = nx < 0 ? -nx : nx, ay = ny < 0 ? -ny : ny, az = nz < 0 ? -nz : nz;
        var dom = ax >= ay && ax >= az ? 0 : ay >= az ? 1 : 2;
        if (sphere) {
          weights[0] = ax * ax * ax * ax; weights[1] = ay * ay * ay * ay; weights[2] = az * az * az * az;
          var ws = weights[0] + weights[1] + weights[2];
          weights[0] /= ws; weights[1] /= ws; weights[2] /= ws;
        } else {
          weights[0] = dom === 0 ? 1 : 0; weights[1] = dom === 1 ? 1 : 0; weights[2] = dom === 2 ? 1 : 0;
        }
        us[0] = hz * (nx >= 0 ? -1 : 1) * su + u0; vs[0] = -hy * sv + v0;
        us[1] = hx * su + u0;                     vs[1] = hz * (ny >= 0 ? 1 : -1) * sv + v0;
        us[2] = hx * (nz >= 0 ? 1 : -1) * su + u0; vs[2] = -hy * sv + v0;
        var r = 0, gg = 0, bb = 0, aa = 0, er = 0, eg = 0, eb = 0;
        for (var q = 0; q < 3; q++) {
          var wq = weights[q];
          if (wq < 0.02) continue;
          sample(albedo, us[q], vs[q], a);
          r += a[0] * wq; gg += a[1] * wq; bb += a[2] * wq; aa += a[3] * wq;
          if (glowData) { sample(glow, us[q], vs[q], e); er += e[0] * wq; eg += e[1] * wq; eb += e[2] * wq; }
        }
        var p = (py * w + px) * 4, tu = us[dom], tv = vs[dom];
        if (lit) {
          var spec = 0.06, smooth = 0.3;
          nn[0] = nx; nn[1] = ny; nn[2] = nz;
          if (maps.normal && !sphere) {
            sample(maps.normal, tu, tv, tmpN);
            var mxn = tmpN[0] / 127.5 - 1, myn = 1 - tmpN[1] / 127.5, mzn = tmpN[2] / 127.5 - 1;
            /* The face's tangent frame: where u and v grow, in object space. */
            var tX = 0, tY = 0, tZ = 0, bX = 0, bY = 0, bZ = 0;
            if (dom === 0) { tZ = nx >= 0 ? -1 : 1; bY = 1; }
            else if (dom === 1) { tX = 1; bZ = ny >= 0 ? -1 : 1; }
            else { tX = nz >= 0 ? 1 : -1; bY = 1; }
            var qx = tX * mxn + bX * myn + nx * mzn, qy = tY * mxn + bY * myn + ny * mzn, qz = tZ * mxn + bZ * myn + nz * mzn;
            var ql = Math.sqrt(qx * qx + qy * qy + qz * qz) || 1;
            nn[0] = qx / ql; nn[1] = qy / ql; nn[2] = qz / ql;
          }
          if (maps.spec) { sample(maps.spec, tu, tv, tmpS); spec = (tmpS[0] * 0.299 + tmpS[1] * 0.587 + tmpS[2] * 0.114) / 255; }
          if (maps.smooth) { sample(maps.smooth, tu, tv, tmpG); smooth = tmpG[0] / 255; }
          var hX = lx - dx, hY = ly - dy, hZ = lz - dz, hl = Math.sqrt(hX * hX + hY * hY + hZ * hZ) || 1;
          hv[0] = hX / hl; hv[1] = hY / hl; hv[2] = hZ / hl;
          tmpA[0] = r; tmpA[1] = gg; tmpA[2] = bb;
          shade(o, tmpA, nn, l, hv, spec, smooth);
          out[p] = o[0]; out[p + 1] = o[1]; out[p + 2] = o[2];
          out[p + 3] = useAlpha ? aa : 255;
        } else {
          /* A channel view keeps a little shape shading so the surface still reads as 3D. */
          var ndl = nx * lx + ny * ly + nz * lz, k2 = 0.72 + 0.28 * (ndl > 0 ? ndl : 0);
          out[p] = r * k2; out[p + 1] = gg * k2; out[p + 2] = bb * k2; out[p + 3] = 255;
        }
        if (glowData) { glowData[p] = er; glowData[p + 1] = eg; glowData[p + 2] = eb; glowData[p + 3] = 255; }
      }
    }
    g.putImageData(img, 0, 0);
    if (glowData) {
      var gc = st.glowCanvas || (st.glowCanvas = makeCanvas(w, h));
      if (gc.width !== w || gc.height !== h) { gc.width = w; gc.height = h; }
      var g2 = gc.getContext && gc.getContext('2d');
      if (g2) {
        var gi = g2.createImageData(w, h);
        gi.data.set(glowData);
        g2.putImageData(gi, 0, 0);
        compositeGlow(ctx, g, gc);
      }
    }
  }

  /* ---- status, toolbar, interaction ---- */

  function surfaceLabel(id) { for (var i = 0; i < SURFACES.length; i++) if (SURFACES[i].id === id) return SURFACES[i].label; return id; }
  function dimsText(ctx) {
    var st = ctx.mat, meta = st.meta || {}, rect = rectOf(ctx);
    if (meta.width && meta.height) return meta.width + ' x ' + meta.height;
    if (rect) return rect.w + ' x ' + rect.h;
    var info = st.info.full;
    if (info && info.srcWidth) return info.srcWidth + ' x ' + info.srcHeight;
    var t = albedoTex(ctx);
    return t ? t.w + ' x ' + t.h : '';
  }
  function rateText(ctx) {
    var st = ctx.mat, map = mapping(ctx), per = rampPeriods(rectOf(ctx), previewRate(st, map));
    return per.x === per.y ? 'every ' + round3(per.x) + ' units' : 'every ' + round3(per.x) + ' x ' + round3(per.y) + ' units';
  }
  function uvText(st) { return round3(st.uv.u).toFixed(2) + ', ' + round3(st.uv.v).toFixed(2); }
  function updateStatus(ctx) {
    var st = ctx.mat;
    if (!st || !st.canvas) return;
    var parts = [], dims = dimsText(ctx);
    if (dims) parts.push(dims);
    parts.push('Tile ' + rateText(ctx));
    parts.push('Bloom ' + round3(previewBloom(st, mapping(ctx))));
    parts.push('UV ' + uvText(st));
    st.canvas.setAttribute('aria-description', ctx.localFile ? dims : parts.join(', '));
    if (st.uvOut) st.uvOut.textContent = uvText(st);
  }
  function updateToolbar(ctx) {
    var st = ctx.mat;
    if (!st || !st.ui) return;
    var target = ctx.getTarget();
    st.ui.surfaces.forEach(function (b) {
      var id = b.getAttribute('data-ab-material-surface');
      b.setAttribute('aria-pressed', String(id === st.surface));
      if (id === 'mesh') {
        b.disabled = b.hidden = !target;
        b.setAttribute('title', target ? 'Wrap the texture on a proxy shaped like ' + target.name
          : 'Select an entity on the Entities tab to preview it here');
      }
    });
    if (st.ui.channel) {
      var opts = st.ui.channel.options || [];
      for (var i = 0; i < opts.length; i++) opts[i].disabled = !channelAvailable(ctx, opts[i].value);
      st.ui.channel.value = st.channel;
    }
    if (st.ui.face) {
      st.ui.face.hidden = !(st.meta && st.meta.cube);
      st.ui.face.value = st.face;
    }
    if (st.ui.grid) {
      st.ui.grid.setAttribute('aria-pressed', String(st.grid));
      st.ui.grid.disabled = st.surface !== 'tile';
    }
    if (st.canvas) st.canvas.setAttribute('aria-label', canvasLabel(st));
  }
  function canvasLabel(st) {
    return st.surface === 'tile'
      ? 'Tiled texture preview. Drag to slide the tiling, use the mouse wheel to zoom, arrow keys to slide, plus and minus to zoom.'
      : 'Texture on a 3D ' + surfaceLabel(st.surface) + '. Drag to turn it, Shift and drag to slide the tiling, Alt and drag to move the light, use the mouse wheel to zoom.';
  }
  function pref(ctx, key, def) { return ctx && typeof ctx.getPref === 'function' ? ctx.getPref(key, def) : def; }
  function savePref(ctx, key, val) { if (ctx && typeof ctx.setPref === 'function') ctx.setPref(key, val); }
  function prefKey(ctx, name) { return 'material.' + (ctx && ctx.type ? ctx.type : 'material') + '.' + name; }
  function validSurface(id) { return SURFACES.some(function (s) { return s.id === id; }); }

  function setSurface(ctx, id) {
    var st = ctx.mat;
    if (id === 'mesh' && !ctx.getTarget()) return;
    st.surface = id;
    savePref(ctx, prefKey(ctx, 'surface'), id);
    pushState(ctx);
    refresh(ctx);
  }
  function setChannel(ctx, id) {
    var st = ctx.mat;
    if (!channelAvailable(ctx, id)) return;
    st.channel = id;
    pushState(ctx);
    refresh(ctx);
  }
  function setFace(ctx, id) {
    var st = ctx.mat;
    if (!FACES.some(function (f) { return f.id === id; })) return;
    if (st.face === id) return;
    st.face = id;
    delete st.tex.full;
    delete st.failed.full;
    delete st.pending.full;
    st.derived = {};
    requestChannel(ctx, 'full');
    refresh(ctx);
  }
  function resetView(ctx) {
    var st = ctx.mat;
    st.zoom = 1; st.uv = {u: 0, v: 0}; st.yaw = 0.62; st.pitch = 0.42;
    st.lightYaw = -0.55; st.lightPitch = 0.62; st.derived = {};
    pushState(ctx);
    refresh(ctx);
  }
  /* The sandbox's settings into the page's Apply state. ramp and bloom are what Virtual Mapping writes; the
     rest is the sandbox's own view, kept with them so the footer and the carriers can read one object. */
  function pushState(ctx, extra) {
    var st = ctx.mat, patch = {surface: st.surface, channel: st.channel, uvOffset: {u: round3(st.uv.u), v: round3(st.uv.v)}};
    if (extra) for (var k in extra) if (Object.prototype.hasOwnProperty.call(extra, k)) patch[k] = extra[k];
    ctx.setApplyState(patch);
  }
  function slideUv(st, du, dv) {
    if (st.localFile && st.surface === 'tile' && !st.grid) {
      st.uv.u = clamp(st.uv.u + du, -0.5, 0.5);
      st.uv.v = clamp(st.uv.v + dv, -0.5, 0.5);
      return;
    }
    st.uv.u = frac(st.uv.u + du);
    st.uv.v = frac(st.uv.v + dv);
  }
  /* Pixels of drag to tile units on the current surface. */
  function dragToUv(ctx, dx, dy) {
    var st = ctx.mat, dpr = st.cssW ? st.canvas.width / st.cssW : 1;
    if (st.surface === 'tile') {
      var geo = tileGeometry(ctx);
      return {u: -dx * dpr / geo.tw, v: -dy * dpr / geo.th};
    }
    var map = mapping(ctx), per = rampPeriods(rectOf(ctx), previewRate(st, map));
    var s = Math.min(st.canvas.width, st.canvas.height) / 2;
    var unitsPerPx = (BOX_UNITS / 2) * (4.4 / st.zoom) / 2.2 / s * dpr;
    return {u: -dx * unitsPerPx / per.x, v: -dy * unitsPerPx / per.y};
  }

  function bindCanvas(ctx) {
    var st = ctx.mat, c = st.canvas, drag = null;
    on(ctx, c, 'pointerdown', function (e) {
      if (e.button !== 0 && e.button !== 2) return;
      var mode = st.surface === 'tile' || e.shiftKey ? 'slide' : (e.altKey || e.button === 2) ? 'light' : 'orbit';
      drag = {id: e.pointerId, x: e.clientX, y: e.clientY, mode: mode};
      st.dragging = true;
      if (c.setPointerCapture) try { c.setPointerCapture(e.pointerId); } catch (ignore) {}
      if (c.focus) c.focus();
      if (e.preventDefault) e.preventDefault();
    });
    on(ctx, c, 'pointermove', function (e) {
      if (!drag || drag.id !== e.pointerId) return;
      var dx = e.clientX - drag.x, dy = e.clientY - drag.y;
      drag.x = e.clientX; drag.y = e.clientY;
      if (drag.mode === 'slide') { var d = dragToUv(ctx, dx, dy); slideUv(st, d.u, d.v); }
      else if (drag.mode === 'light') {
        st.lightYaw += dx * 0.01; st.lightPitch = clamp(st.lightPitch - dy * 0.01, -1.4, 1.4); st.derived = {};
      } else { st.yaw += dx * 0.01; st.pitch = clamp(st.pitch + dy * 0.01, -1.45, 1.45); }
      refresh(ctx);
    });
    function end(e) {
      if (!drag || drag.id !== e.pointerId) return;
      var was = drag.mode;
      drag = null;
      st.dragging = false;
      if (c.releasePointerCapture) try { c.releasePointerCapture(e.pointerId); } catch (ignore) {}
      if (was === 'slide') pushState(ctx);
      refresh(ctx);
    }
    on(ctx, c, 'pointerup', end);
    on(ctx, c, 'pointercancel', end);
    on(ctx, c, 'contextmenu', function (e) { if (e.preventDefault) e.preventDefault(); });
    on(ctx, c, 'wheel', function (e) {
      st.zoom = clamp(st.zoom * Math.exp(-(e.deltaY || 0) * 0.0015), ZOOM_MIN, ZOOM_MAX);
      refresh(ctx);
      if (e.preventDefault) e.preventDefault();
    }, {passive: false});
    on(ctx, c, 'dblclick', function (e) { resetView(ctx); if (e.preventDefault) e.preventDefault(); });
    on(ctx, c, 'keydown', function (e) {
      var step = 0.05, handled = true, slide = st.surface === 'tile' || e.shiftKey;
      if (e.key === 'ArrowLeft') { if (slide) slideUv(st, -step, 0); else st.yaw -= 0.1; }
      else if (e.key === 'ArrowRight') { if (slide) slideUv(st, step, 0); else st.yaw += 0.1; }
      else if (e.key === 'ArrowUp') { if (slide) slideUv(st, 0, -step); else st.pitch = clamp(st.pitch - 0.1, -1.45, 1.45); }
      else if (e.key === 'ArrowDown') { if (slide) slideUv(st, 0, step); else st.pitch = clamp(st.pitch + 0.1, -1.45, 1.45); }
      else if (e.key === '+' || e.key === '=') st.zoom = clamp(st.zoom * 1.2, ZOOM_MIN, ZOOM_MAX);
      else if (e.key === '-' || e.key === '_') st.zoom = clamp(st.zoom / 1.2, ZOOM_MIN, ZOOM_MAX);
      else if (e.key === '0' || e.key === 'Home') { resetView(ctx); }
      else handled = false;
      if (!handled) return;
      if (slide && e.key.indexOf('Arrow') === 0) pushState(ctx);
      if (e.preventDefault) e.preventDefault();
      refresh(ctx);
    });
  }

  /* ---- the page's own preview (atlas-only materials have no other pixels) ---- */

  function takePreview(ctx, uri) {
    var st = ctx.mat;
    if (!st || !uri || st.previewUri === uri) return;
    st.previewUri = uri;
    loadUri(ctx, uri, function (tex) {
      if (!tex || !ctx.mat) return;
      st.tex.preview = tex;
      st.derived = {};
      refresh(ctx);
    });
  }

  /* The page says its preview failed (no atlas page, a timeout): show its sentence when nothing else drew. */
  function pageNote(ctx) {
    var st = ctx.mat, n = st && st.srcNote;
    if (!n || n.hidden || albedoTex(ctx) || st.pending.full) return;
    var text = String(n.textContent || '').trim();
    if (text && !/^Loading/.test(text)) { st.loadError = text; refresh(ctx); }
  }

  /* ---- inspector ---- */

  function fact(dl, term, value) {
    if (value === undefined || value === null || value === '') return;
    dl.appendChild(el('dt', null, term));
    dl.appendChild(el('dd', null, String(value)));
  }
  function rateIndex(rates, rate) {
    var best = 0;
    for (var i = 0; i < rates.length; i++) if (Math.abs(rates[i] - rate) < Math.abs(rates[best] - rate)) best = i;
    return best;
  }
  function renderSandboxCard(host, ctx) {
    var st = ctx.mat, map = mapping(ctx), rates = map.rates, rate = previewRate(st, map), bloom = previewBloom(st, map);
    var card = el('section', {className: 'ab-card ab-material-sandbox'});
    card.appendChild(el('h3', null, isMaterial(ctx) && map.carrier === 'vm' ? 'Virtual mapping' : 'Preview'));

    var rateField = el('label', {className: 'ab-field'});
    var rateCap = el('span', null, 'Tile every');
    var rateRow = el('span', {className: 'ab-material-range'});
    var rateIn = el('input', {type: 'range', min: 0, max: rates.length - 1, step: 1, 'data-ab-material': 'rate',
      title: 'Distance between texture repeats on the surface', 'aria-label': 'Tile every'});
    rateIn.value = String(rateIndex(rates, rate));
    var rateOut = el('output', {className: 'ab-material-value'}, rateText(ctx).replace('every ', ''));
    rateRow.appendChild(rateIn); rateRow.appendChild(rateOut);
    rateCap.appendChild(rateRow);
    var rect = rectOf(ctx);
    var rateWhy = map.ramp === 'keep' ? 'Apply keeps the entity\'s own tiling (or writes ' + map.rampDefault + ' units if it has none). Move this to set one.'
      : map.ramp === 'none' ? 'Apply removes the tiling override: one repeat every ' + map.rampConst + ' units.'
      : rect && rect.w !== rect.h ? 'This texture is ' + rect.w + ' x ' + rect.h + ', so the rate is aspect-corrected to fit one undistorted copy.'
      : 'Distance between texture repeats on the surface.';
    rateIn.title = rateWhy;
    rateField.appendChild(rateCap);
    card.appendChild(rateField);

    var bloomField = el('label', {className: 'ab-field'});
    var bloomCap = el('span', null, 'Bloom mask');
    var bloomRow = el('span', {className: 'ab-material-range'});
    var bloomIn = el('input', {type: 'range', min: 0, max: Math.max(BLOOM_SLIDER_MAX, Math.ceil(bloom)), step: 1,
      'data-ab-material': 'bloom', title: 'How strongly the material glows', 'aria-label': 'Bloom mask'});
    bloomIn.value = String(bloom);
    var bloomOut = el('output', {className: 'ab-material-value'}, map.bloom === 'none' && typeof st.bloom !== 'number' ? 'Keep' : String(round3(bloom)));
    bloomRow.appendChild(bloomIn); bloomRow.appendChild(bloomOut);
    bloomCap.appendChild(bloomRow);
    bloomIn.title = channelEntry(ctx, 'emissive') ? 'Glow strength' : 'Preview glow from the brightest parts of the image';
    bloomField.appendChild(bloomCap);
    card.appendChild(bloomField);

    var dl = el('dl', {className: 'ab-material-facts'});
    dl.appendChild(el('dt', null, 'UV offset'));
    st.uvOut = el('dd', {'data-ab-material': 'uv'}, uvText(st));
    dl.appendChild(st.uvOut);
    card.appendChild(dl);

    var note = isMaterial(ctx)
      ? (map.carrier === 'vm' ? 'Apply and Place in map write this tiling and bloom with Virtual Mapping. The offset is a preview: Virtual Mapping anchors tiles to the world.'
         : map.canApply ? 'Tiling and bloom are written by Virtual Mapping. Choose it under Apply to selection to carry them into the map.'
         : 'This material applies by name and keeps its own tiling and bloom.')
      : 'Preview only: ' + (ctx.type === 'decal' ? 'decals' : 'images') + ' are used through materials.';
    if (!ctx.localFile) card.title = note;

    on(ctx, rateIn, 'input', function () {
      st.rate = rates[clamp(parseInt(rateIn.value, 10) || 0, 0, rates.length - 1)];
      rateOut.textContent = rateText(ctx).replace('every ', '');
      pushState(ctx, {ramp: st.rate});
      refresh(ctx);
    });
    on(ctx, rateIn, 'change', function () { st.focus = 'rate'; ctx.refreshInspector(); });
    on(ctx, bloomIn, 'input', function () {
      st.bloom = Math.max(0, parseFloat(bloomIn.value) || 0);
      bloomOut.textContent = String(round3(st.bloom));
      pushState(ctx, {bloom: st.bloom});
      refresh(ctx);
    });
    on(ctx, bloomIn, 'change', function () { st.focus = 'bloom'; ctx.refreshInspector(); });
    host.appendChild(card);
    return {rate: rateIn, bloom: bloomIn};
  }

  function renderTextureCard(host, ctx) {
    var st = ctx.mat, meta = st.meta;
    var card = el('section', {className: 'ab-card ab-material-texture'});
    card.appendChild(el('h3', null, ctx.type === 'material' ? 'Material' : ctx.type === 'decal' ? 'Decal' : 'Image'));
    if (!meta) {
      card.appendChild(el('p', {className: 'ab-description'}, st.metaError || 'Reading this asset...'));
      host.appendChild(card);
      return;
    }
    var dl = el('dl', {className: 'ab-material-facts'});
    var rect = rectOf(ctx), info = st.info.full;
    if (meta.kind === 'material') {
      if (!meta.decl) fact(dl, 'Kind', 'Virtual texture (atlas only)');
      fact(dl, 'Atlas size', rect ? rect.w + ' x ' + rect.h : '');
      if (info) fact(dl, 'Albedo', info.srcWidth + ' x ' + info.srcHeight + ', ' + info.formatName);
      fact(dl, 'Stage program', meta.stageProgram);
      fact(dl, 'Blend program', meta.blendProgram);
      var f = meta.flags || {}, flags = [];
      if (f.virtual) flags.push('Virtual texture');
      if (f.translucent) flags.push('Translucent');
      if (f.additive) flags.push('Additive');
      if (f.twoSided) flags.push('Two-sided');
      if (f.emissive) flags.push('Emissive');
      fact(dl, 'Traits', flags.join(', '));
    } else if (meta.bimage) {
      fact(dl, 'Size', meta.width + ' x ' + meta.height);
      fact(dl, 'Format', meta.formatName || ('code ' + meta.format));
      fact(dl, 'Mips', meta.mipCount);
      if (meta.cube) fact(dl, 'Layout', 'Cube map (six faces)');
      if (info && info.width) fact(dl, 'Shown', info.width + ' x ' + info.height + ' (mip ' + info.mip + ')');
      if (!meta.decodable) fact(dl, 'Preview', 'This format cannot be shown yet');
    }
    fact(dl, 'Stored', meta.bytes !== undefined ? assetsWorkbench.formatBytes(meta.bytes) + (meta.patched ? ', patched' : '') : '');
    card.appendChild(dl);

    var chans = (meta.channels || []).filter(function (c) { return c.channel !== 'albedo' || meta.kind === 'material'; });
    if (chans.length) {
      var sect = el('div', {className: 'ab-sect'});
      sect.appendChild(el('h4', null, 'Channels'));
      var cl = el('dl', {className: 'ab-material-facts ab-material-channels'});
      chans.forEach(function (c) { fact(cl, c.channel.charAt(0).toUpperCase() + c.channel.slice(1), leaf(c.image)); });
      sect.appendChild(cl);
      card.appendChild(sect);
    }
    var parms = meta.parms || [];
    if (parms.length) {
      var ps = el('div', {className: 'ab-sect'});
      ps.appendChild(el('h4', null, 'Parameters'));
      var pl = el('dl', {className: 'ab-material-facts ab-material-parms'});
      parms.forEach(function (p) { fact(pl, p.key, p.value); });
      ps.appendChild(pl);
      card.appendChild(ps);
    }
    host.appendChild(card);
  }

  function renderDeclCard(host, ctx) {
    var st = ctx.mat;
    if (!st.meta || st.meta.kind !== 'material' || !st.meta.decl) return;
    var card = el('section', {className: 'ab-card ab-material-decl'});
    var det = el('details', {className: 'ab-material-details'});
    if (st.declOpen) det.setAttribute('open', '');
    det.appendChild(el('summary', null, 'Declaration'));
    var body = el('div', {className: 'ab-decl ab-material-decl-body'});
    var pre = el('pre', {className: 'ab-decl-text', tabindex: 0});
    if (st.declText !== undefined) pre.innerHTML = ctx.highlight(st.declText);
    else pre.textContent = st.declError || (st.declOpen ? 'Reading the declaration...' : '');
    body.appendChild(pre);
    det.appendChild(body);
    function loadDecl() {
      if (st.declText !== undefined || st.declPending) return;
      st.declPending = true;
      pre.textContent = 'Reading the declaration...';
      ctx.request('declText', {}, function (res) {
        if (!ctx.mat) return;
        st.declPending = false;
        if (!res.ok || !res.data || res.data.binary) { st.declError = res.error || 'This declaration is not text.'; pre.textContent = st.declError; return; }
        st.declText = String(res.data.text || '');
        pre.innerHTML = ctx.highlight(st.declText);
      });
    }
    if (st.declOpen) loadDecl();
    on(ctx, det, 'toggle', function () {
      st.declOpen = !!det.open;
      savePref(ctx, prefKey(ctx, 'declOpen'), st.declOpen);
      if (st.declOpen) loadDecl();
    });
    card.appendChild(det);
    host.appendChild(card);
  }

  /* ---- the stage ---- */

  function onMeta(ctx, res) {
    var st = ctx.mat;
    if (!st) return;
    if (!res.ok) {
      st.metaError = res.error || 'This asset could not be read.';
      st.loadError = st.tex.preview ? '' : st.metaError;
    } else {
      st.meta = res.data || {};
      if (st.meta.rect) st.rect = st.meta.rect;
    }
    var movie = st.meta && (st.meta.refs || []).find(function (r) { return r.type === 'video' && r.listed && r.path; });
    if (movie && !ctx.localFile && !(st.meta.channels || []).length && st.transport) {
      var ref = assetsWorkbench.embeddedStage(ctx, 'media', 'video', 27, movie.path);
      if (ref) {
        st.movie = ref;
        if (st.resize) st.resize.disconnect();
        if (st.watch) st.watch.disconnect();
        st.toolbar.innerHTML = '';
        ref.stage.mountStage(st.host, st.transport, ref.ctx);
        ctx.refreshInspector();
        return;
      }
    }
    /* Pixels: the decoded albedo for decl materials (or VT atlas-only materials with channels),
       the whole image for images and decals. */
    if (ctx.type === 'material') {
      if (st.meta && (st.meta.decl || (Array.isArray(st.meta.channels) && st.meta.channels.length > 0)))
        requestChannel(ctx, 'full');
    } else if (!st.meta || st.meta.decodable !== false) {
      requestChannel(ctx, 'full');
    } else {
      st.loadError = 'This image uses a format the Workbench cannot show yet.';
    }
    if (!channelAvailable(ctx, st.channel)) st.channel = 'lit';
    ctx.refreshHeader();
    ctx.refreshInspector();
    refresh(ctx);
  }

  var stage = {
    types: ['material', 'image', 'decal'],
    priority: 10,
    title: function (ctx) { return ctx.type === 'material' ? 'Material sandbox' : ctx.type === 'decal' ? 'Decal sandbox' : 'Image sandbox'; },
    badge: function () { return ''; },
    renderToolbar: function (host, ctx) {
      ctx.mat = ctx.mat || newState(ctx);
      var st = ctx.mat, ui = {surfaces: []};
      st.toolbar = host;
      SURFACES.forEach(function (s) {
        if (s.id === 'mesh' && ctx.localFile) return;
        var b = el('button', {type: 'button', className: 'btn tl-tool', 'data-ab-material-surface': s.id,
          'aria-pressed': String(s.id === st.surface), title: s.title}, ctx.localFile && s.id === 'tile' ? '2D' : s.label);
        on(ctx, b, 'click', function () { setSurface(ctx, s.id); });
        ui.surfaces.push(b);
        host.appendChild(b);
      });
      host.appendChild(el('span', {className: 'tl-tool-sep', 'aria-hidden': 'true'}));
      var sel = el('select', {className: 'ab-material-channel', 'data-ab-material': 'channel', 'aria-label': 'Channel',
        title: 'Which part of the material to show'});
      CHANNELS.forEach(function (c) { sel.appendChild(el('option', {value: c.id}, c.label)); });
      sel.value = st.channel;
      on(ctx, sel, 'change', function () { setChannel(ctx, sel.value); });
      ui.channel = sel;
      host.appendChild(sel);
      var fsel = el('select', {className: 'ab-material-face', 'data-ab-material': 'face', 'aria-label': 'Cubemap face',
        title: 'Which face of the cube map to show', hidden: true});
      FACES.forEach(function (f) { fsel.appendChild(el('option', {value: f.id}, f.label)); });
      fsel.value = st.face;
      on(ctx, fsel, 'change', function () { setFace(ctx, fsel.value); });
      ui.face = fsel;
      host.appendChild(fsel);
      host.appendChild(el('span', {className: 'tl-tool-sep', 'aria-hidden': 'true'}));
      var grid = el('button', {type: 'button', className: 'btn tl-tool', 'data-ab-material': 'grid', 'aria-pressed': String(st.grid),
        title: 'Outline each repeat of the texture'}, 'Tile Grid');
      on(ctx, grid, 'click', function () { st.grid = !st.grid; savePref(ctx, prefKey(ctx, 'grid'), st.grid); pushState(ctx, {grid: st.grid}); refresh(ctx); });
      ui.grid = grid;
      host.appendChild(grid);
      var reset = el('button', {type: 'button', className: 'btn tl-tool', 'data-ab-material': 'reset',
        title: 'Reset the zoom, the tiling offset, the view and the light'}, 'Reset View');
      if (ctx.iconSvg) {
        reset.className = 'btn icon icon-button tl-tool';
        reset.setAttribute('aria-label', 'Reset view');
        reset.innerHTML = ctx.iconSvg('rotate-ccw');
      }
      on(ctx, reset, 'click', function () { resetView(ctx); });
      host.appendChild(reset);
      st.ui = ui;
      updateToolbar(ctx);
    },
    mountStage: function (canvasHost, transportHost, ctx) {
      ctx.mat = ctx.mat || newState(ctx);
      var st = ctx.mat;
      st.host = canvasHost; st.transport = transportHost;
      var box = el('div', {className: 'ab-stage-preview ab-material-stage'});
      var canvas = el('canvas', {className: 'ab-material-canvas', tabindex: 0, role: 'application'});
      st.canvas = canvas;
      st.stage = box;
      st.g = canvas.getContext ? canvas.getContext('2d') : null;
      st.note = el('div', {className: 'ab-stage-empty ab-material-note'});
      st.noteTitle = el('strong', null, 'Loading the texture...');
      st.noteText = el('p', null, '');
      st.note.appendChild(st.noteTitle); st.note.appendChild(st.noteText);
      /* The page's preview paints into these (ctx.paintPreview); they stay hidden and feed the canvas. */
      var src = el('div', {className: 'ab-material-src', 'aria-hidden': 'true'});
      var img = el('img', {'data-ab': 'img', alt: '', hidden: true});
      src.appendChild(img);
      src.appendChild(el('div', {'data-ab': 'nothumb', hidden: true}));
      src.appendChild(el('span', {'data-ab': 'dims'}));
      st.srcImg = img;
      st.srcNote = src.childNodes ? src.childNodes[1] : null;
      if (typeof MutationObserver === 'function' && st.srcNote) {
        st.watch = new MutationObserver(function () { pageNote(ctx); });
        st.watch.observe(st.srcNote, {attributes: true, childList: true, characterData: true, subtree: true});
      }
      box.appendChild(canvas); box.appendChild(st.note); box.appendChild(src);
      canvasHost.appendChild(box);
      bindCanvas(ctx);
      on(ctx, img, 'load', function () { takePreview(ctx, img.getAttribute('src') || img.src); });
      if (typeof ResizeObserver === 'function') {
        st.resize = new ResizeObserver(function () { schedule(ctx); });
        st.resize.observe(box);
      }
      updateStatus(ctx);
      updateToolbar(ctx);
      ctx.request('inspect', {action: 'meta'}, function (res) { onMeta(ctx, res); });
      if (ctx.type !== 'decal' && ctx.paintPreview) ctx.paintPreview();
      schedule(ctx);
    },
    beforeUnmount: function (ctx) {
      var ref = ctx.mat && ctx.mat.movie;
      if (ref) ref.stage.beforeUnmount(ref.ctx);
    },
    unmount: function (ctx) {
      var st = ctx.mat;
      if (st && st.movie) st.movie.stage.unmount(st.movie.ctx);
      if (!st) return;
      if (st.frame > 0 && typeof cancelAnimationFrame === 'function') cancelAnimationFrame(st.frame);
      if (st.resize) st.resize.disconnect();
      if (st.watch) st.watch.disconnect();
      st.listeners.forEach(function (off) { off(); });
      st.listeners = [];
      st.tex = {}; st.derived = {}; st.glowCanvas = null; st.canvas = null; st.g = null;
      ctx.mat = null;
    },
    onResize: function (ctx) {
      var ref = ctx.mat && ctx.mat.movie;
      if (ref) ref.stage.onResize(ref.ctx);
      else if (ctx.mat) schedule(ctx);
    },
    renderInspector: function (host, ctx) {
      var st = ctx.mat;
      if (!st) return;
      if (st.movie) {
        st.movie.stage.renderInspector(host, st.movie.ctx);
        renderDeclCard(host, ctx);
        return;
      }
      /* Drop listeners bound to the previous drawer (the toolbar and canvas keep theirs). */
      st.inspOff.forEach(function (off) { off(); });
      var before = st.listeners.length;
      var inputs = renderSandboxCard(host, ctx);
      renderTextureCard(host, ctx);
      renderDeclCard(host, ctx);
      st.inspOff = st.listeners.splice(before);
      if (st.focus && inputs[st.focus] && inputs[st.focus].focus) { inputs[st.focus].focus(); }
      st.focus = null;
      /* The drawer re-renders when the target entity or the Apply settings change: follow them. */
      if (st.surface === 'mesh' && !ctx.getTarget()) st.surface = 'box';
      refresh(ctx);
    },
    onBackendMessage: function (msg, ctx) {
      var st = ctx.mat;
      if (!st || !msg) return;
      if (st.movie) return st.movie.stage.onBackendMessage(msg, st.movie.ctx);
      if (msg.kind === 'previewImage' && msg.name === ctx.path && msg.ok && msg.uri) takePreview(ctx, msg.uri);
      else if (msg.kind === 'previewImage' && msg.name === ctx.path && msg.reason && !albedoTex(ctx)) {
        st.loadError = msg.reason; refresh(ctx);
      } else if (msg.kind === 'materialRect' && msg.name === ctx.path && msg.ok) {
        st.rect = {w: msg.w, h: msg.h, x: msg.x, y: msg.y}; refresh(ctx);
      } else if (msg.kind === 'abMapping') {
        st.rate = undefined; st.bloom = undefined; refresh(ctx);
      }
    },
    related: function (ctx) {
      var st = ctx.mat, meta = st && st.meta, out = [], seen = {};
      if (!meta) return out;
      function add(type, path, label) {
        var k = type + '\n' + String(path).toLowerCase();
        if (!path || seen[k] || (type === ctx.type && String(path).toLowerCase() === String(ctx.path).toLowerCase())) return;
        seen[k] = 1;
        out.push({type: type, path: path, label: label});
      }
      (meta.channels || []).forEach(function (c) {
        if (c.listed) add(ctx.type === 'decal' ? 'decal' : 'image', c.image, c.channel.charAt(0).toUpperCase() + c.channel.slice(1) + ': ' + leaf(c.image));
      });
      (meta.refs || []).forEach(function (r) {
        if (!r.listed) return;
        if (r.type === 'image' || r.type === 'video' || r.type === 'table' || r.type === 'material')
          add(r.type, r.path, r.key + ': ' + leaf(r.path));
      });
      return out;
    }
  };

  function newState(ctx) {
    var surf = pref(ctx, prefKey(ctx, 'surface'), 'tile');
    if (!validSurface(surf)) surf = 'tile';
    if (surf === 'mesh' && (!ctx || !ctx.getTarget || !ctx.getTarget())) surf = 'box';
    // Channel isolation belongs to one selection. An emissive mask on an
    // unrelated non-emitting surface looks like a missing texture.
    var chan = 'lit';
    var grid = !!pref(ctx, prefKey(ctx, 'grid'), false);
    var declOpen = !!pref(ctx, prefKey(ctx, 'declOpen'), false);
    return {localFile: !!ctx.localFile, surface: surf, channel: chan, face: 'cross', grid: grid, zoom: 1, uv: {u: 0, v: 0}, yaw: 0.62, pitch: 0.42,
      lightYaw: -0.55, lightPitch: 0.62, rate: undefined, bloom: undefined, rect: null, meta: null,
      tex: {}, info: {}, pending: {}, failed: {}, derived: {}, listeners: [], inspOff: [], frame: 0, draws: 0,
      dragging: false, declOpen: declOpen, focus: null};
  }

  assetsWorkbench.registerStage('material', stage);

  /* A compact helper for other stages (the Model studio's Try Material sub-tool): draw a tiled preview or a
     channel swatch of an <img> or canvas into a canvas, with the same tiling rules as this stage. */
  var helpers = {
    rampPeriods: rampPeriods,
    /* opts: {rate (units, default 80), rect {w,h}, units across (default 512), offset {u,v}, grid (bool)} */
    tilePreview: function (canvas, source, opts) {
      opts = opts || {};
      var g = canvas && canvas.getContext && canvas.getContext('2d');
      var w = source && (source.naturalWidth || source.width), h = source && (source.naturalHeight || source.height);
      if (!g || !w || !h) return false;
      var per = rampPeriods(opts.rect || null, opts.rate || RAMP_DEFAULT);
      var ppu = canvas.width / (opts.units || SURFACE_UNITS), off = opts.offset || {u: 0, v: 0};
      var geo = {tw: per.x * ppu, th: per.y * ppu};
      g.setTransform(1, 0, 0, 1, 0, 0);
      g.clearRect(0, 0, canvas.width, canvas.height);
      fillPattern(g, source, {w: w, h: h}, geo, -off.u * geo.tw, -off.v * geo.th, canvas.width, canvas.height, false);
      return true;
    },
    /* channel: albedo, alpha, smoothness or emissive (client-side isolation of one image). */
    channelSwatch: function (canvas, source, channel) {
      var g = canvas && canvas.getContext && canvas.getContext('2d');
      if (!g || !source) return false;
      var tex = source.data ? source : texFromImage(source);
      if (!tex) return false;
      var t = isolate(tex, channel || 'albedo');
      canvas.width = t.w; canvas.height = t.h;
      var id = g.createImageData(t.w, t.h);
      id.data.set(t.data);
      g.putImageData(id, 0, 0);
      return true;
    },
    isolate: function (imageData, channel) {
      var t = isolate({w: imageData.width, h: imageData.height, data: imageData.data}, channel);
      return {width: t.w, height: t.h, data: t.data};
    }
  };
  if (typeof window !== 'undefined') window.abMaterialStageHelpers = helpers;
})();
