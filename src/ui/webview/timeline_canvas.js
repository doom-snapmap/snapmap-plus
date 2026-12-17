/* Timelines node canvas. The open timeline is drawn as a graph on a 20 px snap grid: one root node,
   a node per target entity (entityEvents[i] of componentTimeLine / encounterComponent) and a node per
   event call (events[j]). A node's position is canvas state only. It never stands for its eventTime,
   and moving a node never changes one. Save still writes the stock entityEvents list from
   tlModel.tabs, so nothing added here (cid, x, y, model.loose, model.root) reaches the map.
   Event calls that are not wired to an entity wait in model.loose and are not saved.
   Pure helpers plus one DOM view. Pure ASCII; browser global + CommonJS test export. */
var timelineCanvas = (function () {
  'use strict';
  var GRID = 20;
  // Fixed node sizes keep layout pure (no DOM measuring) and put every port on the header line.
  var SIZE = { root: { w: 200, h: 60 }, entity: { w: 220, h: 60 }, event: { w: 240, h: 80 } };
  var PORT_Y = 20;
  // Auto-Layout grid: root column, entity column, then each entity's calls left to right in time
  // order, wrapping after perRow. Every value is a multiple of GRID so laid-out nodes sit on the grid.
  var LAYOUT = { x0: 40, y0: 40, colGap: 120, evStep: 280, rowStep: 120, perRow: 6, blockGap: 20, looseGap: 60 };
  var ZOOM_MIN = 0.25, ZOOM_MAX = 2, OPEN_ZOOM = 0.85;
  var LANES = 6;
  var seq = 0;
  function newId(prefix) { seq++; return prefix + seq; }

  function snap(v, grid) { grid = grid || GRID; return Math.round(v / grid) * grid; }
  function clamp(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }

  // ---- event times ----
  // A time is kept exactly as it was read or typed (a number from the map, or the typed string).
  // Blank means the call has no eventTime, which the engine runs with no delay.
  var NUM_RE = /^[+-]?(\d+\.?\d*|\.\d+)(e[+-]?\d+)?$/i;
  function timeStr(t) { return (t === undefined || t === null) ? '' : String(t).trim(); }
  function timeIsBlank(t) { return timeStr(t) === ''; }
  // Sort key: blank is 0; text that is not a number sorts after every number.
  function timeKey(t) {
    var s = timeStr(t);
    if (s === '') return 0;
    return NUM_RE.test(s) ? parseFloat(s) : Infinity;
  }
  function timeText(t) { var s = timeStr(t); return s === '' ? 'Immediate' : s + ' ms'; }
  // tlBuildEventJson writes eventTime only for a whole, non-negative number of milliseconds.
  function timeSaves(t) { var s = timeStr(t); return s === '' || /^\d+$/.test(s); }

  // Exact decimal addition, so shifting 0.001 by 0.002 gives 0.003 rather than a binary approximation.
  var DEC_RE = /^([+-]?)(\d*)(?:\.(\d*))?$/;
  function parseDec(s) {
    var m = DEC_RE.exec(s);
    if (!m || (m[2] === '' && !m[3])) return null;
    return { neg: m[1] === '-', digits: (m[2] || '0') + (m[3] || ''), scale: (m[3] || '').length };
  }
  function addTime(t, delta) {
    var a = timeStr(t) === '' ? '0' : timeStr(t), b = timeStr(delta);
    var pa = parseDec(a), pb = parseDec(b);
    if (!pa || !pb) {
      // Exponent forms (a number such as 1e-7 read from a file) fall back to binary arithmetic.
      if (!NUM_RE.test(a) || !NUM_RE.test(b)) return null;
      return String(parseFloat(a) + parseFloat(b));
    }
    var scale = Math.max(pa.scale, pb.scale);
    function big(p) {
      var d = p.digits;
      for (var i = p.scale; i < scale; i++) d += '0';
      var v = BigInt(d);
      return p.neg ? -v : v;
    }
    var sum = big(pa) + big(pb);
    var neg = sum < BigInt(0);
    if (neg) sum = -sum;
    var s = sum.toString();
    while (s.length <= scale) s = '0' + s;
    var ip = s.slice(0, s.length - scale), fp = s.slice(s.length - scale).replace(/0+$/, '');
    var out = ip + (fp ? '.' + fp : '');
    return (neg && out !== '0') ? '-' + out : out;
  }
  // Stable chronological order of a list of calls, as indexes into it.
  function chronoOrder(events) {
    var idx = [];
    for (var i = 0; i < events.length; i++) idx.push(i);
    idx.sort(function (a, b) {
      var ka = timeKey(events[a].time), kb = timeKey(events[b].time);
      if (ka !== kb) return ka < kb ? -1 : 1;
      return a - b;
    });
    return idx;
  }

  // ---- graph model ----
  // Root cid is 'root'; entity cids start with 'e', event-call cids with 'v'.
  function nodeKind(cid) {
    if (cid === 'root') return 'root';
    return String(cid).charAt(0) === 'e' ? 'entity' : 'event';
  }
  function hasPos(o) { return !!o && typeof o.x === 'number' && typeof o.y === 'number' && isFinite(o.x) && isFinite(o.y); }
  function prepare(model) {
    if (!model.loose) model.loose = [];
    if (!model.looseTabs) model.looseTabs = [];
    if (!model.root || typeof model.root !== 'object') model.root = {};
    for (var t = 0; t < model.tabs.length; t++) {
      var tab = model.tabs[t];
      if (!tab.cid) tab.cid = newId('e');
      if (!tab.events) tab.events = [];
      for (var j = 0; j < tab.events.length; j++) if (!tab.events[j].cid) tab.events[j].cid = newId('v');
    }
    for (var lt = 0; lt < model.looseTabs.length; lt++) {
      var ltab = model.looseTabs[lt];
      if (!ltab.cid) ltab.cid = newId('e');
      if (!ltab.events) ltab.events = [];
      for (var lj = 0; lj < ltab.events.length; lj++) if (!ltab.events[lj].cid) ltab.events[lj].cid = newId('v');
    }
    for (var k = 0; k < model.loose.length; k++) if (!model.loose[k].cid) model.loose[k].cid = newId('v');
    return model;
  }
  function eachTab(model, fn) {
    for (var t = 0; t < model.tabs.length; t++) fn(model.tabs[t], t, false);
    var lt = model.looseTabs || [];
    for (var u = 0; u < lt.length; u++) fn(lt[u], u, true);
  }
  function eachEvent(model, fn) {
    for (var t = 0; t < model.tabs.length; t++) {
      var evs = model.tabs[t].events;
      for (var j = 0; j < evs.length; j++) fn(evs[j], model.tabs[t], t, j, false);
    }
    var lt = model.looseTabs || [];
    for (var u = 0; u < lt.length; u++) {
      var levs = lt[u].events || [];
      for (var lj = 0; lj < levs.length; lj++) fn(levs[lj], lt[u], -1, lj, true);
    }
    var loose = model.loose || [];
    for (var k = 0; k < loose.length; k++) fn(loose[k], null, -1, k, false);
  }
  function findEvent(model, cid) {
    var out = null;
    if (!model || !cid) return null;
    eachEvent(model, function (ev, tab, ti, j, tabLoose) {
      if (!out && ev.cid === cid) out = { ev: ev, tab: tab, tabIdx: ti, idx: j, loose: !tab, tabLoose: !!tabLoose };
    });
    return out;
  }
  function findTab(model, cid) {
    if (!model || !cid) return null;
    for (var t = 0; t < model.tabs.length; t++) if (model.tabs[t].cid === cid) return { tab: model.tabs[t], idx: t, loose: false };
    var lt = model.looseTabs || [];
    for (var u = 0; u < lt.length; u++) if (lt[u].cid === cid) return { tab: lt[u], idx: u, loose: true };
    return null;
  }
  function nodeObj(model, cid) {
    if (cid === 'root') return model.root;
    var t = findTab(model, cid);
    if (t) return t.tab;
    var f = findEvent(model, cid);
    return f ? f.ev : null;
  }
  function exists(model, cid) { return !!nodeObj(model, cid); }
  // Wire an event call to an entity: it leaves its current entity (or the unconnected set) and
  // becomes that entity's last call, keeping its time, event and arguments.
  function connect(model, evCid, tabCid) {
    var f = findEvent(model, evCid), t = findTab(model, tabCid);
    if (!f || !t || f.tab === t.tab) return false;
    (f.tab ? f.tab.events : model.loose).splice(f.idx, 1);
    t.tab.events.push(f.ev);
    return true;
  }
  function disconnect(model, evCid) {
    var f = findEvent(model, evCid);
    if (!f || !f.tab) return false;
    f.tab.events.splice(f.idx, 1);
    model.loose.push(f.ev);
    return true;
  }
  // Wire or unwire an entity card from the timeline root. Unwired entities stay on the canvas
  // (with their own event calls intact) in model.looseTabs and are omitted on Save.
  function connectEntity(model, tabCid) {
    var t = findTab(model, tabCid);
    if (!t || !t.loose) return false;
    model.looseTabs.splice(t.idx, 1);
    model.tabs.push(t.tab);
    return true;
  }
  function disconnectEntity(model, tabCid) {
    var t = findTab(model, tabCid);
    if (!t || t.loose) return false;
    if (!model.looseTabs) model.looseTabs = [];
    model.tabs.splice(t.idx, 1);
    model.looseTabs.push(t.tab);
    if (model.active >= model.tabs.length) model.active = Math.max(0, model.tabs.length - 1);
    return true;
  }
  function addEntity(model, x, y, loose) {
    var tab = { entity: '', events: [], cid: newId('e'), x: x, y: y };
    if (loose) { if (!model.looseTabs) model.looseTabs = []; model.looseTabs.push(tab); }
    else model.tabs.push(tab);
    return tab;
  }
  // A new call has no time (no eventTime is written) and no event yet, like the old Add event.
  function addEvent(model, tabCid, x, y) {
    var ev = { time: '', eventDef: '', args: [], cid: newId('v'), x: x, y: y };
    var t = tabCid ? findTab(model, tabCid) : null;
    (t ? t.tab.events : model.loose).push(ev);
    return ev;
  }
  // Removing an entity removes the calls it runs, as removing its tab did.
  function removeNodes(model, cids) {
    var set = {}, n = 0;
    for (var i = 0; i < cids.length; i++) set[cids[i]] = true;
    model.tabs = model.tabs.filter(function (tab) { if (set[tab.cid]) { n++; return false; } return true; });
    model.looseTabs = (model.looseTabs || []).filter(function (tab) { if (set[tab.cid]) { n++; return false; } return true; });
    function keep(ev) { if (set[ev.cid]) { n++; return false; } return true; }
    for (var t = 0; t < model.tabs.length; t++) model.tabs[t].events = model.tabs[t].events.filter(keep);
    for (var u = 0; u < model.looseTabs.length; u++) model.looseTabs[u].events = model.looseTabs[u].events.filter(keep);
    model.loose = model.loose.filter(keep);
    if (model.active >= model.tabs.length) model.active = Math.max(0, model.tabs.length - 1);
    return n;
  }
  function cloneArgs(args) { return JSON.parse(JSON.stringify(args || [])); }
  function cloneEvent(ev, dx, dy) {
    return { time: ev.time, eventDef: ev.eventDef, args: cloneArgs(ev.args), cid: newId('v'),
             x: (ev.x || 0) + dx, y: (ev.y || 0) + dy };
  }
  // Copies sit dx, dy from their originals. An entity copy brings copies of its calls; a call copy
  // stays on its own entity (or unconnected).
  function duplicateNodes(model, cids, dx, dy) {
    var set = {}, out = [], i;
    for (i = 0; i < cids.length; i++) set[cids[i]] = true;
    function dupTabs(list) {
      var snap = list.slice();
      for (var k = 0; k < snap.length; k++) {
        var tab = snap[k];
        if (!set[tab.cid]) continue;
        var copy = { entity: tab.entity, events: [], cid: newId('e'), x: (tab.x || 0) + dx, y: (tab.y || 0) + dy };
        for (var j = 0; j < tab.events.length; j++) copy.events.push(cloneEvent(tab.events[j], dx, dy));
        list.push(copy);
        out.push(copy.cid);
      }
    }
    dupTabs(model.tabs);
    if (model.looseTabs) dupTabs(model.looseTabs);
    var copies = [];
    eachEvent(model, function (ev, owner) {
      if (set[ev.cid] && !(owner && set[owner.cid])) copies.push({ ev: ev, owner: owner });
    });
    for (i = 0; i < copies.length; i++) {
      var c = cloneEvent(copies[i].ev, dx, dy);
      (copies[i].owner ? copies[i].owner.events : model.loose).push(c);
      out.push(c.cid);
    }
    return out;
  }
  // Group drag: the pressed node snaps to the grid and the rest keep their offsets from it.
  function groupDrag(starts, primary, dx, dy, snapOn, grid) {
    var p = starts[primary], ox = dx, oy = dy, out = {};
    if (p && snapOn) { ox = snap(p.x + dx, grid) - p.x; oy = snap(p.y + dy, grid) - p.y; }
    for (var c in starts) if (starts.hasOwnProperty(c)) out[c] = { x: starts[c].x + ox, y: starts[c].y + oy };
    return out;
  }
  // Shift the given calls' times by delta, exactly. Refused (nothing changes) when the delta is not
  // a number or a call would move before 0.
  function shiftTimes(model, cids, delta) {
    var d = timeStr(delta);
    if (!NUM_RE.test(d)) return { ok: false, err: 'nan', changed: 0 };
    var plan = [], early = 0;
    for (var i = 0; i < cids.length; i++) {
      var f = findEvent(model, cids[i]);
      if (!f) continue;
      var next = addTime(f.ev.time, d);
      if (next === null) return { ok: false, err: 'badTime', changed: 0 };
      if (next.charAt(0) === '-') early++;
      plan.push({ ev: f.ev, time: next });
    }
    if (early) return { ok: false, err: 'negative', count: early, changed: 0 };
    if (parseFloat(d) === 0) return { ok: true, changed: 0 };
    for (var k = 0; k < plan.length; k++) plan[k].ev.time = plan[k].time;
    return { ok: true, changed: plan.length };
  }

  // Set all given calls' times to one exact value (blank clears to Immediate).
  function setTimes(model, cids, value) {
    var v = timeStr(value);
    if (v !== '') {
      if (!NUM_RE.test(v)) return { ok: false, err: 'nan', changed: 0 };
      if (v.charAt(0) === '-') return { ok: false, err: 'negative', changed: 0 };
    }
    var changed = 0;
    for (var i = 0; i < cids.length; i++) {
      var f = findEvent(model, cids[i]);
      if (!f) continue;
      if (timeStr(f.ev.time) !== v) {
        f.ev.time = v;
        changed++;
      }
    }
    return { ok: true, changed: changed };
  }

  // ---- layout ----
  function autoLayout(model) {
    var L = LAYOUT;
    var xEnt = L.x0 + SIZE.root.w + L.colGap, xEv = xEnt + SIZE.entity.w + L.colGap;
    var y = L.y0, lastEntityBottom = L.y0 + SIZE.entity.h;
    function place(list, x0, top) {
      var order = chronoOrder(list);
      for (var k = 0; k < order.length; k++) {
        var ev = list[order[k]];
        ev.x = x0 + (k % L.perRow) * L.evStep;
        ev.y = top + Math.floor(k / L.perRow) * L.rowStep;
      }
      return Math.max(1, Math.ceil(order.length / L.perRow));
    }
    for (var t = 0; t < model.tabs.length; t++) {
      var tab = model.tabs[t];
      tab.x = xEnt; tab.y = y;
      lastEntityBottom = y + SIZE.entity.h;
      y += place(tab.events, xEv, y) * L.rowStep + L.blockGap;
    }
    var mid = (L.y0 + lastEntityBottom) / 2;
    model.root.x = L.x0;
    model.root.y = Math.max(L.y0, snap(mid - SIZE.root.h / 2));
    if (model.looseTabs && model.looseTabs.length) {
      y = Math.max(y, model.root.y + SIZE.root.h + L.blockGap) + L.looseGap - L.blockGap;
      for (var u = 0; u < model.looseTabs.length; u++) {
        var ltab = model.looseTabs[u];
        ltab.x = xEnt; ltab.y = y;
        y += place(ltab.events || [], xEv, y) * L.rowStep + L.blockGap;
      }
    }
    if (model.loose && model.loose.length) {
      y = Math.max(y, model.root.y + SIZE.root.h + L.blockGap);
      place(model.loose, xEnt, y + L.looseGap - L.blockGap);
    }
    return model;
  }
  // Every node with its box, root first.
  function nodeRects(model) {
    var out = [{ cid: 'root', kind: 'root', x: model.root.x, y: model.root.y, w: SIZE.root.w, h: SIZE.root.h }];
    eachTab(model, function (tab) {
      out.push({ cid: tab.cid, kind: 'entity', x: tab.x, y: tab.y, w: SIZE.entity.w, h: SIZE.entity.h });
    });
    eachEvent(model, function (ev) { out.push({ cid: ev.cid, kind: 'event', x: ev.x, y: ev.y, w: SIZE.event.w, h: SIZE.event.h }); });
    return out;
  }
  function rectsOverlap(a, b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }
  // Layout kept across reloads of the same timeline, by position in its lists.
  function captureLayout(model) {
    var out = { root: { x: model.root.x, y: model.root.y }, tabs: [], loose: [] };
    for (var t = 0; t < model.tabs.length; t++) {
      var tab = model.tabs[t], evs = [];
      for (var j = 0; j < tab.events.length; j++) evs.push({ x: tab.events[j].x, y: tab.events[j].y });
      out.tabs.push({ x: tab.x, y: tab.y, events: evs });
    }
    return out;
  }
  // Positions from a captured layout where the index still exists; Auto-Layout places the rest.
  function applyLayout(model, layout) {
    var missing = !hasPos(layout && layout.root);
    if (!missing) { model.root.x = layout.root.x; model.root.y = layout.root.y; }
    for (var t = 0; t < model.tabs.length; t++) {
      var lt = layout && layout.tabs[t], tab = model.tabs[t];
      if (hasPos(lt)) { tab.x = lt.x; tab.y = lt.y; } else missing = true;
      for (var j = 0; j < tab.events.length; j++) {
        var le = lt && lt.events && lt.events[j];
        if (hasPos(le)) { tab.events[j].x = le.x; tab.events[j].y = le.y; } else missing = true;
      }
    }
    if (model.loose.length || (model.looseTabs && model.looseTabs.length)) missing = true;
    if (!missing) return model;
    var ghost = JSON.parse(JSON.stringify({ tabs: model.tabs, looseTabs: model.looseTabs || [], loose: model.loose, root: {} }));
    ghost.tabs.forEach(function (tb) { delete tb.x; delete tb.y; });
    ghost.looseTabs.forEach(function (tb) { delete tb.x; delete tb.y; });
    autoLayout(ghost);
    var pos = {};
    nodeRects(ghost).forEach(function (r) { pos[r.cid] = r; });
    nodeRects(model).forEach(function (r) {
      var o = nodeObj(model, r.cid);
      if (!hasPos(o) && pos[r.cid]) { o.x = pos[r.cid].x; o.y = pos[r.cid].y; }
    });
    return model;
  }

  // ---- view math ----
  function zoomAt(view, factor, cx, cy) {
    var z = clamp(view.zoom * factor, ZOOM_MIN, ZOOM_MAX);
    var wx = (cx - view.panX) / view.zoom, wy = (cy - view.panY) / view.zoom;
    return { zoom: z, panX: cx - wx * z, panY: cy - wy * z };
  }
  function bounds(rects) {
    var b = { x0: Infinity, y0: Infinity, x1: -Infinity, y1: -Infinity };
    for (var i = 0; i < rects.length; i++) {
      var r = rects[i];
      if (!isFinite(r.x) || !isFinite(r.y)) continue;
      b.x0 = Math.min(b.x0, r.x); b.y0 = Math.min(b.y0, r.y);
      b.x1 = Math.max(b.x1, r.x + r.w); b.y1 = Math.max(b.y1, r.y + r.h);
    }
    if (!isFinite(b.x0)) b = { x0: 0, y0: 0, x1: 0, y1: 0 };
    return b;
  }
  // Fit every node with a margin, never zooming in past 100%.
  function fitView(rects, w, h, pad) {
    var b = bounds(rects), bw = Math.max(1, b.x1 - b.x0), bh = Math.max(1, b.y1 - b.y0);
    pad = pad === undefined ? 40 : pad;
    var z = clamp(Math.min((w - 2 * pad) / bw, (h - 2 * pad) / bh, 1), ZOOM_MIN, ZOOM_MAX);
    return { zoom: z, panX: (w - bw * z) / 2 - b.x0 * z, panY: (h - bh * z) / 2 - b.y0 * z };
  }
  // Opening a timeline: fit it when that stays readable, otherwise show its left end (the timeline and
  // its first entities) at a readable zoom; Fit View still shows everything.
  function openView(rects, w, h, minZoom) {
    var v = fitView(rects, w, h, 40);
    if (v.zoom >= minZoom) return v;
    var b = bounds(rects), z = minZoom, bh = b.y1 - b.y0;
    var panY = (bh * z + 80 <= h) ? (h - bh * z) / 2 - b.y0 * z : 40 - b.y0 * z;
    return { zoom: z, panX: 40 - b.x0 * z, panY: panY };
  }
  // A smooth wire from an output port to an input port. A long, nearly level wire bows upward so it
  // passes over the calls between its ends instead of hiding behind them.
  function wireControls(x1, y1, x2, y2) {
    var dx = x2 - x1, c = Math.max(40, Math.abs(dx) * 0.4), bow = 0;
    if (dx > 300 && Math.abs(y2 - y1) < 60) bow = Math.min(80, (dx - 200) * 0.3);
    return { x1: x1, y1: y1, cx1: x1 + c, cy1: y1 - bow, cx2: x2 - c, cy2: y2 - bow, x2: x2, y2: y2 };
  }
  function wirePath(x1, y1, x2, y2) {
    var p = wireControls(x1, y1, x2, y2);
    function n(v) { return Math.round(v * 10) / 10; }
    return 'M' + n(p.x1) + ' ' + n(p.y1) + ' C' + n(p.cx1) + ' ' + n(p.cy1) + ' ' + n(p.cx2) + ' ' + n(p.cy2) + ' ' + n(p.x2) + ' ' + n(p.y2);
  }
  function segOverlapsRect(ax, ay, bx, by, r) {
    var x0 = r.x, y0 = r.y, x1 = r.x + r.w, y1 = r.y + r.h;
    var t0 = 0, t1 = 1, dx = bx - ax, dy = by - ay;
    function clip(p, q) {
      if (p === 0) return q >= 0;
      var t = q / p;
      if (p < 0) { if (t > t1) return false; if (t > t0) t0 = t; }
      else { if (t < t0) return false; if (t < t1) t1 = t; }
      return true;
    }
    return clip(-dx, ax - x0) && clip(dx, x1 - ax) && clip(-dy, ay - y0) && clip(dy, y1 - ay) && t0 <= t1;
  }
  function wireOverlapsRect(x1, y1, x2, y2, box) {
    var p = wireControls(x1, y1, x2, y2), steps = 20, px = p.x1, py = p.y1;
    for (var i = 1; i <= steps; i++) {
      var t = i / steps, u = 1 - t;
      var nx = u * u * u * p.x1 + 3 * u * u * t * p.cx1 + 3 * u * t * t * p.cx2 + t * t * t * p.x2;
      var ny = u * u * u * p.y1 + 3 * u * u * t * p.cy1 + 3 * u * t * t * p.cy2 + t * t * t * p.y2;
      if (segOverlapsRect(px, py, nx, ny, box)) return true;
      px = nx; py = ny;
    }
    return false;
  }
  // Every wire whose cubic curve touches the given world rectangle (both Root->Entity and Entity->Event).
  function wiresInBox(model, box) {
    var out = [];
    if (!model || !box) return out;
    var ra = portPos(model, 'root', 'out');
    for (var t = 0; t < model.tabs.length; t++) {
      var tab = model.tabs[t], tb = portPos(model, tab.cid, 'in');
      if (ra && tb && wireOverlapsRect(ra.x, ra.y, tb.x, tb.y, box)) out.push(tab.cid);
      var o = portPos(model, tab.cid, 'out');
      for (var j = 0; j < tab.events.length; j++) {
        var ev = tab.events[j], eb = portPos(model, ev.cid, 'in');
        if (o && eb && wireOverlapsRect(o.x, o.y, eb.x, eb.y, box)) out.push(ev.cid);
      }
    }
    var lt = model.looseTabs || [];
    for (var u = 0; u < lt.length; u++) {
      var ltab = lt[u], lo = portPos(model, ltab.cid, 'out');
      for (var lj = 0; lj < (ltab.events || []).length; lj++) {
        var lev = ltab.events[lj], leb = portPos(model, lev.cid, 'in');
        if (lo && leb && wireOverlapsRect(lo.x, lo.y, leb.x, leb.y, box)) out.push(lev.cid);
      }
    }
    return out;
  }
  function portPos(model, cid, port) {
    var kind = nodeKind(cid), o = nodeObj(model, cid);
    if (!o) return null;
    return { x: o.x + (port === 'out' ? SIZE[kind].w : 0), y: o.y + PORT_Y };
  }

  // ---- summaries ----
  // One short line of argument values, e.g. "ENCOUNTER_SPAWN_IMP, ai_7, wave".
  function argSummary(args) {
    var parts = [];
    for (var i = 0; i < (args || []).length; i++) {
      var a = args[i], vals = [];
      if (!a || typeof a !== 'object') { parts.push(String(a)); continue; }
      for (var k in a) {
        if (!a.hasOwnProperty(k)) continue;
        var v = a[k];
        if (v && typeof v === 'object') { for (var c in v) if (v.hasOwnProperty(c)) vals.push(String(v[c])); }
        else vals.push(String(v));
      }
      var s = vals.join(' ');
      parts.push(s === '' ? '""' : s.slice(s.lastIndexOf('/') + 1));
    }
    return parts.join(', ');
  }
  function summary(model) {
    var calls = 0, minK = Infinity, maxK = -Infinity, minT = '', maxT = '';
    for (var t = 0; t < model.tabs.length; t++) {
      var evs = model.tabs[t].events;
      for (var j = 0; j < evs.length; j++) {
        calls++;
        var k = timeKey(evs[j].time);
        if (k === Infinity) continue;
        if (k < minK) { minK = k; minT = timeStr(evs[j].time) || '0'; }
        if (k > maxK) { maxK = k; maxT = timeStr(evs[j].time) || '0'; }
      }
    }
    var loose = (model.loose || []).length;
    var looseEntities = (model.looseTabs || []).length;
    var text = calls ? (isFinite(minK) ? minT + ' \u2192 ' + maxT + ' ms \u00b7 ' : '') + calls + ' call' + (calls === 1 ? '' : 's') : 'No events';
    var unconnParts = [];
    if (looseEntities) unconnParts.push(looseEntities + ' ' + (looseEntities === 1 ? 'entity' : 'entities'));
    if (loose) unconnParts.push(loose + ' ' + (loose === 1 ? 'call' : 'calls'));
    if (unconnParts.length) text += ' \u00b7 ' + unconnParts.join(', ') + ' unconnected';
    return { entities: model.tabs.length, calls: calls, loose: loose, looseEntities: looseEntities, min: minT, max: maxT, hasSpan: isFinite(minK), text: text };
  }
  // Firing order of every connected call (1-based); ties keep entity and list order.
  function chronoRank(model) {
    var all = [];
    for (var t = 0; t < model.tabs.length; t++) {
      var evs = model.tabs[t].events;
      for (var j = 0; j < evs.length; j++) all.push({ ev: evs[j], tab: model.tabs[t], t: t, j: j });
    }
    all.sort(function (a, b) {
      var ka = timeKey(a.ev.time), kb = timeKey(b.ev.time);
      if (ka !== kb) return ka < kb ? -1 : 1;
      return a.t !== b.t ? a.t - b.t : a.j - b.j;
    });
    var rank = {}, list = [];
    for (var i = 0; i < all.length; i++) { rank[all[i].ev.cid] = i + 1; list.push(all[i]); }
    return { rank: rank, list: list };
  }
  // What Save would write, for the unsaved-changes test. Positions and unconnected items are not in it.
  function contentKey(model) {
    return JSON.stringify((model.tabs || []).map(function (tab) {
      return [String(tab.entity || ''), (tab.events || []).map(function (ev) { return [timeStr(ev.time), ev.eventDef || '', ev.args || []]; })];
    }));
  }

  // ---- undo ----
  function snapshot(model) { return JSON.stringify({ tabs: model.tabs, looseTabs: model.looseTabs || [], loose: model.loose, root: model.root }); }
  function restore(model, s) {
    var o = JSON.parse(s);
    model.tabs = o.tabs; model.looseTabs = o.looseTabs || []; model.loose = o.loose; model.root = o.root || {};
    if (model.active >= model.tabs.length) model.active = Math.max(0, model.tabs.length - 1);
  }
  // checkpoint() records the state before an edit. Edits with the same key in a row (typing into one
  // field) share one step until breakCoalesce() or a different edit.
  function createHistory(limit) {
    var undo = [], redo = [], lastKey = null;
    limit = limit || 200;
    return {
      checkpoint: function (model, key) {
        if (key && key === lastKey) return false;
        undo.push(snapshot(model));
        if (undo.length > limit) undo.shift();
        redo = [];
        lastKey = key || null;
        return true;
      },
      undo: function (model) {
        if (!undo.length) return false;
        redo.push(snapshot(model)); restore(model, undo.pop()); lastKey = null;
        return true;
      },
      redo: function (model) {
        if (!redo.length) return false;
        undo.push(snapshot(model)); restore(model, redo.pop()); lastKey = null;
        return true;
      },
      reset: function () { undo = []; redo = []; lastKey = null; },
      breakCoalesce: function () { lastKey = null; },
      canUndo: function () { return undo.length > 0; },
      canRedo: function () { return redo.length > 0; },
      size: function () { return undo.length; }
    };
  }

  // ---- DOM view ----
  // host: {doc, model(), esc(s), entityLabel(tab), entityTitle(tab), entityNote(tab), eventLabel(ev),
  //        changed(), selectionChanged(), contextMenu(x, y, items), useSelection(tab), toast(text, level)}
  function createView(host) {
    var doc = host.doc;
    var els = {};
    var view = { zoom: 1, panX: 0, panY: 0 };
    var sel = { nodes: [], wire: null, wires: [] };
    var snapOn = true, inspectorOpen = true, needsFit = false, fitOpening = false;
    var history = createHistory(200);
    var drag = null, editingTime = null;
    function model() { return host.model(); }
    function esc(s) { return host.esc(s); }

    function mount() {
      ['tlEditor', 'tlCanvas', 'tlWorld', 'tlOverlay', 'tlMarquee', 'tlUndoBtn', 'tlRedoBtn', 'tlSnapBtn',
       'tlLayoutBtn', 'tlFitBtn', 'tlZoomText', 'tlInspectorBtn', 'tlInspector'].forEach(function (id) { els[id] = doc.getElementById(id); });
      var c = els.tlCanvas;
      if (!c) return;
      c.addEventListener('mousedown', onDown);
      c.addEventListener('dblclick', onDblClick);
      c.addEventListener('contextmenu', onContext);
      c.addEventListener('wheel', onWheel, { passive: false });
      doc.addEventListener('mousemove', onMove);
      doc.addEventListener('mouseup', onUp);
      els.tlUndoBtn.addEventListener('click', function () { undo(); });
      els.tlRedoBtn.addEventListener('click', function () { redo(); });
      els.tlSnapBtn.addEventListener('click', function () { snapOn = !snapOn; updateToolbar(); });
      els.tlLayoutBtn.addEventListener('click', function () { layoutAll(); });
      els.tlFitBtn.addEventListener('click', function () { fit(); });
      els.tlInspectorBtn.addEventListener('click', function () { setInspector(!inspectorOpen); });
      if (typeof ResizeObserver !== 'undefined') new ResizeObserver(function () { if (needsFit && model()) fit(fitOpening); }).observe(c);
    }

    // ---- rendering ----
    function laneOf(m, tab) { var i = m.tabs.indexOf(tab); return i < 0 ? 0 : i % LANES; }
    function wiresSvg(m) {
      var h = '';
      var ra = portPos(m, 'root', 'out');
      for (var t = 0; t < m.tabs.length; t++) {
        var tab = m.tabs[t], b = portPos(m, tab.cid, 'in'), rd = wirePath(ra.x, ra.y, b.x, b.y);
        h += '<g class="tl-wire-g tl-wire-root-g' + (sel.wires.indexOf(tab.cid) >= 0 ? ' selected' : '') + '" data-wire="' + esc(tab.cid) + '">'
           + '<path class="tl-wire-hit" d="' + rd + '"></path><path class="tl-wire tl-wire-root" d="' + rd + '"></path></g>';
        var o = portPos(m, tab.cid, 'out');
        for (var j = 0; j < tab.events.length; j++) {
          var ev = tab.events[j], e = portPos(m, ev.cid, 'in'), d = wirePath(o.x, o.y, e.x, e.y);
          h += '<g class="tl-wire-g tl-lane-' + (t % LANES) + (sel.wires.indexOf(ev.cid) >= 0 ? ' selected' : '') + '" data-wire="' + esc(ev.cid) + '">'
             + '<path class="tl-wire-hit" d="' + d + '"></path><path class="tl-wire" d="' + d + '"></path></g>';
        }
      }
      var lt = m.looseTabs || [];
      for (var u = 0; u < lt.length; u++) {
        var ltab = lt[u], lo = portPos(m, ltab.cid, 'out');
        for (var lj = 0; lj < (ltab.events || []).length; lj++) {
          var lev = ltab.events[lj], le = portPos(m, lev.cid, 'in'), ld = wirePath(lo.x, lo.y, le.x, le.y);
          h += '<g class="tl-wire-g tl-wire-loose' + (sel.wires.indexOf(lev.cid) >= 0 ? ' selected' : '') + '" data-wire="' + esc(lev.cid) + '">'
             + '<path class="tl-wire-hit" d="' + ld + '"></path><path class="tl-wire" d="' + ld + '"></path></g>';
        }
      }
      return h;
    }
    function svgBox(m) {
      var b = bounds(nodeRects(m)), pad = 400;
      return { x: b.x0 - pad, y: b.y0 - pad, w: b.x1 - b.x0 + 2 * pad, h: b.y1 - b.y0 + 2 * pad };
    }
    function svgOpen(m) {
      var box = svgBox(m);
      return '<svg class="tl-wires" aria-hidden="true" style="left:' + box.x + 'px;top:' + box.y + 'px;width:' + box.w + 'px;height:' + box.h
           + 'px" viewBox="' + box.x + ' ' + box.y + ' ' + box.w + ' ' + box.h + '">';
    }
    function nodeStyle(o) { return ' style="left:' + o.x + 'px;top:' + o.y + 'px"'; }
    function rootHtml(m) {
      var s = summary(m);
      return '<div class="tl-node tl-root" data-cid="root"' + nodeStyle(m.root) + '>'
        + '<div class="tl-node-head"><span class="tl-node-title" title="' + esc(m.name || '') + '">' + esc(m.name || 'Timeline') + '</span>'
        + (m.isEncounter ? '<span class="tl-tag">encounter</span>' : '') + '</div>'
        + '<div class="tl-node-sub">' + esc(s.text) + '</div>'
        + '<span class="tl-port tl-port-out" data-port="out" title="Click to add an entity; drag onto an unconnected entity to wire it here"></span></div>';
    }
    function entityHtml(m, tab, t, isLoose) {
      var n = tab.events.length, note = host.entityNote(tab);
      var cls = isLoose ? 'tl-loose' : ('tl-lane-' + (t % LANES));
      var inTitle = isLoose ? 'Drag onto the timeline to wire this entity' : 'Drag to empty canvas to disconnect from the timeline';
      return '<div class="tl-node tl-entity ' + cls + '" data-cid="' + esc(tab.cid) + '"' + nodeStyle(tab) + ' title="' + esc(host.entityTitle(tab)) + '">'
        + '<div class="tl-node-head"><span class="tl-node-title">' + esc(host.entityLabel(tab)) + '</span>'
        + (isLoose ? '<span class="tl-tag tl-tag-warn" title="Not saved until it is wired to the timeline">Unconnected</span>' : '') + '</div>'
        + '<div class="tl-node-sub">' + n + ' event call' + (n === 1 ? '' : 's')
        + (note ? ' <span class="tl-tag tl-tag-warn" title="' + esc(note) + '">never runs</span>' : '') + '</div>'
        + '<span class="tl-port tl-port-in" data-port="in" title="' + esc(inTitle) + '"></span>'
        + '<span class="tl-port tl-port-out" data-port="out" title="Click to add an event call; drag onto an event call to wire it here"></span></div>';
    }
    function eventHtml(m, ev, tab, rank, tabLoose) {
      var lane = (tab && !tabLoose) ? ' tl-lane-' + laneOf(m, tab) : ' tl-loose';
      var bad = !timeSaves(ev.time), label = host.eventLabel(ev), params = argSummary(ev.args);
      var timeTitle = bad ? 'Save writes whole milliseconds only, so this time is left out and the call runs at 0. Click to edit.' : 'Event time. Click to edit.';
      return '<div class="tl-node tl-event' + lane + '" data-cid="' + esc(ev.cid) + '"' + nodeStyle(ev) + '>'
        + '<div class="tl-node-head"><span class="tl-time' + (bad ? ' tl-time-bad' : '') + (timeIsBlank(ev.time) ? ' tl-time-blank' : '') + '" title="' + esc(timeTitle) + '">' + esc(timeText(ev.time)) + '</span>'
        + (tab && !tabLoose && rank ? '<span class="tl-rank" title="Firing order in this timeline">#' + rank + '</span>' : '')
        + (tab ? (tabLoose ? '<span class="tl-tag tl-tag-warn" title="Parent entity is not connected to the timeline">Unconnected</span>' : '')
               : '<span class="tl-tag tl-tag-warn" title="Not saved until it is wired to an entity">Unconnected</span>') + '</div>'
        + '<div class="tl-node-title tl-ev-name' + (ev.eventDef ? '' : ' muted') + '" title="' + esc(label) + '">' + esc(label) + '</div>'
        + '<div class="tl-node-sub" title="' + esc(params) + '">' + esc(ev.args && ev.args.length ? params : '') + '</div>'
        + '<span class="tl-port tl-port-in" data-port="in" title="Drag onto an entity to wire this call to it"></span></div>';
    }
    function render() {
      var m = model();
      if (!m || !els.tlWorld) return;
      if (editingTime) return;   // finishing the inline time edit renders
      pruneSelection();
      var r = chronoRank(m).rank;
      var h = svgOpen(m) + wiresSvg(m) + '</svg>' + rootHtml(m);
      for (var t = 0; t < m.tabs.length; t++) {
        h += entityHtml(m, m.tabs[t], t, false);
        for (var j = 0; j < m.tabs[t].events.length; j++) h += eventHtml(m, m.tabs[t].events[j], m.tabs[t], r[m.tabs[t].events[j].cid], false);
      }
      var lt = m.looseTabs || [];
      for (var u = 0; u < lt.length; u++) {
        h += entityHtml(m, lt[u], -1, true);
        for (var lj = 0; lj < (lt[u].events || []).length; lj++) h += eventHtml(m, lt[u].events[lj], lt[u], 0, true);
      }
      for (var k = 0; k < m.loose.length; k++) h += eventHtml(m, m.loose[k], null, 0, false);
      els.tlWorld.innerHTML = h;
      paintSelection();
      applyView();
      updateToolbar();
    }
    function renderWires() {
      var m = model(), svg = els.tlWorld && els.tlWorld.querySelector('svg.tl-wires');
      if (!m || !svg) return;
      var box = svgBox(m);
      svg.style.left = box.x + 'px'; svg.style.top = box.y + 'px'; svg.style.width = box.w + 'px'; svg.style.height = box.h + 'px';
      svg.setAttribute('viewBox', box.x + ' ' + box.y + ' ' + box.w + ' ' + box.h);
      svg.innerHTML = wiresSvg(m);
    }
    function applyView() {
      if (!els.tlWorld) return;
      els.tlWorld.style.transform = 'translate(' + view.panX + 'px,' + view.panY + 'px) scale(' + view.zoom + ')';
      // Zoomed far out, the grid steps up by fives so its lines never crowd into a wash.
      var step = GRID;
      while (step * view.zoom < 8) step *= 5;
      var minor = step * view.zoom, major = minor * 5;
      var c = els.tlCanvas;
      c.style.backgroundSize = major + 'px ' + major + 'px, ' + major + 'px ' + major + 'px, ' + minor + 'px ' + minor + 'px, ' + minor + 'px ' + minor + 'px';
      var pos = view.panX + 'px ' + view.panY + 'px';
      c.style.backgroundPosition = pos + ', ' + pos + ', ' + pos + ', ' + pos;
      if (els.tlZoomText) els.tlZoomText.textContent = Math.round(view.zoom * 100) + '%';
    }
    function paintSelection() {
      if (!els.tlWorld) return;
      var set = {};
      for (var i = 0; i < sel.nodes.length; i++) set[sel.nodes[i]] = true;
      var nodes = els.tlWorld.querySelectorAll('.tl-node');
      for (var n = 0; n < nodes.length; n++) nodes[n].classList.toggle('selected', !!set[nodes[n].getAttribute('data-cid')]);
      var wset = {};
      for (var wi = 0; wi < sel.wires.length; wi++) wset[sel.wires[wi]] = true;
      var wires = els.tlWorld.querySelectorAll('.tl-wire-g');
      for (var w = 0; w < wires.length; w++) wires[w].classList.toggle('selected', !!wset[wires[w].getAttribute('data-wire')]);
      if (els.tlCanvas) els.tlCanvas.classList.toggle('tl-has-sel', sel.nodes.length > 0 || sel.wires.length > 0);
    }
    function updateToolbar() {
      if (els.tlUndoBtn) els.tlUndoBtn.disabled = !history.canUndo();
      if (els.tlRedoBtn) els.tlRedoBtn.disabled = !history.canRedo();
      if (els.tlSnapBtn) els.tlSnapBtn.setAttribute('aria-pressed', snapOn ? 'true' : 'false');
      if (els.tlInspectorBtn) els.tlInspectorBtn.setAttribute('aria-pressed', inspectorOpen ? 'true' : 'false');
      if (els.tlEditor) els.tlEditor.classList.toggle('tl-insp-closed', !inspectorOpen);
    }
    function setInspector(open) {
      inspectorOpen = !!open;
      updateToolbar();
    }

    // ---- selection ----
    function normWires(wireOrWires) {
      var arr = Array.isArray(wireOrWires) ? wireOrWires : (wireOrWires ? [wireOrWires] : []);
      var out = [];
      for (var i = 0; i < arr.length; i++) if (arr[i] && out.indexOf(arr[i]) < 0) out.push(arr[i]);
      return out;
    }
    function wireLive(m, c) {
      if (nodeKind(c) === 'entity') { var ft = findTab(m, c); return !!(ft && !ft.loose); }
      var fe = findEvent(m, c);
      return !!(fe && fe.tab);
    }
    function pruneSelection() {
      var m = model();
      if (!m) { sel = { nodes: [], wire: null, wires: [] }; return; }
      sel.nodes = sel.nodes.filter(function (c) { return exists(m, c); });
      sel.wires = (sel.wires || []).filter(function (c) { return wireLive(m, c); });
      sel.wire = sel.wires.length ? sel.wires[0] : null;
    }
    function setSelection(nodes, wire, quiet) {
      var before = JSON.stringify(sel);
      var ws = normWires(wire);
      sel = { nodes: nodes.slice(), wire: ws.length ? ws[0] : null, wires: ws };
      paintSelection();
      if (!quiet && JSON.stringify(sel) !== before) host.selectionChanged();
    }
    function toggleWire(wCid) {
      var list = sel.wires.slice(), i = list.indexOf(wCid);
      if (i >= 0) list.splice(i, 1); else list.push(wCid);
      setSelection(sel.nodes, list);
    }
    function isSelected(cid) { return sel.nodes.indexOf(cid) >= 0; }
    function selectOnly(cid, opts) {
      setSelection(cid ? [cid] : [], null);
      if (opts && opts.center) centerOn(cid);
      if (opts && opts.open && !inspectorOpen) setInspector(true);
    }
    function toggle(cid) {
      var n = sel.nodes.slice(), i = n.indexOf(cid);
      if (i >= 0) n.splice(i, 1); else n.push(cid);
      setSelection(n, sel.wires);
    }
    function selectedEvents() {
      var m = model();
      return sel.nodes.filter(function (c) { return nodeKind(c) === 'event' && findEvent(m, c); });
    }
    function disconnectableFromSelection(m) {
      var out = [];
      function add(c) { if (wireLive(m, c) && out.indexOf(c) < 0) out.push(c); }
      for (var wi = 0; wi < sel.wires.length; wi++) add(sel.wires[wi]);
      for (var ni = 0; ni < sel.nodes.length; ni++) if (sel.nodes[ni] !== 'root') add(sel.nodes[ni]);
      return out;
    }
    // What the inspector shows: the timeline (nothing or the root selected), one entity, one call
    // (or the entity/call a selected wire leads to), several wires, or a multi/mixed selection.
    function inspect() {
      var m = model();
      if (!m) return { kind: 'none' };
      pruneSelection();
      var nodes = sel.nodes.filter(function (c) { return c !== 'root'; });
      var wList = [];
      for (var wi = 0; wi < sel.wires.length; wi++) {
        var wc = sel.wires[wi];
        if (nodeKind(wc) === 'entity') {
          var wt = findTab(m, wc);
          if (wt && !wt.loose) wList.push({ cid: wc, kind: 'entity', tab: wt.tab, tabIdx: wt.idx, ev: null });
        } else {
          var wf = findEvent(m, wc);
          if (wf && wf.tab) wList.push({ cid: wc, kind: 'event', ev: wf.ev, tab: wf.tab, tabLoose: !!wf.tabLoose, tabIdx: wf.tabIdx });
        }
      }
      if (!nodes.length) {
        if (wList.length > 1) return { kind: 'wires', wires: wList };
        if (wList.length === 1) {
          var one = wList[0];
          if (one.kind === 'entity') return { kind: 'entity', tab: one.tab, tabIdx: one.tabIdx, loose: false, wire: true };
          return { kind: 'event', ev: one.ev, tab: one.tab, tabLoose: !!one.tabLoose, tabIdx: one.tabIdx, wire: true };
        }
        return { kind: 'root' };
      }
      if (nodes.length === 1 && !wList.length) {
        var t = findTab(m, nodes[0]);
        if (t) return { kind: 'entity', tab: t.tab, tabIdx: t.loose ? -1 : t.idx, loose: !!t.loose, wire: false };
        var f = findEvent(m, nodes[0]);
        if (f) return { kind: 'event', ev: f.ev, tab: f.tab, tabIdx: f.tabIdx, tabLoose: !!f.tabLoose, wire: false };
      }
      var evs = [], tabs = [];
      for (var i = 0; i < nodes.length; i++) {
        var ft = findTab(m, nodes[i]);
        if (ft) { tabs.push(ft.tab); continue; }
        var fe = findEvent(m, nodes[i]);
        if (fe) evs.push(fe.ev);
      }
      var disc = disconnectableFromSelection(m);
      return { kind: 'multi', events: evs, tabs: tabs, wires: wList, connected: disc.length, disconnectCids: disc };
    }

    // ---- edits ----
    // Every graph edit records an undo step first, then tells the page (dirty state, inspector).
    function commit(key, fn) {
      var m = model();
      if (!m) return null;
      history.checkpoint(m, key);
      var r = fn(m);
      render();
      host.changed();
      host.selectionChanged();
      return r;
    }
    function checkpoint(key) { var m = model(); if (m) history.checkpoint(m, key); updateToolbar(); }
    function breakCoalesce() { history.breakCoalesce(); }
    function afterHistory() { render(); host.changed(); host.selectionChanged(); }
    function undo() { var m = model(); if (!m || !history.undo(m)) return false; afterHistory(); return true; }
    function redo() { var m = model(); if (!m || !history.redo(m)) return false; afterHistory(); return true; }
    function snapPt(v) { return snapOn ? snap(v) : Math.round(v); }
    function nextEntitySlot(m) {
      var y = LAYOUT.y0;
      for (var t = 0; t < m.tabs.length; t++) y = Math.max(y, m.tabs[t].y + SIZE.entity.h + LAYOUT.blockGap * 2);
      return { x: (m.root.x || 0) + SIZE.root.w + LAYOUT.colGap, y: snap(y) };
    }
    function nextEventSlot(m, tab) {
      var x = tab.x + SIZE.entity.w + LAYOUT.colGap - LAYOUT.evStep, y = tab.y;
      for (var j = 0; j < tab.events.length; j++) if (tab.events[j].y === tab.y) x = Math.max(x, tab.events[j].x);
      return { x: snap(x + LAYOUT.evStep), y: snap(y) };
    }
    function addEntityAt(pt) {
      return commit(null, function (m) {
        var p = pt || nextEntitySlot(m);
        var tab = addEntity(m, snapPt(p.x), snapPt(p.y));
        sel = { nodes: [tab.cid], wire: null, wires: [] };
        return tab;
      });
    }
    function addEventTo(tabCid, pt) {
      return commit(null, function (m) {
        var t = tabCid ? findTab(m, tabCid) : null, p = pt;
        if (!p) p = t ? nextEventSlot(m, t.tab) : { x: m.root.x + SIZE.root.w + LAYOUT.colGap, y: nextEntitySlot(m).y };
        var ev = addEvent(m, t ? t.tab.cid : null, snapPt(p.x), snapPt(p.y));
        sel = { nodes: [ev.cid], wire: null, wires: [] };
        return ev;
      });
    }
    function addEventToMany(tabCids) {
      var list = (tabCids || []).filter(Boolean);
      if (!list.length) return [];
      return commit(null, function (m) {
        var created = [];
        for (var i = 0; i < list.length; i++) {
          var t = findTab(m, list[i]);
          if (!t) continue;
          var p = nextEventSlot(m, t.tab);
          var ev = addEvent(m, t.tab.cid, snapPt(p.x), snapPt(p.y));
          if (ev) created.push(ev.cid);
        }
        if (created.length) sel = { nodes: created.slice(), wire: null, wires: [] };
        return created;
      });
    }
    function remove(cids) {
      cids = (cids || []).filter(function (c) { return c !== 'root'; });
      if (!cids.length) return 0;
      return commit(null, function (m) { var n = removeNodes(m, cids); sel = { nodes: [], wire: null, wires: [] }; return n; });
    }
    function duplicate(cids) {
      cids = (cids || []).filter(function (c) { return c !== 'root'; });
      if (!cids.length) return [];
      return commit(null, function (m) { var out = duplicateNodes(m, cids, GRID * 2, GRID * 2); sel = { nodes: out, wire: null, wires: [] }; return out; });
    }
    function disconnectAll(cids) {
      var m = model();
      var live = (cids || []).filter(function (c) { return wireLive(m, c); });
      if (!live.length) return 0;
      return commit(null, function (mm) {
        for (var i = 0; i < live.length; i++) {
          if (nodeKind(live[i]) === 'entity') disconnectEntity(mm, live[i]);
          else disconnect(mm, live[i]);
        }
        sel = { nodes: live.slice(), wire: null, wires: [] };
        return live.length;
      });
    }
    function connectTo(evCid, tabCid) {
      var m = model(), f = findEvent(m, evCid);
      if (!f || (f.tab && f.tab.cid === tabCid)) return false;
      return commit(null, function (mm) { var ok = connect(mm, evCid, tabCid); sel = { nodes: [evCid], wire: null, wires: [] }; return ok; });
    }
    function connectEntityTo(tabCid) {
      var m = model(), t = findTab(m, tabCid);
      if (!t || !t.loose) return false;
      return commit(null, function (mm) { var ok = connectEntity(mm, tabCid); sel = { nodes: [tabCid], wire: null, wires: [] }; return ok; });
    }
    function shiftSelected(delta) {
      var cids = selectedEvents(), m = model();
      var dry = shiftTimes(JSON.parse(snapshot(m)), cids, delta);
      if (!dry.ok || !dry.changed) return dry;
      return commit(null, function (mm) { return shiftTimes(mm, cids, delta); });
    }
    function setSelectedTime(value) {
      var cids = selectedEvents(), m = model();
      var dry = setTimes(JSON.parse(snapshot(m)), cids, value);
      if (!dry.ok || !dry.changed) return dry;
      return commit(null, function (mm) { return setTimes(mm, cids, value); });
    }
    function setEventTime(cid, value) {
      var m = model(), f = findEvent(m, cid);
      if (!f || timeStr(f.ev.time) === value) return false;
      commit(null, function (mm) { var g = findEvent(mm, cid); if (g) g.ev.time = value; });
      return true;
    }
    function layoutAll() {
      commit(null, function (m) { autoLayout(m); });
      fit(true);
    }
    function deleteSelection() {
      var nodes = sel.nodes.filter(function (c) { return c !== 'root'; });
      var wires = sel.wires.slice();
      if (!nodes.length && wires.length) return disconnectAll(wires) > 0;
      if (nodes.length && !wires.length) return remove(nodes) > 0;
      if (!nodes.length && !wires.length) return false;
      // Mixed selection: delete selected cards and disconnect any remaining selected wires in one undo step.
      return commit(null, function (m) {
        var n = removeNodes(m, nodes);
        var d = 0;
        for (var i = 0; i < wires.length; i++) {
          if (!wireLive(m, wires[i])) continue;
          if (nodeKind(wires[i]) === 'entity') { if (disconnectEntity(m, wires[i])) d++; }
          else { if (disconnect(m, wires[i])) d++; }
        }
        sel = { nodes: [], wire: null, wires: [] };
        return (n + d) > 0;
      });
    }

    // ---- view ----
    function localPt(e) {
      var r = els.tlCanvas.getBoundingClientRect();
      return { x: e.clientX - r.left, y: e.clientY - r.top };
    }
    function worldPt(p) { return { x: (p.x - view.panX) / view.zoom, y: (p.y - view.panY) / view.zoom }; }
    function fit(opening) {
      var m = model(), c = els.tlCanvas;
      if (!m || !c) return;
      if (!c.clientWidth || !c.clientHeight) { needsFit = true; fitOpening = !!opening; return; }
      needsFit = false;
      view = opening === true ? openView(nodeRects(m), c.clientWidth, c.clientHeight, OPEN_ZOOM)
                              : fitView(nodeRects(m), c.clientWidth, c.clientHeight, 40);
      applyView();
    }
    function centerOn(cid) {
      var m = model(), o = m && nodeObj(m, cid), c = els.tlCanvas;
      if (!o || !c || !c.clientWidth) return;
      var s = SIZE[nodeKind(cid)];
      view.panX = c.clientWidth / 2 - (o.x + s.w / 2) * view.zoom;
      view.panY = c.clientHeight / 2 - (o.y + s.h / 2) * view.zoom;
      applyView();
    }
    function getView() { return { zoom: view.zoom, panX: view.panX, panY: view.panY }; }
    function setView(v) { if (v) { view = { zoom: v.zoom, panX: v.panX, panY: v.panY }; applyView(); } }

    // ---- open and close ----
    // A fresh model: ids, positions (kept from an earlier visit when given), empty history.
    function load(opts) {
      var m = model();
      if (!m) return;
      prepare(m);
      if (opts && opts.layout) applyLayout(m, opts.layout); else autoLayout(m);
      history.reset();
      editingTime = null; drag = null;
      sel = { nodes: [], wire: null, wires: [] };
      if (opts && opts.view) { view = { zoom: opts.view.zoom, panX: opts.view.panX, panY: opts.view.panY }; render(); }
      else { render(); fit(true); }
    }
    function unload() {
      history.reset(); sel = { nodes: [], wire: null, wires: [] }; drag = null; editingTime = null;
      if (els.tlWorld) els.tlWorld.innerHTML = '';
      updateToolbar();
    }

    // ---- pointer ----
    function onDown(e) {
      var m = model();
      if (!m) return;
      if (e.target.closest('input, textarea')) return;
      if (els.tlCanvas.focus) els.tlCanvas.focus({ preventScroll: true });
      var p = localPt(e);
      if (e.button === 1) { e.preventDefault(); drag = { kind: 'pan', sx: e.clientX, sy: e.clientY, px: view.panX, py: view.panY, moved: false, clear: false }; return; }
      if (e.button !== 0) return;
      e.preventDefault();
      var node = e.target.closest('.tl-node'), port = e.target.closest('.tl-port'), wire = e.target.closest('.tl-wire-g');
      if (node && port) {
        drag = { kind: 'wire', from: node.getAttribute('data-cid'), port: port.getAttribute('data-port'), sx: e.clientX, sy: e.clientY, moved: false };
        return;
      }
      if (node) { pressNode(node.getAttribute('data-cid'), e); return; }
      if (wire) {
        var wCid = wire.getAttribute('data-wire');
        if (e.shiftKey) toggleWire(wCid);
        else setSelection([], wCid);
        return;
      }
      if (e.shiftKey) { drag = { kind: 'marquee', a: p, b: p, base: sel.nodes.slice(), baseWires: sel.wires.slice(), moved: false }; return; }
      drag = { kind: 'pan', sx: e.clientX, sy: e.clientY, px: view.panX, py: view.panY, moved: false, clear: true };
    }
    function pressNode(cid, e) {
      var m = model(), was = isSelected(cid);
      if (e.shiftKey) toggle(cid);
      else if (!was) setSelection([cid], null);
      drag = { kind: 'node', cid: cid, sx: e.clientX, sy: e.clientY, moved: false, shift: e.shiftKey, was: was,
               timeHit: !!e.target.closest('.tl-time'), starts: {} };
      if (!isSelected(cid)) { drag.kind = 'none'; return; }
      for (var i = 0; i < sel.nodes.length; i++) {
        var o = nodeObj(m, sel.nodes[i]);
        if (o) drag.starts[sel.nodes[i]] = { x: o.x, y: o.y };
      }
    }
    function onMove(e) {
      if (!drag) return;
      var m = model();
      if (!m) { drag = null; return; }
      // A button released outside the window sends no mouseup here; end the gesture on the next move.
      if (e.buttons === 0) { onUp(e); return; }
      var ddx = e.clientX - (drag.sx || 0), ddy = e.clientY - (drag.sy || 0);
      if (drag.kind === 'pan') {
        if (!drag.moved && Math.abs(ddx) + Math.abs(ddy) < 3) return;
        drag.moved = true;
        view.panX = drag.px + ddx; view.panY = drag.py + ddy;
        els.tlCanvas.classList.add('tl-panning');
        applyView();
      } else if (drag.kind === 'node') {
        if (!drag.moved && Math.abs(ddx) + Math.abs(ddy) < 3) return;
        if (!drag.moved) { drag.moved = true; history.checkpoint(m, null); updateToolbar(); }
        var pos = groupDrag(drag.starts, drag.cid, ddx / view.zoom, ddy / view.zoom, snapOn, GRID);
        for (var c in pos) if (pos.hasOwnProperty(c)) {
          var o = nodeObj(m, c);
          if (!o) continue;
          o.x = Math.round(pos[c].x); o.y = Math.round(pos[c].y);
          var el = els.tlWorld.querySelector('.tl-node[data-cid="' + c + '"]');
          if (el) { el.style.left = o.x + 'px'; el.style.top = o.y + 'px'; }
        }
        renderWires();
      } else if (drag.kind === 'marquee') {
        drag.moved = true;
        drag.b = localPt(e);
        var a = drag.a, b = drag.b, mq = els.tlMarquee;
        mq.style.display = 'block';
        mq.style.left = Math.min(a.x, b.x) + 'px'; mq.style.top = Math.min(a.y, b.y) + 'px';
        mq.style.width = Math.abs(a.x - b.x) + 'px'; mq.style.height = Math.abs(a.y - b.y) + 'px';
      } else if (drag.kind === 'wire') {
        if (!drag.moved && Math.abs(ddx) + Math.abs(ddy) < 3) return;
        drag.moved = true;
        drawTempWire(localPt(e));
      }
    }
    function drawTempWire(p) {
      var m = model(), pp = portPos(m, drag.from, drag.port);
      if (!pp || !els.tlOverlay) return;
      var s = { x: pp.x * view.zoom + view.panX, y: pp.y * view.zoom + view.panY };
      var d = drag.port === 'out' ? wirePath(s.x, s.y, p.x, p.y) : wirePath(p.x, p.y, s.x, s.y);
      els.tlOverlay.innerHTML = '<path class="tl-wire tl-wire-temp" d="' + d + '"></path>';
    }
    function onUp(e) {
      if (!drag) return;
      var d = drag;
      drag = null;
      if (els.tlCanvas) els.tlCanvas.classList.remove('tl-panning');
      if (d.kind === 'pan') { if (!d.moved && d.clear) setSelection([], null); return; }
      if (d.kind === 'node') {
        if (!d.moved) {
          if (d.timeHit && !d.shift) { setSelection([d.cid], null); startTimeEdit(d.cid); }
          else if (!d.shift && d.was) setSelection([d.cid], null);
        } else render();
        return;
      }
      if (d.kind === 'marquee') {
        els.tlMarquee.style.display = 'none';
        if (!d.moved) return;
        var m = model();
        var a = worldPt(d.a), b = worldPt(d.b);
        var box = { x: Math.min(a.x, b.x), y: Math.min(a.y, b.y), w: Math.abs(a.x - b.x), h: Math.abs(a.y - b.y) };
        var hitNodes = [];
        nodeRects(m).forEach(function (r) { if (r.cid !== 'root' && rectsOverlap(r, box)) hitNodes.push(r.cid); });
        var pickedNodes = d.base.slice(), pickedWires = (d.baseWires || []).slice();
        if (hitNodes.length) {
          for (var hi = 0; hi < hitNodes.length; hi++) if (pickedNodes.indexOf(hitNodes[hi]) < 0) pickedNodes.push(hitNodes[hi]);
        } else {
          var hitWires = wiresInBox(m, box);
          for (var wi = 0; wi < hitWires.length; wi++) if (pickedWires.indexOf(hitWires[wi]) < 0) pickedWires.push(hitWires[wi]);
        }
        setSelection(pickedNodes, pickedWires);
        return;
      }
      if (d.kind === 'wire') { if (els.tlOverlay) els.tlOverlay.innerHTML = ''; finishWire(d, e); }
    }
    function nodeAt(e) {
      var hit = doc.elementFromPoint(e.clientX, e.clientY);
      var n = hit && hit.closest ? hit.closest('.tl-node') : null;
      return n && els.tlWorld.contains(n) ? n.getAttribute('data-cid') : null;
    }
    // Port gestures. Root out: click or drag to empty canvas adds an entity; drag onto an unconnected entity wires it.
    // Entity in: drag onto root wires an unconnected entity; drag to empty canvas disconnects it from the timeline.
    // Entity out: click adds a call after its last one, drag to empty canvas adds one there, drag onto a call wires it here.
    // Call in: drag onto an entity wires (or rewires) it there; drag to empty canvas disconnects it.
    function finishWire(d, e) {
      var m = model(), target = d.moved ? nodeAt(e) : null, tk = target ? nodeKind(target) : '';
      var inCanvas = els.tlCanvas.contains(doc.elementFromPoint(e.clientX, e.clientY));
      var wp = worldPt(localPt(e));
      var kind = nodeKind(d.from);
      if (kind === 'root' && d.port === 'out') {
        if (!d.moved) addEntityAt(null);
        else if (tk === 'entity') connectEntityTo(target);
        else if (!target && inCanvas) addEntityAt({ x: wp.x, y: wp.y - PORT_Y });
        return;
      }
      if (kind === 'entity' && d.port === 'in' && d.moved) {
        var t = findTab(m, d.from);
        if (tk === 'root' && t && t.loose) connectEntityTo(d.from);
        else if (!target && inCanvas && t && !t.loose) disconnectAll([d.from]);
        return;
      }
      if (kind === 'entity' && d.port === 'out') {
        if (!d.moved) addEventTo(d.from, null);
        else if (tk === 'event') connectTo(target, d.from);
        else if (!target && inCanvas) addEventTo(d.from, { x: wp.x, y: wp.y - PORT_Y });
        return;
      }
      if (kind === 'event' && d.port === 'in' && d.moved) {
        var f = findEvent(m, d.from);
        if (tk === 'entity') connectTo(d.from, target);
        else if (!target && inCanvas && f && f.tab) disconnectAll([d.from]);
      }
    }
    function onDblClick(e) {
      var node = e.target.closest('.tl-node');
      if (!node || e.target.closest('.tl-port, input')) return;
      selectOnly(node.getAttribute('data-cid'), { open: true });
    }
    function onWheel(e) {
      if (!model()) return;
      e.preventDefault();
      var dy = clamp(e.deltaMode === 1 ? e.deltaY * 16 : e.deltaY, -240, 240);
      var p = localPt(e);
      view = zoomAt(view, Math.exp(-dy * 0.0015), p.x, p.y);
      applyView();
    }
    function onContext(e) {
      var m = model();
      if (!m) return;
      e.preventDefault();
      var node = e.target.closest('.tl-node'), wire = e.target.closest('.tl-wire-g');
      var wp = worldPt(localPt(e)), items = [];
      if (node) {
        var cid = node.getAttribute('data-cid'), kind = nodeKind(cid);
        if (!isSelected(cid)) setSelection([cid], null);
        var many = sel.nodes.filter(function (c) { return c !== 'root'; });
        if (many.length > 1 || (many.length >= 1 && sel.wires.length > 0)) {
          var disc = disconnectableFromSelection(m);
          items.push({ label: 'Duplicate (' + many.length + ')', fn: function () { duplicate(many); } });
          if (disc.length) items.push({ label: 'Disconnect Wires (' + disc.length + ')', fn: function () { disconnectAll(disc); } });
          items.push({ label: 'Delete (' + many.length + ')', fn: function () { deleteSelection(); } });
        } else if (kind === 'root') {
          items.push({ label: 'Add Entity', fn: function () { addEntityAt(null); } });
          items.push({ label: 'Auto-Layout', fn: layoutAll });
          items.push({ label: 'Fit View', fn: fit });
        } else if (kind === 'entity') {
          var tf = findTab(m, cid);
          items.push({ label: 'Add Event Call', fn: function () { addEventTo(cid, null); } });
          items.push({ label: 'Use Current Selection', fn: function () { var tt = findTab(model(), cid); if (tt) host.useSelection(tt.tab); } });
          if (tf && !tf.loose) items.push({ label: 'Disconnect Wire', fn: function () { disconnectAll([cid]); } });
          else if (tf && tf.loose) items.push({ label: 'Connect to Timeline', fn: function () { connectEntityTo(cid); } });
          items.push({ label: 'Duplicate', fn: function () { duplicate([cid]); } });
          items.push({ label: 'Delete', fn: function () { remove([cid]); } });
        } else {
          var f = findEvent(m, cid);
          items.push({ label: 'Duplicate', fn: function () { duplicate([cid]); } });
          if (f && f.tab) items.push({ label: 'Disconnect Wire', fn: function () { disconnectAll([cid]); } });
          items.push({ label: 'Delete', fn: function () { remove([cid]); } });
        }
      } else if (wire) {
        var wcid = wire.getAttribute('data-wire');
        if ((sel.wires.length > 1 || sel.nodes.length > 0) && sel.wires.indexOf(wcid) >= 0) {
          var discW = disconnectableFromSelection(m);
          if (discW.length) items.push({ label: 'Disconnect Wires (' + discW.length + ')', fn: function () { disconnectAll(discW); } });
          if (sel.nodes.length) items.push({ label: 'Delete Selection', fn: function () { deleteSelection(); } });
        } else {
          setSelection([], wcid);
          items.push({ label: 'Disconnect', fn: function () { disconnectAll([wcid]); } });
        }
      } else {
        items.push({ label: 'Add Entity', fn: function () { addEntityAt({ x: wp.x, y: wp.y - PORT_Y }); } });
        items.push({ label: 'Add Event Call', fn: function () { addEventTo(null, { x: wp.x, y: wp.y - PORT_Y }); } });
        items.push({ label: 'Auto-Layout', fn: layoutAll });
        items.push({ label: 'Fit View', fn: fit });
      }
      if (items.length) host.contextMenu(e.pageX, e.pageY, items);
    }

    // Click-to-edit time on a call's node: Enter or leaving the field keeps the text, Escape drops it.
    function startTimeEdit(cid) {
      var m = model(), f = findEvent(m, cid);
      var node = f && els.tlWorld.querySelector('.tl-node[data-cid="' + cid + '"]');
      var badge = node && node.querySelector('.tl-time');
      if (!badge) return;
      var inp = doc.createElement('input');
      inp.type = 'text'; inp.className = 'tl-time-input'; inp.value = timeStr(f.ev.time);
      inp.setAttribute('aria-label', 'Event time in milliseconds; blank runs it with no delay');
      inp.setAttribute('autocomplete', 'off');
      badge.parentNode.replaceChild(inp, badge);
      editingTime = cid;
      var done = false;
      // Enter and Escape return the keyboard to the canvas; leaving the field leaves focus where it went.
      function finish(keep, refocus) {
        if (done) return;
        done = true;
        editingTime = null;
        var v = inp.value.trim();
        if (!keep || !setEventTime(cid, v)) render();
        if (refocus && els.tlCanvas.focus) els.tlCanvas.focus({ preventScroll: true });
      }
      inp.addEventListener('keydown', function (ev) {
        if (ev.key === 'Enter') { ev.preventDefault(); finish(true, true); }
        else if (ev.key === 'Escape') { ev.preventDefault(); ev.stopPropagation(); finish(false, true); }
      });
      inp.addEventListener('blur', function () { finish(true, false); });
      inp.focus(); inp.select();
    }

    // Keys while the canvas (or a non-text control in the editor) has focus. Returns true when used.
    function onKey(e) {
      if (!model()) return false;
      var k = e.key, ctrl = e.ctrlKey || e.metaKey;
      if (ctrl && !e.altKey && (k === 'z' || k === 'Z') && !e.shiftKey) { undo(); return true; }
      if (ctrl && !e.altKey && ((k === 'y' || k === 'Y') || ((k === 'z' || k === 'Z') && e.shiftKey))) { redo(); return true; }
      if (k === 'Delete' || k === 'Backspace') { deleteSelection(); return true; }
      if (k === 'Escape' && (sel.nodes.length || sel.wires.length)) { setSelection([], null); return true; }
      if (ctrl && (k === 'a' || k === 'A')) { setSelection(nodeRects(model()).map(function (r) { return r.cid; }).filter(function (c) { return c !== 'root'; }), null); return true; }
      return false;
    }

    return {
      mount: mount, load: load, unload: unload, render: render, inspect: inspect,
      select: function (cid, opts) { selectOnly(cid, opts); }, clear: function () { setSelection([], null); },
      selection: function () { return { nodes: sel.nodes.slice(), wire: sel.wire, wires: sel.wires.slice() }; },
      setSelection: function (nodes, wire) { setSelection(nodes || [], wire || null); },
      checkpoint: checkpoint, breakCoalesce: breakCoalesce, undo: undo, redo: redo,
      canUndo: function () { return history.canUndo(); }, canRedo: function () { return history.canRedo(); },
      addEntity: function () { return addEntityAt(null); }, addEventTo: addEventTo, addEventToMany: addEventToMany, remove: remove, duplicate: duplicate,
      disconnect: disconnectAll, connect: connectTo, connectEntity: connectEntityTo, deleteSelection: deleteSelection,
      shiftSelected: shiftSelected, setSelectedTime: setSelectedTime, setEventTime: setEventTime,
      autoLayout: layoutAll, fit: fit, centerOn: centerOn, getView: getView, setView: setView,
      setInspector: setInspector, inspectorOpen: function () { return inspectorOpen; },
      snapEnabled: function () { return snapOn; }, setSnap: function (on) { snapOn = !!on; updateToolbar(); },
      onKey: onKey, editingTime: function () { return editingTime; }
    };
  }

  return {
    GRID: GRID, SIZE: SIZE, PORT_Y: PORT_Y, LAYOUT: LAYOUT, ZOOM_MIN: ZOOM_MIN, ZOOM_MAX: ZOOM_MAX, LANES: LANES,
    snap: snap, timeStr: timeStr, timeIsBlank: timeIsBlank, timeKey: timeKey, timeText: timeText, timeSaves: timeSaves,
    addTime: addTime, chronoOrder: chronoOrder, nodeKind: nodeKind, prepare: prepare, eachTab: eachTab, eachEvent: eachEvent,
    findEvent: findEvent, findTab: findTab, nodeObj: nodeObj, connect: connect, disconnect: disconnect,
    connectEntity: connectEntity, disconnectEntity: disconnectEntity,
    addEntity: addEntity, addEvent: addEvent, removeNodes: removeNodes, duplicateNodes: duplicateNodes,
    groupDrag: groupDrag, shiftTimes: shiftTimes, setTimes: setTimes, autoLayout: autoLayout, nodeRects: nodeRects,
    rectsOverlap: rectsOverlap, captureLayout: captureLayout, applyLayout: applyLayout, zoomAt: zoomAt,
    fitView: fitView, openView: openView, wireControls: wireControls, wirePath: wirePath,
    wireOverlapsRect: wireOverlapsRect, wiresInBox: wiresInBox, portPos: portPos, argSummary: argSummary, summary: summary,
    chronoRank: chronoRank, contentKey: contentKey, snapshot: snapshot, restore: restore,
    createHistory: createHistory, createView: createView
  };
})();

if (typeof module !== 'undefined' && module.exports) module.exports = timelineCanvas;
