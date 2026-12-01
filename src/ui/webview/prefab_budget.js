/* What a prefab adds to the SnapMap editor's limits. Pure (no DOM); browser global + CommonJS test export. ASCII.
   The editor sums one 12-int block per counted thing (FIELDS) and compares the sum with its limits. A placed
   entity costs its palette row's sedef `limits` block (network 0 when network-static; 1 entity, 1 render model and
   1 network with no palette row); a placed module costs its own, template and VIEW-automation blocks plus the 50 KB
   base of its bucket. The backend sends the blocks once per palette build (backend/budget_table.c). */
var prefabBudget = (function () {
  var FIELDS = ['editorModels', 'entities', 'renderModels', 'lights', 'network', 'thinks', 'worldAreas',
                'decals', 'renderKB', 'collisionKB', 'generalKB', 'numAI'];
  var ENTITIES = 1, RENDER_MODELS = 2, LIGHTS = 3, NETWORK = 4, WORLD_AREAS = 6, DECALS = 7,
      RENDER_KB = 8, COLLISION_KB = 9, GENERAL_KB = 10, NUM_AI = 11;
  var BUCKET_BASE_KB = 50, AUTO_VIEW = 3;
  var TIMELINE_ROW = 'custom/timeline', TIMELINE_CLASS = 'idTarget_Timeline', UNKNOWN_INHERIT = 'snapmaps/unknown';
  var METERS = ['network', 'objects', 'memory', 'demons', 'decals'];
  var LABELS = {network:'NETWORK', objects:'OBJECTS', memory:'MEMORY', demons:'DEMONS', decals:'DECALS'};

  function zero() { return [0,0,0,0,0,0,0,0,0,0,0,0]; }
  function block(v) {
    var out = zero();
    if (!v || typeof v.length !== 'number') return out;
    for (var i = 0; i < 12; i++) { var n = Number(v[i]); out[i] = isFinite(n) ? n : 0; }
    return out;
  }
  function add(into, v) { for (var i = 0; i < 12; i++) into[i] += Number(v[i]) || 0; return into; }

  function leaf(name) {
    var s = String(name || ''), slash = s.lastIndexOf('/');
    if (slash >= 0) s = s.slice(slash + 1);
    return s.slice(-5) === '.decl' ? s.slice(0, -5) : s;
  }

  // A module's table entry by full decl name, by its leaf, or by a leaf with a numeric "N_" prefix.
  function findModule(table, name) {
    var mods = table && table.modules || {}, aliases = table && table.aliases || {};
    if (Object.prototype.hasOwnProperty.call(mods, name)) return mods[name];
    var l = leaf(name), candidates = [l, l.replace(/^\d+_/, '')];
    for (var i = 0; i < candidates.length; i++) {
      var full = aliases[candidates[i]];
      if (full && Object.prototype.hasOwnProperty.call(mods, full)) return mods[full];
    }
    return null;
  }

  // The palette row a scene entity binds to: the first row with its inherit, except a timeline,
  // which the product rebinds to its own tile.
  function rowFor(table, className, inherit) {
    var sedefs = table && table.sedefs || {}, inherits = table && table.inherits || {};
    if (inherit === UNKNOWN_INHERIT && className === TIMELINE_CLASS && sedefs[TIMELINE_ROW]) return sedefs[TIMELINE_ROW];
    var name = Object.prototype.hasOwnProperty.call(inherits, inherit) ? inherits[inherit] : null;
    return name && sedefs[name] ? sedefs[name] : null;
  }

  function entityParts(raw) {
    var def = raw && raw.entityDef ? raw.entityDef : (raw || {});
    var edit = def.state && def.state.edit ? def.state.edit : (raw && raw.edit) || {};
    return {className: typeof def.className === 'string' ? def.className : '',
            inherit: typeof def.inherit === 'string' ? def.inherit : '', edit: edit};
  }

  // One scene entity's block, or null for a palette miss.
  function entityBlock(table, raw) {
    var p = entityParts(raw), row = rowFor(table, p.className, p.inherit);
    if (!row) return null;
    return addRow(zero(), row, p.edit);
  }

  /* A palette row's block added in place, network 0 when the entity (or, unsaved, the row) is network-static. */
  function addRow(into, row, edit) {
    var l = row.l, isStatic = typeof edit.isNetworkStatic === 'boolean' ? edit.isNetworkStatic : !!row.ns;
    if (l && typeof l.length === 'number')
      for (var i = 0; i < 12; i++) { var n = Number(l[i]); if (isFinite(n) && !(isStatic && i === NETWORK)) into[i] += n; }
    return into;
  }

  // The editor's layer filter for a module bucket: the instance layerMask OR the snapLayers autoView
  // mask. Without the snapLayers decl the backend counts every layer, and so does this.
  function autoViewMask(table) {
    var l = table && table.layers;
    return l && l.source === 'decl' && isFinite(l.autoView) ? (l.autoView >>> 0) : 0xffffffff;
  }
  function overlaps(a, b) { return ((a >>> 0) & (b >>> 0)) !== 0; }
  function layerMaskOf(raw) {
    var m = raw && typeof raw.layerMask === 'number' ? raw.layerMask : 1;
    return m >>> 0;
  }

  /* A module's block: own + template + VIEW + the bucket's 50 KB. With a saved instance layerMask and the
     backend's per-mask groups, the template and VIEW parts are filtered by that mask, as the editor does;
     otherwise the backend's blocks, filtered with the palette default mask, are used. */
  function moduleBlock(entry, layerMask, table) {
    var b = add(zero(), block(entry.own));
    if (typeof layerMask === 'number' && Array.isArray(entry.parts)) {
      var filter = (layerMask | autoViewMask(table)) >>> 0;
      b[GENERAL_KB] += BUCKET_BASE_KB;   /* the template block's own base */
      for (var i = 0; i < entry.parts.length; i++) {
        var p = entry.parts[i];
        if (p && overlaps(p[0], filter)) add(b, block(p[2]));
      }
    } else add(add(b, block(entry.templ)), block(entry.view));
    b[GENERAL_KB] += BUCKET_BASE_KB;
    return b;
  }

  /* entities: raw prefab scene entities; modules: decl names or {name, layerMask}. opts.entityModule[i] is entity
     i's module index (-1 for the global group, counted on every layer). opts.skipView leaves out a module
     prefab's VIEW-automation scene entities, which the module's own view block already counts.

     The editor counts every placed thing on its own (one block each, nothing shared between two instances of a
     row or a module), and so does this; what is shared is only the arithmetic. Each entity is one row lookup and
     an in-place add, and a module's block is worked out once per (decl, saved layer mask) and added for every
     instance of it, so N entities over M modules of U kinds cost O(N + M + U x parts), never N x M.
     Returns {block, misses, unknownModules, filtered, parts}: parts splits the block into the modules' own share
     and the scene entities', with the counts behind them. */
  function sum(entities, modules, table, opts) {
    var total = zero(), misses = [], unknown = [], seenMiss = {}, seenUnknown = {}, filtered = 0;
    var list = Array.isArray(entities) ? entities : [], mods = Array.isArray(modules) ? modules : [];
    var skipView = !!(opts && opts.skipView), owner = opts && Array.isArray(opts.entityModule) ? opts.entityModule : null;
    var auto = autoViewMask(table), base = (1 | auto) >>> 0;
    var entityTotal = zero(), counted = 0, skippedView = 0;
    /* Each module instance's entity filter, read once: its saved layerMask | autoView, or the palette default. */
    var filters = null;
    if (owner) {
      filters = new Array(mods.length);
      for (var f = 0; f < mods.length; f++) {
        var fm = mods[f];
        filters[f] = fm && typeof fm === 'object' && typeof fm.layerMask === 'number' ? (fm.layerMask | auto) >>> 0 : base;
      }
    }
    for (var i = 0; i < list.length; i++) {
      var pv = entityParts(list[i]), rv = rowFor(table, pv.className, pv.inherit);
      if (skipView && rv && rv.auto === AUTO_VIEW) { skippedView++; continue; }
      var filter = base;
      if (owner) {
        var mi = owner[i];
        if (mi === undefined || mi < 0) filter = 0xffffffff;
        else if (mi < filters.length) filter = filters[mi];
      }
      if (!overlaps(layerMaskOf(list[i]), filter)) { filtered++; continue; }
      counted++;
      if (rv) { addRow(entityTotal, rv, pv.edit); continue; }
      entityTotal[ENTITIES] += 1; entityTotal[RENDER_MODELS] += 1; entityTotal[NETWORK] += 1;
      var key = pv.inherit || '(no inherit)';
      if (!seenMiss[key]) { seenMiss[key] = 1; misses.push(key); }
    }
    var moduleTotal = zero(), memo = {}, placed = 0, kinds = 0;
    for (var m = 0; m < mods.length; m++) {
      var mod = mods[m], isObj = mod && typeof mod === 'object';
      var name = typeof mod === 'string' ? mod : (isObj && mod.name) || '';
      var mask = isObj && typeof mod.layerMask === 'number' ? mod.layerMask >>> 0 : -1;
      var mk = name + '\u0000' + mask, b = Object.prototype.hasOwnProperty.call(memo, mk) ? memo[mk] : undefined;
      if (b === undefined) {
        var entry = findModule(table, name);
        b = memo[mk] = entry ? moduleBlock(entry, mask >= 0 ? mask : undefined, table) : null;
        if (b) kinds++;
      }
      if (b) { add(moduleTotal, b); placed++; }
      else if (!seenUnknown[name]) { seenUnknown[name] = 1; unknown.push(name); }
    }
    add(add(total, moduleTotal), entityTotal);
    return {block: total, misses: misses, unknownModules: unknown, filtered: filtered,
            parts: {modules: moduleTotal, entities: entityTotal, moduleCount: placed, moduleKinds: kinds,
                    entityCount: counted, viewEntities: skippedView}};
  }

  /* What a module prefab file installs: its instances (name, saved layerMask, origin [x,y,z] and orientation code,
     relative to the first) and, per scene entity, the instance whose instanceEntities group holds its uniqueId
     (-1 for the global group). One pass over the groups and one over the entities, through a uniqueId index. */
  function num(v) { v = Number(v); return isFinite(v) ? v : 0; }
  function moduleScene(doc) {
    var inst = doc && Array.isArray(doc.instances) ? doc.instances : [];
    var modules = inst.map(function (i) {
      var o = i && i.origin || {};
      return {name: (i && i.moduleName) || '', layerMask: i && typeof i.layerMask === 'number' ? i.layerMask : undefined,
              origin: [num(o.x), num(o.y), num(o.z)], orientation: i && typeof i.orientation === 'number' ? i.orientation : 0};
    });
    var groups = doc && doc.instanceEntities || {}, keys = Array.isArray(groups.keyValues) ? groups.keyValues : [];
    var values = Array.isArray(groups.values) ? groups.values : [], byId = Object.create(null);
    for (var k = 0; k + 1 < keys.length && k < modules.length; k++)
      for (var v = Math.max(0, keys[k] | 0); v < keys[k + 1] && v < values.length; v++) byId[values[v]] = k;
    var list = doc && Array.isArray(doc.entities) ? doc.entities : [];
    var owner = new Array(list.length);
    for (var e = 0; e < list.length; e++) {
      var id = list[e] && list[e].uniqueId;
      owner[e] = id in byId ? byId[id] : -1;
    }
    return {entities: list, modules: modules, entityModule: owner};
  }

  function ratio(n, d) { return d > 0 ? n / d : (n > 0 ? Infinity : 0); }

  // The five HUD meters for a usage block: the editor's own ratios (FUN_141183880).
  function meterRatios(u, l) {
    return {
      network: ratio(u[NETWORK], l[NETWORK]),
      objects: Math.max(ratio(u[ENTITIES], l[ENTITIES]),
                        ratio(u[RENDER_KB] + u[COLLISION_KB] + u[GENERAL_KB], l[RENDER_KB] + l[COLLISION_KB] + l[GENERAL_KB])),
      memory: Math.max(ratio(u[RENDER_MODELS], l[RENDER_MODELS]), ratio(u[LIGHTS], l[LIGHTS]),
                       ratio(u[WORLD_AREAS], l[WORLD_AREAS]), ratio(u[DECALS], l[DECALS])),
      demons: ratio(u[NUM_AI], l[NUM_AI]),
      decals: ratio(u[DECALS], l[DECALS])
    };
  }

  // "Limits reached": network, objects or memory at 1.0, or more than the demon limit.
  function reachedBy(r) { return r.network >= 1 || r.objects >= 1 || r.memory >= 1 || r.demons > 1; }
  function meterReached(name, value) { return name === 'demons' ? value > 1 : value >= 1; }

  /* A meter's colour in Prefab Details: 'ok' below WARN_AT (75%), 'warn' up to the limit, 'over' at or past it.
     DEMONS at exactly 100% is 'over' because no demon fits after it, though the editor's flag waits for the 65th. */
  var WARN_AT = 0.75, OVER_AT = 1;
  function meterLevel(r) {
    if (!(r < OVER_AT)) return isNaN(r) ? 'ok' : 'over';
    return r >= WARN_AT ? 'warn' : 'ok';
  }

  /* meters(addBlock, usage, limits[, held]). held: the prefab is held in the 3D view; the editor's usage already
     counts it, so "Map after" is the live usage itself and the prefab is never added twice. */
  function meters(addBlock, usage, limits, held) {
    var l = block(limits), u = block(usage), after = held ? block(usage) : add(block(usage), addBlock);
    var rAdd = meterRatios(addBlock, l), rBefore = meterRatios(u, l), rAfter = meterRatios(after, l), out = {};
    for (var i = 0; i < METERS.length; i++) {
      var k = METERS[i];
      out[k] = {add: rAdd[k], before: rBefore[k], after: rAfter[k], reached: meterReached(k, rAfter[k]),
                level: meterLevel(rAfter[k]), held: !!held};
    }
    return {meters: out, reached: reachedBy(rAfter), after: after, held: !!held};
  }

  /* compute(entities, modules, table[, live[, opts]]) -> {block, meters, reached, misses, unknownModules}.
     live: {limits, usage} from the latest budgetUsage, else the table's own snapshot. */
  function compute(entities, modules, table, live, opts) {
    var s = sum(entities, modules, table || {}, opts);
    var limits = live && live.limits || table && table.limits, usage = live && live.usage || table && table.usage;
    var m = meters(s.block, usage, limits);
    return {block: s.block, meters: m.meters, reached: m.reached, misses: s.misses, unknownModules: s.unknownModules,
            filtered: s.filtered};
  }

  // A meter value as the HUD's percentage, one decimal; a nonzero amount below 0.05% reads "<0.1%",
  // and an amount against a zero limit "over 100%".
  function formatPercent(r) {
    if (!isFinite(r)) return 'over 100%';
    var pct = r * 100;
    if (pct > 0 && pct < 0.05) return '<0.1%';
    return pct.toFixed(1) + '%';
  }

  // The raw units behind each meter, for the row's tooltip.
  function rawText(name, b) {
    switch (name) {
      case 'network': return b[NETWORK] + ' network';
      case 'objects': return b[ENTITIES] + ' entities, ' + (b[RENDER_KB] + b[COLLISION_KB] + b[GENERAL_KB]) + ' KB memory';
      case 'memory': return b[RENDER_MODELS] + ' render models, ' + b[LIGHTS] + ' lights, ' + b[DECALS] + ' decals';
      case 'demons': return b[NUM_AI] + ' demons';
      case 'decals': return b[DECALS] + ' decals';
    }
    return '';
  }

  /* A bounded memo: get(key) / set(key, value), least recently used dropped first. A Map keeps insertion
     order, so a hit moves to the back and the front is the oldest: O(1) either way. */
  function createCache(limit) {
    var map = new Map();
    limit = Math.max(1, limit | 0);
    return {
      get: function (k) {
        if (!map.has(k)) return undefined;
        var v = map.get(k); map.delete(k); map.set(k, v);
        return v;
      },
      set: function (k, v) {
        map.delete(k); map.set(k, v);
        while (map.size > limit) map.delete(map.keys().next().value);
      },
      size: function () { return map.size; },
      clear: function () { map.clear(); }
    };
  }

  return {FIELDS: FIELDS, METERS: METERS, LABELS: LABELS, BUCKET_BASE_KB: BUCKET_BASE_KB, WARN_AT: WARN_AT, OVER_AT: OVER_AT,
          meterLevel: meterLevel,
          compute: compute, sum: sum, meters: meters, meterRatios: meterRatios, reachedBy: reachedBy,
          entityBlock: entityBlock, moduleBlock: moduleBlock, moduleScene: moduleScene, findModule: findModule, leaf: leaf,
          formatPercent: formatPercent, rawText: rawText, createCache: createCache};
})();

if (typeof module !== 'undefined' && module.exports) module.exports = prefabBudget;
