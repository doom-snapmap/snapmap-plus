/* Prefabs tree logic lifted from the shipped HTML: visible rows, Shift ranges, drop plans. Pure ASCII. */
'use strict';
const fs = require('fs');
const path = require('path');

const HTML = path.join(__dirname, '..', 'src', 'ui', 'webview', 'mockup.html');
const PF_JS = path.join(__dirname, '..', 'src', 'ui', 'webview', 'prefabs_tab.js');
const htmlOnly = fs.readFileSync(HTML, 'utf8').replace(/\r\n/g, '\n');
const pfSrc = fs.readFileSync(PF_JS, 'utf8').replace(/\r\n/g, '\n');
const src = htmlOnly + '\n' + pfSrc;
let failures = 0;
function check(ok, message) {
  if (!ok) { console.error('[FAIL] ' + message); failures++; }
}

const page = require('./page_fixture.js');
const tree = page.between(src, '  // --- prefab tree (pure) ---', '  // --- prefab tree (pure) end ---');
const api = {};
new Function('api', page.lift(src, 'pfSelKey') + '\n' + tree +
  '\napi.pfVisibleRows = pfVisibleRows; api.pfRangeRows = pfRangeRows; api.pfPlanMove = pfPlanMove; api.pfSelKey = pfSelKey;')(api);

const data = {
  root: ['Alpha', 'Beta'],
  folders: [
    {name: 'Doors', items: ['Blast door', 'Hatch']},
    {name: 'Empty', items: []},
    {name: 'Lights', items: ['Alpha', 'Strobe']}
  ]
};
const tags = {'Doors/Hatch': ['small', 'metal'], 'Beta': ['metal']};
const keys = rows => rows.map(r => (r.name ? r.folder + '/' + r.name : '[' + r.folder + ']'));

/* Folders start collapsed: only heads and root items show. */
let rows = api.pfVisibleRows(data, tags, '', {});
check(keys(rows).join('|') === '[Doors]|[Empty]|[Lights]|/Alpha|/Beta', 'collapsed tree lists heads then root: ' + keys(rows).join('|'));
check(rows[0].open === false && rows[0].count === 2, 'a closed folder head carries its count');

/* An open folder lists its items under its head, in order. */
rows = api.pfVisibleRows(data, tags, '', {Lights: true});
check(keys(rows).join('|') === '[Doors]|[Empty]|[Lights]|Lights/Alpha|Lights/Strobe|/Alpha|/Beta', 'open folder rows: ' + keys(rows).join('|'));
check(rows[2].open === true, 'the open folder head is marked open');

/* A filter opens the folders it matches in, drops folders without matches, and matches tags. */
rows = api.pfVisibleRows(data, tags, 'metal', {});
check(keys(rows).join('|') === '[Doors]|Doors/Hatch|/Beta', 'tag filter: ' + keys(rows).join('|'));
check(rows[0].open === true, 'a filtered folder shows open regardless of the saved state');
rows = api.pfVisibleRows(data, tags, 'ALPHA', {});
check(keys(rows).join('|') === '[Lights]|Lights/Alpha|/Alpha', 'name filter is case-insensitive and keeps same-named files apart: ' + keys(rows).join('|'));
rows = api.pfVisibleRows(data, tags, 'zzz', {Doors: true});
check(rows.length === 0, 'no matches gives no rows');

/* Shift ranges run over the visible rows in display order, either direction, folders included. */
const all = api.pfVisibleRows(data, tags, '', {Doors: true, Lights: true});
let range = api.pfRangeRows(all, {folder: 'Doors', name: 'Hatch'}, {folder: 'Lights', name: 'Alpha'});
check(keys(range).join('|') === 'Doors/Hatch|[Empty]|[Lights]|Lights/Alpha', 'forward range: ' + keys(range).join('|'));
range = api.pfRangeRows(all, {folder: 'Lights', name: 'Alpha'}, {folder: 'Doors', name: 'Hatch'});
check(keys(range).join('|') === 'Doors/Hatch|[Empty]|[Lights]|Lights/Alpha', 'backward range gives the same rows');
range = api.pfRangeRows(all, null, {folder: '', name: 'Beta'});
check(keys(range).join('|') === '/Beta', 'no anchor selects the target alone');
range = api.pfRangeRows(all, {folder: 'Doors', name: 'Hatch'}, {folder: 'Nope', name: 'x'});
check(range.length === 0, 'a target that is not visible selects nothing');
/* Collapsed folder items are not in the range. */
const partly = api.pfVisibleRows(data, tags, '', {Lights: true});
range = api.pfRangeRows(partly, {folder: 'Doors', name: ''}, {folder: 'Lights', name: 'Strobe'});
check(keys(range).join('|') === '[Doors]|[Empty]|[Lights]|Lights/Alpha|Lights/Strobe', 'closed folders contribute only their head: ' + keys(range).join('|'));

/* Drop plans: rows already in the target stay, name collisions are skipped, folders stand for their items. */
let plan = api.pfPlanMove([{folder: '', name: 'Beta'}, {folder: 'Doors', name: 'Hatch'}], data, 'Lights');
check(plan.moves.length === 2 && plan.moves[0].name === 'Beta' && plan.moves[0].fromFolder === '' && plan.moves[1].fromFolder === 'Doors', 'two prefabs move into Lights');
check(plan.skipped.length === 0, 'no collisions');
plan = api.pfPlanMove([{folder: '', name: 'Alpha'}, {folder: '', name: 'Beta'}], data, 'Lights');
check(plan.moves.length === 1 && plan.moves[0].name === 'Beta' && plan.skipped.join() === 'Alpha', 'a name already in the target is skipped: ' + JSON.stringify(plan));
plan = api.pfPlanMove([{folder: 'Lights', name: 'Strobe'}], data, 'Lights');
check(plan.moves.length === 0 && plan.skipped.length === 0, 'dropping where it lives is not a move');
plan = api.pfPlanMove([{folder: 'Doors', name: ''}], data, '');
check(plan.moves.length === 2 && plan.moves.every(m => m.fromFolder === 'Doors'), 'a folder dropped on the root moves its prefabs out');
plan = api.pfPlanMove([{folder: 'Lights', name: ''}, {folder: 'Lights', name: 'Strobe'}], data, '');
check(plan.moves.length === 1 && plan.moves[0].name === 'Strobe' && plan.skipped.join() === 'Alpha', 'folder plus its item counts once and skips the root collision: ' + JSON.stringify(plan));
plan = api.pfPlanMove([{folder: 'Doors', name: ''}], data, 'Doors');
check(plan.moves.length === 0, 'a folder dropped on itself is not a move');
plan = api.pfPlanMove([{folder: 'Doors', name: ''}, {folder: '', name: 'Alpha'}], data, 'Empty');
check(plan.moves.length === 3, 'a folder and a root prefab merge into an empty folder');
plan = api.pfPlanMove([{folder: '', name: 'Alpha'}, {folder: 'Lights', name: 'Alpha'}], data, 'Empty');
check(plan.moves.length === 1 && plan.skipped.join() === 'Alpha', 'two same-named prefabs cannot both land in one folder');

/* Settings key, collapsed default, batch commands and styling are wired. */
check(src.indexOf("var PREFAB_OPEN_FOLDERS_KEY = 'prefabs.open_folders';") !== -1, 'the open-folder list has a settings key');
check(src.indexOf('configGet(PREFAB_OPEN_FOLDERS_KEY);') !== -1, 'the open-folder list is requested at startup');
check(src.indexOf("'<div class=\"pf-folder pf-open\"") === -1, 'rendered folders no longer default to open');
check(src.indexOf("post({cmd:'movePrefabs', names: names, fromFolders: froms, toFolder: toFolder})") !== -1, 'a multi-row drop posts one batch move');
check(src.indexOf("d.kind === 'movePrefabsResult'") !== -1 && src.indexOf("d.kind === 'deletePrefabsResult'") !== -1, 'batch results are handled');
const hostFixture = require('./host_fixture.js');
const host = hostFixture.readHostSources();
check(hostFixture.hasRoute(host, 'movePrefabs') && hostFixture.hasRoute(host, 'deletePrefabs'), 'the host accepts the batch commands');
const cfg = fs.readFileSync(path.join(__dirname, '..', 'src', 'backend', 'config.c'), 'utf8');
check(cfg.indexOf('"prefabs.open_folders", SH_JSON_ARRAY, "[]"') !== -1, 'the settings registry carries the open-folder list as an array');
const css = fs.readFileSync(path.join(__dirname, '..', 'src', 'ui', 'webview', 'studio.css'), 'utf8');
check(css.indexOf('.pf-folder-body::before') !== -1 && css.indexOf('.pf-folder-head.selected') !== -1, 'folder guide line and folder selection are styled');

/* Module prefabs read apart from object prefabs in the list: their own icon and tint, the same row geometry. */
{
  const iconApi = {};
  new Function('api', tree + '\napi.icon = pfRowIcon;')(iconApi);
  check(iconApi.icon(true) === 'layers' && iconApi.icon(false) === 'package', 'module rows use the layers icon, object rows the package');
  check(src.indexOf('<symbol id="icon-layers"') !== -1 && src.indexOf('<symbol id="icon-package"') !== -1, 'both icons are in the sprite');
  check(src.indexOf("h += '<div class=\"pf-item' + (isModule ? ' pf-module' : '') + '\" draggable=\"true\"") !== -1 &&
        src.indexOf("iconSvg(pfRowIcon(isModule))") !== -1, 'a module row carries pf-module and its icon');
  check(/:root \{ --pfModule:#[0-9a-f]{6}; --pfModuleSel:#[0-9a-f]{6}; --pfModuleLine:#[0-9a-f]{6}; \}/.test(css) &&
        /:root\.dark \{ --pfModule:#[0-9a-f]{6}; --pfModuleSel:#[0-9a-f]{6}; --pfModuleLine:#[0-9a-f]{6}; \}/.test(css),
        'the module tint is defined for the light and the dark theme');
  check(/\.pf-item\.pf-module \.tree-icon \{ color: var\(--pfModule\); \}/.test(css) &&
        /\.pf-item\.pf-module\.selected \.tree-icon \{ color: var\(--pfModuleSel\); \}/.test(css),
        'the icon keeps the module tint on a normal and a selected row');
  check(css.indexOf('.pf-item.pf-module .tree-icon') > css.indexOf('.pf-item.selected .tree-icon'),
        'the module tint wins over the generic selected icon colour');
  /* Contrast of each tint against the backgrounds it sits on (WCAG relative luminance). */
  const lum = h => { const c = [1, 3, 5].map(i => parseInt(h.slice(i, i + 2), 16) / 255)
    .map(v => v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4)); return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; };
  const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };
  const themeVar = (dark, name) => { const block = css.match(dark ? /:root\.dark \{([^}]*)\}/g : /:root \{([^}]*)\}/g) || [];
    for (const blk of block) { const m = blk.match(new RegExp('--' + name + ':(#[0-9a-f]{6})')); if (m) return m[1]; } return null; };
  for (const dark of [false, true]) {
    const mod = themeVar(dark, 'pfModule'), sel = themeVar(dark, 'pfModuleSel');
    const panel = themeVar(dark, 'panel'), panel2 = themeVar(dark, 'panel2'), selBg = themeVar(dark, 'sel');
    check(mod && sel && panel && panel2 && selBg, 'theme colours found (' + (dark ? 'dark' : 'light') + ')');
    if (mod && sel && panel && panel2 && selBg)
      check(ratio(mod, panel) >= 4.5 && ratio(mod, panel2) >= 4.5 && ratio(sel, selBg) >= 4.5,
            (dark ? 'dark' : 'light') + ' module tint contrast: ' + [ratio(mod, panel), ratio(mod, panel2), ratio(sel, selBg)].map(x => x.toFixed(2)).join('/'));
  }
  /* Row geometry is shared: 24px rows, 8px icon rail, 14px icon, 6px gap (28px text rail). */
  check(/\.pf-item \{ display: flex; align-items: center; gap: 6px; height: 24px; padding: 0 8px;/.test(css) &&
        /\.tree-icon \{ width: 14px; height: 14px; flex: 0 0 14px;/.test(css) && !/\.pf-module[^{]*\{[^}]*(height|padding|width|gap)/.test(css),
        'module rows keep the shared row height, rails and icon box');
}

/* Contract strings between the page and the host for module prefabs. */
check(src.indexOf("prefabKinds = d.kinds || {};") !== -1, 'the list message carries a kinds map');
check(src.indexOf("d.kind === 'editorMode'") !== -1, 'the editor mode message is handled');
check(src.indexOf("cmd: npModuleMode ? 'createModulePrefab' : 'createPrefab'") !== -1, 'Blueprint creates a module prefab');
check(src.indexOf("d.kind === 'createModulePrefabResult'") !== -1 && src.indexOf("d.prefabKind === 'modules'") !== -1, 'module create and place results are handled');
check(src.indexOf('id="pcFootprint"') === -1 && src.indexOf('id="pcKindPill"') !== -1 && src.indexOf('id="pcShellBtn"') !== -1,
      'module prefabs use the 3D viewport (no footprint canvas) with the kind pill and the wall toggle');
/* A module prefab is badged "Module" (Blueprint names the editor mode it places in, not the prefab). */
check(src.indexOf('id="pcKindPill" style="display:none;">Module prefab</div>') !== -1, 'the details pill reads "Module prefab"');
check(src.indexOf('<span class="pf-kind" title="Module prefab: places in Blueprint mode">Module</span>') !== -1, 'the list badge reads "Module"');
check(!/>Blueprint( prefab)?</.test(src), 'no badge or pill still reads "Blueprint"');
/* Rows of a folder exist only while it is open, so a click must re-render, and the saved
   open set must survive until the first list arrives (the setting is read before the list). */
check(src.indexOf("pfSetFolderOpen(fname, !fel.classList.contains('pf-open'));\n        renderPrefabTree();") !== -1, 'a folder click re-renders the tree');
check(src.indexOf("if (pfListSeen) for (var on in pfOpenFolders)") !== -1 && src.indexOf("pfListSeen = true;") !== -1, 'open folders are pruned only once a list has arrived');
check(src.indexOf("var count = allPrefabNamesInFolder(name).length;") !== -1, 'folder delete counts from the data, not the collapsed DOM');
check(css.indexOf('.pf-kind') !== -1 && css.indexOf('.pc-kind-pill') !== -1, 'the kind badge and pill are styled');

console.log('prefab_tree_test: ' + failures + ' failures');
process.exit(failures ? 1 : 0);
