/* Asset Workbench stage: 3D Model / Animation / Skeleton (Wave 2 Track 2).
   Owns the Workbench view for: model, module, bmodel, clipmodel, animation, skin, skeleton.
   The backend half is src/backend/asset_stage_model.c (stage id "model"): `mesh` decodes the
   geometry, rig, tags, skins and collision of the selection; `anims` lists its clips and skins;
   `pose` answers joint world transforms (3x4 row-major per joint per frame); `material_tex`
   answers a surface texture as a PNG. Virtual-textured materials have no image row, so their
   pixels come through the page's material preview (requestPreview / previewImage).
   The canvas is WebGL2 in the Studio style of prefab_viewport.js (z-up orbit camera, fading
   ground grid); skinning runs on the CPU. The Apply state this stage publishes is
   {skinIndex, skinName, override:{name, mode:'vt'|'material', rect, period, bloom}}; the page's
   model carrier writes it on Apply and Place. Contract: STAGE_CONTRACT.md of the
   assets-tab-redesign campaign. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;

  var TYPES = ['model', 'module', 'bmodel', 'clipmodel', 'animation', 'skin', 'skeleton'];
  var KIND_MATERIAL = 0, KIND_CLIPMODEL = 11, SOURCE_FLAGS = 0x300;
  var POSE_CHUNK = 120;                 /* frames per pose request (the backend caps one at 240) */
  var POSE_CHUNKS_KEPT = 3;
  var SPEEDS = ['0.25', '0.5', '1', '1.5', '2'];
  var RAMP_RATES = [4, 16, 32, 64, 80, 128, 192, 256, 384, 512, 768, 1024], RAMP_DEFAULT = 80;
  var BLOOM_VALUES = [0, 1, 5, 8, 10, 20, 32, 50, 80, 100, 128, 200, 300], BLOOM_DEFAULT = 100;
  var MAX_TEXTURES = 64, TEX_IN_FLIGHT = 2, TEX_SIZE = 512;
  var PICK_RADIUS = 12, CLICK_SLOP = 4;
  var LIST_ROWS = 400, PICKER_HITS = 60;
  var TITLES = {model: 'Model', module: 'Module', bmodel: 'Brush model', clipmodel: 'Clip model',
    animation: 'Animation', skin: 'Skin', skeleton: 'Skeleton'};
  var DETAIL_TITLES = {model: 'Model details', module: 'Module details', bmodel: 'Brush model details',
    clipmodel: 'Clip model details', animation: 'Animation details', skin: 'Skin details', skeleton: 'Skeleton details'};

  /* Three contextual profiles share the 3D engine without exposing irrelevant controls across types:
   * - space: module, bmodel, clipmodel (architecture & collision -- never bones, tags, skins, or animation)
   * - prop:  model, skin (props & characters -- surfaces/skins plus rig/animation only when present)
   * - rig:   animation, skeleton (rigs & clips -- skeleton/tags/playback first, no collision overlay) */
  function profileOf(type) {
    if (type === 'module' || type === 'bmodel' || type === 'clipmodel') return 'space';
    if (type === 'animation' || type === 'skeleton') return 'rig';
    return 'prop';
  }

  /* ------------------------------------------------------------------ small helpers */
  function b64(s) {
    if (!s) return new Uint8Array(0);
    var bin = atob(s), n = bin.length, out = new Uint8Array(n);
    for (var i = 0; i < n; i++) out[i] = bin.charCodeAt(i);
    return out;
  }
  function f32(s) { var b = b64(s); return new Float32Array(b.buffer, 0, b.length >> 2); }
  function u32(s) { var b = b64(s); return new Uint32Array(b.buffer, 0, b.length >> 2); }
  function u16(s) { var b = b64(s); return new Uint16Array(b.buffer, 0, b.length >> 1); }
  function lower(s) { return String(s || '').toLowerCase(); }
  function leaf(p) { p = String(p || ''); return p.slice(p.lastIndexOf('/') + 1); }
  function num(n) {
    if (typeof n !== 'number' || !isFinite(n)) return '0';
    var s = (Math.round(n * 100) / 100).toFixed(2);
    return s.replace(/\.?0+$/, '') || '0';
  }
  function vec(v) { return num(v[0]) + ', ' + num(v[1]) + ', ' + num(v[2]); }
  function thousands(n) { return String(n | 0).replace(/\B(?=(\d{3})+(?!\d))/g, ','); }

  /* Build an element: props text/html/cls/value/hidden/disabled/on<event>, anything else an attribute. */
  function h(tag, props, kids) {
    var e = document.createElement(tag);
    if (props) for (var k in props) {
      if (!Object.prototype.hasOwnProperty.call(props, k)) continue;
      var v = props[k];
      if (v === undefined || v === null || v === false) continue;
      if (k === 'text') e.textContent = String(v);
      else if (k === 'html') e.innerHTML = v;
      else if (k === 'cls') e.className = v;
      else if (k === 'value') e.value = String(v);
      else if (k === 'hidden' || k === 'disabled' || k === 'selected') e[k] = true;
      else if (k.slice(0, 2) === 'on' && typeof v === 'function') e.addEventListener(k.slice(2), v);
      else e.setAttribute(k, v === true ? '' : String(v));
    }
    if (kids) for (var i = 0; i < kids.length; i++) {
      var c = kids[i];
      if (c === null || c === undefined || c === false) continue;
      e.appendChild(typeof c === 'string' ? document.createTextNode(c) : c);
    }
    return e;
  }
  function combo(S, bucket, opts) {
    var c = assetsWorkbench.buildCombo(Object.assign({iconSvg: S.ctx.iconSvg}, opts || {}));
    S[bucket].push(c);
    return c;
  }
  function clearCombos(S, bucket) {
    var list = S[bucket];
    if (!list || !list.length) return;
    for (var i = 0; i < list.length; i++) if (list[i] && list[i].destroy) list[i].destroy();
    S[bucket] = [];
  }
  function card(title, kids, cls) {
    return h('section', {cls: 'ab-card' + (cls ? ' ' + cls : '')}, [h('h3', {text: title})].concat(kids));
  }
  function field(caption, control, why) {
    return h('div', {cls: 'ab-field ab-model-field', title: why || ''}, [
      h('span', {cls: 'ab-model-field-cap', text: caption}),
      control
    ]);
  }
  function setPressed(b, on) { if (b) b.setAttribute('aria-pressed', on ? 'true' : 'false'); }

  /* ------------------------------------------------------------------ 3x4 and 4x4 math */
  /* 3x4 row-major [r00 r01 r02 tx, r10 r11 r12 ty, r20 r21 r22 tz]; out = a * b. */
  function mul34(a, ao, b, bo, out, oo) {
    for (var r = 0; r < 3; r++) {
      var a0 = a[ao + r * 4], a1 = a[ao + r * 4 + 1], a2 = a[ao + r * 4 + 2], a3 = a[ao + r * 4 + 3];
      out[oo + r * 4] = a0 * b[bo] + a1 * b[bo + 4] + a2 * b[bo + 8];
      out[oo + r * 4 + 1] = a0 * b[bo + 1] + a1 * b[bo + 5] + a2 * b[bo + 9];
      out[oo + r * 4 + 2] = a0 * b[bo + 2] + a1 * b[bo + 6] + a2 * b[bo + 10];
      out[oo + r * 4 + 3] = a0 * b[bo + 3] + a1 * b[bo + 7] + a2 * b[bo + 11] + a3;
    }
  }
  function point34(m, o, x, y, z) {
    return [m[o] * x + m[o + 1] * y + m[o + 2] * z + m[o + 3],
            m[o + 4] * x + m[o + 5] * y + m[o + 6] * z + m[o + 7],
            m[o + 8] * x + m[o + 9] * y + m[o + 10] * z + m[o + 11]];
  }
  /* The position of world point p in the frame of 3x4 m (general inverse of its 3x3). */
  function local34(m, o, p) {
    var a = m[o], b = m[o + 1], c = m[o + 2], d = m[o + 4], e = m[o + 5], f = m[o + 6], g = m[o + 8], hh = m[o + 9], i = m[o + 10];
    var A = e * i - f * hh, B = -(d * i - f * g), C = d * hh - e * g, det = a * A + b * B + c * C;
    if (Math.abs(det) < 1e-12) return [p[0] - m[o + 3], p[1] - m[o + 7], p[2] - m[o + 11]];
    var x = p[0] - m[o + 3], y = p[1] - m[o + 7], z = p[2] - m[o + 11], k = 1 / det;
    return [(A * x + (-(b * i - c * hh)) * y + (b * f - c * e) * z) * k,
            (B * x + (a * i - c * g) * y + (-(a * f - c * d)) * z) * k,
            (C * x + (-(a * hh - b * g)) * y + (a * e - b * d) * z) * k];
  }
  function mat4Mul(a, b) {
    var out = new Float32Array(16);
    for (var c = 0; c < 4; c++) for (var r = 0; r < 4; r++)
      out[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
    return out;
  }
  function perspective(fovy, aspect, near, far) {
    var f = 1 / Math.tan(fovy / 2), nf = 1 / (near - far), out = new Float32Array(16);
    out[0] = f / aspect; out[5] = f; out[10] = (far + near) * nf; out[11] = -1; out[14] = 2 * far * near * nf;
    return out;
  }
  function normalize(v) { var n = Math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) || 1; return [v[0] / n, v[1] / n, v[2] / n]; }
  function cross(a, b) { return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]; }
  function dot(a, b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
  function lookAt(eye, center) {
    var z = normalize([eye[0] - center[0], eye[1] - center[1], eye[2] - center[2]]);
    var x = normalize(cross([0, 0, 1], z)), y = cross(z, x), out = new Float32Array(16);
    out[0] = x[0]; out[1] = y[0]; out[2] = z[0];
    out[4] = x[1]; out[5] = y[1]; out[6] = z[1];
    out[8] = x[2]; out[9] = y[2]; out[10] = z[2];
    out[12] = -dot(x, eye); out[13] = -dot(y, eye); out[14] = -dot(z, eye); out[15] = 1;
    return out;
  }
  function camera(S, w, hgt) {
    if (S.exView) {
      var p = S.exView, target = p.eye.map(function (v, i) { return v + p.dir[i]; });
      var dist = Math.max(1, p.distance || S.radius || 100);
      var near = p.fly ? 2 : p.isolated ? Math.max(0.1, Math.min(16, dist / 1000)) :
        Math.max(0.25, Math.min(256, dist / 1500));
      var far = p.fly ? Math.max(8192, S.radius * 4) : Math.max(2048, dist + S.radius * 3);
      return {eye:p.eye, vp:mat4Mul(perspective(p.fov, w / Math.max(1, hgt), near, far), lookAt(p.eye, target))};
    }
    var c = S.cam, cp = Math.cos(c.pitch);
    var eye = [c.target[0] + Math.cos(c.yaw) * cp * c.distance, c.target[1] + Math.sin(c.yaw) * cp * c.distance,
               c.target[2] + Math.sin(c.pitch) * c.distance];
    var near = Math.max(0.1, c.distance / 2000), far = Math.max(c.distance + S.radius * 6, 1000);
    return {eye: eye, vp: mat4Mul(perspective(Math.PI / 4, w / Math.max(1, hgt), near, far), lookAt(eye, c.target))};
  }
  /* World point to CSS pixels in a w x hgt view, or null behind the camera. */
  function project(vp, p, w, hgt) {
    var x = vp[0] * p[0] + vp[4] * p[1] + vp[8] * p[2] + vp[12];
    var y = vp[1] * p[0] + vp[5] * p[1] + vp[9] * p[2] + vp[13];
    var ww = vp[3] * p[0] + vp[7] * p[1] + vp[11] * p[2] + vp[15];
    if (ww <= 1e-6) return null;
    return [(x / ww * 0.5 + 0.5) * w, (1 - (y / ww * 0.5 + 0.5)) * hgt];
  }

  /* ------------------------------------------------------------------ theme colours */
  function cssColor(name, fallback) {
    var s = '';
    try { s = getComputedStyle(document.documentElement).getPropertyValue(name).trim(); } catch (e) { s = ''; }
    var m = /^#([0-9a-f]{3}|[0-9a-f]{6})$/i.exec(s);
    if (m) {
      var x = m[1].length === 3 ? m[1].replace(/./g, '$&$&') : m[1];
      return [parseInt(x.slice(0, 2), 16) / 255, parseInt(x.slice(2, 4), 16) / 255, parseInt(x.slice(4, 6), 16) / 255];
    }
    m = /^rgba?\(\s*(\d+)[ ,]+(\d+)[ ,]+(\d+)/i.exec(s);
    if (m) return [+m[1] / 255, +m[2] / 255, +m[3] / 255];
    return fallback;
  }
  function mix(a, b, t) { return [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t]; }
  function readColors() {
    var bg = cssColor('--field', [0.12, 0.12, 0.14]), text = cssColor('--text', [0.9, 0.9, 0.9]);
    return {bg: bg, text: text, grid: cssColor('--border2', mix(bg, text, 0.25)), solid: mix(bg, text, 0.55),
      coll: cssColor('--ok', [0.3, 0.75, 0.4]), bones: cssColor('--asset-blue', [0.35, 0.6, 1]),
      tags: cssColor('--asset-gold', [0.9, 0.7, 0.2]), sel: cssColor('--accent', [1, 0.45, 0.2]),
      points: cssColor('--asset-teal', [0.3, 0.8, 0.8])};
  }

  /* ------------------------------------------------------------------ WebGL2 renderer */
  var VS = ['#version 300 es',
    'layout(location=0) in vec3 aPos;',
    'layout(location=1) in vec4 aNrm;',
    'layout(location=2) in vec2 aUv;',
    'uniform mat4 uVP;',
    'uniform float uPointSize;',
    'out vec3 vN; out vec2 vUv; out vec3 vP;',
    'void main(){',
    ' vec3 n=aNrm.xyz*2.0-1.0; vN=dot(n,n)>0.00000001?normalize(n):vec3(0.0,0.0,1.0);',
    ' vUv=aUv; vP=aPos; gl_Position=uVP*vec4(aPos,1.0); gl_PointSize=uPointSize;',
    '}'].join('\n');
  var FS = ['#version 300 es',
    'precision highp float;',
    'uniform vec3 uColor; uniform float uAlpha; uniform float uUnlit; uniform float uTex; uniform float uTri;',
    'uniform float uPages; uniform float uPageGrid; uniform vec3 uPageTile; uniform vec2 uPageAtlas;',
    'uniform float uDash; uniform float uRound; uniform float uFade; uniform float uReach;',
    'uniform vec2 uPeriod; uniform vec2 uOffset; uniform vec3 uCenter;',
    'uniform vec3 uEye; uniform float uDetailRadius; uniform float uExposure; uniform vec4 uSelection;',
    'uniform float uMipBias;',
    'uniform sampler2D uSampler; uniform sampler2D uPageTable;',
    'in vec3 vN; in vec2 vUv; in vec3 vP; out vec4 outColor;',
    'void main(){',
    ' if(uDash>0.5&&mod(floor((gl_FragCoord.x+gl_FragCoord.y)/5.0),2.0)<1.0) discard;',
    ' if(uRound>0.5){ vec2 c=gl_PointCoord-0.5; if(dot(c,c)>0.25) discard; }',
    ' if(uDetailRadius>0.0&&distance(vP,uEye)<uDetailRadius) discard;',
    ' vec3 base=uColor; float a=uAlpha;',
    ' if(uTex>0.5){',
    '  if(uPages>0.5&&uTri<0.5){',
    '   vec2 puv=clamp(vUv,0.0,0.999999);',
    '   vec2 pg=puv*uPageGrid;',
    '   vec4 pe=texelFetch(uPageTable,ivec2(floor(pg)),0);',
    '   if(pe.b>0.5){',
    '    vec2 tile=floor(pe.rg*255.0+0.5);',
    '    vec2 px=tile*uPageTile.x+uPageTile.y+fract(pg)*uPageTile.z;',
    '    base=texture(uSampler,px/uPageAtlas).rgb;',
    '   }',
    '  }else{',
    '   vec2 uv=vUv+uOffset;',
    '   if(uTri>0.5){ vec3 m=abs(vN); vec2 p=(m.z>=m.x&&m.z>=m.y)?vP.xy:((m.x>=m.y)?vP.yz:vP.xz); uv=vec2(p.x,-p.y)/uPeriod+uOffset; }',
    '   base=texture(uSampler,uv,uMipBias).rgb;',
    '  }',
    ' }',
    ' if(uFade>0.5){ float r=length(vP.xy-uCenter.xy)/uReach; a*=r<=0.58?1.0:pow(max(0.0,(1.0-r)/0.42),1.25); }',
    ' float l=0.38+0.62*max(dot(normalize(vN),normalize(vec3(-0.45,0.35,0.82))),0.0);',
    ' vec3 lit=base*mix(pow(l,1.0/2.2),1.0,uUnlit)*uExposure;',
    ' outColor=vec4(mix(lit,uSelection.rgb,uSelection.a),a);',
    '}'].join('\n');
  var UNIFORMS = ['uVP', 'uPointSize', 'uColor', 'uAlpha', 'uUnlit', 'uTex', 'uTri', 'uPages', 'uPageGrid',
    'uPageTile', 'uPageAtlas', 'uDash', 'uRound', 'uFade', 'uReach', 'uPeriod', 'uOffset', 'uCenter',
    'uSampler', 'uPageTable', 'uEye', 'uDetailRadius', 'uExposure', 'uSelection', 'uMipBias'];

  function glInit(canvas) {
    var gl = null;
    try {
      gl = canvas.getContext ? canvas.getContext('webgl2', {alpha: false, antialias: true, depth: true,
        powerPreference: 'low-power', preserveDrawingBuffer: false}) : null;
    } catch (e) { gl = null; }
    if (!gl) return null;
    function shader(type, source) {
      var s = gl.createShader(type);
      gl.shaderSource(s, source); gl.compileShader(s);
      if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) { var why = gl.getShaderInfoLog(s); gl.deleteShader(s); throw new Error(why || 'shader'); }
      return s;
    }
    try {
      var vs = shader(gl.VERTEX_SHADER, VS), fs = shader(gl.FRAGMENT_SHADER, FS), p = gl.createProgram();
      gl.attachShader(p, vs); gl.attachShader(p, fs); gl.linkProgram(p);
      gl.deleteShader(vs); gl.deleteShader(fs);
      if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p) || 'program');
      var loc = {};
      UNIFORMS.forEach(function (u) { loc[u] = gl.getUniformLocation(p, u); });
      gl.enable(gl.DEPTH_TEST); gl.depthFunc(gl.LEQUAL); gl.disable(gl.CULL_FACE);
      var lines = {vao: gl.createVertexArray(), vbo: gl.createBuffer()};
      gl.bindVertexArray(lines.vao); gl.bindBuffer(gl.ARRAY_BUFFER, lines.vbo);
      gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
      gl.bindVertexArray(null);
      return {gl: gl, prog: p, loc: loc, lines: lines, mesh: null, wire: null, coll: null, grid: null};
    } catch (e2) {
      return null;
    }
  }
  function glBuffer(gl, target, data, usage) {
    var b = gl.createBuffer();
    gl.bindBuffer(target, b); gl.bufferData(target, data, usage);
    return b;
  }
  /* Unique triangle edges, for the wireframe overlay. */
  function edgesOf(idx) {
    var seen = new Map(), out = [];
    for (var i = 0; i + 2 < idx.length; i += 3) {
      for (var k = 0; k < 3; k++) {
        var a = idx[i + k], b = idx[i + (k + 1) % 3], lo = a < b ? a : b, hi = a < b ? b : a, key = lo * 4294967296 + hi;
        if (seen.has(key)) continue;
        seen.set(key, 1); out.push(lo, hi);
      }
    }
    return new Uint32Array(out);
  }
  function glMesh(R, m, detail) {
    var gl = R.gl, o = {vao: gl.createVertexArray()}, usage = (m.skinned || (m.pieces && m.pieces.length > 1 && m.pieceIds)) ? gl.DYNAMIC_DRAW : gl.STATIC_DRAW;
    gl.bindVertexArray(o.vao);
    o.pos = glBuffer(gl, gl.ARRAY_BUFFER, m.pos, usage);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
    o.nrm = glBuffer(gl, gl.ARRAY_BUFFER, m.nrm, usage);
    gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 4, gl.UNSIGNED_BYTE, true, 0, 0);
    o.uv = glBuffer(gl, gl.ARRAY_BUFFER, m.uv, gl.STATIC_DRAW);
    gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 0, 0);
    if (m.idx.length) o.ebo = glBuffer(gl, gl.ELEMENT_ARRAY_BUFFER, m.idx, gl.STATIC_DRAW);
    gl.bindVertexArray(null);
    if (m.idx.length && !detail) {
      var e = edgesOf(m.idx);
      o.wvao = gl.createVertexArray();
      gl.bindVertexArray(o.wvao);
      gl.bindBuffer(gl.ARRAY_BUFFER, o.pos);
      gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
      o.webo = glBuffer(gl, gl.ELEMENT_ARRAY_BUFFER, e, gl.STATIC_DRAW);
      o.wcount = e.length;
      gl.bindVertexArray(null);
    }
    return o;
  }
  function glWire(R, w) {
    var gl = R.gl, o = {vao: gl.createVertexArray(), count: w.edges.length, fvao: null, febo: null, fcount: 0};
    gl.bindVertexArray(o.vao);
    o.pos = glBuffer(gl, gl.ARRAY_BUFFER, w.pos, gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
    o.ebo = glBuffer(gl, gl.ELEMENT_ARRAY_BUFFER, w.edges, gl.STATIC_DRAW);
    gl.bindVertexArray(null);
    if (w.triangles && w.triangles.length) {
      o.fvao = gl.createVertexArray();
      gl.bindVertexArray(o.fvao);
      gl.bindBuffer(gl.ARRAY_BUFFER, o.pos);
      gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
      o.febo = glBuffer(gl, gl.ELEMENT_ARRAY_BUFFER, w.triangles, gl.STATIC_DRAW);
      o.fcount = w.triangles.length;
      gl.bindVertexArray(null);
    }
    return o;
  }
  function glGrid(R, S) {
    var b = S.bounds, raw = Math.max(S.radius / 7, 1), step = Math.pow(2, Math.floor(Math.log(raw) / Math.LN2));
    if (!isFinite(step) || step < 1) step = 1;
    var cx = Math.round((b[0] + b[3]) / 2 / step) * step, cy = Math.round((b[1] + b[4]) / 2 / step) * step;
    var z = S.floorZ !== undefined ? S.floorZ : b[2] - step * 0.015, reach = 14, pts = [];
    for (var i = -reach; i <= reach; i++) for (var j = -reach; j < reach; j++) {
      pts.push(cx + j * step, cy + i * step, z, cx + (j + 1) * step, cy + i * step, z);
      pts.push(cx + i * step, cy + j * step, z, cx + i * step, cy + (j + 1) * step, z);
    }
    var gl = R.gl, o = {vao: gl.createVertexArray(), count: pts.length / 3, center: [cx, cy, z], reach: step * reach};
    gl.bindVertexArray(o.vao);
    o.vbo = glBuffer(gl, gl.ARRAY_BUFFER, new Float32Array(pts), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
    gl.bindVertexArray(null);
    return o;
  }
  function glTexture(R, img, clampLinear) {
    var gl = R.gl, t = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, img);
    if (clampLinear) {
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    } else {
      gl.generateMipmap(gl.TEXTURE_2D);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.REPEAT);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.REPEAT);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    }
    gl.bindTexture(gl.TEXTURE_2D, null);
    return t;
  }
  function glPageTable(R, pages) {
    if (!pages || !pages.grid || !pages.cols || !Array.isArray(pages.cells)) return null;
    var gl = R.gl, grid = pages.grid | 0, cols = pages.cols | 0, cells = pages.cells;
    if (grid <= 0 || grid > 2048 || cols <= 0) return null;
    var buf = new Uint8Array(grid * grid * 4);
    for (var i = 0; i * 2 + 1 < cells.length; i++) {
      var px = cells[i * 2] | 0, py = cells[i * 2 + 1] | 0;
      if (px < 0 || py < 0 || px >= grid || py >= grid) continue;
      var off = (py * grid + px) * 4;
      buf[off] = i % cols;
      buf[off + 1] = Math.floor(i / cols);
      buf[off + 2] = 255;
      buf[off + 3] = 255;
    }
    var t = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, grid, grid, 0, gl.RGBA, gl.UNSIGNED_BYTE, buf);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    gl.bindTexture(gl.TEXTURE_2D, null);
    return t;
  }
  /* (Re)build every GPU object from the decoded data: first upload and context restore. */
  function glUpload(S) {
    var R = S.gl;
    if (!R) return;
    if (S.mesh && S.mesh.pos) R.mesh = glMesh(R, S.mesh);
    if (S.primaryWire) R.wire = glWire(R, S.primaryWire);
    if (S.collision) R.coll = glWire(R, S.collision);
    if (S.bounds) R.grid = glGrid(R, S);
    for (var k in S.textures) {
      var t = S.textures[k];
      if (t.img) t.tex = glTexture(R, t.img, !!t.pages);
      if (t.pages) t.pageTex = glPageTable(R, t.pages);
    }
  }
  function glSkinUpload(S) {
    var R = S.gl, m = S.mesh;
    if (!R || !R.mesh || !m || !m.skinned) return;
    var gl = R.gl;
    gl.bindBuffer(gl.ARRAY_BUFFER, R.mesh.pos); gl.bufferSubData(gl.ARRAY_BUFFER, 0, m.pos);
    gl.bindBuffer(gl.ARRAY_BUFFER, R.mesh.nrm); gl.bufferSubData(gl.ARRAY_BUFFER, 0, m.nrm);
  }

  function draw(S) {
    var R = S.gl, c = S.ui.canvas;
    if (!R || !c || S.dead) return;
    var rect = c.getBoundingClientRect();
    if (rect.width < 2 || rect.height < 2) return;
    var gl = R.gl, L = R.loc, col = S.colors;
    var dpr = Math.min(window.devicePixelRatio || 1, 1.5);
    var w = Math.max(1, Math.round(rect.width * dpr)), hgt = Math.max(1, Math.round(rect.height * dpr));
    if (c.width !== w || c.height !== hgt) { c.width = w; c.height = hgt; }
    gl.viewport(0, 0, w, hgt);
    gl.clearColor(col.bg[0], col.bg[1], col.bg[2], 1);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.useProgram(R.prog);
    var cam = camera(S, w, hgt), view = S.exView;
    var radius = view && S.stream ? S.stream.frame(view, cam.vp, S.exHidden, hgt) : 0;
    gl.uniform1f(L.uMipBias, 0);
    gl.uniformMatrix4fv(L.uVP, false, cam.vp);
    gl.uniform3fv(L.uEye, cam.eye);
    gl.uniform1f(L.uExposure, view && view.exposure || 1);
    gl.uniform1f(L.uDetailRadius, 0);
    gl.uniform4f(L.uSelection, 0, 0, 0, 0);
    ['uTex', 'uTri', 'uPages', 'uDash', 'uRound', 'uFade'].forEach(function (u) { gl.uniform1f(L[u], 0); });
    gl.uniform2f(L.uOffset, 0, 0); gl.uniform2f(L.uPeriod, 1, 1); gl.uniform1f(L.uPointSize, 1);
    gl.uniform1i(L.uSampler, 0); gl.uniform1i(L.uPageTable, 1);
    gl.vertexAttrib4f(1, 0.5, 0.5, 1, 1); gl.vertexAttrib2f(2, 0, 0);
    function paint(color, alpha, unlit) { gl.uniform3fv(L.uColor, color); gl.uniform1f(L.uAlpha, alpha); gl.uniform1f(L.uUnlit, unlit ? 1 : 0); }

    if (R.grid && !view) {
      gl.enable(gl.BLEND); gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
      gl.uniform1f(L.uFade, 1); gl.uniform3fv(L.uCenter, R.grid.center); gl.uniform1f(L.uReach, R.grid.reach);
      paint(col.grid, 1, true);
      gl.bindVertexArray(R.grid.vao); gl.drawArrays(gl.LINES, 0, R.grid.count);
      gl.uniform1f(L.uFade, 0); gl.disable(gl.BLEND);
    }

    var selected = false, recolor = view && !view.isolated && S.exHover && S.exHover.recolor;
    function drawSurfaces(mesh, surfaces, detail) {
      gl.bindVertexArray(mesh.vao);
      var ov = view ? null : S.override, tri = ov && ov.mode === 'vt';
      for (var i = 0; i < surfaces.length; i++) {
        var s = surfaces[i];
        if (s.hidden || !s.count) continue;
        var t = view ? S.textures[lower(explorerMaterial(view, s))] : (S.view.tex ? surfaceTexture(S, s) : null);
        if (detail && s.selected !== selected) {
          selected = s.selected;
          // Tint the resident selection, including the repaired corners, in one pass.
          var tint = recolor ? col.points : col.sel;
          gl.uniform4f(L.uSelection, tint[0], tint[1], tint[2], selected && !view.isolated ? (recolor ? 0.42 : 0.33) : 0);
        }
        if (t && t.tex) {
          gl.activeTexture(gl.TEXTURE0); gl.bindTexture(gl.TEXTURE_2D, t.tex);
          gl.uniform1f(L.uTex, 1);
          gl.uniform1f(L.uTri, tri ? 1 : 0);
          if (!tri && t.pages && t.pageTex) {
            gl.activeTexture(gl.TEXTURE1); gl.bindTexture(gl.TEXTURE_2D, t.pageTex);
            gl.uniform1f(L.uPages, 1);
            gl.uniform1f(L.uPageGrid, t.pages.grid);
            gl.uniform3f(L.uPageTile, t.pages.tile, t.pages.border, t.pages.core);
            gl.uniform2f(L.uPageAtlas, t.pages.cols * t.pages.tile, t.pages.rows * t.pages.tile);
          } else {
            gl.uniform1f(L.uPages, 0);
          }
          var per = tri ? periods(ov) : {x: 1, y: 1};
          gl.uniform2f(L.uPeriod, per.x, per.y);
          gl.uniform2f(L.uOffset, ov ? ov.offset[0] : 0, ov ? ov.offset[1] : 0);
          paint(col.solid, 1, false);
        } else {
          gl.uniform1f(L.uTex, 0); gl.uniform1f(L.uTri, 0); gl.uniform1f(L.uPages, 0); gl.uniform2f(L.uOffset, 0, 0);
          paint(col.solid, 1, false);
        }
        gl.drawElements(gl.TRIANGLES, s.count, gl.UNSIGNED_INT, s.first * 4);
      }
      gl.activeTexture(gl.TEXTURE1); gl.bindTexture(gl.TEXTURE_2D, null);
      gl.activeTexture(gl.TEXTURE0); gl.bindTexture(gl.TEXTURE_2D, null);
      gl.uniform1f(L.uTex, 0); gl.uniform1f(L.uTri, 0); gl.uniform1f(L.uPages, 0); gl.uniform2f(L.uOffset, 0, 0);
    }
    var m = S.mesh, M = R.mesh;
    // A world overview welds vertices to fit a distant view. Drawing it over
    // the original triangles in flight can drag UVs across nearby surfaces.
    if (m && M && !(view && (view.fly || view.isolated || S.exHidden || radius >= S.radius * 4))) {
      gl.bindVertexArray(M.vao);
      if (m.points) {
        gl.uniform1f(L.uPointSize, 3 * dpr); gl.uniform1f(L.uRound, 1);
        paint(col.points, 1, true);
        gl.drawArrays(gl.POINTS, 0, m.vertexCount);
        gl.uniform1f(L.uRound, 0); gl.uniform1f(L.uPointSize, 1);
      } else if (M.ebo) {
        gl.enable(gl.POLYGON_OFFSET_FILL); gl.polygonOffset(1, 1);
        var surfaces = m.surfaces.length ? m.surfaces : [{first: 0, count: m.idx.length, material: ''}];
        gl.uniform1f(L.uDetailRadius, radius);
        drawSurfaces(M, surfaces, false);
        gl.uniform1f(L.uDetailRadius, 0);
        gl.disable(gl.POLYGON_OFFSET_FILL);
        if (!view && S.view.wire && M.wvao) {
          gl.enable(gl.BLEND); gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
          gl.bindVertexArray(M.wvao); gl.vertexAttrib4f(1, 0.5, 0.5, 1, 1);
          paint(col.text, 0.4, true);
          gl.drawElements(gl.LINES, M.wcount, gl.UNSIGNED_INT, 0);
          gl.disable(gl.BLEND);
        }
      }
    }
    if (view && S.stream) {
      // Keep full-resolution sampling nearby. Atlas pages have their own
      // borders and never sample across tiles through a shared mip chain.
      var level = 0;
      S.stream.draw(function (mesh, surfaces, lod) {
        if (level !== lod) { level = lod || 0; gl.uniform1f(L.uMipBias, level * 0.5); }
        drawSurfaces(mesh, surfaces, true);
      });
      gl.uniform4f(L.uSelection, 0, 0, 0, 0);
      gl.uniform1f(L.uExposure, 1);
    }
    if (R.wire && !view) {
      if (R.wire.fvao && R.wire.fcount) {
        gl.enable(gl.BLEND); gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
        gl.enable(gl.POLYGON_OFFSET_FILL); gl.polygonOffset(1, 1);
        gl.bindVertexArray(R.wire.fvao); gl.vertexAttrib4f(1, 0.5, 0.5, 1, 1);
        paint(col.coll, 0.25, true);
        gl.drawElements(gl.TRIANGLES, R.wire.fcount, gl.UNSIGNED_INT, 0);
        gl.disable(gl.POLYGON_OFFSET_FILL); gl.disable(gl.BLEND);
      }
      gl.bindVertexArray(R.wire.vao); gl.vertexAttrib4f(1, 0.5, 0.5, 1, 1);
      paint(col.coll, 1, true);
      gl.drawElements(gl.LINES, R.wire.count, gl.UNSIGNED_INT, 0);
    }
    gl.enable(gl.BLEND); gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
    if (!view && S.view.coll && R.coll) {
      gl.disable(gl.DEPTH_TEST); gl.uniform1f(L.uDash, 1);
      gl.bindVertexArray(R.coll.vao); gl.vertexAttrib4f(1, 0.5, 0.5, 1, 1);
      paint(col.coll, 0.95, true);
      gl.drawElements(gl.LINES, R.coll.count, gl.UNSIGNED_INT, 0);
      gl.uniform1f(L.uDash, 0); gl.enable(gl.DEPTH_TEST);
    }
    gl.disable(gl.DEPTH_TEST);
    gl.bindVertexArray(R.lines.vao); gl.vertexAttrib4f(1, 0.5, 0.5, 1, 1); gl.vertexAttrib2f(2, 0, 0);
    function lines(arr, color, alpha) {
      if (!arr.length) return;
      gl.bindBuffer(gl.ARRAY_BUFFER, R.lines.vbo); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(arr), gl.DYNAMIC_DRAW);
      paint(color, alpha, true); gl.drawArrays(gl.LINES, 0, arr.length / 3);
    }
    if (view && S.exHover && S.exHover.vao) {
      gl.enable(gl.DEPTH_TEST);
      gl.enable(gl.POLYGON_OFFSET_FILL); gl.polygonOffset(-1, -1);
      // Some draws repeat an indexed triangle. Blend the tinted overlay just
      // once at each depth, even when the source contains coincident copies.
      gl.depthFunc(gl.LESS);
      gl.bindVertexArray(S.exHover.vao);
      paint(col.points, 0.42, true);
      gl.drawArrays(gl.TRIANGLES, 0, S.exHover.vertices);
      gl.depthFunc(gl.LEQUAL);
      gl.disable(gl.POLYGON_OFFSET_FILL);
      gl.bindVertexArray(R.lines.vao);
      gl.disable(gl.DEPTH_TEST);
    }
    S.exPainted = view && S.exHover ? S.exHover.token : 0;
    function dots(arr, color, size) {
      if (!arr.length) return;
      gl.bindBuffer(gl.ARRAY_BUFFER, R.lines.vbo); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(arr), gl.DYNAMIC_DRAW);
      gl.uniform1f(L.uPointSize, size * dpr); gl.uniform1f(L.uRound, 1);
      paint(color, 1, true); gl.drawArrays(gl.POINTS, 0, arr.length / 3);
      gl.uniform1f(L.uRound, 0); gl.uniform1f(L.uPointSize, 1);
    }
    var sel = S.sel;
    if (S.view.bones && S.rig) {
      var seg = [], pts = [], hot = [], P = S.pose, rig = S.rig;
      for (var j = 0; j < rig.nj; j++) {
        var x = P[j * 12 + 3], y = P[j * 12 + 7], z = P[j * 12 + 11], pj = rig.parents[j];
        pts.push(x, y, z);
        if (pj >= 0 && pj < rig.nj) seg.push(P[pj * 12 + 3], P[pj * 12 + 7], P[pj * 12 + 11], x, y, z);
        if (sel && sel.kind === 'bone' && sel.index === j) hot.push(x, y, z);
      }
      lines(seg, col.bones, 0.9); dots(pts, col.bones, 5); dots(hot, col.sel, 10);
    }
    if (S.view.tags && S.tags.length) {
      var tseg = [], tpts = [], thot = [];
      for (var ti = 0; ti < S.tags.length; ti++) {
        var tw = tagWorld(S, ti), tp = tagParent(S, ti);
        tpts.push(tw[0], tw[1], tw[2]);
        if (tp >= 0) tseg.push(S.pose[tp * 12 + 3], S.pose[tp * 12 + 7], S.pose[tp * 12 + 11], tw[0], tw[1], tw[2]);
        if (sel && sel.kind === 'tag' && sel.index === ti) thot.push(tw[0], tw[1], tw[2]);
      }
      lines(tseg, col.tags, 0.7); dots(tpts, col.tags, 8); dots(thot, col.sel, 12);
    }
    gl.enable(gl.DEPTH_TEST); gl.disable(gl.BLEND);
    gl.bindVertexArray(null);
  }
  function markDirty(S) {
    if (S.dead || S.raf) return;
    S.raf = requestAnimationFrame(function (now) { S.raf = 0; frame(S, now); });
  }

  /* ------------------------------------------------------------------ data */
  function unpackMesh(d) {
    if (d.positions === undefined || !d.vertexCount) return null;
    var m = {points: !!d.points, skinned: !!d.skinned, surfaces: d.surfaces || [], vertexCount: d.vertexCount | 0,
      pos: f32(d.positions), nrm: b64(d.normals), uv: f32(d.uvs), idx: u32(d.indices),
      pieces: Array.isArray(d.pieces) ? d.pieces : [], pieceIds: d.pieceIds ? u16(d.pieceIds) : null};
    if (m.nrm.length < m.vertexCount * 4) m.nrm = new Uint8Array(m.vertexCount * 4);
    if (m.uv.length < m.vertexCount * 2) m.uv = new Float32Array(m.vertexCount * 2);
    if (m.skinned) {
      m.jnt = u16(d.joints); m.wgt = b64(d.weights);
      m.basePos = new Float32Array(m.pos); m.baseNrm = new Uint8Array(m.nrm);
      if (m.jnt.length < m.vertexCount * 4 || m.wgt.length < m.vertexCount * 4) m.skinned = false;
    } else if (m.pieces.length > 1 && m.pieceIds && m.pieceIds.length >= m.vertexCount) {
      m.basePos = new Float32Array(m.pos);
    }
    return m;
  }
  /* A detached mesh may be carried by one animated child of a stationary origin.
     Find its actual driver from the weights, without relying on asset names. */
  function rigidDriver(m, rig) {
    if (!m || !m.skinned || !rig || rig.nj > 4) return -1;
    var driver = -1;
    for (var i = 0; i < m.vertexCount * 4; i++) if (m.wgt[i]) {
      if (driver >= 0 && driver !== m.jnt[i]) return -1;
      driver = m.jnt[i];
    }
    return driver >= 0 && driver < rig.nj ? driver : -1;
  }
  function unpackRig(r) {
    var rig = {name: r.name || '', nj: r.jointCount | 0, names: r.joints || [], parents: r.parents || [],
      bind: f32(r.bind), inv: f32(r.invBind), index: {}};
    if (rig.bind.length < rig.nj * 12 || rig.inv.length < rig.nj * 12) return null;
    for (var j = 0; j < rig.nj; j++) rig.index[lower(rig.names[j])] = j;
    rig.depth = [];
    for (j = 0; j < rig.nj; j++) { var p = rig.parents[j]; rig.depth[j] = p >= 0 && p < j ? rig.depth[p] + 1 : 0; }
    return rig;
  }
  function unpackWire(w) {
    return {pos: f32(w.positions), edges: u32(w.edges), triangles: w.triangles ? u32(w.triangles) : null,
      vertexCount: w.vertexCount | 0, edgeCount: w.edgeCount | 0, triangleCount: w.triangleCount | 0, areas: w.areas | 0};
  }
  function boundsOf(S, d) {
    var b = d.bounds;
    if (b && b.length === 6 && b[3] >= b[0]) return b.slice();
    if (S.rig) {
      var P = S.rig.bind, out = [Infinity, Infinity, Infinity, -Infinity, -Infinity, -Infinity];
      for (var j = 0; j < S.rig.nj; j++) for (var k = 0; k < 3; k++) {
        var v = P[j * 12 + k * 4 + 3];
        if (v < out[k]) out[k] = v;
        if (v > out[k + 3]) out[k + 3] = v;
      }
      if (out[3] >= out[0]) return out;
    }
    return [-32, -32, 0, 32, 32, 64];
  }
  function frameCamera(S) {
    var b = S.bounds;
    S.cam.target = [(b[0] + b[3]) / 2, (b[1] + b[4]) / 2, (b[2] + b[5]) / 2];
    var c = S.ui.canvas, aspect = c && c.clientWidth && c.clientHeight ? c.clientWidth / c.clientHeight : 1;
    var angle = Math.atan(Math.tan(Math.PI / 8) * Math.min(1, aspect));
    S.cam.distance = Math.max(S.radius * 1.06 / Math.sin(angle), 4);
    S.cam.yaw = 0.75; S.cam.pitch = 0.48;
    markDirty(S);
  }

  /* ------------------------------------------------------------------ pose and skinning */
  function tagParent(S, i) {
    var t = S.tags[i];
    if (!S.rig || !t || !t.parent) return -1;
    var j = S.rig.index[lower(t.parent)];
    return j === undefined ? -1 : j;
  }
  function tagWorld(S, i) {
    var t = S.tags[i], tr = t.trans || [0, 0, 0], j = tagParent(S, i);
    return j >= 0 ? point34(S.pose, j * 12, tr[0], tr[1], tr[2]) : [tr[0], tr[1], tr[2]];
  }
  function chunkFor(S, f) {
    for (var k in S.chunks) {
      var c = S.chunks[k];
      if (f >= c.start && f < c.start + c.count) return c;
    }
    return null;
  }
  /* Lower limb controls in MD6 clips are goal transforms and pole rotations.
     Solve in model space before skinning. Preserve directly animated chains
     on skeletons without these controls, and leave the bind pose untouched. */
  function legChains(rig) {
    var chains = [];
    ['left', 'right'].forEach(function (side) {
      var ix = rig.index, thigh = ix[side+'upleg'], shin = ix[side+'leg'], foot = ix[side+'foot'];
      var target = ix['rig_leg_'+side+'_target'], pole = ix['rig_leg_'+side+'_pole'];
      if ([thigh,shin,foot,target,pole].some(function (i) { return i === undefined; }) ||
          rig.parents[foot] !== shin || rig.parents[shin] !== thigh || rig.parents[thigh] < 0) return;
      var links = [thigh,shin,foot], followers = [];
      for (var j = 0; j < rig.nj; j++) {
        if (links.indexOf(j) >= 0 || j === target || j === pole) continue;
        var k = rig.parents[j];
        while (k >= 0 && k < j) {
          if (links.indexOf(k) >= 0) { followers.push([j,k]); break; }
          if (rig.parents[k] >= k) break;
          k = rig.parents[k];
        }
      }
      chains.push({thigh:thigh, shin:shin, foot:foot, target:target, pole:pole, followers:followers});
    });
    return chains;
  }
  function minus(a,b) { return [a[0]-b[0], a[1]-b[1], a[2]-b[2]]; }
  function offset(a,b,s) { return [a[0]+b[0]*s, a[1]+b[1]*s, a[2]+b[2]*s]; }
  function origin(p,j) { var o = j*12; return [p[o+3], p[o+7], p[o+11]]; }
  function column(p,j,i) { var o = j*12+i; return [p[o], p[o+4], p[o+8]]; }
  function rotateTo(from,to) {
    var a = normalize(from), b = normalize(to), axis = cross(a,b), c = dot(a,b);
    if (c < -0.99999) {
      var normal = normalize(cross(a, Math.abs(a[0]) < 0.9 ? [1,0,0] : [0,1,0]));
      return function (v) { return offset(offset([0,0,0], normal, 2*dot(normal,v)),v,-1); };
    }
    return function (v) {
      var w = cross(axis,v);
      return offset(offset(v,w,1), cross(axis,w), 1/(1+c));
    };
  }
  function solveLegs(rig, P) {
    if (!rig.legs) rig.legs = legChains(rig);
    rig.legs.forEach(function (l) {
      var B = rig.bind, a = origin(P,l.thigh), b = origin(P,l.shin), f = origin(P,l.foot), goal = origin(P,l.target);
      var targetParent = rig.parents[l.target];
      if (targetParent < 0 || Math.hypot.apply(null,minus(goal,origin(P,targetParent))) < 0.001) return;
      var reach = minus(goal,a), len = Math.hypot.apply(null,reach), axis = normalize(reach);
      var u = minus(origin(B,l.shin),origin(B,l.thigh)), v = minus(origin(B,l.foot),origin(B,l.shin));
      var upper = Math.hypot.apply(null,u), lower = Math.hypot.apply(null,v);
      if (len < 0.001 || upper < 0.001 || lower < 0.001) return;
      var dist = Math.min(upper+lower, Math.max(Math.abs(upper-lower),len));
      var along = (upper*upper-lower*lower+dist*dist)/(2*dist);
      var height = Math.sqrt(Math.max(0,upper*upper-along*along));
      var rest = normalize(minus(origin(B,l.foot),origin(B,l.thigh)));
      var bend = offset(u,rest,-dot(u,rest));
      var parent = rig.parents[l.thigh], guide = [0,0,0];
      for (var i = 0; i < 3; ++i) guide = offset(guide,column(P,parent,i),dot(column(B,parent,i),bend));
      guide = normalize(offset(guide,axis,-dot(axis,guide)));
      if (dot(guide,guide) < 0.5) guide = normalize(cross(axis, Math.abs(axis[1]) < 0.9 ? [0,1,0] : [1,0,0]));
      var pp = rig.parents[l.pole], y = column(P,l.pole,1);
      var swivel = pp < 0 ? 0 : Math.atan2(dot(y,column(P,pp,2)),dot(y,column(P,pp,1)));
      var dir = offset(offset([0,0,0],guide,Math.cos(swivel)),cross(axis,guide),Math.sin(swivel));
      var knee = offset(offset(a,axis,along),dir,height), ankle = offset(a,axis,dist);
      var upperRot = rotateTo(minus(b,a),minus(knee,a)), lowerRot = rotateTo(minus(f,b),minus(ankle,knee));
      var basis = [0,1,2].map(function (i) { return normalize(column(P,l.foot,i)); });
      function footRot(vec) {
        var r = [0,0,0];
        for (var i = 0; i < 3; ++i) r = offset(r,column(P,l.target,i),dot(basis[i],vec));
        return r;
      }
      function move(j,prev,next,rotate) {
        var o = j*12, pos = offset(next,rotate(minus(origin(P,j),prev)),1);
        for (var i = 0; i < 3; ++i) {
          var r = rotate(column(P,j,i));
          P[o+i] = r[0]; P[o+4+i] = r[1]; P[o+8+i] = r[2]; P[o+4*i+3] = pos[i];
        }
      }
      move(l.thigh,a,a,upperRot); move(l.shin,b,knee,lowerRot); move(l.foot,f,ankle,footRot);
      l.followers.forEach(function (pair) {
        if (pair[1] === l.foot) move(pair[0],f,ankle,footRot);
        else if (pair[1] === l.shin) move(pair[0],b,knee,lowerRot);
        else move(pair[0],a,a,upperRot);
      });
    });
  }
  function applyPose(S) {
    var rig = S.rig;
    if (!rig) return;
    var src = null, off = 0;
    if (S.view.tpose || S.clipIndex < 0) src = rig.bind;
    else {
      var c = chunkFor(S, S.frame);
      if (!c) return;               /* keep the last pose until the frames arrive */
      src = c.world; off = (S.frame - c.start) * rig.nj * 12;
      if (src.length < off + rig.nj * 12) return;
    }
    var P = S.pose;
    for (var i = 0; i < rig.nj * 12; i++) P[i] = src[off + i];
    if (S.inPlace && src !== rig.bind && rig.nj) {
      // Leave vertical motion intact on articulated rigs so a jump remains a jump.
      var pivot = S.driver >= 0 ? S.driver * 12 : 0;
      var dx = P[pivot + 3] - rig.bind[pivot + 3], dy = P[pivot + 7] - rig.bind[pivot + 7];
      var dz = S.driver >= 0 ? P[pivot + 11] - rig.bind[pivot + 11] : 0;
      for (var j = 0; j < rig.nj; j++) {
        P[j * 12 + 3] -= dx; P[j * 12 + 7] -= dy; P[j * 12 + 11] -= dz;
      }
    }
    if (src !== rig.bind && S.anim && !S.anim.additive) solveLegs(rig, P);
    skin(S);
    if (S.gl && S.mesh && S.mesh.skinned && S.bounds) {
      var key = src === rig.bind ? 'bind' : S.clipIndex + '/' + S.inPlace;
      if (S.floorClip !== key) {
        var z = S.bounds[2], minZ = Infinity;
        if (src !== rig.bind && S.driver >= 0) {
          // Ground the entire rotation, not just the mesh's rest orientation.
          z = rigidFloor(S, c);
        } else if (src !== rig.bind && rig.legs && rig.legs.length && S.frame === 0) {
          for (var v = 2; v < S.mesh.pos.length; v += 3) minZ = Math.min(minZ, S.mesh.pos[v]);
          if (Math.abs(minZ - z) < S.radius * 0.055) z = minZ;
        }
        S.floorClip = key;
        S.floorZ = z - Math.max(0.02, S.radius * 0.001);
        if (S.gl.grid) { S.gl.gl.deleteBuffer(S.gl.grid.vbo); S.gl.gl.deleteVertexArray(S.gl.grid.vao); }
        S.gl.grid = glGrid(S.gl, S);
      }
    }
    glSkinUpload(S);
    markDirty(S);
  }
  function rigidFloor(S, chunk) {
    var rig = S.rig, o = S.driver * 12, p = S.mesh.basePos, min = Infinity;
    var K = new Float32Array(12), stride = rig.nj * 12;
    // Bound work on large props. The sphere centred on the bone encloses every rotation.
    var envelope = p.length * chunk.count > 3000000 || chunk.count < S.anim.frames;
    var reach = 0;
    if (envelope) for (var v = 0; v < p.length; v += 3) {
      reach = Math.max(reach, Math.hypot(p[v] - rig.bind[o + 3], p[v + 1] - rig.bind[o + 7], p[v + 2] - rig.bind[o + 11]));
    }
    for (var f = 0; f < chunk.count; f++) {
      var at = f * stride + o;
      var drop = S.inPlace ? chunk.world[at + 11] - rig.bind[o + 11] : 0;
      if (envelope) { min = Math.min(min, chunk.world[at + 11] - drop - reach); continue; }
      mul34(chunk.world, at, rig.inv, o, K, 0);
      for (var i = 0; i < p.length; i += 3)
        min = Math.min(min, p[i] * K[8] + p[i + 1] * K[9] + p[i + 2] * K[10] + K[11] - drop);
    }
    return isFinite(min) ? min : S.bounds[2];
  }
  function skin(S) {
    var m = S.mesh, rig = S.rig;
    if (!m || !m.skinned || !rig) return;
    var nj = rig.nj, K = S.skinMats, P = S.pose, inv = rig.inv;
    for (var j = 0; j < nj; j++) mul34(P, j * 12, inv, j * 12, K, j * 12);
    var bp = m.basePos, bn = m.baseNrm, out = m.pos, on = m.nrm, J = m.jnt, W = m.wgt, n = m.vertexCount;
    for (var v = 0; v < n; v++) {
      var v3 = v * 3, v4 = v * 4, x = bp[v3], y = bp[v3 + 1], z = bp[v3 + 2];
      var nx = bn[v4] / 127.5 - 1, ny = bn[v4 + 1] / 127.5 - 1, nz = bn[v4 + 2] / 127.5 - 1;
      var ox = 0, oy = 0, oz = 0, qx = 0, qy = 0, qz = 0, ws = 0;
      for (var k = 0; k < 4; k++) {
        var wt = W[v4 + k], jj = J[v4 + k];
        if (!wt || jj >= nj) continue;
        var o = jj * 12;
        ox += wt * (K[o] * x + K[o + 1] * y + K[o + 2] * z + K[o + 3]);
        oy += wt * (K[o + 4] * x + K[o + 5] * y + K[o + 6] * z + K[o + 7]);
        oz += wt * (K[o + 8] * x + K[o + 9] * y + K[o + 10] * z + K[o + 11]);
        qx += wt * (K[o] * nx + K[o + 1] * ny + K[o + 2] * nz);
        qy += wt * (K[o + 4] * nx + K[o + 5] * ny + K[o + 6] * nz);
        qz += wt * (K[o + 8] * nx + K[o + 9] * ny + K[o + 10] * nz);
        ws += wt;
      }
      if (!ws) { out[v3] = x; out[v3 + 1] = y; out[v3 + 2] = z; continue; }
      out[v3] = ox / ws; out[v3 + 1] = oy / ws; out[v3 + 2] = oz / ws;
      var len = Math.sqrt(qx * qx + qy * qy + qz * qz) || 1;
      on[v4] = Math.round((qx / len * 0.5 + 0.5) * 255);
      on[v4 + 1] = Math.round((qy / len * 0.5 + 0.5) * 255);
      on[v4 + 2] = Math.round((qz / len * 0.5 + 0.5) * 255);
    }
  }

  /* ------------------------------------------------------------------ clips and playback */
  function requestChunk(S, start) {
    if (S.clipIndex < 0 || S.chunks[start] || S.chunkPending[start]) return;
    var clip = S.clips[S.clipIndex], gen = S.clipGen;
    S.chunkPending[start] = 1;
    S.ctx.request('inspect', {action: 'pose', args: {skeleton: S.skeleton, anim: clip.anim, start: start, count: POSE_CHUNK}}, function (res) {
      if (S.dead || gen !== S.clipGen) return;
      delete S.chunkPending[start];
      if (!res.ok) {
        if (/stand-in|_defaulted_/i.test(res.error || '')) {
          var resume = S.playing;
          S.clips = S.clips.filter(function (item) { return item.anim !== clip.anim; });
          S.clipIndex = -1; S.clipGen++; S.playing = false;
          if (S.clips.length) { fillClips(S); selectClip(S, 0, resume); }
          else { S.ctx.showTransport(false); applyPose(S); syncToolbar(S); }
          return;
        }
        S.animError = res.error || 'This clip could not be played.';
        S.playing = false;
        syncTransport(S); S.ctx.refreshInspector();
        return;
      }
      var d = res.data || {};
      S.animError = '';
      S.anim = {frames: Math.max(1, d.frames | 0), fps: d.fps > 0 ? d.fps : 30, additive:!!d.additive, motion:d.rootMotion};
      if (S.anim.frames <= 1) S.playing = false;
      S.chunks[d.start | 0] = {start: d.start | 0, count: d.count | 0, world: f32(d.world)};
      var keys = Object.keys(S.chunks);
      while (keys.length > POSE_CHUNKS_KEPT) {          /* drop the chunk farthest from the playhead */
        var far = keys[0];
        keys.forEach(function (k) { if (Math.abs(+k - S.frame) > Math.abs(+far - S.frame)) far = k; });
        delete S.chunks[far];
        keys = Object.keys(S.chunks);
      }
      var first = !S.clipReady;
      S.clipReady = true;
      syncTransport(S);
      applyPose(S);
      if (first) S.ctx.refreshInspector();
      if (S.playing) markDirty(S);
    });
  }
  function selectClip(S, i, play) {
    if (i < 0 || i >= S.clips.length) return;
    S.clipIndex = i; S.clipGen++; S.chunks = {}; S.chunkPending = {}; S.anim = null; S.clipReady = false;
    if (S.ui.clip) S.ui.clip.setTitle(S.clips[i].display || S.clips[i].label);
    S.time = 0; S.frame = 0; S.animError = '';
    S.playing = !!play;
    S.floorClip = null;
    if (S.view.tpose) { S.view.tpose = false; setPressed(S.ui.t_tpose, false); }
    requestChunk(S, 0);
    syncTransport(S);
    S.ctx.refreshInspector();
  }
  function setFrame(S, f) {
    var frames = S.anim ? S.anim.frames : 1;
    f = Math.max(0, Math.min(frames - 1, f | 0));
    S.frame = f;
    var start = Math.floor(f / POSE_CHUNK) * POSE_CHUNK;
    if (!S.chunks[start]) requestChunk(S, start);
    var next = start + POSE_CHUNK;
    if (next < frames && f > next - 40) requestChunk(S, next);
    applyPose(S);
    syncReadout(S);
  }
  function frame(S, now) {
    if (S.dead || S.hidden) return;
    if (S.playing && S.anim && !S.view.tpose) {
      var dt = S.lastTick ? Math.min(0.25, (now - S.lastTick) / 1000) : 0;
      S.lastTick = now;
      var frames = S.anim.frames, fps = S.anim.fps, length = frames / fps;
      S.time += dt * S.speed;
      if (S.time >= length) {
        if (S.loop) S.time = S.time % length;
        else { S.time = (frames - 1) / fps; S.playing = false; syncTransport(S); }
      }
      var f = Math.min(frames - 1, Math.floor(S.time * fps));
      if (f !== S.frame) setFrame(S, f);
    } else S.lastTick = 0;
    draw(S);
    if (S.playing) markDirty(S);
  }
  function setPlaying(S, on) {
    if (!S.clips.length || S.clipIndex < 0) return;
    if (on && S.view.tpose) { S.view.tpose = false; setPressed(S.ui.t_tpose, false); applyPose(S); }
    if (on && S.anim && !S.loop && S.frame >= S.anim.frames - 1) { S.time = 0; setFrame(S, 0); }
    S.playing = !!on && (!S.anim || S.anim.frames > 1);
    S.lastTick = 0;
    syncTransport(S);
    markDirty(S);
  }

  /* ------------------------------------------------------------------ textures */
  function variantPairs(S) { var v = S.variants[S.skin]; return v && v.pairs ? v.pairs : []; }
  function effMaterial(S, s) {
    if (S.override) return S.override.name;
    var m = s.material || '', pairs = variantPairs(S), lm = lower(m);
    for (var i = 0; i < pairs.length; i++) if (lower(pairs[i][0]) === lm) return pairs[i][1];
    return m;
  }
  function surfaceTexture(S, s) { var t = S.textures[lower(effMaterial(S, s))]; return t && t.tex ? t : null; }
  function wantTextures(S) {
    var m = S.mesh;
    if (!m || m.points) return;
    var names = [];
    if (S.override) names.push(S.override.name);
    else for (var i = 0; i < m.surfaces.length && names.length < MAX_TEXTURES; i++) {
      if (m.surfaces[i].hidden) continue;
      var n = effMaterial(S, m.surfaces[i]);
      if (n && names.indexOf(n) < 0) names.push(n);
    }
    names.forEach(function (n) { loadTexture(S, n); });
  }
  function loadTexture(S, name, transient) {
    var key = lower(name);
    if (S.textures[key]) return;
    S.textures[key] = {name:name, state:'loading', transient:!!transient};
    if (transient) S.texQueue.unshift(key);
    else S.texQueue.push(key);
    pumpTextures(S);
  }
  function pumpTextures(S) {
    while (!S.dead && S.texInFlight < TEX_IN_FLIGHT && S.texQueue.length) {
      var key = S.texQueue.shift(), entry = S.textures[key];
      if (!entry) continue;
      S.texInFlight++;
      (function (entry) {
        var id = S.ctx.request('inspect', {action: 'material_tex', args: {material: entry.name, size: TEX_SIZE}}, function (res) {
          S.texInFlight--;
          if (entry.disposed) { pumpTextures(S); return; }
          if (res.ok && res.data && res.data.uri) loadImage(S, entry, res.data.uri, res.data.pages || null);
          else if (!S.ctx.localFile && /virtual texture/i.test(res.error || '')) { S.previewQueue.push(entry); nextPreview(S); }
          else { entry.state = 'none'; entry.why = res.error || ''; textureChanged(S, entry); }
          pumpTextures(S);
        });
        if (!id) S.texInFlight--;
      })(entry);
    }
  }
  function textureChanged(S, entry) {
    if (S.explorer && S.explorer.active()) S.explorer.refresh();
    else if (!entry.transient) S.ctx.refreshInspector();
  }
  function loadImage(S, entry, uri, pages) {
    if (entry.disposed) return;
    entry.uri = uri;
    entry.pages = pages || null;
    if (typeof Image === 'undefined') { entry.state = 'ok'; S.ctx.refreshInspector(); return; }
    var img = new Image();
    img.onload = function () {
      if (S.dead || entry.disposed) return;
      entry.img = img; entry.state = 'ok';
      if (S.gl) {
        entry.tex = glTexture(S.gl, img, !!entry.pages);
        entry.pageTex = entry.pages ? glPageTable(S.gl, entry.pages) : null;
      }
      markDirty(S); textureChanged(S, entry);
    };
    img.onerror = function () { if (!S.dead && !entry.disposed) { entry.state = 'none'; textureChanged(S, entry); } };
    img.src = uri;
  }
  /* Virtual-textured pixels: the page's preview pipeline, one material at a time. */
  function nextPreview(S) {
    if (S.dead || S.preview || !S.previewQueue.length) return;
    var entry = S.previewQueue.shift();
    S.preview = {entry: entry};
    S.ctx.post({cmd: 'requestPreview', name: entry.name, assetKind: KIND_MATERIAL});
  }
  function endPreview(S, ok, uri, why) {
    var p = S.preview;
    if (!p) return;
    S.preview = null;
    if (ok) loadImage(S, p.entry, uri);
    else if (!p.entry.disposed) { p.entry.state = 'none'; p.entry.why = why || 'No preview for this material.'; textureChanged(S, p.entry); }
    nextPreview(S);
  }
  /* ------------------------------------------------------------------ skins and the Try sub-tool */
  function publishApply(S) {
    var v = S.variants[S.skin], o = S.override;
    S.ctx.setApplyState({
      skinIndex: S.skin >= 0 ? (v && typeof v.index === 'number' ? v.index : S.skin) : -1,
      skinName: v ? v.name : '',
      override: o ? {name: o.name, mode: o.mode, rect: o.mode === 'vt' ? o.rect : null, period: o.period, bloom: o.bloom} : null
    });
  }
  function setSkin(S, i) {
    S.skin = i >= 0 && i < S.variants.length ? i : -1;
    wantTextures(S);
    publishApply(S);
    markDirty(S);
    S.ctx.refreshInspector();
  }
  function rectOf(name) {
    try { if (typeof abRectOf === 'function') { var r = abRectOf(name); if (r) return {w: r.w, h: r.h, x: r.x, y: r.y}; } } catch (e) { /* page helper absent */ }
    return null;
  }
  function hasDecl(name) {
    try {
      if (typeof abXplatOf === 'function') { var x = abXplatOf(name); if (x) return !!x.d; }
      if (typeof abHasDecl === 'function') return !!abHasDecl(name);
    } catch (e) { /* page helper absent */ }
    return true;
  }
  function periods(o) {
    var r = o.rect, base = o.period || RAMP_DEFAULT;
    if (!r || !r.w || !r.h || r.w === r.h) return {x: base, y: base};
    return r.w > r.h ? {x: base, y: base * (r.h / r.w)} : {x: base * (r.w / r.h), y: base};
  }
  function tryMaterial(S, name) {
    var rect = rectOf(name), decl = hasDecl(name);
    S.override = {name: name, rect: rect, mode: rect ? 'vt' : (decl ? 'material' : 'vt'), period: RAMP_DEFAULT,
      bloom: BLOOM_DEFAULT, offset: [0, 0], decl: decl, rectState: rect ? 'ok' : 'asking'};
    if (!rect) S.ctx.post({cmd: 'materialRect', name: name});
    loadTexture(S, name);
    publishApply(S);
    markDirty(S);
    S.ctx.refreshInspector();
  }
  function clearOverride(S) {
    S.override = null;
    wantTextures(S);
    publishApply(S);
    markDirty(S);
    S.ctx.refreshInspector();
  }
  function catalogNames(S) {
    var out = [];
    try { if (typeof abNames !== 'undefined' && abNames && abNames.material) out = abNames.material; } catch (e) { out = []; }
    if (!out.length && S.catalog) out = S.catalog;
    if (!out.length && !S.catalogAsked) {
      S.catalogAsked = true;
      S.ctx.post({cmd: 'listAssets', assetKind: KIND_MATERIAL});
    }
    return out;
  }
  function xplatNames() {
    try { if (typeof AB_XPLAT_NAMES !== 'undefined' && AB_XPLAT_NAMES) return AB_XPLAT_NAMES; } catch (e) { /* absent */ }
    return [];
  }
  function pickerHits(S) {
    var q = lower(S.picker.query).trim(), hits = [], seen = {};
    function take(list, xp) {
      for (var i = 0; i < list.length && hits.length < PICKER_HITS; i++) {
        var n = list[i], ln = lower(n);
        if (seen[ln] || (q && ln.indexOf(q) < 0)) continue;
        seen[ln] = 1; hits.push({name: n, xplat: xp});
      }
    }
    take(xplatNames(), true);
    take(catalogNames(S), false);
    return hits;
  }
  function renderHits(S) {
    var box = S.ui.hits;
    if (!box) return;
    box.innerHTML = '';
    var hits = pickerHits(S);
    if (!hits.length) {
      box.appendChild(h('p', {cls: 'ab-description', text: S.catalog || xplatNames().length
        ? 'Nothing matches that search.' : 'Reading the material list...'}));
      return;
    }
    hits.forEach(function (it) {
      var on = S.override && lower(S.override.name) === lower(it.name);
      box.appendChild(h('button', {type: 'button', cls: 'btn ab-model-hit', 'aria-pressed': on ? 'true' : 'false',
        title: 'Try ' + it.name + ' on the model', 'data-ab-model-hit': it.name,
        onclick: function () { tryMaterial(S, it.name); }},
        [h('span', {text: it.name}), it.xplat ? h('span', {cls: 'ab-model-tag', text: 'Cross-platform'}) : null]));
    });
  }

  /* ------------------------------------------------------------------ canvas input */
  function bindCanvas(S) {
    var c = S.ui.canvas, drag = null;
    function rect() { return c.getBoundingClientRect(); }
    c.addEventListener('contextmenu', function (e) { e.preventDefault(); });
    c.addEventListener('pointerdown', function (e) {
      drag = {id: e.pointerId, x: e.clientX, y: e.clientY, sx: e.clientX, sy: e.clientY, button: e.button,
        shift: !!e.shiftKey && !!S.override, moved: false};
      if (c.setPointerCapture) try { c.setPointerCapture(e.pointerId); } catch (err) { /* capture is optional */ }
      if (c.focus) c.focus();
      e.preventDefault();
    });
    c.addEventListener('pointermove', function (e) {
      if (!drag || drag.id !== e.pointerId) return;
      var dx = e.clientX - drag.x, dy = e.clientY - drag.y;
      drag.x = e.clientX; drag.y = e.clientY;
      if (Math.abs(e.clientX - drag.sx) + Math.abs(e.clientY - drag.sy) > CLICK_SLOP) drag.moved = true;
      if (drag.shift && S.override) {
        var o = S.override;
        o.offset[0] = ((o.offset[0] - dx / 240) % 1 + 1) % 1;
        o.offset[1] = ((o.offset[1] - dy / 240) % 1 + 1) % 1;
        syncOffset(S);
      } else if (drag.button === 1 || drag.button === 2) pan(S, dx, dy);
      else {
        S.cam.yaw -= dx * 0.009;
        S.cam.pitch = Math.max(-1.35, Math.min(1.35, S.cam.pitch + dy * 0.009));
      }
      markDirty(S);
    });
    function end(e) {
      if (!drag || drag.id !== e.pointerId) return;
      var was = drag;
      drag = null;
      if (c.releasePointerCapture) try { c.releasePointerCapture(e.pointerId); } catch (err) { /* already released */ }
      if (!was.moved && was.button === 0 && e.type === 'pointerup') {
        var r = rect(), hit = pick(S, e.clientX - r.left, e.clientY - r.top);
        if (hit) selectItem(S, hit.kind, hit.index);
      }
    }
    c.addEventListener('pointerup', end);
    c.addEventListener('pointercancel', end);
    c.addEventListener('wheel', function (e) {
      S.cam.distance *= Math.exp(e.deltaY * 0.0012);
      S.cam.distance = Math.max(S.radius * 0.05, Math.min(S.radius * 40, S.cam.distance));
      markDirty(S);
      e.preventDefault();
    }, {passive: false});
    c.addEventListener('dblclick', function (e) { frameCamera(S); e.preventDefault(); });
    c.addEventListener('keydown', function (e) {
      var k = e.key, done = true;
      if (k === 'ArrowLeft') S.cam.yaw += 0.12;
      else if (k === 'ArrowRight') S.cam.yaw -= 0.12;
      else if (k === 'ArrowUp') S.cam.pitch = Math.min(1.35, S.cam.pitch + 0.1);
      else if (k === 'ArrowDown') S.cam.pitch = Math.max(-1.35, S.cam.pitch - 0.1);
      else if (k === '+' || k === '=') S.cam.distance = Math.max(S.radius * 0.05, S.cam.distance * 0.85);
      else if (k === '-' || k === '_') S.cam.distance = Math.min(S.radius * 40, S.cam.distance / 0.85);
      else if (k === 'Home') frameCamera(S);
      else if (k === ' ' && S.clips.length) setPlaying(S, !S.playing);
      else done = false;
      if (done) { e.preventDefault(); markDirty(S); }
    });
    c.addEventListener('webglcontextlost', function (e) {
      e.preventDefault();
      S.gl = null;
      if (S.clearHover) S.clearHover();
      if (S.stream) S.stream.reset();
      for (var k in S.textures) S.textures[k].tex = null;
    });
    c.addEventListener('webglcontextrestored', function () {
      S.gl = glInit(c);
      glUpload(S);
      markDirty(S);
    });
  }
  function pan(S, dx, dy) {
    var c = S.cam, cp = Math.cos(c.pitch);
    var fwd = normalize([-Math.cos(c.yaw) * cp, -Math.sin(c.yaw) * cp, -Math.sin(c.pitch)]);
    var right = normalize(cross(fwd, [0, 0, 1])), up = cross(right, fwd), k = c.distance * 0.0016;
    for (var i = 0; i < 3; i++) c.target[i] += -right[i] * dx * k + up[i] * dy * k;
  }
  /* The bone or tag nearest a canvas point (CSS pixels), within PICK_RADIUS. Tags win ties. */
  function pick(S, x, y) {
    if (!S.rig && !S.tags.length) return null;
    var r = S.ui.canvas.getBoundingClientRect(), w = r.width, hgt = r.height;
    if (w < 2 || hgt < 2) return null;
    var vp = camera(S, w, hgt).vp, best = null, bestD = PICK_RADIUS * PICK_RADIUS;
    function consider(kind, index, p, bias) {
      var s = project(vp, p, w, hgt);
      if (!s) return;
      var d = (s[0] - x) * (s[0] - x) + (s[1] - y) * (s[1] - y) - bias;
      if (d < bestD) { bestD = d; best = {kind: kind, index: index}; }
    }
    if (S.view.tags) for (var i = 0; i < S.tags.length; i++) consider('tag', i, tagWorld(S, i), 16);
    if (S.view.bones && S.rig) for (var j = 0; j < S.rig.nj; j++)
      consider('bone', j, [S.pose[j * 12 + 3], S.pose[j * 12 + 7], S.pose[j * 12 + 11]], 0);
    return best;
  }
  function selectItem(S, kind, index) {
    S.sel = {kind: kind, index: index};
    if (kind === 'bone' && !S.view.bones) { S.view.bones = true; setPressed(S.ui.t_bones, true); }
    if (kind === 'tag' && !S.view.tags) { S.view.tags = true; setPressed(S.ui.t_tags, true); }
    markDirty(S);
    S.ctx.refreshInspector();
  }

  function pref(ctx, key, def) { return ctx && typeof ctx.getPref === 'function' ? ctx.getPref(key, def) : def; }
  function savePref(ctx, key, val) { if (ctx && typeof ctx.setPref === 'function') ctx.setPref(key, val); }

  function applyExplode(S) {
    var m = S.mesh;
    if (!m || !m.basePos || !m.pieceIds || m.pieces.length < 2) return;
    var b = S.bounds || [0, 0, 0, 0, 0, 0];
    var cx = (b[0] + b[3]) * 0.5, cy = (b[1] + b[4]) * 0.5, cz = (b[2] + b[5]) * 0.5;
    var scale = S.view.explode ? 0.55 : 0;
    var bp = m.basePos, out = m.pos, pid = m.pieceIds, pcs = m.pieces, n = m.vertexCount;
    for (var v = 0; v < n; v++) {
      var p = pid[v], v3 = v * 3;
      if (scale && p < pcs.length && pcs[p].trans) {
        var tr = pcs[p].trans;
        out[v3] = bp[v3] + (tr[0] - cx) * scale;
        out[v3 + 1] = bp[v3 + 1] + (tr[1] - cy) * scale;
        out[v3 + 2] = bp[v3 + 2] + (tr[2] - cz) * scale;
      } else {
        out[v3] = bp[v3]; out[v3 + 1] = bp[v3 + 1]; out[v3 + 2] = bp[v3 + 2];
      }
    }
    if (S.gl && S.gl.mesh) {
      var gl = S.gl.gl;
      gl.bindBuffer(gl.ARRAY_BUFFER, S.gl.mesh.pos);
      gl.bufferSubData(gl.ARRAY_BUFFER, 0, m.pos);
    }
  }

  /* ------------------------------------------------------------------ toolbar and transport */
  function toggle(S, key) {
    S.view[key] = !S.view[key];
    if (key !== 'explode') savePref(S.ctx, 'model.' + key, S.view[key]);
    setPressed(S.ui['t_' + key], S.view[key]);
    if (key === 'tpose') {
      if (S.view.tpose) { S.playing = false; syncTransport(S); }
      applyPose(S);
    }
    if (key === 'explode') applyExplode(S);
    if (key === 'coll' && S.view.coll) loadCollision(S);
    markDirty(S);
  }
  function syncToolbar(S) {
    var m = S.mesh, tri = !!(m && !m.points && m.idx.length);
    var isSpace = S.profile === 'space';
    function show(key, on) { var b = S.ui['t_' + key]; if (b) b.hidden = !on; }
    show('explore', !!S.explorer);
    if (S.ui.t_explore) S.ui.t_explore.textContent = S.exWorld ? 'Explore' : 'Expand';
    show('tex', tri); show('wire', tri);
    show('coll', S.profile !== 'rig' && !!(S.collisionPath || S.collision));
    show('explode', !!(m && m.pieces && m.pieces.length > 1 && m.pieceIds));
    show('bones', !isSpace && !!S.rig);
    show('tags', !isSpace && S.tags.length > 0);
    show('tpose', !isSpace && !!S.rig && S.clips.length > 0);
    for (var k in S.view) setPressed(S.ui['t_' + k], S.view[k]);
  }
  function renderToolbarInto(el, S) {
    function tog(key, label, title) {
      var b = h('button', {type: 'button', cls: 'btn tl-tool', 'aria-pressed': S.view[key] ? 'true' : 'false', title: title,
        'data-ab-model': key, text: label, onclick: function () { toggle(S, key); }});
      S.ui['t_' + key] = b;
      b.hidden = true;
      return b;
    }
    el.appendChild(tog('tex', 'Textured', 'Show the model with its own materials, or the material you are trying'));
    el.appendChild(tog('wire', 'Wireframe', 'Draw the triangle edges over the model'));
    S.ui.t_explore = h('button', {type:'button', cls:'btn tl-tool', 'data-ab-model':'explore',
      text:S.exWorld ? 'Explore' : 'Expand', onclick:function () {
        if (!S.explorer) return;
        if (!S.exWorld) S.inlineCam = Object.assign({}, S.cam, {target:S.cam.target.slice()});
        S.explorer.open(S.exWorld);
      }});
    S.ui.t_explore.hidden = !S.explorer;
    el.appendChild(S.ui.t_explore);
    if (S.profile !== 'rig') {
      el.appendChild(tog('coll', 'Collision (cm)', 'Overlay the collision shape the player and demons collide with'));
      el.appendChild(tog('explode', 'Explode Pieces', 'Spread breakable pieces apart to inspect each piece'));
    }
    if (S.profile !== 'space') {
      el.appendChild(tog('bones', 'Bones', 'Show the skeleton; click a bone to inspect it'));
      el.appendChild(tog('tags', 'Attach Tags', 'Show the attach tags props and effects bind to; click one to inspect it'));
      el.appendChild(tog('tpose', 'T-Pose', 'Show the bind pose instead of the animation'));
    }
    el.appendChild(h('span', {cls: 'tl-tool-sep'}));
    var reset = h('button', {type: 'button', cls: 'btn tl-tool', title: 'Frame the whole model again (Home)',
      'data-ab-model': 'reset', text: 'Reset Camera', onclick: function () { frameCamera(S); }});
    if (S.ctx.iconSvg) {
      reset.className = 'btn icon icon-button tl-tool';
      reset.setAttribute('aria-label', 'Reset camera');
      reset.innerHTML = S.ctx.iconSvg('rotate-ccw');
    }
    el.appendChild(reset);
  }
  function buildTransport(S, host) {
    if (!host || S.profile === 'space') return;
    var ui = S.ui;
    ui.play = h('button', {type: 'button', cls: 'btn icon icon-button tl-tool ab-model-play', 'data-ab-model': 'play',
      'aria-label': 'Play the clip', title: 'Play or pause the clip (Space on the view)',
      html: S.ctx.iconSvg('play'), onclick: function () { setPlaying(S, !S.playing); }});
    ui.play._shIconKey = 'play';
    ui.clip = combo(S, 'trCombos', {
      cls: 'ab-model-clip', up: true, ariaLabel: 'Animation clip', title: 'Animation clip',
      attrs: {'data-ab-model': 'clip'}, options: [], value: String(S.clipIndex),
      onChange: function (v) { selectClip(S, +v, S.playing || !S.clipReady); }
    });
    ui.copyClip = h('button', {type: 'button', cls: 'btn icon icon-button tl-tool', 'data-ab-model': 'copyClip',
      html: S.ctx.iconSvg('copy'), 'aria-label': 'Copy clip path', title: 'Copy the selected animation path', onclick: function () {
        var clip = S.clips[S.clipIndex];
        if (clip) S.ctx.copy(clip.label);
      }});
    ui.scrub = h('input', {type: 'range', cls: 'ab-model-scrub', 'data-ab-model': 'scrub', min: '0', max: '0', step: '1', value: '0',
      'aria-label': 'Frame', title: 'Scrub through the frames',
      oninput: function () {
        var f = +ui.scrub.value;
        if (S.playing) { S.playing = false; syncTransport(S); }
        S.time = f / (S.anim ? S.anim.fps : 30);
        setFrame(S, f);
      }});
    ui.speed = combo(S, 'trCombos', {
      cls: 'ab-model-speed', up: true, ariaLabel: 'Playback speed', title: 'Playback speed',
      attrs: {'data-ab-model': 'speed'},
      options: SPEEDS.map(function (s) { return {value: s, label: s + 'x'}; }), value: String(S.speed),
      onChange: function (v) { S.speed = parseFloat(v) || 1; savePref(S.ctx, 'model.speed', S.speed); }
    });
    ui.loop = h('button', {type: 'button', cls: 'btn icon icon-button tl-tool ab-model-loop', 'data-ab-model': 'loop',
      'aria-pressed': S.loop ? 'true' : 'false', 'aria-label': 'Repeat the clip', title: 'Repeat the clip',
      html: S.ctx.iconSvg('repeat'), onclick: function () { S.loop = !S.loop; savePref(S.ctx, 'model.loop', S.loop); setPressed(ui.loop, S.loop); }});
    ui.inPlace = h('button', {type: 'button', cls: 'btn tl-tool', 'data-ab-model': 'inplace', 'aria-pressed': S.inPlace ? 'true' : 'false',
      title: 'Hold the root in place so a run or leap stays in view', text: 'In place',
      onclick: function () { S.inPlace = !S.inPlace; savePref(S.ctx, 'model.inPlace', S.inPlace); setPressed(ui.inPlace, S.inPlace); applyPose(S); }});
    ui.readout = h('span', {cls: 'ab-model-readout', 'data-ab-model': 'readout', 'aria-live': 'off'});
    ui.choice = h('div', {cls: 'ab-model-choice'}, [ui.clip, ui.copyClip]);
    ui.controls = h('div', {cls: 'ab-model-controls'}, [ui.play, ui.loop, ui.scrub, ui.speed, ui.inPlace, ui.readout]);
    ui.tr = host;
    host.appendChild(ui.choice); host.appendChild(ui.controls);
  }
  function fillClips(S) {
    var sel = S.ui.clip;
    if (!sel || !sel.setOptions) return;
    sel.setOptions(S.clips.map(function (c, i) { return {value: String(i), label: c.display || c.label, title: c.label + "\n" + c.anim}; }));
    sel.value = String(S.clipIndex);
  }
  function syncTransport(S) {
    var ui = S.ui;
    if (!ui.play) return;
    var key = S.playing ? 'pause' : 'play';
    if (ui.play._shIconKey !== key) {
      ui.play._shIconKey = key;
      ui.play.innerHTML = S.ctx.iconSvg(S.playing ? 'pause' : 'play');
    }
    ui.play.title = S.playing ? 'Pause the clip (Space on the view)' : 'Play the clip (Space on the view)';
    ui.play.setAttribute('aria-label', S.playing ? 'Pause the clip' : 'Play the clip');
    ui.play.disabled = S.clipIndex < 0 || !!S.animError || !S.anim;
    var moving = S.anim && S.anim.frames > 1 && !S.animError;
    ui.choice.hidden = S.clips.length <= 1;
    ui.controls.hidden = !moving;
    ui.tr.hidden = ui.controls.hidden && ui.choice.hidden;
    ui.inPlace.hidden = !S.mesh && !S.rig;
    if (ui.clip) ui.clip.value = String(S.clipIndex);
    if (ui.scrub) { ui.scrub.max = String(S.anim ? S.anim.frames - 1 : 0); ui.scrub.disabled = !S.anim; }
    syncReadout(S);
  }
  function syncReadout(S) {
    var ui = S.ui;
    if (ui.scrub && document.activeElement !== ui.scrub) ui.scrub.value = String(S.frame);
    if (!ui.readout) return;
    if (!S.anim || S.animError) { ui.readout.textContent = ''; return; }
    ui.readout.textContent = (S.frame + 1) + ' / ' + S.anim.frames;
    ui.readout.title = ui.scrub.title = 'Frame ' + ui.readout.textContent + ' at ' + (S.frame / S.anim.fps).toFixed(2) + ' s';
  }
  function syncOffset(S) {
    if (S.ui.offset && S.override) S.ui.offset.textContent = offsetText(S.override);
  }
  function offsetText(o) { return 'UV offset ' + o.offset[0].toFixed(2) + ', ' + o.offset[1].toFixed(2); }

  /* ------------------------------------------------------------------ loading */
  function showMessage(S, title, text) {
    var m = S.ui.msg;
    if (!m) return;
    m.innerHTML = '';
    if (!title) { m.hidden = true; return; }
    m.hidden = false;
    m.appendChild(h('strong', {text: title}));
    if (text) m.appendChild(h('p', {text: text}));
  }
  function onMesh(S, res) {
    S.loading = false;
    if (!res.ok) {
      S.error = res.error || 'The model could not be read.';
      showMessage(S, 'This model cannot be shown.', S.error);
      S.ctx.refreshInspector();
      return;
    }
    var d = res.data || {};
    S.data = d;
    S.mesh = unpackMesh(d);
    S.rig = S.profile !== 'space' && d.rig ? unpackRig(d.rig) : null;
    S.tags = S.profile !== 'space' && Array.isArray(d.tags) ? d.tags : [];
    S.variants = S.profile !== 'space' && Array.isArray(d.variants) ? d.variants : [];
    S.skeleton = S.profile !== 'space' ? (d.skeleton || (S.rig ? S.rig.name : '')) : '';
    if (d.wire) {
      if (S.mesh) S.collision = unpackWire(d.wire);      /* a breakable's piece hulls */
      else S.primaryWire = unpackWire(d.wire);            /* a clip model is its own geometry */
    }
    (d.related || []).forEach(function (r) { if (r.type === 'clipmodel' && !S.collisionPath) S.collisionPath = r.path; });
    if (S.rig) {
      S.pose = new Float32Array(S.rig.bind);
      S.skinMats = new Float32Array(S.rig.nj * 12);
    }
    S.driver = rigidDriver(S.mesh, S.rig);
    S.bounds = boundsOf(S, d);
    var b = S.bounds;
    S.radius = Math.max(1, 0.5 * Math.sqrt((b[3] - b[0]) * (b[3] - b[0]) + (b[4] - b[1]) * (b[4] - b[1]) + (b[5] - b[2]) * (b[5] - b[2])));
    if (!S.mesh && S.rig) S.view.bones = true;
    if (!S.mesh && !S.rig && S.tags.length) S.view.tags = true;
    if (S.ctx.type === 'skeleton' && S.rig) S.view.bones = true;
    if (S.variants.length && S.ctx.type === 'skin') S.skin = 0;
    if (S.view.coll && S.collisionPath && !S.collision) loadCollision(S);
    glUpload(S);
    frameCamera(S);
    installExplorer(S);
    wantTextures(S);
    syncToolbar(S);
    if (S.ctx.localFile && d.anim && !S.rig)
      showMessage(S, 'Skeleton unavailable', d.skeleton ? 'Playback needs ' + d.skeleton + '.' : 'This clip has no matching skeleton.');
    else if (!S.mesh && !S.primaryWire && !S.rig && !S.tags.length) showMessage(S, 'Nothing to draw', 'This asset holds no geometry or skeleton.');
    else if (!S.gl) showMessage(S, '3D view unavailable', 'This view needs WebGL2. The details are in the inspector.');
    else showMessage(S, '', '');
    if (d.emptyMesh && S.ui.note) S.ui.note.textContent = 'No mesh: tags only';
    if (S.skin >= 0) publishApply(S);
    if (S.profile !== 'space' && (S.rig || d.anim)) S.ctx.request('inspect', {action: 'anims'}, function (r) { onAnims(S, r); });
    S.ctx.refreshHeader();
    S.ctx.refreshInspector();
  }
  function onAnims(S, res) {
    if (!res.ok) {
      showMessage(S, 'Animation clips unavailable', res.error || 'The animation clips could not be read.');
      return;
    }
    var d = res.data || {};
    if (d.animWeb && d.animWeb !== S.ctx.path && Array.isArray(S.data.related) &&
        !S.data.related.some(function (r) { return r.type === 'animation' && r.path === d.animWeb; })) {
      S.data.related.push({type: 'animation', path: d.animWeb, label: 'Animation web'});
    }
    var clips = (d.clips || []).filter(function (c) { return c && c.anim && !/(^|\/)_(?:defaulted_|default)(?:\.md6anim)?$/i.test(c.anim); });
    S.clipCount = clips.length;
    S.clips = clips.flatMap(function (c) {
      var alias = c.name && !/\.md6anim$/i.test(c.name) ? c.name : c.anim.split('/').pop().replace(/\.md6anim$/i, '');
      return (c.paths && c.paths.length ? c.paths : [alias]).map(function (label) {
        return {name: c.name, anim: c.anim, label: label};
      });
    });
    var counts = new Map();
    S.clips.forEach(function (c) { counts.set(c.label, (counts.get(c.label) || 0) + 1); });
    S.clips.forEach(function (c) {
      if (counts.get(c.label) > 1) c.display = c.label + '  (' + c.name + ')';
    });
    if (!S.variants.length && Array.isArray(d.variants)) S.variants = d.variants;
    if (!S.rig || !S.clips.length) { syncToolbar(S); S.ctx.refreshInspector(); return; }
    var first = 0;
    if (S.ctx.type !== 'animation') {
      for (var i = 0; i < S.clips.length; i++) if (/idle/i.test(S.clips[i].name || S.clips[i].anim) && !/additive/i.test(S.clips[i].anim)) { first = i; break; }
    }
    S.clipIndex = first;
    fillClips(S);
    S.ctx.showTransport(true);
    syncToolbar(S);
    selectClip(S, first, !S.view.tpose);
  }
  function loadCollision(S) {
    if (S.collision || S.collisionAsked || !S.collisionPath) return;
    S.collisionAsked = true;
    S.ctx.request('inspect', {action: 'mesh', assetKind: KIND_CLIPMODEL | (S.ctx.assetKind & SOURCE_FLAGS), name: S.collisionPath}, function (res) {
      if (!res.ok || !res.data || !res.data.wire) {
        S.collisionNote = res.error || 'The collision shape holds no edges.';
        S.ctx.refreshInspector();
        return;
      }
      S.collision = unpackWire(res.data.wire);
      if (S.gl) S.gl.coll = glWire(S.gl, S.collision);
      markDirty(S);
      S.ctx.refreshInspector();
    });
  }

  /* ------------------------------------------------------------------ inspector */
  function stat(label, value, mono) { return [h('dt', {text: label}), h('dd', {cls: mono ? 'ab-model-mono' : '', text: value})]; }
  function statsCard(S) {
    var d = S.data, rows = [], m = S.mesh;
    var fmt = {md6: 'Skinned model (md6)', lwo: 'Static model', bmodel: 'Brush model', particle: 'Particle mesh',
      dmodel: 'Breakable pieces', cm: 'Collision shape', anim: 'Animation clip', skeleton: 'Skeleton', skins: 'Skins',
      animWeb: 'Animation web', articulatedFigure: 'Ragdoll'}[d.format] || d.format || '';
    if (fmt) rows.push(stat('Kind', fmt));
    if (m && !m.points) {
      var tris = m.idx.length / 3;
      rows.push(stat('Triangles', thousands(tris) + (d.clustered ? ' (simplified from ' + thousands(d.sourceTriangles) + ')' : '')));
      rows.push(stat('Vertices', thousands(m.vertexCount)));
      rows.push(stat('Surfaces', String(m.surfaces.length) + (d.hiddenSurfaces ? ' (' + d.hiddenSurfaces + ' damage or highlight, hidden)' : '')));
    } else if (m) rows.push(stat('Points', thousands(m.vertexCount)));
    if (S.primaryWire) {
      if (S.primaryWire.triangleCount) rows.push(stat('Faces', thousands(S.primaryWire.triangleCount)));
      rows.push(stat('Edges', thousands(S.primaryWire.edgeCount)));
      rows.push(stat('Areas', String(S.primaryWire.areas)));
    }
    if (S.bounds && (m || S.primaryWire)) {
      var b = S.bounds;
      rows.push(stat('Size', num(b[3] - b[0]) + ' x ' + num(b[4] - b[1]) + ' x ' + num(b[5] - b[2]) + ' u', true));
    }
    if (d.blendShapeCount) rows.push(stat('Blend shapes', String(d.blendShapeCount)));
    if (S.rig) rows.push(stat('Bones', String(S.rig.nj)));
    if (S.tags.length) rows.push(stat('Attach tags', String(S.tags.length)));
    if (d.format === 'dmodel' && (d.pieceCount || (S.collision && S.mesh)))
      rows.push(stat('Pieces', String(d.pieceCount || S.collision.areas)));
    else if (S.collisionPath) rows.push(stat('Collision', leaf(S.collisionPath), true));
    if (S.clips.length) rows.push(stat('Clips', thousands(S.clips.length)));
    if (d.anim) {
      rows.push(stat('Frames', thousands(d.anim.frames) + ' at ' + d.anim.fps + ' fps'));
      rows.push(stat('Length', num(d.anim.duration) + ' s'));
      rows.push(stat('Animated bones', String(d.anim.animatedJoints)));
      if (d.anim.additive) rows.push(stat('Blend mode', 'Additive'));
      if (d.anim.rootMotion && d.anim.rootMotion.hasMotion) rows.push(stat('Root motion', num(d.anim.rootMotion.distance) + ' u'));
      if (d.anim.userChannels) rows.push(stat('User channels', String(d.anim.userChannels)));
    }
    var kids = [h('dl', {cls: 'ab-model-stats'}, [].concat.apply([], rows))];
    if (d.emptyMesh) kids.push(h('p', {cls: 'ab-model-foot-note', text: 'Its mesh holds no geometry; the game uses it for its tags.'}));
    if (S.collisionNote) kids.push(h('p', {cls: 'ab-model-foot-note', text: S.collisionNote}));
    if (!S.gl && S.data) kids.push(h('p', {cls: 'ab-model-foot-note', text: 'The 3D view needs WebGL2, which this window does not offer.'}));
    return card(DETAIL_TITLES[S.ctx.type] || 'Model details', kids, 'ab-model-card ab-model-meta');
  }
  function surfaceCard(S) {
    var kids = [], m = S.mesh;
    if (S.profile !== 'space' && S.variants.length) {
      var opts = [{value: '-1', label: 'Original materials'}].concat(S.variants.map(function (v, i) { return {value: String(i), label: v.name}; }));
      kids.push(field('Skin', combo(S, 'inspCombos', {
        attrs: {'data-ab-model': 'skin'}, ariaLabel: 'Skin', title: 'Skin', options: opts, value: String(S.skin),
        onChange: function (v) { setSkin(S, +v); }
      }), 'Swaps the model\'s materials to one of its skins. Apply and Place write it as the entity\'s skin.'));
    }
    if (m && m.surfaces.length) {
      var list = h('ul', {cls: 'ab-model-surfaces'}), mapTexture = false, missing = false;
      m.surfaces.forEach(function (s) {
        if (s.hidden) return;
        var t = S.textures[lower(effMaterial(S, s))];
        if (t && t.pages) mapTexture = true;
        if (t && t.state === 'none') missing = true;
      });
      if (missing) kids.push(h('p', {cls: 'ab-model-foot-note', text:
        'Some textures could not be previewed. Check the material names and files before placing this model.'}));
      if (mapTexture) kids.push(h('p', {cls: 'ab-model-foot-note', text:
        'This texture covers a whole map. For a separate prop, keep the original map UVs and surface patches or use the prop\'s own material and UVs.'}));
      m.surfaces.slice(0, 24).forEach(function (s) {
        var mat = S.override ? S.override.name : effMaterial(S, s), t = S.textures[lower(mat)];
        list.appendChild(h('li', {title: t && t.why ? mat + ' - ' + t.why : mat}, [h('span', {text: s.name}), h('span', {cls: 'ab-model-mat',
          text: (s.hidden ? '(hidden) ' : '') + (mat || 'no material') + (t && t.state === 'none' ? ' - no texture' : '')})]));
      });
      if (m.surfaces.length > 24) list.appendChild(h('li', {cls: 'ab-model-surf-more', text: (m.surfaces.length - 24) + ' more surfaces'}));
      kids.push(list);
    }
    if (!S.ctx.localFile && m && !m.points && m.idx.length) {
      var hasModal = typeof S.ctx.openMaterialPicker === 'function';
      function openTry() {
        if (hasModal) {
          S.ctx.openMaterialPicker({
            targetLabel: leaf(S.ctx.path),
            current: S.override ? S.override.name : '',
            onPick: function (name) { if (name) tryMaterial(S, name); }
          });
        } else {
          S.picker.open = !S.picker.open;
          if (!S.picker.open) S.picker.focus = false;
          S.ctx.refreshInspector();
        }
      }
      if (!S.override) {
        kids.push(h('button', {type: 'button', cls: 'btn ab-model-try-btn', 'data-ab-model': 'try',
          'aria-expanded': (!hasModal && S.picker.open) ? 'true' : 'false',
          title: 'Wrap another material or virtual texture onto this model', text: 'Try material...',
          onclick: openTry}));
      }
      if (!hasModal && S.picker.open) kids.push(pickerSearchBlock(S));
      if (S.override) kids.push(overrideControlsBlock(S, openTry));
    }
    var st = S.ctx.getApplyState(), carry = [];
    if (typeof st.skinIndex === 'number' && st.skinIndex >= 0) carry.push('skin ' + st.skinIndex + (st.skinName ? ' (' + st.skinName + ')' : ''));
    if (st.override) carry.push((st.override.mode === 'vt' ? 'Virtual Mapping ' : 'Custom Material ') + st.override.name);
    if (carry.length) kids.push(h('p', {cls: 'ab-model-foot-note', 'data-ab-model': 'carry', text: 'Apply and Place also write: ' + carry.join('; ') + '.'}));
    return card('Surface & Material', kids, 'ab-model-card ab-model-sandbox');
  }
  function searchBox(inputEl, ctx) {
    var ico = ctx && typeof ctx.iconSvg === 'function' ? ctx.iconSvg('search') : '';
    var wrap = h('div', {cls: 'search-field ab-model-search'});
    if (ico) wrap.innerHTML = ico;
    wrap.appendChild(inputEl);
    return wrap;
  }
  function pickerSearchBlock(S) {
    var search = h('input', {type: 'text', 'data-ab-model': 'search', placeholder: 'Filter materials and textures...',
      'aria-label': 'Search materials and textures', value: S.picker.query,
      oninput: function () { S.picker.query = search.value; renderHits(S); },
      onfocus: function () { S.picker.focus = true; },
      onblur: function () { setTimeout(function () { if (search.isConnected !== false && document.activeElement !== search) S.picker.focus = false; }, 0); }});
    S.ui.search = search;
    S.ui.hits = h('div', {cls: 'ab-model-hits', role: 'list'});
    renderHits(S);
    if (S.picker.focus) setTimeout(function () { if (!S.dead && S.ui.search === search && search.focus) search.focus(); }, 0);
    return h('div', {cls: 'ab-sect ab-model-picker'}, [
      searchBox(search, S.ctx),
      S.ui.hits
    ]);
  }
  function overrideControlsBlock(S, onChangePick) {
    var o = S.override, kids = [];
    kids.push(h('div', {cls: 'ab-model-active-mat'}, [
      h('span', {cls: 'ab-model-active-name', title: o.name, text: o.name}),
      h('div', {cls: 'ab-model-active-actions'}, [
        h('button', {type: 'button', cls: 'btn', 'data-ab-model': 'try', title: 'Choose another material or virtual texture',
          text: 'Change...', onclick: onChangePick}),
        h('button', {type: 'button', cls: 'btn', 'data-ab-model': 'clear', title: 'Put the model\'s own materials back',
          text: 'Clear', onclick: function () { clearOverride(S); }})
      ])
    ]));
    var modes = [{value: 'vt', label: 'Virtual Mapping (tiles across the model)', disabled: !o.rect},
                 {value: 'material', label: 'Custom Material (by name, on its own UVs)', disabled: !o.decl}];
    kids.push(field('Use as', combo(S, 'inspCombos', {
      attrs: {'data-ab-model': 'mode'}, ariaLabel: 'Use as', title: 'How the material goes on the model',
      options: modes, value: o.mode,
      onChange: function (v) { o.mode = v; publishApply(S); markDirty(S); S.ctx.refreshInspector(); }
    }),
      o.rectState === 'asking' ? 'Looking up where this texture lives in the virtual texture...'
        : !o.rect ? 'This texture has no virtual texture rectangle, so it goes on by name.'
        : !o.decl ? 'SnapMap cannot load this one by name, so it tiles as a virtual texture.' : null));
    if (o.mode === 'vt') {
      kids.push(field('Tile every', combo(S, 'inspCombos', {
        attrs: {'data-ab-model': 'ramp'}, ariaLabel: 'Tile every', title: 'Tile every',
        options: RAMP_RATES.map(function (r) { return {value: String(r), label: r + ' units'}; }), value: String(o.period),
        onChange: function (v) { o.period = +v; publishApply(S); markDirty(S); }
      }), 'Distance between texture repeats on the surface.'));
      kids.push(field('Bloom mask', combo(S, 'inspCombos', {
        attrs: {'data-ab-model': 'bloom'}, ariaLabel: 'Bloom mask', title: 'Bloom mask',
        options: BLOOM_VALUES.map(function (v) { return {value: String(v), label: String(v)}; }), value: String(o.bloom),
        onChange: function (v) { o.bloom = +v; publishApply(S); }
      }), 'How emissive the surface is in game. 100 is a good default.'));
    }
    S.ui.offset = h('span', {'data-ab-model': 'offset', text: offsetText(o)});
    kids.push(h('p', {cls: 'ab-description'}, [S.ui.offset,
      '. Hold Shift and drag on the model to slide the tile. The offset previews alignment only; the game places a virtual texture by world position.']));
    return h('div', {cls: 'ab-sect ab-model-picker'}, kids);
  }
  function itemRows(S) {
    var q = lower(S.filter).trim(), rows = [];
    S.tags.forEach(function (t, i) {
      if (!q || lower(t.name).indexOf(q) >= 0 || lower(t.parent).indexOf(q) >= 0) rows.push({kind: 'tag', index: i, name: t.name, depth: 0});
    });
    if (S.rig) for (var j = 0; j < S.rig.nj; j++) {
      var n = S.rig.names[j];
      if (!q || lower(n).indexOf(q) >= 0) rows.push({kind: 'bone', index: j, name: n, depth: q ? 0 : Math.min(S.rig.depth[j], 10)});
    }
    return rows;
  }
  function skeletonCard(S) {
    var filter = h('input', {type: 'text', 'data-ab-model': 'filter', placeholder: 'Filter bones and tags...',
      'aria-label': 'Filter bones and tags', value: S.filter,
      oninput: function () { S.filter = filter.value; fillList(); }});
    var list = h('div', {cls: 'ab-model-list', role: 'list', 'data-ab-model': 'list'});
    function fillList() {
      list.innerHTML = '';
      var rows = itemRows(S);
      rows.slice(0, LIST_ROWS).forEach(function (r) {
        var on = S.sel && S.sel.kind === r.kind && S.sel.index === r.index;
        var b = h('button', {type: 'button', cls: 'btn ab-model-item' + (r.kind === 'tag' ? ' ab-model-tagitem' : ''),
          'aria-pressed': on ? 'true' : 'false', 'data-ab-model-item': r.kind + ':' + r.index,
          title: (r.kind === 'tag' ? 'Attach tag ' : 'Bone ') + r.name, onclick: function () { selectItem(S, r.kind, r.index); }},
          [h('span', {cls: 'ab-model-dot'}), h('span', {text: r.name})]);
        if (r.depth) b.style.setProperty('--ab-model-depth', String(r.depth));
        list.appendChild(b);
      });
      if (rows.length > LIST_ROWS) list.appendChild(h('p', {cls: 'ab-description', text: 'Showing ' + LIST_ROWS + ' of ' + rows.length + '; filter to find the rest.'}));
      if (!rows.length) list.appendChild(h('p', {cls: 'ab-description', text: 'Nothing matches that filter.'}));
    }
    fillList();
    var kids = [searchBox(filter, S.ctx), list];
    var det = selectionDetail(S);
    if (det) kids.push(det);
    return card('Skeleton & Attach Tags', kids, 'ab-model-card');
  }
  function selectionDetail(S) {
    var sel = S.sel;
    if (!sel) return null;
    var rows = [], name;
    if (sel.kind === 'bone' && S.rig && sel.index < S.rig.nj) {
      var j = sel.index, P = S.pose, p = S.rig.parents[j], world = [P[j * 12 + 3], P[j * 12 + 7], P[j * 12 + 11]];
      name = S.rig.names[j];
      rows.push(stat('Bone', name + ' (#' + j + ')'));
      rows.push(stat('Parent', p >= 0 ? S.rig.names[p] : 'none (root)'));
      rows.push(stat('Local', vec(p >= 0 ? local34(P, p * 12, world) : world)));
      rows.push(stat('World', vec(world)));
    } else if (sel.kind === 'tag' && S.tags[sel.index]) {
      var t = S.tags[sel.index];
      name = t.name;
      rows.push(stat('Tag', t.name));
      rows.push(stat('Bone', t.parent || 'none'));
      if (t.prop) rows.push(stat('Prop', t.prop));
      rows.push(stat('Offset', vec(t.trans || [0, 0, 0])));
      rows.push(stat('World', vec(tagWorld(S, sel.index))));
    } else return null;
    return h('div', {cls: 'ab-sect', 'data-ab-model': 'detail'}, [
      h('dl', {cls: 'ab-model-stats'}, [].concat.apply([], rows)),
      h('div', {cls: 'ab-model-actions'}, [
        h('button', {type: 'button', cls: 'btn', 'data-ab-model': 'copyName', title: 'Copy ' + name, text: 'Copy name',
          onclick: function () { S.ctx.copy(name); }}),
        h('button', {type: 'button', cls: 'btn', 'data-ab-model': 'copyLua', title: 'Copy a Lua snippet that reads this ' + sel.kind + ' or attaches to it',
          text: 'Copy Lua Pose / Attach', onclick: function () { S.ctx.copy(luaSnippet(S)); }})])]);
  }
  function luaSnippet(S) {
    var sel = S.sel, model = (S.data && (S.data.md6 || S.data.mesh)) || S.ctx.path;
    if (!sel) return '';
    if (sel.kind === 'tag') {
      var t = S.tags[sel.index].name;
      return '-- Attach tag "' + t + '" on ' + model + '\n'
        + '-- `owner` wears this model; `prop` is the entity to attach.\n'
        + 'local pos, facing = owner:tag("' + t + '")\n'
        + 'prop:bind_to_tag(owner, "' + t + '", true)\n';
    }
    var j = S.rig.names[sel.index];
    return '-- Bone "' + j + '" on ' + model + '\n'
      + '-- `owner` wears this model; `prop` is the entity to attach.\n'
      + 'local pose = owner:joint_snapshot({"' + j + '"})   -- model-space 3x4 matrix\n'
      + 'local pos, facing = owner:tag("' + j + '")\n'
      + 'prop:bind_to_joint(owner, "' + j + '", true)\n';
  }

  /* ------------------------------------------------------------------ the stage */
  function newState(ctx) {
    var spd = parseFloat(pref(ctx, 'model.speed', 1));
    if (SPEEDS.indexOf(String(spd)) < 0) spd = 1;
    var prof = profileOf(ctx.type);
    return {ctx: ctx, profile: prof, data: null, error: '', loading: true, dead: false, ui: {}, colors: readColors(),
      view: {tex: pref(ctx, 'model.tex', true) !== false, wire: !!pref(ctx, 'model.wire', false),
        coll: prof !== 'rig' && !!pref(ctx, 'model.coll', false), explode: false,
        bones: prof !== 'space' && !!pref(ctx, 'model.bones', false),
        tags: prof !== 'space' && !!pref(ctx, 'model.tags', false),
        tpose: prof !== 'space' && !!pref(ctx, 'model.tpose', false)},
      cam: {yaw: 0.75, pitch: 0.48, distance: 100, target: [0, 0, 0]}, bounds: null, radius: 32,
      mesh: null, rig: null, pose: null, skinMats: null, tags: [], variants: [], skin: -1, skeleton: '',
      primaryWire: null, collision: null, collisionPath: '', collisionAsked: false, collisionNote: '',
      clips: [], clipIndex: -1, clipGen: 0, clipReady: false, anim: null, animError: '',
      chunks: {}, chunkPending: {}, playing: false, loop: pref(ctx, 'model.loop', true) !== false,
      inPlace: pref(ctx, 'model.inPlace', true) !== false, speed: spd, time: 0, frame: 0, lastTick: 0,
      sel: null, filter: '', picker: {open: false, query: '', focus: false}, override: null,
      textures: {}, texQueue: [], texInFlight: 0, previewQueue: [], preview: null, catalog: null, catalogAsked: false,
      gl: null, raf: 0, observers: [], trCombos: [], inspCombos: []};
  }

  function explorerMaterial(view, surface) {
    var name = surface.material || '';
    return view.overrides && Object.prototype.hasOwnProperty.call(view.overrides, name) ? view.overrides[name] : name;
  }
  function releaseExtras(S, keep) {
    var gl = S.gl && S.gl.gl;
    Object.keys(S.textures).forEach(function (key) {
      var t = S.textures[key];
      if (!t.transient || (keep && keep.has(key))) return;
      t.disposed = true;
      if (gl && t.tex) gl.deleteTexture(t.tex);
      if (gl && t.pageTex) gl.deleteTexture(t.pageTex);
      delete S.textures[key];
    });
    S.texQueue = S.texQueue.filter(function (k) { return !!S.textures[k]; });
    S.previewQueue = S.previewQueue.filter(function (entry) { return !entry.disposed; });
  }
  function detailTextures(S, visible, resident) {
    var candidates = new Map(), keep = new Map();
    function want(name, distance) {
      var key = lower(name), t = S.textures[key];
      if (!key || (t && !t.transient)) return;
      // Retain a material through small changes in distance rank, including
      // while its image is decoding. A clearly closer surface still wins.
      var rank = distance - (t && t.state !== 'none' ? 96 : 0);
      var prev = candidates.get(key);
      if (!prev || rank < prev.rank) candidates.set(key, {key:key, name:name, rank:rank});
    }
    if (S.exHit) want(S.exHit.material, -Infinity);
    for (var i = 0; i < visible.length; ++i) {
      var item = resident.get(visible[i].id);
      if (!item) continue;
      for (var j = 0; j < item.surfaces.length; ++j) {
        var s = item.surfaces[j];
        want(explorerMaterial(S.exView, s), s.selected ? -1e9 : visible[i].distance);
      }
    }
    // Let recent textures use spare slots so looking away and back is free.
    for (var key in S.textures) if (S.textures[key].transient) want(S.textures[key].name, Infinity);
    Array.from(candidates.values()).sort(function (a, b) { return a.rank - b.rank; })
      .slice(0, 24).forEach(function (t) { keep.set(t.key, t.name); });
    return keep;
  }
  function streamTextures(S, visible, resident) {
    var keep = detailTextures(S, visible, resident);
    releaseExtras(S, keep);
    Array.from(keep.values()).reverse().forEach(function (name) { loadTexture(S, name, true); });
  }

  function installExplorer(S) {
    var ctx = S.ctx;
    if (typeof window === 'undefined' || !window.AssetExplorer || !ctx.explorerPlacement ||
        !S.gl || (!S.mesh && !S.primaryWire && !S.rig)) return;
    var world = ctx.type === 'bmodel' && ctx.source === 'campaign' && !!S.mesh &&
      /\/_world\.bmodel$/i.test(ctx.path);
    var session = 0, revision = 0, lookId = 0;
    function invalidate() { markDirty(S); }
    function clearHover() {
      if (S.gl && S.exHover && S.exHover.vao) {
        S.gl.gl.deleteVertexArray(S.exHover.vao);
        S.gl.gl.deleteBuffer(S.exHover.buffer);
      }
      S.exHover = S.exHit = null;
    }
    S.clearHover = function () { clearHover(); S.exPainted = 0; };
    function highlight(hit) {
      if (hit && hit.reuse) return !!S.exHover && S.exHover.token === hit.token;
      if (S.stream && hit && (!S.exHit || S.exHit.material !== hit.material)) S.stream.texturesChanged();
      clearHover();
      invalidate();
      if (!hit) { S.exPainted = 0; return true; }
      if (!S.gl || !session || hit.revision !== revision || !hit.token) return false;
      // Shared WebView buffers expire when this callback returns. Only the
      // uploaded geometry and its native snapshot ID survive the transfer.
      var overlay = {token:hit.token, vertices:hit.vertices, recolor:!!hit.recolor};
      if (hit.vertices) {
        var bytes = hit.buffer || (hit.encoded && b64(hit.encoded).buffer);
        if (!bytes || bytes.byteLength !== hit.vertices * 12 || hit.vertices !== (hit.count + (hit.repairs || 0)) * 3) return false;
        var gl = S.gl.gl;
        overlay.vao = gl.createVertexArray();
        gl.bindVertexArray(overlay.vao);
        overlay.buffer = glBuffer(gl, gl.ARRAY_BUFFER, new Float32Array(bytes), gl.STATIC_DRAW);
        gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
        gl.bindVertexArray(null);
      }
      S.exHit = {material:hit.material};
      S.exHover = overlay;
      return true;
    }
    function configure() {
      if (S.stream) S.stream.configure(session, revision, !!(S.exView && S.exView.isolated));
    }
    function request(args, cb) {
      if (args.op === 'open') session = args.session;
      if (args.op === 'close' && args.session === session) {
        session = revision = 0;
        S.lookReply = null;
        clearHover();
        S.exView = null;
        S.exHidden = false;
        configure();
        releaseExtras(S);
        invalidate();
      }
      ctx.request('inspect', {action:'explore', args:args}, function (res) {
        if (args.session !== session) return;
        if (res.ok && (args.op === 'open' || args.op === 'select' || args.op === 'edit')) {
          clearHover();
          revision = res.data.revision;
          S.exHidden = !!res.data.hidden;
          configure();
          invalidate();
        }
        if (cb) cb(res.ok ? res.data : null, res.error);
      });
    }
    function output(args, cb) {
      var placement = ctx.explorerPlacement, context = placement.context();
      if (args.op === 'place' && placement.reason()) { cb(null, placement.reason()); return; }
      ctx.request('inspect', {action:'exploreOutput', args:args}, function (res) {
        if (args.session !== session) return;
        if (res.ok && args.op === 'place') {
          placement.begin(res.data, args, context, function (error) {
            if (session === args.session) cb(res.data, error);
          });
          return;
        }
        cb(res.ok ? res.data : null, res.error);
      });
    }
    function makeStream() {
      return window.AssetExplorerStream.create({
        request:request, invalidate:invalidate, decode:function (s) { return b64(s).buffer; },
        upload:function (m) { return glMesh(S.gl, m, true); },
        release:function (m) {
          if (!S.gl) return;
          var gl = S.gl.gl;
          gl.deleteVertexArray(m.vao);
          [m.pos, m.nrm, m.uv, m.ebo].forEach(function (b) { gl.deleteBuffer(b); });
        },
        textures:function (visible, resident) { streamTextures(S, visible, resident); },
        error:function (text) { S.explorer.error(text); },
        progress:function (text) { S.explorer.progress(text); }
      });
    }
    S.explorer = window.AssetExplorer.create({
      canvas:S.ui.canvas, host:S.ui.view, world:world, title:world ? levelTitle(ctx.path) : leaf(ctx.path),
      name:ctx.path, invalidate:invalidate, request:request, output:output, canPlace:ctx.explorerPlacement.reason,
      relativeLook:function (start, cb) {
        var id = ++lookId;
        S.lookReply = function (m) {
          if (m.id !== id || m.session !== session) return;
          S.lookReply = null;
          cb(m.ok, m.dx, m.dy);
        };
        ctx.post({cmd:'explorerLook', id:id, session:session, start:start ? 1 : 0});
      },
      materialStatus:function (path) {
        var t = S.textures[lower(path)];
        return !t || t.state === 'loading' ? 'Loading' : t.state === 'ok' ? '' : 'Unavailable';
      },
      getView:function () {
        var eye = camera(S, 1, 1).eye;
        return {eye:eye, dir:normalize(S.cam.target.map(function (x, i) { return x - eye[i]; })),
          distance:S.cam.distance, fov:Math.PI / 4};
      },
      setView:function (pose) {
        if (!pose && S.inlineCam) { S.cam = S.inlineCam; S.inlineCam = null; }
        if (world && pose && !S.stream) S.stream = makeStream();
        if (S.stream && pose && pose.isolated &&
            JSON.stringify(pose.overrides) !== JSON.stringify(S.exView && S.exView.overrides)) S.stream.texturesChanged();
        S.exView = world ? pose : null;
        if (!pose) S.exHit = null;
        configure();
        invalidate();
      },
      highlight:highlight,
      paintedTarget:function () { return S.exPainted || 0; },
      uploadedTarget:function () { return S.exHover ? S.exHover.token : 0; }
    });
    S.exWorld = world;
    syncToolbar(S);
  }
  function levelTitle(path) {
    var parts = path.split('/'), i = parts.length - 2;
    if (parts[i] === '_combo') --i;
    return (parts[i] || leaf(path)).split('_').map(function (s) {
      return /^(bfg|uac|mp|sp|dlc)$/i.test(s) ? s.toUpperCase() : s.charAt(0).toUpperCase() + s.slice(1);
    }).join(' ');
  }

  assetsWorkbench.registerStage('model', {
    types: TYPES,
    priority: 10,
    inlinePlaceCard: true,
    title: function (ctx) { return TITLES[ctx.type] || 'Model'; },
    badge: function () { return ''; },
    renderToolbar: function (el, ctx) {
      var S = ctx.mdl = newState(ctx);
      renderToolbarInto(el, S);
    },
    mountStage: function (canvasHost, transportHost, ctx) {
      var S = ctx.mdl || (ctx.mdl = newState(ctx));
      var canvas = h('canvas', {cls: 'ab-model-canvas', tabindex: '0', role: 'application', 'data-ab-model': 'canvas',
        'aria-label': '3D view of ' + leaf(ctx.path) + '. Drag to orbit, right-drag to pan, wheel to zoom, click a bone or tag to select it.',
        title: 'Drag to orbit, right or middle drag to pan, wheel to zoom, double-click to frame. Shift+drag slides a material you are trying.'});
      var msg = h('div', {cls: 'ab-stage-empty ab-model-msg'}, [h('strong', {text: 'Reading the model...'})]);
      S.ui.canvas = canvas; S.ui.msg = msg;
      S.ui.view = h('div', {cls: 'ab-model-view'}, [canvas, msg]);
      canvasHost.appendChild(S.ui.view);
      S.gl = glInit(canvas);
      bindCanvas(S);
      buildTransport(S, transportHost);
      if (typeof ResizeObserver !== 'undefined') {
        var ro = new ResizeObserver(function () { markDirty(S); });
        ro.observe(S.ui.view);
        S.observers.push(ro);
      }
      if (typeof MutationObserver !== 'undefined' && document.documentElement) {
        var mo = new MutationObserver(function () { S.colors = readColors(); markDirty(S); });
        mo.observe(document.documentElement, {attributes: true, attributeFilter: ['class']});
        S.observers.push(mo);
      }
      ctx.request('inspect', {action: 'mesh'}, function (res) { onMesh(S, res); });
    },
    beforeUnmount: function (ctx) {
      var S = ctx.mdl;
      if (S && S.explorer) S.explorer.destroy();
      if (S && S.stream) S.stream.reset();
    },
    unmount: function (ctx) {
      var S = ctx.mdl;
      if (!S) return;
      S.dead = true;
      if (S.raf && typeof cancelAnimationFrame === 'function') cancelAnimationFrame(S.raf);
      S.raf = 0;
      S.preview = null;
      S.observers.forEach(function (o) { try { o.disconnect(); } catch (e) { /* already gone */ } });
      S.observers = [];
      clearCombos(S, 'trCombos');
      clearCombos(S, 'inspCombos');
      var R = S.gl;
      if (R) {
        var gl = R.gl;
        for (var k in S.textures) if (S.textures[k].tex) gl.deleteTexture(S.textures[k].tex);
        var lose = gl.getExtension && gl.getExtension('WEBGL_lose_context');
        if (lose) lose.loseContext();
      }
      S.gl = null; S.textures = {}; S.mesh = null; S.chunks = {};
      ctx.mdl = null;
    },
    onResize: function (ctx) { if (ctx.mdl) markDirty(ctx.mdl); },
    renderInspector: function (el, ctx) {
      var S = ctx.mdl;
      if (!S) return;
      clearCombos(S, 'inspCombos');
      function appendPlace() {
        var placeHtml = ctx.renderPlaceCard ? ctx.renderPlaceCard() : '';
        if (!placeHtml) return;
        var slot = h('div', {cls: 'ab-model-place-slot'});
        slot.innerHTML = placeHtml;
        el.appendChild(slot);
      }
      if (S.loading) {
        appendPlace();

        return;
      }
      if (!S.data) {
        appendPlace();

        return;
      }
      var hasSurface = (S.mesh && !S.mesh.points) || (S.profile !== 'space' && S.variants.length);
      var hasRig = S.profile !== 'space' && (S.rig || S.tags.length);
      if (S.profile === 'rig') {
        if (hasRig) el.appendChild(skeletonCard(S));
        appendPlace();
        el.appendChild(statsCard(S));
        if (hasSurface) el.appendChild(surfaceCard(S));
      } else {
        if (hasSurface) el.appendChild(surfaceCard(S));
        appendPlace();
        el.appendChild(statsCard(S));
        if (hasRig) el.appendChild(skeletonCard(S));
      }
      if (S.animError) el.appendChild(h('span', {cls:'ab-description', text:'Clip unavailable', title:S.animError}));
    },
    onBackendMessage: function (msg, ctx) {
      var S = ctx.mdl;
      if (!S || !msg) return;
      if (msg.kind === 'explorerLook') { if (S.lookReply) S.lookReply(msg); return; }
      if (S.explorer && S.explorer.active() && (msg.kind === 'editorMode' || msg.kind === 'selCount')) {
        // The host updates editor state after delivering this message to the workbench.
        var reason = S.ctx.explorerPlacement.reason();
        queueMicrotask(function () {
          if (!S.dead && S.explorer.active() && reason !== S.ctx.explorerPlacement.reason()) S.explorer.refresh();
        });
      }
      if (msg.kind === 'abTabHidden') {
        if (S.explorer && S.explorer.active()) S.explorer.close();
        S.hidden = true;
      }
      if (msg.kind === 'abTabShown') { S.hidden = false; S.lastTick = 0; markDirty(S); }
      if (msg.kind === 'previewRequested' && S.preview && msg.name === S.preview.entry.name) {
        if (!msg.ok) endPreview(S, false, null, 'No preview for this material.');
      } else if (msg.kind === 'previewImage' && S.preview && msg.name === S.preview.entry.name) {
        if (msg.ok && msg.uri) endPreview(S, true, msg.uri);
        else if (msg.reason) endPreview(S, false, null, msg.reason);
      } else if (msg.kind === 'materialRect' && S.override && lower(msg.name) === lower(S.override.name)) {
        var o = S.override;
        if (msg.ok) { o.rect = {w: msg.w, h: msg.h, x: msg.x, y: msg.y}; o.rectState = 'ok'; }
        else { o.rectState = 'none'; if (o.mode === 'vt' && o.decl) o.mode = 'material'; }
        publishApply(S);
        markDirty(S);
        ctx.refreshInspector();
      } else if (msg.kind === 'assetList' && msg.assetKind === KIND_MATERIAL && S.catalogAsked && !S.catalog) {
        var names = String(msg.names || '') + '\n' + String(msg.campaignNames || ''), seen = {};
        S.catalog = names.split('\n').map(function (n) { var c = n.indexOf('|'); return c >= 0 ? n.slice(0, c) : n; })
          .filter(function (n) { if (!n || seen[lower(n)]) return false; seen[lower(n)] = 1; return true; }).sort();
        renderHits(S);
      }
    },
    internals: {camera: camera, project: project, solveLegs: solveLegs, rigidDriver: rigidDriver, rigidFloor: rigidFloor,
      detailTextures: detailTextures},
    related: function (ctx) {
      var S = ctx.mdl;
      if (!S || !S.data || !Array.isArray(S.data.related)) return [];
      return S.data.related.filter(function (r) {
        return r && r.type && r.path && !(ctx.type === r.type && lower(ctx.path) === lower(r.path)) && !(ctx.type === 'module' && r.type === 'clipmodel');
      }).map(function (r) { return {type: r.type, path: r.path, label: r.label && r.label !== leaf(r.path) ? r.label + ' - ' + leaf(r.path) : leaf(r.path)}; });
    }
  });
})();
