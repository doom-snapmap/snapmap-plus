/* Timelines node canvas (src/ui/webview/timeline_canvas.js): snap-grid math, chronological Auto-Layout,
 * wiring, group moves, exact time shifts, undo and redo, and that Save still writes the stock
 * componentTimeLine / encounterComponent shape. Page logic (Save, the list's pending icon) is lifted from
 * the shipped HTML and run against stand-ins. Pure ASCII. */
'use strict';
const fs = require('fs');
const path = require('path');
const { lift, between } = require('./page_fixture');

const ROOT = path.join(__dirname, '..');
const WEB = path.join(ROOT, 'src', 'ui', 'webview');
const tc = require(path.join(WEB, 'timeline_canvas.js'));
const prefabTransform = require(path.join(WEB, 'prefab_transform.js'));
const page = fs.readFileSync(path.join(WEB, 'mockup.html'), 'utf8').replace(/\r\n/g, '\n');
const tlPage = fs.readFileSync(path.join(WEB, 'timelines_editor.js'), 'utf8').replace(/\r\n/g, '\n');
const pfPage = fs.readFileSync(path.join(WEB, 'prefabs_tab.js'), 'utf8').replace(/\r\n/g, '\n');
const css = fs.readFileSync(path.join(WEB, 'studio.css'), 'utf8').replace(/\r\n/g, '\n');
let failures = 0;
function check(ok, message) { if (!ok) { console.error('[FAIL] ' + message); failures++; } }
const clone = v => JSON.parse(JSON.stringify(v));
function ev(time, eventDef, args) { return { time: time, eventDef: eventDef || 'ai/spawn', args: args || [] }; }
function model(tabs, extra) { return Object.assign({ eid: 1, isEncounter: false, name: 'T', tabs: tabs, active: 0 }, extra || {}); }

/* ---- snap grid ---- */
check(tc.GRID === 20, 'the spatial grid is 20 px');
check(tc.snap(0) === 0 && tc.snap(9) === 0 && tc.snap(10) === 20 && tc.snap(29) === 20 && tc.snap(31) === 40 && tc.snap(-31) === -40, 'snap rounds to the nearest 20 px cell');
check(tc.snap(37, 10) === 40, 'snap takes another cell size');
{
  const starts = { a: { x: 40, y: 40 }, b: { x: 340, y: 160 }, c: { x: 37, y: 5 } };
  const snapped = tc.groupDrag(starts, 'a', 53, 26, true, 20);
  check(snapped.a.x === 100 && snapped.a.y === 60, 'the pressed node lands on the grid: ' + JSON.stringify(snapped.a));
  check(snapped.b.x - snapped.a.x === 300 && snapped.b.y - snapped.a.y === 120 && snapped.c.x - snapped.a.x === -3 && snapped.c.y - snapped.a.y === -35,
        'the rest of the group keep their offsets from it');
  const free = tc.groupDrag(starts, 'a', 53, 26, false, 20);
  check(free.a.x === 93 && free.a.y === 66 && free.b.x === 393, 'snap off moves by the exact delta');
}

/* ---- full-precision times ---- */
check(tc.timeText('') === 'Immediate' && tc.timeText(undefined) === 'Immediate' && tc.timeText(null) === 'Immediate', 'no eventTime reads as Immediate');
check(tc.timeText(0) === '0 ms' && tc.timeText('0.001') === '0.001 ms' && tc.timeText(300000) === '300000 ms' && tc.timeText(' 16 ') === '16 ms',
      'times show exactly as stored');
check(tc.timeKey('') === 0 && tc.timeKey('0.001') === 0.001 && tc.timeKey('abc') === Infinity && tc.timeKey(120000) === 120000, 'sort keys');
check(tc.timeSaves('') && tc.timeSaves(0) && tc.timeSaves('300000') && !tc.timeSaves('0.001') && !tc.timeSaves('-5') && !tc.timeSaves('x'),
      'only blank or whole non-negative milliseconds reach eventTime');
const adds = [['0.001', '0.002', '0.003'], ['0.1', '0.2', '0.3'], ['300000', '-0.001', '299999.999'], ['', '16', '16'],
              ['0.016', '-0.016', '0'], [0, '0.001', '0.001'], ['120000', '+500', '120500'], ['1', '-2', '-1'], ['007', '1', '8'], ['5', '.5', '5.5']];
for (const [a, b, want] of adds) check(tc.addTime(a, b) === want, 'addTime(' + JSON.stringify(a) + ', ' + JSON.stringify(b) + ') = ' + tc.addTime(a, b) + ', want ' + want);
check(tc.addTime('abc', '1') === null && tc.addTime('1', 'x') === null, 'a time that is not a number does not shift');
check(tc.addTime(1e-7, '1') === String(1e-7 + 1), 'exponent forms fall back to number arithmetic');

/* ---- chronological Auto-Layout ---- */
const MIXED = ['300000', '0.002', '0', '0.001', '16', '', '0.016', '120000', '1'];
function layoutModel() {
  const m = model([
    { entity: 'm/snapmaps/ai/ai_7', events: MIXED.map((t, i) => ev(t, 'ev' + i)) },
    { entity: 'player1', events: [ev('5', 'b0'), ev('5', 'b1'), ev('abc', 'b2')] },
    { entity: '', events: [] }
  ]);
  tc.prepare(m);
  m.loose.push({ time: '0.5', eventDef: 'l0', args: [], cid: 'v-l0' }, { time: '', eventDef: 'l1', args: [], cid: 'v-l1' });
  return m;
}
{
  const m = layoutModel();
  const before = JSON.stringify(m.tabs.map(t => t.events.map(e => e.time)));
  tc.autoLayout(m);
  const rects = tc.nodeRects(m);
  check(rects.length === 1 + 3 + 12 + 2, 'every node has a box: ' + rects.length);
  check(rects.every(r => r.x % 20 === 0 && r.y % 20 === 0), 'laid-out nodes sit on the grid');
  let overlaps = 0;
  for (let i = 0; i < rects.length; i++) for (let j = i + 1; j < rects.length; j++) if (tc.rectsOverlap(rects[i], rects[j])) overlaps++;
  check(overlaps === 0, 'no two nodes overlap: ' + overlaps);
  check(JSON.stringify(m.tabs.map(t => t.events.map(e => e.time))) === before, 'layout leaves every time and the list order untouched');
  // Reading order (row, then column) is time order: 0 / '' (Immediate) / 0.001 / 0.002 / 0.016 / 1 / 16 / 120000 / 300000.
  const order = m.tabs[0].events.slice().sort((a, b) => a.y - b.y || a.x - b.x).map(e => e.time);
  check(JSON.stringify(order) === JSON.stringify(['0', '', '0.001', '0.002', '0.016', '1', '16', '120000', '300000']),
        'calls read left to right in time order, ties in list order: ' + JSON.stringify(order));
  const xs = m.tabs[0].events.filter(e => e.y === m.tabs[0].y).map(e => e.x).sort((a, b) => a - b);
  check(xs.length === tc.LAYOUT.perRow && xs.every((x, i) => i === 0 || x - xs[i - 1] === tc.LAYOUT.evStep), 'evenly spaced columns, however close the times');
  check(m.tabs[0].events.filter(e => e.y !== m.tabs[0].y).length === MIXED.length - tc.LAYOUT.perRow, 'a long entity wraps to a second row');
  check(m.root.x < m.tabs[0].x && m.tabs[0].x < Math.min.apply(null, m.tabs[0].events.map(e => e.x)), 'columns: root, entities, calls');
  check(m.tabs.every(t => t.x === m.tabs[0].x) && m.tabs[1].y > m.tabs[0].y && m.tabs[2].y > m.tabs[1].y, 'entities stack in one column');
  const top = m.tabs[0].y, bottom = m.tabs[2].y + tc.SIZE.entity.h, mid = m.root.y + tc.SIZE.root.h / 2;
  check(Math.abs(mid - (top + bottom) / 2) <= 10, 'the root is centred on the entity column');
  const b = m.tabs[1].events;
  check(b[0].x < b[1].x && b[1].x < b[2].x, 'equal times keep list order; text times go last');
  const lowest = Math.max.apply(null, rects.filter(r => !r.cid.startsWith('v-l')).map(r => r.y + r.h));
  check(m.loose.every(e => e.y > lowest) && m.loose[0].y === m.loose[1].y && m.loose[1].x < m.loose[0].x, 'unconnected calls get their own row below, in time order');
  // Moving a node never changes a time.
  const key = tc.contentKey(m);
  const moved = tc.groupDrag({ [m.tabs[0].events[0].cid]: { x: m.tabs[0].events[0].x, y: m.tabs[0].events[0].y } }, m.tabs[0].events[0].cid, -9999, 12345, true);
  Object.assign(m.tabs[0].events[0], moved[m.tabs[0].events[0].cid]);
  check(tc.contentKey(m) === key && m.tabs[0].events[0].time === '300000', 'a node far from its column keeps its time');
  // Captured layout comes back by position in the lists; a new call is placed by Auto-Layout.
  const kept = tc.captureLayout(m);
  const again = layoutModel();
  again.tabs[1].events.push(ev('7', 'b3'));
  again.loose = [];
  tc.prepare(again);
  tc.applyLayout(again, kept);
  check(again.tabs[0].events[0].x === m.tabs[0].events[0].x && again.root.y === m.root.y, 'kept positions are reused');
  check(Number.isFinite(again.tabs[1].events[3].x) && Number.isFinite(again.tabs[1].events[3].y), 'a call with no kept position still gets one');
}

/* ---- view math ---- */
{
  const v = tc.zoomAt({ zoom: 1, panX: 0, panY: 0 }, 2, 100, 50);
  check(v.zoom === 2 && v.panX === -100 && v.panY === -50, 'zoom keeps the point under the cursor: ' + JSON.stringify(v));
  check(tc.zoomAt({ zoom: 1, panX: 0, panY: 0 }, 100, 0, 0).zoom === tc.ZOOM_MAX && tc.zoomAt({ zoom: 1, panX: 0, panY: 0 }, 0.001, 0, 0).zoom === tc.ZOOM_MIN, 'zoom is clamped');
  const m = layoutModel(); tc.autoLayout(m);
  const f = tc.fitView(tc.nodeRects(m), 800, 600, 40);
  check(f.zoom > tc.ZOOM_MIN && f.zoom <= 1, 'Fit View fits without zooming past 100%');
  const o = tc.openView(tc.nodeRects(m), 500, 600, 0.85);
  check(o.zoom === 0.85, 'a timeline too wide to fit readably opens at a readable zoom');
  check(/^M\d/.test(tc.wirePath(10, 20, 200, 20)) && tc.wirePath(0, 0, 800, 0).indexOf(' -') > 0, 'wires are cubic curves; long level ones bow upward');
}

/* ---- wiring: connect, disconnect, reparent ---- */
{
  const m = model([{ entity: 'a', events: [ev('0', 'first', [{ bool: true }]), ev('0.001', 'second')] }, { entity: 'b', events: [] }]);
  tc.prepare(m);
  const second = m.tabs[0].events[1], A = m.tabs[0].cid, B = m.tabs[1].cid;
  check(tc.disconnect(m, second.cid) && m.loose.length === 1 && m.tabs[0].events.length === 1 && m.loose[0] === second, 'disconnect keeps the call, unconnected');
  check(tc.findEvent(m, second.cid).loose && !tc.disconnect(m, second.cid), 'an unconnected call cannot disconnect again');
  check(tc.connect(m, second.cid, B) && m.loose.length === 0 && m.tabs[1].events[0] === second && second.time === '0.001', 'an unconnected call wires to an entity');
  const first = m.tabs[0].events[0];
  check(tc.connect(m, first.cid, B) && m.tabs[0].events.length === 0 && m.tabs[1].events[1] === first, 'one gesture reparents a connected call');
  check(first.time === '0' && first.eventDef === 'first' && JSON.stringify(first.args) === '[{"bool":true}]', 'reparenting keeps time, event and arguments');
  check(!tc.connect(m, first.cid, B), 'wiring a call to its own entity changes nothing');
  check(tc.findEvent(m, first.cid).tab.cid === B && tc.findTab(m, A).idx === 0, 'lookups follow the move');
  const copies = tc.duplicateNodes(m, [B], 40, 40);
  check(copies.length === 1 && m.tabs.length === 3 && m.tabs[2].events.length === 2 && m.tabs[2].events[0].cid !== m.tabs[1].events[0].cid,
        'duplicating an entity copies its calls with new ids');
  const removed = tc.removeNodes(m, [B]);
  check(removed === 1 && m.tabs.length === 2 && !tc.findEvent(m, first.cid), 'removing an entity removes the calls it runs');
}

/* ---- multi-select: group drag and exact batch shift ---- */
{
  const m = model([{ entity: 'a', events: [ev('0.001'), ev('0.002'), ev('300000')] }]);
  tc.prepare(m); tc.autoLayout(m);
  const evs = m.tabs[0].events, cids = [evs[0].cid, evs[1].cid];
  const starts = {}; cids.forEach(c => { const e = tc.findEvent(m, c).ev; starts[c] = { x: e.x, y: e.y }; });
  const moved = tc.groupDrag(starts, cids[0], 47, -13, true);
  cids.forEach(c => Object.assign(tc.findEvent(m, c).ev, moved[c]));
  check(evs[1].x - evs[0].x === tc.LAYOUT.evStep && evs[0].x % 20 === 0 && evs[0].y % 20 === 0, 'a selected group moves together on the grid');
  let r = tc.shiftTimes(m, cids, '0.016');
  check(r.ok && r.changed === 2 && evs[0].time === '0.017' && evs[1].time === '0.018' && evs[2].time === '300000', 'shift by 0.016 is exact: ' + JSON.stringify(evs.map(e => e.time)));
  r = tc.shiftTimes(m, [evs[2].cid], '-0.001');
  check(r.ok && evs[2].time === '299999.999', 'a long delay shifts by a minuscule one');
  r = tc.shiftTimes(m, cids, '-1');
  check(!r.ok && r.err === 'negative' && r.count === 2 && evs[0].time === '0.017', 'a shift before 0 is refused and changes nothing');
  r = tc.shiftTimes(m, cids, 'soon');
  check(!r.ok && r.err === 'nan', 'a shift that is not a number is refused');
  evs[0].time = '';
  r = tc.shiftTimes(m, [evs[0].cid], '250');
  check(r.ok && evs[0].time === '250', 'an Immediate call shifts from 0');
}

/* ---- undo and redo across graph edits ---- */
{
  const m = model([{ entity: 'a', events: [ev('0'), ev('5')] }, { entity: 'b', events: [] }]);
  tc.prepare(m); tc.autoLayout(m);
  const h = tc.createHistory(50);
  const states = [tc.snapshot(m)];
  function step(fn) { h.checkpoint(m, null); fn(); states.push(tc.snapshot(m)); }
  step(() => { m.tabs[0].events[0].x += 100; });                              // move
  step(() => { m.tabs[0].events[1].time = '0.001'; });                         // time edit
  step(() => { tc.addEvent(m, m.tabs[1].cid, 0, 0); });                        // add
  step(() => { tc.disconnect(m, m.tabs[0].events[0].cid); });                  // disconnect
  step(() => { tc.connect(m, m.loose[0].cid, m.tabs[1].cid); });               // reconnect
  step(() => { tc.removeNodes(m, [m.tabs[0].cid]); });                         // delete
  step(() => { m.tabs[0].entity = 'player2'; });                              // entity edit
  for (let i = states.length - 2; i >= 0; i--) {
    check(h.undo(m) && tc.snapshot(m) === states[i], 'undo back to state ' + i);
  }
  check(!h.undo(m) && !h.canUndo() && h.canRedo(), 'nothing left to undo');
  for (let i = 1; i < states.length; i++) check(h.redo(m) && tc.snapshot(m) === states[i], 'redo to state ' + i);
  check(!h.canRedo(), 'nothing left to redo');
  h.undo(m); h.checkpoint(m, null); m.tabs[0].entity = 'x';
  check(!h.canRedo(), 'a new edit drops the redo steps');
  h.reset();
  check(!h.canUndo() && !h.canRedo(), 'reset clears the history (a new timeline or Revert)');
  // Typing into one field is one step; another field or leaving it starts a new one.
  h.checkpoint(m, 'input:time:v1'); h.checkpoint(m, 'input:time:v1'); h.checkpoint(m, 'input:time:v1');
  check(h.size() === 1, 'keystrokes in one field coalesce');
  h.breakCoalesce(); h.checkpoint(m, 'input:time:v1'); h.checkpoint(m, 'input:def:v1');
  check(h.size() === 3, 'leaving the field or changing field starts a new step');
}

/* ---- the view: its edits, selection and Ctrl+Z / Ctrl+Y, without a DOM ---- */
{
  const m = model([{ entity: 'a', events: [ev('0.001'), ev('0.002')] }, { entity: 'b', events: [] }]);
  let changed = 0, selected = 0;
  const view = tc.createView({ doc: {}, model: () => m, esc: String, entityLabel: t => t.entity, entityTitle: t => t.entity, entityNote: () => '',
                               eventLabel: e => e.eventDef, changed: () => changed++, selectionChanged: () => selected++, contextMenu() {}, useSelection() {}, toast() {} });
  view.load();
  check(m.tabs[0].cid && Number.isFinite(m.tabs[0].x) && view.inspect().kind === 'root' && !view.canUndo(), 'load assigns ids, lays out and starts with no history');
  const original = tc.contentKey(m);
  const added = view.addEventTo(m.tabs[1].cid, null);
  check(m.tabs[1].events.length === 1 && view.inspect().kind === 'event' && view.inspect().ev === added && changed === 1, 'adding a call selects it and reports the change');
  const [a, b] = m.tabs[0].events.map(e => e.cid);
  view.setSelection([a, b]);
  check(view.inspect().kind === 'multi' && view.inspect().events.length === 2 && view.inspect().connected === 2, 'two selected calls inspect as a group');
  check(view.shiftSelected('0.016').changed === 2 && m.tabs[0].events[0].time === '0.017' && m.tabs[0].events[1].time === '0.018', 'the inspector shift is exact');
  check(view.disconnect([a]) === 1 && m.loose.length === 1, 'disconnect from the view');
  check(view.connect(a, m.tabs[1].cid) && m.tabs[1].events.length === 2 && m.loose.length === 0, 'rewire from the view');
  view.setSelection([], b);
  check(view.inspect().kind === 'event' && view.inspect().wire, 'a selected wire inspects its call');
  check(view.onKey({ key: 'Delete' }) && m.loose.length === 1 && m.loose[0].cid === b, 'Delete on a selected wire disconnects, the call stays');
  view.setSelection([m.tabs[1].cid]);
  check(view.onKey({ key: 'Backspace' }) && m.tabs.length === 1, 'Backspace deletes the selected entity');
  let undos = 0;
  while (view.onKey({ key: 'z', ctrlKey: true }) && view.canUndo()) undos++;
  check(tc.contentKey(m) === original && m.loose.length === 0 && m.tabs.length === 2, 'Ctrl+Z walks back every edit: ' + tc.contentKey(m));
  let redos = 0;
  while (view.canRedo()) { view.onKey({ key: 'y', ctrlKey: true }); redos++; }
  check(redos === undos + 1 && m.tabs.length === 1 && m.loose.length === 1, 'Ctrl+Y replays them (' + redos + ' steps)');
  view.onKey({ key: 'z', ctrlKey: true });
  view.onKey({ key: 'Z', ctrlKey: true, shiftKey: true });
  check(m.tabs.length === 1, 'Ctrl+Shift+Z redoes too');
  view.setSelection([m.tabs[0].cid]);
  check(view.onKey({ key: 'Escape' }) === true && view.selection().nodes.length === 0, 'Escape clears the selection');
  view.load();
  check(!view.canUndo() && !view.canRedo(), 'opening a timeline resets its history');
}

/* ---- Save: vanilla JSON from canvas edits ---- */
const begin = tlPage.indexOf('  // Timeline parsing and rendering.');
const end = tlPage.indexOf('  // Fetch fresh entity JSON for Save.', begin);
if (begin < 0 || end < 0) throw new Error('could not extract the timeline commit path');
const api = {};
new Function('api', 'prefabTransform',
  'var tlModel = null, allEntities = [], eventCatalogByName = {}, eventDocsByName = {}, argResclassCache = {},' +
  ' argResclassRequested = {}, entityAssetsBySlug = {}, entityInheritCache = {}, entityInheritRequested = {};' +
  ' function post(){} function esc(s){ return String(s); } function iconSvg(){ return ""; } function isFilterUtilityEntity(){ return false; }' +
  tlPage.slice(begin, end) +
  '\napi.setModel = function(m){ tlModel = m; }; api.patch = tlBuildPatchedEntityJson; api.parse = parseTimeline;' +
  ' api.setCatalog = function(c){ eventCatalogByName = c; };')(api, prefabTransform);
const EXTRA = ['cid', 'x', 'y', 'loose', 'root', 'active', 'name', 'eid', 'isEncounter', 'time', 'tabs', 'events[', 'args['];
function strayKeys(obj, out) {
  out = out || [];
  if (obj && typeof obj === 'object') for (const k of Object.keys(obj)) { if (EXTRA.indexOf(k) >= 0) out.push(k); strayKeys(obj[k], out); }
  return out;
}
function sortKeys(v) {
  if (Array.isArray(v)) return v.map(sortKeys);
  if (v && typeof v === 'object') { const o = {}; Object.keys(v).sort().forEach(k => { o[k] = sortKeys(v[k]); }); return o; }
  return v;
}
const same = (a, b) => JSON.stringify(sortKeys(a)) === JSON.stringify(sortKeys(b));
function openOnCanvas(eid, json) {
  const p = api.parse(eid, json);
  const m = { eid: eid, isEncounter: p.isEncounter, name: 'T', tabs: p.tabs, active: 0, loose: [], root: {} };
  tc.prepare(m); tc.autoLayout(m);
  api.setModel(m);
  return m;
}
{
  // The shipped vanilla map's timeline entity, opened, laid out and saved with no edits, comes back identical.
  const map = JSON.parse(fs.readFileSync(path.join(__dirname, 'fixtures', 'maps', 'vanilla_camera_water_logic_timeline.json'), 'utf8'));
  const ent = map.entities.find(e => e.uniqueId === 73);
  const m = openOnCanvas(73, JSON.stringify(ent));
  m.tabs[0].x += 333; m.root.y -= 17;   // moves are canvas state only
  const out = JSON.parse(api.patch(JSON.stringify(ent)));
  check(same(out, ent), 'a vanilla timeline round-trips through the canvas unchanged');
  check(strayKeys(out.entityDef.state.edit.componentTimeLine).length === 0, 'no canvas field reaches the map');
}
{
  // An encounter, edited on the canvas: moves, a reparent, a disconnect left unconnected, a new call, a shift.
  const fresh = { entityDef: { className: 'idEncounterManager', inherit: 'snapmaps/encounter', state: { edit: { encounterComponent: { entityEvents: {
    'item[0]': { entity: 'm/snapmaps/ai/ai_7', events: {
      'item[0]': { eventCall: { '\neventHandle_t eventDef': 'ai/spawn', args: { '\nnum': 0 } }, eventTime: 0 },
      'item[1]': { eventCall: { '\neventHandle_t eventDef': 'ai/set_target', args: { '\nnum': 1, 'item[0]': { entity: 'player1' } } }, eventTime: 120000 },
      'item[2]': { eventCall: { '\neventHandle_t eventDef': 'sound/play', args: { '\nnum': 0 } } },
      num: 3 } },
    'item[1]': { entity: 'm/snapmaps/door_3', events: { 'item[0]': { eventCall: { '\neventHandle_t eventDef': 'door/open', args: { '\nnum': 0 } }, eventTime: 16 }, num: 1 } },
    num: 2 } }, spawnPosition: { x: 1, y: 2, z: 3 } } } }, uniqueId: 9 };
  const m = openOnCanvas(9, JSON.stringify(fresh));
  check(m.isEncounter && m.tabs.length === 2 && m.tabs[0].events[2].time === '', 'an encounter opens; a call with no eventTime reads blank');
  const [spawn, target, sound] = m.tabs[0].events, door = m.tabs[1];
  spawn.x += 400; door.y += 200;
  tc.connect(m, target.cid, door.cid);                       // reparent ai/set_target onto the door
  tc.disconnect(m, sound.cid);                               // sound/play left unconnected
  const added = tc.addEvent(m, door.cid, 0, 0); added.eventDef = 'door/close'; added.time = '0.001';
  tc.shiftTimes(m, [spawn.cid, door.events[0].cid], '250');  // 0 -> 250, 16 -> 266
  const out = JSON.parse(api.patch(JSON.stringify(fresh)));
  const want = { entityEvents: {
    'item[0]': { entity: 'm/snapmaps/ai/ai_7', events: { 'item[0]': { eventCall: { '\neventHandle_t eventDef': 'ai/spawn', args: { '\nnum': 0 } }, eventTime: 250 }, num: 1 } },
    'item[1]': { entity: 'm/snapmaps/door_3', events: {
      'item[0]': { eventCall: { '\neventHandle_t eventDef': 'door/open', args: { '\nnum': 0 } }, eventTime: 266 },
      'item[1]': { eventCall: { '\neventHandle_t eventDef': 'ai/set_target', args: { '\nnum': 1, 'item[0]': { entity: 'player1' } } }, eventTime: 120000 },
      'item[2]': { eventCall: { '\neventHandle_t eventDef': 'door/close', args: { '\nnum': 0 } } },
      num: 3 } },
    num: 2 } };
  check(same(out.entityDef.state.edit.encounterComponent, want), 'canvas edits save as the stock entityEvents list: ' + JSON.stringify(out.entityDef.state.edit.encounterComponent));
  check(!out.entityDef.state.edit.componentTimeLine && out.entityDef.className === 'idEncounterManager' && same(out.entityDef.state.edit.spawnPosition, { x: 1, y: 2, z: 3 }),
        'the encounter keeps its own component and the rest of the entity');
  check(strayKeys(out.entityDef.state.edit.encounterComponent).length === 0, 'no canvas field in the saved component: ' + strayKeys(out.entityDef.state.edit.encounterComponent).join());
  check(JSON.stringify(out).indexOf('sound/play') < 0, 'the unconnected call is not saved');
  const back = api.parse(9, JSON.stringify(out));
  check(back.tabs[1].events.map(e => e.eventDef + '@' + e.time).join() === 'door/open@266,ai/set_target@120000,door/close@', 'reopening reads the saved calls back');
}

/* ---- page wiring ---- */
{
  const save = lift(tlPage, 'doSaveTimeline');
  const confirms = [], posts = [];
  const run = new Function('tlModel', 'showConfirm', 'post', 'api',
    'var tlSavePendingEid = -1;' + save + lift(tlPage, 'tlSaveNow') + '\napi.save = doSaveTimeline; api.pending = function(){ return tlSavePendingEid; };');
  const w = {};
  run({ eid: 5, loose: [{}, {}], tabs: [] }, (msg, ok, title, verb) => confirms.push({ msg, ok, title, verb }), o => posts.push(o), w);
  w.save();
  check(confirms.length === 1 && posts.length === 0 && confirms[0].verb === 'Save anyway' && /2 event calls are not connected/.test(confirms[0].msg) &&
        /not saved into the map until each is wired to an entity/.test(confirms[0].msg), 'Save with unconnected calls asks first: ' + JSON.stringify(confirms[0]));
  confirms[0].ok();
  check(posts.length === 1 && posts[0].cmd === 'openTimeline' && posts[0].eid === 5 && w.pending() === 5, 'Save anyway saves the connected calls');
  const w2 = {}; confirms.length = 0; posts.length = 0;
  run({ eid: 6, loose: [], tabs: [] }, (msg, ok) => confirms.push(ok), o => posts.push(o), w2);
  w2.save();
  check(confirms.length === 0 && posts.length === 1, 'Save with every call wired does not ask');
  check(page.indexOf('<script src="timeline_canvas.js"></script>') > 0 && page.indexOf('<script src="timeline_canvas.js"></script>') < page.indexOf('\n<script>\n'),
        'the page loads the canvas module before its own script');
  const embed = fs.readFileSync(path.join(ROOT, 'src', 'ui', 'embed-page.ps1'), 'utf8');
  check(/'timeline_canvas\.js'\)/.test(embed), 'embed-page.ps1 bundles timeline_canvas.js into the DLL page');
  check(between(page, 'id="tlEditor"', 'id="panel-mods"').indexOf('pane-splitter') < 0,
        'the timeline inspector drawer has no pane splitter');
  for (const id of ['tlUndoBtn', 'tlRedoBtn', 'tlSnapBtn', 'tlLayoutBtn', 'tlFitBtn', 'tlInspectorBtn', 'tlCanvas', 'tlWorld', 'tlOverlay', 'tlMarquee', 'tlInspSplitter', 'tlInspector', 'tlBody', 'tlInspFoot'])
    check(page.indexOf('id="' + id + '"') > 0, 'the editor has #' + id);
  check(tlPage.indexOf('class="ev-del icon-button"') < 0, 'top-right X delete button removed from Event Call inspector');
  check(tlPage.indexOf('id="tlSetTime"') > 0 && tlPage.indexOf('placeholder="e.g. +500 or -250"') > 0,
        'multi-select has both Set time field and +500/-250 Shift time field');
  check(tlPage.indexOf('tlDisconnectWires') > 0 && tlPage.indexOf('tlAddEventToSel') > 0,
        'multi-wire and multi-entity inspector actions are wired');
  check(tlPage.indexOf("id=\"tlRunsOn\"") > 0 && tlPage.indexOf("id=\"tlUseSelection\"") > 0 && tlPage.indexOf('class="combo grow"><input type="text" id="tlRunsOn"') > 0,
        'the entity inspector keeps the Runs on combo and Use current selection');
  check(tlPage.indexOf("tlRevertPending = true;") > 0, 'Revert replaces the model and its history');

  // setTimes pure helper: exact set, blank Immediate, negative and NaN refusal.
  const ms = model([{ entity: 'a', events: [ev('100'), ev('250')] }], {});
  tc.prepare(ms);
  const cids = [ms.tabs[0].events[0].cid, ms.tabs[0].events[1].cid];
  check(tc.setTimes(ms, cids, '500').ok && ms.tabs[0].events[0].time === '500' && ms.tabs[0].events[1].time === '500',
        'setTimes assigns one exact time to all selected calls');
  check(tc.setTimes(ms, cids, '').ok && ms.tabs[0].events[0].time === '' && ms.tabs[0].events[1].time === '',
        'setTimes accepts blank to clear to Immediate');
  check(!tc.setTimes(ms, cids, '-5').ok && !tc.setTimes(ms, cids, 'abc').ok,
        'setTimes refuses negative and non-numeric values');
  check(/\.tl-node\s*\{[^}]*cursor:\s*pointer;/.test(css), 'hovering over any canvas card shows pointer cursor');
}

/* ---- entity unlinking, wire marquee hit-testing, and mixed selection ---- */
{
  const m = model([{ entity: 'a', events: [ev('0', 'first'), ev('100', 'second')] }, { entity: 'b', events: [ev('50', 'third')] }]);
  tc.prepare(m); tc.autoLayout(m);
  const tabA = m.tabs[0], tabB = m.tabs[1], ev0 = tabA.events[0], ev1 = tabA.events[1], ev2 = tabB.events[0];
  const fullKey = tc.contentKey(m);
  // Marquee hit-testing picks both Root->Entity wires and Entity->Event wires cleanly.
  const ra = tc.portPos(m, 'root', 'out'), tb = tc.portPos(m, tabA.cid, 'in');
  const rootGap = { x: (ra.x + tb.x) / 2 - 15, y: Math.min(ra.y, tb.y) - 20, w: 30, h: Math.abs(tb.y - ra.y) + 200 };
  const hitRootWires = tc.wiresInBox(m, rootGap);
  check(hitRootWires.indexOf(tabA.cid) >= 0 && hitRootWires.indexOf(tabB.cid) >= 0, 'marquee across root gap hits both Root->Entity wires: ' + JSON.stringify(hitRootWires));
  const ao = tc.portPos(m, tabA.cid, 'out'), e0i = tc.portPos(m, ev0.cid, 'in');
  const evGap = { x: (ao.x + e0i.x) / 2 - 10, y: ao.y - 20, w: 20, h: 40 };
  const hitEvWires = tc.wiresInBox(m, evGap);
  check(hitEvWires.indexOf(ev0.cid) >= 0, 'marquee across entity->event gap hits event wire: ' + JSON.stringify(hitEvWires));

  // Unlinking an entity keeps it and its event calls intact in looseTabs, omitted from contentKey, and undoable.
  const view = tc.createView({ doc: {}, model: () => m, esc: String, entityLabel: t => t.entity, entityTitle: t => t.entity, entityNote: () => '',
                               eventLabel: e => e.eventDef, changed() {}, selectionChanged() {}, contextMenu() {}, useSelection() {}, toast() {} });
  view.load();
  const aCid = m.tabs[0].cid, bCid = m.tabs[1].cid, ev0Cid = m.tabs[0].events[0].cid, ev2Cid = m.tabs[1].events[0].cid;
  check(view.disconnect([aCid]) === 1 && m.tabs.length === 1 && m.looseTabs.length === 1 && m.looseTabs[0].events.length === 2,
        'disconnecting an entity moves it to looseTabs while keeping its calls wired to it');
  check(tc.contentKey(m) !== fullKey && tc.summary(m).looseEntities === 1, 'an unconnected entity is omitted from saved contentKey and counted in summary');
  check(view.inspect().kind === 'entity' && view.inspect().loose === true, 'inspecting an unconnected entity reports loose: true');
  check(view.connectEntity(aCid) && m.tabs.length === 2 && m.looseTabs.length === 0, 'reconnecting an entity restores it and its calls to tabs');

  // Mixed selection: cards + wires together inspect as multi and deleteSelection removes cards + disconnects extra wires atomically.
  view.setSelection([ev0Cid], [ev2Cid]);
  const mix = view.inspect();
  check(mix.kind === 'multi' && mix.events.length === 1 && mix.wires.length === 1 && mix.disconnectCids.length === 2,
        'mixed node + wire selection inspects as multi with both disconnectable wires');
  check(view.deleteSelection() === true && !tc.findEvent(m, ev0Cid) && tc.findEvent(m, ev2Cid).loose === true,
        'Delete on mixed selection deletes selected card and disconnects selected wire');
  check(view.undo() === true && !!tc.findEvent(m, ev0Cid) && !tc.findEvent(m, ev2Cid).loose,
        'one Ctrl+Z restores both the deleted card and the disconnected wire');
}

/* ---- the list's pending-changes icon and Save/Revert disabled state ---- */
{
  function el(id) {
    return { id: id, innerHTML: '', textContent: '', value: '', scrollTop: 0, disabled: false, attrs: {},
             classList: { toggle() {}, add() {}, remove() {} }, setAttribute(k, v) { this.attrs[k] = v; }, querySelectorAll() { return []; } };
  }
  const els = { timelineList: el('timelineList'), timelineFilter: el('timelineFilter'), tlBadge: el('tlBadge'), createTimelineBtn: el('createTimelineBtn'),
                saveTimelineBtn: el('saveTimelineBtn'), revertTimelineBtn: el('revertTimelineBtn') };
  const listBegin = tlPage.indexOf('  function tlSplitName(name)'), listEnd = tlPage.indexOf('  function tlSelKey(r)', listBegin);
  const pureBegin = pfPage.indexOf('  // --- prefab tree (pure) ---'), pureEnd = pfPage.indexOf('  // --- prefab tree (pure) end ---', pureBegin);
  const keyBegin = pfPage.indexOf('  function pfSelKey(r)'), keyEnd = pfPage.indexOf('\n', keyBegin);
  const rowsBegin = listEnd, rowsEnd = tlPage.indexOf('  function tlOpen(eid)', rowsBegin);
  check(listBegin > 0 && pureBegin > 0 && keyBegin > 0 && rowsEnd > rowsBegin, 'the timelines list code is where the test expects it');
  const L = {};
  new Function('L', 'document',
    'var allTimelines = [{eid: 101, id: "m/u_101", name: "Intro"}, {eid: 102, id: "m/u_102", name: "Wave"}], allEntities = [{eid: 1}];' +
    'var tlFolders = [], tlOpenFolders = {}, tlLabels = {}, tlListSeen = true, visibleTlEids = [], selectedTlEid = 101, tlModel = null, tlDirty = false, tlCleanKey = "", tlSel = [], tlAnchor = null;' +
    'var tlCanvas = null; function configSet(){} function esc(s){ return String(s); } function iconSvg(n){ return "<svg>" + n + "</svg>"; }' +
    'var timelineCanvas = L.tc;' +
    pfPage.slice(keyBegin, keyEnd) + '\n' + pfPage.slice(pureBegin, pureEnd) +
    tlPage.slice(listBegin, listEnd).replace('var tlFolders = [];', '').replace('var tlOpenFolders = {};', '').replace('var tlLabels = {};', '') +
    tlPage.slice(rowsBegin, rowsEnd) +
    lift(page, 'tlMarkDirty') + lift(page, 'tlSetDirty') + lift(page, 'tlRecomputeDirty') +
    '\nL.render = renderTimelineList; L.paint = tlPaintDirty; L.mark = tlMarkDirty; L.recompute = tlRecomputeDirty;' +
    'L.set = function(o){ if ("model" in o) tlModel = o.model; if ("clean" in o) tlCleanKey = o.clean; if ("sel" in o) selectedTlEid = o.sel; };' +
    'L.dirty = function(){ return tlDirty; };')(Object.assign(L, { tc: tc }), { getElementById: id => els[id] || null });
  const row101 = () => (els.timelineList.innerHTML.match(/<div class="pf-item tl-item[^"]*"[^>]*data-eid="101"[^>]*><span class="tree-icon"[^>]*>/) || [''])[0];
  const row102 = () => (els.timelineList.innerHTML.match(/<div class="pf-item tl-item[^"]*"[^>]*data-eid="102"[^>]*><span class="tree-icon"[^>]*>/) || [''])[0];
  L.render();
  check(row101() && row101().indexOf('tl-dirty') < 0 && row101().indexOf('Unsaved changes') < 0, 'a clean open timeline has the normal icon');
  const m = model([{ entity: 'a', events: [ev('0')] }], { eid: 101, loose: [] });
  L.set({ model: m, clean: tc.contentKey(m) });
  L.mark();
  check(L.dirty(), 'an edit marks the open timeline dirty');
  L.render();
  check(/class="pf-item tl-item tl-dirty"/.test(row101()) && /<span class="tree-icon" title="Unsaved changes">/.test(row101()), 'its row and icon take the pending state: ' + row101());
  check(row102().indexOf('tl-dirty') < 0, 'other timelines keep the normal icon');
  // tlPaintDirty updates the rows in place, as every edit does.
  function fakeRow(eid) {
    const cls = new Set(), icon = { attrs: {}, setAttribute(k, v) { this.attrs[k] = v; }, removeAttribute(k) { delete this.attrs[k]; } };
    return { cls, icon, getAttribute: k => (k === 'data-eid' ? String(eid) : null), classList: { toggle(c, on) { if (on) cls.add(c); else cls.delete(c); } }, querySelector: () => icon };
  }
  const rows = [fakeRow(101), fakeRow(102)];
  els.timelineList.querySelectorAll = sel => (sel === '.tl-item' ? rows : []);
  L.paint();
  check(rows[0].cls.has('tl-dirty') && rows[0].icon.attrs.title === 'Unsaved changes' && !rows[1].cls.has('tl-dirty'), 'painting marks only the open timeline');
  // Saved (the clean key catches up) or reverted: the icon returns to normal at once and Save/Revert gray out.
  L.set({ clean: tc.contentKey(m) });
  L.recompute();
  check(!L.dirty() && !rows[0].cls.has('tl-dirty') && rows[0].icon.attrs.title === undefined, 'after Save the icon is normal again');
  check(els.saveTimelineBtn.disabled === true && els.revertTimelineBtn.disabled === true, 'Save and Revert are grayed out when clean');
  m.loose.push({ time: '', eventDef: '', args: [], cid: 'vx' });
  L.recompute();
  check(L.dirty() && rows[0].cls.has('tl-dirty') && els.saveTimelineBtn.disabled === false && els.revertTimelineBtn.disabled === false,
        'an unconnected call keeps the timeline pending and enables Save and Revert');
  m.loose.length = 0; m.tabs[0].events[0].time = '5';
  L.recompute();
  check(L.dirty() && els.saveTimelineBtn.disabled === false && els.revertTimelineBtn.disabled === false, 'a changed time enables Save and Revert');
  m.tabs[0].events[0].time = '0';
  L.recompute();
  check(!L.dirty() && !rows[0].cls.has('tl-dirty') && els.saveTimelineBtn.disabled === true && els.revertTimelineBtn.disabled === true,
        'undoing back to the saved content clears dirty and grays out Save and Revert');
  m.looseTabs = [{ entity: 'b', events: [], cid: 'e99' }];
  L.recompute();
  check(L.dirty() && els.saveTimelineBtn.disabled === false && els.revertTimelineBtn.disabled === false,
        'an unconnected entity marks the timeline dirty and enables Save and Revert');
  m.looseTabs = [];
  L.set({ model: null });
  L.recompute();
  check(!L.dirty() && els.saveTimelineBtn.disabled === true && els.revertTimelineBtn.disabled === true, 'a closed timeline is never pending');
  check(/\.tl-item\.tl-dirty \.tree-icon, \.tl-item\.tl-dirty\.selected \.tree-icon \{ color: var\(--warnText\); \}/.test(css), 'the pending icon colour covers plain and selected rows');
}

/* ---- theme colours: lane accents and the pending colour stay legible ---- */
{
  function vars(block) { const o = {}; let m; const re = /--([A-Za-z0-9]+):\s*(#[0-9a-fA-F]{6})/g; while ((m = re.exec(block)) !== null) o[m[1]] = m[2]; return o; }
  function blocks(selector) {
    const out = {}; let at = 0;
    for (;;) {
      at = css.indexOf('\n  ' + selector + ' {', at);
      if (at < 0) break;
      Object.assign(out, vars(css.slice(at, css.indexOf('}', at))));
      at++;
    }
    return out;
  }
  const light = blocks(':root'), dark = blocks(':root.dark');
  function lum(h) { const c = [1, 3, 5].map(i => parseInt(h.substr(i, 2), 16) / 255).map(v => v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4)); return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }
  function ratio(a, b) { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); }
  for (const [name, t] of [['light', light], ['dark', dark]]) {
    for (let i = 0; i < tc.LANES; i++) {
      const c = t['tlLane' + i];
      check(!!c, name + ' defines --tlLane' + i);
      for (const bg of ['panel', 'panel2', 'sel']) if (c) check(ratio(c, t[bg]) >= 4.5, name + ' --tlLane' + i + ' on --' + bg + ': ' + ratio(c, t[bg]).toFixed(2));
    }
    for (const bg of ['panel', 'panel2', 'sel', 'warnBg']) check(ratio(t.warnText, t[bg]) >= 4.5, name + ' --warnText on --' + bg + ': ' + ratio(t.warnText, t[bg]).toFixed(2));
  }
  for (let i = 0; i < tc.LANES; i++) check(css.indexOf('.tl-lane-' + i + ' { --lane: var(--tlLane' + i + '); }') >= 0, 'lane class ' + i);
}

if (failures) { console.error(failures + ' timeline canvas check(s) failed'); process.exit(1); }
console.log('timeline_canvas_test: all checks passed');
