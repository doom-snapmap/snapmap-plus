/* prefabs_tab.js -- Prefabs tab: folder tree, prefab mods status, details and live
 * Limits view, 3D preview chrome and legend, drag (tree_drag.js), move, delete, rename, export/import,
 * metadata editing, create gate, placement toasts and create modal.
 * Loaded into the WebView page and Node test sandboxes. Pure ASCII. */
if (typeof prefabBudget === 'undefined' && typeof require === 'function') {
  var prefabBudget = require('./prefab_budget.js');
}

  // prefabs: root *.json files + one real level of subdirectories (folders), read fresh from disk on
  // every refresh -- the filesystem IS the truth, no separate client-side folder state to desync.
  var prefabData = {root: [], folders: []};
  var pfListSeen = false;   // the open-folder set is pruned against disk only once a list has arrived
  var prefabTags = {};   // "<folder>/<name>" (or "<name>" at root) -> [tags], from the list message's meta map
  var prefabKinds = {};  // "<folder>/<name>" -> "modules" for module prefabs (object prefabs are absent)
  var prefabMods = {};   // "<folder>/<name>" -> pfModsParse() of the mods its block records (none are absent)
  var selectedPrefabKind = '';   // kind of the prefab whose details are shown
  var metaExtra = null;          // the loaded view minus desc/tags (a module prefab's summary, its mods); the backend keeps them
  // The editor's mode, posted by the host: module prefabs place only in Blueprint, object prefabs in Object mode.
  var edMode = {known: false, entityMode: 0, blueprint: 0, modules: -1, mapOpen: -1};
  function pfKindOf(folder, name) { return prefabKinds[(folder ? folder + '/' : '') + name] || 'objects'; }
  // --- prefab kind ---
  // The host classifies a prefab by its file's top-level ~type (idSnapMap: modules, with or without
  // a snapmap-plus block; idSnapEntityPrefab: objects) and says so in prefabKind; the view's "kind"
  // is the fallback for a message that carries none.
  function pfKindOfDetail(d, meta) {
    if (d && (d.prefabKind === 'modules' || d.prefabKind === 'objects')) return d.prefabKind;
    return meta && meta.kind === 'modules' ? 'modules' : 'objects';
  }
  // A module prefab saved without a block has no summary: count its modules and objects from the scene
  // (scene: prefabBudget.moduleScene(doc) when the caller has it already).
  function pfModuleSummary(meta, doc, count, scene) {
    if (meta && (meta.moduleCount || (Array.isArray(meta.modules) && meta.modules.length))) return meta;
    var out = {}, k;
    for (k in (meta || {})) if (meta.hasOwnProperty(k)) out[k] = meta[k];
    var mods = scene ? scene.modules
             : doc && Array.isArray(doc.instances) && typeof prefabBudget !== 'undefined' ? prefabBudget.moduleScene(doc).modules : [];
    out.moduleCount = mods.length;
    out.entityCount = doc && Array.isArray(doc.entities) ? doc.entities.length : (count || 0);
    return out;
  }
  // --- prefab kind end ---
  function pfRefreshModeUi() {
    var b = document.getElementById('prefabLoadBtn'); if (!b) return;
    if (!selectedPrefabName) return;
    if (selectedPrefabKind === 'modules') {
      b.querySelector('span').textContent = 'Place in Blueprint';
      var can = !edMode.known || !!edMode.blueprint;
      b.disabled = !can;
      b.setAttribute('title', can ? 'Place these modules in the map: they appear under the cursor to position, Space places them'
                                  : 'Switch to Blueprint mode (Tab in the editor) to place a module prefab');
    } else {
      b.querySelector('span').textContent = 'Load / Place';
      b.disabled = false; b.removeAttribute('title');
    }
  }
  var currentPrefabNames = [];   // root names only -- Create-from-selection always targets root
  var pendingCreateMeta = null;  // {name, body} from the New Prefab dialog, saved once the create succeeds
  // Folders start collapsed. The set of open folders is the user's, kept across refreshes, tab
  // switches and restarts (settings key prefabs.open_folders); an active filter shows every
  // matching folder open without touching that set.
  var pfOpenFolders = {};
  function receivePrefabOpenFolders(d) {
    var names = [];
    if (d.result === 1) { try { var parsed = JSON.parse(d.valueJson); if (Array.isArray(parsed)) names = parsed; } catch (e) {} }
    pfOpenFolders = {};
    for (var i = 0; i < names.length; i++) if (typeof names[i] === 'string' && names[i]) pfOpenFolders[names[i]] = true;
    renderPrefabTree();
  }
  function pfPersistOpenFolders() { configSet(PREFAB_OPEN_FOLDERS_KEY, Object.keys(pfOpenFolders)); }
  function pfSetFolderOpen(name, open) {
    if (!name) return;
    if (open) pfOpenFolders[name] = true; else delete pfOpenFolders[name];
    pfPersistOpenFolders();
  }
  // The list selection. One prefab shows its details; more than one row (or any folder) is a
  // set to drag into a folder or to the root, and the details pane stands down.
  var pfSel = [];             // [{folder, name}] with name '' for a folder row
  var pfAnchor = null;        // the row a Shift-click ranges from
  function pfSelKey(r) { return (r.name ? 'p:' : 'f:') + r.folder + '/' + r.name; }
  function pfItemName(el) { var lbl = el && el.querySelector ? el.querySelector('.pf-label') : null; if (lbl) return lbl.textContent; var t = el.firstChild; return t && t.nodeType === 3 ? t.nodeValue : el.textContent; }
  function pfSelHas(r) { var k = pfSelKey(r); for (var i = 0; i < pfSel.length; i++) if (pfSelKey(pfSel[i]) === k) return true; return false; }
  function pfRowOf(el) {
    if (!el) return null;
    if (el.classList.contains('pf-item')) return {folder: el.getAttribute('data-folder') || '', name: pfItemName(el)};
    if (el.classList.contains('pf-folder-head')) return {folder: el.parentNode.getAttribute('data-folder-name') || '', name: ''};
    return null;
  }
  function allPrefabNamesInFolder(folder) {
    if (!folder) return prefabData.root.slice();
    for (var i = 0; i < prefabData.folders.length; i++) if (prefabData.folders[i].name === folder) return prefabData.folders[i].items.slice();
    return [];
  }
  function renderPrefabList(root, folders) {
    prefabData = {root: root.slice(), folders: folders.map(function(f){ return {name: f.name, items: (f.items || []).slice()}; })};
    pfListSeen = true;
    currentPrefabNames = root.slice();
    renderPrefabTree();
  }
  // --- prefab tree (pure) ---
  // A row's icon: a module prefab's stacked layers (tinted by .pf-module), an object prefab's package.
  function pfRowIcon(isModule) { return isModule ? 'layers' : 'package'; }
  // Rows in display order: a folder head, its items when open, then the root items. A filter matches a name
  // or any tag and opens the folders it matches in; folders with no match are left out.
  function pfVisibleRows(data, tags, filter, openFolders) {
    filter = (filter || '').toLowerCase();
    var match = function(inFolder, n){
      if (!filter) return true;
      if (n.toLowerCase().indexOf(filter) !== -1) return true;
      var tg = tags[(inFolder ? inFolder + '/' : '') + n] || [];
      for (var ti = 0; ti < tg.length; ti++) if (String(tg[ti]).toLowerCase().indexOf(filter) !== -1) return true;
      return false;
    };
    var rows = [];
    for (var f = 0; f < data.folders.length; f++) {
      var folder = data.folders[f], items = [];
      for (var j = 0; j < (folder.items || []).length; j++) if (match(folder.name, folder.items[j])) items.push(folder.items[j]);
      if (filter && items.length === 0) continue;
      var open = filter ? true : !!openFolders[folder.name];
      rows.push({folder: folder.name, name: '', open: open, count: (folder.items || []).length});
      if (open) for (var k = 0; k < items.length; k++) rows.push({folder: folder.name, name: items[k]});
    }
    for (var i = 0; i < data.root.length; i++) if (match('', data.root[i])) rows.push({folder: '', name: data.root[i]});
    return rows;
  }
  // The rows between the anchor and the target, inclusive, in display order. A missing anchor
  // selects the target alone.
  function pfRangeRows(rows, anchor, target) {
    var a = -1, b = -1;
    for (var i = 0; i < rows.length; i++) {
      var k = pfSelKey(rows[i]);
      if (anchor && k === pfSelKey(anchor)) a = i;
      if (k === pfSelKey(target)) b = i;
    }
    if (b === -1) return [];
    if (a === -1) return [rows[b]];
    var lo = Math.min(a, b), hi = Math.max(a, b), out = [];
    for (var r = lo; r <= hi; r++) out.push({folder: rows[r].folder, name: rows[r].name});
    return out;
  }
  // Plan a drop of the selection onto toFolder ('' = root). A selected folder stands for its
  // prefabs, so dragging a folder onto another one merges its contents and leaves it empty. Rows
  // already in the target are not moves; a name already present in the target is skipped.
  function pfPlanMove(sel, data, toFolder) {
    var byFolder = {};
    for (var f = 0; f < data.folders.length; f++) byFolder[data.folders[f].name] = (data.folders[f].items || []).slice();
    byFolder[''] = data.root.slice();
    var target = (byFolder[toFolder] || []).slice();
    var moves = [], skipped = [], seen = {};
    var consider = function(folder, name){
      var key = folder + '/' + name;
      if (seen[key]) return; seen[key] = true;
      if (folder === toFolder) return;
      if (target.indexOf(name) !== -1) { skipped.push(name); return; }
      target.push(name); moves.push({name: name, fromFolder: folder});
    };
    for (var i = 0; i < sel.length; i++) {
      if (sel[i].name) consider(sel[i].folder, sel[i].name);
      else if (sel[i].folder !== toFolder) { var items = byFolder[sel[i].folder] || []; for (var j = 0; j < items.length; j++) consider(sel[i].folder, items[j]); }
    }
    return {moves: moves, skipped: skipped};
  }
  // How many items a selection stands for: a selected folder counts its items, and an item selected both
  // by itself and through its folder counts once.
  function pfSelItemCount(sel, data) {
    var seen = {}, n = 0;
    var add = function(folder, name){ var k = folder + '/' + name; if (!seen[k]) { seen[k] = true; n++; } };
    for (var i = 0; i < sel.length; i++) {
      if (sel[i].name) { add(sel[i].folder, sel[i].name); continue; }
      for (var f = 0; f < data.folders.length; f++)
        if (data.folders[f].name === sel[i].folder) for (var j = 0; j < (data.folders[f].items || []).length; j++) add(sel[i].folder, data.folders[f].items[j]);
    }
    return n;
  }
  // Where the selection can go, the root list ('') first: every folder and the root except a place that
  // already holds all of it.
  function pfMoveTargets(sel, data) {
    var names = [''], out = [];
    for (var f = 0; f < data.folders.length; f++) names.push(data.folders[f].name);
    for (var i = 0; i < names.length; i++) {
      var plan = pfPlanMove(sel, data, names[i]);
      if (plan.moves.length || plan.skipped.length) out.push(names[i]);
    }
    return out;
  }
  // --- prefab tree (pure) end ---
  // --- prefab mods (pure) ---
  // The mods a prefab records (backend/prefab_mods.c, MODS_STATUS), as the host sends them:
  // The legacy "installed" flag means this prefab's required content is available locally.
  // Anything malformed reads as no mods.
  function pfModsParse(text) {
    var s = null;
    if (typeof text === 'string' && text) { try { s = JSON.parse(text); } catch (e) { s = null; } }
    else if (text && typeof text === 'object') s = text;
    var mods = s && Array.isArray(s.mods) ? s.mods.filter(function(m){ return m && typeof m.id === 'string' && m.id; }) : [];
    var missing = 0;
    for (var i = 0; i < mods.length; i++) if (mods[i].installed !== true) missing++;
    return {count: mods.length, missing: missing, mods: mods};
  }
  // A mod by its recorded name; a mod recorded without one is never named by its salt.
  function pfModLabel(m) { return m.id && m.id !== m.salt ? m.id : 'an unnamed mod'; }
  // Only available content gets a separate map-membership label.
  function pfModState(m, mapState) {
    if (m.installed !== true) return {text: m.state === 'incomplete' ? 'Content incomplete' : 'Missing content', missing: true, inMap: false};
    var s = mapState && m.salt ? mapState(m.salt) : null;
    if (s && (s.state === 'map' || s.state === 'objects' || s.state === 'listed')) return {text: 'In this map', missing: false, inMap: true};
    if (s && s.state === 'out') return {text: 'Not in this map', missing: false, inMap: false};
    return {text: 'Content ready', missing: false, inMap: false};
  }
  // The list row's pill: null without mods; "Needs mods: <id> +N" naming the missing ones when any
  // lacks content, else "Mods: <id> +N". The title lists every mod with its state.
  function pfModsBadge(st, mapState) {
    if (!st || !st.count) return null;
    var missing = st.mods.filter(function(m){ return m.installed !== true; });
    var shown = missing.length ? missing : st.mods;
    var first = pfModLabel(shown[0]) + (shown.length > 1 ? ' +' + (shown.length - 1) : '');
    var title = st.mods.map(function(m){ return pfModLabel(m) + ' (' + pfModState(m, mapState).text.toLowerCase() + ')'; }).join('\n');
    return missing.length ? {text: 'Needs mods: ' + first, cls: 'pf-mods pf-mods-missing', title: title}
                          : {text: 'Mods: ' + first, cls: 'pf-mods', title: title};
  }
  // Prefab Details: one row per mod and the line under them.
  function pfModsDetail(st, mapState) {
    if (!st || !st.count) return {rows: [], note: ''};
    var rows = st.mods.map(function(m){
      var s = pfModState(m, mapState);
      return {label: pfModLabel(m), state: s.text, missing: s.missing, inMap: s.inMap};
    });
    var note = st.missing
      ? 'In the Prefabs tab, use Import to open the author\'s prefab ZIP. Then select the imported prefab and choose Load / Place.'
      : 'All mod content this prefab needs is available.';
    return {rows: rows, note: note};
  }
  // Load / Place can wait for cached content to be prepared or return a refusal.
  function pfModsLoadToast(d) {
    if (!d) return null;
    if (d.result === 3) return {text: d.message || ('Preparing mod content for "' + d.name + '"'), level: 'ok'};
    if (d.result === -7) return {text: d.message || ('"' + d.name + '" could not be placed in this map.'), level: 'warn'};
    return null;
  }
  // Export and Import answers ({op, ok, message, cancelled}); a cancelled dialog says nothing.
  function pfFileResultToast(d) {
    if (!d || d.cancelled) return null;
    var fallback = d.op === 'import' ? (d.ok ? 'Prefab imported' : 'The prefab was not imported') : (d.ok ? 'Prefab exported' : 'The prefab was not exported');
    return {text: d.message || fallback, level: d.ok ? 'ok' : 'err'};
  }
  // --- prefab mods (pure) end ---
  function renderPrefabTree() {
    var tree = document.getElementById('prefabTree'); if (!tree) return;
    var root = prefabData.root, folders = prefabData.folders;
    var pfTotal = root.length;   // panel-header count: total prefabs on disk (root + folders)
    for (var pfi = 0; pfi < folders.length; pfi++) pfTotal += (folders[pfi].items || []).length;
    document.getElementById('pfBadge').textContent = pfTotal;
    // Forget open folders that are gone from disk, so the saved list does not grow stale names.
    // Not before the first list: the saved set arrives first and would be wiped against nothing.
    var present = {}, pruned = false;
    for (var pi = 0; pi < folders.length; pi++) present[folders[pi].name] = true;
    if (pfListSeen) for (var on in pfOpenFolders) if (pfOpenFolders.hasOwnProperty(on) && !present[on]) { delete pfOpenFolders[on]; pruned = true; }
    if (pruned) pfPersistOpenFolders();
    var scroll = tree.scrollTop;
    if (!root.length && !folders.length) {
      tree.innerHTML = '<div class="list-empty">No prefabs yet -- select entities in the editor and use "Create from selection".</div>';
      if (selectedPrefabName || pfSel.length) clearPrefabSelection();
      return;
    }
    var filterEl = document.getElementById('prefabFilter');
    var filter = filterEl ? filterEl.value.toLowerCase() : '';
    var rows = pfVisibleRows(prefabData, prefabTags, filter, pfOpenFolders);
    var h = '', openBody = false;
    for (var r = 0; r < rows.length; r++) {
      var row = rows[r];
      if (!row.name) {
        if (openBody) { h += '</div></div>'; openBody = false; }
        h += '<div class="pf-folder' + (row.open ? ' pf-open' : '') + '" data-folder-name="' + esc(row.folder) + '">'
           + '<div class="pf-folder-head"><span class="pf-caret">' + iconSvg('chevron-down') + '</span><span class="tree-icon">' + iconSvg(row.open ? 'folder-open' : 'folder') + '</span><span class="pf-fname">' + esc(row.folder) + '</span><span class="pf-fcount">' + row.count + '</span></div>'
           + '<div class="pf-folder-body">';
        openBody = true;
        continue;
      }
      if (!row.folder && openBody) { h += '</div></div>'; openBody = false; }
      var isModule = pfKindOf(row.folder, row.name) === 'modules';
      h += '<div class="pf-item' + (isModule ? ' pf-module' : '') + '" data-folder="' + esc(row.folder) + '"><span class="tree-icon">' + iconSvg(pfRowIcon(isModule)) + '</span><span class="pf-label">' + esc(row.name) + '</span>'
         + (isModule ? '<span class="pf-kind" title="Module prefab: places in Blueprint mode">Module</span>' : '');
      var mbadge = pfModsBadge(prefabMods[(row.folder ? row.folder + '/' : '') + row.name], modsUi.mapStateOf);
      if (mbadge) h += '<span class="' + mbadge.cls + '" title="' + esc(mbadge.title) + '">' + esc(mbadge.text) + '</span>';
      h += '</div>';
    }
    if (openBody) h += '</div></div>';
    tree.innerHTML = rows.length ? h : '<div class="list-empty">No matches.</div>';
    tree.scrollTop = scroll;
    // Drop selected rows that are gone (deleted, renamed or moved files); a filtered-out
    // row stays selected. A one-prefab selection keeps its details; an empty set clears them.
    var keep = [];
    for (var si = 0; si < pfSel.length; si++) {
      var sr = pfSel[si];
      if (sr.name ? allPrefabNamesInFolder(sr.folder).indexOf(sr.name) !== -1 : !!present[sr.folder]) keep.push(sr);
    }
    if (keep.length !== pfSel.length) { pfSel = keep; pfApplySelection(); return; }
    if (selectedPrefabName && allPrefabNamesInFolder(selectedPrefabFolder).indexOf(selectedPrefabName) === -1) { clearPrefabSelection(); return; }
    pfPaintSelection();
  }
  function pfPaintSelection() {
    var tree = document.getElementById('prefabTree'); if (!tree) return;
    tree.querySelectorAll('.pf-item.selected, .pf-folder-head.selected').forEach(function(s){ s.classList.remove('selected'); });
    tree.querySelectorAll('.pf-item, .pf-folder-head').forEach(function(el){ var r = pfRowOf(el); if (r && pfSelHas(r)) el.classList.add('selected'); });
    tree.classList.toggle('pf-multi', pfSel.length > 1 || (pfSel.length === 1 && !pfSel[0].name));
  }
  // Make pfSel the selection: one prefab opens its details, anything else blanks the pane.
  function pfApplySelection() {
    if (pfSel.length === 1 && pfSel[0].name) {
      selectedPrefabName = pfSel[0].name; selectedPrefabFolder = pfSel[0].folder;
      pfPaintSelection();
      post({cmd:'selectPrefab', name: selectedPrefabName, folder: selectedPrefabFolder});
      return;
    }
    if (!pfSel.length) { clearPrefabSelection(); return; }
    selectedPrefabName = ''; selectedPrefabFolder = ''; metaBaseline = null;
    var card = document.getElementById('prefabCard'), empty = document.getElementById('pcEmpty');
    if (card) card.style.display = 'none';
    var n = 0, fcount = 0;
    for (var i = 0; i < pfSel.length; i++) { if (pfSel[i].name) n++; else { fcount++; n += allPrefabNamesInFolder(pfSel[i].folder).length; } }
    if (empty) {
      var foldersOnly = fcount && pfSel.length === fcount;
      var heading = foldersOnly
        ? (fcount === 1 ? 'Folder selected (' : fcount + ' folders selected (') + n + ' prefab' + (n === 1 ? '' : 's') + ')'
        : n + ' prefabs selected';
      empty.style.display = 'flex';
      empty.innerHTML = emptyStateHtml(foldersOnly ? 'folder' : 'package', heading,
        'Drag them into a folder or onto the root list, or right-click for Move to folder.');
    }
    ['pcName', 'pcDesc', 'pcTags'].forEach(function(id){ var el = document.getElementById(id); if (el) el.value = ''; });
    var count = document.getElementById('pcEntityCount'); if (count) count.textContent = '';
    prefabViewport.clear();
    pfBudgetSel = null; pfRenderLimits();
    setPrefabButtons(false);
    pfPaintSelection();
  }
  // Click selection: plain = this row only; Ctrl = toggle it; Shift = range from the anchor.
  function pfSelectRow(row, e) {
    if (e && e.shiftKey) {
      var filterEl = document.getElementById('prefabFilter');
      var rows = pfVisibleRows(prefabData, prefabTags, filterEl ? filterEl.value : '', pfOpenFolders);
      pfSel = pfRangeRows(rows, pfAnchor, row);
    } else if (e && (e.ctrlKey || e.metaKey)) {
      if (pfSelHas(row)) { var k = pfSelKey(row); pfSel = pfSel.filter(function(r){ return pfSelKey(r) !== k; }); }
      else pfSel.push(row);
      pfAnchor = row;
    } else { pfSel = [row]; pfAnchor = row; }
    pfApplySelection();
  }
  // Move through visible prefab rows, skipping collapsed folders; a multi-selection collapses to
  // the row the arrow lands on.
  function movePrefabSelection(delta) {
    var tree = document.getElementById('prefabTree'); if (!tree) return;
    var all = tree.querySelectorAll('.pf-item');
    var visible = [];
    for (var i = 0; i < all.length; i++) {
      var folderEl = all[i].closest('.pf-folder');
      if (!folderEl || folderEl.classList.contains('pf-open')) visible.push(all[i]);
    }
    if (!visible.length) return;
    var idx = -1;
    var from = selectedPrefabName ? {folder: selectedPrefabFolder, name: selectedPrefabName} : (pfAnchor && pfAnchor.name ? pfAnchor : null);
    if (from) {
      for (var k = 0; k < visible.length; k++)
        if (pfItemName(visible[k]) === from.name && (visible[k].getAttribute('data-folder') || '') === from.folder) { idx = k; break; }
    }
    var next = (idx === -1) ? (delta > 0 ? 0 : visible.length - 1)
                             : Math.min(visible.length - 1, Math.max(0, idx + delta));
    var item = visible[next];
    pfSelectRow(pfRowOf(item), null);
    item.scrollIntoView({block: 'nearest'});
  }

  // Prefab Details combines the selected file's scene/count with its details view: the file's snapmap-plus
  // block (description, tags, summary, mods), or the read-only sidecar of a prefab saved before the block.
  // The aggregate count is intentionally the only metadata summary and lives inside the preview overlay.
  function pfDetailsReadOnly(earlier) {
    document.getElementById('pcReadOnly').hidden = !earlier;
    ['pcDesc', 'pcTags'].forEach(function (id) {
      var field = document.getElementById(id);
      field.readOnly = earlier;
      if (earlier) {
        if (field.placeholder) field.dataset.hint = field.placeholder;
        field.placeholder = '';
      } else if (field.dataset.hint) field.placeholder = field.dataset.hint;
    });
  }

  function renderPrefabDetail(d) {
    var card = document.getElementById('prefabCard'), empty = document.getElementById('pcEmpty');
    /* 'flex', not 'block' -- #pcEmpty's .placeholder class centers via flex, and an inline 'block'
     * would override it (the empty state then sits top-left instead of centered like the Entities tab) */
    if (!d.ok) { card.style.display = 'none'; empty.style.display = 'flex'; empty.innerHTML = emptyStateHtml('package', 'Prefab unavailable', '&ldquo;' + esc(d.name) + '&rdquo; could not be read: the file is damaged or larger than 8 MB.'); setPrefabButtons(false); metaBaseline = null; prefabViewport.clear(); return; }
    empty.style.display = 'none'; card.style.display = 'flex';
    setPrefabButtons(true);
    document.getElementById('pcName').value = d.name;
    // the view ships as a string; a missing/malformed one just means "no metadata yet"
    var meta = {};
    if (d.meta) { try { meta = JSON.parse(d.meta) || {}; } catch (e) { meta = {}; } }
    var mDesc = (typeof meta.desc === 'string') ? meta.desc : '';
    var mTags = Array.isArray(meta.tags) ? meta.tags : [];
    document.getElementById('pcDesc').value = mDesc;
    document.getElementById('pcTags').value = mTags.join(', ');
    pfDetailsReadOnly(!!d.earlier);
    metaBaseline = d.earlier ? null : mDesc.trim() + '\u0000' + parseTagsInput(mTags.join(',')).join(',');
    metaExtra = {}; for (var mk in meta) if (meta.hasOwnProperty(mk) && mk !== 'desc' && mk !== 'tags') metaExtra[mk] = meta[mk];
    selectedPrefabKind = pfKindOfDetail(d, meta);
    // The selected scene is parsed exactly once and shared by the preview and the Limits section.
    var doc = null;
    if (d.scene) { try { doc = prefabTransform.parseScene(d.scene); } catch (e) { doc = null; } }
    pfShowModuleCheck(selectedPrefabKind === 'modules' ? d.moduleCheck : null);
    pfModsShown = pfModsParse(d.modsStatus);
    pfShowMods(pfModsShown);
    // A module prefab's instances and entity groups, read once for the preview and the Limits section.
    var scene = selectedPrefabKind === 'modules' && doc && Array.isArray(doc.instances) ? prefabBudget.moduleScene(doc) : null;
    if (selectedPrefabKind === 'modules') {
      pfShowModulePreview(pfModuleSummary(meta, doc, d.count, scene), doc, scene, d.scene || '');
    } else {
      pfPreviewChrome(false);
      var navBoxes = doc ? prefabTransform.countNavigationBoxes(doc) : 0;
      document.getElementById('pcEntityCount').textContent = d.count + (d.count === 1 ? ' entity' : ' entities') +
        (navBoxes ? ', ' + navBoxes + (navBoxes === 1 ? ' AI Navigation box' : ' AI Navigation boxes') : '');
      prefabViewport.load(d.scene || '', doc);
    }
    pfBudgetSelect(d, doc, meta, scene);
    post({cmd:'budgetUsage'});
    pfRefreshModeUi();
  }

  // ---- Limits: what the selected prefab adds to the map's budget (prefab_budget.js) ----
  // The backend's table (per palette row and resident module) and the map's usage each re-render the rows.
  // Only the selected prefab is summed, memoized by folder/name, file signature and table generation.
  var pfBudgetTable = null, pfBudgetLive = null, pfBudgetAsked = false, pfBudgetSel = null;
  var pfBudgetHeld = null;   // {name, folder, kind} of the prefab held in the 3D view, from budgetUsage
  // The open map's mods changed: the selected prefab's Mods section and the list's pills say so.
  function pfModsMapChanged() {
    if (pfModsShown) pfShowMods(pfModsShown);
    if (pfListLast && document.getElementById('panel-prefabs').style.display !== 'none') renderPrefabList(pfListLast.root, pfListLast.folders);
  }
  // Is the selected prefab the one held? Then its share is already in the live usage.
  function pfBudgetIsHeld(held, sel) {
    return !!(held && sel && held.name === sel.name && (held.folder || '') === (sel.folder || ''));
  }
  var pfBudgetCache = prefabBudget.createCache(32);
  function pfBudgetSelect(d, doc, meta, scene) {
    var modules = [], owner = null, entities = doc && Array.isArray(doc.entities) ? doc.entities : [];
    if (selectedPrefabKind === 'modules') {
      // Place installs the file's own instances with their saved layer masks; the view's list is the fallback.
      var ms = scene || (doc && Array.isArray(doc.instances) ? prefabBudget.moduleScene(doc) : null);
      if (ms) { modules = ms.modules; owner = ms.entityModule; }
      else if (Array.isArray(meta.modules)) modules = meta.modules.map(function(m){ return (m && m.name) || ''; });
    }
    pfBudgetSel = {key: (d.folder || selectedPrefabFolder || '') + '/' + d.name + '|' + (d.sig || ''),
                   name: d.name, folder: d.folder || selectedPrefabFolder || '',
                   entities: entities, modules: modules, entityModule: owner,
                   kind: selectedPrefabKind, parsed: !!doc || (selectedPrefabKind === 'modules' && modules.length > 0)};
    pfRenderLimits();
  }
  function pfLimitsCell(text, cls, title, role) {
    var s = document.createElement('span');
    s.textContent = text; s.className = cls || ''; s.setAttribute('role', role || 'cell');
    if (title) s.title = title;
    return s;
  }
  // A meter's thin bar in the result's colour: the map's current use faint, then what the prefab adds.
  function pfLimitsBarPct(r) { return isFinite(r) ? Math.max(0, Math.min(100, r * 100)) : (r > 0 ? 100 : 0); }
  function pfLimitsBar(v) {
    var bar = document.createElement('span'), now = document.createElement('i'), add = document.createElement('i');
    var b = pfLimitsBarPct(v.before), a = pfLimitsBarPct(v.after);
    bar.className = 'pcl-bar pcl-' + v.level; bar.setAttribute('aria-hidden', 'true');
    now.className = 'pcl-bar-now'; now.style.width = b + '%';
    add.className = 'pcl-bar-add'; add.style.left = b + '%'; add.style.width = Math.max(0, a - b) + '%';
    if (v.add > 0 && !v.held && b < 100) add.style.minWidth = '2px';
    bar.appendChild(now); bar.appendChild(add);
    return bar;
  }
  function pfRenderLimits() {
    var rows = document.getElementById('pcLimitsRows'), note = document.getElementById('pcLimitsNote');
    var raw = document.getElementById('pcLimitsRaw'), section = document.getElementById('pcLimits');
    if (!rows || !note || !raw) return;
    rows.textContent = ''; raw.textContent = ''; note.textContent = '';
    if (section) section.classList.add('pc-limits-empty');
    if (!pfBudgetSel) return;
    if (!pfBudgetTable || pfBudgetTable.error) {
      note.textContent = pfBudgetTable && pfBudgetTable.error ? 'Limits unavailable: ' + pfBudgetTable.error
                                                             : 'Limits appear once a map is open in the editor.';
      return;
    }
    if (!pfBudgetSel.parsed) { note.textContent = 'Could not read this prefab\'s scene; limits unknown.'; return; }
    var ck = pfBudgetSel.key + '|' + pfBudgetTable.gen, s = pfBudgetCache.get(ck);
    if (!s) {
      s = prefabBudget.sum(pfBudgetSel.entities, pfBudgetSel.modules, pfBudgetTable,
                           {skipView: pfBudgetSel.kind === 'modules', entityModule: pfBudgetSel.entityModule});
      pfBudgetCache.set(ck, s);
    }
    var live = pfBudgetLive && pfBudgetLive.usage && pfBudgetLive.limits ? pfBudgetLive : pfBudgetTable;
    var held = pfBudgetIsHeld(pfBudgetHeld, pfBudgetSel);
    var m = prefabBudget.meters(s.block, live.usage, live.limits, held);
    if (section) section.classList.remove('pc-limits-empty');
    // One row per HUD meter; "Map after" takes the colour of prefabBudget.meterLevel (blue, yellow, red).
    prefabBudget.METERS.forEach(function(name){
      var v = m.meters[name], row = document.createElement('div');
      row.className = 'pcl-row'; row.setAttribute('role', 'row');
      row.appendChild(pfLimitsCell(prefabBudget.LABELS[name], 'pcl-label', '', 'rowheader'));
      row.appendChild(pfLimitsBar(v));
      var addText = prefabBudget.formatPercent(v.add);
      row.appendChild(pfLimitsCell(/^[0-9]/.test(addText) ? '+' + addText : addText, 'pcl-num', prefabBudget.rawText(name, s.block)));
      row.appendChild(pfLimitsCell(prefabBudget.formatPercent(v.after), 'pcl-num pcl-after pcl-' + v.level,
        held ? 'Now ' + prefabBudget.formatPercent(v.after) + ' with this prefab held' +
               (v.level === 'over' ? '; it reaches this limit' : v.level === 'warn' ? '; it comes close to this limit' : '')
             : 'Now ' + prefabBudget.formatPercent(v.before) + (v.level === 'over' ? '; placing it would reach this limit'
                                                              : v.level === 'warn' ? '; placing it comes close to this limit' : '')));
      rows.appendChild(row);
    });
    var notes = [];
    if (s.misses.length) notes.push(s.misses.length + (s.misses.length === 1 ? ' entity type is' : ' entity types are') +
      ' not in the editor palette (each counted as 1 entity, 1 model, 1 network): ' + s.misses.slice(0, 3).join(', ') + (s.misses.length > 3 ? ', ...' : ''));
    if (s.unknownModules.length) notes.push(s.unknownModules.length + (s.unknownModules.length === 1 ? ' module is' : ' modules are') +
      ' not in the editor palette and not counted: ' + s.unknownModules.slice(0, 3).map(prefabBudget.leaf).join(', ') + (s.unknownModules.length > 3 ? ', ...' : ''));
    if (s.filtered) notes.push(s.filtered + (s.filtered === 1 ? ' entity is' : ' entities are') + ' on a layer the editor does not count.');
    if (pfBudgetSel.kind === 'modules' && pfBudgetTable.layers && pfBudgetTable.layers.source !== 'decl')
      notes.push('Module layers unavailable; every module layer is counted.');
    if (held) notes.unshift(m.reached ? 'This prefab is held in the 3D view and the map is at its limits with it.'
                                      : 'This prefab is held in the 3D view: "Map after" is the map now, with it.');
    else if (m.reached) notes.unshift('Placing this prefab would reach the map\'s limits.');
    note.textContent = notes.join(' ');
    prefabBudget.FIELDS.forEach(function(f, i){
      var item = document.createElement('div'), k = document.createElement('span'), n = document.createElement('span');
      item.className = 'pcl-raw-item'; n.className = 'pcl-raw-num';
      k.textContent = f; n.textContent = String(s.block[i]);
      // A module prefab's field splits into its modules' own share and its objects' (prefabBudget.sum's parts).
      if (pfBudgetSel.kind === 'modules' && s.parts)
        item.title = f + ' breakdown: ' + s.parts.modules[i] + ' from ' + s.parts.moduleCount + (s.parts.moduleCount === 1 ? ' module' : ' modules') +
                     ', ' + s.parts.entities[i] + ' from ' + s.parts.entityCount + (s.parts.entityCount === 1 ? ' object' : ' objects');
      item.appendChild(k); item.appendChild(n); raw.appendChild(item);
    });
  }
  // The backend's module check for the selected module prefab (module_prefab_map.h): a line with the alert
  // icon naming the modules this editor cannot build, shown before Load; the backend refuses them anyway.
  // No check (no editor open) shows nothing.
  // Prefab Details lists content availability and how to recover missing content.
  var pfModsShown = null;   // the selected prefab's mods, drawn again when the open map's mods change
  var pfListLast = null;    // the last prefab list, drawn again so its pills follow the open map's mods
  function pfShowMods(st) {
    var box = document.getElementById('pcMods'), rowsEl = document.getElementById('pcModsRows'), note = document.getElementById('pcModsNote');
    var det = pfModsDetail(st, modsUi.mapStateOf);
    if (!box || !rowsEl || !note) return;
    box.style.display = det.rows.length ? 'flex' : 'none';
    box.classList.toggle('pc-mods-missing', !!(st && st.missing));
    rowsEl.textContent = '';
    det.rows.forEach(function(r){
      var row = document.createElement('div'), label = document.createElement('span'), state = document.createElement('span');
      row.className = 'pc-mods-row' + (r.missing ? ' missing' : '') + (r.inMap ? ' in-map' : ''); row.setAttribute('role', 'listitem');
      label.textContent = r.label; state.className = 'pc-mods-state';
      if (r.inMap) {
        // The Mods tab's glyph for a mod the open map uses.
        var g = document.createElementNS('http://www.w3.org/2000/svg', 'svg'), u = document.createElementNS('http://www.w3.org/2000/svg', 'use');
        g.setAttribute('class', 'ui-icon pc-mods-map'); g.setAttribute('aria-hidden', 'true'); g.setAttribute('focusable', 'false');
        u.setAttribute('href', '#icon-map'); g.appendChild(u); state.appendChild(g);
      }
      state.appendChild(document.createTextNode(r.state));
      row.appendChild(label); row.appendChild(state); rowsEl.appendChild(row);
    });
    note.textContent = det.note;
  }
  function pfShowModuleCheck(text) {
    var box = document.getElementById('pcNeeds'), span = document.getElementById('pcNeedsText');
    var load = document.getElementById('prefabLoadBtn'), check = null;
    if (text) { try { check = JSON.parse(text); } catch (e) { check = null; } }
    var missing = check && check.checked && check.count > 0;
    if (box) box.style.display = missing ? 'flex' : 'none';
    if (span) span.textContent = missing ? (check.status || 'Needs modules that are not in your palette') : '';
    if (box) box.title = missing && Array.isArray(check.missing) ? check.missing.join('\n') : '';
    if (load && !load.disabled) {
      if (missing) load.setAttribute('title', 'This prefab needs modules that are not in your palette (DLC or a mod you do not have)');
      else load.removeAttribute('title');
    }
  }
  // A module prefab's preview is the object prefab's 3D viewport: each module drawn from the palette model the
  // Blueprint palette shows for it, placed by its saved origin and orientation, the entities inside it in that
  // module's space, and the saved summary's box for a module whose model is not drawn. Counts sit in the corner,
  // the environment and any dropped links follow the status.
  function pfModulePreviewInput(meta, scene) {
    var boxes = meta && Array.isArray(meta.modules) ? meta.modules : [];
    var list = scene ? scene.modules
             : boxes.map(function(m){ return {name: (m && m.name) || '', origin: m && m.origin, orientation: m && m.rotation}; });
    return list.map(function(m, i){
      var b = boxes[i] && boxes[i].name === m.name ? boxes[i].bounds : null;
      return {name: m.name, origin: m.origin, orientation: m.orientation, bounds: b || null};
    });
  }
  function pfShowModulePreview(meta, doc, scene, sceneText) {
    pfPreviewChrome(true);
    var mc = meta.moduleCount || (meta.modules ? meta.modules.length : 0), ec = meta.entityCount || 0, dc = meta.doorCount || 0;
    var parts = [mc + (mc === 1 ? ' module' : ' modules'), ec + (ec === 1 ? ' object' : ' objects')];
    if (dc) parts.push(dc + (dc === 1 ? ' door' : ' doors'));
    if (meta.hasNavigationBoxes) parts.push('AI Navigation');
    document.getElementById('pcEntityCount').textContent = parts.join(' \u00b7 ');
    var envs = Array.isArray(meta.environments) ? meta.environments.filter(function(e){ return e; }) : [];
    var dropped = (meta.droppedWires || 0) + (meta.droppedRefs || 0);
    var note = (envs.length ? 'Environment: ' + envs.join(', ') : '')
             + (dropped ? (envs.length ? ' \u00b7 ' : '') + dropped + ' link' + (dropped === 1 ? '' : 's') + ' to outside entities dropped' : '');
    prefabViewport.load(sceneText, doc, {modules: pfModulePreviewInput(meta, scene), entityModule: scene ? scene.entityModule : null, note: note});
  }
  // The preview's module-only parts: the "Module prefab" pill, the wall toggle and the legend's Modules row.
  function pfPreviewChrome(modules) {
    var pill = document.getElementById('pcKindPill'), shell = document.getElementById('pcShellBtn');
    var row = document.getElementById('pcLegendModule');
    if (pill) pill.style.display = modules ? 'block' : 'none';
    if (shell) shell.hidden = !modules;
    if (row) row.hidden = !modules;
  }
  // The wall toggle: see-through (the default, aria-pressed false) or solid.
  function pfShellSync(btn, mode) {
    var solid = mode === 'solid';
    btn.setAttribute('aria-pressed', solid ? 'true' : 'false');
    btn.title = solid ? 'Module walls are solid: show them see-through' : 'Module walls are see-through: show them solid';
  }
  // --- preview legend ---
  // The 3D preview's legend: a key button at the bottom left that opens the colour list upwards. It starts
  // collapsed and stays open across prefab selections until the button, Escape or a press in the
  // preview closes it.
  function pfLegendSetOpen(btn, panel, open) {
    open = !!open;
    panel.hidden = !open;
    btn.setAttribute('aria-expanded', open ? 'true' : 'false');
    btn.title = open ? 'Hide the legend' : 'Show the legend';
    // The preview knows, so the smallest preview can hide its status line under the open list.
    var preview = btn.closest ? btn.closest('.pc-preview') : null;
    if (preview && preview.classList) preview.classList.toggle('pc-legend-open', open);
    return open;
  }
  function pfLegendIsOpen(btn) { return btn.getAttribute('aria-expanded') === 'true'; }
  // What an event does to the legend: 'toggle', 'close' or '' (nothing). box is the legend control
  // (button and list), preview the whole preview. Escape counts only with the focus in the preview
  // (the key button), so it never also clears the prefab selection, which Escape does elsewhere.
  function pfLegendAction(e, open, box, btn, preview) {
    var t = e.target;
    if (e.type === 'click') return t && btn.contains(t) ? 'toggle' : '';
    if (!open) return '';
    if (e.type === 'keydown') return e.key === 'Escape' && t && preview.contains(t) ? 'close' : '';
    if (e.type === 'pointerdown') return t && preview.contains(t) && !box.contains(t) ? 'close' : '';
    return '';
  }
  // --- preview legend end ---

  // Prefab folders live on disk. File operations refresh provisional DOM state from the host.
  var prefabTree = null;
  // Delete / Load-Place act on the selected prefab, so they're enabled only while one is actually
  // selected (setPrefabButtons); clearPrefabSelection is the single teardown for every way a selection
  // ends -- blank-space click, the selected file disappearing from disk, or a successful Delete.
  function setPrefabButtons(on) {
    ['prefabExportBtn', 'prefabLoadBtn'].forEach(function(id){
      var b = document.getElementById(id); if (!b) return;
      b.disabled = !on;
      if (on) {
        b.setAttribute('title', id === 'prefabExportBtn'
          ? 'Export this prefab and its mod content as a ZIP'
          : 'Load this prefab onto the editor cursor');
      } else {
        b.setAttribute('title', 'Select a prefab first');
      }
    });
  }
  function clearPrefabSelection() {
    selectedPrefabName = ''; selectedPrefabFolder = ''; metaBaseline = null;
    pfSel = []; pfAnchor = null;
    if (prefabTree) { prefabTree.querySelectorAll('.pf-item.selected, .pf-folder-head.selected').forEach(function(s){ s.classList.remove('selected'); }); prefabTree.classList.remove('pf-multi'); }
    var card = document.getElementById('prefabCard'), empty = document.getElementById('pcEmpty');
    if (card) card.style.display = 'none';
    /* 'flex' (see renderPrefabDetail) -- keeps the empty state centered like the Entities tab's */
    if (empty) { empty.style.display = 'flex'; empty.innerHTML = emptyStateHtml('package', 'Select a prefab', EMPTY_PREFABS); }
    ['pcName', 'pcDesc', 'pcTags'].forEach(function(id){ var el = document.getElementById(id); if (el) el.value = ''; });
    var count = document.getElementById('pcEntityCount'); if (count) count.textContent = '';
    prefabViewport.clear();
    selectedPrefabKind = ''; metaExtra = null; pfPreviewChrome(false);
    pfBudgetSel = null; pfRenderLimits();
    setPrefabButtons(false);
  }
  // Move the selection into toFolder ('' = the root list): a drop and the menu's Move to folder both end here.
  function pfMoveSelection(toFolder) {
    var plan = pfPlanMove(pfSel, prefabData, toFolder);
    if (!plan.moves.length) {
      if (plan.skipped.length) toast((plan.skipped.length === 1 ? 'A prefab named "' + plan.skipped[0] + '" already exists there' : plan.skipped.length + ' prefabs already exist there'), 'warn');
      return;   // it already lives there
    }
    if (plan.skipped.length) toast(plan.skipped.length + ' prefab' + (plan.skipped.length === 1 ? '' : 's') + ' left in place: the same name already exists there', 'warn');
    if (plan.moves.length === 1) { post({cmd:'movePrefabToFolder', name: plan.moves[0].name, fromFolder: plan.moves[0].fromFolder, toFolder: toFolder}); return; }
    var names = [], froms = [];
    for (var i = 0; i < plan.moves.length; i++) { names.push(plan.moves[i].name); froms.push(plan.moves[i].fromFolder); }
    post({cmd:'movePrefabs', names: names, fromFolders: froms, toFolder: toFolder});
  }
  // A press that travels drags the selection when its row is part of it, else that row alone (selected
  // first); a folder row drags its prefabs. The text is the ghost's; '' when there is nothing to move.
  function pfDragBegin(el) {
    var row = pfRowOf(el); if (!row) return '';
    if (!pfSelHas(row)) { pfSel = [row]; pfAnchor = row; pfApplySelection(); }
    var n = pfSelItemCount(pfSel, prefabData);
    if (!n) return '';
    return pfSel.length === 1 && pfSel[0].name ? pfSel[0].name : n + (n === 1 ? ' prefab' : ' prefabs');
  }
  // After a move the moved rows stay selected in their new folder, which is opened so they show.
  function pfAfterMove(toFolder, names) {
    var moved = {}; for (var i = 0; i < names.length; i++) moved[names[i]] = true;
    var next = [];
    for (var j = 0; j < pfSel.length; j++) {
      var r = pfSel[j];
      if (!r.name) { if (r.folder !== toFolder) continue; next.push(r); continue; }   // a dragged folder is now empty
      next.push(moved[r.name] ? {folder: toFolder, name: r.name} : r);
    }
    pfSel = next; if (pfAnchor && pfAnchor.name && moved[pfAnchor.name]) pfAnchor = {folder: toFolder, name: pfAnchor.name};
    if (toFolder) pfSetFolderOpen(toFolder, true);
    if (pfSel.length === 1 && pfSel[0].name) { selectedPrefabName = pfSel[0].name; selectedPrefabFolder = pfSel[0].folder; }
  }
  // Delete every selected prefab (a selected folder contributes its prefabs; the folder stays).
  function pfDeleteSelection() {
    var names = [], folders = [], seen = {};
    for (var i = 0; i < pfSel.length; i++) {
      var r = pfSel[i], items = r.name ? [r.name] : allPrefabNamesInFolder(r.folder);
      for (var j = 0; j < items.length; j++) { var k = r.folder + '/' + items[j]; if (seen[k]) continue; seen[k] = true; names.push(items[j]); folders.push(r.folder); }
    }
    if (!names.length) return;
    if (names.length === 1) { showConfirm('Delete "' + names[0] + '"? Its file goes to the Windows Recycle Bin.', function(){ post({cmd:'deletePrefab', name: names[0], folder: folders[0]}); }, 'Delete prefab', 'Delete'); return; }
    showConfirm('Delete ' + names.length + ' prefabs? Their files go to the Windows Recycle Bin.', function(){ post({cmd:'deletePrefabs', names: names, folders: folders}); }, 'Delete prefabs', 'Delete');
  }
  var pendingDeleteFolderAfterPrefabs = '';
  function startNewPrefabFolder() {
    if (!prefabTree) return;
    if (prefabTree.querySelector('.list-empty')) prefabTree.innerHTML = '';
    var f = document.createElement('div'); f.className = 'pf-folder pf-open';
    f.innerHTML = '<div class="pf-folder-head"><span class="pf-caret">' + iconSvg('chevron-down') + '</span><span class="tree-icon">' + iconSvg('folder-open') + '</span><input class="pf-folder-name" value="New Folder"></div><div class="pf-folder-body"></div>';
    prefabTree.appendChild(f);
    var inp = f.querySelector('.pf-folder-name');
    var done = false;
    function commit(){
      if (done) return; done = true;
      var nm = (inp.value || '').trim();
      f.remove();   // provisional node; the real folder (or nothing, on failure) arrives on the next refresh
      if (!nm) return;
      var exists = false;
      for (var i = 0; i < prefabData.folders.length; i++) if (prefabData.folders[i].name === nm) exists = true;
      if (exists) { toast('A folder named "' + nm + '" already exists', 'warn'); return; }
      post({cmd:'createFolder', name: nm});
    }
    inp.addEventListener('keydown', function(e){ if (e.key === 'Enter') { e.preventDefault(); commit(); } else if (e.key === 'Escape') { done = true; f.remove(); } });
    inp.addEventListener('blur', commit);
    inp.focus(); inp.select();
  }
  function deleteFolder(folder){
    if (!folder) return;
    var name = folder.getAttribute('data-folder-name') || '';
    var count = allPrefabNamesInFolder(name).length;   // not the DOM: a collapsed folder renders no item rows
    var items = allPrefabNamesInFolder(name);
    var msg = count
      ? ('Are you sure you want to delete folder "' + name + '" and its ' + count + ' prefab' + (count === 1 ? '' : 's') + '? Their files go to the Windows Recycle Bin.')
      : ('Delete the empty folder "' + name + '"?');
    showConfirm(msg, function(){
      if (count) {
        pendingDeleteFolderAfterPrefabs = name;
        var folders = [];
        for (var i = 0; i < items.length; i++) folders.push(name);
        post({cmd:'deletePrefabs', names: items, folders: folders});
      } else {
        post({cmd:'deleteFolder', name: name});
      }
    }, 'Delete folder', 'Delete');
  }

  // Rename only on a changed, noncolliding name; the successful host refresh owns the final DOM.
  // The row's text node is the file name; its Module and Mods pills are not, and stay on revert.
  function renamePrefabItem(item){
    var old = pfItemName(item), row = item.innerHTML;
    var folder = item.getAttribute('data-folder') || '';
    item.innerHTML = '<input class="pf-item-name" value="">';
    var inp = item.querySelector('.pf-item-name'); inp.value = old;
    var done = false;
    function finish(commit){
      if (done) return; done = true;
      var txt = (inp.value || '').trim();
      item.innerHTML = row;   // revert DOM; disk is the source of truth
      if (!commit || !txt || txt === old) return;
      if (allPrefabNamesInFolder(folder).indexOf(txt) !== -1) { toast('A prefab named "' + txt + '" already exists', 'warn'); return; }
      post({cmd:'renamePrefab', oldName: old, newName: txt, folder: folder});
    }
    inp.addEventListener('keydown', function(e){ if (e.key==='Enter'){ e.preventDefault(); finish(true); } else if (e.key==='Escape'){ finish(false); } });
    inp.addEventListener('blur', function(){ finish(true); });
    inp.focus(); inp.select();
  }
  function renameFolder(folder){
    var lbl = folder.querySelector('.pf-fname'); if (!lbl) return;
    var name = lbl.textContent;
    lbl.innerHTML = '<input class="pf-folder-name" value="">';
    var inp = lbl.querySelector('.pf-folder-name'); inp.value = name;
    var done = false;
    function finish(commit){
      if (done) return; done = true;
      var txt = (inp.value || '').trim();
      lbl.textContent = name;   // revert DOM; disk refresh is the source of truth
      if (!commit || !txt || txt === name) return;
      var exists = false;
      for (var i = 0; i < prefabData.folders.length; i++) if (prefabData.folders[i].name === txt) exists = true;
      if (exists) { toast('A folder named "' + txt + '" already exists', 'warn'); return; }
      post({cmd:'renameFolder', oldName: name, newName: txt});
    }
    inp.addEventListener('keydown', function(e){ if (e.key==='Enter'){ e.preventDefault(); finish(true); } else if (e.key==='Escape'){ finish(false); } });
    inp.addEventListener('blur', function(){ finish(true); });
    inp.focus(); inp.select();
  }
  // Delete operates on the file. Load/Place queues kind=2 staging and native paste;
  // backend editor gates can leave it staged for manual Ctrl+V.
  var selectedPrefabFolder = '';
  var selectedPrefabName = '';

  // Load / Place from the head or the right-click menu: a module prefab places only in Blueprint.
  function pfLoadPlace(name, folder, kind) {
    if (kind === 'modules' && edMode.known && !edMode.blueprint) { toast('Switch to Blueprint mode (Tab in the editor) to place a module prefab', 'warn'); return; }
    post({cmd:'loadPrefab', name: name, folder: folder, context: edMode.context || 0});
  }

  // Description and tags live in the prefab file's own snapmap-plus block, which every reader strips
  // before the engine sees the file. Save changed metadata on blur; clearing both fields clears them.
  var metaBaseline = null;   // desc+tags signature of the LOADED selection; null = nothing loaded
  function parseTagsInput(v) {
    // quotes/backslashes are stripped so a tag can never break the block's JSON or the tag map scan
    return (v || '').split(',').map(function(t){ return t.replace(/["\\]/g, '').trim(); }).filter(function(t){ return !!t; });
  }
  function savePrefabMetaIfChanged() {
    if (!selectedPrefabName || metaBaseline === null) return;
    var desc = document.getElementById('pcDesc').value.trim();
    var tags = parseTagsInput(document.getElementById('pcTags').value);
    var sig = desc + '\u0000' + tags.join(',');
    if (sig === metaBaseline) return;
    metaBaseline = sig;
    var extraKeys = metaExtra ? Object.keys(metaExtra) : [];
    var body = '';
    if (desc || tags.length || extraKeys.length) {
      var obj = {}; for (var ek = 0; ek < extraKeys.length; ek++) obj[extraKeys[ek]] = metaExtra[extraKeys[ek]];
      obj.desc = desc; obj.tags = tags;
      body = JSON.stringify(obj);
    }
    post({cmd:'savePrefabMeta', name: selectedPrefabName, folder: selectedPrefabFolder, body: body});
  }

  // The live selection count gates prefab creation regardless of synchronization mode.
  var editorSelCount = 0;
  // --- create gate ---
  // Create, and the Create dialog's confirm, follow the editor's live selection: the selected
  // entities in Object mode (selCount), the selected modules in Blueprint (editorMode.modules; -1
  // when the backend cannot say, which leaves the gate to the engine's own refusal).
  function pfCreateGate(mode, entities) {
    if (mode.known && mode.blueprint) {
      var mods = typeof mode.modules === 'number' ? mode.modules : -1;
      if (mods === 0) return {enabled: false, modules: true, title: 'Select modules first'};
      return {enabled: true, modules: true,
              title: 'Create a module prefab from the ' + (mods > 0 ? mods + ' ' : '') + 'module' + (mods === 1 ? '' : 's') +
                     ' selected in Blueprint (their objects come along)'};
    }
    if (!(entities > 0)) return {enabled: false, modules: false, title: 'Select entities first'};
    return {enabled: true, modules: false, title: 'Create from Selection (' + entities + ' selected)'};
  }
  // --- create gate end ---
  // --- place toast ---
  // An object Load / Place says what is true once the game has decided it (the host's "placed"):
  // in hand when the native paste was queued, staged only (with the reason) when Ctrl+V is needed.
  function pfPlaceToast(d) {
    var q = '"' + d.name + '"';
    if (d.result === -1) return {text: q + ' could not be read: the file is missing, damaged or in use.', level: 'err'};
    if (d.result !== 1) return {text: 'The editor is busy. Try Load / Place again in a moment.', level: 'err'};
    if (d.placed === 'queued') return {text: q + ' is in hand: position it and press Space, or Esc to cancel', level: 'ok'};
    if (d.placed === 'staged') {
      var why = d.reason ? ' because ' + d.reason : '';
      var how = /cursor/.test(d.reason || '') ? 'move the cursor off the entity, then press Ctrl+V in the 3D view to place it'
                                              : 'press Ctrl+V in the 3D view to place it';
      return {text: q + ' is staged but not in hand' + why + ': ' + how, level: 'warn'};
    }
    return {text: q + ' was sent to the editor; if it is not in hand, press Ctrl+V in the 3D view to place it', level: 'ok'};
  }
  // A module prefab's save or placement that did not go as asked. The backend's message is shown only when
  // it is a whole sentence (it distinguishes the outcomes); a short internal phrase never is, and the
  // page's own sentence for the result says what happened and what to do.
  function pfModuleSentence(m) { return typeof m === 'string' && /^[A-Z"]/.test(m) && /[.?]$/.test(m) ? m : ''; }
  function pfModulePlaceToast(d) {
    var q = '"' + d.name + '"', own = pfModuleSentence(d.message);
    if (d.result === 1) return {text: q + ' is under the cursor -- move it into place and press Space, or Esc to cancel', level: 'ok'};
    if (d.result === -4) return {text: 'Switch to Blueprint mode (Tab in the editor) to place a module prefab', level: 'warn'};
    /* the rooms it lacks are named by the backend, whatever its punctuation */
    if (d.result === -6) return {text: d.message || (q + ' needs modules that are not in your palette'), level: 'warn'};
    if (own) return {text: own, level: d.result === -5 ? 'warn' : 'err'};
    if (d.result === -1) return {text: q + ' could not be read: the file is missing, damaged or in use.', level: 'err'};
    if (d.result === -5) return {text: q + ' does not fit: the map would exceed its module budget', level: 'warn'};
    return {text: 'The editor did not place ' + q + '. Open the map in Blueprint mode and try again.', level: 'err'};
  }
  function pfModuleCreateToast(d) {
    var own = pfModuleSentence(d.message);
    if (d.result === 0) return {text: 'A prefab named "' + d.name + '" already exists', level: 'warn'};
    if (d.result === -2) return {text: 'Switch to Blueprint mode (Tab in the editor) to save modules as a prefab', level: 'warn'};
    if (d.result === -3) return {text: 'Select one or more modules in Blueprint first', level: 'warn'};
    if (own) return {text: own, level: 'err'};
    return {text: 'Could not save the selected modules as "' + d.name + '". Try again; if it keeps failing, use Send feedback.', level: 'err'};
  }
  // --- place toast end ---
  function updateCreateBtn(){
    var g = pfCreateGate(edMode, editorSelCount);
    var b = document.getElementById('prefabCreateBtn');
    if (b) {
      b.disabled = !g.enabled;
      b.setAttribute('title', g.title);
      b.setAttribute('aria-label', g.enabled ? (g.modules ? 'Create module prefab from the selected modules' : g.title) : g.title);
    }
    // The open dialog follows the selection too; it confirms only what it was opened for.
    var c = document.getElementById('npCreate');
    if (c) {
      var ok = g.enabled && g.modules === npModuleMode;
      c.disabled = !ok;
      if (ok) c.removeAttribute('title'); else c.setAttribute('title', npModuleMode ? 'Select modules first' : 'Select entities first');
    }
    if (npSelInfo && pcModal && pcModal.style.display !== 'none') npSelInfo.textContent = pfCreateSelText();
  }
  function pfCreateSelText() {
    if (npModuleMode) {
      var mods = typeof edMode.modules === 'number' ? edMode.modules : -1;
      return (mods > 0 ? 'From ' + mods + ' selected module' + (mods === 1 ? '' : 's') : 'From the modules selected in Blueprint') +
             ' -- every object inside them comes along; places in Blueprint only';
    }
    return 'From ' + editorSelCount + ' selected ' + (editorSelCount === 1 ? 'entity' : 'entities');
  }


  // create-from-selection prompt (mockup)
  var pcModal = null;
  function showPrefabModal(s){
    if (s) dialogs.open(pcModal || document.getElementById('prefabCreateModal'), {onEscape: function(){ showPrefabModal(false); }, focus: document.getElementById('npName')});
    else dialogs.close(pcModal || document.getElementById('prefabCreateModal'));
  }


  var npSelInfo = null;
  var npModuleMode = false;   // the New Prefab dialog was opened from Blueprint: it saves modules

  function initPrefabsTab() {
    if (typeof document === 'undefined') return;
    prefabTree = document.getElementById('prefabTree');
    pcModal = document.getElementById('prefabCreateModal');
  (function(){
    var btn = document.getElementById('pcShellBtn');
    if (!btn) return;
    pfShellSync(btn, prefabViewport.getShellMode());
    btn.addEventListener('click', function(){
      pfShellSync(btn, prefabViewport.setShellMode(prefabViewport.getShellMode() === 'solid' ? 'xray' : 'solid'));
    });
  })();
  (function(){
    var box = document.getElementById('pcLegend'), btn = document.getElementById('pcLegendBtn');
    var panel = document.getElementById('pcLegendPanel'), preview = document.getElementById('pcPreview');
    if (!box || !btn || !panel || !preview) return;
    function on(e) {
      var act = pfLegendAction(e, pfLegendIsOpen(btn), box, btn, preview);
      if (act === 'toggle') pfLegendSetOpen(btn, panel, !pfLegendIsOpen(btn));
      else if (act === 'close') {
        var refocus = box.contains(document.activeElement);
        pfLegendSetOpen(btn, panel, false);
        if (refocus) btn.focus();
      }
    }
    btn.addEventListener('click', on);
    preview.addEventListener('pointerdown', on);
    document.addEventListener('keydown', on);
  })();
  var prefabFilterEl = document.getElementById('prefabFilter');
  if (prefabFilterEl) prefabFilterEl.addEventListener('input', renderPrefabTree);
  // Prefab arrows: from the filter box, or when nothing owns them.
  function prefabArrows(e){
    if (e.key !== 'ArrowDown' && e.key !== 'ArrowUp') return;
    if (document.getElementById('panel-prefabs').style.display === 'none') return;
    e.preventDefault();
    movePrefabSelection(e.key === 'ArrowDown' ? 1 : -1);
  }
  if (prefabFilterEl) prefabFilterEl.addEventListener('keydown', prefabArrows);
  document.addEventListener('keydown', function(e){
    if (dialogs.count() || pageKeys.belongsToControl(e.target)) return;
    prefabArrows(e);
    if (e.defaultPrevented || (e.key !== 'Delete' && e.key !== 'Escape')) return;
    if (document.getElementById('panel-prefabs').style.display === 'none' || !pfSel.length) return;
    e.preventDefault();
    if (e.key === 'Escape') clearPrefabSelection(); else pfDeleteSelection();
  });
  if (prefabTree) {
    prefabTree.addEventListener('click', function(e){
      if (e.target.closest('input')) return;   // clicking the inline rename field shouldn't toggle the folder
      var head = e.target.closest('.pf-folder-head');
      if (head) {
        // Shift / Ctrl select the folder as part of a set; a plain click opens or closes it.
        if (e.shiftKey || e.ctrlKey || e.metaKey) { pfSelectRow(pfRowOf(head), e); return; }
        var fel = head.parentNode, fname = fel.getAttribute('data-folder-name') || '';
        var filterEl = document.getElementById('prefabFilter');
        if (filterEl && filterEl.value) return;   // a filter shows matching folders open; nothing to toggle
        // The tree holds only the rows of open folders, so a toggle re-renders instead of flipping the class.
        pfSetFolderOpen(fname, !fel.classList.contains('pf-open'));
        renderPrefabTree();
        return;
      }
      var item = e.target.closest('.pf-item');
      if (item) pfSelectRow(pfRowOf(item), e);
    });
    treeDrag.attach(prefabTree, {rows: '.pf-item, .pf-folder-head', ghost: document.getElementById('pfDragGhost'),
                                 begin: pfDragBegin, drop: pfMoveSelection});
  }
  var prefabLoadBtn = document.getElementById('prefabLoadBtn');
  if (prefabLoadBtn) prefabLoadBtn.addEventListener('click', function(){
    var name = document.getElementById('pcName').value; if (!name) return;
    pfLoadPlace(name, selectedPrefabFolder, selectedPrefabKind);
  });
  // Export the prefab and the mod content it uses as one ZIP.
  var prefabExportBtn = document.getElementById('prefabExportBtn');
  if (prefabExportBtn) prefabExportBtn.addEventListener('click', function(){
    var name = document.getElementById('pcName').value; if (!name) return;
    post({cmd:'exportPrefab', name: name, folder: selectedPrefabFolder});
  });
  // Import the prefab into the library and its carried content into the cache.
  var prefabImportBtn = document.getElementById('prefabImportBtn');
  if (prefabImportBtn) prefabImportBtn.addEventListener('click', function(){ post({cmd:'importPrefab'}); });
  ['pcDesc', 'pcTags'].forEach(function(id){
    var el = document.getElementById(id); if (!el) return;
    el.addEventListener('blur', savePrefabMetaIfChanged);
  });
  document.getElementById('pcTags').addEventListener('keydown', function(e){
    if (e.key === 'Enter') { e.preventDefault(); savePrefabMetaIfChanged(); }
  });
  npSelInfo = document.getElementById('npSelInfo');
  // right-click menu on prefab items (reuses the entities #ctxmenu)
  if (prefabTree) prefabTree.addEventListener('contextmenu', function(e){
    var fhead = e.target.closest('.pf-folder-head');
    if (fhead) {
      e.preventDefault();
      var folder = fhead.parentNode;
      ctx.innerHTML = '';
      addCtx('Rename', function(){ renameFolder(folder); });
      addCtx('Delete', function(){ deleteFolder(folder); });
      openCtx(e.pageX, e.pageY);
      return;
    }
    var item = e.target.closest('.pf-item');
    if (!item) {
      e.preventDefault();
      ctx.innerHTML = '';
      addCtx('New folder', startNewPrefabFolder);
      openCtx(e.pageX, e.pageY);
      return;
    }
    e.preventDefault();
    var crow = pfRowOf(item);
    if (prefabTree.classList.contains('pf-multi') && pfSelHas(crow)) {
      ctx.innerHTML = '';
      addCtxMoveTo(pfMoveTargets(pfSel, prefabData), e.pageX, e.pageY, pfMoveSelection);
      addCtx('Delete ' + pfSelItemCount(pfSel, prefabData) + ' prefabs', pfDeleteSelection);
      openCtx(e.pageX, e.pageY);
      return;
    }
    pfSelectRow(crow, null);
    var nm = crow.name;
    var folder = crow.folder;
    ctx.innerHTML = '';
    addCtx('Load / Place', function(){ pfLoadPlace(nm, folder, pfKindOf(folder, nm)); });
    addCtx('Rename', function(){ renamePrefabItem(item); });
    addCtxMoveTo(pfMoveTargets(pfSel, prefabData), e.pageX, e.pageY, pfMoveSelection);
    addCtx('Delete', function(){ showConfirm('Delete "' + nm + '"? Its file goes to the Windows Recycle Bin.', function(){ post({cmd:'deletePrefab', name: nm, folder: folder}); }, 'Delete prefab', 'Delete'); });
    openCtx(e.pageX, e.pageY);
  });

  var pcCreateBtn = document.getElementById('prefabCreateBtn');
  if (pcCreateBtn) pcCreateBtn.addEventListener('click', function(){
    if (!pfCreateGate(edMode, editorSelCount).enabled) return;
    npModuleMode = !!(edMode.known && edMode.blueprint);
    var hint = document.getElementById('npHoverHint');
    if (hint) hint.hidden = npModuleMode;
    if (npSelInfo) npSelInfo.textContent = pfCreateSelText();
    showPrefabModal(true); updateCreateBtn();
  });
  var npCancel = document.getElementById('npCancel');
  if (npCancel) npCancel.addEventListener('click', function(){ showPrefabModal(false); });
  var npCreate = document.getElementById('npCreate');
  updateCreateBtn();
  if (npCreate) npCreate.addEventListener('click', function(){
    if (npCreate.disabled) return;
    var name = (document.getElementById('npName').value || '').trim();
    if (!name) { if (typeof toast === 'function') toast('Enter a name', 'warn'); return; }
    function doCreate(){
      var desc = (document.getElementById('npDesc').value || '').trim();
      var tags = parseTagsInput(document.getElementById('npTags').value);
      pendingCreateMeta = (desc || tags.length) ? {name: name, body: JSON.stringify({desc: desc, tags: tags})} : null;
      post({cmd: npModuleMode ? 'createModulePrefab' : 'createPrefab', name: name});
      showPrefabModal(false);
      document.getElementById('npName').value=''; document.getElementById('npDesc').value=''; document.getElementById('npTags').value='';
    }
    if (currentPrefabNames.indexOf(name) !== -1) {
      if (npModuleMode) { toast('A prefab named "' + name + '" already exists. Choose another name.', 'warn'); return; }
      showConfirm('A prefab named "' + name + '" already exists. Replace it with this selection?', doCreate, 'Replace prefab', 'Replace');
    }
    else doCreate();
  });

  }


if (typeof module !== 'undefined' && module.exports) {
  module.exports = {
    pfKindOf: pfKindOf,
    pfKindOfDetail: pfKindOfDetail,
    pfModuleSummary: pfModuleSummary,
    pfSelKey: pfSelKey,
    pfItemName: pfItemName,
    pfRowIcon: pfRowIcon,
    pfVisibleRows: pfVisibleRows,
    pfRangeRows: pfRangeRows,
    pfPlanMove: pfPlanMove,
    pfSelItemCount: pfSelItemCount,
    pfMoveTargets: pfMoveTargets,
    pfModsParse: pfModsParse,
    pfModLabel: pfModLabel,
    pfModState: pfModState,
    pfModsBadge: pfModsBadge,
    pfModsDetail: pfModsDetail,
    pfModsLoadToast: pfModsLoadToast,
    pfFileResultToast: pfFileResultToast,
    pfBudgetIsHeld: pfBudgetIsHeld,
    pfPreviewChrome: pfPreviewChrome,
    pfShellSync: pfShellSync,
    pfLegendSetOpen: pfLegendSetOpen,
    pfLegendIsOpen: pfLegendIsOpen,
    pfLegendAction: pfLegendAction,
    pfCreateGate: pfCreateGate,
    pfPlaceToast: pfPlaceToast,
    pfModuleSentence: pfModuleSentence,
    pfModulePlaceToast: pfModulePlaceToast,
    pfModuleCreateToast: pfModuleCreateToast,
    parseTagsInput: parseTagsInput,
    initPrefabsTab: initPrefabsTab
  };
}
