/* Asset Workbench stage "env" (Environment & Lighting Studio): registration, the requests it sends, how it draws
   the backend's replies, its toolbar toggles, sandbox controls and clean unmount. A small DOM and a recording 2D
   context stand in for the WebView; nothing here needs DOOM. */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('node:assert/strict');

const WEB = path.join(__dirname, '..', 'src', 'ui', 'webview');
const STAGE = path.join(WEB, 'asset_stage_env.js');

/* ---- a recording 2D context and canvas ---- */
function context2d(canvas) {
  const calls = [];
  const target = {
    canvas, calls, filter: 'none', globalAlpha: 1, globalCompositeOperation: 'source-over', fillStyle: '', strokeStyle: '',
    lineWidth: 1, font: '', imageSmoothingEnabled: true,
    createImageData(w, h) { calls.push(['createImageData', w, h]); return {width: w, height: h, data: new Uint8ClampedArray(w * h * 4)}; },
    measureText(t) { return {width: String(t).length * 6}; },
    createPattern() { calls.push(['createPattern']); return {pattern: true}; }
  };
  return new Proxy(target, {
    get(t, k) {
      if (k in t) return t[k];
      return function () { calls.push([k].concat(Array.from(arguments))); };
    },
    set(t, k, v) { t[k] = v; if (k === 'fillStyle' || k === 'globalCompositeOperation') calls.push(['set ' + k, v]); return true; }
  });
}
function element(tag, name) {
  const el = {
    tagName: String(tag || 'div').toUpperCase(), name, hidden: false, disabled: false, value: '', textContent: '',
    attrs: {}, events: {}, children: {}, clientWidth: 320, clientHeight: 180, width: 300, height: 150,
    setAttribute(k, v) { this.attrs[k] = String(v); if (k === 'hidden') this.hidden = true; },
    getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; },
    removeAttribute(k) { delete this.attrs[k]; },
    addEventListener(k, f) { (this.events[k] = this.events[k] || []).push(f); },
    fire(k, ev) { (this.events[k] || []).forEach(f => f(Object.assign({target: this, preventDefault() {}}, ev || {}))); },
    getBoundingClientRect() { return {left: 0, top: 0, width: this.clientWidth, height: this.clientHeight}; },
    setPointerCapture() {},
    querySelector(sel) {
      const m = /^\[data-env="([^"]+)"\]$/.exec(sel);
      return m && this.children[m[1]] ? this.children[m[1]] : null;
    }
  };
  let html = '';
  Object.defineProperty(el, 'innerHTML', {
    get() { return html; },
    set(v) {
      html = String(v);
      el.children = {};
      /* Every tag carrying data-env becomes a child; attributes inside the tag seed the element. */
      const re = /<(\w+)([^>]*?)\sdata-env="([^"]+)"([^>]*)>/g;
      let m;
      while ((m = re.exec(html))) {
        const child = element(m[1], m[3]), attrs = m[2] + ' ' + m[4];
        if (/\shidden(\s|$|>)/.test(' ' + attrs + ' ')) child.hidden = true;
        const val = /\svalue="([^"]*)"/.exec(attrs);
        if (val) child.value = val[1];
        const pressed = /aria-pressed="(\w+)"/.exec(attrs);
        if (pressed) child.attrs['aria-pressed'] = pressed[1];
        const role = /\srole="([^"]+)"/.exec(attrs);
        if (role) child.attrs.role = role[1];
        if (child.tagName === 'CANVAS') makeCanvas(child);
        el.children[m[3]] = child;
      }
    }
  });
  return el;
}
const contexts = [];
function makeCanvas(el) {
  el.width = el.width || 300;
  el.height = el.height || 150;
  let g = null;
  el.getContext = kind => {
    assert.equal(kind, '2d');
    if (!g) { g = context2d(el); contexts.push(g); }
    return g;
  };
  return el;
}

/* ---- the sandbox ---- */
const frames = new Map();
let frameId = 0, cancelled = [];
const doc = {
  documentElement: {},
  createElement(tag) { const el = element(tag); return tag === 'canvas' ? makeCanvas(el) : el; }
};
const win = {
  requestAnimationFrame(fn) { frames.set(++frameId, fn); return frameId; },
  cancelAnimationFrame(id) { cancelled.push(id); frames.delete(id); },
  getComputedStyle() { return {getPropertyValue: k => ({'--text': '#e0e0e0', '--panel': '#202020', '--accent': '#d0402f', '--border2': '#444'})[k] || ''}; },
  performance: {now: () => 1000},
  devicePixelRatio: 1
};
const timers = new Map();
let timerId = 0;
const sandbox = vm.createContext({window: win, document: doc, console, Uint8Array, Uint8ClampedArray, Float32Array,
  setTimeout(fn) { timers.set(++timerId, fn); return timerId; }, clearTimeout(id) { timers.delete(id); }});
function flushTimers() { const list = Array.from(timers.values()); timers.clear(); list.forEach(fn => fn()); }
vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_workbench.js'), 'utf8'), sandbox);
vm.runInContext(fs.readFileSync(STAGE, 'utf8'), sandbox);
const wb = sandbox.assetsWorkbench;
function flushFrames(n) {
  for (let i = 0; i < (n || 1); i++) {
    const list = Array.from(frames.entries());
    frames.clear();
    list.forEach(([, fn]) => fn(1000 + 40 * (i + 1)));
  }
}

/* ---- source checks ---- */
const text = fs.readFileSync(STAGE, 'utf8');
assert(/^[\x09\x0a\x0d\x20-\x7e]*$/.test(text), 'asset_stage_env.js is pure ASCII');
assert(!/localStorage/.test(text), 'no localStorage');
assert(!/Live Preview|livePreview/i.test(text), 'no live editor preview (locked decision: sandbox only)');
const css = fs.readFileSync(path.join(WEB, 'studio.css'), 'utf8');
const block = css.slice(css.indexOf('/* Asset Workbench stage: env */'));
assert(css.indexOf('/* Asset Workbench stage: env */') > 0, 'the stage CSS block exists');
const blockLines = block.split(/\r?\n/).slice(1), stop = blockLines.findIndex(l => !/^\s{2}\.ab-env-|^\s{4}\S/.test(l));
const envCss = blockLines.slice(0, stop < 0 ? blockLines.length : stop).join('\n');
assert(envCss.split('\n').length >= 10 && envCss.split('\n').every(l => !/^\s{2}\.(?!ab-env-)/.test(l)), 'the block holds only .ab-env- rules');
assert(/^[\x09\x0a\x0d\x20-\x7e]*$/.test(envCss), 'the CSS block is pure ASCII');
assert(!/#[0-9a-f]{3,6}\b|rgb\(/i.test(envCss), 'the CSS block uses tokens, not literal colours');
(envCss.match(/var\(--[\w-]+\)/g) || []).forEach(v => {
  assert(/var\(--(bg|chrome|panel|panel2|border|border2|text|muted|accent|accentText|sel|selText|link|field|danger|ok|warnBg|warnText|infoText|dangerText|tkKey|tkStr|tkNum|tkBool|sqErr|sqWarn|asset-[\w-]+)\)/.test(v), 'unknown token ' + v);
});
(text.match(/iconSvg\('([\w-]+)'\)/g) || []).forEach(m => {
  const name = /'([\w-]+)'/.exec(m)[1];
  assert(['refresh-cw', 'sun', 'cloud-fog', 'zap', 'activity', 'image', 'table', 'sliders', 'aperture', 'flame', 'copy', 'x', 'play'].includes(name), 'icon in the sprite: ' + name);
});
assert(!/querySelector\('(?!\[data-env=)/.test(text), 'only [data-env] selectors');

/* ---- registration ---- */
const spec = wb.getStage('env');
assert(spec, 'stage env registered');
assert.equal(spec.priority, 10);
assert.deepEqual(Array.from(spec.types), ['env', 'light']);
assert.equal(wb.pickStage('env', 'snapmap/hazy_02', {}), 'env');
assert.equal(wb.pickStage('light', 'lights/biground1_flicker', {}), 'env');
assert.equal(wb.pickStage('material', 'models/x', {}), 'decl');

/* ---- pure helpers ---- */
const H = spec.helpers;
const neutral = H.envModel({});
assert.deepEqual(Array.from(H.grade([0.5, 0.25, 0.1], neutral)).map(v => +v.toFixed(4)), [0.5, 0.25, 0.1], 'a default env grades to identity');
const fog = H.envModel({fogScale: 0.001, fogStart: 1000, fogEnd: 5000, fogColor: [1, 0, 0]}).fog;
assert.equal(H.fogAmount(500, fog), 0, 'no fog before fogStart');
assert(H.fogAmount(2000, fog) > 0.5 && H.fogAmount(2000, fog) < H.fogAmount(4000, fog), 'fog thickens with distance');
assert.equal(H.fogAmount(5000, fog), H.fogAmount(90000, fog), 'fog stops growing at fogEnd');
assert.equal(H.fogAmount(90000, H.envModel({}).fog), 0, 'env/default has no fog');
const grey = H.grade([0.6, 0.2, 0.2], H.envModel({colorCorrectionMasterSaturation: 0}));
assert(Math.abs(grey[0] - grey[1]) < 1e-6 && Math.abs(grey[1] - grey[2]) < 1e-6, 'master saturation 0 is greyscale');
const gained = H.grade([0.2, 0.2, 0.2], H.envModel({colorCorrectionMasterGain: 1.5}));
assert(gained[0] > 0.29 && gained[0] < 0.31, 'master gain multiplies');
const img = H.renderEnvPixels(H.envModel({fogScale: 0.01, fogStart: 0, fogEnd: 100000, fogColor: [1, 0, 0]}), 'corridor', 24, 16);
assert.equal(img.pixels.length, 24 * 16 * 4);
assert(img.pixels[(8 * 24 + 12) * 4] > 240 && img.pixels[(8 * 24 + 12) * 4 + 1] < 20, 'thick red fog turns the far corridor red');
['arena', 'swatch'].forEach(m => assert.equal(H.renderEnvPixels(neutral, m, 16, 9).pixels.length, 16 * 9 * 4));
assert.deepEqual(Array.from(H.decodeBase64('QEBA')), [64, 64, 64]);
assert.deepEqual(Array.from(H.decodeBase64('/wA=')), [255, 0]);
assert.equal(H.sampleWrap([0, 1], 0.25), 0.5);
assert.equal(H.sampleWrap([0, 1], 1.75), 0.5, 'phase wraps');
assert.deepEqual(Array.from(H.hexToRgb('#ff8000')).map(v => +v.toFixed(3)), [1, 0.502, 0]);
assert.equal(H.fmt(0.000250001), '0.00025');
assert.equal(H.tableNote({lo: 0, hi: 1, snap: true, clamp: true, points: [[0, 0], [1, 1]]}), '0 to 1, steps, clamped, 2 points');

/* ---- a workbench with recorded posts ---- */
const posted = [], toasts = [];
let inspectorRefreshes = 0;
const hosts = {toolbar: element('div'), canvas: element('div'), transport: element('div'), inspector: element('div'), footer: element('div')};
hosts.canvas.clientWidth = 320; hosts.canvas.clientHeight = 180;
const bench = wb.createWorkbench({
  hosts,
  helpers: {post: m => posted.push(m), highlight: t => '<b>' + t + '</b>', iconSvg: n => '<svg data-icon="' + n + '"></svg>',
    toast: (m, k) => toasts.push([m, k])},
  refreshInspector: () => { inspectorRefreshes++; }
});
function reply(req, ok, data, error) { bench.dispatch({kind: 'assetResult', id: req.id, ok, op: req.op, data, error}); }
function take(pred) {
  const i = posted.findIndex(pred);
  assert(i >= 0, 'expected a request');
  return posted.splice(i, 1)[0];
}

/* ---- env ---- */
const ENV_KIND = 20 | 0x100;
bench.show({type: 'env', path: 'snapmap/hazy_02', assetKind: ENV_KIND, kind: ENV_KIND, source: 'snapmap'});
const tb = hosts.toolbar.children;
['split', 'corridor', 'arena', 'swatch', 'reset'].forEach(k => assert(tb[k], 'env toolbar has ' + k));
assert.equal(tb.split.attrs['aria-pressed'], 'false');
assert.equal(tb.corridor.attrs['aria-pressed'], 'true');
assert(/data-icon="refresh-cw"/.test(hosts.toolbar.innerHTML));
assert(!/Live Preview/i.test(hosts.toolbar.innerHTML));
const envReq = take(m => m.op === 'inspect');
assert.equal(envReq.stage, 'env');
assert.equal(envReq.action, 'env_info');
assert.equal(envReq.name, 'snapmap/hazy_02');
const declReq = take(m => m.op === 'declText');
const view = hosts.canvas.children.view;
assert(view && view.hidden, 'the scene canvas waits for data');
assert.equal(view.attrs.tabindex === undefined ? '0' : view.attrs.tabindex, '0');
const info = {
  name: 'snapmap/hazy_02', type: 'env', source: 'snapmap', inherits: ['default'], chain: ['snapmap/hazy_02', 'default'],
  own: {envBlendTime: 1.2, fogColor: [0.75, 0.75, 0.75], fogScale: 0.00025},
  effective: {fogColor: [0.75, 0.75, 0.75], fogScale: 0.00025, fogStart: 0, fogEnd: 32000, colorCorrectionMasterGain: 1.2,
    colorCorrectionShadowsColor: [0.9, 0.9, 1], bloomWeight0: 1, bloomWeight1: 0.5, filmGrain: 0.05, vignetteScale: 0.4,
    autoExposureMin: 1, autoExposureMax: 16, bloomDustMap: 'textures/system/lens_dirt.tga$bc7'},
  images: [{key: 'bloomDustMap', name: 'textures/system/lens_dirt.tga$bc7', listed: true}],
  baseline: {name: 'snapmap/base', source: 'snapmap', effective: {fogColor: [0.04, 0.04, 0.06], fogScale: 0.005, fogStart: 32000,
    fogEnd: 300000, maxViewDistance: 60000}}
};
reply(envReq, true, info);
assert(!view.hidden, 'the scene shows');
assert.equal(view.width, 320);
assert.equal(view.height, 180);
const envG = view.getContext('2d');
assert(envG.calls.some(c => c[0] === 'drawImage'), 'the scene is drawn');
assert(envG.calls.some(c => c[0] === 'createPattern'), 'film grain is drawn');
assert.equal(hosts.toolbar.children.note.textContent, 'Inherits default');
assert(frames.size === 1, 'film grain animates');
flushFrames(2);
reply(declReq, true, {text: 'env snapmap/hazy_02 { }', binary: false});
/* renderInspector through the workbench, the way the page does. */
bench.renderInspector(hosts.inspector, null);
const insp = hosts.inspector.innerHTML;
['Fog', 'Color Grading', 'Bloom &amp; Exposure', 'Lens Effects', 'Declaration', 'All settings'].forEach(t =>
  assert(insp.includes(t), 'inspector card ' + t));
assert(/ab-env-swatch" style="background:rgb\(191,191,191\)/.test(insp), 'fog colour swatch');
assert(insp.includes('Default: 0.04, 0.04, 0.06'), 'baseline value beside a differing value');
assert(insp.includes('Shadows color'), 'a non-neutral band shows');
assert(insp.includes('<b>env snapmap/hazy_02 { }</b>'), 'highlighted declaration');
assert(/class="ab-decl"/.test(insp));
const rel = bench.related();
assert.deepEqual(Array.from(rel).map(r => r.type + ':' + r.path), ['env:default', 'env:snapmap/base', 'image:textures/system/lens_dirt.tga$bc7']);

/* Split compare: the baseline renders on the left; the divider follows the pointer and the arrow keys. */
const before = envG.calls.length;
tb.split.fire('click');
assert.equal(tb.split.attrs['aria-pressed'], 'true');
assert.equal(view.attrs.role, 'slider');
assert(envG.calls.slice(before).some(c => c[0] === 'fillText' && /Default \(snapmap\/base\)/.test(c[1])), 'split labels');
view.fire('pointerdown', {clientX: 80, pointerId: 1});
assert.equal(view.attrs['aria-valuenow'], '25');
view.fire('pointermove', {clientX: 160});
assert.equal(view.attrs['aria-valuenow'], '50');
view.fire('pointerup');
view.fire('pointermove', {clientX: 300});
assert.equal(view.attrs['aria-valuenow'], '50', 'the divider stops after release');
view.fire('keydown', {key: 'ArrowRight', shiftKey: true});
assert.equal(view.attrs['aria-valuenow'], '60');
view.fire('keydown', {key: 'Home'});
assert.equal(view.attrs['aria-valuenow'], '0');
tb.arena.fire('click');
assert.equal(tb.arena.attrs['aria-pressed'], 'true');
assert.equal(tb.corridor.attrs['aria-pressed'], 'false');
tb.swatch.fire('click');
assert.equal(tb.swatch.attrs['aria-pressed'], 'true');
tb.reset.fire('click');
assert.equal(tb.split.attrs['aria-pressed'], 'false');
assert.equal(tb.corridor.attrs['aria-pressed'], 'true');
assert.equal(view.attrs.role, 'img');
hosts.canvas.clientWidth = 400;
bench.resize();
assert.equal(view.width, 400, 'a resize stretches the scene at once');
const rendersAt = w => contexts.filter(g => g.calls.some(c => c[0] === 'createImageData' && c[1] === w)).length;
assert.equal(rendersAt(400), 0, 'the full render waits for the resize to settle');
bench.resize();
assert.equal(timers.size, 1, 'one pending render per burst of resizes');
flushTimers();
assert(rendersAt(400) > 0, 'then renders at the new size');

/* An env the backend cannot read says so. */
bench.show({type: 'env', path: 'broken', assetKind: ENV_KIND});
const badReq = take(m => m.op === 'inspect');
take(m => m.op === 'declText');
reply(badReq, false, null, 'This environment has no settings the Workbench can read.');
assert(/No preview/.test(hosts.canvas.children.status.innerHTML));
bench.renderInspector(hosts.inspector, null);
assert(hosts.inspector.innerHTML.includes('no settings the Workbench can read'));

/* ---- light ---- */
const LIGHT_KIND = 16 | 0x100;
cancelled = [];
bench.show({type: 'light', path: 'lights/biground1_flicker', assetKind: LIGHT_KIND, kind: LIGHT_KIND, source: 'snapmap'});
const lt = hosts.toolbar.children;
['wall', 'floor', 'raw', 'animate', 'reset'].forEach(k => assert(lt[k], 'light toolbar has ' + k));
assert.equal(lt.wall.attrs['aria-pressed'], 'true');
assert.equal(lt.animate.attrs['aria-pressed'], 'true');
const liReq = take(m => m.op === 'inspect');
assert.equal(liReq.action, 'light_info');
const ldecl = take(m => m.op === 'declText');
const samples = Array.from({length: 240}, (_, i) => 0.7 + 0.3 * Math.abs(Math.sin(i / 20)));
const linfo = {
  name: 'lights/biground1_flicker', type: 'material', source: 'snapmap', rowKind: 'material', blend: 'standard', stageProgram: '',
  projection: 'lights/biground1', projectionFlags: 'borderClamp uncompressed', falloff: 'lights/gausLight',
  image: {name: 'lights/biground1', type: 'lightatlas', source: 'snapmap', width: 128, height: 128, mips: 6, format: 'BC4'},
  falloffImage: {name: 'lights/gauslight', type: 'lightatlas', source: 'snapmap', width: 128, height: 128, mips: 6, format: 'BC4'},
  atlas: {map: '_lightimageatlas', projectScaleBias: [0.03125, 0.0625, 0.40625, 0], atlasWidth: 4096, atlasHeight: 2048, x: 1664, y: 0},
  animatesTransform: false, animation: {table: 'flaretable_01_light', timescale: 0.37},
  flicker: {duration: 2.7027, rate: 0.37, samples}, colorExpression: 'animated',
  tables: [{name: 'flaretable_01_light', source: 'snapmap', min: 0.7, max: 1, snap: false, clamp: false, spline: false, empty: false,
    points: [[0, 0.704268], [1, 0.5]], lo: 0.7, hi: 1, samples: [0.9, 0.8]}]
};
reply(liReq, true, linfo);
const ckReq = take(m => m.op === 'inspect');
assert.equal(ckReq.action, 'light_cookie');
assert.deepEqual(JSON.parse(ckReq.args), {max: 256});
reply(ckReq, true, {name: 'lights/biground1', type: 'lightatlas', source: 'snapmap', format: 'BC4', width: 128, height: 128,
  w: 2, h: 2, channels: 1, pixels: 'AED/vw=='});
const lview = hosts.canvas.children.view, wave = hosts.canvas.children.wave;
assert(!lview.hidden && !wave.hidden, 'projection and waveform show');
const lg = lview.getContext('2d');
assert(lg.calls.some(c => c[0] === 'drawImage'), 'the cookie is projected');
assert.equal(frames.size, 1, 'flicker animates');
const wg = wave.getContext('2d');
flushFrames(3);
assert(wg.calls.some(c => c[0] === 'fillText' && /^x0\.\d\d  light$/.test(c[1])), 'the waveform labels the current multiplier');
assert(/^Flicker multiplier 0\.\d\d$/.test(wave.attrs['aria-label']));
lt.animate.fire('click');
assert.equal(lt.animate.attrs['aria-pressed'], 'false');
flushFrames(1);
assert.equal(frames.size, 0, 'the animation stops');
lt.animate.fire('click');
assert.equal(frames.size, 1, 'and restarts');
lt.raw.fire('click');
assert.equal(lt.raw.attrs['aria-pressed'], 'true');
assert(lg.calls.some(c => c[0] === 'fillText' && /lights\/biground1  128 x 128  BC4/.test(c[1])), 'raw cookie caption');
lt.floor.fire('click');
assert.equal(lt.floor.attrs['aria-pressed'], 'true');

reply(ldecl, true, {text: 'lights/biground1_flicker {}', binary: false});
bench.renderInspector(hosts.inspector, null);
let li = hosts.inspector.innerHTML;
['Sandbox', 'Color tint', 'Intensity', 'Beam size', 'Flicker', 'Tables it reads', 'flaretable_01_light', '1664, 0 in 4096 x 2048',
  'Declaration'].forEach(t => assert(li.includes(t), 'light inspector shows ' + t));
assert(/<option value="light" selected>/.test(li), 'the light\'s own flicker is the default');
const ic = hosts.inspector.children;
ic.intensity.value = '2.5';
ic.intensity.fire('input');
assert.equal(ic.intensityVal.textContent, '2.5');
ic.beam.value = '9';
ic.beam.fire('input');
assert.equal(ic.beamVal.textContent, '3', 'beam size clamps');
ic.tint.value = '#ff0000';
const n0 = lg.calls.length;
ic.tint.fire('input');
assert(lg.calls.length > n0, 'tint redraws');
assert.deepEqual(Array.from(bench.related()).map(r => r.type + ':' + r.path),
  ['light:lights/biground1', 'light:lights/gauslight', 'table:flaretable_01_light']);

/* Test-flicker with any table. */
ic.flickerSource.value = 'table';
ic.flickerSource.fire('change');
const listReq = take(m => m.op === 'inspect');
assert.equal(listReq.action, 'table_list');
reply(listReq, true, {names: ['blink', 'flaretable_01_light'], total: 2});
bench.renderInspector(hosts.inspector, null);
li = hosts.inspector.innerHTML;
assert(li.includes('<option value="blink">'), 'table names offered');
const ic2 = hosts.inspector.children;
ic2.table.value = 'nosuch';
ic2.table.fire('change');
let smp = take(m => m.op === 'inspect');
assert.equal(smp.action, 'table_samples');
assert.deepEqual(JSON.parse(smp.args), {table: 'nosuch', count: 128});
reply(smp, false, null, 'There is no table named "nosuch" in the game\'s files.');
assert.equal(toasts.length, 1);
bench.renderInspector(hosts.inspector, null);
assert(hosts.inspector.innerHTML.includes('There is no table named &quot;nosuch&quot;'));
const ic3 = hosts.inspector.children;
ic3.table.value = 'blink';
ic3.table.fire('change');
smp = take(m => m.op === 'inspect');
reply(smp, true, {name: 'blink', min: 0, max: 1, snap: true, clamp: false, spline: false, empty: false, points: [[0, 0], [0.5, 1]],
  lo: 0, hi: 1, samples: [0, 0, 1, 1]});
bench.renderInspector(hosts.inspector, null);
assert(hosts.inspector.innerHTML.includes('0 to 1, steps, 2 points'));
flushFrames(1);
assert(wg.calls.some(c => c[0] === 'fillText' && / {2}blink$/.test(c[1])), 'the waveform follows the chosen table');
const ic4 = hosts.inspector.children;
ic4.speed.value = '2';
ic4.speed.fire('input');
assert.equal(ic4.speedVal.textContent, '2');

/* Reset returns every sandbox control to the light's own values. */
lt.reset.fire('click');
assert.equal(lt.wall.attrs['aria-pressed'], 'true');
bench.renderInspector(hosts.inspector, null);
li = hosts.inspector.innerHTML;
assert(/data-env="intensity" min="0" max="4" step="0.05" value="1"/.test(li));
assert(/<option value="light" selected>/.test(li));

/* Unmount cancels the animation; a late reply is ignored. */
posted.length = 0;
const running = Array.from(frames.keys());
assert(running.length === 1);
bench.show(null, '<div class="ab-stage-empty"></div>');
assert(cancelled.includes(running[0]), 'unmount cancels the frame');
assert.equal(frames.size, 0);
reply(smp, true, {samples: [1]});

/* A light whose colour the sandbox cannot evaluate, and one whose image is missing. */
bench.show({type: 'light', path: 'lights/odd', assetKind: LIGHT_KIND});
const oddReq = take(m => m.op === 'inspect');
take(m => m.op === 'declText');
reply(oddReq, true, Object.assign({}, linfo, {name: 'lights/odd', flicker: null, colorExpression: 'unreadable', tables: []}));
const oddCk = take(m => m.op === 'inspect');
reply(oddCk, false, null, 'The light image "lights/x" is not in the game\'s files.');
assert(hosts.canvas.children.wave.hidden, 'no waveform without a flicker');
assert.equal(hosts.toolbar.children.animate.disabled, true);
assert(hosts.canvas.children.view.getContext('2d').calls.some(c => c[0] === 'fillText' && /not in the game's files/.test(c[1])));
bench.renderInspector(hosts.inspector, null);
assert(hosts.inspector.innerHTML.includes('uses values the sandbox cannot play'));
assert(!/<option value="light"/.test(hosts.inspector.innerHTML));

/* Extra env blocks beyond renderParms render cleanly in the inspector. */
bench.show({type: 'env', path: 'test/blocks', assetKind: ENV_KIND});
const blkReq = take(m => m.op === 'inspect');
take(m => m.op === 'declText');
reply(blkReq, true, Object.assign({}, info, {
  blocks: {renderParms: info.effective, sky: {intensity: 2.5}, fog: {heightScale: 0.05}},
  ownBlocks: {sky: {intensity: 2.5}}
}));
bench.renderInspector(hosts.inspector, null);
assert(hosts.inspector.innerHTML.includes('<h3>sky</h3>') && hosts.inspector.innerHTML.includes('<h3>fog</h3>'));

/* Sound-driven light and cubemap cookie caption. */
bench.show({type: 'light', path: 'lights/snd_cube', assetKind: LIGHT_KIND});
const scReq = take(m => m.op === 'inspect');
take(m => m.op === 'declText');
reply(scReq, true, Object.assign({}, linfo, {
  name: 'lights/snd_cube', soundDriven: true,
  image: {name: 'lights/cube', type: 'lightatlas', source: 'snapmap', width: 64, height: 64, mips: 1, format: 'BC4', faces: 6, cubemap: true}
}));
const scCk = take(m => m.op === 'inspect');
reply(scCk, true, {name: 'lights/cube', type: 'lightatlas', source: 'snapmap', format: 'BC4', width: 64, height: 64,
  w: 4, h: 3, channels: 1, cubemap: true, faces: 6, layout: 'horizontal_cross', pixels: 'AAAAAAAAAAAAAAAA'});
bench.renderInspector(hosts.inspector, null);
assert(hosts.inspector.innerHTML.includes('Sound-driven (simulated)'));
assert(hosts.inspector.innerHTML.includes(', cubemap'));
bench.show(null, '');

console.log('asset_stage_env_test.js: OK');
