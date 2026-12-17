/* The Asset Workbench "media" stage (asset_stage_media.js): its pure helpers (matrices, colour transforms,
   reticle matching, font layout, distance-field coverage, movie timelines and drawing) and its four views
   mounted through the real Workbench controller with a small DOM, a recording 2D context and a host queue. */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('node:assert/strict');

const DIR = path.join(__dirname, '..', 'src', 'ui', 'webview');
const STAGE = path.join(DIR, 'asset_stage_media.js');
const stageSrc = fs.readFileSync(STAGE, 'utf8');

let failures = 0;
function check(cond, msg) { if (!cond) { failures++; console.error('FAIL: ' + msg); } }
function near(a, b, eps) { return Math.abs(a - b) <= (eps || 1e-9); }

/* ---- the small DOM ---- */
const calls = [];
function context2d() {
  const g = {
    calls, globalAlpha: 1, globalCompositeOperation: 'source-over', fillStyle: '', strokeStyle: '', lineWidth: 1, font: '',
    imageSmoothingEnabled: true, textAlign: 'left', textBaseline: 'alphabetic', depth: 0
  };
  ['setTransform', 'transform', 'beginPath', 'moveTo', 'lineTo', 'closePath', 'rect', 'fill', 'stroke', 'clip', 'fillRect', 'strokeRect',
    'clearRect', 'drawImage', 'fillText', 'putImageData'].forEach(n => { g[n] = function () { calls.push([n, Array.from(arguments), this.globalCompositeOperation, this.fillStyle]); }; });
  g.save = function () { this.depth++; calls.push(['save']); };
  g.restore = function () { this.depth--; calls.push(['restore']); };
  g.createLinearGradient = () => ({stops: [], addColorStop(o, c) { this.stops.push([o, c]); }});
  g.createRadialGradient = () => ({stops: [], radial: true, addColorStop(o, c) { this.stops.push([o, c]); }});
  g.getImageData = (x, y, w, h) => ({data: new Uint8ClampedArray(Math.max(1, w * h * 4)).fill(200)});
  return g;
}
function element(tag) {
  const el = {
    tag: tag || 'div', innerHTML: '', textContent: '', hidden: false, value: '', checked: false, style: {}, attrs: {}, events: {}, kids: {},
    clientWidth: 800, clientHeight: 500, width: 0, height: 0,
    classList: {set: new Set(), add(c) { this.set.add(c); }, remove(c) { this.set.delete(c); }, toggle(c, on) { if (on === undefined ? !this.set.has(c) : on) this.set.add(c); else this.set.delete(c); }, contains(c) { return this.set.has(c); }},
    setAttribute(k, v) { this.attrs[k] = String(v); }, getAttribute(k) { return this.attrs[k] === undefined ? null : this.attrs[k]; },
    removeAttribute(k) { delete this.attrs[k]; },
    addEventListener(k, f) { this.events[k] = f; },
    querySelector(sel) { if (!this.kids[sel]) this.kids[sel] = element(/cv"|canvas/.test(sel) ? 'canvas' : 'div'); return this.kids[sel]; },
    querySelectorAll() { return []; },
    getContext() { return this.tag === 'canvas' ? (this.g || (this.g = context2d())) : null; },
    getBoundingClientRect() { return {left: 0, top: 0, width: this.clientWidth, height: this.clientHeight}; }
  };
  return el;
}
const timers = new Map();
let clock = 0;
class FakeImage {
  constructor() { this.width = 0; this.height = 0; }
  set src(v) { this._src = v; this.naturalWidth = this.width = 32; this.naturalHeight = this.height = 16; if (this.onload) this.onload(); }
  get src() { return this._src; }
}
const sandbox = vm.createContext({
  console, Math, JSON, Object, Array, String, Number, Uint8ClampedArray, Image: FakeImage,
  document: {createElement: tag => element(tag), documentElement: {}},
  getComputedStyle: () => ({getPropertyValue: n => ({'--text': 'rgb(20, 30, 40)', '--bg': '#f0f0f0', '--accent': '#3366cc'})[n] || ''}),
  window: {devicePixelRatio: 1},
  setInterval(fn) { timers.set(++clock, fn); return clock; }, clearInterval(id) { timers.delete(id); },
  setTimeout(fn) { timers.set(++clock, fn); return clock; }, clearTimeout(id) { timers.delete(id); }
});
vm.runInContext(fs.readFileSync(path.join(DIR, 'assets_workbench.js'), 'utf8'), sandbox);
vm.runInContext(stageSrc, sandbox);
const wb = sandbox.assetsWorkbench;
const spec = wb.getStage('media');
assert(spec, 'the media stage registered');
const H = spec.helpers;

/* ---- source rules ---- */
check(!/[^\x09\x0a\x0d\x20-\x7e]/.test(stageSrc), 'asset_stage_media.js is pure ASCII');
check(!/localStorage|sessionStorage/.test(stageSrc), 'the stage never uses web storage');
check(!/#[0-9a-f]{3,6}\b(?!')/i.test(stageSrc.replace(/'#ffffff'|"#ffffff"|'#' \+|#\?|\^#|#\(|#\[/g, '')), 'no hard-coded colours beyond the white tint default');
const ICONS = new Set(['search', 'minus', 'square', 'copy', 'x', 'play', 'triangle-alert', 'crosshair', 'film', 'type', 'grid', 'clapperboard', 'swatch-book', 'image', 'layers']);
(stageSrc.match(/iconSvg\('([a-z0-9-]+)'\)/g) || []).forEach(m => {
  const name = m.slice(9, -2);
  check(ICONS.has(name), 'icon ' + name + ' is in the page sprite');
});
const css = fs.readFileSync(path.join(DIR, 'studio.css'), 'utf8');
const block = css.slice(css.indexOf('/* Asset Workbench stage: media */'));
const blockEnd = block.search(/\n\s*(\.(?!ab-media-)[a-zA-Z]|\/\*|[a-z][a-z0-9-]*\s*[{,]|:root|@)/);
const mediaCss = blockEnd > 0 ? block.slice(0, blockEnd) : block;
check(css.indexOf('/* Asset Workbench stage: media */') > css.indexOf('.ab-decl-text:focus-visible'), 'the media block sits in the Asset Workbench stage section');
check(css.split('/* Asset Workbench stage: media */').length === 2, 'one media block');
check(!/\bfont-family:(?!\s*Consolas, monospace;)/.test(mediaCss), 'the media CSS uses only the Consolas, monospace stack');
check(mediaCss.length > 200, 'studio.css carries the media block');
check(!/#[0-9a-f]{3,6}\b|rgb\(|rgba\(/i.test(mediaCss), 'the media CSS uses tokens, not colours');
const TOKENS = new Set(['--bg', '--chrome', '--panel', '--panel2', '--border', '--border2', '--text', '--muted', '--accent', '--accentText', '--sel',
  '--selText', '--link', '--field', '--danger', '--ok', '--warnBg', '--warnText', '--infoText', '--dangerText']);
(mediaCss.match(/var\((--[a-zA-Z0-9-]+)\)/g) || []).forEach(v => check(TOKENS.has(v.slice(4, -1)), 'token ' + v + ' exists'));
(mediaCss.match(/^\s*\.([a-z0-9-]+)/gm) || []).forEach(c => check(/^\s*\.ab-media-/.test(c), 'class ' + c.trim() + ' carries the ab-media- prefix'));

/* ---- registration ---- */
check(spec.priority === 10, 'media stage priority is 10');
['icon', 'font', 'swf', 'video'].forEach(t => check(wb.pickStage(t, 'x') === 'media', 'media stage claims ' + t));
check(wb.pickStage('table', 'x') === 'decl', 'media stage leaves other types alone');

/* ---- matrices and colour ---- */
let M = H.mul([2, 0, 0, 2, 10, 5], [1, 0, 0, 1, 3, 4]);
check(M.join() === '2,0,0,2,16,13', 'mul applies the child first');
M = H.mul([0, 1, -1, 0, 0, 0], [1, 0, 0, 1, 5, 0]);
check(H.apply(M, 0, 0).join() === '0,5', 'mul rotates the child translation');
const B = H.fillMatrix([40, 20, 0, 0, 7, 9], true);
check(B.join() === '2,0,0,1,7,9', 'bitmap fill matrices are in twentieths, translation in pixels');
const R = H.fillMatrix([1, 2, 3, 4, 5, 6], false);
check(R.join() === '1,4,3,2,5,6', 'fill matrices read x\' = m0 u + m2 v + m4, y\' = m3 u + m1 v + m5');
const cxa = H.cxFromPlace([128, 256, 256, 256, 10, 0, 0, 0]);
check(near(cxa.m[0], 0.5) && cxa.a[0] === 10, 'colour transform from a placement');
const cxb = H.cxCompose(H.cxFromPlace([256, 256, 256, 128, 0, 0, 0, 0]), cxa);
check(near(cxb.m[0], 0.5) && near(cxb.m[3], 0.5) && cxb.a[0] === 10, 'colour transforms compose child first');
check(H.cxColor(cxa, [200, 100, 50, 255]).join() === '110,100,50,1', 'colour through a transform');
check(H.cxColor(null, [1, 2, 3, 51])[3] === 0.2, 'alpha is 0..1');
check(H.hexRgb('#ff8000').join() === '255,128,0' && H.hexRgb('bad').join() === '255,255,255', 'hex colours');
check(H.cssToHex('rgb(20, 30, 40)') === '#141e28' && H.cssToHex('#abc') === '#aabbcc' && H.cssToHex('nope') === null, 'css colours to hex');
check(H.blendOp(3) === 'multiply' && H.blendOp(8) === 'lighter' && H.blendOp(1) === 'source-over', 'blend modes');

/* ---- reticles, text helpers ---- */
const names = ['chainsaw', 'BFG_rapid', 'BFG', 'gauss_charge_sniper', 'shotgun', 'shotgun_triple', 'DBShotgun', 'reticle0', 'mc_dot_reticle'];
check(H.matchReticle('RETICLE_STYLE_SHOTGUN', names).name === 'shotgun' && H.matchReticle('RETICLE_STYLE_SHOTGUN', names).exact, 'exact reticle name');
check(H.matchReticle('RETICLE_STYLE_BFG_RAPID', names).name === 'BFG_rapid', 'reticle names ignore case and underscores');
check(H.matchReticle('RETICLE_STYLE_DBSHOTGUN', names).name === 'DBShotgun', 'double-barrel reticle');
let m = H.matchReticle('RETICLE_STYLE_SHOTGUN_TRIPLE_MASTERY', names);
check(m.name === 'shotgun_triple' && !m.exact, 'the longest contained name wins');
check(H.matchReticle('RETICLE_STYLE_GAUSS', names).name === 'gauss_charge_sniper', 'a name containing the style');
check(H.matchReticle('RETICLE_STYLE_NONE_SUCH', names) === null && H.matchReticle('', names) === null, 'no match');
check(H.fmtDuration(10.01) === '0:10.01' && H.fmtDuration(125.5) === '2:05.50', 'durations');
check(H.charLabel(65) === '\'A\' U+0041' && H.charLabel(32) === 'space U+0020' && H.charLabel(0x4E2D) === '\'\u4E2D\' U+4E2D', 'glyph labels');
check(H.stripMarkup('<p align="left"><font size="20">A &amp; B</font></p><br/>C') === 'A & B\nC', 'text field markup is stripped');

/* ---- font layout ---- */
const font = H.fontModel({pointSize: 64, ascender: 52, descender: -12, distanceField: true, atlas: {scale: 2},
  glyphs: [[65, 10, 12, 11, 1, 12, 0, 0], [66, 9, 12, 11, -2, 10, 12, 0], [32, 0, 0, 0, 0, 16, 0, 0]]});
check(font.point === 64 && font.map[65].xSkip === 12 && font.atlasScale === 2 && font.df, 'font model');
let lay = H.layoutText(font, 'AB', 64, 'left');
check(lay.quads.length === 2 && lay.quads[0].x === 1 && lay.quads[0].y === 41 && lay.quads[1].x === 10, 'glyphs sit at pen + left, baseline - top');
check(lay.w === 22 && lay.h === 64, 'the text box spans the advances and one line');
lay = H.layoutText(font, 'AB', 128, 'left');
check(lay.quads[1].x === 20 && lay.quads[1].w === 18, 'layout scales with the size');
lay = H.layoutText(font, 'A\nAB A', 64, 'right');
check(lay.lines === 2 && lay.quads.length === 4, 'two lines; spaces draw nothing');
check(lay.quads[0].x === 39 && lay.quads[0].y === 41, 'right alignment shifts the shorter line');
check(lay.quads[1].y === 41 + 64, 'the second line is ascender - descender lower');
lay = H.layoutText(font, 'A?A', 64, 'center');
check(lay.missing === 1 && lay.quads[1].x === 1 + 12 + 16, 'a missing character advances by the space');
check(H.glyphAt(font, 3, 3) === font.map[65] && H.glyphAt(font, 13, 2) === font.map[66] && H.glyphAt(font, 50, 50) === null, 'glyph under the pointer');
check(H.sdfAlpha(128, 0.1) > 100 && H.sdfAlpha(128, 0.1) < 160 && H.sdfAlpha(0, 0.1) === 0 && H.sdfAlpha(255, 0.1) === 255, 'distance-field edge');
check(H.sdfAlpha(140, 0.1) > H.sdfAlpha(120, 0.1), 'coverage rises with distance');

/* ---- movie strings ---- */
const swfData = {width: 1280, height: 720, fps: 60, frames: 3, dictionary: 6, counts: {shape: 1, sprite: 1, editText: 1, image: 1, font: 1},
  scripts: 2, atlas: {image: 'generated/swf/test.bimage', w: 4, h: 2, present: true},
  fonts: [{id: 3, name: 'tt test'}], texts: [{id: 0, var: 'txtVar', text: 'Hi there', size: 24, align: 2, font: 3, b: [0, 0, 300, 40], color: [255, 128, 0, 255]}],
  symbols: [{name: 'hello', id: 1, kind: 'shape', parent: -1}, {name: 'inner', id: 1, kind: 'shape', parent: 2}],
  labels: [{sprite: -1, frame: 1, name: 'intro'}]};
let rows = H.swfRows(swfData, 'overview');
check(rows.length === 3 && rows[0].kind === 'Text field' && rows[0].copy === 'Hi there' && rows[0].detail === '24 px, center', 'overview rows');
rows = H.swfRows(swfData, 'symbols');
check(rows.length === 3 && rows[0].name === 'hello' && rows[1].detail === 'Inside sprite 2' && rows[2].kind === 'Frame label', 'symbol rows');
check(H.filterRows(rows, 'INNER').length === 1 && H.filterRows(rows, '').length === 3 && H.filterRows(rows, 'main timeline').length === 2, 'filtering');
check(rows[2].detail === 'Main timeline, frame 1', 'frame labels count frames from 1, as the movie stores them');
const rl = [{sprite: 7, frame: 2, name: 'rollOnBack'}, {sprite: 7, frame: 17, name: 'rollOffFront'}, {sprite: 7, frame: 31, name: 'rollOnFront'}, {sprite: 8, frame: 5, name: 'rollOnBack'}];
check(H.rollOnFrame(rl, 7) === 30 && H.rollOnFrame(rl, 8) === 4 && H.rollOnFrame(rl, 9) === -1 && H.rollOnFrame(null, 7) === -1, 'roll-on labels, front first, as 0-based frames');
check(H.canvasBlank({getImageData: (x, y, w, h) => ({data: new Uint8ClampedArray(w * h * 4)})}, 30, 20) === true, 'an empty canvas is blank');
check(H.canvasBlank({getImageData: (x, y, w, h) => { const a = new Uint8ClampedArray(w * h * 4); a[3] = 9; return {data: a}; }}, 30, 20) === false, 'one opaque pixel is not blank');
check(H.canvasBlank({getImageData: () => { throw new Error('tainted'); }}, 30, 20) === false, 'an unreadable canvas is not called blank');

/* ---- timelines ---- */
const shape = {k: 'shape', b: [0, 0, 10, 20], f: [{t: 0, s: 0, c: [10, 20, 30, 255], m: [0, 0, 0, 0, 0, 0], gr: [], fp: 0, bm: 65535, v: [0, 0, 10, 0, 0, 10], i: [0, 1, 2]}], l: []};
const inner = {k: 'sprite', fc: 2, st: [2], fr: [[{d: 1, c: 0}], [{d: 1, mv: 1, m: [1, 0, 0, 1, 5, 0]}]]};
const draw = {
  root: {k: 'sprite', fc: 4, st: [], fr: [
    [{d: 1, c: 0, m: [2, 0, 0, 2, 10, -5], n: 'box'}, {d: 2, c: 1, n: 'spin'}],
    [{d: 1, mv: 1, m: [1, 0, 0, 1, 100, 0]}, {d: 3, c: 0, cd: 4}, {d: 4, c: 0, bl: 3, x: [256, 256, 256, 128, 0, 0, 0, 0]}],
    [{r: 2}],
    []]},
  chars: [shape, inner]};
const scene = H.makeScene(draw, {width: 100, height: 50, fps: 30});
let st = H.newState(scene, scene.root);
check(st.frame === 0 && Object.keys(st.list).join() === '1,2' && st.list[1].n === 'box' && st.playing, 'frame 1 places two characters');
const child = st.list[2].child;
check(child && child.frame === 0 && child.playing, 'a placed sprite starts its own timeline');
check(H.rootInstances(st).spin === st.list[2], 'instances by name');
let bb = H.charBounds(scene, 0, null, st.list[1].m);
check(bb.join() === '10,-5,30,35', 'shape bounds through the placement');
bb = H.charBounds(scene, 1, child, [1, 0, 0, 1, 0, 0]);
check(bb.join() === '0,0,10,20', 'sprite bounds follow its display list');
H.stepState(scene, st);
check(st.frame === 1 && st.list[1].m[4] === 100 && st.list[1].n === 'box' && st.list[3].cd === 4 && st.list[4].bl === 3, 'frame 2 moves and adds');
check(child.frame === 1 && !child.playing && child.list[1].m[4] === 5, 'the child reaches its stop frame and stays');
H.stepState(scene, st); H.stepState(scene, st);
check(st.frame === 3 && !st.list[2], 'frame 3 removes the sprite');
H.stepState(scene, st);
check(st.frame === 0 && st.list[2] && st.list[1].m[4] === 10, 'the root loops to frame 1');
H.gotoFrame(scene, st, 2);
check(st.frame === 2 && !st.list[2] && st.list[3], 'scrubbing forward replays the frames between');
H.gotoFrame(scene, st, 1);
check(st.frame === 1 && st.list[2] && st.list[3], 'scrubbing back replays from the start');
H.gotoFrame(scene, st, 99);
check(st.frame === 3, 'scrubbing clamps to the last frame');

/* ---- drawing ---- */
H.gotoFrame(scene, st, 1);
calls.length = 0;
const g = context2d();
H.drawList(g, scene, st, [1, 0, 0, 1, 0, 0], null, 0, 'x');
const fills = calls.filter(c => c[0] === 'fill');
check(fills.length >= 3 && fills[0][3] === 'rgba(10,20,30,1)', 'solid fills draw in their colour');
check(calls.some(c => c[0] === 'clip'), 'a clip layer clips');
check(fills.some(c => c[2] === 'multiply' && c[3] === 'rgba(10,20,30,0.5)'), 'blend mode and colour transform apply');
check(g.depth === 0, 'every save is restored');
const tr = calls.find(c => c[0] === 'setTransform');
check(tr && tr[1].join() === '1,0,0,1,100,0', 'the placement matrix reaches the canvas');
const hidden = H.makeScene({root: {k: 'sprite', fc: 1, st: [], fr: [[{d: 1, c: 0, x: [0, 0, 0, 0, 255, 124, 81, 0]}]]}, chars: [shape]}, {});
const hst = H.newState(hidden, hidden.root);
calls.length = 0;
H.drawList(context2d(), hidden, hst, [1, 0, 0, 1, 0, 0], null, 0, 'x');
check(calls.find(c => c[0] === 'fill')[3] === 'rgba(255,124,81,0)', 'a tint placed at zero alpha draws transparent, as the game does');
hidden.reveal = true;
calls.length = 0;
H.drawList(context2d(), hidden, hst, [1, 0, 0, 1, 0, 0], null, 0, 'x');
check(calls.find(c => c[0] === 'fill')[3] === 'rgba(255,124,81,1)', 'Show hidden parts draws it opaque');

/* ---- morph shapes, static text and PlaceObject3 filters ---- */
const morph = {k: 'morph', b: [0, 0, 10, 10], b2: [10, 20, 50, 60],
  f: [{t: 0, s: 0, c: [10, 20, 30, 255], c2: [110, 120, 130, 155], m: [0, 0, 0, 0, 0, 0], m2: [0, 0, 0, 0, 0, 0],
    gr: [], gr2: [], fp: 0, bm: 65535, v: [0, 0, 10, 0, 0, 10], v2: [10, 20, 50, 20, 10, 60], i: [0, 1, 2]}],
  l: [{w: 1, w2: 3, c: [0, 0, 0, 255], c2: [200, 100, 50, 255], v: [0, 0, 10, 0], v2: [10, 20, 50, 20], i: []}]};
const morphed = H.morphShape(morph, 0.5);
check(morphed.k === 'shape' && morphed.b.join() === '5,10,30,35' && morphed.f[0].c.join() === '60,70,80,205' &&
  morphed.f[0].v.join() === '5,10,30,10,5,35' && morphed.l[0].w === 2, 'morphShape interpolates bounds, colours, vertices and line width');
const fltList = [{t: 1, bx: 8, by: 8, p: 1}, {t: 0, c: [0, 0, 0, 128], bx: 4, by: 4, an: 0, ds: 6, st: 1, f: 0},
  {t: 6, m: [0.5, 0, 0, 0, 0, 0, 1, 0, 0, 20, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0]}];
const fcss = H.filterCss(fltList, null);
check(/blur\(4px\)/.test(fcss) && /drop-shadow\(6px 0px 2px rgba\(0,0,0,0\.502\)\)/.test(fcss), 'filterCss builds blur and drop-shadow');
const fcx = H.filterColorMatrix(null, fltList);
check(fcx && near(fcx.m[0], 0.5) && fcx.a[1] === 20, 'filterColorMatrix folds color matrix into cx');
const richScene = H.makeScene({
  root: {k: 'sprite', fc: 1, st: [], fr: [[{d: 1, c: 0, ra: 0.5, fl: fltList}, {d: 2, c: 2}]]},
  chars: [morph, {k: 'font', name: 'tt rich', g: [65, 66]},
    {k: 'text', b: [0, 0, 100, 30], m: [1, 1, 0, 0, 5, 10], r: [[1, [255, 200, 100, 255], 2, 20, 16, 0, 2]], g: [[0, 12], [1, 10]]}]
}, {});
const rst = H.newState(richScene, richScene.root);
calls.length = 0;
const rg = context2d();
H.drawList(rg, richScene, rst, [1, 0, 0, 1, 0, 0], null, 0, 'x');
check(calls.some(c => c[0] === 'fill' && c[3] === 'rgba(30,90,80,0.804)'), 'morph draws interpolated colour through color-matrix filter');
check(calls.filter(c => c[0] === 'fillText').map(c => c[1][0]).join('') === 'AB', 'static text resolves font glyph codes and draws them');
check(rg.depth === 0, 'every filter save is restored');

/* ---- mounted views through the Workbench controller ---- */
const sent = [], toasts = [], copied = [], jumps = [];
const hosts = {toolbar: element(), canvas: element(), transport: element()};
let applyState = null;
const controller = wb.createWorkbench({
  hosts,
  helpers: {
    post: msg => sent.push(msg), copy: t => copied.push(t), toast: t => toasts.push(t), iconSvg: n => '<svg class="ui-icon"><use href="#icon-' + n + '"></use></svg>',
    jumpToAsset: (type, p) => jumps.push([type, p]), getTarget: () => null, setApplyState: s => { applyState = s; },
    renderIdentity: () => '<div>identity</div>',
    renderDefaultFooter: () => '<div class="ab-foot-target">Reference only: copy its name into your mod.</div>'
      + '<button type="button" class="btn icon icon-button" data-copy="x" title="Copy path" aria-label="Copy path"><svg></svg></button><span class="tl-foot-spacer"></span>'
  },
  refreshInspector() {}
});
function reply(req, data, ok, error) { controller.dispatch({kind: 'assetResult', id: req.id, op: req.op, ok: ok !== false, data, error}); }
function lastRequest() { const r = sent.filter(s => s.cmd === 'assetRequest'); return r[r.length - 1]; }
function sel(type, p, kind) { return {type, path: p, kind, assetKind: kind | 0x100, source: 'snapmap', label: p, typeLabel: type}; }
function tick() { Array.from(timers.values()).forEach(fn => fn()); }
const insp = element(), foot = element();

/* Icon with a decoded image and a virtual-texture model icon. */
controller.show(sel('icon', 'snapicons/star', 25));
let req = lastRequest();
check(req && req.op === 'inspect' && req.stage === 'media' && req.action === 'icon' && req.name === 'snapicons/star' && req.assetKind === 0x119, 'icon mount asks for the icon');
check(/data-media-zoom/.test(hosts.toolbar.innerHTML) && /data-media="background"/.test(hosts.toolbar.innerHTML) && !/Crosshair/.test(hosts.toolbar.innerHTML), 'icon toolbar: zoom and backdrop, no guide');
calls.length = 0;
reply(req, {name: 'snapicons/star', type: 'snapCustomIcon', fields: [['paletteIcon', 'snap/icon_mat'], ['poiType', 'POI_ARMOR']],
  images: [{role: 'paletteIcon', material: 'snap/icon_mat', hasMaterial: true, image: 'textures/icons/star', vt: false, w: 32, h: 16, fullW: 32, fullH: 16, uri: 'data:image/png;base64,AA'},
    {role: 'modelIcon', material: 'snap/vt_mat', hasMaterial: true, image: null, vt: true}]});
check(calls.some(c => c[0] === 'drawImage'), 'the decoded icon is drawn');
check(/32 x 16/.test(hosts.canvas.kids['[data-media="dims"]'].textContent), 'the dimensions pill');
check(controller.info().badge === '32 x 16' && controller.info().title === 'HUD icon', 'icon header');
controller.renderInspector(insp, foot);
check(/HUD tint/.test(insp.innerHTML) && /POI_ARMOR/.test(insp.innerHTML) && /Virtual texture/.test(insp.innerHTML), 'icon inspector: tint, settings, images');
const iconCopy = controller.copyItems();
check(iconCopy && iconCopy.some(c => c.label === 'Copy ID' && c.text === 'snapicons/star')
  && iconCopy.some(c => c.label === 'Copy path' && c.text === 'textures/icons/star'), 'icon copyItems offer Copy ID and Copy path');
let rel = controller.related();
check(rel.length === 3 && rel[0].type === 'material' && rel[1].type === 'image' && rel[2].path === 'snap/vt_mat', 'icon related links');

/* A virtual-texture-only tile image: the material preview transport. */
controller.show(sel('icon', 'tiles/vt', 25));
req = lastRequest();
reply(req, {name: 'tiles/vt', type: 'snapTileImage', fields: [['image', 'snap/vt_mat']],
  images: [{role: 'image', material: 'snap/vt_mat', hasMaterial: true, image: null, vt: true}]});
let pv = sent[sent.length - 1];
check(pv.cmd === 'requestPreview' && pv.name === 'snap/vt_mat' && pv.assetKind === 0, 'a VT icon asks for the material preview');
controller.dispatch({kind: 'previewRequested', name: 'other', ok: true});
check(timers.size === 0, 'previews for other names are ignored');
controller.dispatch({kind: 'previewRequested', name: 'snap/vt_mat', ok: true});
check(timers.size === 0 && !sent.some(m => m.cmd === 'getPreview'), 'icons await a single completion without a timer');
calls.length = 0;
controller.dispatch({kind: 'previewImage', name: 'snap/vt_mat', ok: true, uri: 'data:image/png;base64,AA'});
check(timers.size === 0 && calls.some(c => c[0] === 'drawImage'), 'the preview arrives and draws');

/* A reticle: the HUD reticle movie, matched by name. */
controller.show(sel('icon', 'weaponreticle/mp/shotgun', 25));
check(/Crosshair guide/.test(hosts.toolbar.innerHTML) && controller.info().title === 'Weapon reticle', 'reticles get the crosshair guide');
req = lastRequest();
reply(req, {name: 'weaponreticle/mp/shotgun', type: 'weaponReticle', fields: [['style', 'RETICLE_STYLE_SHOTGUN']], images: [],
  reticle: {style: 'RETICLE_STYLE_SHOTGUN', movie: 'swf/mp_reticle.swf'}});
req = lastRequest();
check(req.action === 'swf' && req.name === 'swf/mp_reticle.swf' && req.assetKind === (15 | 0x100) && JSON.parse(req.args).draw === 1, 'the reticle movie is read with draw data');
calls.length = 0;
reply(req, {width: 1280, height: 720, fps: 30, frames: 1, atlas: {present: true}, draw: {
  root: {k: 'sprite', fc: 1, st: [], fr: [[{d: 1, c: 1, m: [1, 0, 0, 1, 640, 360], n: 'shotgun'}, {d: 2, c: 1, m: [1, 0, 0, 1, 0, 0], n: 'chainsaw'}]]},
  chars: [shape, inner]}, labels: [{sprite: 1, frame: 2, name: 'rollOnFront'}]});
req = lastRequest();
check(req.action === 'swfatlas' && req.name === 'swf/mp_reticle.swf', 'then its atlas');
check(calls.some(c => c[0] === 'fill'), 'the matched reticle shape is drawn');
const rt = calls.find(c => c[0] === 'setTransform' && c[1][0] > 1);
check(rt && rt[1][4] > 400 && near(rt[1][5], 250), 'the reticle jumps to its roll-on frame (moved right) about the stage centre');
const reticleTimer = timers.size;
check(reticleTimer === 0, 'a reticle parked at its authored stop frame schedules no work');
controller.renderInspector(insp, foot);
check(/<option value="shotgun" selected>/.test(insp.innerHTML) && /aria-label="Reticle shape"/.test(insp.innerHTML), 'the reticle inspector names the matched shape');
const retCopy = controller.copyItems();
check(retCopy && retCopy.some(c => c.label === 'Copy style' && c.text === 'RETICLE_STYLE_SHOTGUN'), 'reticle copyItems include Copy style');
rel = controller.related();
check(rel.some(r => r.type === 'swf' && r.path === 'swf/mp_reticle.swf'), 'the reticle links its movie');

/* Font. */
controller.show(sel('font', 'test font', 26));
check(timers.size === 0, 'unmount stops the reticle timer');
req = lastRequest();
check(req.action === 'font', 'font mount asks for the font');
check(/data-media-size="fit"/.test(hosts.toolbar.innerHTML) && /data-media-size="1.5"/.test(hosts.toolbar.innerHTML), 'font toolbar');
calls.length = 0;
reply(req, {name: 'test font', pointSize: 64, ascender: 52, descender: -12, glyphCount: 3, distanceField: true,
  glyphs: [[65, 10, 12, 11, 1, 12, 0, 0], [66, 9, 12, 11, -2, 10, 12, 0], [32, 0, 0, 0, 0, 16, 0, 0]],
  materials: [{name: 'fonts/test_font/64_df.tga', present: true}, {name: 'snapmap/test_font_worldText', present: false}],
  atlas: {image: 'fonts/test_font/64_df.tga$borderclamp$alpha', w: 64, h: 32, scale: 1, format: 5, uri: 'data:image/png;base64,AA'}});
check(calls.filter(c => c[0] === 'drawImage').length >= 3 && calls.some(c => c[0] === 'putImageData'), 'the type tester draws glyphs and thresholds them');
controller.renderInspector(insp, foot);
check(/Sample text/.test(insp.innerHTML) && /RIP AND TEAR/.test(insp.innerHTML) && /value="#141e28"/.test(insp.innerHTML) && /Distance field/.test(insp.innerHTML), 'font inspector');
check(controller.info().badge === '3 glyphs', 'font badge');
rel = controller.related();
check(rel.length === 2 && rel[0].type === 'image' && rel[1].path === 'fonts/test_font/64_df.tga', 'font related links');
const fontCopy = controller.copyItems();
check(fontCopy && fontCopy.some(c => c.label === 'Copy path' && /64_df\.tga\$borderclamp\$alpha/.test(c.text)), 'font copyItems include the atlas path');

/* A font the game cannot read. */
controller.show(sel('font', 'old-font', 26));
reply(lastRequest(), null, false, 'This font uses an older format the game no longer reads.');
check(/older format/.test(hosts.canvas.kids['[data-media="note"]'].textContent), 'the refusal is shown on the stage');

/* Movie. */
controller.show(sel('swf', 'swf/test.swf', 15));
req = lastRequest();
check(req.action === 'swf' && JSON.parse(req.args).draw === 1, 'movie mount asks for draw data');
const swfReply = Object.assign({}, swfData, {draw});
reply(req, swfReply);
req = lastRequest();
check(req.action === 'swfatlas', 'a movie with an atlas reads it');
check(hosts.transport.hidden === false && /data-media="scrub"/.test(hosts.transport.innerHTML) && /max="3"/.test(hosts.transport.innerHTML), 'the transport scrubs the frames');
const host = hosts.canvas.kids['[data-media="swf"]'];
check(!/framecap/.test(host.innerHTML), 'no caption above the movie');
host.kids['[data-media="fold"]'].events.click();
const movieRows = host.kids['[data-media="rows"]'];
check(/txtVar/.test(movieRows.innerHTML) && /data-media-copy="Hi there"/.test(movieRows.innerHTML), 'expanded text table');
controller.renderInspector(insp, foot);
check(/Movie/.test(insp.innerHTML) && !/data-media="filter"/.test(insp.innerHTML), 'filter belongs to the table');
const swfCopy = controller.copyItems();
check(swfCopy && swfCopy.some(c => c.label === 'Copy path' && c.text === 'generated/swf/test.bswf'), 'movie copyItems include the archive path');
const filter = host.kids['[data-media="filter"]'];
filter.value = 'nothing-here';
filter.events.input();
check(/No matches/.test(movieRows.innerHTML), 'the filter narrows the table');
filter.value = 'Hi there';
filter.events.input();
check(/Hi there/.test(movieRows.innerHTML), 'the filter restores matching text');
const play = hosts.transport.kids['[data-media="play"]'];
play.events.click();
check(timers.size === 1, 'play starts the timeline');
tick();
check(/Frame 2 of 3/.test(hosts.transport.kids['[data-media="framenum"]'].textContent), 'the frame readout follows');
rel = controller.related();
check(rel.length === 1 && rel[0].path === 'generated/swf/test.bimage', 'movie related links');

/* Video with decoded poster frame and frame scrubber. */
controller.show(sel('video', 'video/intro/logo.bik', 27));
check(timers.size === 0, 'unmount stops playback');
req = lastRequest();
check(req.action === 'video', 'video mount asks for the header');
calls.length = 0;
reply(req, {name: 'video/intro/logo.bik', codec: 'Bink 2', revision: 'j', width: 1920, height: 1080, frames: 300, fps: 29.97, seconds: 10.01,
  audioTracks: 1, bytes: 2097152, canDecode: true, frame: 0, frameW: 640, frameH: 360, uri: 'data:image/png;base64,AA',
  materials: ['gui/video_mat', 'gui/video_mat2']});
controller.renderInspector(insp, foot);
check(/Bink 2/.test(insp.innerHTML) && /1920 x 1080/.test(insp.innerHTML) && /0:10.01/.test(insp.innerHTML) && /2.0 MB/.test(insp.innerHTML), 'video inspector');
check(/data-media="vcv"/.test(hosts.canvas.innerHTML) && calls.some(c => c[0] === 'drawImage'), 'decoded poster frame draws on the video canvas');
check(hosts.transport.hidden === false && /data-media="vscrub"/.test(hosts.transport.innerHTML) && /max="300"/.test(hosts.transport.innerHTML), 'video transport scrubs frames');
check(!/data-media-jump="gui\/video_mat2"/.test(hosts.canvas.innerHTML), 'unobstructed screen');
check(controller.info().badge === 'Bink 2, 0:10.01' && controller.info().title === 'Video', 'video header');
const vscrub = hosts.transport.kids['[data-media="vscrub"]'];
vscrub.value = '42';
vscrub.events.input();
req = lastRequest();
check(req.action === 'video_frame' && JSON.parse(req.args).frame === 41, 'scrubbing asks for video_frame');
calls.length = 0;
reply(req, {name: 'video/intro/logo.bik', frame: 41, frames: 300, width: 1920, height: 1080, w: 640, h: 360, uri: 'data:image/png;base64,AA'});
check(calls.some(c => c[0] === 'drawImage') && /Frame 42 of 300/.test(vscrub.title), 'scrubbed video frame draws and updates readout');
controller.renderInspector(insp, foot);
check(!/data-ab-jump="material" data-ab-path="gui\/video_mat"/.test(insp.innerHTML), 'materials listed only once in the shared links');
const vidCopy = controller.copyItems();
check(vidCopy && vidCopy.some(c => c.label === 'Copy path' && c.text === 'base/video/intro/logo.bik'), 'video copyItems include the file path');
rel = controller.related();
check(rel.length === 2 && rel[1].type === 'material', 'video related links');

// Never keep the video stream playing behind another Studio tab.
const vplay = hosts.transport.kids['[data-media="vplay"]'];
vplay.events.click();
check(timers.size === 1 && vplay.title === 'Pause', 'playback exposes the same Pause control');
controller.dispatch({kind:'abTabHidden'});
check(!timers.size && vplay.title === 'Play', 'leaving Assets stops video playback');

/* A video the game folder lacks. */
controller.show(sel('video', 'video/short.bik', 27));
reply(lastRequest(), null, false, 'This video file is empty or cut short.');
check(/No video view/.test(hosts.canvas.innerHTML) && /cut short/.test(hosts.canvas.innerHTML), 'the video refusal is shown');

controller.show(null, 'Pick an asset');
check(hosts.canvas.innerHTML === 'Pick an asset' && timers.size === 0, 'clearing the selection unmounts cleanly');
check(applyState === null && toasts.length === 0, 'no apply state or toasts');

if (failures) { console.error(failures + ' failure(s)'); process.exit(1); }
console.log('asset_stage_media_test: all checks passed');
