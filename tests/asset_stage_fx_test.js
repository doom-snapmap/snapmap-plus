/* The Asset Workbench "fx" stage (src/ui/webview/asset_stage_fx.js) in a vm sandbox with a small fake DOM:
   registration and stage choice, the requests it posts, the timeline and simulators it draws from parse
   replies, the toolbar, transport, keyboard and pointer controls, the drawer and its links, unmount, and the
   pure helpers the simulators run on. Also checks the file and its studio.css block against the Studio's
   rules (ASCII, existing tokens, sprite icons). */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('node:assert/strict');

const WEB = path.join(__dirname, '..', 'src', 'ui', 'webview');
const STAGE_SRC = fs.readFileSync(path.join(WEB, 'asset_stage_fx.js'), 'utf8');
const CSS = fs.readFileSync(path.join(WEB, 'studio.css'), 'utf8').replace(/\r\n/g, '\n');
const HTML = fs.readFileSync(path.join(WEB, 'mockup.html'), 'utf8');

/* ---- a fake DOM ---- */
let rafQueue = [], rafNext = 0, cancelled = 0, drawCalls = {};
const windowListeners = {};
function recorder() {
  const target = {
    createRadialGradient() { return {addColorStop() {}}; },
    createImageData(w, h) { return {width: w, height: h, data: new Uint8ClampedArray(w * h * 4)}; },
    measureText(s) { return {width: String(s).length * 6}; }
  };
  return new Proxy(target, {
    get(t, k) {
      if (k in t) return t[k];
      return function () { drawCalls[k] = (drawCalls[k] || 0) + 1; };
    },
    set(t, k, v) { t[k] = v; return true; }
  });
}
function element(tag) {
  const el = {
    tagName: tag || 'div', innerHTML: '', textContent: '', value: '', hidden: false, disabled: false, style: {},
    attrs: {}, events: {}, children: {}, width: 0, height: 0, clientWidth: 600, clientHeight: 300,
    classes: new Set(),
    setAttribute(k, v) { this.attrs[k] = String(v); },
    getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; },
    removeAttribute(k) { delete this.attrs[k]; },
    addEventListener(k, f) { (this.events[k] = this.events[k] || []).push(f); },
    removeEventListener(k, f) { this.events[k] = (this.events[k] || []).filter(g => g !== f); },
    fire(k, e) { (this.events[k] || []).slice().forEach(f => f.call(this, e || {})); },
    querySelector(sel) {
      if (!this.children[sel]) this.children[sel] = element(sel.indexOf('canvas') >= 0 ? 'canvas' : 'div');
      return this.children[sel];
    },
    querySelectorAll() { return []; },
    getBoundingClientRect() { return {left: 0, top: 0, width: this.clientWidth, height: this.clientHeight}; },
    getContext() { return this._g || (this._g = recorder()); }
  };
  el.classList = {
    add: c => el.classes.add(c), remove: c => el.classes.delete(c), contains: c => el.classes.has(c),
    toggle: (c, on) => { if (on === undefined ? !el.classes.has(c) : on) el.classes.add(c); else el.classes.delete(c); }
  };
  return el;
}
const tokens = {'--text': 'rgb(27, 29, 33)', '--muted': 'rgb(107, 114, 128)', '--accent': 'rgb(47, 122, 214)', '--border': 'rgb(228, 230, 234)',
  '--border2': 'rgb(211, 214, 219)', '--panel': 'rgb(255, 255, 255)', '--panel2': 'rgb(251, 251, 252)', '--sel': 'rgb(231, 240, 251)',
  '--tlLane0': '#1d66b8', '--tlLane1': '#0f7a6c', '--tlLane2': '#7a4fc4', '--tlLane3': '#b03a68', '--tlLane4': '#8a5a00', '--tlLane5': '#2b7330'};
const sandbox = vm.createContext({
  console,
  window: {devicePixelRatio: 1, matchMedia: () => ({matches: false}),
    addEventListener(k, f) { (windowListeners[k] = windowListeners[k] || []).push(f); },
    removeEventListener(k, f) { windowListeners[k] = (windowListeners[k] || []).filter(g => g !== f); }},
  document: {documentElement: {className: ''}, body: {}, createElement: tag => element(tag)},
  getComputedStyle: () => ({getPropertyValue: n => tokens[n] || '', backgroundColor: 'rgb(25, 26, 29)', fontFamily: '"Segoe UI", Tahoma, Arial, sans-serif'}),
  requestAnimationFrame: fn => { rafQueue.push(fn); return ++rafNext; },
  cancelAnimationFrame: () => { cancelled++; rafQueue = []; },
  atob: s => Buffer.from(s, 'base64').toString('binary')
});
vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_workbench.js'), 'utf8'), sandbox);
vm.runInContext(STAGE_SRC, sandbox);
const wbApi = sandbox.assetsWorkbench;
const spec = wbApi.getStage('fx');
const lib = spec.lib;
const fireChoices = lib.triggerOptions([
  {startOn:['FX_WEAPON_START_FIRE']},
  {startOn:['FX_WEAPON_START_FIRE'], extra:['FX_EXTRA_COND_QUAD','FX_EXTRA_COND_PRIMARY_FIRE']}
], ['FX_WEAPON_START_FIRE']);
assert.equal(fireChoices.length, 2);
assert.equal(fireChoices[0].value, 'FX_WEAPON_START_FIRE');
assert.match(fireChoices[1].label, /Quad/);
const camera = lib.effectView({w:480,h:640,yaw:0,pitch:0,sel:-1,zoom:1,layers:[
  {action:{offset:[0,0,20],size:1.3},fit:{minX:-5,maxX:5,minY:-5,maxY:5}},
  {action:{offset:[0,0,0],size:1},fit:{minX:-1,maxX:1,minY:-1,maxY:1}}
]});
assert(Math.abs(camera.oy + 12.75) < 0.001, 'frame the offset muzzle flash and energy core together');
assert((26.5 + camera.oy) * camera.scale < 320, 'the muzzle flash fits vertically');
/* Values made inside the sandbox carry its prototypes: compare them as JSON. */
const same = (a, b, msg) => assert.equal(JSON.stringify(a), JSON.stringify(b), msg);
function frame(ts) { const q = rafQueue; rafQueue = []; q.forEach(f => f(ts)); }

/* ---- the Workbench around the stage ---- */
const sent = [], jumps = [], copies = [];
let refreshes = 0, header = null;
const hosts = {toolbar: element(), canvas: element(), transport: element(), inspector: element(), footer: element()};
hosts.transport.hidden = true;
const wb = wbApi.createWorkbench({
  hosts,
  helpers: {post: m => sent.push(m), jumpToAsset: (t, p) => jumps.push([t, p]), copy: t => copies.push(t),
    highlight: t => '<hl>' + t + '</hl>', iconSvg: n => '<svg data-icon="' + n + '"></svg>', toast() {}},
  onChange: info => { header = info; },
  refreshInspector: () => { refreshes++; wb.renderInspector(hosts.inspector, hosts.footer); }
});
const drain = () => sent.splice(0);
function reply(req, data, ok = true, error = '') { wb.dispatch({kind: 'assetResult', id: req.id, op: req.op, ok, data, error}); }
function sel(type, p, kind) { return {type, path: p, kind, assetKind: kind | 0x100, source: 'snapmap', label: p, typeLabel: type}; }
function q(host, key) { return host.querySelector('[data-fx="' + key + '"]'); }

/* ---- registration ---- */
assert(wbApi.listStages().includes('fx'));
for (const t of ['fx', 'particle', 'ribbon', 'flare', 'ebolt']) assert.equal(wbApi.pickStage(t, 'x', {}), 'fx', t);
assert.equal(wbApi.pickStage('material', 'x', {}), 'decl');
assert.equal(spec.priority, 10);

/* ---- the fx timeline ---- */
const FX = {name: 'fx/test/boom', type: 'fx', source: 'snapmap', kind: 'fx', inherit: [],
  actions: [
    {index: 0, name: 'burst', group: 'boom', type: 'FX_PARTICLE', label: 'Particle', lane: 0, start: 0.1, startMax: 0.25, duration: 1, infinite: false,
      looping: false, restart: false, fadeIn: 0, fadeOut: 0.5, size: 1, hasColor: false, color: [1, 1, 1, 1], offset: [0, 0, 0], startOn: [], stopOn: [],
      extra: [], tags: ['fx_head'], origin: '', rotation: '', refs: [0], params: [['declPrt', 'particles/test/spark']]},
    {index: 1, name: 'bang', group: '', type: 'FX_SOUND', label: 'Sound', lane: 1, start: 0, startMax: 0, duration: 2, infinite: false, looping: false,
      fadeIn: 0, fadeOut: 0, size: 1, hasColor: false, color: [1, 1, 1, 1], startOn: [], stopOn: [], tags: [], refs: [1], params: []},
    {index: 2, name: 'glow', type: 'FX_LIGHT', label: 'Light', lane: 2, start: 0, startMax: 0, duration: 2, infinite: true, looping: true,
      fadeIn: 0, fadeOut: 0, size: 1, hasColor: true, color: [0.5, 0.25, 1, 1], startOn: ['FX_START_DEATH_1'], stopOn: [], tags: [], refs: [2, 3],
      params: [['radius.x', '200'], ['lightMtr', 'lights/test/round']]},
    {index: 3, name: '', type: 'FX_RENDERPARM', label: 'Render parm', lane: 5, start: 0, startMax: 0, duration: 2, refs: [], params: []}
  ],
  duration: 2, span: 2, looping: true,
  assets: [{type: 'particle', path: 'particles/test/spark', key: 'declPrt', count: 1}, {type: 'sound', path: 'effects/test/bang', key: 'sound', count: 1},
    {type: 'light', path: 'lights/test/round', key: 'lightMtr', count: 2}, {type: 'table', path: 'tables/test/flicker', key: 'intensityTable', count: 1}]};

assert.equal(wb.show(sel('fx', 'fx/test/boom', 4)), true);
assert.doesNotMatch(hosts.toolbar.innerHTML, /data-fx="(play|loop|restart)"/);
assert.match(hosts.toolbar.innerHTML, /data-fx="mode"/);
for (const key of ['play','loop','restart']) assert(hosts.transport.innerHTML.includes('data-fx="' + key + '"'));
assert.equal(hosts.transport.hidden, false);
assert.match(hosts.transport.innerHTML, /type="range"[^>]*aria-label="Preview time"/);
assert.match(hosts.canvas.innerHTML, /Reading the effect/);
let reqs = drain();
const parseReq = reqs.find(m => m.op === 'inspect'), declReq = reqs.find(m => m.op === 'declText');
same([parseReq.cmd, parseReq.stage, parseReq.action, parseReq.args, parseReq.name, parseReq.assetKind],
  ['assetRequest', 'fx', 'parse', '{}', 'fx/test/boom', 0x104]);
assert(declReq && declReq.name === 'fx/test/boom');
wb.renderInspector(hosts.inspector, hosts.footer);
assert.doesNotMatch(hosts.inspector.innerHTML, /Reading the effect/);

reply(parseReq, FX);
const child = drain().find(m => m.name === 'particles/test/spark');
assert(child && child.action === 'parse' && child.assetKind === 5, 'the composite requests its particle layer');
assert.match(hosts.canvas.innerHTML, /<canvas class="ab-fx-canvas"/);
const tb = {play: q(hosts.transport, 'play'), loop: q(hosts.transport, 'loop'), restart: q(hosts.transport, 'restart')};
const tr = {play: tb.play, range: q(hosts.transport, 'range'), time: q(hosts.transport, 'time')};
assert.equal(tb.play.getAttribute('aria-label'), 'Pause');
assert.match(hosts.inspector.innerHTML, /<h3>Layers /);
assert.doesNotMatch(hosts.inspector.innerHTML, /data-fx-item="1"/, 'sound has no visual layer');
q(hosts.toolbar, 'mode').fire('click');
assert.equal(tr.time.textContent, '0.00s / 2.00s');
assert(drawCalls.fillText > 0 && drawCalls.fillRect > 0, 'the ruler, lanes and bars are drawn');

for (let t = 1000; t <= 1500; t += 100) frame(t);
assert.equal(tr.time.textContent, '0.50s / 2.00s');
assert.equal(tr.range.value, '250');
frame(1600); frame(1700); frame(1800); frame(1900); frame(2000); frame(2100); frame(2200); frame(2300); frame(2400); frame(2500);
frame(2600); frame(2700); frame(2800); frame(2900); frame(3000); frame(3100);
assert.equal(tr.time.textContent, '0.10s / 2.00s', 'Loop wraps the playhead');
tb.loop.fire('click');
assert.equal(tb.loop.getAttribute('aria-pressed'), 'false');
for (let t = 3200; t <= 5200; t += 100) frame(t);
assert.equal(tr.time.textContent, '2.00s / 2.00s');
assert.equal(tb.play.getAttribute('aria-label'), 'Play', 'without Loop the preview stops at the end');
tb.restart.fire('click');
assert.equal(tr.time.textContent, '0.00s / 2.00s');
assert.equal(tb.play.getAttribute('aria-label'), 'Pause');
tr.range.value = '500';
tr.range.fire('input');
assert.equal(tr.time.textContent, '1.00s / 2.00s');
assert.equal(tb.play.getAttribute('aria-label'), 'Play', 'scrubbing pauses');

/* click a bar, then double-click it to open its asset */
const stageCanvas = hosts.canvas.querySelector('[data-fx="canvas"]');
const lay = lib.timelineLayout(FX);
const lightRow = lay.lanes.find(l => l.lane === 2).rows[0];
const pps = (600 - 12 - 150) / 2;
refreshes = 0;
stageCanvas.fire('mousedown', {clientX: 150 + 0.5 * pps, clientY: lightRow.y + 9});
assert.equal(refreshes, 1);
assert.match(hosts.inspector.innerHTML, /class="ab-fx-row ab-fx-selected"><button type="button" class="ab-fx-item" data-fx-item="2" aria-pressed="true"/);
assert.match(hosts.inspector.innerHTML, /<dt>Runs<\/dt><dd>Until the effect is stopped<\/dd>/);
assert.match(hosts.inspector.innerHTML, /<dt>Starts on<\/dt><dd>FX_START_DEATH_1<\/dd>/);
assert.match(hosts.inspector.innerHTML, /<th scope="row">radius.x<\/th><td>200<\/td>/);
assert.match(hosts.inspector.innerHTML, /--fx-swatch:rgba\(128,64,255,1\)/);
stageCanvas.fire('dblclick', {clientX: 150 + 0.5 * pps, clientY: lightRow.y + 9});
same(jumps.pop(), ['light', 'lights/test/round']);
/* the ruler scrubs */
stageCanvas.fire('mousedown', {clientX: 150 + 1.5 * pps, clientY: 10});
assert.equal(tr.time.textContent, '1.50s / 2.00s');
(windowListeners.mouseup || []).forEach(f => f({}));
/* keyboard: arrows walk the actions in lane order, Enter opens, Space plays */
const key = k => { let prevented = false; stageCanvas.fire('keydown', {key: k, preventDefault() { prevented = true; }}); return prevented; };
assert(key('ArrowDown'));
assert.match(hosts.inspector.innerHTML, /data-fx-item="3" aria-pressed="true"/, 'after the light comes the render parm lane');
assert(key('ArrowUp'));
assert(key('ArrowUp'));
assert.match(hosts.inspector.innerHTML, /data-fx-item="1" aria-pressed="true"/);
key('Enter');
same(jumps.pop(), ['sound', 'effects/test/bang']);
key(' ');
assert.equal(tb.play.getAttribute('aria-label'), 'Pause');
key(' ');
key('Home');
assert.equal(tr.time.textContent, '0.00s / 2.00s');
assert.equal(key('x'), false);

/* the drawer: summary, lanes, links, declaration */
const ins = hosts.inspector;
assert.match(ins.innerHTML, /<h3>Effect<\/h3>/);
assert.match(ins.innerHTML, /<dt>Duration<\/dt><dd>2.00s<\/dd>/);
assert.match(ins.innerHTML, /<dt>Looping<\/dt><dd>Yes<\/dd>/);
assert.match(ins.innerHTML, /class="ab-fx-lane tl-lane-0">Particles 1<\/span>/);
assert.match(ins.innerHTML, /data-fx-jump="particle" data-fx-path="particles\/test\/spark"/);
assert.match(ins.innerHTML, /Reading the declaration/);
const click = target => ins.fire('click', {target});
const closestFor = map => ({closest: s => map[s] || null});
click(closestFor({'[data-fx-jump]': {getAttribute: a => a === 'data-fx-jump' ? 'table' : 'tables/test/flicker'}}));
same(jumps.pop(), ['table', 'tables/test/flicker']);
click(closestFor({'[data-fx-item]': {getAttribute: () => '1'}}));
assert.match(ins.innerHTML, /data-fx-item="1" aria-pressed="false"/, 'clicking the selected item clears the highlight');
reply(declReq, {name: 'fx/test/boom', type: 'fx', text: '{ edit = {} }'});
assert.match(ins.innerHTML, /<details class="ab-fx-decl" data-fx-decl="1"><summary>Declaration<\/summary><div class="ab-decl ab-fx-decl-text"><pre class="ab-decl-text" tabindex="0"><hl>\{ edit = \{\} \}<\/hl><\/pre>/);
ins.fire('toggle', {target: {open: true, getAttribute: a => a === 'data-fx-decl' ? '1' : null}});
wb.renderInspector(hosts.inspector, hosts.footer);
assert.match(ins.innerHTML, /data-fx-decl="1" open>/, 'the declaration stays open across re-renders');
click(closestFor({'[data-fx-copy]': {}}));
same(copies.pop(), '{ edit = {} }');
const rel = wb.related();
same(rel.map(r => [r.type, r.path]), FX.assets.map(a => [a.type, a.path]));
assert.equal(rel[2].label, 'lights/test/round (2 uses)');

/* unmount: the frame loop, window listeners and late replies all stop */
const liveMoves = (windowListeners.mousemove || []).length;
assert(liveMoves >= 1);
key(' ');
const cancelledBefore = cancelled;
wb.show(null);
assert(cancelled > cancelledBefore, 'unmount cancels the frame loop');
assert.equal((windowListeners.mousemove || []).length, liveMoves - 1);
assert.equal(hosts.canvas.innerHTML, '');
assert.equal(hosts.transport.hidden, true);
const jumpsBefore = jumps.length;
ins.fire('click', {target: closestFor({'[data-fx-jump]': {getAttribute: () => 'x'}})});
assert.equal(jumps.length, jumpsBefore, 'the drawer ignores clicks once the stage is gone');
reply(parseReq, FX);

/* ---- a parse failure and an empty effect ---- */
wb.show(sel('fx', 'fx/test/none', 4));
reqs = drain();
reply(reqs.find(m => m.op === 'inspect' && m.action === 'parse'), null, false, "This asset is not in the game's files.");
assert.match(hosts.canvas.innerHTML, /<strong>No preview<\/strong><p>This asset is not in the game's files.<\/p>/);
assert.equal(hosts.transport.hidden, true);
assert.doesNotMatch(hosts.inspector.innerHTML, /This asset is not in the game/, "the canvas already contains the error");
wb.show(sel('fx', 'fx/test/empty', 4));
reqs = drain();
reply(reqs.find(m => m.op === 'inspect' && m.action === 'parse'), {kind: 'fx', actions: [], duration: 0, span: 0, assets: []});
assert.match(hosts.canvas.innerHTML, /Nothing to play<\/strong><p>This effect has no timed actions./);

/* ---- a particle system ---- */
const parm = (a, b, calc, extra) => Object.assign({val0: a, val1: b === undefined ? a : b, variance: 0, calc: calc || 'generic', table: -1}, extra || {});
const sprite = Buffer.from([255, 255, 255, 255, 255, 255, 255, 0, 255, 255, 255, 128, 255, 255, 255, 255]).toString('base64');
const stage = (over) => Object.assign({index: 0, name: 'Sparks', gpu: false, material: 'textures/test/spark_mat', mesh: '', blend: 'add', program: 'basicadd',
  bounds: [[-8, -8, -8], [8, 8, 24]], count: 12, cycles: 1, life: parm(0.5, 0.75), deadTime: parm(0), bunching: 0, timeOffset: 0, isLight: false,
  color: [parm(1), parm(0.5), parm(1), parm(1)], fadeColor: [0, 0, 0, 0], fadeIn: 0.1, fadeOut: 0.5, brightness: parm(1), size: parm(4, 7, 'eval'),
  aspect: parm(1), orientation: {type: 'POR_VIEW', segmentLength: 0, numTrails: 0}, rotation: parm(0), initialAngle: parm(0),
  speed: [parm(0, 0, 'integrate'), parm(0, 0, 'integrate'), parm(100, 20, 'eval')], offset: [parm(0), parm(0), parm(0)],
  acceleration: [parm(0), parm(0), parm(0)], direction: {type: 'PDIR_CONE', angle: 30}, distribution: {type: 'PDIST_RECT', size: [parm(0), parm(0), parm(0)]},
  gravity: parm(50), gravityWorld: true, tex: {type: '', columns: 2, rows: 2, startFrame: 0, rate: parm(0)}}, over || {});
const PRT = {name: 'particles/test/spark', kind: 'particle', inherit: [], maxSystemDuration: 0, bounds: [[-8, -8, -8], [8, 8, 24]], tables: ['tables/test/ramp'],
  tableCurves: [[[0, 0], [0.5, 0.25], [1, 1]]],
  stages: [stage(), stage({index: 1, name: 'Smoke', material: 'textures/test/smoke_mat', blend: 'alpha', program: 'transsortblend', count: 100, cycles: 0,
    life: parm(1.5), bunching: 1, orientation: {type: 'POR_AIMED', segmentLength: 6, numTrails: 0}, size: parm(10, 0, 'curve', {table: 0})})],
  primaryMaterial: 'textures/test/spark_mat',
  materials: [{name: 'textures/test/spark_mat', found: true, program: 'basicadd', blend: 'add', image: 'textures/test/spark.tga', sprite: true},
    {name: 'textures/test/smoke_mat', found: true, program: 'transsortblend', blend: 'alpha', image: 'textures/test/smoke.tga', sprite: false}],
  assets: [{type: 'material', path: 'textures/test/spark_mat', key: 'material', count: 1}, {type: 'table', path: 'tables/test/ramp', key: 'tableDecls', count: 1}],
  sprite: {material: 'textures/test/spark_mat', image: 'textures/test/spark.tga', program: 'basicadd', blend: 'add', width: 8, height: 8, w: 2, h: 2, rgba: sprite}};

wb.show(sel('particle', 'particles/test/spark', 5));
for (const k of ['bg', 'blend', 'reset']) assert.match(hosts.toolbar.innerHTML, new RegExp('data-fx="' + k + '"'));
reqs = drain();
reply(reqs.find(m => m.op === 'inspect' && m.action === 'parse'), PRT);
assert.match(hosts.canvas.innerHTML, /class="ab-fx-stage ab-fx-sim ab-fx-dark"/);
assert.match(hosts.canvas.innerHTML, /role="img" aria-label="Particle system preview/);
assert.equal(header.title, 'Particle system');
const ptr = {time: q(hosts.transport, 'time')};
/* endless smoke: two cycles of 1.5 s after its births spread over one life */
assert.equal(ptr.time.textContent, '0.00s / 4.50s');
drawCalls = {};
for (let t = 10000; t <= 10400; t += 100) frame(t);
assert.equal(ptr.time.textContent, '0.40s / 4.50s');
assert(drawCalls.drawImage > 0, 'particles are drawn with the sprite');
const bg = q(hosts.toolbar, 'bg'), blend = q(hosts.toolbar, 'blend');
const simStage = hosts.canvas.querySelector('[data-fx="stage"]');
bg.value = 'light'; bg.fire('change');
assert(simStage.classes.has('ab-fx-light') && !simStage.classes.has('ab-fx-dark'));
for (const value of ['add', 'alpha', '']) {
  blend.value = value; blend.fire('change');
  assert.equal(blend.value, value);
}
/* Orbiting is independent of the playhead. */
const simCanvas = hosts.canvas.querySelector('[data-fx="canvas"]');
simCanvas.fire('mousedown', {clientX: 100, clientY: 100});
windowListeners.mousemove.forEach(f => f({clientX: 100 + 300, clientY: 100}));
windowListeners.mouseup.forEach(f => f({}));
assert.equal(ptr.time.textContent, '0.40s / 4.50s');
let p2 = hosts.inspector.innerHTML;
assert.match(p2, /<dt>Stages<\/dt><dd>2, 112 particles<\/dd>/);
assert.match(p2, /<dt>Duration<\/dt><dd>4.50s <span class="ab-description">\(estimated\)<\/span><\/dd>/);
assert.match(p2, /<dt>Blend<\/dt><dd>Additive, Alpha<\/dd>/);
assert.match(p2, /data-fx-item="0"[^]*Sparks[^]*12 x 0.5s to 0.75s/);
assert.match(p2, /data-fx-jump="material" data-fx-path="textures\/test\/smoke_mat"/);
ins.fire('click', {target: closestFor({'[data-fx-item]': {getAttribute: () => '1'}})});
p2 = hosts.inspector.innerHTML;
assert.match(p2, /<dt>Particles<\/dt><dd>100, endless<\/dd>/);
assert.match(p2, /<dt>Births<\/dt><dd>Spread over 100% of the life<\/dd>/);
assert.match(p2, /<dt>Size<\/dt><dd>10 units to 0 units along a curve<\/dd>/);
assert.match(p2, /<dt>Facing<\/dt><dd>aimed<\/dd>/);
same(wb.related().map(r => r.type), ['table'], 'material links already appear under Materials');
assert.equal(wb.related()[0].label, 'tables/test/ramp');

/* ---- ribbon, flare and bolt ---- */
const RIB = {name: 'ribbon/test/beam', kind: 'ribbon', inherit: ['ribbon/test/base'], material: 'textures/test/spark_mat', blend: 'add', startWidth: 10, endWidth: 2,
  duration: 0.5, maxLength: 0, color: [1, 1, 0.25, 1], fadeIn: 0, fadeOut: 0.3, gravity: [0, 0, 0], velocity: [0, 0, 0], drag: 0, nodeSubdivision: 0,
  minNodeDistance: 0, textureRepeat: false, textureRepeatDistance: 0, visibility: '', turbulence: {frequency: 0.02, magnitude: 1, velocity: 0, electric: true,
  electricMin: 0.05, electricMax: 0.1}, helix: {radius: 3, velocity: 0, rotationScale: 0, useLength: false},
  fields: [['endWidth', '2'], ['color.z', '0.25'], ['helix.radius', '3']], materials: PRT.materials.slice(0, 1), assets: PRT.assets.slice(0, 1), sprite: PRT.sprite};
wb.show(sel('ribbon', 'ribbon/test/beam', 22));
reqs = drain();
reply(reqs.find(m => m.op === 'inspect' && m.action === 'parse'), RIB);
assert.equal(q(hosts.transport, 'time').textContent, '0.00s / 4.00s');
drawCalls = {};
for (let t = 20000; t <= 20300; t += 100) frame(t);
assert(drawCalls.drawImage > 5, 'the ribbon is drawn as a textured strip');
const r1 = hosts.inspector.innerHTML;
assert.match(r1, /Inherits<\/dt><dd><button type="button" class="ab-related-link ab-fx-jump" data-fx-jump="ribbon" data-fx-path="ribbon\/test\/base"/);
assert.match(r1, /<dt>Width<\/dt><dd>10 to 2 units<\/dd>/);
assert.match(r1, /<dt>Turbulence<\/dt><dd>1 at 0.02, as electricity<\/dd>/);
assert.doesNotMatch(r1, /<h3>Written values<\/h3>[^]*<th scope="row">helix.radius<\/th><td>3<\/td>/);
assert.equal(header.badge, 'Additive');
assert.equal(wb.related().length, 0, 'the parent and material each have a direct link');

const FLARE = {name: 'flares/test/glow', kind: 'flare', inherit: [], brightness: 0.5, altView: false, viewAngleFade: 0,
  subflares: [{index: 0, material: 'textures/test/spark_mat', blend: 'add', width: 0.4, height: 0.2, position: 0.3, color: [1, 0.5, 1, 0.75]},
    {index: 1, material: 'textures/test/missing', blend: 'alpha', width: 0.1, height: 0.1, position: 0, color: [0.25, 1, 1, 1]}],
  primaryMaterial: 'textures/test/spark_mat', materials: [], assets: [], sprite: PRT.sprite};
wb.show(sel('flare', 'flares/test/glow', 23));
reqs = drain();
reply(reqs.find(m => m.op === 'inspect' && m.action === 'parse'), FLARE);
assert.equal(header.badge, '2 subflares');
const flareCanvas = hosts.canvas.querySelector('[data-fx="canvas"]');
assert.match(hosts.canvas.innerHTML, /aria-label="Lens flare preview. Drag or use the arrow keys/);
drawCalls = {};
flareCanvas.fire('mousedown', {clientX: 150, clientY: 75});
windowListeners.mouseup.forEach(f => f({}));
assert.equal(drawCalls.drawImage, 2, 'one draw per subflare');
flareCanvas.fire('keydown', {key: 'ArrowLeft', preventDefault() {}});
assert.match(hosts.inspector.innerHTML, /<dt>Subflares<\/dt><dd>2<\/dd>/);
ins.fire('click', {target: closestFor({'[data-fx-item]': {getAttribute: () => '0'}})});
assert.match(hosts.inspector.innerHTML, /<dt>Position<\/dt><dd>0.3 along the axis<\/dd>/);

const BOLT = {name: 'ebolt/test/arc', kind: 'ebolt', source: 'campaign', inherit: [], material: 'textures/test/spark_mat', blend: 'add', startWidth: 60, endWidth: 30,
  maxDeviation: 25, subdivisions: 4, brightness: 7, color: [1, 1, 1, 1], gradient: false, branchProbability: 0.5, maxBranchLevels: 1, branchStartWidth: 0,
  branchEndWidth: 0, branchLength: [25, 40], branchSubdivisions: 0, maxBranchDeviation: 0, maxBranchAngle: 0, jitterTable: 'electric/test',
  jitterFalloffTable: '', jitterSpeed: 0.6, jitterLeft: [0, 0], jitterUp: [0, 0], duration: 0, fields: [], materials: [], assets: [], sprite: PRT.sprite};
wb.show(sel('ebolt', 'ebolt/test/arc', 24));
reqs = drain();
reply(reqs.find(m => m.op === 'inspect' && m.action === 'parse'), BOLT);
assert.equal(q(hosts.transport, 'time').textContent, '0.00s / 2.00s');
drawCalls = {};
frame(30000); frame(30100);
assert(drawCalls.drawImage >= 16, 'the bolt is drawn segment by segment');
assert.match(hosts.inspector.innerHTML, /<dt>Lifetime<\/dt><dd>Until its owner stops it<\/dd>/);
assert.match(hosts.inspector.innerHTML, /<dt>Branches<\/dt><dd>50% chance, 25 to 40 units<\/dd>/);
wb.show(null);

/* ---- the pure helpers ---- */
assert.equal(lib.parmAt(parm(2, 4, 'eval'), 0.5, 0, 0), 3);
assert.equal(lib.parmAt(parm(2, 4), 0.5, 0.25, 0), 2.5, 'generic picks once between val0 and val1');
assert.equal(lib.parmAt(parm(2, 4, 'eval', {variance: 0.5}), 0, 0, 1), 3, 'variance scales by 1 + variance * v');
assert.equal(lib.parmAt(parm(10, 1, 'curve', {table: 0}), 0.5, 0, 0, [[[0, 0], [1, 1]]]), 6);
assert.equal(lib.parmAt(parm(9, 0, 'accel'), 0.5, 0, 0), 9);
assert.equal(lib.tableAt([[[0, 0], [0.5, 0.25], [1, 1]]], 0, 0.75), 0.625);
assert.equal(lib.tableAt([[[0.2, 3], [1, 1]]], 0, 0), 3, 'below the first point the curve holds its first value');
assert.equal(lib.tableAt([], 0, 0.4), 0.4, 'a missing table reads as a ramp');
assert.equal(lib.distanceAt(parm(10), 0.5, 2, 0, 0), 10, 'a constant speed of 10 for 1 s');
assert.equal(lib.distanceAt(parm(100, 20, 'integrate'), 1, 1, 0, 0), 60, 'a speed falling from 100 to 20 averages 60');
assert.equal(lib.distanceAt(parm(4, 0, 'accel'), 0.5, 2, 0, 0), 2, 'half a t squared');
let tm = lib.stageTiming(stage({life: parm(1, 2), deadTime: parm(0.5), bunching: 0.5, cycles: 2, timeOffset: 0.25}));
same([tm.life, tm.cycle, tm.spread, tm.start, tm.cycles, tm.end], [2, 2.5, 1, 0.25, 2, 0.25 + 2.5 + 1 + 2]);
assert.equal(lib.stageTiming(stage({cycles: 0})).end, Infinity);
assert.equal(lib.systemDuration({maxSystemDuration: 0.155, stages: [stage({life: parm(0.1), cycles: 1})]}), 0.155);
assert.equal(lib.systemDuration({maxSystemDuration: 0, stages: [stage({life: parm(0.3), cycles: 1, bunching: 0})]}), 0.3);
assert.equal(lib.systemDuration({stages: []}), 1);
const s0 = stage({bunching: 1, count: 10, cycles: 1, life: parm(1), direction: {type: 'PDIR_SPEED', angle: 0}, gravity: parm(0),
  speed: [parm(10), parm(0), parm(0)]});
assert.equal(lib.particleAt(s0, 0, 5, 10, 0.4, []), null, 'particle 5 of 10 is born at half the life');
const pa = lib.particleAt(s0, 0, 5, 10, 0.75, []);
assert(pa && Math.abs(pa.pos[0] - 2.5) < 1e-9 && Math.abs(pa.age - 0.25) < 1e-9, 'it then moves at its speed');
same(lib.particleAt(s0, 0, 5, 10, 0.75, []), pa, 'the same particle at the same time is the same');
assert.equal(lib.particleAt(s0, 0, 0, 10, 1.01, []), null, 'one cycle ends after its life');
const grav = lib.particleAt(stage({bunching: 0, count: 1, gravity: parm(50), speed: [parm(0), parm(0), parm(0)], life: parm(2), fadeIn: 0, fadeOut: 0}), 1, 0, 1, 1, []);
assert(Math.abs(grav.pos[2] + 50) < 1e-9, 'gravity pulls down by g times the age squared');
same(grav.rgba, [1, 0.5, 1, 1]);
const fading = lib.particleAt(stage({bunching: 0, count: 1, life: parm(1), fadeOut: 0.5, fadeColor: [0, 0, 0, 0]}), 2, 0, 1, 0.75, []);
same(fading.rgba, [0.5, 0.25, 0.5, 0.5], 'half way through the fade out the colour is half way to the fade colour');
const bolt = lib.boltPoints({subdivisions: 3, maxDeviation: 10, branchProbability: 0}, [0, 0], [100, 0], 7);
assert.equal(bolt.points.length, 9);
same(bolt.points[0], [0, 0]);
same(bolt.points[8], [100, 0]);
same(lib.boltPoints({subdivisions: 3, maxDeviation: 10}, [0, 0], [100, 0], 7), bolt);
assert(lib.boltPoints({subdivisions: 4, maxDeviation: 10, branchProbability: 1, maxBranchLevels: 1, branchLength: [20, 30]}, [0, 0], [100, 0], 3).branches.length > 0);
same(lib.flarePoints({subflares: [{position: 0}, {position: 0.5}, {position: 1}]}, [10, 10], [50, 30]).map(p => [p.x, p.y]), [[10, 10], [50, 30], [90, 50]]);
const nodes = lib.ribbonNodes({duration: 0.5}, 2, 256);
assert.equal(nodes[0].age, 0);
assert(Math.abs(nodes[nodes.length - 1].age - 0.5) < 1e-9);
assert.equal(lib.ribbonNodes({duration: 0.5}, 0.1, 256).every(n => n.age <= 0.1 + 1e-9), true, 'no node is older than the ribbon');
/* the texture map takes each texture corner to its stage corner */
{
  const P = [[10, 20], [110, 40], [30, 90]], T = [[0, 0], [64, 0], [0, 16]], m = lib.triMatrix(P[0], P[1], P[2], T[0], T[1], T[2]);
  T.forEach((t, k) => {
    const x = m[0] * t[0] + m[2] * t[1] + m[4], y = m[1] * t[0] + m[3] * t[1] + m[5];
    assert(Math.abs(x - P[k][0]) < 1e-9 && Math.abs(y - P[k][1]) < 1e-9, 'corner ' + k);
  });
  assert.equal(lib.triMatrix(P[0], P[1], P[2], [0, 0], [1, 1], [2, 2]), null, 'a flat texture triangle has no map');
}assert.equal(lib.rulerStep(100), 1);
assert.equal(lib.rulerStep(400), 0.2);
assert.equal(lib.fmtTime(0.4201), '0.42s');
const lay2 = lib.timelineLayout(FX);
same(lay2.lanes.map(l => [l.lane, l.rows.length]), [[0, 1], [1, 1], [2, 1], [5, 1]]);
assert.equal(lay2.lanes[1].y, 26 + 20 + 18 + 4);

/* ---- the Studio's rules ---- */
assert(/^[\x09\x0a\x0d\x20-\x7e]*$/.test(STAGE_SRC), 'asset_stage_fx.js is pure ASCII');
const start = CSS.indexOf('/* Asset Workbench stage: fx */');
assert(start > 0, 'the fx block exists');
assert(start > CSS.indexOf('.ab-decl-text:focus-visible') && start < CSS.indexOf('.modal.assets'), 'it ends the Asset Workbench section');
const nextStage = CSS.indexOf('/* Asset Workbench stage:', start + 1);
const modalStart = CSS.indexOf('.modal.assets', start);
const blockEnd = (nextStage > 0 && nextStage < modalStart) ? nextStage : modalStart;
const block = CSS.slice(start, blockEnd);
assert(/^[\x09\x0a\x0d\x20-\x7e]*$/.test(block), 'the fx CSS block is pure ASCII');
assert.equal((block.match(/Asset Workbench stage:/g) || []).length, 1, 'one contiguous block');
assert(!/#[0-9a-fA-F]{3,8}\b|rgba?\(/.test(block), 'the block hard-codes no colour');
const allowed = new Set(['--bg', '--chrome', '--panel', '--panel2', '--border', '--border2', '--text', '--muted', '--accent', '--accentText', '--sel',
  '--selText', '--link', '--field', '--danger', '--ok', '--warnBg', '--warnText', '--infoText', '--dangerText', '--lane', '--fx-swatch']);
for (const m of block.matchAll(/var\((--[A-Za-z0-9-]+)/g)) assert(allowed.has(m[1]), 'unknown token ' + m[1]);
for (const line of block.split('\n').filter(l => /^\s*[.:]/.test(l))) {
  const sels = line.slice(0, line.indexOf('{')).split(',').map(s => s.trim());
  sels.forEach(s => assert(/\.ab-fx-/.test(s), 'selector outside the stage prefix: ' + s));
}
for (const m of STAGE_SRC.matchAll(/iconSvg\('([a-z0-9-]+)'\)/g)) assert(HTML.includes('<symbol id="icon-' + m[1] + '"'), 'sprite icon ' + m[1]);
assert(!/localStorage|sessionStorage/.test(STAGE_SRC));

console.log('asset_stage_fx_test: OK');
