/* Dragging rows of the Prefabs and Timelines trees (tree_drag.js) against a small stand-in DOM, with the
 * page's own selection and move code lifted from the shipped sources: a press that travels is a drag, a release
 * on a folder or the root list moves the selection, a release elsewhere or Escape moves nothing. Also the
 * "Move to folder..." menu entry both trees share, and that the page starts no native drag. Pure ASCII. */
'use strict';
const fs = require('fs');
const path = require('path');
const { lift } = require('./page_fixture.js');

const WEB = path.join(__dirname, '..', 'src', 'ui', 'webview');
const read = name => fs.readFileSync(path.join(WEB, name), 'utf8').replace(/\r\n/g, '\n');
const page = read('mockup.html'), pfSrc = read('prefabs_tab.js'), tlSrc = read('timelines_editor.js'), css = read('studio.css');
const treeDrag = require(path.join(WEB, 'tree_drag.js'));

let failures = 0;
function check(ok, message) { if (!ok) { console.error('[FAIL] ' + message); failures++; } }

/* ---- pure rules ---- */
check(!treeDrag.passed(10, 10, 12, 12) && treeDrag.passed(10, 10, 14, 10) && treeDrag.passed(10, 10, 7, 7),
      'a press is a drag once it has travelled the threshold in any direction');
check(treeDrag.scrollStep(100, 400, 110) < 0 && treeDrag.scrollStep(100, 400, 60) < 0, 'held near or above the top edge, the list scrolls up');
check(treeDrag.scrollStep(100, 400, 390) > 0 && treeDrag.scrollStep(100, 400, 500) > 0, 'held near or below the bottom edge, it scrolls down');
check(treeDrag.scrollStep(100, 400, 250) === 0, 'held in the middle, it stays');

/* ---- a stand-in DOM: enough of Element, document and window for the module and the page code ---- */
function el(cls, attrs, children) {
  const classes = new Set((cls || '').split(' ').filter(Boolean)), listeners = {};
  const e = {tagName: 'DIV', attrs: Object.assign({}, attrs || {}), children: children || [], parentNode: null, style: {},
             textContent: '', scrollTop: 0, captured: null, box: {top: 0, bottom: 600}};
  e.children.forEach(c => { c.parentNode = e; });
  e.classList = {add: c => classes.add(c), remove: c => classes.delete(c), contains: c => classes.has(c),
                 toggle: (c, on) => { if (on === undefined ? !classes.has(c) : on) classes.add(c); else classes.delete(c); }};
  e.getAttribute = n => (n in e.attrs ? String(e.attrs[n]) : null);
  e.matches = sel => sel.split(',').some(one => {
    one = one.trim();
    return one.charAt(0) === '.' ? classes.has(one.slice(1)) : e.tagName === one.toUpperCase();
  });
  e.closest = sel => { for (let n = e; n; n = n.parentNode) if (n.matches(sel)) return n; return null; };
  e.contains = other => { for (let n = other; n; n = n.parentNode) if (n === e) return true; return false; };
  e.querySelectorAll = sel => { const out = []; (function walk(n) { n.children.forEach(c => { if (c.matches(sel)) out.push(c); walk(c); }); })(e); return out; };
  e.querySelector = sel => e.querySelectorAll(sel)[0] || null;
  e.addEventListener = (type, fn) => { (listeners[type] = listeners[type] || []).push(fn); };
  e.fire = (type, ev) => (listeners[type] || []).slice().forEach(fn => fn(ev));
  e.setPointerCapture = id => { e.captured = id; };
  e.releasePointerCapture = () => { e.captured = null; };
  e.getBoundingClientRect = () => e.box;
  return e;
}
function label(text) { const s = el('pf-label'); s.textContent = text; return s; }
function prefabRow(folder, name) { return el('pf-item', {'data-folder': folder}, [label(name)]); }
function timelineRow(folder, eid) { return el('pf-item tl-item', {'data-folder': folder, 'data-eid': eid}, [label('t' + eid)]); }
function folderEl(name, rows) {
  const head = el('pf-folder-head', {}, [label(name)]), body = el('pf-folder-body', {}, rows);
  return {el: el('pf-folder pf-open', {'data-folder-name': name}, [head, body]), head: head};
}
function world() {
  const docL = {}, winL = {}, w = {under: null, timers: [], ticks: [], cleared: 0};
  w.body = el('');
  w.ghost = el('pf-drag-ghost');
  w.doc = {
    body: w.body,
    elementFromPoint: () => w.under,
    getSelection: () => ({removeAllRanges: () => { w.cleared++; }}),
    addEventListener: (type, fn) => { (docL[type] = docL[type] || []).push(fn); },
    removeEventListener: (type, fn) => { docL[type] = (docL[type] || []).filter(f => f !== fn); }
  };
  w.win = {
    addEventListener: (type, fn) => { (winL[type] = winL[type] || []).push(fn); },
    removeEventListener: (type, fn) => { winL[type] = (winL[type] || []).filter(f => f !== fn); },
    setInterval: fn => { w.ticks.push(fn); return w.ticks.length; },
    clearInterval: id => { w.ticks[id - 1] = null; },
    setTimeout: fn => { w.timers.push(fn); }
  };
  w.fireDoc = (type, ev) => (docL[type] || []).slice().forEach(fn => fn(ev));
  w.fireWin = type => (winL[type] || []).slice().forEach(fn => fn({}));
  w.listening = type => (docL[type] || []).length;
  w.tick = () => w.ticks.forEach(fn => { if (fn) fn(); });
  w.flush = () => { const t = w.timers; w.timers = []; t.forEach(fn => fn()); };
  return w;
}
function ptr(x, y, more) {
  return Object.assign({pointerId: 1, button: 0, buttons: 1, pointerType: 'mouse', isPrimary: true, clientX: x, clientY: y}, more || {});
}
function keyEv(k) { return {key: k, prevented: false, stopped: false, preventDefault() { this.prevented = true; }, stopPropagation() { this.stopped = true; }}; }
/* Press on `from`, travel, and let go over `to` (null: outside the tree). True when a click would still reach the page. */
function gesture(w, tree, from, to, more) {
  tree.fire('pointerdown', ptr(20, 20, Object.assign({target: from}, more || {})));
  w.under = to;
  w.fireDoc('pointermove', ptr(22, 21));     /* under the threshold */
  w.fireDoc('pointermove', ptr(60, 90));
  w.fireDoc('pointermove', ptr(64, 120));
  w.fireDoc('pointerup', ptr(64, 120));
  return clickReaches(w);
}
function clickReaches(w) {
  const click = {stopped: false, stopPropagation() { this.stopped = true; }, preventDefault() {}};
  w.fireDoc('click', click);
  w.flush();
  return !click.stopped;
}

/* ---- the Prefabs tree: the page's own selection and move code ---- */
function prefabsPage(data, tree) {
  const P = {posted: [], toasts: []};
  const pureBegin = pfSrc.indexOf('  // --- prefab tree (pure) ---'), pureEnd = pfSrc.indexOf('  // --- prefab tree (pure) end ---', pureBegin);
  if (pureBegin < 0 || pureEnd < 0) throw new Error('no pure prefab tree section');
  new Function('P', 'tree',
    'var pfSel = [], pfAnchor = null, prefabData = P.data;' +
    'function post(m){ P.posted.push(m); } function toast(t, level){ P.toasts.push(level + ": " + t); }' +
    'function pfApplySelection(){ tree.querySelectorAll(".pf-item, .pf-folder-head").forEach(function(r){ r.classList.toggle("selected", pfSelHas(pfRowOf(r))); }); }' +
    pfSrc.slice(pureBegin, pureEnd) +
    lift(pfSrc, 'pfSelKey') + '\n' + lift(pfSrc, 'pfItemName') + '\n' + lift(pfSrc, 'pfSelHas') + '\n' + lift(pfSrc, 'pfRowOf') + '\n' +
    lift(pfSrc, 'pfMoveSelection') + '\n' + lift(pfSrc, 'pfDragBegin') +
    '\nP.begin = pfDragBegin; P.drop = pfMoveSelection; P.targets = function(){ return pfMoveTargets(pfSel, prefabData); };' +
    'P.select = function(rows){ pfSel = rows; pfAnchor = rows[0] || null; pfApplySelection(); }; P.sel = function(){ return pfSel; };'
  )(Object.assign(P, {data: data}), tree);
  return P;
}
{
  const data = {root: ['Alpha', 'Beta'], folders: [{name: 'Doors', items: ['Hatch', 'Gate']}, {name: 'Lights', items: ['Strobe']}, {name: 'Empty', items: []}]};
  const alpha = prefabRow('', 'Alpha'), beta = prefabRow('', 'Beta'), hatch = prefabRow('Doors', 'Hatch'), gate = prefabRow('Doors', 'Gate'), strobe = prefabRow('Lights', 'Strobe');
  const doors = folderEl('Doors', [hatch, gate]), lights = folderEl('Lights', [strobe]), empty = folderEl('Empty', []);
  const tree = el('pf-tree', {}, [doors.el, lights.el, empty.el, alpha, beta]);
  const outside = el('preview');
  const w = world(), P = prefabsPage(data, tree);
  const drag = treeDrag.attach(tree, {rows: '.pf-item, .pf-folder-head', ghost: w.ghost, begin: P.begin, drop: P.drop, doc: w.doc, win: w.win});
  const last = () => P.posted[P.posted.length - 1];
  const moves = () => P.posted.filter(m => m.cmd === 'movePrefabToFolder' || m.cmd === 'movePrefabs');

  /* a press that does not travel is a click */
  tree.fire('pointerdown', ptr(20, 20, {target: alpha.children[0]}));
  w.fireDoc('pointermove', ptr(22, 21));
  check(!drag.dragging() && tree.captured === null, 'a press that has not travelled is not a drag');
  w.fireDoc('pointerup', ptr(22, 21));
  check(clickReaches(w) && moves().length === 0 && w.listening('pointermove') === 0, 'its release is a plain click and nothing stays listening');

  /* into a folder: the row under the press is selected and moves */
  tree.fire('pointerdown', ptr(20, 20, {target: alpha.children[0]}));
  w.under = lights.head;
  w.fireDoc('pointermove', ptr(60, 90));
  check(drag.dragging() && tree.captured === 1, 'travel starts the drag and keeps the pointer on the tree');
  check(P.sel().length === 1 && P.sel()[0].name === 'Alpha' && alpha.classList.contains('selected') && alpha.classList.contains('dragging'),
        'the pressed row becomes the selection and is marked as dragging');
  check(w.ghost.textContent === 'Alpha' && w.ghost.style.display === 'block' && w.ghost.style.left === '72px' && w.ghost.style.top === '104px',
        'the ghost names the prefab and follows the pointer');
  check(lights.el.classList.contains('drop-target') && !tree.classList.contains('drop-target-root') && w.body.classList.contains('tree-dragging'),
        'the folder under the pointer is the marked target');
  w.under = strobe;
  w.fireDoc('pointermove', ptr(60, 110));
  check(lights.el.classList.contains('drop-target'), 'a row inside a folder stands for that folder');
  w.under = beta;
  w.fireDoc('pointermove', ptr(60, 300));
  check(!lights.el.classList.contains('drop-target') && tree.classList.contains('drop-target-root'), 'over the root list, the tree is the marked target');
  w.under = outside;
  w.fireDoc('pointermove', ptr(700, 300));
  check(!tree.classList.contains('drop-target-root') && w.body.classList.contains('tree-drag-nowhere'), 'outside the tree nothing is marked');
  w.under = lights.head;
  w.fireDoc('pointermove', ptr(60, 90));
  w.fireDoc('pointerup', ptr(60, 90));
  check(JSON.stringify(last()) === JSON.stringify({cmd: 'movePrefabToFolder', name: 'Alpha', fromFolder: '', toFolder: 'Lights'}),
        'releasing on a folder moves the prefab into it: ' + JSON.stringify(last()));
  check(!drag.dragging() && tree.captured === null && w.ghost.style.display === 'none' && !alpha.classList.contains('dragging') &&
        !lights.el.classList.contains('drop-target') && !w.body.classList.contains('tree-dragging') && w.listening('keydown') === 0,
        'the release clears every mark, the ghost and the pointer hold');
  check(!clickReaches(w), 'the release of a drag is not also a click');
  check(clickReaches(w), 'the next click is a click again');

  /* between folders, and back to the root list */
  P.posted.length = 0;
  check(!gesture(w, tree, hatch, lights.head), 'a drag between folders swallows its click');
  check(JSON.stringify(last()) === JSON.stringify({cmd: 'movePrefabToFolder', name: 'Hatch', fromFolder: 'Doors', toFolder: 'Lights'}),
        'a prefab moves from one folder into another: ' + JSON.stringify(last()));
  gesture(w, tree, strobe, tree);
  check(JSON.stringify(last()) === JSON.stringify({cmd: 'movePrefabToFolder', name: 'Strobe', fromFolder: 'Lights', toFolder: ''}),
        'a prefab released on the blank list space moves back to the root: ' + JSON.stringify(last()));
  gesture(w, tree, gate, alpha);
  check(last().name === 'Gate' && last().toFolder === '', 'a prefab released on a root row moves to the root as well');

  /* multi-select: dragging a selected row drags the whole selection in one batch */
  P.posted.length = 0;
  P.select([{folder: '', name: 'Alpha'}, {folder: '', name: 'Beta'}, {folder: 'Doors', name: 'Hatch'}]);
  tree.fire('pointerdown', ptr(20, 20, {target: beta}));
  w.under = empty.head;
  w.fireDoc('pointermove', ptr(60, 90));
  check(P.sel().length === 3 && w.ghost.textContent === '3 prefabs' && alpha.classList.contains('dragging') && hatch.classList.contains('dragging'),
        'a selected row drags the whole selection, counted on the ghost');
  w.fireDoc('pointerup', ptr(60, 90));
  check(JSON.stringify(last()) === JSON.stringify({cmd: 'movePrefabs', names: ['Alpha', 'Beta', 'Hatch'], fromFolders: ['', '', 'Doors'], toFolder: 'Empty'}),
        'the selection moves as one batch: ' + JSON.stringify(last()));
  w.flush();
  /* a row outside the selection drags alone */
  gesture(w, tree, gate, lights.head);
  check(last().cmd === 'movePrefabToFolder' && last().name === 'Gate' && P.sel().length === 1, 'a row outside the selection replaces it and drags alone');
  /* a folder row drags its prefabs */
  gesture(w, tree, doors.head, tree);
  check(last().cmd === 'movePrefabs' && last().names.join() === 'Hatch,Gate' && last().toFolder === '', 'a folder dragged to the root list moves its prefabs out');
  P.posted.length = 0;
  gesture(w, tree, empty.head, lights.head);
  check(!drag.dragging() && moves().length === 0 && w.ghost.style.display !== 'block', 'an empty folder has nothing to drag');

  /* releases that move nothing */
  P.posted.length = 0;
  gesture(w, tree, alpha, outside);
  check(moves().length === 0, 'a release outside the tree moves nothing');
  gesture(w, tree, hatch, doors.head);
  check(moves().length === 0 && P.toasts.length === 0, 'a release on the folder it lives in is not a move');
  data.folders[1].items.push('Alpha');
  gesture(w, tree, alpha, lights.head);
  check(moves().length === 0 && /already exists there/.test(P.toasts[P.toasts.length - 1] || ''), 'a name already in the folder is refused with a message');
  data.folders[1].items.pop();

  /* cancelling */
  tree.fire('pointerdown', ptr(20, 20, {target: alpha}));
  w.under = lights.head;
  w.fireDoc('pointermove', ptr(60, 90));
  const other = keyEv('a'), esc = keyEv('Escape');
  w.fireDoc('keydown', other);
  check(drag.dragging() && !other.prevented, 'other keys leave the drag alone');
  w.fireDoc('keydown', esc);
  check(!drag.dragging() && esc.prevented && esc.stopped && w.ghost.style.display === 'none' && !lights.el.classList.contains('drop-target'),
        'Escape cancels the drag and keeps the key from the page');
  w.fireDoc('pointerup', ptr(60, 90));
  check(moves().length === 0 && P.sel().length === 1, 'the release after Escape moves nothing and the selection stays');
  check(!clickReaches(w), 'that release is not a click either, so it cannot clear the selection');
  check(clickReaches(w) && w.listening('pointerup') === 0 && w.listening('pointerdown') === 0, 'and nothing stays listening after it');
  for (const [how, cancel, clicks] of [['a cancelled pointer', () => w.fireDoc('pointercancel', ptr(60, 90)), true],
                                       ['the window losing focus', () => w.fireWin('blur'), false]]) {
    tree.fire('pointerdown', ptr(20, 20, {target: alpha}));
    w.fireDoc('pointermove', ptr(60, 90));
    cancel();
    w.fireDoc('pointerup', ptr(60, 90));
    check(!drag.dragging() && moves().length === 0 && tree.captured === null, how + ' cancels the drag');
    check(clickReaches(w) === clicks, how + (clicks ? ' has no release to swallow' : ': its late release is not a click'));
    w.flush();
  }
  /* a drag given up and never released inside the window: the next press is an ordinary one */
  tree.fire('pointerdown', ptr(20, 20, {target: alpha}));
  w.fireDoc('pointermove', ptr(60, 90));
  w.fireWin('blur');
  w.fireDoc('pointerdown', ptr(20, 20, {target: beta}));
  tree.fire('pointerdown', ptr(20, 20, {target: beta}));
  w.fireDoc('pointerup', ptr(20, 20));
  check(clickReaches(w) && w.listening('pointerup') === 0, 'after an abandoned drag the next press and click are ordinary');

  /* a button let go outside the window: no release arrives, the next move without it ends the gesture */
  P.posted.length = 0;
  tree.fire('pointerdown', ptr(20, 20, {target: alpha}));
  w.under = lights.head;
  w.fireDoc('pointermove', ptr(60, 90));
  check(drag.dragging(), 'a drag is under way');
  w.fireDoc('pointermove', ptr(62, 92, {buttons: 0}));
  check(!drag.dragging() && moves().length === 0 && tree.captured === null && w.ghost.style.display === 'none',
        'a move with no button held ends the drag and moves nothing');
  tree.fire('pointerdown', ptr(20, 20, {target: alpha}));     /* pressed, never moved, released out of sight */
  check(!gesture(w, tree, beta, lights.head) && last().name === 'Beta' && w.listening('pointermove') === 0,
        'a press whose release never arrived does not block the next drag');
  w.flush();
  P.posted.length = 0;

  /* presses that never drag */
  const input = el('pf-item-name'); input.tagName = 'INPUT';
  const renaming = el('pf-item', {'data-folder': ''}, [input]);
  tree.children.push(renaming); renaming.parentNode = tree;
  for (const [what, from, more] of [['the right button', alpha, {button: 2}], ['a touch', alpha, {pointerType: 'touch'}],
                                    ['the inline rename field', input, {}], ['the blank list space', tree, {}]]) {
    gesture(w, tree, from, lights.head, more);
    check(moves().length === 0 && !drag.dragging(), what + ' does not drag');
    w.flush();
  }

  /* held near an edge, the list scrolls and the target follows */
  tree.box = {top: 100, bottom: 400};
  tree.fire('pointerdown', ptr(20, 200, {target: alpha}));
  w.under = lights.head;
  w.fireDoc('pointermove', ptr(60, 395));
  w.tick();
  check(tree.scrollTop > 0, 'the list scrolls down while the pointer is held at its bottom edge');
  const scrolled = tree.scrollTop;
  w.fireDoc('pointermove', ptr(60, 250));
  w.tick();
  check(tree.scrollTop === scrolled, 'and stops once the pointer is back inside');
  w.fireDoc('pointerup', ptr(60, 250));
  w.tick();
  check(tree.scrollTop === scrolled, 'no scrolling after the release');
  w.flush();

  /* where "Move to folder..." can send the selection */
  P.select([{folder: '', name: 'Alpha'}]);
  check(P.targets().join('|') === 'Doors|Lights|Empty', 'a root prefab can go to every folder, not to the root it is in: ' + P.targets().join('|'));
  P.select([{folder: 'Doors', name: 'Hatch'}]);
  check(P.targets().join('|') === '|Lights|Empty', 'a prefab in a folder can go to the root list and the other folders: ' + P.targets().join('|'));
  P.select([{folder: '', name: 'Alpha'}, {folder: 'Doors', name: 'Hatch'}]);
  check(P.targets().join('|') === '|Doors|Lights|Empty', 'a mixed selection can go anywhere some of it is not: ' + P.targets().join('|'));
  P.select([{folder: 'Empty', name: ''}]);
  check(P.targets().length === 0, 'a selection with nothing in it has nowhere to go');
}

/* ---- the Timelines tree: the same drag over display-name folders ---- */
{
  const begin = tlSrc.indexOf('  function tlSplitName(name)'), end = tlSrc.indexOf('  function tlSelKey(r)', begin);
  const pureBegin = pfSrc.indexOf('  // --- prefab tree (pure) ---'), pureEnd = pfSrc.indexOf('  // --- prefab tree (pure) end ---', pureBegin);
  if (begin < 0 || end < 0) throw new Error('could not extract the timelines tree logic');
  const t5 = timelineRow('Arena', '5'), t7 = timelineRow('Zeta', '7'), t9 = timelineRow('', '9'), t3 = timelineRow('', '3');
  const arena = folderEl('Arena', [t5]), zeta = folderEl('Zeta', [t7]);
  const tree = el('pf-tree', {}, [arena.el, zeta.el, t9, t3]);
  const w = world(), T = {posted: [], toasts: [], opened: []};
  new Function('T', 'tree',
    'var allTimelines = [{eid: 5, id: "m/snapmaps/unknown_5", name: "Arena/Wave 1"}, {eid: 7, id: "m/snapmaps/unknown_7", name: "Zeta/Last"},' +
    '                    {eid: 9, id: "m/snapmaps/unknown_9", name: "Intro"}, {eid: 3, id: "m/snapmaps/unknown_3", name: ""}];' +
    'var tlFolders = [], tlOpenFolders = {}, tlLabels = {}, tlSel = [], tlAnchor = null, PREVIEW = true;' +
    'function configSet(){} function post(m){ T.posted.push(m); } function toast(t){ T.toasts.push(t); }' +
    'function tlSetFolderOpen(name){ T.opened.push(name); }' +
    'function tlPaintSelection(){ tree.querySelectorAll(".tl-item, .pf-folder-head").forEach(function(r){ r.classList.toggle("selected", tlSelHas(tlRowOf(r))); }); }' +
    lift(pfSrc, 'pfSelKey') + '\n' + pfSrc.slice(pureBegin, pureEnd) +
    tlSrc.slice(begin, end).replace('var tlFolders = [];', '').replace('var tlOpenFolders = {};', '').replace('var tlLabels = {};', '').replace(/  function tlSetFolderOpen\(/, '  function tlSetFolderOpenPage(') +
    lift(tlSrc, 'tlSelKey') + '\n' + lift(tlSrc, 'tlSelHas') + '\n' + lift(tlSrc, 'tlRowOf') + '\n' + lift(tlSrc, 'tlMoveSelection') + '\n' + lift(tlSrc, 'tlDragBegin') +
    '\nT.begin = tlDragBegin; T.drop = tlMoveSelection; T.sel = function(){ return tlSel; }; T.select = function(rows){ tlSel = rows; tlPaintSelection(); };' +
    'T.targets = function(){ return pfMoveTargets(tlSel, tlTreeData()); };'
  )(T, tree);
  const drag = treeDrag.attach(tree, {rows: '.tl-item, .pf-folder-head', ghost: w.ghost, begin: T.begin, drop: T.drop, doc: w.doc, win: w.win});
  const last = () => T.posted[T.posted.length - 1];

  tree.fire('pointerdown', ptr(20, 20, {target: t9}));
  w.under = arena.head;
  w.fireDoc('pointermove', ptr(60, 90));
  check(drag.dragging() && w.ghost.textContent === 'Intro' && arena.el.classList.contains('drop-target'), 'a timeline drags with its name on the ghost');
  w.fireDoc('pointerup', ptr(60, 90));
  check(JSON.stringify(last()) === JSON.stringify({cmd: 'setDisplayNames', eids: [9], names: ['Arena/Intro']}),
        'released on a folder, the timeline takes the folder in its name: ' + JSON.stringify(last()));
  check(T.opened.join() === 'Arena', 'and the folder opens to show it');
  w.flush();
  gesture(w, tree, t5, zeta.head);
  check(JSON.stringify(last()) === JSON.stringify({cmd: 'setDisplayNames', eids: [5], names: ['Zeta/Wave 1']}), 'a timeline moves between folders: ' + JSON.stringify(last()));
  gesture(w, tree, t7, tree);
  check(JSON.stringify(last()) === JSON.stringify({cmd: 'setDisplayNames', eids: [7], names: ['Last']}), 'a timeline moves back to the root: ' + JSON.stringify(last()));
  T.select([{folder: '', name: '9'}, {folder: 'Zeta', name: '7'}]);
  tree.fire('pointerdown', ptr(20, 20, {target: t9}));
  w.under = arena.head;
  w.fireDoc('pointermove', ptr(60, 90));
  check(w.ghost.textContent === '2 timelines', 'a multi-selection is counted on the ghost');
  w.fireDoc('pointerup', ptr(60, 90));
  check(JSON.stringify(last()) === JSON.stringify({cmd: 'setDisplayNames', eids: [9, 7], names: ['Arena/Intro', 'Arena/Last']}), 'a multi-selection moves in one batch: ' + JSON.stringify(last()));
  w.flush();
  const before = T.posted.length;
  gesture(w, tree, t3, el('canvas'));
  check(T.posted.length === before, 'a timeline released over the canvas moves nothing');
  gesture(w, tree, arena.head, tree);
  check(last().eids.join() === '5' && last().names.join() === 'Wave 1', 'a folder dragged to the root moves its timelines out: ' + JSON.stringify(last()));
  T.select([{folder: 'Arena', name: '5'}]);
  check(T.targets().join('|') === '|Zeta', 'Move to folder offers a timeline the root and the other folders: ' + T.targets().join('|'));
}

/* ---- "Move to folder...": one menu entry that opens the destinations as a second menu ---- */
{
  const M = {};
  new Function('M', 'ctx',
    'var opened = []; function hideCtx(){ M.hidden++; } function openCtx(x, y){ opened.push([x, y]); }' +
    lift(page, 'ctxItem') + '\n' + lift(page, 'addCtx') + '\n' + lift(page, 'addCtxMoveTo') +
    '\nM.add = addCtx; M.moveTo = addCtxMoveTo; M.opened = opened;'
  )(Object.assign(M, {hidden: 0}), M.ctx = {
    items: [],
    set innerHTML(v) { this.items = []; },
    appendChild(b) { this.items.push(b); }
  });
  global.document = {createElement: () => { const b = {attrs: {}, className: '', textContent: '', setAttribute(k, v) { this.attrs[k] = v; },
                                                       addEventListener(type, fn) { this.click = fn; }}; return b; }};
  const picked = [];
  M.moveTo([], 10, 20, f => picked.push(f));
  check(M.ctx.items.length === 0, 'no entry when there is nowhere to move to');
  M.add('Rename', () => {});
  M.moveTo(['', 'Doors', 'Lights'], 10, 20, f => picked.push(f));
  M.add('Delete', () => {});
  const entry = M.ctx.items[1];
  check(M.ctx.items.length === 3 && entry.textContent === 'Move to folder...' && entry.attrs.role === 'menuitem' && entry.className === '',
        'the entry is a plain text menu item between Rename and Delete');
  check(M.ctx.items[2].className === 'danger', 'Delete keeps its own emphasis');
  entry.click();
  check(M.ctx.items.map(b => b.textContent).join('|') === 'Root list|Doors|Lights' && M.ctx.items.every(b => b.attrs.role === 'menuitem' && b.className === ''),
        'choosing it lists the root list and the folders as plain items: ' + M.ctx.items.map(b => b.textContent).join('|'));
  check(JSON.stringify(M.opened) === JSON.stringify([[10, 20]]), 'the second menu opens where the first one stood, with the keyboard on it');
  M.ctx.items[0].click();
  M.ctx.items[2].click();
  check(picked.join('|') === '|Lights', 'picking a destination moves the selection there: ' + JSON.stringify(picked));
  /* a folder whose name reads like a destructive verb is still a plain destination */
  M.ctx.items = [];
  M.moveTo(['Delete me'], 0, 0, () => {});
  M.ctx.items[0].click();
  check(M.ctx.items[0].textContent === 'Delete me' && M.ctx.items[0].className === '', 'a folder name is never styled as a destructive action');
  delete global.document;

  check(/addCtx\('Rename', function\(\)\{ renamePrefabItem\(item\); \}\);\n\s+addCtxMoveTo\(pfMoveTargets\(pfSel, prefabData\), e\.pageX, e\.pageY, pfMoveSelection\);/.test(pfSrc),
        'a prefab\'s menu offers Move to folder');
  check(/ctx\.innerHTML = '';\n\s+addCtxMoveTo\(pfMoveTargets\(pfSel, prefabData\), e\.pageX, e\.pageY, pfMoveSelection\);\n\s+addCtx\('Delete ' \+ pfSelItemCount/.test(pfSrc),
        'a multi-selection\'s menu offers it too');
  check(tlSrc.indexOf('addCtxMoveTo(pfMoveTargets(tlSel, tlTreeData()), e.pageX, e.pageY, tlMoveSelection);') !== -1, 'the Timelines menu uses the same entry');
  check(/\.ctxmenu \{[^}]*max-height: calc\(100vh - 8px\);[^}]*overflow-y: auto;/.test(css), 'a long folder list scrolls inside the menu');
  check(/if \(box\.bottom > view\.clientHeight - 4\)/.test(lift(page, 'openCtx')) && /if \(box\.right > view\.clientWidth - 4\)/.test(lift(page, 'openCtx')),
        'a menu opened near an edge stays in the window');
}

/* ---- the page starts no native drag; both trees use the module ---- */
for (const [name, src] of [['mockup.html', page], ['prefabs_tab.js', pfSrc], ['timelines_editor.js', tlSrc]]) {
  check(src.indexOf('draggable') === -1, name + ' marks nothing draggable');
  check(!/addEventListener\('(dragenter|dragleave|dragend)'/.test(src) && src.indexOf('dataTransfer.setData') === -1, name + ' has no HTML5 drag handlers');
}
check(page.indexOf("document.addEventListener('dragstart', function(e){ e.preventDefault(); }, true);") !== -1, 'the page refuses every native drag start');
check(/document\.addEventListener\('dragover',\s*function\(e\)\{\n\s+e\.preventDefault\(\);\n\s+if \(e\.dataTransfer\) e\.dataTransfer\.dropEffect = 'none';/.test(page) &&
      page.indexOf("document.addEventListener('drop',      function(e){ e.preventDefault(); }, true);") !== -1,
      'and takes no drop: a file dragged in from another program never navigates');
check(pfSrc.indexOf("treeDrag.attach(prefabTree, {rows: '.pf-item, .pf-folder-head', ghost: document.getElementById('pfDragGhost'),") !== -1 &&
      pfSrc.indexOf('begin: pfDragBegin, drop: pfMoveSelection});') !== -1, 'the Prefabs tree drags through tree_drag.js');
check(tlSrc.indexOf("treeDrag.attach(el, {rows: '.tl-item, .pf-folder-head', ghost: document.getElementById('tlDragGhost'),") !== -1 &&
      tlSrc.indexOf('begin: tlDragBegin, drop: tlMoveSelection});') !== -1, 'the Timelines tree drags through tree_drag.js');
check(page.indexOf('<script src="tree_drag.js"></script>') !== -1 &&
      page.indexOf('<script src="tree_drag.js"></script>') < page.indexOf('<script src="timelines_editor.js"></script>'), 'the module loads before the trees that use it');
const embed = fs.readFileSync(path.join(__dirname, '..', 'src', 'ui', 'embed-page.ps1'), 'utf8');
check(embed.indexOf("'tree_drag.js'") !== -1, 'the module is embedded in the window');
check(/\.pf-drag-ghost \{[^}]*position: fixed;[^}]*pointer-events: none;/.test(css), 'the ghost never takes the hit test that finds the drop target');
check(/[^\x00-\x7F]/.test(fs.readFileSync(path.join(WEB, 'tree_drag.js'), 'utf8')) === false, 'tree_drag.js is pure ASCII');

if (failures) { console.error('tree_drag_test: ' + failures + ' failure(s)'); process.exit(1); }
console.log('tree_drag_test: all checks passed');
