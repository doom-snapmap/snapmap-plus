/* The Prefabs tab's mod status (backend/prefab_mods.c), list pill, details rows, Load / Place answers and Export / Import
   buttons, lifted from the shipped HTML, plus the host's side of each message. Pure ASCII. */
'use strict';
const fs = require('fs');
const path = require('path');

const web = path.join(__dirname, '..', 'src', 'ui', 'webview');
const src = fs.readFileSync(path.join(web, 'mockup.html'), 'utf8').replace(/\r\n/g, '\n');
const pfSrc = fs.readFileSync(path.join(web, 'prefabs_tab.js'), 'utf8').replace(/\r\n/g, '\n');
const allSrc = src + '\n' + pfSrc;
const hostFixture = require('./host_fixture.js');
const host = hostFixture.readHostSources();
const css = fs.readFileSync(path.join(web, 'studio.css'), 'utf8').replace(/\r\n/g, '\n');
let failures = 0;
function check(ok, message) {
  if (!ok) { console.error('[FAIL] ' + message); failures++; }
}

const begin = pfSrc.indexOf('  // --- prefab mods (pure) ---');
const end = pfSrc.indexOf('  // --- prefab mods (pure) end ---', begin);
if (begin < 0 || end < 0) throw new Error('could not extract the prefab mods logic');
const api = {};
new Function('api', pfSrc.slice(begin, end) +
  '\napi.parse = pfModsParse; api.badge = pfModsBadge; api.detail = pfModsDetail; api.loadToast = pfModsLoadToast;' +
  ' api.fileToast = pfFileResultToast; api.label = pfModLabel;')(api);

/* MODS_STATUS uses "installed" for available content from either source. */
const door = {id: 'test.door', salt: 'testdoor', build: 'a'.repeat(64), size: 100, installed: true, state: 'served', cause: ''};
const ghost = {id: 'ghost.mod', salt: 'ghostmod', build: '9'.repeat(64), size: 1048576, installed: false, state: 'missing', cause: ''};
const both = JSON.stringify({count: 2, missing: 1, mods: [door, ghost]});

/* Parsing: the host's escaped string or an object; anything malformed is no mods. */
let st = api.parse(both);
check(st.count === 2 && st.missing === 1 && st.mods[1].id === 'ghost.mod', 'status string parses: ' + JSON.stringify(st));
check(api.parse({mods: [door]}).count === 1 && api.parse({mods: [door]}).missing === 0, 'an object parses too');
check(api.parse('').count === 0 && api.parse('{not json').count === 0 && api.parse(null).count === 0, 'malformed reads as none');
check(api.parse({mods: [{id: ''}, null, {salt: 'x'}]}).count === 0, 'rows without an id are dropped');
check(api.parse({mods: [{id: 'x'}]}).missing === 1, 'a row without installed:true counts as missing');
check(api.label(door) === 'test.door' && api.label({id: 'x'}) === 'x', 'a label is the mod\'s name (a mod has no version)');
check(api.label({id: 'abcd1234', salt: 'abcd1234'}) === 'an unnamed mod', 'a mod recorded without a name is never named by its salt');
check(api.badge({count: 1, missing: 1, mods: [{id: 'abcd1234', salt: 'abcd1234', installed: false}]}).text === 'Needs mods: an unnamed mod',
      'nor in its pill');

/* The list pill. */
check(api.badge(api.parse('')) === null, 'no mods, no pill');
let b = api.badge(st);
check(b && b.text === 'Needs mods: ghost.mod' && /pf-mods-missing/.test(b.cls), 'a missing mod names it: ' + JSON.stringify(b));
check(b && b.title === 'test.door (content ready)\nghost.mod (missing content)', 'the title lists every mod and its state');
b = api.badge(api.parse({mods: [door]}));
check(b && b.text === 'Mods: test.door' && b.cls === 'pf-mods', 'installed mods are listed: ' + JSON.stringify(b));
b = api.badge(api.parse({mods: [door, Object.assign({}, door, {id: 'other.mod'})]}));
check(b && b.text === 'Mods: test.door +1', 'more mods are counted');
b = api.badge(api.parse({mods: [ghost, Object.assign({}, ghost, {id: 'g2'}), door]}));
check(b && b.text === 'Needs mods: ghost.mod +1', 'only the missing ones are named when any is missing');

/* Prefab Details. */
let d = api.detail(st);
check(d.rows.length === 2 && d.rows[0].label === 'test.door' && d.rows[0].state === 'Content ready' && !d.rows[0].missing &&
      d.rows[1].state === 'Missing content' && d.rows[1].missing, 'one row per mod with its state');
const importHelp = "In the Prefabs tab, use Import to open the author's prefab ZIP. Then select the imported prefab and choose Load / Place.";
check(d.note === importHelp, 'missing content directs the player to prefab import');
/* A mod and the open map, in the Mods tab's words (its mapStateOf, by the mod's namespace). */
const inMap = salt => ({state: salt === door.salt ? 'objects' : 'out'});
d = api.detail(api.parse({mods: [door, Object.assign({}, door, {id: 'other.mod', salt: 'othermod'}), ghost]}), inMap);
check(d.rows[0].state === 'In this map' && d.rows[0].inMap && d.rows[1].state === 'Not in this map' && !d.rows[1].inMap &&
      d.rows[2].state === 'Missing content' && d.rows[2].missing, 'with a map open, each mod says whether the map uses it');
check(api.detail(api.parse({mods: [door]}), () => null).rows[0].state === 'Content ready', 'no map: locally available content');
b = api.badge(api.parse({mods: [door, ghost]}), inMap);
check(b && b.title === 'test.door (in this map)\nghost.mod (missing content)', 'the pill title says the same: ' + JSON.stringify(b && b.title));
check(api.detail(api.parse({mods: [ghost, ghost]})).note === importHelp, 'one action for several missing mods');
check(api.detail(api.parse({mods: [door]})).note === 'All mod content this prefab needs is available.', 'cache-only content is ready');
const incomplete = Object.assign({}, ghost, {state: 'incomplete', cause: 'The folder is missing an object.'});
d = api.detail(api.parse({mods: [incomplete]}), () => ({state: 'map'}));
check(d.rows[0].state === 'Content incomplete' && d.rows[0].missing && !d.rows[0].inMap && d.note === importHelp,
      'a mod in the map may still lack an object this prefab needs');
check(api.detail(api.parse('')).rows.length === 0 && api.detail(api.parse('')).note === '', 'no mods, no section');

/* Load / Place answers about mods. */
let t = api.loadToast({result: 3, name: 'Door', message: 'Preparing mod content for Door.'});
check(t && t.level === 'ok' && t.text === 'Preparing mod content for Door.', 'held: the message');
t = api.loadToast({result: -7, name: 'Door', message: ''});
check(t && t.level === 'warn' && t.text === '"Door" could not be placed in this map.', 'refused without text');
t = api.loadToast({result: -7, name: 'Door', message: 'Another prefab is waiting for its mods.'});
check(t && t.text === 'Another prefab is waiting for its mods.', 'refused with the backend text');
check(api.loadToast({result: 1, name: 'Door'}) === null && api.loadToast({result: -6}) === null, 'other answers keep their toasts');

/* Export and Import answers. */
check(api.fileToast({op: 'export', cancelled: true}) === null, 'a cancelled dialog says nothing');
t = api.fileToast({op: 'export', ok: true, message: 'Exported prefab Door with 1 mod to C:\\x\\Door.zip (2 KB).'});
check(t && t.level === 'ok' && /Exported prefab Door/.test(t.text), 'export success');
t = api.fileToast({op: 'import', ok: false, message: ''});
check(t && t.level === 'err' && t.text === 'The prefab was not imported', 'import failure without text');

/* The page wiring. */
check(/id="prefabExportBtn"[^>]*disabled/.test(src) && /id="prefabImportBtn"/.test(src), 'Export and Import buttons exist');
check(allSrc.indexOf("post({cmd:'exportPrefab', name: name, folder: selectedPrefabFolder})") !== -1, 'Export posts exportPrefab');
check(allSrc.indexOf("post({cmd:'importPrefab'})") !== -1, 'Import posts importPrefab');
check(allSrc.indexOf("['prefabExportBtn', 'prefabLoadBtn']") !== -1, 'Export follows the selection');
check(/id="pcMods"[\s\S]*id="pcModsRows"[\s\S]*id="pcModsNote"/.test(src), 'Prefab Details has the Mods section');
check(allSrc.indexOf('pfModsShown = pfModsParse(d.modsStatus);') !== -1 && allSrc.indexOf('pfShowMods(pfModsShown)') !== -1, 'details render the mods status');
check(allSrc.indexOf('var mbadge = pfModsBadge(prefabMods[') !== -1, 'the list row shows the pill');
check(allSrc.indexOf('var dmods = d.mods && typeof d.mods') !== -1 && allSrc.indexOf("['mods', 'needs mods']") !== -1,
      'the list reads the mods map and the filter finds them');
const lp = src.indexOf("d.kind === 'loadPrefabResult'");
check(lp !== -1 && src.indexOf('var pml = pfModsLoadToast(d);', lp) !== -1 &&
      src.indexOf('var pml = pfModsLoadToast(d);', lp) < src.indexOf("d.prefabKind === 'modules'", lp),
      'mods answers are told before the kind-specific toasts');
check(src.indexOf("d.kind === 'prefabFileResult'") !== -1, 'Export and Import answers are handled');
/* Deliver real list messages twice to the page, keeping a same-named prefab in another folder missing. */
const listStart = src.indexOf("d.kind === 'prefabs') {") + "d.kind === 'prefabs') {".length;
const listEnd = src.indexOf("} else if (d.kind === 'prefabFileResult')", listStart);
const deliver = new Function('d', 'pfModsParse', 'selectedPrefabName', 'selectedPrefabFolder', 'pfShowMods', 'syncModsInterest',
  'var prefabTags, prefabKinds, prefabMods, pfListLast, pfModsShown; function renderPrefabList() {}' +
  src.slice(listStart, listEnd) + '\nreturn prefabTags;');
const observed = [];
const listMods = {Door: {mods: [ghost]}, 'Hangar/Door': {mods: [ghost]}};
let interestUpdates = 0;
const refresh = () => deliver({mods: listMods}, api.parse, 'Door', 'Hangar', st => observed.push(api.detail(st)),
  () => { interestUpdates++; });
let tags = refresh();
check(tags['Hangar/Door'].includes('needs mods') && observed[0].note === importHelp, 'selected prefab starts missing');
listMods['Hangar/Door'] = {mods: [door]};
tags = refresh();
check(interestUpdates === 2, 'each delivered prefab list updates the map subscription');
check(observed.length === 2 && observed[1].rows[0].state === 'Content ready' && tags.Door.includes('needs mods') &&
      !tags['Hangar/Door'].includes('needs mods'), 'reimport updates the selected folder and the missing-content filter');
check(/if \(kind == 3 && r >= 0\) ui_send_prefabs\(\);/.test(host),
      'host refreshes even when an identical prefab gains only its cached content');
/* A module prefab's missing-module warning is shown. */
check(pfSrc.indexOf("pfShowModuleCheck(selectedPrefabKind === 'modules' ? d.moduleCheck : null)") !== -1 && /id="pcNeeds"/.test(src),
      'the module check warning is kept');

/* Load / Place carries the map that the page displayed at the click. */
const placeFn = pfSrc.slice(pfSrc.indexOf('  function pfLoadPlace('), pfSrc.indexOf('\n  // Description and tags live'));
const send = new Function('edMode', 'post', placeFn + '\npfLoadPlace("Door", "", "objects");');
let clicked;
const mode = {known: true, context: 27};
send(mode, msg => { clicked = msg; });
mode.context++;
check(clicked.context === 27 && clicked.cmd === 'loadPrefab', 'the queued click keeps the original map');
check(host.includes('call.editor_context == g_editor_context_last') && host.includes('g_mods_wait_context = context;') &&
      host.includes('ui_exec_load_prefab(g_mods_wait_name, g_mods_wait_folder, g_mods_wait_context, call.seq)') &&
      host.includes('it.id = context;'),
      'a same-mode map change is published and worker readiness resumes the original click');
check(host.includes('ui_new_entity_pending() || g_mods_wait_seq || g_module_place_seq || g_place_wait') &&
      host.includes('watch.held != SH_PREFAB_HELD_NONE') && host.split('= ui_placement_blocked(watch)').length === 4,
      'asset, module and prefab placement share one guard for preparation, native decisions and items in hand');

/* The host's side. */
check(hostFixture.hasRoute(host, 'exportPrefab') && host.indexOf('ui_begin_pick(2)') !== -1, 'host: exportPrefab opens the Save dialog');
check(hostFixture.hasRoute(host, 'importPrefab') && host.indexOf('ui_begin_pick(3)') !== -1, 'host: importPrefab opens the Open dialog');
check(host.indexOf('for_prefab_dialog(save)') !== -1, 'host: the prefab dialogs offer the prefab ZIP type');
check(host.indexOf('SH_MODULE_PREFAB_EXPORT') !== -1 && host.indexOf('SH_MODULE_PREFAB_IMPORT') !== -1, 'host: export and import ops');
const load = host.indexOf('static void ui_apply_load_prefab(');
check(load !== -1 && host.indexOf('if (!ui_resolve_prefab_mods(', load) !== -1 &&
      host.indexOf('if (!ui_resolve_prefab_mods(', load) < host.indexOf('ui_apply_place_module_prefab(', load) &&
      host.indexOf('if (!ui_resolve_prefab_mods(', load) < host.indexOf('it.kind = SH_APPLY_PLACE_IN_MAP;', load),
      'host: the mods are resolved before either kind reaches the engine');
check(host.indexOf('SH_MODULE_PREFAB_MODS_RESOLVE') !== -1 && host.indexOf('SH_MODULE_PREFAB_MODS_POLL') !== -1,
      'host: resolve and poll');
check(host.indexOf('ui_poll_prefab_mods();') !== -1, 'host: the think loop follows a held placement');
check(host.indexOf('SH_MODULE_PREFAB_MODS_RECORD') !== -1 && host.indexOf('SH_MODULE_PREFAB_META_WRITE') !== -1,
      'host: Save records the mods and description writes keep them');
check(host.indexOf('L"},\\"mods\\":{"') !== -1 && host.indexOf('\\"modsStatus\\":\\"') !== -1, 'host: the list and details carry the status');

/* One file per prefab: the host reads details from the block, strips it before the engine, writes no sidecar. */
const strip = host.indexOf('body.resize(sh_prefab_block_strip(&body[0], body.size()));', load);
check(strip !== -1 && strip > host.indexOf('if (!ui_resolve_prefab_mods(', load) &&
      strip < host.indexOf('ui_apply_place_module_prefab(', load) && strip < host.indexOf('it.kind = SH_APPLY_PLACE_IN_MAP;', load),
      'host: Load / Place strips the block after resolving the mods and before either kind reaches the engine');
const resolve = host.indexOf('static bool ui_resolve_prefab_mods(');
check(resolve !== -1 && host.indexOf('GetFileAttributesA(meta) == INVALID_FILE_ATTRIBUTES', resolve) === -1,
      'host: the mods are resolved whether or not a sidecar exists (the block holds them)');
const detail = host.indexOf('void ui_send_prefab_detail(');
check(detail !== -1 && host.indexOf('sceneBody.resize(sh_prefab_block_strip(&sceneBody[0], sceneBody.size()));', detail) !== -1,
      'host: the selected prefab\'s scene ships without its block');
check(host.includes('details ? SH_MODULE_PREFAB_META_INSPECT : SH_MODULE_PREFAB_META_READ') && host.indexOf('ui_prefab_view(path.c_str(), nullptr, nullptr, &fileType)') !== -1,
      'host: the list and details read the view from the file');
const rec = host.indexOf('call.op = SH_MODULE_PREFAB_MODS_RECORD;');
check(rec !== -1 && host.indexOf('call.path = path.c_str();', rec) !== -1 && host.indexOf('call.path = path.c_str();', rec) < rec + 200,
      'host: Create has the backend write the block into the prefab file');
const create = host.slice(host.indexOf('static int ui_apply_create_prefab('), host.indexOf('void ui_exec_create_prefab('));
check(!create.includes('fwrite(') && create.includes('if (rows < 0)') && create.includes('return 6;'),
      'host: a failed dependency record refuses Create and preserves the previous file');
const save = host.indexOf('void ui_apply_save_prefab_meta(');
const saveEnd = host.indexOf('\n}\n', save);
check(save !== -1 && host.slice(save, saveEnd).indexOf('fopen_s') === -1 && host.slice(save, saveEnd).indexOf('DeleteFileA') === -1 &&
      host.slice(save, saveEnd).indexOf('call.path = path.c_str();') !== -1,
      'host: description and tag edits go to the file\'s block; no sidecar is written or deleted');
check(host.indexOf('call.meta_path = meta;\n    call.out = out;') === -1, 'host: the module prefab save writes no sidecar');

const folder = host.slice(host.indexOf('static int ui_apply_delete_folder('), host.indexOf('void ui_exec_delete_folder('));
check(host.includes('if (!ui_prefab_details_in_file(path, reason)) return 0;') &&
      host.includes('if (!ui_prefab_details_in_file(oldp, &reason))'),
      'renames and recycling check the prefab before detaching its details');
/* A move between folders is file organization: any prefab moves, with the details file an earlier release left
   beside it, and never onto another prefab's details. */
const moveOne = host.slice(host.indexOf('static int ui_move_one_prefab('), host.indexOf('void ui_exec_move_prefab('));
check(moveOne.includes('if (!ui_prefab_file_path(from, name, oldp)) return -1;') &&
      moveOne.includes('if (!ui_prefab_file_path(to, name, newp)) return -1;') &&
      moveOne.includes('return ui_move_prefab_file(oldp, newp, reason);') && !moveOne.includes('ui_prefab_details_in_file'),
      'host: a move resolves both paths inside prefabs/ and does not refuse a prefab an earlier release saved');
check(host.includes('sh_prefab_host::move_with_sidecar(from, to,') &&
      host.includes('if (r == sh_prefab_host::MOVE_SIDECAR_TAKEN) { *reason = L"exists"; return 0; }'),
      'host: the move carries the details file and reports a taken one as exists');
check(folder.includes('ui_exists(sh_prefab_host::sidecar_path(rootDir + item + ".json").c_str())') &&
      folder.includes('ui_move_prefab_file(dir + item + ".json", rootDir + item + ".json", &reason)') &&
      folder.indexOf('ui_exists(') < folder.indexOf('ui_move_prefab_file(') && !folder.includes('return 2;'),
      'host: deleting a folder checks every name first, then moves its prefabs out with their details files');

/* The look. */
check(/\.pf-mods\s*\{/.test(css) && /\.pf-mods\.pf-mods-missing\s*\{/.test(css) && /\.pc-mods\s*\{/.test(css) &&
      /\.pc-mods-row\.missing \.pc-mods-state\s*\{/.test(css), 'styles for the pill and the section');

if (failures) { console.error('prefab_mods_test: ' + failures + ' failure(s)'); process.exit(1); }
console.log('prefab_mods_test: OK');
