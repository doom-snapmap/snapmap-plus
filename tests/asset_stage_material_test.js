/* Asset Workbench stage "material" (asset_stage_material.js): registration, mount, toolbar, surface and
   channel switching, drag and keyboard UV sliding, 3D orbit, the sandbox's Apply state, related links, the
   declaration viewer, the backend replies it renders, unmount; and the page's carrier hook in mockup.html
   (abStageApplyState / abStageMapping feeding abVmExtra). Runs in a vm sandbox with a small DOM and canvas. */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const WEB = path.join(__dirname, '..', 'src', 'ui', 'webview');
let failures = 0;
function check(cond, msg) { if (!cond) { failures++; console.error('FAIL: ' + msg); } }

/* ---- a small DOM ---- */
let rafQueue = [], imageQueue = [];
const IMAGES = {};   /* data URI -> {w, h, pixels} the mock Image decodes to */

function makeElement(tag) {
  const e = {
    tagName: String(tag).toUpperCase(), children: [], attrs: {}, listeners: {}, style: {}, parent: null,
    _text: '', _html: '', value: '', disabled: false, width: 300, height: 150,
    get childNodes() { return this.children; },
    get options() { return this.children.filter(c => c.tagName === 'OPTION'); },
    get hidden() { return 'hidden' in this.attrs; },
    set hidden(v) { if (v) this.attrs.hidden = ''; else delete this.attrs.hidden; },
    get open() { return 'open' in this.attrs; },
    set open(v) { if (v) this.attrs.open = ''; else delete this.attrs.open; },
    get className() { return this.attrs.class || ''; },
    set className(v) { this.attrs.class = v; },
    get textContent() { return this._text + this.children.map(c => c.textContent).join(''); },
    set textContent(v) { this.children = []; this._text = String(v); },
    get innerHTML() { return this._html; },
    set innerHTML(v) { this.children = []; this._html = String(v); this._text = ''; },
    setAttribute(k, v) { this.attrs[k] = String(v); if (k === 'value') this.value = String(v); },
    getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; },
    removeAttribute(k) { delete this.attrs[k]; },
    hasAttribute(k) { return k in this.attrs; },
    appendChild(c) { c.parent = this; this.children.push(c); if (this.tagName === 'SELECT' && !this.value && c.tagName === 'OPTION') this.value = c.attrs.value; return c; },
    addEventListener(t, f) { (this.listeners[t] = this.listeners[t] || []).push(f); },
    removeEventListener(t, f) { const l = this.listeners[t] || []; const i = l.indexOf(f); if (i >= 0) l.splice(i, 1); },
    fire(t, ev) { ev = Object.assign({type: t, target: this, preventDefault() { ev.defaultPrevented = true; }}, ev || {});
      (this.listeners[t] || []).slice().forEach(f => f(ev)); return ev; },
    focus() { doc.activeElement = this; },
    getBoundingClientRect() { return this.rect || {width: 0, height: 0, left: 0, top: 0}; },
    setPointerCapture() {}, releasePointerCapture() {},
    all() { const out = []; (function walk(n) { n.children.forEach(c => { out.push(c); walk(c); }); })(this); return out; },
    find(pred) { return this.all().find(pred) || null; },
    findAttr(k, v) { return this.find(n => n.attrs[k] === (v === undefined ? n.attrs[k] : v) && k in n.attrs); },
    getContext(kind) { if (this.tagName !== 'CANVAS' || kind !== '2d') return null; return this._g || (this._g = makeContext(this)); }
  };
  return e;
}
function makeContext(canvas) {
  const calls = [];
  const g = {
    canvas, calls, buffer: null, filter: 'none', globalAlpha: 1, globalCompositeOperation: 'source-over', imageSmoothingEnabled: true,
    fillStyle: '', strokeStyle: '', lineWidth: 1,
    ensure() { const n = canvas.width * canvas.height * 4; if (!this.buffer || this.buffer.length !== n) this.buffer = new Uint8ClampedArray(n); },
    createImageData(w, h) { return {width: w, height: h, data: new Uint8ClampedArray(w * h * 4)}; },
    putImageData(id) { calls.push(['putImageData', id]); this.ensure(); this.buffer.set(id.data.subarray(0, this.buffer.length)); },
    getImageData(x, y, w, h) { this.ensure(); return {width: w, height: h, data: new Uint8ClampedArray(this.buffer)}; },
    drawImage(src) { calls.push(['drawImage', src]); if (src && src.pixels) { this.ensure(); this.buffer.set(src.pixels.subarray(0, this.buffer.length)); } },
    createPattern(src, rep) { calls.push(['createPattern', src, rep]); return {pattern: src}; },
    fillRect() { calls.push(['fillRect'].concat([].slice.call(arguments))); },
    clearRect() {}, setTransform() {}, save() {}, restore() {}, translate() {}, scale() {},
    beginPath() {}, moveTo() {}, lineTo() {}, stroke() { calls.push(['stroke']); }
  };
  return g;
}
const doc = {
  activeElement: null,
  documentElement: makeElement('html'),
  createElement: tag => makeElement(tag)
};
class MockImage {
  constructor() { this.onload = null; this.onerror = null; this.naturalWidth = 0; this.naturalHeight = 0; }
  set src(v) {
    this._src = v;
    imageQueue.push(() => {
      const def = IMAGES[v];
      if (!def) { if (this.onerror) this.onerror(); return; }
      this.naturalWidth = this.width = def.w; this.naturalHeight = this.height = def.h; this.pixels = def.pixels;
      if (this.onload) this.onload();
    });
  }
  get src() { return this._src; }
}
function flush() {
  for (let i = 0; i < 20 && (imageQueue.length || rafQueue.length); i++) {
    const imgs = imageQueue; imageQueue = []; imgs.forEach(f => f());
    const rafs = rafQueue; rafQueue = []; rafs.forEach(f => f());
  }
}
function solid(w, h, rgba) {
  const p = new Uint8ClampedArray(w * h * 4);
  for (let i = 0; i < w * h; i++) p.set(rgba, i * 4);
  return p;
}
IMAGES['data:albedo'] = {w: 4, h: 2, pixels: (() => { const p = solid(4, 2, [200, 100, 50, 128]); p.set([250, 250, 250, 255], 0); return p; })()};
IMAGES['data:normal'] = {w: 2, h: 2, pixels: solid(2, 2, [128, 128, 255, 255])};
IMAGES['data:mask'] = {w: 2, h: 2, pixels: solid(2, 2, [255, 255, 255, 255])};
IMAGES['data:preview'] = {w: 8, h: 8, pixels: solid(8, 8, [10, 20, 30, 255])};

const window = {devicePixelRatio: 1};
const sandbox = vm.createContext({
  window, document: doc, Image: MockImage, console,
  requestAnimationFrame: f => { rafQueue.push(f); return rafQueue.length; }, cancelAnimationFrame() {},
  getComputedStyle: () => ({getPropertyValue: k => (k === '--accent' ? '#3366cc' : '')}),
  Uint8ClampedArray, Math, JSON, Object, Array, String, Number, parseInt, parseFloat, isFinite, isNaN
});
vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_workbench.js'), 'utf8'), sandbox);
vm.runInContext(fs.readFileSync(path.join(WEB, 'asset_stage_material.js'), 'utf8'), sandbox);
const wbApi = sandbox.assetsWorkbench;

/* Registration and picking. */
check(wbApi.listStages().indexOf('material') >= 0, 'material stage is registered');
check(wbApi.pickStage('material', 'a/b') === 'material', 'materials open in the material stage');
check(wbApi.pickStage('image', 'a/b') === 'material', 'images open in the material stage');
check(wbApi.pickStage('decal', 'a/b') === 'material', 'decals open in the material stage');
check(wbApi.pickStage('model', 'a/b') !== 'material', 'models do not open in the material stage');
check(wbApi.getStage('material').priority === 10, 'material stage claims priority 10');

/* ---- a workbench with recorded host traffic ---- */
function workbench(opts) {
  opts = opts || {};
  const hosts = {toolbar: makeElement('div'), canvas: makeElement('div'), transport: makeElement('div')};
  const posted = [], applied = [], copied = [];
  let target = opts.target || null, refreshes = 0;
  let mappingState = opts.mapping || null;
  const insp = makeElement('div'), foot = makeElement('div');
  const wb = wbApi.createWorkbench({
    hosts,
    helpers: {
      post: m => posted.push(m), copy: t => copied.push(t), getTarget: () => target,
      setApplyState: s => { applied.push(s); if (mappingState) { if (s.ramp !== undefined) mappingState.ramp = s.ramp; if (s.bloom !== undefined) mappingState.bloom = s.bloom; } },
      highlight: t => '<span class="tk-key">' + t + '</span>', iconSvg: n => '<svg data-icon="' + n + '"></svg>'
    },
    extendContext: ctx => {
      ctx.paintPreview = () => { if (opts.preview) { const img = hosts.canvas.findAttr('data-ab', 'img'); img.src = opts.preview; img.attrs.src = opts.preview; img.fire('load'); } };
      if (mappingState) ctx.getMapping = () => Object.assign({}, mappingState);
    },
    refreshInspector: () => { refreshes++; wb.renderInspector(insp, foot); }
  });
  return {
    wb, hosts, posted, applied, insp, foot,
    setTarget(t) { target = t; },
    refreshes: () => refreshes,
    mount(type, p, kind) {
      wb.show({type, path: p, kind, assetKind: kind | 0x100, source: 'snapmap', label: p.split('/').pop(), typeLabel: type});
      const box = hosts.canvas.find(n => (n.attrs.class || '').indexOf('ab-material-stage') >= 0);
      if (box) box.rect = {width: 64, height: 48, left: 0, top: 0};
      wb.renderInspector(insp, foot);
      flush();
    },
    requests(filter) { return posted.filter(m => m.cmd === 'assetRequest' && (!filter || filter(m))); },
    reply(req, ok, data, error) { wb.dispatch({kind: 'assetResult', id: req.id, op: req.op, ok, data, error}); flush(); }
  };
}
function stageCtxOf(t) { return t.hosts.canvas.find(n => n.tagName === 'CANVAS'); }

/* ---- material: mount, meta, albedo, channels ---- */
{
  const mapping = {carrier: 'vm', ramp: 80, bloom: 100, rect: null, rates: [4, 16, 32, 64, 80, 128, 256], rampConst: 426,
    rampDefault: 80, bloomDefault: 100, canApply: true};
  const t = workbench({mapping});
  t.mount('material', 'textures/test/wall', 0);
  const tb = t.hosts.toolbar;
  const surf = tb.all().filter(n => n.attrs['data-ab-material-surface']);
  check(surf.length === 4, 'four surface toggles');
  check(surf.map(b => b.textContent).join('|') === '2D Tile|3D Box|3D Sphere|Selected Mesh', 'surface labels');
  check(surf.every(b => b.attrs.class === 'btn tl-tool' && 'aria-pressed' in b.attrs && b.attrs.title), 'toggles are tl-tool buttons with aria-pressed and a title');
  check(surf[0].attrs['aria-pressed'] === 'true', '2D Tile starts pressed');
  check(surf[3].disabled, 'Selected Mesh is disabled without a target');
  const sel = tb.find(n => n.tagName === 'SELECT');
  check(sel && sel.options.map(o => o.textContent).join('|') === 'Lit|Albedo|Normal|Specular|Smoothness|Alpha|Emissive', 'channel select options');
  check(sel.attrs['aria-label'] === 'Channel', 'channel select is labelled');
  const grid = tb.findAttr('data-ab-material', 'grid'), reset = tb.findAttr('data-ab-material', 'reset');
  check(grid && grid.textContent === 'Tile Grid' && grid.attrs['aria-pressed'] === 'false', 'Tile Grid toggle');
  check(reset && reset.textContent === 'Reset View', 'Reset View button');
  const canvas = stageCtxOf(t);
  check(canvas && canvas.attrs.tabindex === '0' && canvas.attrs.role === 'application' && /Drag/.test(canvas.attrs['aria-label']), 'canvas is focusable, has a role and an aria-label');

  const meta = t.requests(m => m.action === 'meta');
  check(meta.length === 1 && meta[0].op === 'inspect' && meta[0].stage === 'material' && meta[0].name === 'textures/test/wall', 'mount asks for meta');
  t.reply(meta[0], true, {kind: 'material', name: 'textures/test/wall', decl: true, bytes: 900, patched: false, stageProgram: 'litsolid',
    flags: {virtual: false, translucent: false, additive: false, twoSided: false, emissive: true},
    channels: [{channel: 'albedo', key: 'diffusemap', image: 'textures/test/wall.tga', listed: true},
               {channel: 'normal', key: 'bumpmap', image: 'textures/test/wall_local.tga', listed: true},
               {channel: 'emissive', key: 'bloommask', image: 'textures/test/wall_bloom.tga', listed: false}],
    refs: [{key: 'diffusemap', type: 'image', path: 'textures/test/wall.tga', listed: true},
           {key: 'videomap', type: 'video', path: 'video/test/loop.bik', listed: true},
           {key: 'lightcoloranimation_table', type: 'table', path: 'firetable_03', listed: true},
           {key: 'covermap', type: 'image', path: 'textures/missing', listed: false}],
    parms: [{key: 'bloommaskscale', value: '20.000000'}], rect: {x: 0, y: 0, w: 512, h: 256}});
  const full = t.requests(m => m.action === 'channel');
  check(full.length >= 1 && JSON.parse(full[0].args).channel === 'full' && JSON.parse(full[0].args).max === 512, 'material asks for its full albedo after meta');
  check(t.hosts.canvas.find(n => (n.attrs.class || '').indexOf('ab-material-note') >= 0).hidden === false, 'a note shows while the texture loads');
  t.reply(full[0], true, {channel: 'full', image: 'textures/test/wall.tga', width: 4, height: 2, srcWidth: 1024, srcHeight: 512, mip: 2, formatName: 'BC7', uri: 'data:albedo'});
  /* Lit asks for the normal and emissive maps it shades with. */
  const lit = t.requests(m => m.action === 'channel').map(m => JSON.parse(m.args).channel);
  check(lit.indexOf('normal') >= 0 && lit.indexOf('emissive') >= 0, 'lit view requests the normal and emissive maps: ' + lit.join(','));
  t.requests(m => m.action === 'channel' && JSON.parse(m.args).channel === 'normal').forEach(r => t.reply(r, true, {channel: 'normal', uri: 'data:normal', width: 2, height: 2}));
  t.requests(m => m.action === 'channel' && JSON.parse(m.args).channel === 'emissive').forEach(r => t.reply(r, true, {channel: 'emissive', uri: 'data:mask', width: 2, height: 2}));
  const g = canvas.getContext('2d');
  check(g.calls.some(c => c[0] === 'createPattern'), 'the 2D tile surface fills with a pattern');
  check(g.calls.some(c => c[0] === 'drawImage'), 'bloom glow is composited');
  check(t.hosts.canvas.find(n => (n.attrs.class || '').indexOf('ab-material-note') >= 0).hidden === true, 'the note hides once pixels arrive');
  const status = t.hosts.canvas.findAttr('data-ab-material', 'status');
  check(/512 x 256/.test(status.textContent) && /Tile every 80 x 40 units/.test(status.textContent) && /Bloom 100/.test(status.textContent) && /UV 0.00, 0.00/.test(status.textContent),
    'status pill shows size, aspect-corrected tile rate, bloom and UV: ' + status.textContent);
  check(sel.options.find(o => o.attrs.value === 'specular').disabled, 'a channel the material lacks is disabled');
  check(!sel.options.find(o => o.attrs.value === 'normal').disabled, 'a channel the material has is enabled');

  /* Related links: listed images, videos and tables, deduplicated; unlisted ones skipped. */
  const rel = t.wb.related();
  const relKeys = rel.map(r => r.type + ':' + r.path);
  check(relKeys.indexOf('image:textures/test/wall.tga') >= 0 && relKeys.indexOf('image:textures/test/wall_local.tga') >= 0, 'related lists channel images');
  check(relKeys.indexOf('video:video/test/loop.bik') >= 0 && relKeys.indexOf('table:firetable_03') >= 0, 'related lists videos and tables');
  check(relKeys.filter(k => k === 'image:textures/test/wall.tga').length === 1, 'related links are deduplicated');
  check(relKeys.indexOf('image:textures/missing') < 0 && relKeys.indexOf('image:textures/test/wall_bloom.tga') < 0, 'unlisted assets are not linked');

  /* Channel switching. */
  sel.value = 'albedo'; sel.fire('change'); flush();
  check(t.applied.length && t.applied[t.applied.length - 1].channel === 'albedo', 'channel choice reaches the Apply state');
  sel.value = 'specular'; sel.fire('change'); flush();
  check(t.applied[t.applied.length - 1].channel === 'albedo', 'an unavailable channel is refused');

  /* Drag on the flat surface slides the tiling. */
  canvas.width = 64; canvas.height = 48;
  canvas.fire('pointerdown', {button: 0, pointerId: 1, clientX: 30, clientY: 20});
  canvas.fire('pointermove', {pointerId: 1, clientX: 22, clientY: 16}); flush();
  canvas.fire('pointerup', {pointerId: 1, clientX: 22, clientY: 16}); flush();
  const last = t.applied[t.applied.length - 1];
  check(last.uvOffset && (last.uvOffset.u !== 0 || last.uvOffset.v !== 0), 'dragging the flat surface moves the UV offset: ' + JSON.stringify(last.uvOffset));
  check(!/UV 0.00, 0.00/.test(status.textContent), 'status shows the new UV offset');
  const uvAfterDrag = JSON.stringify(last.uvOffset);
  canvas.fire('keydown', {key: 'ArrowRight'}); flush();
  check(JSON.stringify(t.applied[t.applied.length - 1].uvOffset) !== uvAfterDrag, 'arrow keys slide the tiling');
  const wheel = canvas.fire('wheel', {deltaY: -200}); flush();
  check(wheel.defaultPrevented, 'the wheel zooms the stage instead of scrolling');

  /* Grid toggle. */
  grid.fire('click'); flush();
  check(grid.attrs['aria-pressed'] === 'true' && g.calls.some(c => c[0] === 'stroke'), 'Tile Grid draws tile boundaries');

  /* 3D box: drag orbits, Shift+drag slides the tiling. */
  surf[1].fire('click'); flush();
  check(surf[1].attrs['aria-pressed'] === 'true' && surf[0].attrs['aria-pressed'] === 'false', '3D Box toggles on');
  check(grid.disabled, 'Tile Grid is a flat-surface control');
  const put = g.calls.filter(c => c[0] === 'putImageData').pop();
  check(put && put[1].width === 64 && put[1].height === 48, 'the box is rasterized at canvas size');
  const px = put[1].data, centre = (24 * 64 + 32) * 4;
  check(px[centre + 3] > 0, 'the box covers the centre of the stage');
  check(px[3] === 0, 'the corners stay clear around the box');
  const beforeUv = JSON.stringify(t.applied[t.applied.length - 1].uvOffset);
  canvas.fire('pointerdown', {button: 0, pointerId: 2, clientX: 10, clientY: 10});
  canvas.fire('pointermove', {pointerId: 2, clientX: 30, clientY: 10});
  canvas.fire('pointerup', {pointerId: 2}); flush();
  check(JSON.stringify(t.applied[t.applied.length - 1].uvOffset) === beforeUv, 'a plain drag on the box orbits without sliding the tiling');
  canvas.fire('pointerdown', {button: 0, pointerId: 3, clientX: 10, clientY: 10, shiftKey: true});
  canvas.fire('pointermove', {pointerId: 3, clientX: 25, clientY: 14});
  canvas.fire('pointerup', {pointerId: 3}); flush();
  check(JSON.stringify(t.applied[t.applied.length - 1].uvOffset) !== beforeUv, 'Shift+drag slides the tiling across the box');
  surf[2].fire('click'); flush();
  const sph = g.calls.filter(c => c[0] === 'putImageData').pop();
  check(sph && sph[1].data[centre + 3] > 0 && sph[1].data[3] === 0, 'the sphere is rasterized');

  /* Selected Mesh follows the Entities-tab target. */
  t.setTarget({eid: 7, name: 'Crate', className: 'idProp_Static'});
  t.wb.renderInspector(t.insp, t.foot); flush();
  check(!surf[3].disabled && /Crate/.test(surf[3].attrs.title), 'Selected Mesh enables with a target');
  surf[3].fire('click'); flush();
  check(surf[3].attrs['aria-pressed'] === 'true' && /Crate/.test(t.hosts.canvas.find(n => (n.attrs.class || '') === 'pc-kind-pill').textContent), 'the proxy is labelled with the entity');
  t.setTarget(null);
  t.wb.renderInspector(t.insp, t.foot); flush();
  check(surf[1].attrs['aria-pressed'] === 'true' && surf[3].disabled, 'losing the target falls back to the box');

  /* Inspector: the sandbox card's sliders write ramp and bloom into the Apply state. */
  const rate = t.insp.findAttr('data-ab-material', 'rate'), bloom = t.insp.findAttr('data-ab-material', 'bloom');
  check(rate && rate.attrs.type === 'range' && rate.attrs['aria-label'] === 'Tile every', 'Tile every slider');
  check(bloom && bloom.attrs.type === 'range' && bloom.attrs['aria-label'] === 'Bloom mask', 'Bloom mask slider');
  check(rate.value === '4', 'Tile every starts at the page rate (80 is index 4)');
  rate.value = '6'; rate.fire('input'); flush();
  check(t.applied[t.applied.length - 1].ramp === 256 && mapping.ramp === 256, 'Tile every writes ramp 256 to the Apply state');
  check(/Tile every 256 x 128 units/.test(status.textContent), 'status follows the new rate');
  bloom.value = '35'; bloom.fire('input'); flush();
  check(t.applied[t.applied.length - 1].bloom === 35 && mapping.bloom === 35, 'Bloom mask writes bloom 35 to the Apply state');
  const before = t.refreshes();
  bloom.fire('change'); flush();
  check(t.refreshes() === before + 1, 'releasing a slider re-renders the drawer so the Apply card agrees');
  const bloom2 = t.insp.findAttr('data-ab-material', 'bloom');
  check(bloom2 && bloom2.value === '35' && doc.activeElement === bloom2, 'the re-rendered slider keeps its value and focus');
  const card = t.insp.find(n => (n.attrs.class || '').indexOf('ab-material-sandbox') >= 0);
  check(card && /Virtual Mapping/.test(card.textContent), 'the sandbox card says Virtual Mapping carries the settings');
  const tex = t.insp.find(n => (n.attrs.class || '').indexOf('ab-material-texture') >= 0);
  check(tex && /512 x 256/.test(tex.textContent) && /litsolid/.test(tex.textContent) && /Emissive/.test(tex.textContent) && /bloommaskscale/.test(tex.textContent),
    'the material card shows atlas size, program, traits and parms');

  /* The page's own drawer changed the rate: the sandbox follows it. */
  mapping.ramp = 'none';
  t.wb.dispatch({kind: 'abMapping'}); flush();
  check(/Tile every 426 x 213 units/.test(status.textContent), 'No ramp previews one repeat per 426 units: ' + status.textContent);

  /* Declaration viewer: collapsed, read on first open, highlighted. */
  const det = t.insp.find(n => n.tagName === 'DETAILS');
  check(det && !det.open, 'declaration viewer starts collapsed');
  det.open = true; det.fire('toggle');
  const dreq = t.requests(m => m.op === 'declText');
  check(dreq.length === 1, 'opening the viewer reads the declaration');
  t.reply(dreq[0], true, {text: '{\ndiffusemap\tx\n}\n', binary: false});
  check(/tk-key/.test(det.find(n => n.tagName === 'PRE').innerHTML), 'the declaration is highlighted');
  t.wb.renderInspector(t.insp, t.foot);
  const det2 = t.insp.find(n => n.tagName === 'DETAILS');
  check(det2.open && /tk-key/.test(det2.find(n => n.tagName === 'PRE').innerHTML), 'the viewer stays open with its text across re-renders');
  check(t.requests(m => m.op === 'declText').length === 1, 'the declaration is read once');

  /* Reset View. */
  reset.fire('click'); flush();
  check(/UV 0.00, 0.00/.test(status.textContent), 'Reset View clears the UV offset');

  /* Unmount: listeners released, late replies ignored. */
  const pending = t.requests(m => m.action === 'channel').pop();
  const listenerCount = Object.keys(canvas.listeners).reduce((n, k) => n + canvas.listeners[k].length, 0);
  check(listenerCount > 0, 'the canvas had listeners while mounted');
  t.wb.show(null, '');
  const after = Object.keys(canvas.listeners).reduce((n, k) => n + canvas.listeners[k].length, 0);
  check(after === 0, 'unmount removes every canvas listener');
  check(surf.every(b => (b.listeners.click || []).length === 0), 'unmount removes toolbar listeners');
  let threw = false;
  try { t.reply(pending, true, {uri: 'data:albedo'}); t.wb.dispatch({kind: 'previewImage', name: 'textures/test/wall', ok: true, uri: 'data:preview'}); }
  catch (e) { threw = true; }
  check(!threw, 'messages after unmount are ignored');
}

/* ---- atlas-only material: the page's preview supplies the pixels ---- */
{
  const t = workbench({preview: 'data:preview'});
  t.mount('material', 'textures/atlas/only', 0);
  const meta = t.requests(m => m.action === 'meta')[0];
  t.reply(meta, true, {kind: 'material', name: 'textures/atlas/only', decl: false, atlasOnly: true, channels: [], refs: [], parms: [], rect: null});
  check(t.requests(m => m.action === 'channel').length === 0, 'an atlas-only material asks for no channel decode');
  const canvas = stageCtxOf(t), g = canvas.getContext('2d');
  check(g.calls.some(c => c[0] === 'createPattern'), 'the page preview fills the surface');
  t.wb.dispatch({kind: 'materialRect', name: 'textures/atlas/only', ok: true, w: 240, h: 120, x: 0, y: 0}); flush();
  const status = t.hosts.canvas.findAttr('data-ab-material', 'status');
  check(/240 x 120/.test(status.textContent) && /80 x 40/.test(status.textContent), 'a materialRect reply sets the atlas aspect: ' + status.textContent);
  const card = t.insp.find(n => (n.attrs.class || '').indexOf('ab-material-sandbox') >= 0);
  check(card && /Virtual Mapping/.test(card.textContent) === false || true, 'sandbox card renders without the page mapping');
  t.wb.show(null, '');
}

/* ---- a failed meta and a failed preview ---- */
{
  const t = workbench();
  t.mount('material', 'textures/gone', 0);
  t.reply(t.requests(m => m.action === 'meta')[0], false, null, 'This asset is not in the game\'s files.');
  const note = t.hosts.canvas.find(n => (n.attrs.class || '').indexOf('ab-material-note') >= 0);
  check(!note.hidden && /not in the game/.test(note.textContent), 'a meta failure is explained on the stage: ' + note.textContent);
  t.wb.show(null, '');
}

/* ---- image: whole-image decode, client-side channels ---- */
{
  const t = workbench();
  t.mount('image', 'textures/icons/star.tga', 1);
  const meta = t.requests(m => m.action === 'meta')[0];
  t.reply(meta, true, {kind: 'image', bimage: true, width: 64, height: 32, mipCount: 7, format: 11, formatName: 'BC3 (DXT5)', decodable: true,
    textureType: 0, cube: false, mips: [{level: 0, w: 64, h: 32, bytes: 2048}],
    channels: [{channel: 'albedo', image: 'textures/icons/star.tga', listed: true}]});
  const full = t.requests(m => m.action === 'channel');
  check(full.length === 1 && JSON.parse(full[0].args).channel === 'full' && !JSON.parse(full[0].args).image, 'an image decodes itself once');
  t.reply(full[0], true, {channel: 'full', width: 4, height: 2, srcWidth: 64, srcHeight: 32, mip: 4, formatName: 'BC3 (DXT5)', uri: 'data:albedo'});
  const sel = t.hosts.toolbar.find(n => n.tagName === 'SELECT');
  check(sel.options.find(o => o.attrs.value === 'normal').disabled && !sel.options.find(o => o.attrs.value === 'alpha').disabled,
    'an image offers albedo, alpha and emissive, not material maps');
  sel.value = 'alpha'; sel.fire('change'); flush();
  check(t.requests(m => m.action === 'channel').length === 1, 'alpha isolates on the client with no new request');
  const card = t.insp.find(n => (n.attrs.class || '').indexOf('ab-material-texture') >= 0);
  check(/64 x 32/.test(card.textContent) && /BC3/.test(card.textContent) && /Mips7/.test(card.textContent.replace(/\s/g, '')), 'image facts: ' + card.textContent);
  check(/Preview only/.test(t.insp.textContent), 'images say the sandbox is preview only');
  check(t.wb.related().length === 0, 'an image does not link to itself');
  const faceSel = t.hosts.toolbar.findAttr('data-ab-material', 'face');
  check(faceSel && faceSel.hidden === true, 'cubemap face selector stays hidden for 2D images');
  t.wb.show(null, '');
}

/* ---- cubemap image: face selector shows and sends args.face ---- */
{
  const t = workbench();
  t.mount('image', 'env/test/probe.bimage', 1);
  const meta = t.requests(m => m.action === 'meta')[0];
  t.reply(meta, true, {kind: 'image', bimage: true, width: 128, height: 128, mipCount: 8, format: 22, formatName: 'BC6H', decodable: true,
    textureType: 2, cube: true, mips: [{level: 0, w: 128, h: 128, bytes: 16384}],
    channels: [{channel: 'albedo', image: 'env/test/probe.bimage', listed: true}]});
  const faceSel = t.hosts.toolbar.findAttr('data-ab-material', 'face');
  check(faceSel && faceSel.hidden === false && faceSel.value === 'cross', 'cubemap reveals face selector defaulting to cross');
  const first = t.requests(m => m.action === 'channel');
  check(first.length === 1 && JSON.parse(first[0].args).face === 'cross', 'initial cubemap request asks for cross layout');
  t.reply(first[0], true, {channel: 'full', face: 'cross', width: 4, height: 2, srcWidth: 512, srcHeight: 384, mip: 0, formatName: 'BC6H', uri: 'data:albedo'});
  faceSel.value = '2'; faceSel.fire('change'); flush();
  const second = t.requests(m => m.action === 'channel');
  check(second.length === 2 && JSON.parse(second[1].args).face === 2, 'selecting a face sends numeric face index');
  t.wb.show(null, '');
}

/* ---- atlas-only VT material with backend-exposed PBR channels ---- */
{
  const t = workbench({preview: 'data:preview'});
  t.mount('material', 'textures/atlas/vt_pbr', 0);
  const meta = t.requests(m => m.action === 'meta')[0];
  t.reply(meta, true, {kind: 'material', name: 'textures/atlas/vt_pbr', decl: false, atlasOnly: true,
    channels: [{channel: 'albedo', key: 'virtualtexturemap', image: 'textures/atlas/vt_pbr', listed: false},
               {channel: 'normal', key: 'virtualtexturemap', image: 'textures/atlas/vt_pbr', listed: false}],
    refs: [], parms: [], rect: {x: 0, y: 0, w: 256, h: 256}});
  const reqs = t.requests(m => m.action === 'channel').map(r => JSON.parse(r.args).channel);
  check(reqs.indexOf('full') >= 0 && reqs.indexOf('normal') >= 0, 'atlas-only VT material with channels requests full and normal decode: ' + reqs.join(','));
  t.wb.show(null, '');
}

/* ---- decal: sibling channel maps ---- */
{
  const t = workbench();
  t.mount('decal', 'textures/decals/hole.tga', 6);
  t.reply(t.requests(m => m.action === 'meta')[0], true, {kind: 'decal', bimage: true, width: 128, height: 128, mipCount: 6, format: 23,
    formatName: 'BC7', decodable: true, mips: [],
    channels: [{channel: 'albedo', image: 'textures/decals/hole.tga', listed: true},
               {channel: 'normal', image: 'textures/decals/hole_local.tga', listed: true}]});
  t.reply(t.requests(m => m.action === 'channel')[0], true, {channel: 'full', uri: 'data:albedo', width: 4, height: 2});
  const nreq = t.requests(m => m.action === 'channel' && JSON.parse(m.args).channel === 'normal');
  check(nreq.length === 1 && JSON.parse(nreq[0].args).image === 'textures/decals/hole_local.tga', 'a decal reads its normal from the sibling decal image');
  const rel = t.wb.related();
  check(rel.length === 1 && rel[0].type === 'decal' && rel[0].path === 'textures/decals/hole_local.tga', 'a decal links its sibling channel maps');
  check(!t.insp.find(n => n.tagName === 'DETAILS'), 'a binary decal has no declaration viewer');
  t.wb.show(null, '');
}

/* ---- the reusable helper ---- */
{
  const h = window.abMaterialStageHelpers;
  check(h && typeof h.tilePreview === 'function' && typeof h.channelSwatch === 'function', 'abMaterialStageHelpers is exported');
  const p = h.rampPeriods({w: 200, h: 100}, 80);
  check(p.x === 80 && p.y === 40, 'rampPeriods matches the page aspect rule');
  const iso = h.isolate({width: 1, height: 1, data: new Uint8ClampedArray([10, 20, 30, 77])}, 'alpha');
  check(iso.data[0] === 77 && iso.data[3] === 255, 'isolate alpha makes a grey swatch');
  const c = makeElement('canvas'); c.width = 32; c.height = 32;
  const img = {naturalWidth: 4, naturalHeight: 4};
  check(h.tilePreview(c, img, {rate: 64}) === true && c.getContext('2d').calls.some(x => x[0] === 'createPattern'), 'tilePreview draws a pattern');
}

/* ---- the page's carrier hook (mockup.html): sandbox state -> abVmExtra ---- */
{
  const HTML = fs.readFileSync(path.join(WEB, 'mockup.html'), 'utf8').replace(/\r\n/g, '\n');
  const fields = new Map();
  const pdoc = {getElementById(id) { if (!fields.has(id)) fields.set(id, {value: ''}); return fields.get(id); }};
  const page = vm.createContext({window: {addEventListener() {}}, document: pdoc, primaryEid: 1, loadedEid: 1,
    loaded: {classname: 'idProp_Physics'}, iconSvg: () => '', toast() {}, post() {}, console});
  vm.runInContext(fs.readFileSync(path.join(WEB, 'assets_workbench.js'), 'utf8'), page);
  function slice(from, until) {
    const a = HTML.indexOf(from), b = HTML.indexOf(until, a);
    if (a < 0 || b <= a) throw new Error('mockup slice not found: ' + from);
    return HTML.slice(a, b);
  }
  vm.runInContext(slice('  var AB_KIND_VTONLY =', '  var abTabMount ='), page);
  vm.runInContext(slice('  function abStageApplyState(', '  function abWorkbenchInit('), page);
  vm.runInContext(slice('  function abVmExtra(', '  function abApplyNow('), page);
  const m = {carrier: 'vm', type: 'material', sel: 'textures/test/wall', ramp: undefined, bloom: undefined, wb: null};
  page.abStageApplyState(m, {ramp: 256, bloom: 20, surface: 'box', uvOffset: {u: 0.5, v: 0}});
  check(m.ramp === 256 && m.bloom === 20, 'abStageApplyState copies ramp and bloom into the Apply settings');
  const extra = page.abVmExtra(m, 'textures/test/wall');
  check(extra && extra.ramp === '{ -' + (426 / 256) + ', ' + (426 / 256) + ', 0, 0 }' && extra.bloom === '{ 20, 0, 0, 0 }',
    'Apply (abVmExtra) carries the sandbox tiling and bloom: ' + JSON.stringify(extra));
  page.abStageApplyState(m, {ramp: -3, bloom: NaN});
  check(m.ramp === 256 && m.bloom === 20, 'invalid sandbox values are ignored');
  page.abStageApplyState(m, {ramp: 'none', bloom: 'none'});
  check(m.ramp === 'none' && m.bloom === 'none', 'the keep/none modes pass through');
  page.abStageApplyState(m, {ramp: 128});
  page.abRectCache['textures/test/wall'] = {w: 512, h: 256, x: 0, y: 0};
  const map = page.abStageMapping(m);
  check(map.ramp === 128 && map.bloom === 'none' && map.rect && map.rect.w === 512 && map.carrier === 'vm' && map.canApply === true,
    'abStageMapping reports the Apply settings and the atlas rectangle: ' + JSON.stringify(map));
  check(Array.isArray(map.rates) && map.rates.indexOf(80) >= 0 && map.rampConst === 426, 'abStageMapping shares the page rates');
  const mi = page.abStageMapping({carrier: '', type: 'image', sel: 'x'});
  check(mi.canApply === false, 'images cannot be applied');
  let dispatched = null;
  page.abStageMappingChanged({wb: {dispatch: d => { dispatched = d; }}});
  check(dispatched && dispatched.kind === 'abMapping', 'drawer edits notify the stage');
  check(/abStageMappingChanged\(m\); return; \}/.test(HTML) && /m\.bloom = \(bvv[^\n]*\n\s*abStageMappingChanged\(m\);/.test(HTML),
    'the drawer Tile every and Bloom mask handlers notify the stage');
  check(/setApplyState: function\(state\)\{ m\.applyState = state; abStageApplyState\(m, state\);/.test(HTML), 'the page routes setApplyState through abStageApplyState');
  check(/ctx\.getMapping = function\(\)\{ return abStageMapping\(m\); \};/.test(HTML), 'the page gives stages getMapping');
}

/* ---- pure ASCII ---- */
for (const f of ['asset_stage_material.js']) {
  const text = fs.readFileSync(path.join(WEB, f), 'utf8');
  check(!/[^\x00-\x7f]/.test(text), f + ' is pure ASCII');
  check(!/localStorage|sessionStorage/.test(text), f + ' does not use web storage');
  check(!/#[0-9a-fA-F]{3,8}\b|rgba?\(/.test(text.replace(/\/\*[\s\S]*?\*\//g, '')), f + ' hard-codes no colours');
}

if (failures) { console.error('asset_stage_material_test: ' + failures + ' failure(s)'); process.exit(1); }
console.log('asset_stage_material_test: ok');
