// asset_stage_gameplay_test.js -- the Asset Workbench "gameplay" stage (asset_stage_gameplay.js) in a vm sandbox:
// registration for the 23 Gameplay & Logic types, the requests it posts, the overview strip, search in the
// declaration, the curve plot and its pulse, the editor tile's property IDs and picture, the drawer, the footer,
// Related assets and the unmount. Run: node tests/asset_stage_gameplay_test.js
'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const WEBVIEW = path.join(__dirname, '..', 'src', 'ui', 'webview');

// ---- a small DOM: elements find the children their markup names ----
function attrsOf(html, name) {
  const out = [];
  const re = new RegExp(name + '="([^"]*)"', 'g');
  let m;
  while ((m = re.exec(html))) out.push(m[1]);
  return out;
}
class El {
  constructor(attrs) {
    this.attrs = Object.assign({}, attrs || {});
    this.events = {};
    this.kids = {};
    this._html = '';
    this.textContent = '';
    this.value = '';
    this.disabled = /\sdisabled[\s>]/.test(this.attrs.__tag || '');
    this.clientWidth = 400;
    this.clientHeight = 200;
  }
  get innerHTML() { return this._html; }
  set innerHTML(v) { this._html = String(v); this.kids = {}; }
  addEventListener(k, f) { (this.events[k] = this.events[k] || []).push(f); }
  fire(k, ev) { (this.events[k] || []).forEach(f => f(Object.assign({preventDefault() {}}, ev || {}))); }
  getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  querySelector(sel) {
    const m = /^\[([a-z-]+)="([^"]+)"\]$/.exec(sel);
    if (!m) return null;
    const re = new RegExp('<[^>]*\\s' + m[1] + '="' + m[2].replace(/[.*+?^${}()|[\]\\]/g, '\\$&') + '"[^>]*>');
    const tag = re.exec(this._html);
    if (!tag) {
      for (const k of Object.values(this.kids)) { const hit = k.querySelector(sel); if (hit) return hit; }
      return null;
    }
    if (!this.kids[sel]) {
      const el = new El({__tag: tag[0]});
      el.disabled = /\sdisabled[\s>]/.test(tag[0]);
      const v = /\svalue="([^"]*)"/.exec(tag[0]);
      if (v) el.value = v[1];
      if (/^<canvas/.test(tag[0])) el.getContext = () => canvas2d;
      this.kids[sel] = el;
    }
    return this.kids[sel];
  }
  querySelectorAll(sel) {
    const m = /^\[([a-z-]+)\]$/.exec(sel);
    if (!m) return [];
    return attrsOf(this._html, m[1]).map(v => {
      const key = '[' + m[1] + '="' + v + '"]';
      if (!this.kids[key]) this.kids[key] = new El({[m[1]]: v});
      return this.kids[key];
    });
  }
  getBoundingClientRect() { return {left: 0, top: 0, width: this.clientWidth, height: this.clientHeight}; }
  scrollIntoView() { this.scrolled = (this.scrolled || 0) + 1; }
}
// A target whose closest() finds an attribute-carrying ancestor.
function target(attrs) {
  const el = new El(attrs);
  el.closest = sel => {
    const m = /^\[([a-z-]+)\]$/.exec(sel);
    return m && m[1] in attrs ? el : null;
  };
  return el;
}
const texts = [];
const canvas2d = new Proxy({}, {
  get(t, k) {
    if (k === 'fillText') return s => texts.push(String(s));
    if (k in t) return t[k];
    return () => {};
  },
  set(t, k, v) { t[k] = v; return true; }
});

// ---- timers and frames run when the test says so ----
let timers = [], frames = [], nextTimer = 1, cancelled = 0;
function flushTimers() {
  for (let guard = 0; timers.length && guard < 100; guard++) {
    const run = timers;
    timers = [];
    run.forEach(t => t.fn());
  }
}
const errors = [];
const sandbox = vm.createContext({
  console: {error: (...a) => errors.push(a.join(' ')), log() {}},
  setTimeout: (fn) => { const id = nextTimer++; timers.push({id, fn}); return id; },
  clearTimeout: (id) => { timers = timers.filter(t => t.id !== id); },
  requestAnimationFrame: (fn) => { frames.push(fn); return frames.length; },
  cancelAnimationFrame: () => { cancelled++; },
  getComputedStyle: () => ({getPropertyValue: (n) => n === '--accent' ? '#3a7' : ''}),
  window: {devicePixelRatio: 1},
  Date
});
vm.runInContext(fs.readFileSync(path.join(WEBVIEW, 'assets_workbench.js'), 'utf8'), sandbox);
vm.runInContext(fs.readFileSync(path.join(WEBVIEW, 'asset_stage_gameplay.js'), 'utf8'), sandbox);
const wbApi = sandbox.assetsWorkbench;

// A source click, or a drag ending on a highlighted token with focus back on the body.
{
  const pane = {closest: s => s === 'pre.ab-decl-text' ? pane : null, getClientRects: () => [{}]};
  const token = {nodeType: 3, parentElement: pane};
  const selection = {rangeCount: 1, isCollapsed: false, getRangeAt: () => ({commonAncestorContainer: token}),
    removeAllRanges() { this.chosen = null; }, addRange(r) { this.chosen = r.node; }};
  const doc = {getSelection: () => selection, createRange: () => ({selectNodeContents(n) { this.node = n; }})};
  function press(target, extra) {
    selection.chosen = null;
    const ev = Object.assign({target, key: 'a', ctrlKey: true, preventDefault() { this.prevented = true; }}, extra);
    wbApi.selectDeclaration(ev, doc);
    assert.strictEqual(!!ev.prevented, selection.chosen === pane);
    return selection.chosen;
  }
  assert.strictEqual(press({}), pane);
  for (const tag of ['input', 'textarea', 'select']) {
    assert.strictEqual(press({closest: selector => selector.split(', ').includes(tag)}), null);
  }
  assert.strictEqual(press({isContentEditable: true}), null);
  selection.isCollapsed = true;
  assert.strictEqual(press({}), null);
  assert.strictEqual(press(pane), pane);
  assert.strictEqual(press(pane, {shiftKey: true}), null);
  assert.strictEqual(press(pane, {ctrlKey: false}), null);
  pane.getClientRects = () => [];
  assert.strictEqual(press(pane), null);
}

// ---- registration ----
const TYPES = ['snapDef', 'entityDef', 'perk', 'projectile', 'weapon', 'ammo', 'upgrade', 'damage', 'explosion',
  'statusEffect', 'throwable', 'inventory', 'lootDrop', 'encounter', 'callout', 'screenShake', 'rumble', 'table',
  'impact', 'breakable', 'sync', 'gore', 'ai'];
const spec = wbApi.getStage('gameplay');
assert(spec, 'the gameplay stage registers');
assert.strictEqual(spec.priority, 10);
assert.deepStrictEqual(Array.from(spec.types).sort(), TYPES.slice().sort());
TYPES.forEach(t => assert.strictEqual(wbApi.pickStage(t, 'x', {}), 'gameplay', t));
assert.strictEqual(wbApi.pickStage('skeleton', 'x', {}), 'decl', 'Skeletons stay with their own track');
assert.notStrictEqual(wbApi.pickStage('material', 'x', {}), 'gameplay');
assert.notStrictEqual(wbApi.pickStage('sound', 'x', {}), 'gameplay');

// ---- pure helpers ----
const H = spec.helpers;
assert.deepStrictEqual(JSON.parse(JSON.stringify(H.findHits('Damage damage DAMAGE', 'damage'))), [[0, 6], [7, 13], [14, 20]]);
assert.strictEqual(H.findHits('abc', '').length, 0);
// Marks follow raw text through spans and entities, never crossing a tag.
assert.strictEqual(H.markHtml('<span class="tk-key">ab</span>cd', [[1, 3]], 0),
  '<span class="tk-key">a<mark class="ab-gameplay-hit ab-gameplay-cur" data-gp="cur">b</mark></span>'
  + '<mark class="ab-gameplay-hit ab-gameplay-cur" data-gp="cur">c</mark>d');
assert.strictEqual(H.markHtml('a &amp; b', [[2, 3]], -1), 'a <mark class="ab-gameplay-hit">&amp;</mark> b');
assert.strictEqual(H.markHtml('x&lt;y', [[0, 1], [2, 3]], 1),
  '<mark class="ab-gameplay-hit">x</mark>&lt;<mark class="ab-gameplay-hit ab-gameplay-cur" data-gp="cur">y</mark>');
const lin = H.curveOf({times: [0, 1], values: [0, 10], vmin: 0, vmax: 10, left: 0, right: 2});
assert.strictEqual(H.evalCurve(lin, 0.5), 5);
assert.strictEqual(H.evalCurve(lin, 1.5), 10, 'the last value holds');
assert.strictEqual(lin.x1, 2, 'right widens the domain');
const step = H.curveOf({times: [0, 1, 2], values: [1, 5, 3], vmin: 1, vmax: 5, snap: true});
assert.strictEqual(H.evalCurve(step, 1.9), 5);
const spl = H.curveOf({times: [0, 1, 2], values: [0, 1, 0], vmin: 0, vmax: 1, spline: true});
assert.strictEqual(H.evalCurve(spl, 1), 1);
assert(H.evalCurve(spl, 0.5) > 0.5, 'a spline bulges where a line would not');
const plain = H.curveOf({values: [3, 4, 5], vmin: 3, vmax: 5});
assert.deepStrictEqual(Array.from(plain.xs), [0, 0.5, 1]);
const flat = H.curveOf({values: [2], vmin: 2, vmax: 2});
assert(flat.hi > flat.lo && flat.x1 > flat.x0, 'a flat curve still has a range');

// ---- a Workbench with the page's helpers mocked ----
const hosts = {toolbar: new El(), canvas: new El(), transport: new El()};
const posted = [], copied = [], jumps = [], toasts = [];
let inspectorRefreshes = 0, headers = [];
const PAGE_FOOT = '<div class="ab-foot-target">Reference only: copy its name into your mod.</div>'
  + '<button type="button" class="btn icon icon-button" data-copy="PATH" title="Copy path" aria-label="Copy path"><svg></svg></button>'
  + '<span class="tl-foot-spacer"></span><button class="btn primary" data-ab-new="1">Place in map</button>';
let footPath = '';
const wb = wbApi.createWorkbench({
  hosts,
  helpers: {
    post: m => posted.push(m),
    copy: t => copied.push(t),
    toast: (m, k) => toasts.push([m, k]),
    jumpToAsset: (t, p) => jumps.push([t, p]),
    iconSvg: n => '<svg data-icon="' + n + '"></svg>',
    renderDefaultFooter: () => PAGE_FOOT.replace('PATH', footPath),
    highlight: t => '<span class="tk-ident">' + wbApi.esc(t) + '</span>\n'
  },
  refreshInspector: () => { inspectorRefreshes++; },
  onChange: info => headers.push(info)
});
function select(type, p, kind) {
  footPath = p;
  posted.length = 0;
  return wb.show({type, path: p, kind, assetKind: kind | 0x100, source: 'snapmap', label: p, typeLabel: type});
}
function reply(op, ok, data, error) {
  const req = posted.filter(m => m.cmd === 'assetRequest' && m.op === op).pop();
  assert(req, 'a ' + op + ' request was posted');
  wb.dispatch({kind: 'assetResult', id: req.id, op, ok, data, error});
  return req;
}
function canvasHtml() {
  const root = hosts.canvas.kids['[data-gp="root"]'];
  return root ? root.innerHTML : hosts.canvas._html;
}
function drawer() {
  const insp = new El(), foot = new El();
  wb.renderInspector(insp, foot);
  return {insp, foot};
}

// ---- a weapon: overview, search, drawer, override, related ----
const WEAPON_TEXT = '{\n\tinherit = "weapon/base";\n\tedit = {\n\t\tclipSize = 8; // clip\n\t\tdamage = 8;\n\t}\n}\n';
const WEAPON_DATA = {
  name: 'weapon/shotgun', type: 'weapon', source: 'snapmap', patched: true, family: 'weapon', lines: 7,
  overridePath: 'native/generated/decls/weapon/weapon/shotgun.decl', dialect: 'assign', fields: 3,
  inherit: {name: 'weapon/base', found: true, type: 'weapon', path: 'weapon/base'}, chain: ['weapon/base'],
  stats: [
    {label: 'Display name', key: 'edit/displayName', value: '#str_shotgun'},
    {label: 'Fire interval (ms)', key: 'edit/firingInterval', value: '900', from: 'weapon/base'},
    {label: 'Clip size', key: 'edit/validAmmoClips/item[0]/clipSize', value: '8'},
    {label: 'Ammo', key: 'edit/initialAmmoDecl', value: 'ammo/shells', ref: {type: 'ammo', path: 'ammo/shells'}},
    {label: 'Reticle', key: 'edit/reticle', value: 'reticle/shotgun', ref: {type: 'icon', path: 'reticle/shotgun'}}
  ],
  derived: [{label: 'Damage', key: 'edit/damageDecl', value: '5 - 10', from: 'damage/pellet'}],
  lists: [{title: 'Ammo clips', key: 'edit/validAmmoClips', columns: ['Ammo', 'Clip type', 'Size'],
    rows: [[{value: 'ammo/shells', ref: {type: 'ammo', path: 'ammo/shells'}}, '', '8'], ['ammo/absent', '', '4']], count: 2, truncated: false}],
  related: [{type: 'ammo', path: 'ammo/shells', key: 'edit/initialAmmoDecl'}, {type: 'icon', path: 'reticle/shotgun', key: 'edit/reticle'},
    {type: 'ammo', path: 'AMMO/SHELLS', key: 'edit/validAmmoClips/item[0]/validAmmoDecl'}],
  relatedTruncated: false
};
assert.strictEqual(select('weapon', 'weapon/shotgun', 18), true);
let tools = hosts.toolbar.innerHTML;
assert(/data-gp-view="overview" aria-pressed="true"/.test(tools) && /data-gp-view="source" aria-pressed="false"/.test(tools));
assert(tools.includes('Overview + source') && tools.includes('Source only') && tools.includes('Copy mod override'));
assert(tools.includes('data-gp="q"') && tools.includes('aria-label="Search in the declaration"'));
assert(tools.includes('data-gp="prev"') && tools.includes('data-gp="next"'));
assert(!/[^\x00-\x7f]/.test(tools), 'toolbar markup is ASCII');
const declReq = posted.find(m => m.op === 'declText'), anaReq = posted.find(m => m.op === 'inspect');
assert(declReq && anaReq, 'mount asks for the text and the analysis');
assert.strictEqual(anaReq.stage, 'gameplay');
assert.strictEqual(anaReq.action, 'analyze');
assert.strictEqual(anaReq.assetKind, 18 | 0x100);
assert.strictEqual(anaReq.name, 'weapon/shotgun');
assert(canvasHtml().includes('Reading key values...') && canvasHtml().includes('Reading the declaration...'));
assert.strictEqual(headers[headers.length - 1].title, 'Gameplay declaration');

reply('declText', true, {name: 'weapon/shotgun', type: 'weapon', source: 'snapmap', patched: true, text: WEAPON_TEXT, bytes: WEAPON_TEXT.length});
assert(canvasHtml().includes('class="ab-decl-gutter" aria-hidden="true">1\n2\n3\n4\n5\n6\n7\n</pre>'));
assert(canvasHtml().includes('tk-ident'), 'the text is highlighted');
assert.strictEqual(headers[headers.length - 1].badge, 'SnapMap, patched');
const ui = {q: hosts.toolbar.querySelector('[data-gp="q"]'), count: hosts.toolbar.querySelector('[data-gp="count"]'),
  next: hosts.toolbar.querySelector('[data-gp="next"]'), prev: hosts.toolbar.querySelector('[data-gp="prev"]'),
  override: hosts.toolbar.querySelector('[data-gp="override"]')};
assert.strictEqual(ui.override.disabled, false, 'Copy mod override opens once the text is read');

reply('inspect', true, WEAPON_DATA);
let html = canvasHtml();
assert(html.includes('Inherits <button type="button" class="ab-gameplay-chip ab-gameplay-parent" data-gp-jump="weapon" data-gp-path="weapon/base"'));
assert(html.includes('<span class="ab-gameplay-pill-k">Fire interval (ms)</span>900'));
assert(html.includes('title="edit/firingInterval (from weapon/base)"'));
assert(html.includes('<span class="ab-gameplay-pill-k">Damage</span>5 - 10'), 'derived values join the strip');
assert(!html.includes('#str_shotgun'), 'string-table tags stay in the drawer');
assert(html.includes('data-gp-jump="ammo" data-gp-path="ammo/shells"') && html.includes('data-gp-jump="icon" data-gp-path="reticle/shotgun"'));
assert(html.indexOf('ab-gameplay-strip') < html.indexOf('ab-decl'), 'the strip sits above the text');
assert(inspectorRefreshes >= 2);

// Chips jump; the stage never navigates by itself.
hosts.canvas.querySelector('[data-gp="root"]').fire('click', {target: target({'data-gp-jump': 'ammo', 'data-gp-path': 'ammo/shells'})});
assert.deepStrictEqual(jumps.pop(), ['ammo', 'ammo/shells']);

// Search: two matches, the first current; next/previous wrap; Escape clears.
ui.q.value = 'clip';
ui.q.fire('input');
assert(!canvasHtml().includes('ab-gameplay-hit'), 'search waits for typing to pause');
flushTimers();
html = canvasHtml();
assert.strictEqual((html.match(/<mark class="ab-gameplay-hit/g) || []).length, 2);
assert(html.includes('ab-gameplay-cur'));
assert.strictEqual(ui.count.textContent, '1 of 2');
assert.strictEqual(ui.next.disabled, false);
ui.next.fire('click');
assert.strictEqual(ui.count.textContent, '2 of 2');
ui.next.fire('click');
assert.strictEqual(ui.count.textContent, '1 of 2');
ui.q.fire('keydown', {key: 'Enter', shiftKey: true});
assert.strictEqual(ui.count.textContent, '2 of 2');
ui.q.value = 'nothing here';
ui.q.fire('keydown', {key: 'Enter'});
assert.strictEqual(ui.count.textContent, 'No matches');
ui.q.fire('keydown', {key: 'Escape'});
assert.strictEqual(ui.q.value, '');
assert.strictEqual(ui.count.textContent, '');
assert(!canvasHtml().includes('<mark'));

// Source only drops the strip; Overview brings it back.
const views = hosts.toolbar.querySelectorAll('[data-gp-view]');
views.find(b => b.getAttribute('data-gp-view') === 'source').fire('click');
assert(!canvasHtml().includes('ab-gameplay-strip') && canvasHtml().includes('ab-decl-text'));
assert.strictEqual(views.find(b => b.getAttribute('data-gp-view') === 'source').getAttribute('aria-pressed'), 'true');
views.find(b => b.getAttribute('data-gp-view') === 'overview').fire('click');
assert(canvasHtml().includes('ab-gameplay-strip'));

// The drawer: key stats with sources and links, derived values, the parent chain, lists, the override.
let d = drawer();
html = d.insp.innerHTML;
assert(html.includes('<h3>Key stats</h3>'));
assert(html.includes('<dt>Fire interval (ms)</dt><dd>900<span class="ab-gameplay-from" title="weapon/base">from base</span></dd>'));
assert(html.includes('data-ab-jump="ammo" data-ab-path="ammo/shells"'), 'drawer links use the page\'s jump handler');
assert(html.includes('Through its references') && html.includes('<dt>Damage</dt><dd>5 - 10'));
assert(html.includes('<div class="ab-gameplay-sub">Inherits</div><button type="button" class="ab-gameplay-link" data-ab-jump="weapon" data-ab-path="weapon/base"'));
assert(html.includes('<h3>Ammo clips (2)</h3>') && html.includes('<th scope="col">Clip type</th>'));
assert(html.includes('<td>ammo/absent</td>'));
assert(html.includes('<code class="ab-gameplay-path">native/generated/decls/weapon/weapon/shotgun.decl</code>'));
assert(!/[^\x00-\x7f]/.test(html), 'drawer markup is ASCII');
d.insp.querySelector('[data-gp="scaffold"]').fire('click');
const scaffold = copied.pop();
assert(scaffold.startsWith('// Save as native/generated/decls/weapon/weapon/shotgun.decl in your mod folder.\n// Edit the values'));
assert(scaffold.endsWith(WEAPON_TEXT), 'the scaffold carries the whole declaration');
ui.override.fire('click');
assert.strictEqual(copied.pop(), scaffold, 'the toolbar copies the same scaffold');
const nonTileCopy = wb.copyItems();
assert(Array.isArray(nonTileCopy) && nonTileCopy[0].label === 'Copy path' && nonTileCopy[0].text === 'weapon/shotgun', 'non-tiles offer Copy path in footer copy menu');
assert(nonTileCopy.some(c => c.label === 'Copy mod override' && c.text === scaffold), 'non-tiles offer Copy mod override in footer copy menu');
const rel = JSON.parse(JSON.stringify(wb.related()));
assert.deepStrictEqual(rel, [
  {type: 'weapon', path: 'weapon/base', label: 'Inherits weapon/base'},
  {type: 'ammo', path: 'ammo/shells', label: 'ammo/shells'},
  {type: 'icon', path: 'reticle/shotgun', label: 'reticle/shotgun'}
], 'related links: the parent first, then each asset once');

// ---- a failed analysis keeps the text; a failed read says so ----
select('damage', 'damage/x', 30);
reply('inspect', false, null, 'This asset is not in the game\'s files.');
assert(canvasHtml().includes('Key values are not available: This asset is not in the game&#39;s files.')
  || canvasHtml().includes('Key values are not available: This asset is not in the game\'s files.'));
reply('declText', false, null, 'This asset is not in the game\'s files.');
assert(canvasHtml().includes('<strong>No text view</strong>'));
d = drawer();
assert(d.insp.innerHTML.includes('not in the game') && d.insp.innerHTML.includes('data-gp="scaffold" disabled'));
assert.deepStrictEqual(JSON.parse(JSON.stringify(wb.related())), []);
select('damage', 'damage/bin', 30);
reply('declText', true, {binary: true, bytes: 4});
assert(canvasHtml().includes('<strong>Binary resource</strong>'));
reply('inspect', true, {
  type: 'damage', family: 'damage', dialect: 'binary', binary: true, stats: [], derived: [], lists: [], related: [],
  binaryInfo: {bytes: 16, magic: 'idBinaryModel (BMDC)', magicHex: '42 4d 44 43 00 00 00 01', nulCount: 3,
    strings: ['BMDC', 'fx/shotgun_muzzle'], stringsTruncated: false, hexBytesShown: 16, hexTruncated: false,
    hexPreview: '0000: 42 4d 44 43 00 00 00 01 |BMDC....|'}
});
assert(canvasHtml().includes('idBinaryModel (BMDC)') && canvasHtml().includes('fx/shotgun_muzzle') && canvasHtml().includes('0000: 42 4d 44 43'));
d = drawer();
assert(d.insp.innerHTML.includes('<h3>Binary summary</h3>') && d.insp.innerHTML.includes('idBinaryModel (BMDC)'));

// ---- a table: the curve, its flags, the pulse, the crosshair, the source ----
const TABLE_TEXT = '{ clamp snap min 0 max 1 left 0 right 1 {0:0, 0.5:1, 1:0.25} }';
select('table', 'tables/pulse', 40);
tools = hosts.toolbar.innerHTML;
assert(tools.includes('data-gp="play" aria-pressed="false" disabled') && tools.includes('View source'));
assert(!tools.includes('data-gp="q"'), 'tables have no decl search');
assert.strictEqual(headers[headers.length - 1].title, 'Curve table');
reply('declText', true, {text: TABLE_TEXT, source: 'campaign'});
assert(canvasHtml().includes('Reading the curve...'), 'the plot waits for the analysis, not the text');
texts.length = 0;
frames.length = 0;
reply('inspect', true, {type: 'table', lines: 1, overridePath: 'native/generated/decls/table/tables/pulse.decl', dialect: 'table',
  table: {form: 'keyed', clamp: true, snap: true, spline: false, min: 0, max: 1, left: 0, right: 1, count: 3, vmin: 0, vmax: 1,
    truncated: false, times: [0, 0.5, 1], values: [0, 1, 0.25]}});
html = canvasHtml();
assert(html.includes('<canvas class="ab-gameplay-plot" data-gp="plot" tabindex="0" role="img" aria-label="Curve of 3 points, values from 0 to 1.'));
assert(html.includes('Snap draws steps.'));
tools = hosts.toolbar.innerHTML;
const flags = hosts.toolbar.querySelector('[data-gp="flags"]').innerHTML;
assert(flags.includes('data-on="true" title="Snap: ') && flags.includes('>Snap on</span>') && flags.includes('>Clamp on</span>') && flags.includes('>Spline off</span>'));
const play = hosts.toolbar.querySelector('[data-gp="play"]');
assert.strictEqual(play.disabled, false);
assert.strictEqual(play.getAttribute('aria-pressed'), 'true', 'the pulse plays without a reduced-motion preference');
assert.strictEqual(hosts.toolbar.querySelector('[data-gp="playLabel"]').textContent, 'Pause');
assert(frames.length >= 1, 'the pulse animates on frames');
assert(texts.includes('1') && texts.includes('0'), 'the plot labels the highest and lowest values');
frames.shift()();
const plot = hosts.canvas.querySelector('[data-gp="plot"]');
plot.fire('keydown', {key: 'ArrowRight'});
assert.strictEqual(hosts.canvas.querySelector('[data-gp="readout"]').textContent, 'Time 0, value 0');
plot.fire('keydown', {key: 'End'});
assert.strictEqual(hosts.canvas.querySelector('[data-gp="readout"]').textContent, 'Time 1, value 0.25');
play.fire('click');
assert.strictEqual(play.getAttribute('aria-pressed'), 'false');
assert.strictEqual(hosts.toolbar.querySelector('[data-gp="playLabel"]').textContent, 'Play');
texts.length = 0;
plot.fire('mousemove', {clientX: 54 + 166});   // the middle of the plot area: t 0.5 (left margin 54, width 332)
assert.strictEqual(hosts.canvas.querySelector('[data-gp="readout"]').textContent, 'Time 0.5, value 1');
assert(texts.includes('(0.5, 1)'), 'the crosshair labels its reading');
hosts.toolbar.querySelector('[data-gp="source"]').fire('click');
assert(canvasHtml().includes('ab-decl-text') && !canvasHtml().includes('<canvas'));
assert.strictEqual(play.disabled, true, 'the pulse needs the plot');
hosts.toolbar.querySelector('[data-gp="source"]').fire('click');
assert(canvasHtml().includes('<canvas'));
d = drawer();
assert(d.insp.innerHTML.includes('<h3>Curve</h3>') && d.insp.innerHTML.includes('<dt>Stated right</dt><dd>1</dd>')
  && d.insp.innerHTML.includes('<dt>Flags</dt><dd>snap, clamp</dd>'));
assert.strictEqual(headers[headers.length - 1].badge, 'Campaign');
wb.resize();
// An empty table says so.
select('table', 'tables/empty', 40);
reply('inspect', true, {type: 'table', table: {form: 'empty', count: 0, values: [], vmin: 0, vmax: 0}});
assert(canvasHtml().includes('This table stores no points.'));
assert.strictEqual(hosts.toolbar.querySelector('[data-gp="play"]').disabled, true);

// ---- an editor tile: ID, picture, property IDs, footer ----
const SNAP_DATA = {
  type: 'snapEditorEntityDef', family: 'snapDef', overridePath: 'native/generated/decls/snapeditorentitydef/doors/cap.decl',
  inherit: {name: 'doors/cap_base', found: true, type: 'snapDef', path: 'doors/cap_base'}, chain: ['doors/cap_base'],
  stats: [
    {label: 'Entity', key: 'edit/entityDef', value: 'ent/cap', ref: {type: 'entityDef', path: 'ent/cap'}},
    {label: 'Tile image', key: 'edit/previewImage', value: 'textures/cap_icon', ref: {type: 'material', path: 'textures/cap_icon'}}
  ],
  derived: [{label: 'Entity class', key: 'class', value: 'idSnapMapCapEntity', from: 'ent/cap'}],
  lists: [], related: [{type: 'entityDef', path: 'ent/cap', key: 'edit/entityDef'}],
  sheets: [{id: 'native/locked', properties: ['locked', 'speed']}, {id: 'native/color', properties: ['color']}]
};
select('snapDef', 'doors/cap', 7);
const tileDecl = posted.find(m => m.op === 'declText');
tools = hosts.toolbar.innerHTML;
assert(tools.includes('Tile &amp; IDs') && tools.includes('>Source</button>') && tools.includes('Copy mod override') && !tools.includes('data-gp="q"'));
assert.strictEqual(headers[headers.length - 1].title, 'Editor tile');
reply('inspect', true, SNAP_DATA);
html = canvasHtml();
assert(html.includes('<span class="ab-gameplay-pill-k">Editor tile ID</span><button type="button" class="ab-gameplay-id" data-gp-copy="doors/cap"'));
assert(html.includes('data-gp-copy="native/locked" title="Copy page ID"') && html.includes('data-gp-copy="speed" title="Copy property ID"'));
assert(html.includes('2 pages. Click an ID to copy it.'));
assert(!html.includes('data-gp-path="textures/cap_icon"'), 'the tile picture is shown, not chipped');
assert(html.includes('Loading...'));
const prev = posted.find(m => m.cmd === 'requestPreview');
assert.deepStrictEqual(JSON.parse(JSON.stringify(prev)), {cmd: 'requestPreview', name: 'textures/cap_icon', assetKind: 0});
hosts.canvas.querySelector('[data-gp="root"]').fire('click', {target: target({'data-gp-copy': 'native/locked'})});
assert.strictEqual(copied.pop(), 'native/locked');
const filter = hosts.canvas.querySelector('[data-gp="idq"]');
filter.value = 'COL';
filter.fire('input');
const rows = hosts.canvas.querySelector('[data-gp="idrows"]').innerHTML;
assert(rows.includes('native/color') && !rows.includes('native/locked'), 'the filter keeps matching pages');
filter.value = 'speed';
filter.fire('input');
assert(hosts.canvas.querySelector('[data-gp="idrows"]').innerHTML.includes('>speed<')
  && !hosts.canvas.querySelector('[data-gp="idrows"]').innerHTML.includes('>locked<'), 'a property filter keeps only matching properties');
filter.value = 'zzz';
filter.fire('input');
assert(hosts.canvas.querySelector('[data-gp="idrows"]').innerHTML.includes('No IDs match.'));
// The picture: another asset's preview is ignored; ours polls, then paints.
wb.dispatch({kind: 'previewRequested', name: 'other', ok: true});
assert.strictEqual(timers.length, 0);
wb.dispatch({kind: 'previewRequested', name: 'textures/cap_icon', ok: true});
posted.length = 0;
flushTimersOnce();
assert(posted.some(m => m.cmd === 'getPreview' && m.name === 'textures/cap_icon'));
wb.dispatch({kind: 'previewImage', name: 'textures/cap_icon', ok: true, uri: 'data:image/png;base64,AAAA'});
assert(hosts.canvas.querySelector('[data-gp="tileimg"]').innerHTML.includes('<img class="ab-gameplay-tileimg" src="data:image/png;base64,AAAA"'));
timers = [];
d = drawer();
const tileCopy = wb.copyItems();
assert(Array.isArray(tileCopy) && tileCopy[0].label === 'Copy editor ID' && tileCopy[0].text === 'doors/cap' && tileCopy[0].title === 'Copy the editor tile ID', 'snapDef offers Copy editor ID');
assert(d.insp.innerHTML.includes('<dt>Entity</dt><dd><button type="button" class="ab-gameplay-link" data-ab-jump="entityDef" data-ab-path="ent/cap"'));
hosts.toolbar.querySelectorAll('[data-gp-view]').find(b => b.getAttribute('data-gp-view') === 'source').fire('click');
assert(canvasHtml().includes('Reading the declaration...'));
wb.dispatch({kind: 'assetResult', id: tileDecl.id, op: 'declText', ok: true, data: {text: '{ inherit = "doors/cap_base"; }'}});
assert(canvasHtml().includes('ab-decl-text'));
// A tile with no sheets, and one with no picture; the Source view choice persists across tiles until changed back.
select('snapDef', 'doors/bare', 7);
reply('inspect', true, {type: 'snapEditorEntityDef', stats: [], sheets: [], sheetsNote: 'This tile has no property sheets.'});
assert(hosts.toolbar.innerHTML.includes('data-gp-view="source" aria-pressed="true"'), 'Source view persists across tiles');
hosts.toolbar.querySelectorAll('[data-gp-view]').find(b => b.getAttribute('data-gp-view') === 'tile').fire('click');
assert(canvasHtml().includes('No property sheets.') && canvasHtml().includes('This tile has no property sheets.'));
assert(canvasHtml().includes('No picture') && !posted.some(m => m.cmd === 'requestPreview'));

function flushTimersOnce() { const run = timers; timers = []; run.forEach(t => t.fn()); }

// ---- unmount: frames stop, timers clear, late replies are dropped ----
select('table', 'tables/late', 40);
const late = posted.find(m => m.op === 'inspect');
reply('inspect', true, {type: 'table', table: {form: 'plain', count: 2, values: [0, 1], vmin: 0, vmax: 1}});
assert(canvasHtml().includes('The points are evenly spaced.'));
const before = cancelled;
wb.show(null, '<p>Pick an asset</p>');
assert(cancelled > before, 'the pulse stops on unmount');
assert.strictEqual(canvasHtml(), '<p>Pick an asset</p>');
wb.dispatch({kind: 'assetResult', id: late.id, op: 'inspect', ok: true, data: {}});
wb.dispatch({kind: 'previewImage', name: 'x', ok: true, uri: 'u'});
assert.strictEqual(canvasHtml(), '<p>Pick an asset</p>');

// Nothing the stage did raised an error the controller caught.
assert.deepStrictEqual(errors, [], errors.join('\n'));
// The stage file is pure ASCII.
assert(!/[^\x00-\x7f]/.test(fs.readFileSync(path.join(WEBVIEW, 'asset_stage_gameplay.js'), 'utf8')));
console.log('asset_stage_gameplay_test: OK');
