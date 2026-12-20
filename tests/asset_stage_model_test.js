/* The Asset Workbench model stage (asset_stage_model.js) in a small DOM with a scripted backend:
   mount, toolbar toggles, clip flip and scrub, T-Pose, bone and tag selection (list and canvas),
   skins, the Try Material / VT sub-tool with Shift+drag, the virtual-texture preview fallback,
   collision, related links, unmount, and the page's Apply / Place carrier for the stage's look. */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('node:assert/strict');
/* Objects built inside the sandbox have the sandbox's prototypes: compare their JSON. */
const jsonOf = x => JSON.parse(JSON.stringify(x));

const WEB = path.join(__dirname, '..', 'src', 'ui', 'webview');
const STAGE_SRC = fs.readFileSync(path.join(WEB, 'asset_stage_model.js'), 'utf8');
assert(/^[\x00-\x7f]*$/.test(STAGE_SRC), 'asset_stage_model.js is pure ASCII');

/* ---- a small DOM: enough for the stage's createElement-built views ---- */
let activeElement = null;
class Text { constructor(s) { this.nodeType = 3; this.textContent = String(s); this.parentNode = null; } }
class El {
  constructor(tag) {
    this.tagName = String(tag).toUpperCase(); this.nodeType = 1; this.children = []; this.parentNode = null;
    this.attributes = {}; this.listeners = {}; this.style = {setProperty(k, v) { this[k] = v; }};
    this._text = ''; this._html = ''; this.className = ''; this.hidden = false; this.disabled = false; this.value = '';
    this.width = 0; this.height = 0;
  }
  appendChild(c) { if (c.parentNode) c.parentNode.removeChild(c); c.parentNode = this; this.children.push(c); return c; }
  removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) this.children.splice(i, 1); c.parentNode = null; return c; }
  set innerHTML(v) { this.children.forEach(c => { c.parentNode = null; }); this.children = []; this._text = ''; this._html = String(v); }
  get innerHTML() { return this._html; }
  set textContent(v) { this.children.forEach(c => { c.parentNode = null; }); this.children = []; this._html = ''; this._text = String(v); }
  get textContent() { return this._text + this.children.map(c => c.textContent).join(''); }
  setAttribute(k, v) { this.attributes[k] = String(v); }
  getAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attributes, k) ? this.attributes[k] : null; }
  removeAttribute(k) { delete this.attributes[k]; }
  addEventListener(t, f) { (this.listeners[t] = this.listeners[t] || []).push(f); }
  removeEventListener(t, f) { this.listeners[t] = (this.listeners[t] || []).filter(g => g !== f); }
  fire(t, ev) {
    const e = Object.assign({type: t, target: this, pointerId: 1, button: 0, clientX: 0, clientY: 0, shiftKey: false,
      deltaY: 0, preventDefault() {}}, ev || {});
    (this.listeners[t] || []).slice().forEach(f => f.call(this, e));
  }
  click() { this.fire('click'); }
  focus() { activeElement = this; this.fire('focus'); }
  get isConnected() { let n = this; while (n.parentNode) n = n.parentNode; return !!n.isRoot; }
  getBoundingClientRect() { return {left: 0, top: 0, width: 800, height: 600}; }
  getContext() { return this.glFactory ? this.glFactory() : null; }
  setPointerCapture() {} releasePointerCapture() {}
  all(pred, out) { out = out || []; for (const c of this.children) if (c.nodeType === 1) { if (pred(c)) out.push(c); c.all(pred, out); } return out; }
  q(attr, value) { return this.all(c => c.getAttribute(attr) === value)[0] || null; }
}
function rootEl(tag) { const e = new El(tag); e.isRoot = true; return e; }

/* A WebGL2 stand-in: every call is recorded; constants are numbers; compiles always succeed. */
const glCalls = [];
function fakeGl() {
  const consts = {};
  let next = 1;
  return new Proxy({}, {get(t, p) {
    if (typeof p !== 'string') return undefined;
    if (/^[A-Z0-9_]+$/.test(p)) return consts[p] || (consts[p] = next++);
    if (p === 'getShaderParameter' || p === 'getProgramParameter') return () => true;
    if (p === 'getExtension') return () => ({loseContext() { glCalls.push(['loseContext']); }});
    if (p === 'then') return undefined;
    return (...a) => { glCalls.push([p, a]); return {}; };
  }});
}

const timers = new Map(), rafs = new Map();
let clock = 0;
const docEl = rootEl('html');
const documentStub = {
  createElement: tag => new El(tag), createTextNode: s => new Text(s), documentElement: docEl,
  get activeElement() { return activeElement; }
};
const sandbox = vm.createContext({
  document: documentStub, window: {devicePixelRatio: 1}, atob: s => Buffer.from(s, 'base64').toString('binary'),
  getComputedStyle: () => ({getPropertyValue: name => ({'--field': '#202124', '--text': '#e8eaed', '--accent': '#ff7043'})[name] || ''}),
  requestAnimationFrame: fn => { rafs.set(++clock, fn); return clock; }, cancelAnimationFrame: id => rafs.delete(id),
  setTimeout: fn => { timers.set(++clock, fn); return clock; }, clearTimeout: id => timers.delete(id),
  console: {log: console.log, error: m => { throw new Error('stage error: ' + m); }}, Map: Map
});
function runTimers() { for (let i = 0; i < 8 && timers.size; i++) { const t = [...timers.values()]; timers.clear(); t.forEach(f => f()); } }
let now = 1000;
function runFrames(n, step) { for (let i = 0; i < (n || 1); i++) { now += step || 16; const f = [...rafs.values()]; rafs.clear(); f.forEach(fn => fn(now)); } }

vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_workbench.js'), 'utf8'), sandbox);
vm.runInContext(STAGE_SRC, sandbox);
const wbApi = sandbox.assetsWorkbench;
const spec = wbApi.getStage('model');
assert(spec, 'the model stage registers');
// A two-bone chain reaches a control without stretching. Its toe follows the
// foot, unreachable goals are clamped, and the source transforms stay intact.
{
  const tr = (x, y, z) => [1,0,0,x,0,1,0,y,0,0,1,z];
  const original = [tr(0,0,0),tr(0,0,2),tr(0,0,1),tr(0,0,0),tr(1,0,0),tr(1,0,1),tr(0,0,0)].flat();
  const rig = {nj:7, parents:[-1,0,1,2,3,0,0], bind:original.slice(),
    index:{leftupleg:1, leftleg:2, leftfoot:3, rig_leg_left_target:5, rig_leg_left_pole:6}};
  const pose = original.slice();
  spec.internals.solveLegs(rig, pose);
  const pos = j => [3,7,11].map(k => pose[j * 12 + k]);
  const distance = (a,b) => Math.hypot(...pos(a).map((v,i) => v - pos(b)[i]));
  assert(distance(3,5) < 1e-5 && Math.abs(distance(1,2)-1) < 1e-5 && Math.abs(distance(2,3)-1) < 1e-5);
  assert(Math.abs(distance(3,4)-1) < 1e-5);
  pose[5*12+3] = 10;
  spec.internals.solveLegs(rig, pose);
  assert(Math.abs(distance(1,3)-2) < 1e-5);
  assert.deepEqual(original,rig.bind);
  const mesh = {skinned:true, vertexCount:1, basePos:[0,0,8], jnt:[1,0,0,0], wgt:[255,0,0,0]};
  const body = {mesh, driver:1, anim:{frames:2}, inPlace:true,
    rig:{nj:2, bind:tr(0,0,0).concat(tr(0,0,10)), inv:tr(0,0,0).concat(tr(0,0,-10))}};
  const chunk = {count:2, world:[tr(0,0,0),tr(0,0,10),tr(0,0,0),tr(0,0,-10)].flat()};
  assert.equal(spec.internals.rigidDriver(mesh,body.rig),1);
  assert.equal(spec.internals.rigidFloor(body,chunk),8);
  body.inPlace=false;
  assert.equal(spec.internals.rigidFloor(body,chunk),-12);
}

assert.equal(spec.priority, 10);
assert.deepEqual(jsonOf([...spec.types].sort()), ['animation', 'bmodel', 'clipmodel', 'model', 'module', 'skeleton', 'skin']);
for (const t of spec.types) assert.equal(wbApi.pickStage(t, 'x', {}), 'model', t + ' opens the model stage');
assert.notEqual(wbApi.pickStage('material', 'x', {}), 'model', 'materials are not the model stage');

/* The page's cross-platform texture table and rect cache, as the stage reads them. */
sandbox.AB_XPLAT_NAMES = ['textures/snapmaps/hotspots/wc_panel_1b'];
sandbox.abXplatOf = n => n === 'textures/snapmaps/hotspots/wc_panel_1b' ? {w: 3840, h: 1920, x: 34560, y: 222720, d: false} : null;
sandbox.abRectOf = n => sandbox.abXplatOf(n);
sandbox.abHasDecl = () => true;

/* ---- fixtures: what asset_stage_model.c answers ---- */
const b64 = ta => Buffer.from(ta.buffer, ta.byteOffset, ta.byteLength).toString('base64');
const ident = (x, y, z) => [1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z];
const BIND = new Float32Array([...ident(0, 0, 0), ...ident(0, 0, 10)]);
const INV = new Float32Array([...ident(0, 0, 0), ...ident(0, 0, -10)]);
function meshReply() {
  return {
    name: 'zion/test/rig.md6', type: 'md6Def', format: 'md6', assetType: 'md6Def', md6: 'zion/test/rig.md6',
    mesh: 'md6/test/rig.md6mesh', skeleton: 'md6/test/rig.md6skl', bounds: [-4, -4, 0, 4, 4, 12],
    vertexCount: 3, triangleCount: 1, sourceTriangles: 1, clustered: false, points: false, skinned: true,
    surfaces: [{name: 'body', material: 'models/test/skinmat', first: 0, count: 3, hidden: false}],
    positions: b64(new Float32Array([0, 0, 0, 4, 0, 0, 0, 0, 10])),
    normals: b64(new Uint8Array([128, 128, 255, 0, 128, 128, 255, 0, 128, 128, 255, 0])),
    uvs: b64(new Float32Array([0, 0, 1, 0, 0, 1])), indices: b64(new Uint32Array([0, 1, 2])),
    joints: b64(new Uint16Array([0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0])),
    weights: b64(new Uint8Array([255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0])),
    rig: {name: 'md6/test/rig.md6skl', jointCount: 2, joints: ['origin', 'head'], parents: [-1, 0],
      bind: b64(BIND), invBind: b64(INV), local: b64(new Float32Array([0, 0, 0, 0, 0, 10]))},
    tags: [{name: 'muzzle', parent: 'head', prop: 'weapon', trans: [2, 0, 0], rot: [0, 0, 0, 1]}],
    clipCount: 2,
    variants: [{name: 'red', index: 0, pairs: [['models/test/skinmat', 'models/test/red']]}],
    related: [{type: 'skeleton', path: 'md6/test/rig.md6skl', label: 'Skeleton'},
              {type: 'clipmodel', path: 'models/test/rig.bcm', label: 'Collision'},
              {type: 'material', path: 'models/test/skinmat', label: 'Material'}]
  };
}
/* head rises from z 10 to 30 over three frames; origin walks 100 units along x per frame */
function poseReply(anim, start, count) {
  const w = [];
  for (let f = start; f < start + count; f++) w.push(...ident(f * 100, 0, 0), ...ident(f * 100, 0, 10 + f * 10));
  return {skeleton: 'md6/test/rig.md6skl', anim, tpose: false, frames: 3, fps: 30, joints: 2, start, count, world: b64(new Float32Array(w))};
}

/* ---- the controller, as the page builds it ---- */
const sent = [], copied = [], toasts = [];
let applyPushed = null;
const toolbar = rootEl('div'), canvasHost = rootEl('div'), transport = rootEl('div'), insp = rootEl('div');
transport.hidden = true;
const wb = wbApi.createWorkbench({
  hosts: {toolbar, canvas: canvasHost, transport},
  helpers: {post: m => sent.push(m), copy: t => copied.push(t), toast: (m, k) => toasts.push([m, k]),
    iconSvg: n => '<svg data-icon="' + n + '"></svg>', setApplyState: s => { applyPushed = s; },
    renderPlaceCard: () => '<section class="ab-card ab-place"><h3>Place in map</h3></section>'},
  refreshInspector: () => wb.renderInspector(insp, null)
});
let ctx = null;
const mount = spec.mountStage;
spec.mountStage = function (c, t, x) { ctx = x; return mount.call(this, c, t, x); };
const drain = () => sent.splice(0);
function requests(action) { return drain().filter(m => m.cmd === 'assetRequest' && m.action === action); }
function answer(req, data, error) {
  wb.dispatch(error === undefined ? {kind: 'assetResult', id: req.id, op: req.op, ok: true, data}
                                  : {kind: 'assetResult', id: req.id, op: req.op, ok: false, error});
}
const tb = key => toolbar.q('data-ab-model', key);
const tr = key => transport.q('data-ab-model', key);
const ins = key => insp.q('data-ab-model', key);

/* ---- mount an md6 model ---- */
glCalls.length = 0;
let glFactoryOn = true;
El.prototype.glFactory = function () { return glFactoryOn && this.tagName === 'CANVAS' ? fakeGl() : null; };
wb.show({type: 'model', path: 'zion/test/rig.md6', kind: 2, assetKind: 0x102, source: 'snapmap', label: 'rig.md6'});
assert(ctx && ctx.stageId === 'model');
wb.renderInspector(insp, null);
assert(!/Reading the model/.test(insp.textContent));
for (const k of ['tex', 'wire', 'coll', 'bones', 'tags', 'tpose', 'reset']) assert(tb(k), 'toolbar has ' + k);
for (const k of ['tex', 'wire', 'coll', 'bones', 'tags', 'tpose']) {
  assert.equal(tb(k).getAttribute('aria-pressed') !== null, true, k + ' is a toggle');
  assert.equal(tb(k).hidden, true, k + ' waits for the model');
}
const canvas = canvasHost.all(e => e.tagName === 'CANVAS')[0];
assert(canvas && canvas.getAttribute('tabindex') === '0' && canvas.getAttribute('role') && canvas.getAttribute('aria-label'));
let meshReq = requests('mesh');
assert.equal(meshReq.length, 1);
assert.equal(meshReq[0].stage, 'model');
assert.equal(meshReq[0].name, 'zion/test/rig.md6');

answer(meshReq[0], meshReply());
assert.equal(tb('tex').hidden, false); assert.equal(tb('wire').hidden, false);
assert.equal(tb('coll').hidden, false, 'collision shows for a paired cm');
assert.equal(tb('bones').hidden, false); assert.equal(tb('tags').hidden, false);
assert.equal(tb('tpose').hidden, true, 'T-Pose waits for clips');
assert.equal(tb('tex').getAttribute('aria-pressed'), 'true');
assert(!/triangles/.test(toolbar.textContent), 'triangle count lives in details, not the toolbar');
assert(/Model details/.test(insp.textContent) && /Triangles/.test(insp.textContent) && /Bones/.test(insp.textContent));
assert.equal(insp.all(e => e.tagName === 'SELECT').length, 0, 'inspector uses tokenized combos, not raw selects');
assert.equal(wb.placesOwnCard(), true);
assert(insp.children[0].className.includes('ab-model-sandbox')
  && insp.children[1].className.includes('ab-model-place-slot')
  && insp.children[2].className.includes('ab-model-meta'),
  'prop inspector puts Surface & Material -> Place in map -> Model details');
assert(glCalls.some(c => c[0] === 'bufferData'), 'the mesh is uploaded');
let out = drain();
const anims = out.filter(m => m.action === 'anims');
const tex = out.filter(m => m.action === 'material_tex');
assert.equal(anims.length, 1);
assert.equal(tex.length, 1);
assert.deepEqual(jsonOf(JSON.parse(tex[0].args)), {material: 'models/test/skinmat', size: 512});

/* A virtual-textured material falls back to the page's material preview. */
answer(tex[0], null, 'This material\'s pixels live in the virtual texture, which this view reads through the material preview.');
out = drain();
const pv = out.find(m => m.cmd === 'requestPreview');
assert(pv && pv.name === 'models/test/skinmat' && pv.assetKind === 0);
wb.dispatch({kind: 'previewRequested', ok: true, name: 'zion/other'});
runTimers();
assert.equal(drain().filter(m => m.cmd === 'getPreview').length, 0, 'other names are ignored');
wb.dispatch({kind: 'previewRequested', ok: true, name: 'models/test/skinmat'});
runTimers();
assert(!drain().some(m => m.cmd === 'getPreview' && m.name === 'models/test/skinmat'));
wb.dispatch({kind: 'previewImage', ok: true, name: 'models/test/skinmat', uri: 'data:image/png;base64,AAAA'});
assert.equal(ctx.mdl.textures['models/test/skinmat'].state, 'ok');

/* Clips arrive: the transport shows, idle plays first, and frames are fetched in a chunk. */
answer(anims[0], {name: 'zion/test/rig.md6', clips: [{name: 'walk', anim: 'md6/test/motion/walk.md6anim'},
  {name: 'idle', anim: 'md6/test/motion/idle.md6anim', paths: ['/base/rest', '/upper/head/rest']},
  {anim: 'md6/test/motion/orphan.md6anim'}], clipCount: 3});
assert.equal(transport.hidden, false);
assert.equal(tb('tpose').hidden, false);
const clipSel = tr('clip');
assert.equal(clipSel.options.length, 4);
assert.deepEqual(Array.from(clipSel.options, o => o.textContent), ['walk', '/base/rest', '/upper/head/rest', 'orphan']);
tr('copyClip').click();
assert.equal(copied.pop(), '/base/rest');
assert(clipSel.className.includes('combo') && clipSel.className.includes('combo-up'), 'clip picker is an upward tokenized combo');
assert.equal(transport.all(e => e.tagName === 'SELECT').length, 0, 'transport uses tokenized combos, not raw selects');
assert.equal(clipSel.value, '1', 'idle is chosen first');
let pose = requests('pose');
assert.equal(pose.length, 1);
assert.deepEqual(jsonOf(JSON.parse(pose[0].args)), {skeleton: 'md6/test/rig.md6skl', anim: 'md6/test/motion/idle.md6anim', start: 0, count: 120});
assert(!/Reading the clip/.test(tr('readout').textContent));
answer(pose[0], poseReply('md6/test/motion/idle.md6anim', 0, 3));
const S = ctx.mdl;
assert.equal(S.playing, true);
assert.equal(tr('play').getAttribute('aria-label'), 'Pause the clip');
assert(tr('play').innerHTML.includes('data-icon="pause"'), 'playing shows pause icon');
assert(tr('loop').innerHTML.includes('data-icon="repeat"'), 'loop is an icon button');
assert(/1 \/ 3/.test(tr('readout').textContent));
assert.equal(tr('scrub').max, '2');

/* Scrub to the last frame: playback pauses, the head moves up and root motion is held in place. */
tr('scrub').value = '2';
tr('scrub').fire('input');
assert.equal(S.playing, false);
assert.equal(tr('play').getAttribute('aria-label'), 'Play the clip');
assert(tr('play').innerHTML.includes('data-icon="play"'), 'paused shows solid play icon');
assert(/3 \/ 3/.test(tr('readout').textContent));
assert.equal(S.pose[12 + 11], 30, 'head at z 30');
assert.equal(S.pose[3], 0, 'origin held in place');
assert.equal(S.mesh.pos[8], 30, 'the vertex bound to the head follows it');
assert(glCalls.some(c => c[0] === 'bufferSubData'), 'the skinned vertices are re-uploaded');
tr('inplace').click();
assert.equal(tr('inplace').getAttribute('aria-pressed'), 'false');
assert.equal(S.pose[3], 200, 'root motion shows when not held');
tr('inplace').click();

/* Playback advances frames with the clock and loops. */
tr('play').click();
assert.equal(S.playing, true);
runFrames(1, 16); runFrames(1, 40);
assert(S.frame >= 0 && S.frame < 3);
tr('speed').value = '2'; tr('speed').fire('change');
assert.equal(S.speed, 2);
tr('loop').click();
assert.equal(tr('loop').getAttribute('aria-pressed'), 'false');
tr('loop').click();

/* Two state paths share one playable file. */
clipSel.value = '2'; clipSel.fire('change');
tr('copyClip').click();
assert.equal(copied.pop(), '/upper/head/rest');
let sharedPose = requests('pose').pop();
assert.equal(JSON.parse(sharedPose.args).anim, 'md6/test/motion/idle.md6anim');
answer(sharedPose, poseReply('md6/test/motion/idle.md6anim', 0, 3));

/* Flip to the other clip. */
clipSel.value = '0'; clipSel.fire('change');
pose = requests('pose');
assert.equal(pose.length, 1);
assert.equal(JSON.parse(pose[0].args).anim, 'md6/test/motion/walk.md6anim');
answer(pose[0], poseReply('md6/test/motion/walk.md6anim', 0, 3));
assert.equal(S.clipIndex, 0);
tr('copyClip').click();
assert.equal(copied.pop(), 'walk');

/* T-Pose: the bind pose, playback stops. */
tb('tpose').click();
assert.equal(tb('tpose').getAttribute('aria-pressed'), 'true');
assert.equal(S.playing, false);
assert.deepEqual([...S.pose], [...BIND]);
assert.equal(S.mesh.pos[8], 10);
tb('tpose').click();
assert.equal(tb('tpose').getAttribute('aria-pressed'), 'false');

/* Toggles and drawing. */
tb('wire').click(); assert.equal(tb('wire').getAttribute('aria-pressed'), 'true');
tb('bones').click(); assert.equal(tb('bones').getAttribute('aria-pressed'), 'true');
tb('tags').click(); assert.equal(tb('tags').getAttribute('aria-pressed'), 'true');
glCalls.length = 0;
runFrames(1);
assert(glCalls.some(c => c[0] === 'drawElements'), 'the mesh draws');
assert(glCalls.filter(c => c[0] === 'drawArrays').length >= 3, 'grid, bones and tags draw');

/* Collision: the paired cm is fetched once, from the same source. */
tb('coll').click();
const coll = requests('mesh');
assert.equal(coll.length, 1);
assert.equal(coll[0].name, 'models/test/rig.bcm');
assert.equal(coll[0].assetKind, 11 | 0x100);
answer(coll[0], {format: 'cm', wire: {vertexCount: 2, edgeCount: 1, areas: 1,
  positions: b64(new Float32Array([0, 0, 0, 1, 1, 1])), edges: b64(new Uint32Array([0, 1]))}});
assert(S.collision && S.collision.edgeCount === 1);
tb('coll').click(); tb('coll').click();
assert.equal(requests('mesh').length, 0, 'collision is fetched once');

/* Project points along the viewing axis. Orbit adapts to the level,
 * but a close isolated object still fits in front of the near plane. */
for (const [fly, isolated, distance, near, far] of [
  [true, false, 100, 2, 320000], [false, false, 225000, 150, 465000],
  [false, true, 8, 0.1, 240008]
]) {
  const view = {radius:80000, exView:{eye:[0,0,0], dir:[0,1,0], fov:1, distance, fly, isolated}};
  const m = spec.internals.camera(view, 800, 600).vp;
  const depth = d => (m[6]*d+m[14]) / (m[7]*d+m[15]);
  assert(Math.abs(depth(near)+1) < 1e-5 && Math.abs(depth(far)-1) < 1e-5);
  assert(depth(near*.9) < -1);
}

/* Bone selection from the canvas: click where the head projects. */
tb('tpose').click();
const vp = spec.internals.camera(S, 800, 600).vp;
const at = spec.internals.project(vp, [0, 0, 10], 800, 600);
canvas.fire('pointerdown', {clientX: at[0], clientY: at[1]});
canvas.fire('pointerup', {clientX: at[0], clientY: at[1]});
assert.deepEqual(jsonOf(S.sel), {kind: 'bone', index: 1});
assert(/head \(#1\)/.test(insp.textContent));
assert(/Parent/.test(insp.textContent) && /origin/.test(insp.textContent));
assert(/0, 0, 10/.test(insp.textContent), 'local and world positions are shown');
ins('copyName').click();
assert.equal(copied.pop(), 'head');
ins('copyLua').click();
let lua = copied.pop();
assert(/bind_to_joint\(owner, "head", true\)/.test(lua) && /joint_snapshot\(\{"head"\}\)/.test(lua));
assert(/^[\x00-\x7f]*$/.test(lua));

/* Dragging orbits instead of selecting. */
const yaw = S.cam.yaw;
canvas.fire('pointerdown', {clientX: 10, clientY: 10});
canvas.fire('pointermove', {clientX: 60, clientY: 10});
canvas.fire('pointerup', {clientX: 60, clientY: 10});
assert.notEqual(S.cam.yaw, yaw);
const target = S.cam.target.slice();
canvas.fire('pointerdown', {clientX: 10, clientY: 10, button: 2});
canvas.fire('pointermove', {clientX: 40, clientY: 30, button: 2});
canvas.fire('pointerup', {clientX: 40, clientY: 30, button: 2});
assert.notDeepEqual(S.cam.target, target, 'right-drag pans');
const dist = S.cam.distance;
canvas.fire('wheel', {deltaY: 100});
assert(S.cam.distance > dist, 'wheel zooms');
tb('reset').click();
assert.equal(S.cam.yaw, 0.75);

/* Tag selection from the inspector list, with the filter. */
const filter = ins('filter');
filter.value = 'muz'; filter.fire('input');
const list = ins('list');
assert.equal(list.all(e => e.getAttribute('data-ab-model-item')).length, 1);
list.q('data-ab-model-item', 'tag:0').click();
assert.deepEqual(jsonOf(S.sel), {kind: 'tag', index: 0});
assert(/Tag/.test(insp.textContent) && /muzzle/.test(insp.textContent) && /2, 0, 10/.test(insp.textContent));
ins('copyLua').click();
lua = copied.pop();
assert(/bind_to_tag\(owner, "muzzle", true\)/.test(lua) && /owner:tag\("muzzle"\)/.test(lua));

/* Skins: swapping one remaps the surface material and goes into the Apply state. */
const skinSel = ins('skin');
assert(skinSel && skinSel.options.length === 2 && skinSel.className.includes('combo'));
skinSel.value = '0'; skinSel.fire('change', {target: skinSel});
assert.equal(S.skin, 0);
assert.equal(applyPushed.skinIndex, 0);
assert.equal(applyPushed.skinName, 'red');
const redTex = requests('material_tex');
assert.equal(redTex.length, 1);
assert.equal(JSON.parse(redTex[0].args).material, 'models/test/red');
answer(redTex[0], {material: 'models/test/red', width: 8, height: 8, uri: 'data:image/png;base64,AAAA'});
assert(/models\/test\/red/.test(insp.textContent));
assert(/Apply and Place also write: skin 0 \(red\)/.test(insp.textContent));

/* Try Material / VT: a cross-platform texture tiles across the model; Shift+drag slides it. */
ins('try').click();
assert.equal(ins('try').getAttribute('aria-expanded'), 'true');
const search = ins('search');
assert(search);
assert(drain().some(m => m.cmd === 'listAssets' && m.assetKind === 0), 'the material list is asked for');
wb.dispatch({kind: 'assetList', assetKind: 0, names: 'models/test/blue\nmodels/test/red', campaignNames: 'textures/campaign/wall'});
search.value = 'wc_panel'; search.fire('input');
let hits = insp.all(e => e.getAttribute('data-ab-model-hit'));
assert.equal(hits.length, 1);
assert(/Cross-platform/.test(hits[0].textContent));
hits[0].click();
assert.equal(S.override.name, 'textures/snapmaps/hotspots/wc_panel_1b');
assert.equal(S.override.mode, 'vt');
assert.deepEqual(jsonOf(applyPushed.override), {name: 'textures/snapmaps/hotspots/wc_panel_1b', mode: 'vt',
  rect: {w: 3840, h: 1920, x: 34560, y: 222720}, period: 80, bloom: 100});
assert(ins('ramp') && ins('bloom') && ins('offset') && ins('clear'));
assert.equal(ins('mode').getAttribute('data-ab-combo-owned'), '1', 'Try Material combos declare self-ownership so #abInsp does not double-toggle them');
{
  const rampCombo = ins('ramp');
  const rampInput = rampCombo.all(e => e.className.includes('ab-combo-input'))[0];
  const rampList = rampCombo.all(e => e.className.includes('combo-list'))[0];
  let stopped = false;
  rampInput.fire('mousedown', {stopPropagation() { stopped = true; }});
  assert.equal(stopped, true, 'single mousedown on combo stops propagation');
  assert.equal(rampCombo.getAttribute('aria-expanded'), 'true', 'single mousedown opens Try Material combo');
  assert.equal(rampList.style.display, 'block');
  const opt128 = rampList.all(e => e.getAttribute('data-value') === '128')[0];
  let optStopped = false;
  opt128.fire('mousedown', {stopPropagation() { optStopped = true; }});
  assert.equal(optStopped, true);
  assert.equal(rampCombo.getAttribute('aria-expanded'), 'false', 'option mousedown closes combo');
  assert.equal(applyPushed.override.period, 128, 'single option click commits Tile every');
}
assert(/Virtual Mapping textures\/snapmaps\/hotspots\/wc_panel_1b/.test(insp.textContent));
const vtTex = requests('material_tex');
assert.equal(JSON.parse(vtTex[0].args).material, 'textures/snapmaps/hotspots/wc_panel_1b');
ins('bloom').value = '20'; ins('bloom').fire('change', {target: ins('bloom')});
assert.equal(applyPushed.override.bloom, 20);
canvas.fire('pointerdown', {clientX: 100, clientY: 100, shiftKey: true});
canvas.fire('pointermove', {clientX: 40, clientY: 70, shiftKey: true});
canvas.fire('pointerup', {clientX: 40, clientY: 70, shiftKey: true});
assert.equal(S.cam.yaw, 0.75, 'Shift+drag does not orbit while trying a material');
assert.equal(S.override.offset[0].toFixed(2), '0.25');
assert.equal(S.override.offset[1].toFixed(3), '0.125');
assert(/UV offset 0\.25, 0\.13/.test(ins('offset').textContent));
/* A catalog material with no baked rect asks for one. */
search.value = 'blue'; search.fire('input');
hits = insp.all(e => e.getAttribute('data-ab-model-hit'));
assert.equal(hits.length, 1);
hits[0].click();
assert.equal(S.override.mode, 'material');
assert(drain().some(m => m.cmd === 'materialRect' && m.name === 'models/test/blue'));
wb.dispatch({kind: 'materialRect', name: 'models/test/blue', ok: true, w: 1920, h: 1920, x: 0, y: 3840});
assert.equal(S.override.rectState, 'ok');
ins('mode').value = 'vt'; ins('mode').fire('change', {target: ins('mode')});
assert.equal(applyPushed.override.mode, 'vt');
assert.deepEqual(jsonOf(applyPushed.override.rect), {w: 1920, h: 1920, x: 0, y: 3840});
ins('clear').click();
assert.equal(S.override, null);
assert.equal(applyPushed.override, null);

/* Related assets: the backend's links; a module leaves Collision to the page. */
const rel = wb.related();
assert.deepEqual(jsonOf(rel.map(r => r.type)), ['skeleton', 'clipmodel', 'material']);

/* Unmount: GL released, late replies and frames do nothing. */
const pendingPose = S.chunkPending;
wb.show(null);
assert.equal(S.dead, true);
assert.equal(ctx.mdl, null);
assert(glCalls.some(c => c[0] === 'loseContext'));
runFrames(2);
wb.dispatch({kind: 'previewImage', ok: true, name: 'models/test/skinmat', uri: 'x'});
assert(pendingPose !== undefined);
assert.equal(wb.getApplyState().override, undefined, 'the Apply state clears with the selection');

/* ---- a module: space profile excludes rig/animation controls; persisted Collision toggle auto-requests it ---- */
wb.show({type: 'module', path: 'maps/modules/palettes/mega_blessed/classic/room.bmodel', kind: 9, assetKind: 0x109, source: 'snapmap'});
meshReq = requests('mesh');
answer(meshReq[0], Object.assign(meshReply(), {format: 'bmodel', skinned: false, rig: undefined, tags: [], variants: [],
  joints: undefined, weights: undefined, related: [{type: 'clipmodel', path: 'maps/modules/classic/room/_combo/world.bcm', label: 'Collision'}]}));
assert.deepEqual(jsonOf(wb.related()), []);
assert.equal(tb('bones'), null, 'module toolbar does not mount Bones');
assert.equal(tb('tags'), null, 'module toolbar does not mount Attach Tags');
assert.equal(tb('tpose'), null, 'module toolbar does not mount T-Pose');
assert.equal(tb('coll').hidden, false, 'module toolbar exposes Collision (cm)');
assert.equal(transport.hidden, true);
assert.equal(transport.children.length, 0, 'module never mounts animation transport');
assert(/Module details/.test(insp.textContent) && !/Skeleton/.test(insp.textContent));
assert(insp.children[0].className.includes('ab-model-sandbox')
  && insp.children[1].className.includes('ab-model-place-slot')
  && insp.children[2].className.includes('ab-model-meta'),
  'module inspector follows Surface & Material -> Place in map -> Module details');
assert.equal(requests('mesh').length, 1, 'persisted Collision toggle loads the module clipmodel automatically');

// Simulate turns with a pending detail request. The overview must never
// contribute a triangle to a flight frame, even with zero coverage.
{
  const state = ctx.mdl;
  const overview = state.gl.mesh.vao, detail = {};
  let level = 0;
  state.stream = {frame(pose, vp, hidden, height) { assert(height > 0); return 0; }, draw(paint) {
    paint({vao:detail}, [{material:'panel', first:0, count:3}], level);
  }};
  state.exView = {fly:true, eye:[0, 0, 40], dir:[0, 1, 0], fov:1.25};
  for (let i = 0; i < 12; ++i) {
    level = i % 3;
    glCalls.length = 0;
    state.exView.dir = [Math.sin(i), Math.cos(i), 0];
    spec.onResize(ctx);
    runFrames();
    const bindings = glCalls.filter(c => c[0] === 'bindVertexArray').map(c => c[1][0]);
    assert(!bindings.includes(overview), 'no clustered triangles in flight');
    assert(bindings.includes(detail), 'original geometry stays visible');
    const mip = glCalls.filter(c => c[0] === 'uniform1f' && c[1][0] === state.gl.loc.uMipBias);
    assert.equal(mip.at(-1)[1][1], level * 0.5, 'mip bias follows the displayed geometry');
  }
  state.stream.draw = paint => paint({vao:detail}, [{material:'panel', first:0, count:3, selected:true}], 0);
  const tint = hover => {
    state.exHover = hover;
    glCalls.length = 0;
    spec.onResize(ctx);
    runFrames();
    assert.equal(glCalls.filter(c => c[0] === 'drawElements').length, 1);
    assert(!glCalls.some(c => c[0] === 'bufferData'), 'recolor uses the resident selection');
    return glCalls.find(c => c[0] === 'uniform4f' && c[1][0] === state.gl.loc.uSelection && c[1][4] > 0)[1].slice(1);
  };
  const baseTint = tint(null);
  const hoverTint = tint({token:77, recolor:true, vertices:0});
  assert.equal(state.exPainted, 77);
  assert.notDeepEqual(hoverTint.slice(0, 3), baseTint.slice(0, 3));
  assert.deepEqual(tint(null), baseTint, 'pointer exit restores the selection tint');
  state.exView = state.stream = null;
  glCalls.length = 0;
  spec.onResize(ctx);
  runFrames();
  assert(glCalls.some(c => c[0] === 'bindVertexArray' && c[1][0] === overview), 'inline preview returns');
  assert(glCalls.some(c => c[0] === 'uniform1f' && c[1][0] === state.gl.loc.uMipBias && c[1][1] === 0));
}

// Small distance changes should not cycle decoded textures at the cache limit.
{
  const visible = [], resident = new Map(), textures = {};
  const state = {exView:{}, textures};
  for (let i = 0; i < 25; ++i) {
    visible.push({id:i, distance:200 + i});
    resident.set(i, {surfaces:[{material:'mat' + i}]});
    if (i < 24) textures['mat' + i] = {transient:true, state:'ok', name:'mat' + i};
  }
  const kept = () => spec.internals.detailTextures(state, visible, resident);
  visible[24].distance = 199;
  assert.equal(kept().size, 24);
  assert(!kept().has('mat24'));
  visible[24].distance = 20;
  assert(kept().has('mat24'));
  assert(!kept().has('mat23'));
  state.exHit = {material:'mat23'};
  assert(kept().has('mat23'));
  assert.equal(kept().size, 24);
  visible.length = 0;
  assert(kept().has('mat0'), 'spare slots retain recent images');
}

/* ---- a clip model is its own wireframe; a failed read says why ---- */
wb.show({type: 'clipmodel', path: 'models/test/box.lwo', kind: 11, assetKind: 0x10b, source: 'snapmap'});
answer(requests('mesh')[0], {format: 'cm', bounds: [0, 0, 0, 1, 1, 1], wire: {vertexCount: 2, edgeCount: 1, areas: 1,
  positions: b64(new Float32Array([0, 0, 0, 1, 1, 1])), edges: b64(new Uint32Array([0, 1]))}});
assert(ctx.mdl.primaryWire && !ctx.mdl.collision);
assert(!/edges/.test(toolbar.textContent), 'edge count lives in details, not the toolbar');
assert(/Clip model details/.test(insp.textContent) && /Edges/.test(insp.textContent));
wb.show({type: 'bmodel', path: 'maps/test/_combo/sky.bmodel', kind: 10, assetKind: 0x10a, source: 'snapmap'});
answer(requests('mesh')[0], null, 'This model holds no drawable surface: it is an occlusion or sky shell the game never shows.');
assert(/cannot be shown/.test(canvasHost.textContent) && /occlusion or sky shell/.test(canvasHost.textContent));
assert(!/occlusion or sky shell/.test(insp.textContent));

/* ---- no WebGL2: rig profile excludes Collision and puts Skeleton & Attach Tags first ---- */
glFactoryOn = false;
wb.show({type: 'skeleton', path: 'md6/test/rig.md6skl', kind: 46, assetKind: 0x12e, source: 'snapmap'});
answer(requests('mesh')[0], Object.assign(meshReply(), {format: 'skeleton', positions: undefined, vertexCount: 0, surfaces: []}));
assert(/WebGL2/.test(canvasHost.textContent));
assert.equal(tb('coll'), null, 'skeleton toolbar does not mount Collision');
assert.equal(ctx.mdl.view.bones, true, 'a skeleton shows its bones');
assert(/Skeleton & Attach Tags/.test(insp.children[0].textContent), 'rig profile puts Skeleton & Attach Tags first');
insp.q('data-ab-model-item', 'bone:0').click();
assert.deepEqual(jsonOf(ctx.mdl.sel), {kind: 'bone', index: 0});
wb.show(null);

/* ---- the page's Apply / Place carrier for the stage's look (assets_browser.js) ---- */
const pageBox = vm.createContext({});
vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_browser.js'), 'utf8'), pageBox);
const stageState = {skinIndex: 2, skinName: 'red', override: {name: 'textures/snapmaps/hotspots/wc_panel_1b', mode: 'vt',
  rect: {w: 3840, h: 1920, x: 34560, y: 222720}, period: 128, bloom: 20}};
const tab = {carrier: 'm', wb: {current: () => ({id: 'model', type: 'model', path: 'zion/test/rig.md6'}), getApplyState: () => stageState}};
let look = pageBox.abModelLook(tab, 'zion/test/rig.md6');
assert.equal(look.skin, 2);
assert.equal(look.vt.ramp, '{ -' + (426 / 128) + ', ' + (426 / 64) + ', 0, 0 }', 'the tile rate is aspect-corrected');
assert.equal(look.vt.bloom, '{ 20, 0, 0, 0 }');
assert.equal(pageBox.abModelLook(tab, 'zion/other.md6'), null, 'only for the asset it was chosen on');
assert.equal(pageBox.abModelLook({carrier: 'vm', wb: tab.wb}, 'zion/test/rig.md6'), null, 'only the model carriers');
assert.equal(pageBox.abModelLook({carrier: 'm'}, 'zion/test/rig.md6'), null, 'the modal has no stage');
const decl = '{\n\tinherit = "snapmaps/props/new/barrel01";\n\tedit = {\n\t\trenderModelInfo = {\n\t\t\tmodel = "zion/test/rig.md6";\n\t\t}\n\t}\n}\n';
let applied = pageBox.abApplyLook(decl, look);
assert(/customSkinIndex = 2;/.test(applied));
assert(/customMaterial = "material\/snapmap\/dynamic_block_textured";/.test(applied));
assert(/virtualmapping/.test(applied) && /ramp1/.test(applied) && /bloommaskscale/.test(applied));
assert(/model = "zion\/test\/rig.md6";/.test(applied), 'the model stays');
stageState.override = {name: 'models/test/blue', mode: 'material', rect: null, period: 80, bloom: 100};
stageState.skinIndex = -1;
look = pageBox.abModelLook(tab, 'zion/test/rig.md6');
applied = pageBox.abApplyLook(decl, look);
assert(/customMaterial = "models\/test\/blue";/.test(applied));
assert(!/customSkinIndex/.test(applied), 'the default skin is not written onto an entity without one');
assert(/customSkinIndex = -1;/.test(pageBox.abApplyLook(applied.replace('model = ', 'customSkinIndex = 3;\n\t\t\tmodel = '), look)),
  'the default skin replaces a skin the entity has');
assert.equal(pageBox.abApplyLook(decl, null), decl);
/* Place: the same look in the new entity's renderModelInfo; without one the body is unchanged. */
const I = '               ';
const plain = pageBox.neModelInfo('zion/test/rig.md6', null, I);
assert.equal(plain, I + '"renderModelInfo" : {\n' + I + '   "model" : "zion/test/rig.md6"\n' + I + '}');
stageState.skinIndex = 1;
stageState.override = {name: 'textures/snapmaps/hotspots/wc_panel_1b', mode: 'vt', rect: {w: 3840, h: 3840, x: 0, y: 245760}, period: 80, bloom: 100};
const body = pageBox.neEditBody('model', 'm', 'zion/test/rig.md6', null, {x: 0, y: 0, z: 0}, {look: pageBox.abModelLook(tab, 'zion/test/rig.md6')});
const parsed = JSON.parse('{' + body + '}');
assert.equal(parsed.renderModelInfo.model, 'zion/test/rig.md6');
assert.equal(parsed.renderModelInfo.customSkinIndex, 1);
assert.equal(parsed.renderModelInfo.customMaterial, 'material/snapmap/dynamic_block_textured');
assert.equal(parsed.renderModelInfo.renderParms.num, 3);
assert.deepEqual(jsonOf(parsed.renderModelInfo.renderParms['item[0]']), {parm: 'virtualmapping', value: '{ 0.015625, 0.015625, 0, 1 }'});
assert.equal(parsed.renderModelInfo.renderParms['item[1]'].parm, 'ramp1');
const modBody = JSON.parse('{' + pageBox.neEditBody('module', 'm', 'maps/modules/palettes/mega_blessed/classic/room.bmodel', null,
  {x: 0, y: 0, z: 0}, {look: {material: 'models/test/blue'}}) + '}');
assert.equal(modBody.renderModelInfo.customMaterial, 'models/test/blue');

/* Try Material / VT delegates to ctx.openMaterialPicker when supplied by the host, and shows
 * active material Change.../Clear controls once picked. */
wb.show({type: 'module', path: 'maps/modules/palettes/mega_blessed/classic/room.bmodel', kind: 9, assetKind: 0x109, source: 'snapmap'});
let modalOpts = null;
ctx.openMaterialPicker = (o) => { modalOpts = o; };
answer(requests('mesh')[0], Object.assign(meshReply(), {format: 'bmodel', skinned: false, rig: undefined, tags: [], variants: [],
  joints: undefined, weights: undefined}));
const tryBtn = ins('try');
assert(tryBtn && tryBtn.textContent === 'Try material...');
tryBtn.click();
assert(modalOpts && modalOpts.targetLabel === 'room.bmodel' && typeof modalOpts.onPick === 'function');
modalOpts.onPick('textures/shop/floor');
assert(ins('clear'), 'Clear button shown when override active');
assert.equal(ins('try').textContent, 'Change...');

/* Sparse .pages tile-atlas reply uploads the page-table texture and enables uPages in draw(). */
glFactoryOn = true;
drain();
wb.show({type: 'module', path: 'maps/modules/palettes/mega_blessed/ind_dlc/room.bmodel', kind: 9, assetKind: 0x109, source: 'snapmap'});
answer(requests('mesh')[0], Object.assign(meshReply(), {format: 'bmodel', skinned: false, rig: undefined, tags: [], variants: [],
  joints: undefined, weights: undefined, related: [],
  surfaces: [{name: 'surface 0', material: 'maps/modules/palettes/mega_blessed/mega.decl', first: 0, count: 3, hidden: false}]}));
const ptexReq = requests('material_tex')[0];
assert(ptexReq && JSON.parse(ptexReq.args).material === 'maps/modules/palettes/mega_blessed/mega.decl');
glCalls.length = 0;
answer(ptexReq, {
  material: 'maps/modules/palettes/mega_blessed/mega.decl',
  image: 'maps/modules/palettes/mega_blessed/mega.pages',
  width: 128, height: 128, srcWidth: 245760, srcHeight: 245760,
  uri: 'data:image/png;base64,iVBORw0KGgo=',
  pages: {grid: 4, level: 1, cols: 1, rows: 1, tile: 128, border: 4, core: 120, cells: [1, 2]}
});
assert.equal(ctx.mdl.textures['maps/modules/palettes/mega_blessed/mega.decl'].pages.grid, 4);
assert.match(insp.textContent, /whole map.*map UVs and surface patches/);

drain();
wb.show({type: 'model', path: 'models/props/panel.lwo', kind: 4, source: 'snapmap'});
answer(requests('mesh')[0], Object.assign(meshReply(), {format: 'bmodel', skinned: false, rig: undefined, tags: [], variants: [],
  joints: undefined, weights: undefined, related: [],
  surfaces: [{name: 'panel', material: 'models/mapobjects/trim', first: 0, count: 3, hidden: false}]}));
answer(requests('material_tex')[0], null, 'This material is not in the game files.');
assert.doesNotMatch(insp.textContent, /whole map/);
assert.match(insp.textContent, /Check the material names/);

/* Collision polygon faces: wire.triangles renders faces and displays Faces in details. */
drain();
wb.show({type: 'clipmodel', path: 'models/test/quad.bcm', kind: 11, assetKind: 0x10b, source: 'snapmap'});
glCalls.length = 0;
answer(requests('mesh')[0], {format: 'cm', bounds: [0, 0, 0, 8, 8, 0], wire: {vertexCount: 4, edgeCount: 4, triangleCount: 2, areas: 1,
  positions: b64(new Float32Array([0, 0, 0, 8, 0, 0, 8, 8, 0, 0, 8, 0])),
  edges: b64(new Uint32Array([0, 1, 1, 2, 2, 3, 3, 0])),
  triangles: b64(new Uint32Array([0, 1, 2, 0, 2, 3]))}});
assert(ctx.mdl.primaryWire && ctx.mdl.primaryWire.triangleCount === 2);
assert(/Faces/.test(insp.textContent) && /Edges/.test(insp.textContent));
runFrames(1);
assert(glCalls.filter(c => c[0] === 'drawElements').length >= 2, 'collision faces and edges both draw');

/* Breakable dmodel: pieces, Explode Pieces toggle spreads vertices and re-uploads. */
drain();
wb.show({type: 'model', path: 'models/test/crate.lwo', kind: 2, assetKind: 0x102, source: 'snapmap'});
answer(requests('mesh')[0], Object.assign(meshReply(), {format: 'dmodel', skinned: false, rig: undefined, tags: [], variants: [],
  joints: undefined, weights: undefined, related: [], bounds: [0, 0, 0, 10, 1, 1],
  pieceCount: 2, pieces: [{trans: [0, 0, 0], bounds: [0, 0, 0, 1, 1, 1]}, {trans: [10, 0, 0], bounds: [0, 0, 0, 1, 1, 1]}],
  pieceIds: b64(new Uint16Array([0, 0, 1]))}));
assert.equal(tb('explode').hidden, false, 'Explode Pieces shows for multi-piece dmodel');
assert(/Pieces/.test(insp.textContent));
glCalls.length = 0;
const origX2 = ctx.mdl.mesh.pos[6];
tb('explode').click();
assert.equal(tb('explode').getAttribute('aria-pressed'), 'true');
assert.notEqual(ctx.mdl.mesh.pos[6], origX2, 'exploding shifts piece vertices outward');
assert(glCalls.some(c => c[0] === 'bufferSubData'), 'exploded positions upload to GPU');
tb('explode').click();
assert.equal(ctx.mdl.mesh.pos[6], origX2, 'un-exploding restores exact positions');

/* Blend shapes and animation metadata (additive, rootMotion, userChannels) in details, plus >16 textures supported. */
drain();
const manySurfs = [];
for (let i = 0; i < 32; i++) manySurfs.push({name: 's' + i, material: 'textures/test/mat_' + i, first: 0, count: 3, hidden: false});
wb.show({type: 'animation', path: 'md6/test/motion/leap.md6anim', kind: 42, assetKind: 0x12a, source: 'snapmap'});
answer(requests('mesh')[0], Object.assign(meshReply(), {format: 'anim', surfaces: manySurfs, blendShapeCount: 3,
  blendShapes: ['openShape', 'wideShape', 'blink'],
  anim: {frames: 42, fps: 60, frameSets: 2, animatedJoints: 20, constantJoints: 5, duration: 0.68,
    additive: true, userChannels: 2, rootMotion: {delta: [120, 0, 0], distance: 120, hasMotion: true}}}));
assert(/Blend shapes/.test(insp.textContent) && /Additive/.test(insp.textContent) &&
  /Root motion/.test(insp.textContent) && /User channels/.test(insp.textContent));
assert.equal(Object.keys(ctx.mdl.textures).length, 32, 'MAX_TEXTURES allows 32+ VMTR patch materials');

/* The selected web can identify a mesh before its state declarations fail to parse. */
drain();
wb.show({type: 'animation', path: 'unrelated/broken', kind: 42, assetKind: 0x12a, source: 'snapmap'});
answer(requests('mesh')[0], Object.assign(meshReply(), {format: 'animWeb'}));
answer(requests('anims')[0], null, "The animation web's clip paths could not be read.");
assert.equal(ctx.mdl.ui.msg.hidden, false);
assert.match(ctx.mdl.ui.msg.textContent, /clip paths could not be read/);

wb.unmount();

console.log('asset_stage_model_test: OK');
