/* Asset Explorer contract. Run with node tests/asset_explorer_test.js.
 * The host records requests and replays input through the same capture order as Studio. */
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const pageKeys = require('../src/ui/webview/page_keys.js');

let now = 0, next = 0;
const frames = new Map(), timers = new Map();
function schedule(queue, fn) { queue.set(++next, fn); return next; }
function tick(queue, dt = 16) {
  now += dt;
  const work = [...queue.values()];
  queue.clear();
  for (const fn of work) fn(now);
}

class Element {
  constructor(tag) {
    this.tagName = tag.toUpperCase();
    this.children = [];
    this.attributes = {};
    this.style = {};
    this.dataset = {};
    this.className = '';
    this.listeners = {};
    this.classList = {
      add: cls => { if (!this.has(cls)) this.className += ' ' + cls; },
      remove: cls => { this.className = this.className.split(' ').filter(v => v !== cls).join(' '); },
      toggle: (cls, enabled) => enabled ? this.classList.add(cls) : this.classList.remove(cls)
    };
  }
  has(cls) { return this.className.split(' ').includes(cls); }
  append(...children) {
    for (const item of children) {
      if (typeof item === 'string') { this.textContent = (this.textContent || '') + item; continue; }
      item.remove();
      item.parentNode = this;
      this.children.push(item);
    }
  }
  remove() {
    if (this.parentNode) this.parentNode.children.splice(this.parentNode.children.indexOf(this), 1);
    this.parentNode = null;
  }
  insertBefore(child, existing) {
    child.remove();
    this.children.splice(this.children.indexOf(existing), 0, child);
    child.parentNode = this;
  }
  replaceWith(child) { this.parentNode.insertBefore(child, this); this.remove(); }
  replaceChildren(...items) { for (const old of this.children.slice()) old.remove(); this.textContent = ''; this.append(...items); }
  setAttribute(k, v) { this.attributes[k] = String(v); }
  removeAttribute(k) { delete this.attributes[k]; }
  getAttribute(k) { return this.attributes[k] || null; }
  getBoundingClientRect() { return {left: 30, top: 20, width: 800, height: 400}; }
  get firstChild() { return this.children[0]; }
  get lastElementChild() { return this.children.at(-1); }
  get previousElementSibling() { return this.parentNode.children[this.parentNode.children.indexOf(this) - 1]; }
  contains(el) { return el === this || this.children.some(n => n.contains(el)); }
  all() { return this.children.flatMap(n => [n, ...n.all()]); }
  querySelectorAll(selector) {
    return this.all().filter(n => selector[0] === '.' ? n.has(selector.slice(1)) :
      selector === '[aria-checked="true"]' ? n.attributes['aria-checked'] === 'true' : n.tagName === selector.toUpperCase());
  }
  querySelector(s) { return this.querySelectorAll(s)[0]; }
  focus() { doc.activeElement = this; }
  setPointerCapture(id) { this.capture = id; }
  hasPointerCapture(id) { return id === this.capture; }
  releasePointerCapture() { this.capture = null; }
  addEventListener(type, fn, options = {}) {
    (this.listeners[type] ||= []).push({fn, options});
  }
  fire(type, args = {}) {
    const e = {type, target: this, button: 0, pointerId: 1, clientX: 430, clientY: 220,
      stopPropagation() { this.stop = true; }, preventDefault() { this.defaultPrevented = true; }, ...args};
    const route = [];
    for (let n = this; n; n = n.parentNode) route.push(n);
    for (const capture of [true, false]) {
      for (const n of route.reverse()) {
        for (const {fn, options} of n.listeners[type] || []) {
          if (!options.signal?.aborted && !!options.capture === capture) fn(e);
        }
        if (e.stop) return e;
      }
    }
    return e;
  }
}
class Option extends Element {
  constructor(text, value) { super('option'); this.textContent = text; this.value = value; }
}

const win = new Element('window'), doc = new Element('document');
win.append(doc);
doc.body = new Element('body');
doc.append(doc.body);
doc.createElement = tag => new Element(tag);
doc.createElementNS = (ns, tag) => new Element(tag);
doc.createComment = () => new Element('comment');
const dialogs = pageKeys.createDialogs(doc);
doc.addEventListener('keydown', dialogs.onKeyDown);
const sandbox = {window: win, document: doc, dialogs, pageKeys, Option, AbortController, performance:{now:() => now},
  requestAnimationFrame: fn => schedule(frames, fn), cancelAnimationFrame: id => frames.delete(id),
  setTimeout: fn => schedule(timers, fn), clearTimeout: id => timers.delete(id)};
vm.runInNewContext(fs.readFileSync(path.join(__dirname, '../src/ui/webview/asset_explorer.js'), 'utf8'), sandbox);
const parent = new Element('div'), host = new Element('div'), canvas = new Element('canvas'), launch = new Element('button');
doc.body.append(parent);
parent.append(host, launch);
host.append(canvas);
canvas.setAttribute('aria-label', 'Inline model');
let originalControl = 0;
canvas.addEventListener('pointerdown', () => originalControl++);
const key = (key, target = canvas, extra = {}) => target.fire('keydown', {key, ...extra});
function click(extra) { canvas.fire('pointerdown', extra); canvas.fire('pointerup', extra); }
function press(label) {
  const button = doc.all().find(n => n.tagName === 'BUTTON' &&
    (n.textContent === label || n.attributes['aria-label'] === label) && !n.disabled);
  assert.ok(button, 'Missing ' + label);
  button.onclick({});
}
let state, openReply, saveReply, blocked = false, floor = true, revision = 1, source = 'one';
const requests = [], outputs = [];
let painted = 0, uploaded = 0, deferPreview = false, token = 10;
const previews = [];
const adapter = {
  host, canvas, name: 'level', world: true, title: 'Level',
  getView: () => ({eye: [-100, 0, 50], dir: [1, 0, 0], fov: Math.PI / 2, distance: 100}),
  setView: p => { state = p; }, invalidate() {}, canPlace: () => blocked ? 'Open a map.' : '',
  highlight(hit) { uploaded = painted = hit?.token || 0; return true; },
  paintedTarget: () => painted, uploadedTarget: () => uploaded,
  request(cmd, cb) {
    requests.push(cmd);
    if (cmd.op === 'open') {
      const reply = {source, mins: [-200, -200, -200], maxs: [200, 200, 200], triangles: 5000, revision};
      if (source === 'interior') Object.assign(reply, {floor: [60, 42, 2], forward: [0, 1, 0]});
      if (openReply === 'defer') openReply = () => cb(reply);
      else cb(reply);
    } else if (cmd.op === 'hit') {
      cb(cmd.dir[2] > 0 || !floor ? {hit: false} :
        {hit: true, point: [0, 0, 0], normal: [0, 0, 1], distance: 5, material: 'props/test'});
    } else if (cmd.op === 'preview') {
      const reply = {hit:true, count:33, vertices:99, token:++token, revision, parts:2,
        distance:5, material:'props/test'};
      if (deferPreview) previews.push(() => cb(reply));
      else cb(reply);
    } else if (cmd.op === 'select' || cmd.op === 'edit') {
      const added = cmd.op === 'select' && cmd.combine === 'toggle';
      cb({hit: true, revision: ++revision, count: cmd.cmd === 'clear' ? 0 : added ? 66 : 33, parts: added ? 3 : 2,
        mins: [-1, -1, -1], maxs: [1, 1, 1], materials: ['props/test'], undo: true, redo:true});
    }
  },
  output(cmd, cb) { outputs.push(cmd); saveReply = cb; }
};
const explorer = win.AssetExplorer.create(adapter);

// Default open starts in whole-level Orbit mode with Place in map inside the Inspect footer.
explorer.open();
assert.equal(state.fly, false, 'world explorer opens in Orbit mode by default');
assert(!doc.querySelector('.ae-header').querySelector('.ab-split'), 'Place in map is not in the top header');
assert(doc.querySelector('.ae-drawer').querySelector('.ae-drawer-foot').querySelector('.ab-split-main'), 'Place in map lives in the Inspect footer');
explorer.close();
requests.length = 0;

launch.focus();
explorer.open(true);
const session = explorer.session();
assert.equal(state.eye[2], 83);
assert.ok(state.fly && !state.isolated);
assert.equal(requests.length, 3);
assert.equal(outputs.length, 0);
assert.equal(doc.activeElement, canvas);
assert.equal(host.parentNode.has('ae-viewport'), true);
const drawer = () => doc.querySelector('.ae-drawer');
assert(drawer().hidden);
assert(!doc.querySelector('.ae-strip') && !doc.querySelector('.ae-target') && !doc.querySelector('.ae-prompt'));
assert(doc.querySelector('.ab-split-main').disabled);
// Keyboard movement also works when browser capture is unavailable.
key('w');
key('d');
tick(frames);
tick(frames, 1000);
assert.ok(Math.abs(Math.hypot(state.eye[0], state.eye[1], state.eye[2] - 83) - 9) < 0.0001);
const moved = state;
win.fire('blur');
tick(frames);
assert.equal(state, moved);
assert.equal(frames.size, 0);
assert.equal(timers.size, 0);
canvas.fire('pointerdown', {button: 2});
canvas.fire('pointermove', {clientX: 490});
canvas.fire('pointerup', {button: 2});
assert.notDeepEqual(state.dir, moved.dir);
assert(requests.slice(3).every(r => r.op === 'preview'));
assert.equal(originalControl, 0);
press('Fly');
click({shiftKey: true});
assert.equal(requests.at(-1).op, 'preview');
const firstTarget = requests.at(-1), clickedToken = token;
tick(frames);
assert.equal(requests.at(-1).token, clickedToken);
assert.equal(firstTarget.mode, 'object');
assert.equal(requests.at(-1).combine, 'replace', 'the first selection starts a mesh');
assert.equal(firstTarget.distance, undefined, 'flight has no artificial reach limit');
assert.equal(requests.at(-1).op, 'select');
assert.equal(requests.at(-1).session, session);
assert.equal(requests.at(-1).revision, 1);
assert.deepEqual(requests.at(-1).dir, state.dir);
assert.equal(outputs.length, 0);
const before = state;
assert(drawer().hidden);
key('w');
tick(frames);
tick(frames);
assert.notDeepEqual(state.eye, before.eye, 'selecting keeps movement active');
win.fire('keyup', {key:'w'});
tick(frames);
key('z', canvas, {ctrlKey:true});
assert.equal(requests.at(-1).cmd, 'undo');
key('z', canvas, {ctrlKey:true, shiftKey:true});
assert.equal(requests.at(-1).cmd, 'redo');
key('y', canvas, {ctrlKey:true});
assert.equal(requests.at(-1).cmd, 'redo');
key(']');
tick(frames);
assert.equal(requests.at(-1).scale, 1);
click({ctrlKey:true});
assert.equal(requests.at(-1).scale, 1);
assert.equal(requests.at(-1).combine, 'toggle');
key('[');
canvas.fire('wheel', {deltaY:100, altKey:true});
tick(frames);
assert.equal(requests.at(-1).scale, -1);
key('0');
tick(frames);
assert.equal(requests.at(-1).scale, 0);
for (const [keyName, mode] of [['2','connected'],['3','triangle'],['1','object']]) {
  key(keyName);
  tick(frames);
  assert.equal(requests.at(-1).mode, mode);
  const shown = painted;
  click({metaKey:true});
  assert.equal(requests.at(-1).combine, 'toggle');
  assert.equal(requests.at(-1).token, shown);
  assert.equal(requests.at(-1).mode, mode);
  tick(frames);
  click({altKey:true});
  assert.equal(requests.at(-1).combine, 'remove');
  tick(frames);
  click({shiftKey:true});
  assert.equal(requests.at(-1).combine, 'toggle');
  tick(frames);
  click();
  assert.equal(requests.at(-1).combine, 'replace');
  assert(!drawer().hidden, 'plain click opens Inspect and frees the cursor');
  assert.match(drawer().querySelector('.ae-meta').textContent, /33 triangles \/ 2 parts/);
  const countBeforeResume = requests.length;
  click();
  assert(!drawer().hidden, 'clicking the viewport keeps Inspect open while resuming flight');
  assert.equal(requests.length, countBeforeResume);
  tick(frames);
  click({shiftKey:true});
  assert.equal(requests.at(-1).combine, 'toggle');
  assert(!drawer().hidden, 'Shift-click in flight keeps Inspect open');
  assert.match(drawer().querySelector('.ae-meta').textContent, /66 triangles \/ 3 parts/, 'live stats update while flying');
  key('x');
  assert(drawer().hidden, 'X closes Inspect without interrupting flight');
}
const last = [...state.eye];
assert(key('Tab').defaultPrevented);
assert(!state.fly && state.distance > 500 && state.dir[2] < -0.5);
key('Tab');
assert(state.fly);
assert.deepEqual([...state.eye], last);
key('i');
assert.ok(state.isolated && !state.fly);
key('x');
assert(!drawer().hidden);
assert.match(doc.querySelector('.ae-size').textContent, /One mesh/);
key('Tab', doc.querySelector('input'));
assert(state.isolated);
key('Escape');
assert(state.isolated && drawer().hidden);
key('Escape');
assert(!state.isolated && state.fly);
key('h');
assert.equal(requests.at(-1).cmd, 'hide');
key('x');
press('Surface');
assert(doc.querySelector('.ae-modal').has('ae-resume'), 'free-cursor flight marks the viewport ready to resume');
const freeCursorReqs = requests.length;
canvas.fire('pointermove');
tick(frames);
assert.equal(requests.length, freeCursorReqs, 'free-cursor flight does not hover-highlight world objects');
assert.equal(painted, 0);
assert(!drawer().hidden);
// Clicking back on the 3D viewport while Inspect is open keeps Inspect open and resumes flight immediately.
const beforeResumeEye = [...state.eye];
click();
assert(!doc.querySelector('.ae-modal').has('ae-resume'));
assert(!drawer().hidden);
tick(frames);
assert.equal(requests.at(-1).op, 'preview', 'recapturing the viewport resumes aiming without triggering an unintended pick');
assert.equal(requests.at(-1).mode, 'connected');
key('w');
tick(frames);
tick(frames);
assert.notDeepEqual(state.eye, beforeResumeEye, 'flight resumes immediately after clicking the viewport');
win.fire('keyup', {key:'w'});
tick(frames);
key('Escape');
assert(!drawer().hidden, 'first Escape releases flight capture while keeping Inspect open');
assert(doc.querySelector('.ae-modal').has('ae-resume'));
const pausedCount = requests.length;
key('w');
tick(frames);
assert.equal(requests.length, pausedCount, 'WASD does not move once flight capture is released');
key('Escape');
assert(drawer().hidden, 'second Escape closes Inspect');
key('Escape');
canvas.fire('pointermove');
tick(frames);
assert.equal(requests.length, pausedCount, 'hovering in free-cursor flight stays quiet after resetting pick mode');
click();
tick(frames);
assert.equal(requests.at(-1).mode, 'object');
key('Escape');
assert(drawer().hidden);
blocked = true;
explorer.refresh();
assert.equal(doc.querySelector('.ab-split-main').disabled, true);
blocked = false;
explorer.refresh();
press('Place in map');
assert.equal(outputs.length, 1);
assert.equal(outputs[0].session, session);
assert.equal(outputs[0].revision, revision);
assert.equal(outputs[0].destination, 'managed');
saveReply(null, 'Open a map.');
assert.equal(explorer.active(), true);
press('Choose output');
press('Export BMODEL');
doc.querySelector('.ab-split-main').onclick();
assert.equal(outputs.at(-1).op, 'bmodel');
saveReply({cancelled: true});
press('Choose output');
press('Create Toybox entry');
doc.querySelector('.ab-split-main').onclick();
assert.equal(outputs.at(-1).op, 'toybox');
saveReply({path: '\\\\?\\C:\\props\\sample.bmodel'});
assert.equal(doc.querySelector('.ae-message').textContent,
  'Toybox entry saved. C:\\props\\sample.bmodel');
// Only an explicit destination request scans the library. Late results never reopen the menu.
const mods = [{id:'managed', name:'Extracted Assets'}, {id:'gear1234', name:'Machinery'}];
key('x');
const modPicker = () => doc.querySelector('.ae-destination');
modPicker().onclick();
assert.equal(outputs.at(-1).op, 'destinations');
key('Escape');
saveReply({destinations:mods});
assert(!doc.querySelector('.ae-menu'));
modPicker().onclick();
saveReply({destinations:mods});
press('Machinery');
assert.equal(modPicker().title, 'Machinery');
doc.querySelector('.ab-split-main').onclick();
assert.equal(outputs.at(-1).destination, 'gear1234');
saveReply({salt:'gear1234', modName:'Machinery', path:'tile.json'});
press('Choose output');
press('Place in map');
press('Place in map');
assert.equal(outputs.at(-1).destination, 'gear1234');
saveReply(null, 'Open a map.');
modPicker().onclick();
saveReply({destinations:mods});
press('Create new mod...');
assert.ok(doc.querySelector('.ab-split-main').disabled);
const title = doc.querySelector('.ae-new-mod');
title.value = '../another';
title.oninput();
assert.ok(doc.querySelector('.ab-split-main').disabled);
title.value = '  Claws  ';
title.oninput();
press('Place in map');
assert.equal(outputs.at(-1).newMod, 'Claws');
assert.equal(outputs.at(-1).destination, 'new');
saveReply({salt:'claw1234', modName:'Claws', createdMod:true}, 'Saved the prop but pickup failed.');
assert.equal(modPicker().title, 'Claws');
press('Choose output');
press('Save to mod');
doc.querySelector('.ab-split-main').onclick();
assert.equal(outputs.at(-1).destination, 'claw1234');
assert.equal(outputs.at(-1).newMod, undefined);
saveReply({salt:'claw1234', modName:'Claws', reused:true});
assert.match(doc.querySelector('.ae-message').textContent, /Reused .* in Claws/);
doc.querySelector('.ab-split-main').onclick();
saveReply({salt:'claw1234', modName:'Claws', reused:false});
assert.match(doc.querySelector('.ae-message').textContent, /Saved .* in Claws/);
press('Choose output');
press('Export GLB');
doc.querySelector('.ab-split-main').onclick();
assert.equal(outputs.at(-1).destination, undefined);
saveReply({path: '\\\\?\\UNC\\host\\share\\demo.glb'});
assert.equal(doc.querySelector('.ae-message').textContent, 'Saved \\\\host\\share\\demo.glb');
key('Escape');
assert(drawer().hidden);
key('Escape');
assert.equal(requests.at(-1).cmd, 'clear');
assert.equal(explorer.active(), true);
key('Escape');
assert.equal(explorer.active(), false);
assert.equal(doc.activeElement, launch);
assert.equal(canvas.getAttribute('aria-label'), 'Inline model');
assert.equal(host.parentNode, parent);
assert.equal(requests.at(-1).op, 'close');
assert.equal(requests.at(-1).session, session);
assert.equal(state, null);
assert.equal(frames.size, 0);
assert.equal(timers.size, 0);
click();
assert.equal(originalControl, 1);

// A late world load cannot steal focus, change the camera or resurrect a closed view.
openReply = 'defer';
explorer.open(true);
explorer.close();
source = 'two';
floor = false;
explorer.open(true);
assert.ok(explorer.session() > session);
assert.equal(state.fly, false);
openReply();
assert.equal(state.fly, false);
key('Escape');
assert.equal(explorer.active(), true);
const at = requests.length;
canvas.fire('pointerdown');
canvas.fire('pointermove', {clientX: 600});
canvas.fire('pointerup', {clientX: 600});
tick(timers);
assert.equal(requests.length, at);
click({clientX: 630, clientY: 120});
tick(timers);
tick(frames);
const ray = requests.at(-1).dir;
assert.ok(ray[2] > state.dir[2] && Math.abs(Math.hypot(...ray) - 1) < 1e-9);
click({shiftKey:true});
tick(timers);
tick(frames);
assert.equal(requests.at(-1).mode, 'object');
assert.equal(requests.at(-1).combine, 'toggle');
canvas.fire('pointermove');
tick(frames);
const orbitTarget = painted;
assert.ok(orbitTarget);
click();
tick(timers);
assert.equal(requests.at(-1).op, 'select');
assert.equal(requests.at(-1).token, orbitTarget);
assert(!drawer().hidden);
const orbitPicked = revision;
floor = true;
click();
click();
canvas.fire('dblclick');
tick(timers);
tick(frames);
assert.equal(revision, orbitPicked);
assert(state.fly);
assert(!drawer().hidden, 'diving into flight preserves an open Inspect panel');
key('Tab');
canvas.fire('pointermove');
key('f');
assert(state.fly);
assert(!drawer().hidden);
assert.equal(modPicker().title, 'Claws');
press('Place in map');
assert.equal(outputs.at(-1).destination, 'claw1234');
saveReply({model: 'mods/example/test.bmodel'});
assert.equal(explorer.active(), false);

// A native floor overrides the skybox center. Home returns to the overview without discarding flight.
source = 'interior';
const opened = requests.length;
explorer.open(true);
assert.equal(requests.length, opened + 1);
assert.deepEqual([...state.eye], [60, 42, 85]);
assert.ok(state.dir[1] > 0.99);
key('Home');
assert(state.fly);
key('Tab');
tick(frames);
assert.equal(state.fly, false);
key('Tab');
assert.equal(state.fly, true);
assert.deepEqual([...state.eye], [60, 42, 85]);
key('w');
tick(frames);
tick(frames);
const position = [...state.eye];
assert.ok(position[1] > 42);
key('Escape');
assert.equal(explorer.active(), true);
key('Escape');
assert.equal(explorer.active(), false);
assert.equal(frames.size, 0);
assert.equal(timers.size, 0);
explorer.open(true);
assert.deepEqual([...state.eye], position);
press('View settings');
press('Return to entry');
assert.deepEqual([...state.eye], [60, 42, 85]);
explorer.destroy();
explorer.open(false);
assert.equal(explorer.active(), false);

const ordinary = win.AssetExplorer.create({...adapter, world: false});
const count = requests.length;
ordinary.open(false);
click();
assert.equal(originalControl, 2);
key('Escape');
assert.equal(ordinary.active(), false);
assert.equal(requests.length, count);
assert.equal(dialogs.count(), 0);

// Embedded hosts can provide relative deltas when the browser refuses lock.
const reads = [];
const relative = win.AssetExplorer.create({...adapter, relativeLook(first, cb) { reads.push({first, cb}); }});
relative.open(true);

assert.equal(reads.length, 1);
assert.equal(reads[0].first, true);
reads.shift().cb(true, 0, 0);
const dir = state.dir.slice();
canvas.fire('mousemove', {movementX:10});
canvas.fire('mousemove', {movementX:10});
assert.equal(reads.length, 1);
reads.shift().cb(true, 20, 0);
assert.notDeepEqual(state.dir, dir);
assert.equal(reads.length, 1);
const seen = state.dir.slice();
win.fire('blur');
reads.shift().cb(true, 120, 0);
assert.deepEqual(state.dir, seen);
canvas.fire('mousemove', {movementX:80});
assert.equal(reads.length, 0);
relative.destroy();
assert.equal(timers.size, 0);

// Coalesce motion behind one in-flight worker request, including a click
// made while a replacement proposal is still coming from the worker.
const quick = win.AssetExplorer.create(adapter);
quick.open(true);
deferPreview = true;
canvas.fire('pointermove', {clientX:415});
canvas.fire('pointermove', {clientX:418});
tick(frames);
assert.equal(previews.length, 1);
assert.equal(requests.at(-1).mode, 'object');
previews.shift()();
const shown = painted;
assert(shown);
canvas.fire('pointermove', {clientX:423});
tick(frames);
assert.equal(requests.at(-1).current, shown);
assert.equal(previews.length, 1);
click({clientX:423});
assert.equal(requests.at(-1).token, shown);
assert(!doc.querySelector('.ae-drawer').hidden);
previews.shift()();
assert.equal(painted, 0, 'late hover does not replace a clicked object');
click({clientX:411});
assert(!doc.querySelector('.ae-drawer').hidden, 'resuming flight keeps Inspect open');
const mark = requests.length;
click({clientX:411});
assert.equal(requests.at(-1).op, 'preview');
win.fire('blur');
previews.shift()();
tick(frames);
assert.equal(requests.length, mark + 1, 'losing focus cancels quick picks');
assert.equal(painted, 0);
quick.destroy();

// A floor can start a selection. A double-click still enters flight without committing it.
deferPreview = false;
const surfaces = win.AssetExplorer.create({...adapter, request(cmd, cb) {
  if (cmd.op !== 'preview') { adapter.request(cmd, cb); return; }
  requests.push(cmd);
  cb({hit:true, surface:true, token:++token, revision, count:200000, vertices:600000, distance:500});
}});
source = 'surfaces';
floor = true;
surfaces.open(false);
canvas.fire('pointermove');
tick(frames);
assert(!doc.querySelector('.ae-target'));
const floorToken = painted;
click();
tick(timers);
assert.equal(requests.at(-1).op, 'select');
assert.equal(requests.at(-1).token, floorToken);
assert.equal(requests.at(-1).combine, 'replace');
canvas.fire('pointermove');
tick(frames);
click({shiftKey:true});
tick(timers);
assert.equal(requests.at(-1).combine, 'toggle');
canvas.fire('pointermove');
tick(frames);
const startingRevision = revision;
click();
click();
canvas.fire('dblclick');
tick(timers);
tick(frames);
assert.equal(revision, startingRevision);
assert.equal(state.fly, true, 'a highlighted floor can still be used for flight');
surfaces.destroy();
assert.equal(frames.size, 0);
assert.equal(timers.size, 0);
console.log('Asset Explorer controls passed');
