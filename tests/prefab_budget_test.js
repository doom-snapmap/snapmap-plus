/* The Prefabs tab's Limits arithmetic (prefab_budget.js) against editor rows of build 13954591, plus the page
   contract: one scene parse shared with the preview, Limits under the preview, requests only for the selection. */
'use strict';
const fs = require('fs');
const path = require('path');
const root = path.join(__dirname, '..');
const budget = require(path.join(root, 'src', 'ui', 'webview', 'prefab_budget.js'));
const html = fs.readFileSync(path.join(root, 'src', 'ui', 'webview', 'mockup.html'), 'utf8').replace(/\r\n/g, '\n');
const pfJs = fs.readFileSync(path.join(root, 'src', 'ui', 'webview', 'prefabs_tab.js'), 'utf8').replace(/\r\n/g, '\n');
const viewport = fs.readFileSync(path.join(root, 'src', 'ui', 'webview', 'prefab_viewport.js'), 'utf8');
const hostFixture = require('./host_fixture.js');
const host = hostFixture.readHostSources();
let failures = 0;
function check(ok, message) { if (!ok) { console.error('[FAIL] ' + message); failures++; } }
function same(a, b) { return JSON.stringify(a) === JSON.stringify(b); }
function near(a, b) { return Math.abs(a - b) < 1e-9; }

const LIMITS = [768, 14284, 10384, 2038, 672, 1000, 8192, 8192, 0, 0, 500000, 64];
const USAGE = [32, 67, 91, 1, 30, 0, 1, 0, 1552, 12, 2545, 0];   /* test1 baseline */
const C90 = 'maps/modules/ind_connections/c_ind_90.decl';
const table = {
  gen: 3, limits: LIMITS, usage: USAGE, reached: 0,
  layers: {autoView: 0x20000, sound: 0x400000, source: 'decl'},
  sedefs: {
    'unknown/unknown': {l: [0, 1, 2, 0, 1, 0, 0, 0, 0, 0, 50, 0], auto: 0, ns: 0},
    'custom/timeline': {l: [0, 1, 2, 0, 1, 0, 0, 0, 0, 0, 50, 0], auto: 1, ns: 0},
    'demons/imp_enc': {l: [1, 1, 2, 0, 1, 0, 0, 0, 0, 0, 1500, 1], auto: 0, ns: 0},
    'prop/new/crate01': {l: [1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 25, 0], auto: 0, ns: 0},
    'volume/blocking': {l: [0, 1, 1, 0, 1, 0, 0, 0, 0, 0, 10, 0], auto: 0, ns: 1},
    'fx/decal': {l: [0, 1, 2, 0, 0, 0, 0, 1, 0, 0, 25, 0], auto: 0, ns: 0},
    'light/point': {l: [0, 1, 2, 1, 0, 0, 0, 0, 0, 0, 50, 0], auto: 3, ns: 0},
    'visblockers/cap': {l: [1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 25, 0], auto: 0, ns: 0}
  },
  inherits: {
    'snapmaps/unknown': 'unknown/unknown',
    'snapmaps/placeablesnapaiencounter/imp': 'demons/imp_enc',
    'snapmaps/props/new/crate01': 'prop/new/crate01',
    'snapmaps/volume/blocking': 'volume/blocking',
    'snapmaps/fx/decal_coop': 'fx/decal',
    'snapmaps/light/dynamic_point': 'light/point',
    'snapmaps/visblockers/industrial/cap_04': 'visblockers/cap'
  },
  modules: {},
  aliases: {c_ind_90: C90}
};
/* c_ind_90: 1 floor, 8 walls, 2 portals; card KB 2926/808/50; GAME soundenv, spawnnode, 3 flight (template
   block 50 + 250 KB, 2 entities); VIEW light/probe, light/point, speaker on the filter mask 0x420001. */
table.modules[C90] = {own: [0, 0, 33, 0, 0, 0, 0, 0, 2926, 808, 50, 0], templ: [0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 300, 0],
                      view: [0, 3, 6, 1, 1, 0, 0, 0, 0, 0, 150, 0], mask: 0x420001,
                      parts: [[0x1, 0, [0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 250, 0]],
                              [0x20000, 1, [0, 2, 4, 1, 0, 0, 0, 0, 0, 0, 100, 0]],
                              [0x400000, 1, [0, 1, 2, 0, 1, 0, 0, 0, 0, 0, 50, 0]],
                              [0x4, 1, [0, 4, 8, 4, 0, 0, 0, 0, 0, 0, 200, 0]],
                              [0x800000, 1, [0, 7, 14, 0, 0, 0, 0, 7, 0, 0, 175, 0]],
                              [0x2, 2, [0, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0]]]};

function ent(inherit, className, edit) {
  return {entityDef: {className: className || 'idEntity', inherit: inherit, state: {edit: edit || {}}}};
}

/* Single rows reproduce the measured placement deltas. */
check(same(budget.sum([ent('snapmaps/placeablesnapaiencounter/imp')], [], table).block, [1, 1, 2, 0, 1, 0, 0, 0, 0, 0, 1500, 1]), 'imp_enc');
check(same(budget.sum([ent('snapmaps/props/new/crate01')], [], table).block, [1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 25, 0]), 'crate01');
check(same(budget.sum([ent('snapmaps/volume/blocking', 'idVolume_Blocking')], [], table).block, [0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 10, 0]),
      'a Blocking Box is network-static by default');
check(same(budget.sum([ent('snapmaps/volume/blocking', 'idVolume_Blocking', {isNetworkStatic: false})], [], table).block,
           [0, 1, 1, 0, 1, 0, 0, 0, 0, 0, 10, 0]), 'an explicit isNetworkStatic false restores the network cost');
check(same(budget.sum([ent('snapmaps/props/new/crate01', 'idProp_Coop', {isNetworkStatic: true})], [], table).block,
           [1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 25, 0]), 'an explicit isNetworkStatic true removes it');
check(same(budget.sum([ent('snapmaps/unknown', 'idTarget_Timeline')], [], table).block, [0, 1, 2, 0, 1, 0, 0, 0, 0, 0, 50, 0]),
      'a timeline binds to the Timeline tile');

/* An object prefab: the column sum, nothing per prefab. */
const objects = [ent('snapmaps/placeablesnapaiencounter/imp'), ent('snapmaps/props/new/crate01'),
                 ent('snapmaps/volume/blocking', 'idVolume_Blocking'), ent('snapmaps/fx/decal_coop')];
const obj = budget.compute(objects, [], table);
check(same(obj.block, [2, 4, 6, 0, 2, 0, 0, 1, 0, 0, 1560, 1]), 'object prefab block');
check(!obj.misses.length && !obj.unknownModules.length, 'object prefab has no unknowns');

/* A palette miss costs 1 entity, 1 render model, 1 network and is named once. */
const miss = budget.compute([ent('snapmaps/not/a/row'), ent('snapmaps/not/a/row'), {}], [], table);
check(same(miss.block, [0, 3, 3, 0, 3, 0, 0, 0, 0, 0, 0, 0]), 'misses cost 1/1/1 each');
check(same(miss.misses, ['snapmaps/not/a/row', '(no inherit)']), 'misses are listed once');

/* A module prefab: own + template + view + the bucket's 50 KB, plus the scene's own entities. */
const mod = budget.compute([ent('snapmaps/visblockers/industrial/cap_04', 'idSnapMapCapEntity'),
                            ent('snapmaps/light/dynamic_point', 'idLight')],
                           [C90], table, null, {skipView: true});
check(same(mod.block, [1, 6, 40, 1, 1, 0, 0, 0, 2926, 808, 575, 0]), 'module prefab block, VIEW entity counted once');
const modNoSkip = budget.sum([ent('snapmaps/light/dynamic_point', 'idLight')], [C90], table);
check(modNoSkip.block[3] === 2, 'without skipView a VIEW row in the scene counts again');
check(same(budget.sum([], ['c_ind_90'], table).block, budget.sum([], [C90], table).block), 'module found by leaf');
check(same(budget.sum([], ['0_c_ind_90'], table).block, budget.sum([], [C90], table).block), 'module found by a numbered leaf');
const unk = budget.compute([], ['maps/modules/x/not_resident.decl', 'maps/modules/x/not_resident.decl'], table);
check(same(unk.unknownModules, ['maps/modules/x/not_resident.decl']) && same(unk.block, [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]),
      'an unknown module is reported once and adds nothing');
check(budget.leaf('maps/modules/ind_dlc/ind_totally_blank_room_4x.decl') === 'ind_totally_blank_room_4x', 'leaf');

/* A module prefab file: each entity is filtered by its instance's saved layerMask | autoView, and the module's
   template groups by the same mask (a door on the disabled layer 0x1000000 is not counted). */
const fileDoc = {
  instances: [{moduleName: C90, layerMask: 1}, {moduleName: C90, layerMask: 0x400001}],
  instanceEntities: {keyValues: [0, 2, 3, 4], values: [10, 11, 12, 13]},
  entities: [Object.assign(ent('snapmaps/visblockers/industrial/cap_04', 'idSnapMapCapEntity'), {uniqueId: 10, layerMask: 1}),
             Object.assign(ent('snapmaps/props/new/crate01'), {uniqueId: 11, layerMask: 0x1000000}),
             Object.assign(ent('snapmaps/props/new/crate01'), {uniqueId: 12, layerMask: 0x400000}),
             Object.assign(ent('snapmaps/props/new/crate01'), {uniqueId: 13, layerMask: 0x1000000})]
};
const ms = budget.moduleScene(fileDoc);
check(same(ms.entityModule, [0, 0, 1, -1]) && ms.modules[1].layerMask === 0x400001, 'module scene membership');
const filtered = budget.sum(ms.entities, ms.modules, table, {skipView: true, entityModule: ms.entityModule});
/* instance 0 (mask 1): own 33 + groups 0x1 and 0x20000 + bucket; instance 1 adds the 0x400000 group. */
const inst0 = [0, 4, 37, 1, 0, 0, 0, 0, 2926, 808, 50 + 50 + 250 + 100 + 50, 0];
const inst1 = [0, 5, 39, 1, 1, 0, 0, 0, 2926, 808, 50 + 50 + 250 + 100 + 50 + 50, 0];
const cap = [1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 25, 0], crate = [1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 25, 0];
const want = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
[inst0, inst1, cap, crate, crate].forEach(function (b) { for (let i = 0; i < 12; i++) want[i] += b[i]; });
check(same(filtered.block, want), 'layer filters: the disabled-layer crate in a module drops, the global one counts');
check(filtered.filtered === 1, 'one entity filtered out');
check(budget.sum([Object.assign(ent('snapmaps/props/new/crate01'), {layerMask: 0x1000000})], [], table).filtered === 1,
      'an object prefab entity on a layer no room counts is dropped');
check(same(budget.sum([], [{name: C90}], table).block, budget.sum([], [C90], table).block),
      'without a saved mask the palette default blocks are used');

/* Meter formulas: the HUD ratios. */
const r = budget.meterRatios(USAGE, LIMITS);
check(near(r.network, 30 / 672), 'NETWORK = network / limit');
check(near(r.objects, (1552 + 12 + 2545) / 500000), 'OBJECTS = max(entities, KB sum over the KB limit sum)');
check(near(r.memory, 91 / 10384), 'MEMORY = max(models, lights, world areas, decals)');
check(r.demons === 0 && r.decals === 0, 'DEMONS and DECALS');
const ents = budget.meterRatios([0, 14284, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], LIMITS);
check(ents.objects === 1, 'OBJECTS takes the entity ratio when it is larger');
const lights = budget.meterRatios([0, 0, 10, 2038, 0, 0, 1, 0, 0, 0, 0, 0], LIMITS);
check(lights.memory === 1, 'MEMORY takes the light ratio when it is larger');
check(near(obj.meters.demons.add, 1 / 64) && near(obj.meters.network.before, 30 / 672) &&
      near(obj.meters.network.after, 32 / 672), 'meter add, before and after');
check(near(mod.meters.objects.after, (1552 + 12 + 2545 + 2926 + 808 + 575) / 500000), 'objects after a module');

/* The reached rule: network, objects, memory at 1.0; demons only past the limit. */
check(!budget.reachedBy({network: 0.99, objects: 0, memory: 0, demons: 1}), '64 demons are allowed');
check(budget.reachedBy({network: 0, objects: 0, memory: 0, demons: 65 / 64}), '65 demons reach the limit');
check(budget.reachedBy({network: 1, objects: 0, memory: 0, demons: 0}), 'network at the limit');
check(budget.reachedBy({network: 0, objects: 1, memory: 0, demons: 0}), 'objects at the limit');
check(budget.reachedBy({network: 0, objects: 0, memory: 1, demons: 0}), 'memory at the limit');
const full = budget.compute([ent('snapmaps/props/new/crate01')], [], table,
                            {limits: LIMITS, usage: [0, 0, 0, 0, 671, 0, 0, 0, 0, 0, 0, 64]});
check(full.reached && full.meters.network.reached && !full.meters.demons.reached, 'the 672nd network object reaches the limit');
const demons = budget.compute([ent('snapmaps/placeablesnapaiencounter/imp')], [], table,
                              {limits: LIMITS, usage: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 64]});
check(demons.reached && demons.meters.demons.reached, 'the 65th demon reaches the limit');

/* The "Map after" colour: below 75% ok (blue), 75% up to the limit warn (yellow), 100% and over red. */
check(budget.WARN_AT === 0.75 && budget.OVER_AT === 1, 'colour thresholds are 75% and 100%');
check(budget.meterLevel(0) === 'ok' && budget.meterLevel(0.749) === 'ok' && budget.meterLevel(0.7499999) === 'ok',
      'below 75% is ok');
check(budget.meterLevel(0.75) === 'warn' && budget.meterLevel(0.9) === 'warn' && budget.meterLevel(0.9999) === 'warn',
      '75% up to the limit is warn');
check(budget.meterLevel(1) === 'over' && budget.meterLevel(1.5) === 'over' && budget.meterLevel(Infinity) === 'over',
      'the limit and past it is over');
check(budget.meterLevel(NaN) === 'ok', 'a meter with no reading is not coloured as a warning');
check(full.meters.network.level === 'over' && demons.meters.demons.level === 'over',
      'every reached meter is red');
['network', 'objects', 'memory', 'decals'].forEach(function (k) {
  [0.5, 0.75, 0.99, 1, 1.2].forEach(function (r) {
    var m = {network: 0, objects: 0, memory: 0, demons: 0, decals: 0}; m[k] = r;
    check(budget.reachedBy(m) === (k !== 'decals' && budget.meterLevel(r) === 'over'),
          k + ' at ' + r + ': red exactly when the editor reports the limit reached');
  });
});
const sixtyFour = budget.compute([], [], table, {limits: LIMITS, usage: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 64]});
check(sixtyFour.meters.demons.level === 'over' && !sixtyFour.meters.demons.reached && !sixtyFour.reached,
      '64 of 64 demons is red (no demon fits after it) without the editor reporting the limit reached');
const nearly = budget.compute([ent('snapmaps/props/new/crate01')], [], table,
                              {limits: LIMITS, usage: [0, 0, 0, 0, 503, 0, 0, 0, 0, 0, 0, 0]});
check(nearly.meters.network.after === 504 / 672 && nearly.meters.network.level === 'warn' &&
      nearly.meters.objects.level === 'ok', 'a meter crossing 75% turns yellow');

/* Formatting and the bounded memo. */
check(budget.formatPercent(30 / 672) === '4.5%' && budget.formatPercent(0) === '0.0%' &&
      budget.formatPercent(1 / 8192) === '<0.1%' && budget.formatPercent(Infinity) === 'over 100%', 'percent format');
check(budget.rawText('objects', obj.block) === '4 entities, 1560 KB memory', 'raw tooltip text');
const cache = budget.createCache(2);
cache.set('a', 1); cache.set('b', 2); cache.get('a'); cache.set('c', 3);
check(cache.get('a') === 1 && cache.get('b') === undefined && cache.get('c') === 3 && cache.size() === 2, 'LRU cache');

/* Page contract. */
check(html.includes('id="pcLimits"') && html.indexOf('id="pcPreview"') < html.indexOf('id="pcLimits"') &&
      html.indexOf('id="pcLimits"') < html.indexOf('for="pcName"'), 'Limits sits under the preview, above Name');
check(html.includes('>Limits</div>') && html.includes('id="pcLimitsDetails"') && html.includes('<summary>Details</summary>'),
      'Limits heading and collapsible Details');
{
  const sect = html.slice(html.indexOf('id="pcLimits"'), html.indexOf('id="pcLimitsDetails"'));
  check(sect.indexOf('id="pcLimitsHead" role="columnheader">Limits<') !== -1 &&
        sect.indexOf('id="pcLimitsHead"') < sect.indexOf('>This prefab<') && sect.indexOf('>This prefab<') < sect.indexOf('>Map after<') &&
        sect.indexOf('>Map after<') < sect.indexOf('id="pcLimitsRows"'),
        'the Limits head is the first column head, on the line of This prefab and Map after');
  const render = pfJs.slice(pfJs.indexOf('function pfLimitsCell('), pfJs.indexOf('function pfShowMods('));
  check(render.includes("'pcl-num pcl-after pcl-' + v.level") && render.includes("'pcl-bar pcl-' + v.level"),
        'Map after and its bar take the meter level class');
  check(render.includes('prefabBudget.rawText(name, s.block)') && render.includes("'Now ' + prefabBudget.formatPercent(v.before)"),
        'the raw-count and current-use tooltips stay');
  check(render.includes("' not in the editor palette (each counted as 1 entity, 1 model, 1 network): '") &&
        render.includes("' on a layer the editor does not count.'"), 'the unknown-type and uncounted-layer notes stay');
  const css = fs.readFileSync(path.join(root, 'src', 'ui', 'webview', 'studio.css'), 'utf8');
  check(/\.pcl-after\.pcl-ok\s*\{\s*color:\s*var\(--infoText\);/.test(css) &&
        /\.pcl-after\.pcl-warn\s*\{\s*color:\s*var\(--warnText\);/.test(css) &&
        /\.pcl-after\.pcl-over\s*\{\s*color:\s*var\(--dangerText\);/.test(css),
        'Map after uses the info, warning and danger text tokens');
  check((css.match(/--infoText:#[0-9a-f]{6}; --dangerText:#[0-9a-f]{6};/g) || []).length === 2,
        'the info and danger text tokens exist in the light and the dark theme');
  check(/\.pc-limits-raw\s*\{[^}]*repeat\(auto-fit,[^}]*color:\s*var\(--muted\)/.test(css),
        'Details lays the raw fields out in columns, in the muted colour');
}
check(html.indexOf('src="prefab_budget.js"') > html.indexOf('src="prefab_transform.js"'), 'the module is loaded');
const detail = pfJs.slice(pfJs.indexOf('function renderPrefabDetail(d)'), pfJs.indexOf('function pfRenderLimits()'));
check((detail.match(/parseScene\(/g) || []).length === 1, 'the selected scene is parsed once');
check(detail.includes('prefabViewport.load(d.scene || \'\', doc)') && detail.includes('countNavigationBoxes(doc)'),
      'the preview and the AI Navigation count reuse the parsed scene');
check(detail.includes("post({cmd:'budgetUsage'})"), 'usage is asked for on each selection');
check(html.includes("if (!pfBudgetAsked) { pfBudgetAsked = true; post({cmd:'budgetTable'}); }"), 'the table is asked for once');
check((pfJs.match(/prefabBudget\.sum\(/g) || []).length === 1 &&
      pfJs.indexOf('prefabBudget.sum(') > pfJs.indexOf('function pfRenderLimits()'), 'only the selected prefab is summed');
check(viewport.includes('function load(sceneText, parsedDoc, opts)'), 'the viewport accepts a parsed scene');
check((detail.match(/prefabBudget\.moduleScene\(doc\)/g) || []).length === 2 &&
      detail.includes('pfBudgetSelect(d, doc, meta, scene);') && detail.includes('var ms = scene ||'),
      'a module prefab\'s scene groups are read once and shared by the preview and Limits');
check(pfJs.includes("if (pfBudgetSel.kind === 'modules' && s.parts)") && pfJs.includes('s.parts.modules[i]') &&
      pfJs.includes('s.parts.entities[i]'), 'Details splits each field of a module prefab into its modules\' and objects\' shares');
check(hostFixture.hasRoute(host, 'budgetTable') && hostFixture.hasRoute(host, 'budgetUsage') && host.includes('ui_budget_poll();'),
      'host routes budget requests and re-sends the table after a rebuild');
check(host.includes('\\"sig\\":\\""'), 'prefabDetail carries a content signature');

const budgetPoll = host.match(/void ui_budget_poll\(\)\s*\{([\s\S]*?)\n\}/)[1];
check(budgetPoll.includes('SH_BUDGET_GENERATION') && !budgetPoll.includes('SH_BUDGET_TABLE'),
      'polling an unchanged table does not allocate a copy');

/* Module prefabs at scale: every module's own share and every entity in every module, against a naive reference
   that finds each entity's module by scanning every group and works every module block out again. */
{
  const big = JSON.parse(JSON.stringify(table));
  const ROWS = 400, KINDS = 60, MISS = 5;
  for (let r = 0; r < ROWS; r++) {
    big.sedefs['row/' + r] = {l: [r % 3, 1, 1 + r % 4, r % 5 === 0 ? 1 : 0, 1, 0, 0, r % 7 === 0 ? 1 : 0, 0, 0, 10 + r % 50, r % 11 === 0 ? 1 : 0],
                              auto: r % 13 === 0 ? 3 : 0, ns: r % 2};
    big.inherits['snapmaps/row/' + r] = 'row/' + r;
  }
  for (let k = 0; k < KINDS; k++) {
    const name = 'maps/modules/gen/kind_' + k + '.decl';
    big.modules[name] = {own: [0, 0, 10 + k, 0, 0, 0, 0, 0, 100 + k, 20, 50, 0], templ: [0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 300, 0],
                         view: [0, 3, 6, 1, 1, 0, 0, 0, 0, 0, 150, 0], mask: 0x420001,
                         parts: [[0x1, 0, [0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 250 + k, 0]], [0x20000, 1, [0, 2, 4, 1, 0, 0, 0, 0, 0, 0, 100, 0]],
                                 [0x400000, 1, [0, 1, 2, 0, 1, 0, 0, 0, 0, 0, 50, 0]], [0x800000, 1, [0, 7, 14, 0, 0, 0, 0, 7, 0, 0, 175, 0]]]};
    big.aliases['kind_' + k] = name;
  }
  /* M instances (one unknown kind among them), N entities: every tenth in the global group, the rest spread over
     the modules; some on a layer the editor does not count, some network-static, a few palette misses. */
  function makeDoc(M, N) {
    const instances = [], groups = [];
    for (let i = 0; i < M; i++) {
      const name = i === 7 ? 'maps/modules/gen/not_resident.decl' : 'maps/modules/gen/kind_' + (i % KINDS) + '.decl';
      const inst = {moduleName: name, origin: {x: (i % 32) * 1024, y: Math.floor(i / 32) * 1024, z: 0}, orientation: i % 8};
      if (i % 3 === 0) inst.layerMask = 1; else if (i % 3 === 1) inst.layerMask = 0x400001;
      instances.push(inst); groups.push([]);
    }
    const entities = [], global = [];
    for (let e = 0; e < N; e++) {
      const id = 1000 + e, edit = {};
      if (e % 4 === 0) edit.isNetworkStatic = e % 8 === 0;
      entities.push({uniqueId: id, layerMask: e % 17 === 0 ? 0x1000000 : 1,
                     entityDef: {className: 'idEntity', inherit: 'snapmaps/row/' + (e % (ROWS + MISS)), state: {edit: edit}}});
      if (e % 10 === 0) global.push(id); else groups[e % M].push(id);
    }
    const keyValues = [0], values = [];
    for (const g of groups) { values.push(...g); keyValues.push(values.length); }
    values.push(...global); keyValues.push(values.length);
    return {instances, entities, instanceEntities: {keyValues, values}};
  }
  function reference(doc, tbl) {
    const total = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], auto = tbl.layers.autoView >>> 0, kv = doc.instanceEntities.keyValues;
    const vals = doc.instanceEntities.values, misses = []; let filtered = 0;
    doc.entities.forEach(raw => {
      let owner = -1;
      for (let k = 0; k < doc.instances.length && owner < 0; k++)       /* the naive scan: every group, every time */
        for (let v = kv[k]; v < kv[k + 1]; v++) if (vals[v] === raw.uniqueId) { owner = k; break; }
      const row = tbl.sedefs[tbl.inherits[raw.entityDef.inherit]];
      if (row && row.auto === 3) return;
      const inst = owner >= 0 ? doc.instances[owner] : null;
      const filter = owner < 0 ? 0xffffffff : typeof inst.layerMask === 'number' ? (inst.layerMask | auto) >>> 0 : (1 | auto) >>> 0;
      if (((raw.layerMask >>> 0) & filter) === 0) { filtered++; return; }
      const b = budget.entityBlock(tbl, raw);
      if (b) b.forEach((x, i) => { total[i] += x; });
      else { total[1]++; total[2]++; total[4]++; if (misses.indexOf(raw.entityDef.inherit) < 0) misses.push(raw.entityDef.inherit); }
    });
    doc.instances.forEach(inst => {
      const entry = budget.findModule(tbl, inst.moduleName);
      if (entry) budget.moduleBlock(entry, inst.layerMask, tbl).forEach((x, i) => { total[i] += x; });
    });
    return {block: total, misses, filtered};
  }
  function fast(doc, tbl) {
    const sc = budget.moduleScene(doc);
    return budget.sum(sc.entities, sc.modules, tbl, {skipView: true, entityModule: sc.entityModule});
  }
  const doc = makeDoc(96, 4000), want = reference(doc, big), got = fast(doc, big);
  check(same(got.block, want.block), 'every module and every entity in every module counted as the naive scan does: ' +
        JSON.stringify(got.block) + ' vs ' + JSON.stringify(want.block));
  check(same(got.misses.slice().sort(), want.misses.slice().sort()) && got.filtered === want.filtered && want.filtered > 0,
        'palette misses and filtered entities agree');
  check(same(got.unknownModules, ['maps/modules/gen/not_resident.decl']), 'an unknown module is named once and not counted');
  const p = got.parts, both = p.modules.map((x, i) => x + p.entities[i]);
  check(same(both, got.block) && p.moduleCount === 95 && p.moduleKinds > 0 && p.moduleKinds <= KINDS * 3 &&
        p.entityCount + got.filtered + p.viewEntities === 4000 && p.viewEntities > 0,
        'the breakdown splits the block into the modules\' share and the entities\' with their counts');
  /* The editor counts each placed module on its own: a second instance of the same module adds its block again. */
  const one = budget.sum([], [{name: C90, layerMask: 1}], table).block, two = budget.sum([], [{name: C90, layerMask: 1}, {name: C90, layerMask: 1}], table).block;
  check(same(two, one.map(x => 2 * x)), 'two instances of one module cost twice one (no sharing between instances)');
  check(same(budget.sum([], [{name: C90, layerMask: 1}, {name: C90, layerMask: 0x400001}], table).block,
             one.map((x, i) => x + budget.sum([], [{name: C90, layerMask: 0x400001}], table).block[i])),
        'instances of one module with different saved masks are worked out per mask');
  /* moduleScene: an id saved as text still finds its group (object keys, as before); ranges past the values stop. */
  const textIds = budget.moduleScene({instances: [{moduleName: 'a'}], instanceEntities: {keyValues: [0, 1, 1], values: ['5']},
                                      entities: [{uniqueId: 5}, {uniqueId: 6}]});
  check(same(textIds.entityModule, [0, -1]) && same(textIds.modules[0].origin, [0, 0, 0]) && textIds.modules[0].orientation === 0,
        'module scene membership and placement defaults');

  /* Speed: the minimum of several runs, so a busy machine does not fail the check. */
  function timeIt(d, runs) {
    let best = Infinity;
    for (let r = 0; r < runs; r++) { const t = process.hrtime.bigint(); fast(d, big); best = Math.min(best, Number(process.hrtime.bigint() - t) / 1e6); }
    return best;
  }
  const small = makeDoc(200, 2000), quarter = makeDoc(256, 12500), large = makeDoc(1024, 50000);
  fast(large, big);   /* warm the JIT */
  const tSmall = timeIt(small, 9), tQuarter = timeIt(quarter, 7), tLarge = timeIt(large, 7);
  console.log('prefab_budget_test: limits for 200 modules / 2000 entities in ' + tSmall.toFixed(3) + ' ms, 256 / 12500 in ' +
              tQuarter.toFixed(2) + ' ms, 1024 / 50000 in ' + tLarge.toFixed(2) + ' ms');
  check(tSmall < 5, 'hundreds of modules and thousands of entities sum in about a millisecond (' + tSmall.toFixed(3) + ' ms)');
  check(tLarge < 100, '1024 modules and 50000 entities sum well inside a frame budget (' + tLarge.toFixed(2) + ' ms)');
  /* Four times the modules and four times the entities: linear is about 4x, N x M would be 16x. */
  check(tLarge / Math.max(tQuarter, 0.05) < 9, 'the sum grows linearly, not with modules x entities (' + (tLarge / tQuarter).toFixed(1) + 'x for 4x)');
}

if (failures) { console.error(failures + ' prefab budget check(s) failed'); process.exit(1); }
console.log('prefab_budget_test: OK');
