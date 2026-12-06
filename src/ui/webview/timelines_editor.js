/* timelines_editor.js -- Timelines tab: folder tree, serialized timeline parser and
 * patcher, typed eventCall argument widgets, entity combo, inspector, canvas host and
 * tree drag/drop/rename handlers. Loaded into the WebView page and Node sandboxes. Pure ASCII. */

  // Timelines tree. A timeline's folder is the part of its display name before the first "/", so folders
  // travel with the map; an empty folder exists only in this window, and moves, renames and deletions are
  // display-name writes through setDisplayNames. Row, range and drop planning reuse the Prefabs tab's
  // pfVisibleRows / pfRangeRows / pfPlanMove with eids as item names.
  var tlFolders = [];          // empty folders kept for this window (names)
  var tlOpenFolders = {};      // folder name -> true, kept in the timelines.open_folders setting
  var tlListSeen = false;      // prune that set against the map only once a list has arrived
  var tlSel = [];              // [{folder, name:'<eid>'}] with name '' for a folder row
  var tlAnchor = null;
  var tlLabels = {};           // '<eid>' -> {leaf, id, name}
  function tlSplitName(name) {
    var i = (name || '').indexOf('/');
    if (i <= 0 || i === name.length - 1) return {folder: '', leaf: name || ''};
    return {folder: name.slice(0, i), leaf: name.slice(i + 1)};
  }
  function tlJoinName(folder, leaf) { return folder ? folder + '/' + leaf : leaf; }
  // Safe leaf name when moving or re-homing a timeline. Unnamed timelines carry slashes in their
  // entity ID (e.g. "<map>/snapmaps/<id>"); never copy those slashes into displayName or moving
  // back to root will peel each segment off as a bogus folder.
  function tlLeafForMove(lab, toFolder) {
    if (!lab) return '';
    var id = String(lab.id || '');
    if (!lab.name || lab.leaf === id) {
      if (!toFolder) return '';
      var seg = id.split('/').pop() || id;
      return seg.replace(/\//g, '-');
    }
    var leaf = String(lab.leaf || '');
    if (leaf.indexOf('/') !== -1) {
      if (id && id.length > leaf.length && id.slice(-leaf.length) === leaf && id.charAt(id.length - leaf.length - 1) === '/') {
        if (!toFolder) return '';
        leaf = leaf.split('/').pop() || leaf;
      } else {
        leaf = leaf.replace(/\//g, '-');
      }
    }
    return leaf;
  }
  function receiveTimelineOpenFolders(d) {
    var names = [];
    if (d.result === 1) { try { var parsed = JSON.parse(d.valueJson); if (Array.isArray(parsed)) names = parsed; } catch (e) {} }
    tlOpenFolders = {};
    for (var i = 0; i < names.length; i++) if (typeof names[i] === 'string' && names[i]) tlOpenFolders[names[i]] = true;
    renderTimelineList();
  }
  function tlPersistOpenFolders() { configSet(TIMELINE_OPEN_FOLDERS_KEY, Object.keys(tlOpenFolders)); }
  function tlSetFolderOpen(name, open) {
    if (!name) return;
    if (open) tlOpenFolders[name] = true; else delete tlOpenFolders[name];
    tlPersistOpenFolders();
  }
  // The tree's data in the prefab helpers' shape: folders from the names plus the empty ones.
  function tlTreeData() {
    var byFolder = {}, order = [], root = [];
    tlLabels = {};
    for (var i = 0; i < allTimelines.length; i++) {
      var t = allTimelines[i], sp = tlSplitName(t.name || ''), key = String(t.eid);
      tlLabels[key] = {leaf: sp.leaf || t.id, id: t.id, name: t.name || '', folder: sp.folder};
      if (sp.folder) { if (!byFolder[sp.folder]) { byFolder[sp.folder] = []; order.push(sp.folder); } byFolder[sp.folder].push(key); }
      else root.push(key);
    }
    for (var f = 0; f < tlFolders.length; f++) if (tlFolders[f] && !byFolder[tlFolders[f]]) { byFolder[tlFolders[f]] = []; order.push(tlFolders[f]); }
    order.sort(function(a, b){ return a.toLowerCase() < b.toLowerCase() ? -1 : a.toLowerCase() > b.toLowerCase() ? 1 : 0; });
    var folders = [];
    for (var o = 0; o < order.length; o++) folders.push({name: order[o], items: byFolder[order[o]]});
    return {root: root, folders: folders};
  }
  function tlTagMap() {
    var m = {};
    for (var k in tlLabels) if (tlLabels.hasOwnProperty(k)) {
      var l = tlLabels[k];
      m[(l.folder ? l.folder + '/' : '') + k] = [l.leaf, l.id, l.name];
    }
    return m;
  }
  function tlSelKey(r) { return pfSelKey(r); }
  function tlSelHas(r) { var k = tlSelKey(r); for (var i = 0; i < tlSel.length; i++) if (tlSelKey(tlSel[i]) === k) return true; return false; }
  function tlRowOf(el) {
    if (!el) return null;
    if (el.classList.contains('tl-item')) return {folder: el.getAttribute('data-folder') || '', name: el.getAttribute('data-eid')};
    if (el.classList.contains('pf-folder-head')) return {folder: el.parentNode.getAttribute('data-folder-name') || '', name: ''};
    return null;
  }
  function renderTimelineList() {
    var listEl = document.getElementById('timelineList'); if (!listEl) return;
    var filterEl = document.getElementById('timelineFilter');
    var filter = filterEl ? filterEl.value.toLowerCase() : '';
    var scroll = listEl.scrollTop;
    var data = tlTreeData();
    var present = {}; for (var pi = 0; pi < data.folders.length; pi++) present[data.folders[pi].name] = true;
    var pruned = false;
    if (tlListSeen) for (var on in tlOpenFolders) if (tlOpenFolders.hasOwnProperty(on) && !present[on]) { delete tlOpenFolders[on]; pruned = true; }
    if (pruned) tlPersistOpenFolders();
    document.getElementById('tlBadge').textContent = allTimelines.length;
    var createBtn = document.getElementById('createTimelineBtn');
    if (createBtn) {
      var canCreate = allEntities.length > 0;
      createBtn.disabled = !canCreate;
      createBtn.setAttribute('title', canCreate ? 'Create New Timeline: a new timeline is staged for placement in the 3D view and opens here once placed' : 'Create New Timeline: open a map in the editor first');
    }
    if (!allTimelines.length && !data.folders.length) {
      visibleTlEids = [];
      listEl.innerHTML = '<div class="list-empty">No timelines yet -- press + to create one.</div>';
      return;
    }
    var rows = pfVisibleRows(data, tlTagMap(), filter, tlOpenFolders);
    var h = '', openBody = false; visibleTlEids = [];
    for (var r = 0; r < rows.length; r++) {
      var row = rows[r];
      if (!row.name) {
        if (openBody) { h += '</div></div>'; openBody = false; }
        h += '<div class="pf-folder' + (row.open ? ' pf-open' : '') + '" data-folder-name="' + esc(row.folder) + '">'
           + '<div class="pf-folder-head" draggable="true"><span class="pf-caret">' + iconSvg('chevron-down') + '</span><span class="tree-icon">' + iconSvg(row.open ? 'folder-open' : 'folder') + '</span><span class="pf-fname">' + esc(row.folder) + '</span><span class="pf-fcount">' + row.count + '</span></div>'
           + '<div class="pf-folder-body">';
        openBody = true;
        continue;
      }
      if (!row.folder && openBody) { h += '</div></div>'; openBody = false; }
      var lab = tlLabels[row.name] || {leaf: row.name, id: '', name: ''};
      var eidN = parseInt(row.name, 10);
      visibleTlEids.push(eidN);
      var tlRowDirty = tlDirty && !!tlModel && eidN === selectedTlEid;
      var hasLeafName = !!(lab.name && lab.leaf && lab.id);
      var tlLabel = lab.id
        ? (esc(lab.id) + (hasLeafName ? (': <span class="name">' + esc(lab.leaf) + '</span>') : ''))
        : esc(lab.leaf);
      var tlTitle = lab.id ? (lab.id + (hasLeafName ? ': ' + lab.leaf : '')) : lab.leaf;
      h += '<div class="pf-item tl-item' + (tlRowDirty ? ' tl-dirty' : '') + '" draggable="true" data-folder="' + esc(row.folder) + '" data-eid="' + esc(row.name) + '" title="' + esc(tlTitle) + '"><span class="tree-icon"' + (tlRowDirty ? ' title="Unsaved changes"' : '') + '>' + iconSvg('clock') + '</span><span class="pf-label">' + tlLabel + '</span></div>';
    }
    if (openBody) h += '</div></div>';
    listEl.innerHTML = rows.length ? h : '<div class="list-empty">No matches.</div>';
    // selection rows that vanished (deleted timelines, renamed folders) drop out
    var keep = [];
    for (var si = 0; si < tlSel.length; si++) {
      var sr = tlSel[si];
      if (sr.name ? (tlLabels[sr.name] && tlLabels[sr.name].folder === sr.folder) : !!present[sr.folder]) keep.push(sr);
    }
    tlSel = keep;
    tlPaintSelection();
    listEl.scrollTop = scroll;
  }
  function tlPaintSelection() {
    var listEl = document.getElementById('timelineList'); if (!listEl) return;
    listEl.querySelectorAll('.selected').forEach(function(s){ s.classList.remove('selected'); });
    listEl.querySelectorAll('.tl-item, .pf-folder-head').forEach(function(el){ var r = tlRowOf(el); if (r && tlSelHas(r)) el.classList.add('selected'); });
    listEl.classList.toggle('pf-multi', tlSel.length > 1 || (tlSel.length === 1 && !tlSel[0].name));
  }
  // The open timeline's clock icon takes the pending colour while it has unsaved changes,
  // and Save / Revert follow the same dirty state (matching Entities and Settings).
  function tlPaintDirty() {
    var dirty = tlDirty && !!tlModel;
    var saveBtn = document.getElementById('saveTimelineBtn');
    var revertBtn = document.getElementById('revertTimelineBtn');
    if (saveBtn) saveBtn.disabled = !dirty;
    if (revertBtn) revertBtn.disabled = !dirty;
    var listEl = document.getElementById('timelineList'); if (!listEl) return;
    var rows = listEl.querySelectorAll('.tl-item');
    for (var i = 0; i < rows.length; i++) {
      var on = dirty && parseInt(rows[i].getAttribute('data-eid'), 10) === selectedTlEid;
      rows[i].classList.toggle('tl-dirty', on);
      var icon = rows[i].querySelector('.tree-icon');
      if (icon) { if (on) icon.setAttribute('title', 'Unsaved changes'); else icon.removeAttribute('title'); }
    }
  }
  function tlOpen(eid) {
    if (eid === selectedTlEid && tlModel) return;   // already open -- don't silently discard unsaved edits on a re-click; use Revert for that
    tlSavePendingEid = -1;
    selectedTlEid = eid;
    renderTimelineList();
    post({cmd:'openTimeline', eid: selectedTlEid});
  }
  // Click selection: plain = this row only (a timeline opens); Ctrl = toggle; Shift = range.
  function tlSelectRow(row, e) {
    if (e && e.shiftKey) {
      var filterEl = document.getElementById('timelineFilter');
      tlSel = pfRangeRows(pfVisibleRows(tlTreeData(), tlTagMap(), filterEl ? filterEl.value : '', tlOpenFolders), tlAnchor, row);
    } else if (e && (e.ctrlKey || e.metaKey)) {
      if (tlSelHas(row)) { var k = tlSelKey(row); tlSel = tlSel.filter(function(r){ return tlSelKey(r) !== k; }); }
      else tlSel.push(row);
      tlAnchor = row;
    } else {
      tlSel = [row]; tlAnchor = row;
      if (row.name) tlOpen(parseInt(row.name, 10));
    }
    tlPaintSelection();
  }
  // Rename timelines so they live in `toFolder` ('' = root); a selected folder moves its timelines.
  function tlMoveSelection(toFolder) {
    var plan = pfPlanMove(tlSel, tlTreeData(), toFolder);
    if (!plan.moves.length) return;
    var eids = [], names = [];
    for (var i = 0; i < plan.moves.length; i++) {
      var lab = tlLabels[plan.moves[i].name]; if (!lab) continue;
      eids.push(parseInt(plan.moves[i].name, 10)); names.push(tlJoinName(toFolder, tlLeafForMove(lab, toFolder)));
    }
    if (!eids.length) return;
    tlSel = tlSel.filter(function(r){ return !!r.name; }).map(function(r){ return eids.indexOf(parseInt(r.name, 10)) !== -1 ? {folder: toFolder, name: r.name} : r; });
    if (tlAnchor && tlAnchor.name && eids.indexOf(parseInt(tlAnchor.name, 10)) !== -1) tlAnchor = {folder: toFolder, name: tlAnchor.name};
    if (toFolder) tlSetFolderOpen(toFolder, true);
    post({cmd:'setDisplayNames', eids: eids, names: names});
    toast('Moving ' + eids.length + ' timeline' + (eids.length === 1 ? '' : 's') + (toFolder ? ' to "' + toFolder + '"' : ' to the root'), 'ok');
  }
  function tlRenameFolderTo(oldName, newName) {
    var eids = [], names = [];
    for (var k in tlLabels) if (tlLabels.hasOwnProperty(k) && tlLabels[k].folder === oldName) { eids.push(parseInt(k, 10)); names.push(tlJoinName(newName, tlLeafForMove(tlLabels[k], newName))); }
    // a delete drops the folder from the empty-folder list; a rename re-labels it
    tlFolders = tlFolders.filter(function(f){ return f && f !== oldName; });
    if (newName && tlFolders.indexOf(newName) === -1 && !eids.length) tlFolders.push(newName);
    if (tlOpenFolders[oldName]) { delete tlOpenFolders[oldName]; if (newName) tlSetFolderOpen(newName, true); else tlPersistOpenFolders(); }
    if (eids.length) post({cmd:'setDisplayNames', eids: eids, names: names});
    renderTimelineList();
  }
  // Move through visible timeline rows and open the one landed on (mirrors moveEntitySelection).
  function moveTimelineSelection(delta) {
    if (!visibleTlEids.length) return;
    var idx = (selectedTlEid !== -1) ? visibleTlEids.indexOf(selectedTlEid) : -1;
    var next = (idx === -1) ? (delta > 0 ? 0 : visibleTlEids.length - 1)
                             : Math.min(visibleTlEids.length - 1, Math.max(0, idx + delta));
    var newEid = visibleTlEids[next];
    if (newEid === selectedTlEid) return;
    var lab = tlLabels[String(newEid)];
    tlSel = [{folder: lab ? lab.folder : '', name: String(newEid)}]; tlAnchor = tlSel[0];
    tlOpen(newEid);
    var row = document.querySelector('#timelineList .tl-item[data-eid="' + newEid + '"]');
    if (row) row.scrollIntoView({block: 'nearest'});
  }
  // Create New Timeline: a one-entity prefab (idTarget_Timeline on the portable inherit) staged for
  // the editor's native paste, like the asset browser's New entity. It lands where the user clicks
  // in Object mode and opens here as soon as the entity rescan lists it. A selected folder names it.
  var tlCreatePending = null;   // {before: {eid:true}, folder}
  function tlNewTimelinePrefab(displayName) {
    var I = '               ';
    return neePrefab({cls: 'idTarget_Timeline', inherit: 'snapmaps/unknown'},
                     I + '"spawnPosition" : { "x" : 0, "y" : 0, "z" : 0 }', displayName);
  }
  function tlCreateTimeline() {
    if (!allEntities.length) { toast('Open a map in the editor first', 'warn'); return; }
    if (edMode.known && !edMode.entityMode) { toast('Switch to Object mode (Tab in the editor) first: a new timeline is placed in the 3D view', 'warn'); return; }
    var folder = '';
    if (tlSel.length === 1) folder = tlSel[0].name ? (tlLabels[tlSel[0].name] || {}).folder || '' : tlSel[0].folder;
    else if (selectedTlEid !== -1 && tlLabels[String(selectedTlEid)]) folder = tlLabels[String(selectedTlEid)].folder;
    var before = {}; for (var i = 0; i < allTimelines.length; i++) before[allTimelines[i].eid] = true;
    tlCreatePending = {before: before, folder: folder};
    post({cmd:'newEntity', label: 'Timeline', json: tlNewTimelinePrefab(tlJoinName(folder, 'New Timeline'))});
  }
  function tlOnNewEntityResult(d) {
    if (d.result === 1) { toast('New timeline staged -- click in the 3D view to place it; it opens here once placed', 'ok'); return; }
    tlCreatePending = null;
    if (d.result === -2) toast('Move the mouse off that entity first -- the editor will not paste while hovering one', 'warn');
    else if (d.result === -3) toast('Deselect in the 3D view first -- a new timeline cannot be pasted over a selection', 'warn');
    else toast('Could not start a new timeline. ' + EDITOR_NOT_ANSWERED, 'err');
  }
  // After a placement the rescan lists the new timeline: select and open it.
  function tlCheckCreated() {
    if (!tlCreatePending) return;
    for (var i = 0; i < allTimelines.length; i++) {
      var t = allTimelines[i];
      if (!tlCreatePending.before[t.eid]) {
        var lab = tlSplitName(t.name || '');
        tlCreatePending = null;
        tlSel = [{folder: lab.folder, name: String(t.eid)}]; tlAnchor = tlSel[0];
        if (lab.folder) tlSetFolderOpen(lab.folder, true);
        tlOpen(t.eid);
        var tab = document.querySelector('.tabstrip .tab[data-tab=timelines]');
        if (tab && !tab.classList.contains('active')) tab.click();
        toast('Placed "' + (t.name || t.id) + '"', 'ok');
        return;
      }
    }
  }

  // Timeline parsing and rendering.
  // The engine decl uses numbered pseudo-lists: { num: N, "item[0]": .., "item[1]": .. }. Mirrors tl_list_items.
  function tlListItems(obj) {
    if (!obj || typeof obj !== 'object') return [];
    var num = obj.num || obj['\nnum'] || 0;
    var out = [];
    for (var i = 0; i < num; i++) { var k = 'item[' + i + ']'; if (obj[k] !== undefined) out.push(obj[k]); }
    return out;
  }
  // the eventDef key has three spellings in the engine's serialized JSON.
  function tlEventDef(eventCall) {
    if (!eventCall) return '';
    return eventCall['eventDef'] || eventCall['eventHandle_t eventDef'] || eventCall['\neventHandle_t eventDef'] || '';
  }
  // Read raw argument pairs when no catalog schema can select an editable widget.
  function tlArgPairs(argObj) {
    if (!argObj || typeof argObj !== 'object') return [];
    var pairs = [];
    for (var k in argObj) {
      if (!argObj.hasOwnProperty(k)) continue;
      var v = argObj[k];
      if (k === 'decl' && v && typeof v === 'object') {          // nested {declType:{name}}
        for (var dt in v) { if (v.hasOwnProperty(dt)) pairs.push({label: dt, value: String(v[dt])}); }
      } else if (v && typeof v === 'object') {                   // vec3/color {x,y,z}
        var comps = []; for (var c in v) { if (v.hasOwnProperty(c)) comps.push(v[c]); }
        pairs.push({label: k, value: comps.join(' ')});
      } else {
        pairs.push({label: k, value: String(v)});
      }
    }
    return pairs;
  }
  // Map catalog types to editable widgets. Declaration/enum choices arrive from the
  // backend; entity choices use the live list. Unknown types remain text inputs.
  var TL_DECL_ALIASES = { 'idSoundShader*': 'sound', 'idActorModifier*': 'actormodifier', 'idMaterial*': 'material' };   // non-"idDecl" decl-pointers -> their decl-type short-name
  function tlClassifyArg(typeName) {
    if (typeName === 'float') return 'float';
    if (typeName === 'int') return 'int';
    if (typeName === 'bool') return 'bool';
    if (typeName === 'vec3' || typeName === 'angles' || typeName === 'color') return 'vecn';
    if (typeName === 'entity') return 'entity';
    if (typeName === 'string' || typeName === 'animWebPath' || typeName === 'jointName' ||
        typeName === 'jointTag' || typeName === 'animAlias' || typeName === 'md6Anim')
      return 'text';
    if (typeName && typeName.indexOf('idDecl') === 0) return 'decl';
    if (TL_DECL_ALIASES[typeName]) return 'decl';
    return 'enum';   // catch-all: a non-builtin, non-decl type name
  }
  // Reduce declaration pointer types to their serialized short-name key; apply explicit aliases.
  function tlDeclResclass(typeName) {
    if (TL_DECL_ALIASES[typeName]) return TL_DECL_ALIASES[typeName];
    var s = typeName || '';
    if (s.length > 6 && s.substring(0, 6) === 'idDecl') s = s.substring(6);
    var out = '';
    for (var i = 0; i < s.length; i++) { if (s[i] === '*') break; out += s[i].toLowerCase(); }
    return out;
  }
  // Vector component keys follow engine types; default to x/y/z.
  function tlVecnKeys(typeName) {
    if (typeName === 'color') return ['r', 'g', 'b', 'a'];
    if (typeName === 'angles') return ['pitch', 'yaw', 'roll'];
    return ['x', 'y', 'z'];
  }
  // Seed a new argument with its serialized shape. Asset choices may override its key;
  // use the same commit key here and on write to avoid duplicate entries.
  function tlDefaultArgValue(typeName, assetCommitKey) {
    if (assetCommitKey) { var a2 = {}; a2[assetCommitKey] = ''; return a2; }
    var kind = tlClassifyArg(typeName);
    if (kind === 'bool') return { bool: false };
    if (kind === 'float') return { float: '0' };
    if (kind === 'int') return { int: '0' };
    if (kind === 'text') { var o = {}; o[typeName] = ''; return o; }
    if (kind === 'decl') { var d = {}; d[tlDeclResclass(typeName)] = ''; return { decl: d }; }
    if (kind === 'vecn') {
      var keys = tlVecnKeys(typeName), comp = {};
      for (var i = 0; i < keys.length; i++) comp[keys[i]] = '0';
      var v = {}; v[typeName] = comp; return v;
    }
    if (kind === 'enum') { var e2 = {}; e2[typeName] = ''; return e2; }   // flat {<enumType>:<MEMBER>}, same shape as 'text'
    return {};
  }
  // Label arguments by catalog name/type, falling back to the type or unknown position.
  // Fallback role hints for arguments missing generated descriptions.
  function tlArgRole(name, type) {
    if (name === 'modelIndex') return 'which render-model (index)';
    if (name === 'tag' || name === 'tagName') return 'skeleton attach point (joint tag)';
    if (name === 'anim' || name === 'animHandle') return 'an animation';
    if (name === 'animAlias') return 'a named animation';
    if (type === 'animWebPath') return 'an anim-web path';
    if (name === 'shader' || type === 'idSoundShader*') return 'a sound shader';
    if (type === 'soundChannel_t') return 'the audio channel';
    if (type === 'entity') return 'a target entity';
    if (type === 'bool') return 'on / off';
    if (type === 'vec3') return 'an x y z vector';
    if (type === 'color') return 'an r g b a color';
    if (type === 'int' || type === 'float') return 'a number';
    return null;
  }
  // The event's description and its parameters' with scannable visual hierarchy.
  function tlEventDescHtml(eventDef) {
    var def = eventCatalogByName[eventDef];
    if (!def) return '<div class="ev-doc"><div class="ev-doc-name">' + esc(eventDef || '') + '</div></div>';
    var doc = eventDocsByName[eventDef];
    var s = '<div class="ev-doc"><div class="ev-doc-name">' + esc(eventDef) + '</div>';
    if (doc && doc.summary) {
      s += '<div class="ev-doc-summary">' + esc(doc.summary) + '</div>';
      if (def.args.length) {
        s += '<div class="ev-doc-args">';
        for (var j = 0; j < def.args.length; j++) {
          var an = (def.args[j].name && def.args[j].name.length) ? def.args[j].name : def.args[j].type;
          var ad = (doc.args && doc.args[def.args[j].name]) || tlArgRole(def.args[j].name || '', def.args[j].type || '');
          s += '<div class="ev-doc-arg"><span class="ev-doc-arg-name">' + esc(an) + '</span>'
             + (ad ? ('<span class="ev-doc-arg-desc">' + esc(ad) + '</span>') : '') + '</div>';
        }
        s += '</div>';
      }
    } else {
      if (def.args.length === 0) s += '<div class="ev-doc-summary">Takes no parameters.</div>';
      else {
        s += '<div class="ev-doc-args">';
        for (var k = 0; k < def.args.length; k++) {
          var an2 = (def.args[k].name && def.args[k].name.length) ? def.args[k].name : def.args[k].type;
          var role = tlArgRole(def.args[k].name || '', def.args[k].type || '');
          s += '<div class="ev-doc-arg"><span class="ev-doc-arg-name">' + esc(an2) + '</span>'
             + (role ? ('<span class="ev-doc-arg-desc">' + esc(role) + '</span>') : '') + '</div>';
        }
        s += '</div>';
      }
    }
    s += '</div>';
    return s;
  }
  // The catalogue arrives after the first render of a timeline (it is requested
  // then), so the 'events' handler renders the open timeline again with it.
  function tlSetEventCatalog(items) {
    var byName = {};
    for (var i = 0; i < (items || []).length; i++) byName[items[i].name] = items[i];
    return byName;
  }
  function tlArgLabel(argSchema, argVal) {
    if (!argSchema) {
      // No catalogue entry (yet): the stored value's key is its type.
      var keys = (argVal && typeof argVal === 'object') ? Object.keys(argVal) : [];
      return keys.length === 1 ? keys[0] + '  (not in the event catalogue)' : '(unknown arg)';
    }
    var nm = (argSchema.name && argSchema.name.length) ? argSchema.name : argSchema.type;
    return nm + '  (' + argSchema.type + ')';
  }
  // Render typed argument widgets, or raw pairs without a usable schema.
  // Use delegated listeners because event rows are replaced on each rebuild.
  function tlRenderArgRow(argSchema, argIdx, argVal, tabEntitySlug) {
    var kind = argSchema ? tlClassifyArg(argSchema.type) : 'unknown';
    var label = esc(tlArgLabel(argSchema, argVal));
    // Per-entity asset choices take precedence over the normal widget; empty choices fall through.
    var asset = tlAssetCategoryFor(argSchema, tabEntitySlug);
    if (asset) {
      var assetRaw = (argVal && argVal[asset.commitKey] !== undefined) ? String(argVal[asset.commitKey]) : '';
      var assetDisp = assetRaw ? tlAssetDisplayFor(asset.items, assetRaw) : '';
      var assetResKey = 'asset:' + asset.category + ':' + tabEntitySlug;
      argResclassCache[assetResKey] = asset.items;   // already have the data client-side -- no fetch needed
      return '<div class="ev-arg-row"><label>' + label + '</label>'
           + '<div class="combo ev-arg-combo" data-resclass="' + esc(assetResKey) + '">'
           +   '<input type="text" class="ev-arg-input" data-argidx="' + argIdx + '" data-assetkey="' + esc(asset.commitKey) + '" autocomplete="off" value="' + esc(assetDisp) + '">'
           +   '<button type="button" class="combo-arrow icon-button" aria-label="Show options">' + iconSvg('chevron-down') + '</button><div class="combo-list"></div>'
           + '</div></div>';
    }
    if (kind === 'bool') {
      var checked = !!(argVal && argVal[argSchema.type]);
      return '<div class="ev-arg-row"><label>' + label + '</label><input type="checkbox" class="ev-arg-input" data-argidx="' + argIdx + '"' + (checked ? ' checked' : '') + '></div>';
    }
    if (kind === 'float' || kind === 'int' || kind === 'text') {
      var val = (argVal && argVal[argSchema.type] !== undefined) ? argVal[argSchema.type] : '';
      return '<div class="ev-arg-row"><label>' + label + '</label><input type="text" class="ev-arg-input" data-argidx="' + argIdx + '" value="' + esc(String(val)) + '"></div>';
    }
    if (kind === 'decl') {
      // Declaration values nest under their short-name key. Write metadata belongs on the
      // input; dropdown cache metadata belongs on the wrapping combo.
      var declKey = tlDeclResclass(argSchema.type);
      var declVal = (argVal && argVal.decl && argVal.decl[declKey] !== undefined) ? argVal.decl[declKey] : '';
      if (!argResclassCache[declKey] && !argResclassRequested[declKey]) { argResclassRequested[declKey] = true; post({cmd:'enumArgResclass', resClass: declKey}); }
      return '<div class="ev-arg-row"><label>' + label + '</label>'
           + '<div class="combo ev-arg-combo" data-resclass="' + esc(declKey) + '">'
           +   '<input type="text" class="ev-arg-input" data-argidx="' + argIdx + '" data-declkey="' + esc(declKey) + '" autocomplete="off" value="' + esc(String(declVal)) + '">'
           +   '<button type="button" class="combo-arrow icon-button" aria-label="Show options">' + iconSvg('chevron-down') + '</button><div class="combo-list"></div>'
           + '</div></div>';
    }
    if (kind === 'enum') {
      // Enum values stay flat and use a dropdown of engine constants.
      var enumType = argSchema.type;
      var enumVal = (argVal && argVal[enumType] !== undefined) ? argVal[enumType] : '';
      if (!argResclassCache[enumType] && !argResclassRequested[enumType]) { argResclassRequested[enumType] = true; post({cmd:'enumArgResclass', resClass: enumType}); }
      return '<div class="ev-arg-row"><label>' + label + '</label>'
           + '<div class="combo ev-arg-combo" data-resclass="' + esc(enumType) + '">'
           +   '<input type="text" class="ev-arg-input" data-argidx="' + argIdx + '" autocomplete="off" value="' + esc(String(enumVal)) + '">'
           +   '<button type="button" class="combo-arrow icon-button" aria-label="Show options">' + iconSvg('chevron-down') + '</button><div class="combo-list"></div>'
           + '</div></div>';
    }
    if (kind === 'entity') {
      // Entity choices show friendly labels but commit raw references. Rebuild from the
      // live entity list rather than caching the first result.
      var entVal = (argVal && argVal.entity !== undefined) ? argVal.entity : '';
      var entItems = [];
      for (var ei = 0; ei < allEntities.length; ei++) {
        var ent = allEntities[ei];
        if (isFilterUtilityEntity(ent)) continue;
        entItems.push({ display: ent.name ? (ent.id + ': ' + ent.name) : ent.id, value: ent.id });
      }
      argResclassCache['entity'] = entItems;
      var entDisp = entVal ? tlEntityLabel(entVal) : '';
      return '<div class="ev-arg-row"><label>' + label + '</label>'
           + '<div class="combo ev-arg-combo" data-resclass="entity">'
           +   '<input type="text" class="ev-arg-input" data-argidx="' + argIdx + '" autocomplete="off" value="' + esc(entDisp) + '">'
           +   '<button type="button" class="combo-arrow icon-button" aria-label="Show options">' + iconSvg('chevron-down') + '</button><div class="combo-list"></div>'
           + '</div></div>';
    }
    if (kind === 'vecn') {
      // Vector inputs carry their component and type keys for nested writes.
      var vecKeys = tlVecnKeys(argSchema.type);
      var vecComp = (argVal && argVal[argSchema.type] && typeof argVal[argSchema.type] === 'object') ? argVal[argSchema.type] : {};
      var vecFields = '';
      for (var vk = 0; vk < vecKeys.length; vk++) {
        var vecVal = vecComp[vecKeys[vk]] !== undefined ? vecComp[vecKeys[vk]] : '0';
        vecFields += '<input type="text" class="ev-arg-input ev-arg-vecn" data-argidx="' + argIdx + '" data-vectype="' + esc(argSchema.type) + '" data-veckey="' + esc(vecKeys[vk]) + '" placeholder="' + esc(vecKeys[vk]) + '" value="' + esc(String(vecVal)) + '">';
      }
      return '<div class="ev-arg-row"><label>' + label + '</label><div class="ev-vecn-fields">' + vecFields + '</div></div>';
    }
    // Without a schema for this position, preserve the raw-pair display.
    var pairs = tlArgPairs(argVal);
    if (pairs.length === 0) return '<div class="ev-arg-row"><label>' + label + '</label><span class="arg-val muted">(read only)</span></div>';
    // One pair: the schema label, not the raw on-disk key tlArgPairs would give.
    if (pairs.length === 1) return '<div class="ev-arg-row"><label>' + label + '</label><span class="arg-val">' + esc(pairs[0].value) + '</span></div>';
    // Several pairs (a raw multi-field object with no 1:1 schema mapping): each keeps its raw key.
    var out = '';
    for (var p = 0; p < pairs.length; p++) out += '<div class="ev-arg-row"><label>' + esc(pairs[p].label) + '</label><span class="arg-val">' + esc(pairs[p].value) + '</span></div>';
    return out;
  }
  // Parse a serialized timeline entity into tlModel. Mirrors tl_collect_from_decl.
  function parseTimeline(eid, entityJson) {
    var doc;
    // the April 2024 build's serializer writes block comments; parseScene drops them before JSON.parse
    try { doc = prefabTransform.parseScene(entityJson); } catch (e) { return {eid:eid, ok:false, err:'parse'}; }
    var edit = (((doc.entityDef || {}).state || {}).edit) || {};
    var comp = null, isEnc = false;
    if (edit.componentTimeLine) comp = edit.componentTimeLine;
    else if (edit.encounterComponent) { comp = edit.encounterComponent; isEnc = true; }
    if (!comp) return {eid:eid, ok:true, isEncounter:false, tabs:[], noData:true};
    var entityEvents = comp.entityEvents || {};
    var tabs = tlListItems(entityEvents).map(function(ee){
      var events = tlListItems(ee.events || {}).map(function(ev){
        var call = ev.eventCall || {};
        // Preserve absent eventTime as an empty field so Save omits it instead of adding zero.
        return { time: (ev.eventTime === undefined || ev.eventTime === null ? '' : ev.eventTime), eventDef: tlEventDef(call), args: tlListItems(call.args || {}) };
      });
      return { entity: (ee.entity || ''), events: events };
    });
    return {eid:eid, ok:true, isEncounter:isEnc, tabs:tabs};
  }

  // Commit the timeline model into a fresh entity serialization. Patching the open-time
  // snapshot could overwrite changes made elsewhere, such as movement in the editor.

  // Strip the display-only no-module suffix before committing an engine reference.
  function tlStripNoModuleSuffix(ref) {
    var suffix = ' (no module)';
    if (ref && ref.length >= suffix.length && ref.slice(-suffix.length) === suffix) return ref.slice(0, -suffix.length);
    return ref;
  }
  // The live entity a Runs on value names, or null: its ID, or its "ID: name" label, exactly,
  // with or without the " (no module)" suffix. An ID inside a longer one is a different entity.
  function tlFindEntity(ref) {
    if (!ref) return null;
    var bare = tlStripNoModuleSuffix(ref);
    for (var i = 0; i < allEntities.length; i++) {
      var e = allEntities[i];
      if (!e.id) continue;
      if (bare === e.id || (e.name && bare === e.id + ': ' + e.name)) return e;
    }
    return null;
  }
  // Convert displayed entity labels to canonical references before commit.
  // Keep unmatched free-typed references, such as player1, unchanged.
  function tlResolveCommitRef(entityStr) {
    if (!entityStr) return '';
    var e = tlFindEntity(entityStr);
    return e ? e.id : entityStr;
  }
  // Keep numeric edits as strings while typing, then convert them to JSON numbers at commit.
  // Other argument kinds already have their serialized types.
  function tlCommitArgValue(argVal, argSchema) {
    if (!argVal || typeof argVal !== 'object') return argVal;
    var kind = argSchema ? tlClassifyArg(argSchema.type) : 'unknown';
    var out = {};
    for (var k in argVal) {
      if (!argVal.hasOwnProperty(k)) continue;
      var v = argVal[k];
      if ((kind === 'float' || kind === 'int') && typeof v !== 'object') {
        var n = parseFloat(v); out[k] = isNaN(n) ? 0 : n;
      } else if (kind === 'vecn' && v && typeof v === 'object') {
        var vc = {};
        for (var ck in v) { if (v.hasOwnProperty(ck)) { var cn = parseFloat(v[ck]); vc[ck] = isNaN(cn) ? 0 : cn; } }
        out[k] = vc;
      } else {
        out[k] = v;   // bool (already a real boolean) / decl (already {shortName:string}) / enum / text / asset-string
      }
    }
    return out;
  }
  // Build one event, omitting eventTime unless it is a non-negative integer.
  function tlBuildEventJson(ev, schema) {
    var argsObj = {};
    for (var a = 0; a < ev.args.length; a++) {
      var argSchema = schema && schema.args[a];
      argsObj['item[' + a + ']'] = tlCommitArgValue(ev.args[a], argSchema);
    }
    argsObj['\nnum'] = ev.args.length;   // the args list's count key is "\nnum" (leading newline), unlike the plain "num" of events/entityEvents below, as in the engine's own dump
    var out = { eventCall: { '\neventHandle_t eventDef': ev.eventDef || '', args: argsObj } };
    var t = String(ev.time).trim();
    if (/^\d+$/.test(t)) out.eventTime = parseInt(t, 10);
    return out;
  }
  // One entity-event-list tab: {entity:<stripped ref>, events:{item[0]:..,num:K}}.
  function tlBuildEntityEventJson(tab) {
    var eventsObj = {};
    for (var e = 0; e < tab.events.length; e++) {
      var schema = eventCatalogByName[tab.events[e].eventDef];
      eventsObj['item[' + e + ']'] = tlBuildEventJson(tab.events[e], schema);
    }
    eventsObj.num = tab.events.length;
    return { entity: tlStripNoModuleSuffix(tlResolveCommitRef(tab.entity) || ''), events: eventsObj };
  }
  // The component owns entityEvents; only that indexed list carries num.
  function tlBuildComponentJson() {
    var entityEvents = {};
    for (var t = 0; t < tlModel.tabs.length; t++) entityEvents['item[' + t + ']'] = tlBuildEntityEventJson(tlModel.tabs[t]);
    entityEvents.num = tlModel.tabs.length;
    return { entityEvents: entityEvents };
  }
  // Patch the rebuilt component into fresh entity JSON; return null for an invalid root shape.
  function tlBuildPatchedEntityJson(freshEntityJson) {
    var doc;
    try { doc = prefabTransform.parseScene(freshEntityJson); } catch (e) { return null; }
    if (!doc || typeof doc.entityDef !== 'object' || doc.entityDef === null) return null;
    // A fresh entity can serialize state/edit as null. Check null explicitly before writing fields.
    if (typeof doc.entityDef.state !== 'object' || doc.entityDef.state === null) doc.entityDef.state = {};
    if (typeof doc.entityDef.state.edit !== 'object' || doc.entityDef.state.edit === null) doc.entityDef.state.edit = {};
    var compKey = tlModel.isEncounter ? 'encounterComponent' : 'componentTimeLine';
    var existingComp = doc.entityDef.state.edit[compKey];
    if (typeof existingComp !== 'object' || existingComp === null) existingComp = {};
    existingComp.entityEvents = tlBuildComponentJson().entityEvents;
    doc.entityDef.state.edit[compKey] = existingComp;
    return JSON.stringify(doc);
  }
  // Fetch fresh entity JSON for Save. Mark the pending response so it patches and
  // commits instead of replacing the unsaved local model.
  // Unconnected event calls are not part of the stock entityEvents list, so Save says so first.
  function doSaveTimeline() {
    if (!tlModel) return;
    var loose = (tlModel.loose || []).length;
    var looseTabs = (tlModel.looseTabs || []).length;
    if (loose || looseTabs) {
      var msg;
      if (looseTabs && !loose) {
        msg = (looseTabs === 1 ? '1 entity is' : looseTabs + ' entities are') + ' not connected to this timeline. Unconnected entities and their event calls are not saved into the map until wired to the timeline; the connected ones save as usual.';
      } else if (loose && !looseTabs) {
        msg = (loose === 1 ? '1 event call is' : loose + ' event calls are') + ' not connected to an entity. Unconnected event calls are not saved into the map until each is wired to an entity; the connected ones save as usual.';
      } else {
        msg = (looseTabs === 1 ? '1 entity' : looseTabs + ' entities') + ' and ' + (loose === 1 ? '1 event call' : loose + ' event calls') + ' are not connected. Unconnected items are not saved into the map until wired; the connected ones save as usual.';
      }
      showConfirm(msg, tlSaveNow, 'Save timeline', 'Save anyway');
      return;
    }
    tlSaveNow();
  }
  function tlSaveNow() {
    if (!tlModel) return;
    tlSavePendingEid = tlModel.eid;
    post({cmd:'openTimeline', eid: tlModel.eid, forSave: 1});
  }
  // A timeline resolves each "Runs on" entity once, when the map starts. Players spawn later, so a
  // player1..player8 target is reported as a bad entity and its events never run. Entity-typed
  // arguments are resolved when the event fires, so a player name works there.
  function tlRuntimeTargetNote(ref) {
    if (!/^player[1-8]$/i.test(String(ref || '').trim())) return '';
    return 'Players do not exist yet when a timeline starts, so events on ' + String(ref).trim() +
           ' never run. Target a map entity instead; an entity-typed argument can still name ' +
           String(ref).trim() + ', because it is resolved when the event fires.';
  }
  // Show both ID and display name; the ID disambiguates entities with the same name.
  function tlEntityLabel(ref) {
    if (!ref) return '(no entity)';
    var e = tlFindEntity(ref);
    if (!e) return ref;
    return e.name ? (e.id + ': ' + e.name) : e.id;
  }
  // Resolve the displayed Runs on value to an eid, or -1 for an unmatched reference.
  function tlResolveEntityEid(ref) {
    var e = tlFindEntity(ref);
    return e ? e.eid : -1;
  }
  // Fetch and cache target inheritance lazily. Until it arrives, use ordinary argument widgets.
  function tlResolveEntitySlug(ref) {
    var eid = tlResolveEntityEid(ref);
    if (eid < 0) return null;
    if (entityInheritCache[eid] !== undefined) return entityInheritCache[eid] || null;
    if (!entityInheritRequested[eid]) { entityInheritRequested[eid] = true; post({cmd:'resolveEntityInherit', eid: eid}); }
    return null;
  }
  // Select asset lists by argument name or type before ordinary widget dispatch.
  // Tag arguments force the serialized key to string. Missing class/list data returns null.
  function tlAssetCategoryFor(argSchema, slug) {
    if (!argSchema || !slug) return null;
    var ea = entityAssetsBySlug[slug];
    if (!ea) return null;
    var an = argSchema.name || '';
    // Separate the cache category from the serialized key to prevent cross-category collisions.
    if (an === 'modelIndex' && ea.models && ea.models.length) return { category: 'models', commitKey: 'int', items: ea.models };
    if (argSchema.type === 'animWebPath' && ea.animWeb && ea.animWeb.length) return { category: 'animWeb', commitKey: 'animWebPath', items: ea.animWeb };
    if (argSchema.type === 'md6Anim' && ea.md6Anim && ea.md6Anim.length) return { category: 'md6Anim', commitKey: 'md6Anim', items: ea.md6Anim };
    if (argSchema.type === 'animAlias' && ea.animAlias && ea.animAlias.length) return { category: 'animAlias', commitKey: 'animAlias', items: ea.animAlias };
    if ((an === 'tag' || an === 'tagName') && ea.tagName && ea.tagName.length) return { category: 'tagName', commitKey: 'string', items: ea.tagName };
    return null;
  }
  // Display the label for a stored asset value, falling back to the raw value when absent.
  function tlAssetDisplayFor(items, rawValue) {
    for (var i = 0; i < items.length; i++) if (items[i].value === rawValue) return items[i].display;
    return rawValue;
  }
  // Entity dropdowns show friendly labels and store raw IDs. Opening shows all values;
  // only typing filters by ID/name. Unmatched free-text references remain allowed.
  function tlRenderEntityCombo(showAll) {
    var listEl = document.querySelector('#tlBody .entity-picker .combo-list');
    var inputEl = document.getElementById('tlRunsOn');
    if (!listEl || !inputEl) return;
    var q = showAll ? '' : inputEl.value.toLowerCase();
    // Match the native entity capacity so the dropdown cannot truncate a published list.
    var out = [], cap = 8192;
    for (var i = 0; i < allEntities.length; i++) {
      var e = allEntities[i];
      if (isFilterUtilityEntity(e)) continue;
      var label = e.name ? (e.id + ': ' + e.name) : e.id;
      if (!q || label.toLowerCase().indexOf(q) !== -1) { out.push({id: e.id, label: label}); if (out.length >= cap) break; }
    }
    tlEntityComboItems = out;
    if (tlEntityComboActive >= out.length) tlEntityComboActive = out.length - 1;
    var h = '';
    for (var j = 0; j < out.length; j++) h += '<div class="combo-opt' + (j === tlEntityComboActive ? ' active' : '') + '" data-id="' + esc(out[j].id) + '">' + esc(out[j].label) + '</div>';
    if (out.length === 0) h = '<div class="combo-empty">no matches -- free text is fine (a map entity name)</div>';
    else if (out.length >= cap) h += '<div class="combo-hint">first ' + cap + ' shown -- type to narrow</div>';
    listEl.innerHTML = h;
    var act = listEl.querySelector('.combo-opt.active');
    if (act) act.scrollIntoView({block: 'nearest'});
  }
  // Render this event row's catalog dropdown with the shared browse-versus-filter behavior.
  function tlRenderEventCombo(rowEl, showAll) {
    var inputEl = rowEl.querySelector('.ev-eventdef');
    var listEl = rowEl.querySelector('.combo-list');
    if (!inputEl || !listEl) return;
    var q = showAll ? '' : inputEl.value.toLowerCase();
    // Allow browsing the complete event catalog.
    var out = [], cap = 2000;
    for (var i = 0; i < eventItems.length; i++) {
      var nm = eventItems[i].name;
      if (!q || nm.toLowerCase().indexOf(q) !== -1) { out.push(nm); if (out.length >= cap) break; }
    }
    var h = '';
    for (var j = 0; j < out.length; j++) h += '<div class="combo-opt">' + esc(out[j]) + '</div>';
    if (out.length === 0) h = '<div class="combo-empty">no matches</div>';
    else if (out.length >= cap) h += '<div class="combo-hint">first ' + cap + ' shown -- type to narrow</div>';
    listEl.innerHTML = h;
  }
  // Declaration/enum choices are strings; asset choices separate display and stored value.
  // Keep free text available when choices are empty or still loading.
  function tlRenderArgCombo(comboEl, showAll) {
    var inputEl = comboEl.querySelector('.ev-arg-input');
    var listEl = comboEl.querySelector('.combo-list');
    if (!inputEl || !listEl) return;
    var resClass = comboEl.getAttribute('data-resclass');
    var items = argResclassCache[resClass] || [];
    var q = showAll ? '' : inputEl.value.toLowerCase();
    var out = [];
    for (var i = 0; i < items.length; i++) {
      var disp = (typeof items[i] === 'string') ? items[i] : items[i].display;
      if (!q || disp.toLowerCase().indexOf(q) !== -1) out.push(items[i]);
    }
    var h = '';
    for (var j = 0; j < out.length; j++) {
      var it = out[j];
      var dispJ = (typeof it === 'string') ? it : it.display;
      var valJ = (typeof it === 'string') ? it : it.value;
      h += '<div class="combo-opt" data-value="' + esc(String(valJ)) + '">' + esc(dispJ) + '</div>';
    }
    if (out.length === 0) h = '<div class="combo-empty">' + (items.length === 0 ? 'no known values -- free text is fine' : 'no matches') + '</div>';
    listEl.innerHTML = h;
  }
  // Close the timeline on editor reopen after Play/reload. Cached entity state may have
  // changed, so discard local edits and require a fresh selection before editing again.
  function tlShowEmpty(html, title) {
    var emptyEl = document.getElementById('tlEmpty');
    var editorEl = document.getElementById('tlEditor');
    var bodyEl = document.getElementById('tlBody');
    if (editorEl) editorEl.style.display = 'none';
    if (emptyEl) { emptyEl.style.display = 'flex'; emptyEl.innerHTML = emptyStateHtml('clock', title || 'Select a timeline', html); }
    if (bodyEl) bodyEl.innerHTML = '';
    var footEl = document.getElementById('tlInspFoot');
    if (footEl) footEl.innerHTML = '';
    if (typeof tlCanvas !== 'undefined' && tlCanvas) tlCanvas.unload();
  }
  // Keep the outgoing timeline's node positions and view for when it is opened again this session.
  function tlStashLayout() {
    if (!tlModel || !tlModel.root || typeof tlModel.root.x !== 'number') return;
    tlLayoutCache[tlModel.eid] = { layout: timelineCanvas.captureLayout(tlModel), view: tlCanvas.getView() };
  }
  function tlCloseEditor() {
    tlStashLayout();
    tlSavePendingEid = -1;
    tlModel = null;
    selectedTlEid = -1;
    tlSetDirty(false);
    tlSel = [];
    tlAnchor = null;
    tlShowEmpty(EMPTY_TIMELINES);
    var revertBtn = document.getElementById('revertTimelineBtn');
    var saveBtn = document.getElementById('saveTimelineBtn');
    if (revertBtn) revertBtn.disabled = true;
    if (saveBtn) saveBtn.disabled = true;
    renderTimelineList();   // drops the stale highlighted row
  }
  function renderTimelineEditor(d) {
    var emptyEl = document.getElementById('tlEmpty');
    var editorEl = document.getElementById('tlEditor');
    var bodyEl = document.getElementById('tlBody');
    if (!editorEl || !bodyEl) return;
    var revert = tlRevertPending;
    tlRevertPending = false;
    if (!d.ok) {
      tlStashLayout();
      tlModel = null;
      tlSetDirty(false);
      tlShowEmpty('This timeline could not be read from the map. Select it again.', 'Timeline unavailable');
      document.getElementById('revertTimelineBtn').disabled = true;
      document.getElementById('saveTimelineBtn').disabled = true;   // Disable Save when no timeline model is available.
      return;
    }
    if (emptyEl) emptyEl.style.display = 'none';
    if (editorEl) editorEl.style.display = 'flex';
    var tlName = 'timeline';
    for (var i = 0; i < allTimelines.length; i++) if (allTimelines[i].eid === d.eid) { tlName = allTimelines[i].name || allTimelines[i].id; break; }
    var tabs = d.tabs || [];
    var same = !!tlModel && tlModel.eid === d.eid;
    // A clean timeline that comes back unchanged (the refresh when the window regains focus) keeps
    // its layout, selection and undo history. Revert and a changed map start over.
    if (same && !revert && !tlDirty && timelineCanvas.contentKey({tabs: tabs}) === timelineCanvas.contentKey(tlModel)) {
      tlModel.name = tlName;
      tlModel.isEncounter = !!d.isEncounter;
      renderTlBody();
    } else {
      tlStashLayout();
      var kept = tlLayoutCache[d.eid] || null;
      tlModel = { eid: d.eid, isEncounter: !!d.isEncounter, name: tlName, tabs: tabs, active: 0, loose: [], looseTabs: [], root: {} };
      tlCleanKey = timelineCanvas.contentKey(tlModel);
      tlSetDirty(false);   // fresh load from the backend -- disables Save and Revert until an edit is made
      tlDescOpen = {};     // a different load's calls are new nodes -- start every EXPLAIN box closed
      tlUseSelectionTarget = null;
      tlCanvas.load(kept ? { layout: kept.layout, view: kept.view } : null);
      renderTlInspector();
    }
    if (!eventsRequested) { eventsRequested = true; post({cmd:'enumEvents'}); }   // full event catalog, once
    if (!eventDocsRequested) { eventDocsRequested = true; post({cmd:'enumEventDocs'}); }   // the EXPLAIN box's data, once
    if (!entityAssetsRequested) { entityAssetsRequested = true; post({cmd:'enumEntityAssets'}); }   // full per-entity-class asset table, once
    tlPaintDirty();
  }
  // An entity node is named by the entity it runs events on.
  function tlTabLabel(tab) {
    var e = tlFindEntity(tab.entity), ref = e ? e.id : String(tab.entity || '');
    if (e && e.name) return e.name;
    return ref ? ref.slice(ref.lastIndexOf('/') + 1) : 'No entity';
  }
  // The canvas draws the graph; the inspector (#tlBody) edits the selected node with the controls the
  // tabbed editor had, so the delegated #tlBody handlers below serve every node.
  function renderTlBody() {
    if (!tlModel) return;
    tlCanvas.render();
    renderTlInspector();
  }
  function tlTimeNote(t) {
    return timelineCanvas.timeSaves(t) ? '' : 'Save writes whole milliseconds only, so this time is left out and the call runs with no delay.';
  }
  // The event call an inspector row edits, and its entity (null while unconnected).
  function tlRowFind(row) {
    var cid = row && row.getAttribute('data-evcid');
    return (cid && tlModel) ? timelineCanvas.findEvent(tlModel, cid) : null;
  }
  function tlRowEvent(row) { var f = tlRowFind(row); return f ? f.ev : null; }
  function tlRowTab(row) { var f = tlRowFind(row); return f ? f.tab : null; }
  // Undo groups the keystrokes typed into one field.
  function tlInputKey(t) {
    var row = t.closest ? t.closest('.event-row') : null;
    var tab = tlModel && tlModel.tabs[tlModel.active];
    return 'input:' + (t.id || t.className) + ':' + (row ? row.getAttribute('data-evcid') : (tab ? tab.cid : '')) + ':' +
           (t.getAttribute('data-argidx') || '') + ':' + (t.getAttribute('data-veckey') || '');
  }
  function tlInspectorHead(title, extra) {
    return '<div class="tl-insp-head"><span class="tl-insp-title">' + title + '</span>' + (extra || '') + '</div>';
  }
  function tlChronoRow(ev, tab, t, withEntity) {
    return '<button type="button" class="tl-chrono-row tl-lane-' + (t % timelineCanvas.LANES) + '" data-cid="' + esc(ev.cid) + '" title="Select this event call">'
         + '<span class="tl-chrono-time">' + esc(timelineCanvas.timeText(ev.time)) + '</span>'
         + '<span class="tl-chrono-ev">' + esc(ev.eventDef || '(pick an event)') + '</span>'
         + (withEntity ? '<span class="tl-chrono-ent">' + esc(tlTabLabel(tab)) + '</span>' : '') + '</button>';
  }
  function tlRootInspectorHtml() {
    var s = timelineCanvas.summary(tlModel);
    var h = tlInspectorHead('Timeline', tlModel.isEncounter ? '<span class="tl-tag">encounter</span>' : '')
      + '<div class="tl-insp-name">' + esc(tlModel.name || 'Timeline') + '</div>'
      + '<dl class="tl-stats">'
      +   '<dt>Entities</dt><dd>' + s.entities + (s.looseEntities ? ' <span class="tl-tag tl-tag-warn">' + s.looseEntities + ' unconnected</span>' : '') + '</dd>'
      +   '<dt>Event calls</dt><dd>' + s.calls + (s.loose ? ' <span class="tl-tag tl-tag-warn">' + s.loose + ' unconnected</span>' : '') + '</dd>'
      +   '<dt>Time span</dt><dd>' + (s.calls && s.hasSpan ? esc(s.min) + ' &rarr; ' + esc(s.max) + ' ms' : 'No events') + '</dd>'
      + '</dl>';
    var order = timelineCanvas.chronoRank(tlModel).list;
    h += '<div class="tl-insp-section">In firing order</div>';
    if (!order.length) {
      h += '<div class="muted tl-insp-empty">' + (tlModel.tabs.length ? 'No event calls yet. Select an entity and press Add Event Call below.'
                                                                        : 'No target entities yet. Press Add Entity below to choose what this timeline runs events on.') + '</div>';
    } else {
      h += '<div class="tl-chrono">';
      for (var i = 0; i < order.length; i++) h += tlChronoRow(order[i].ev, order[i].tab, order[i].t, true);
      h += '</div>';
    }
    return h;
  }
  // Runs on shows ID and name. Use current selection requests a fresh backend read
  // and accepts exactly one entity.
  function tlEntityInspectorHtml(tab, idx, loose) {
    // Use a placeholder for no entity; a literal value would incorrectly filter the dropdown.
    var entityText = tab.entity ? tlEntityLabel(tab.entity) : '';
    var badge = loose
      ? '<span class="tl-tag tl-tag-warn">Unconnected</span>'
      : '<span class="tl-lane-dot tl-lane-' + (idx % timelineCanvas.LANES) + '" aria-hidden="true"></span>';
    var h = tlInspectorHead('Target entity', badge)
       + (loose ? '<div class="tl-insp-warn">Not saved into the map until it is wired to the timeline. Drag from its left port onto the timeline, or click Connect below.</div>' : '')
       + '<div class="entity-picker">'
       + '<div class="combo grow"><input type="text" id="tlRunsOn" value="' + esc(entityText) + '" placeholder="(no entity)" autocomplete="off" aria-label="Runs on"><button type="button" class="combo-arrow icon-button" aria-label="Show entity options">' + iconSvg('chevron-down') + '</button><div class="combo-list"></div></div>'
       + '<div class="entity-picker-opts">'
       +   '<button type="button" class="btn" id="tlUseSelection" title="Set Runs on to the entity currently selected in the SnapMap editor (must be exactly one)">Use current selection</button>'
       + '</div>'
       + '</div>'
       + '<div class="muted" id="tlRunsOnNote" style="margin:2px 0 6px;">' + esc(tlRuntimeTargetNote(tab.entity)) + '</div>';
    var order = timelineCanvas.chronoOrder(tab.events);
    h += '<div class="tl-insp-section">Event calls (' + tab.events.length + ')</div>';
    if (!order.length) h += '<div class="muted tl-insp-empty">No event calls on this entity.</div>';
    else {
      h += '<div class="tl-chrono">';
      for (var k = 0; k < order.length; k++) h += tlChronoRow(tab.events[order[k]], tab, loose ? 0 : idx, false);
      h += '</div>';
    }
    return h;
  }
  function tlEventInspectorHtml(ins) {
    var ev = ins.ev, tab = ins.tab;
    // Match stored arguments to catalog schemas by position; serialization keys describe types, not names.
    var schema = eventCatalogByName[ev.eventDef];
    // Resolved once per render: the class slug that scopes the per-entity asset dropdowns. null while
    // unresolved (tlResolveEntitySlug fires the lazy fetch; the 'entityInherit' reply renders again).
    var tabEntitySlug = (tab && tab.entity) ? tlResolveEntitySlug(tab.entity) : null;
    var status = tab ? '<span class="tl-insp-on" title="' + esc(tlEntityLabel(tab.entity)) + '">on ' + esc(tlTabLabel(tab)) + '</span>'
                     : '<span class="tl-tag tl-tag-warn">Unconnected</span>';
    var h = '<div class="event-row tl-insp-event" data-evcid="' + esc(ev.cid) + '">'
       + '<div class="tl-insp-head"><span class="tl-insp-title">Event call</span>' + status + '</div>';
    if (!tab) h += '<div class="tl-insp-warn">Not saved into the map until it is wired to an entity. Drag from its left port onto an entity, or from an entity&rsquo;s right port onto it.</div>';
    h += '<div class="ev-top"><label for="tlEvTime">Time</label><input type="text" class="ev-time" id="tlEvTime" value="' + esc(String(ev.time)) + '" placeholder="Immediate" autocomplete="off" spellcheck="false"><span class="muted">ms</span></div>'
       + '<div class="tl-time-note" id="tlTimeNote">' + esc(tlTimeNote(ev.time)) + '</div>'
       + '<div class="ev-top"><label>Event</label><div class="combo"><input type="text" class="ev-eventdef" value="' + esc(ev.eventDef) + '" autocomplete="off" placeholder="(pick an event)" aria-label="Event"><button type="button" class="combo-arrow icon-button" aria-label="Show event options">' + iconSvg('chevron-down') + '</button><div class="combo-list"></div></div></div>';
    if (ev.args.length === 0) {
      h += '<div class="ev-args-list muted">no parameters</div>';
    } else {
      h += '<div class="ev-args-list">';
      for (var a = 0; a < ev.args.length; a++) h += tlRenderArgRow(schema && schema.args[a], a, ev.args[a], tabEntitySlug);
      h += '</div>';
    }
    // Show a collapsible explanation for picked events. Persist its state across inspector rebuilds.
    if (ev.eventDef) {
      h += '<div class="desc-panel' + (tlDescOpen[ev.cid] ? ' open' : '') + '" data-desckey="' + esc(ev.cid) + '">'
         +   '<div class="desc-toggle"><span class="desc-caret">' + iconSvg('chevron-right') + '</span>What does this event do?</div>'
         +   '<div class="desc-body">' + tlEventDescHtml(ev.eventDef) + '</div>'
         + '</div>';
    }
    h += '</div>';
    return h;
  }
  function tlMultiInspectorHtml(ins) {
    var n = ins.events.length, e = ins.tabs.length, w = (ins.wires || []).length, parts = [];
    if (n) parts.push(n + ' event call' + (n === 1 ? '' : 's'));
    if (e) parts.push(e + (e === 1 ? ' entity' : ' entities'));
    if (w) parts.push(w + ' wire' + (w === 1 ? '' : 's'));
    var summaryText = parts.length > 2 ? (parts.slice(0, -1).join(', ') + ', and ' + parts[parts.length - 1]) : parts.join(' and ');
    var h = tlInspectorHead('Selection', '<span class="badge">' + (n + e + w) + '</span>')
          + '<div class="tl-insp-name">' + esc(summaryText) + ' selected</div>';
    if (n) {
      h += '<div class="tl-insp-section">Times</div>'
         + '<div class="ev-top"><label for="tlSetTime">Set</label><input type="text" id="tlSetTime" placeholder="e.g. 500 or blank" autocomplete="off" spellcheck="false" aria-label="Set all selected event times in milliseconds"><span class="muted">ms</span>'
         + '<button type="button" class="btn" id="tlSetApply" title="Set all selected event calls to this time (blank for Immediate)">Apply</button></div>'
         + '<div class="ev-top"><label for="tlShiftDelta">Shift</label><input type="text" id="tlShiftDelta" placeholder="e.g. +500 or -250" autocomplete="off" spellcheck="false" aria-label="Shift the selected times by this many milliseconds"><span class="muted">ms</span>'
         + '<button type="button" class="btn" id="tlShiftApply" title="Shift all selected event calls by this offset">Apply</button></div>'
         + '<div class="tl-time-note" id="tlShiftNote"></div>';
    }
    return h;
  }
  function tlWiresInspectorHtml(ins) {
    var wires = ins.wires || [];
    var h = tlInspectorHead('Wires', '<span class="badge">' + wires.length + '</span>')
          + '<div class="tl-insp-name">' + wires.length + ' wire' + (wires.length === 1 ? '' : 's') + ' selected</div>'
          + '<div class="tl-insp-section">Connections</div>'
          + '<div class="tl-chrono">';
    for (var i = 0; i < wires.length; i++) {
      if (wires[i].kind === 'entity') {
        h += '<button type="button" class="tl-chrono-row tl-lane-' + (wires[i].tabIdx % timelineCanvas.LANES) + '" data-cid="' + esc(wires[i].tab.cid) + '">'
           + '<span class="tl-chrono-time">Entity</span>'
           + '<span class="tl-chrono-ev">' + esc(tlTabLabel(wires[i].tab)) + '</span></button>';
      } else {
        h += tlChronoRow(wires[i].ev, wires[i].tab, wires[i].tabIdx, true);
      }
    }
    h += '</div>';
    return h;
  }
  function tlInspectorFootHtml(ins) {
    if (ins.kind === 'entity') {
      return tlIconBtn('tlRemoveEntity', 'trash-2', 'Remove this entity and the event calls it runs', 'danger')
           + '<span class="tl-foot-spacer"></span>'
           + (ins.loose
               ? tlIconBtn('tlConnectEntity', 'link', 'Connect entity to timeline')
               : tlIconBtn('tlDisconnectEntity', 'unlink', 'Disconnect wire from timeline (keep entity and calls on canvas)'))
           + tlIconBtn('tlAddEventcall', 'plus', 'Add event call to this entity');
    }
    if (ins.kind === 'event') {
      return tlIconBtn('tlRemoveEvent', 'trash-2', 'Remove event call', 'danger')
           + '<span class="tl-foot-spacer"></span>'
           + (ins.tab ? tlIconBtn('tlDisconnectEvent', 'unlink', 'Disconnect wire (keep call on canvas)') : '')
           + tlIconBtn('tlDupEvent', 'copy', 'Duplicate event call');
    }
    if (ins.kind === 'wires') {
      return tlIconBtn('tlDisconnectWires', 'unlink', 'Disconnect selected wires (keep cards on canvas)', 'danger');
    }
    if (ins.kind === 'multi') {
      return tlIconBtn('tlDeleteSel', 'trash-2', 'Delete selected nodes', 'danger')
           + '<span class="tl-foot-spacer"></span>'
           + (ins.connected ? tlIconBtn('tlDisconnectSel', 'unlink', 'Disconnect selected wires') : '')
           + tlIconBtn('tlDupSel', 'copy', 'Duplicate selected nodes')
           + (ins.tabs && ins.tabs.length ? tlIconBtn('tlAddEventToSel', 'plus', 'Add event call to each selected entity') : '');
    }
    return tlIconBtn('tlInspLayout', 'workflow', 'Auto-Layout graph')
         + '<span class="tl-foot-spacer"></span>'
         + tlIconBtn('tlAddEntity', 'plus', 'Add target entity');
  }
  function renderTlInspector() {
    var bodyEl = document.getElementById('tlBody'); if (!bodyEl || !tlModel) return;
    var footEl = document.getElementById('tlInspFoot');
    var ins = tlCanvas.inspect();
    if ((ins.kind === 'entity' || ins.kind === 'event') && ins.tabIdx >= 0) tlModel.active = ins.tabIdx;
    var h;
    if (ins.kind === 'entity') h = tlEntityInspectorHtml(ins.tab, ins.tabIdx, !!ins.loose);
    else if (ins.kind === 'event') h = tlEventInspectorHtml(ins);
    else if (ins.kind === 'wires') h = tlWiresInspectorHtml(ins);
    else if (ins.kind === 'multi') h = tlMultiInspectorHtml(ins);
    else h = tlRootInspectorHtml();
    bodyEl.innerHTML = h;
    if (footEl) footEl.innerHTML = tlInspectorFootHtml(ins);
  }
  // Set every selected call to one exact time (blank clears to Immediate).
  function tlApplySetTime() {
    var inp = document.getElementById('tlSetTime'); if (!inp) return;
    var v = inp.value.trim(), note = document.getElementById('tlShiftNote');
    var r = tlCanvas.setSelectedTime(v);
    if (!r.ok) {
      if (note) note.textContent = r.err === 'negative' ? 'Time cannot be negative.'
                                 : 'Enter a time in milliseconds, for example 500, or leave blank for Immediate.';
      return;
    }
    var again = document.getElementById('tlSetTime'); if (again) again.value = v;
    if (r.changed) toast('Set ' + r.changed + ' event call' + (r.changed === 1 ? '' : 's') + ' to ' + (v === '' ? 'Immediate' : (v + ' ms')), 'ok');
  }
  // Shift every selected call by one exact delta; refused when one would move before 0.
  function tlApplyShift() {
    var inp = document.getElementById('tlShiftDelta'); if (!inp) return;
    var v = inp.value.trim(), note = document.getElementById('tlShiftNote');
    var r = tlCanvas.shiftSelected(v);
    if (!r.ok) {
      if (note) note.textContent = r.err === 'negative' ? (r.count + ' of the selected event calls would move before 0 ms. Use a smaller shift.')
                                 : r.err === 'badTime' ? 'A selected event call has a time that is not a number. Correct it, then shift again.'
                                 : 'Enter an offset in milliseconds, for example +500 or -250.';
      return;
    }
    var again = document.getElementById('tlShiftDelta'); if (again) again.value = v;
    if (r.changed) toast('Shifted ' + r.changed + ' event call' + (r.changed === 1 ? '' : 's') + ' by ' + v + ' ms', 'ok');
  }



  function tlDeleteFolder(name) {
    if (!name) return;
    var eids = [];
    for (var k in tlLabels) if (tlLabels.hasOwnProperty(k) && tlLabels[k].folder === name) {
      var eid = parseInt(k, 10);
      if (!isNaN(eid)) eids.push(eid);
    }
    var count = eids.length;
    var msg = count
      ? ('Are you sure you want to delete folder "' + name + '" and its ' + count + ' timeline' + (count === 1 ? '' : 's') + '?')
      : ('Delete the empty folder "' + name + '"?');
    showConfirm(msg, function(){
      tlFolders = tlFolders.filter(function(f){ return f !== name; });
      tlSetFolderOpen(name, false);
      if (count) {
        if (eids.indexOf(selectedTlEid) !== -1) tlCloseEditor();
        requestDelete(eids);
      }
      renderTimelineList();
    }, 'Delete folder', 'Delete');
  }
  function tlRenameFolderInline(folderEl) {
    var lbl = folderEl.querySelector('.pf-fname'); if (!lbl) return;
    var name = lbl.textContent;
    lbl.innerHTML = '<input class="pf-folder-name" value="">';
    var inp = lbl.querySelector('.pf-folder-name'); inp.value = name;
    var done = false;
    function finish(commit){
      if (done) return; done = true;
      var txt = (inp.value || '').trim().replace(/\//g, '-');
      lbl.textContent = name;
      if (!commit || !txt || txt === name) return;
      var data = tlTreeData();
      for (var i = 0; i < data.folders.length; i++) if (data.folders[i].name === txt) { toast('A folder named "' + txt + '" already exists', 'warn'); return; }
      tlRenameFolderTo(name, txt);
    }
    inp.addEventListener('keydown', function(e){ if (e.key==='Enter'){ e.preventDefault(); finish(true); } else if (e.key==='Escape'){ finish(false); } });
    inp.addEventListener('blur', function(){ finish(true); });
    inp.focus(); inp.select();
  }
  function tlRenameItemInline(item) {
    var eid = parseInt(item.getAttribute('data-eid'), 10), lab = tlLabels[String(eid)]; if (!lab) return;
    var old = lab.leaf, prevHtml = item.innerHTML;
    item.setAttribute('draggable', 'false');
    item.innerHTML = '<input class="pf-item-name" value="">';
    var inp = item.querySelector('.pf-item-name'); inp.value = old;
    var done = false;
    function finish(commit){
      if (done) return; done = true;
      var txt = (inp.value || '').trim().replace(/\//g, '-');
      item.innerHTML = prevHtml; item.setAttribute('draggable', 'true');
      if (!commit || !txt || txt === old) return;
      post({cmd:'setDisplayNames', eids: [eid], names: [tlJoinName(lab.folder, txt)]});
    }
    inp.addEventListener('keydown', function(e){ if (e.key==='Enter'){ e.preventDefault(); finish(true); } else if (e.key==='Escape'){ finish(false); } });
    inp.addEventListener('blur', function(){ finish(true); });
    inp.focus(); inp.select();
  }
  function startNewTimelineFolder() {
    var listEl = document.getElementById('timelineList'); if (!listEl) return;
    if (listEl.querySelector('.list-empty')) listEl.innerHTML = '';
    var f = document.createElement('div'); f.className = 'pf-folder pf-open';
    f.innerHTML = '<div class="pf-folder-head"><span class="pf-caret">' + iconSvg('chevron-down') + '</span><span class="tree-icon">' + iconSvg('folder-open') + '</span><input class="pf-folder-name" value="New Folder"></div><div class="pf-folder-body"></div>';
    listEl.appendChild(f);
    var inp = f.querySelector('.pf-folder-name');
    var done = false;
    function commit(){
      if (done) return; done = true;
      var nm = (inp.value || '').trim().replace(/\//g, '-');
      f.remove();
      if (!nm) { renderTimelineList(); return; }
      var data = tlTreeData();
      for (var i = 0; i < data.folders.length; i++) if (data.folders[i].name === nm) { toast('A folder named "' + nm + '" already exists', 'warn'); renderTimelineList(); return; }
      tlFolders.push(nm); tlSetFolderOpen(nm, true);
      renderTimelineList();
      toast('Folder "' + nm + '" ready -- drag timelines into it (it is kept by their names)', 'ok');
    }
    inp.addEventListener('keydown', function(e){ if (e.key === 'Enter') { e.preventDefault(); commit(); } else if (e.key === 'Escape') { done = true; f.remove(); renderTimelineList(); } });
    inp.addEventListener('blur', commit);
    inp.focus(); inp.select();
  }

  var tlCanvas = null;

  function initTimelinesEditor() {
    if (typeof document === 'undefined') return;
  var timelineFilterEl = document.getElementById('timelineFilter');
  if (timelineFilterEl) timelineFilterEl.addEventListener('input', renderTimelineList);
  if (timelineFilterEl) timelineFilterEl.addEventListener('keydown', function(e){
    if (e.key === 'ArrowDown') { e.preventDefault(); moveTimelineSelection(1); }
    else if (e.key === 'ArrowUp') { e.preventDefault(); moveTimelineSelection(-1); }
  });
  // Also refresh on regained focus/visibility, subject to the normal dirty/save gates.
  window.addEventListener('focus', function(){
    if (document.getElementById('panel-timelines').style.display !== 'none') tlMaybeAutoRefresh();
  });
  document.addEventListener('visibilitychange', function(){
    if (!document.hidden && document.getElementById('panel-timelines').style.display !== 'none') tlMaybeAutoRefresh();
  });
  // Timelines tree: click opens or selects, drag moves between folders, right-click edits.
  (function(){
    var el = document.getElementById('timelineList');
    if (!el) return;
    var tlDragging = null;
    el.addEventListener('click', function(e){
      if (e.target.closest('input')) return;
      var head = e.target.closest('.pf-folder-head');
      if (head) {
        if (e.shiftKey || e.ctrlKey || e.metaKey) { tlSelectRow(tlRowOf(head), e); return; }
        var filterEl = document.getElementById('timelineFilter');
        if (filterEl && filterEl.value) return;
        var fel = head.parentNode, fname = fel.getAttribute('data-folder-name') || '';
        tlSetFolderOpen(fname, !fel.classList.contains('pf-open'));
        renderTimelineList();   // a folder's rows exist only while it is open
        return;
      }
      var item = e.target.closest('.tl-item');
      if (!item) return;
      tlSelectRow(tlRowOf(item), e);
      var tlFilterEl = document.getElementById('timelineFilter');
      if (tlFilterEl && !e.shiftKey && !e.ctrlKey && !e.metaKey) tlFilterEl.focus();   // keep ArrowUp/ArrowDown live after a mouse pick, same as the Entities list
    });
    el.addEventListener('dragstart', function(e){
      var row = e.target.closest('.tl-item, .pf-folder-head'); if (!row) return;
      var r = tlRowOf(row);
      if (!tlSelHas(r)) { tlSel = [r]; tlAnchor = r; tlPaintSelection(); }
      tlDragging = row;
      el.querySelectorAll('.tl-item.selected, .pf-folder-head.selected').forEach(function(s2){ s2.classList.add('dragging'); });
      e.dataTransfer.effectAllowed = 'move';
      var seenDrag = {}, n = 0;
      for (var di = 0; di < tlSel.length; di++) {
        if (tlSel[di].name) { if (!seenDrag[tlSel[di].name]) { seenDrag[tlSel[di].name] = true; n++; } }
        else for (var tk in tlLabels) if (tlLabels.hasOwnProperty(tk) && tlLabels[tk].folder === tlSel[di].folder && !seenDrag[tk]) { seenDrag[tk] = true; n++; }
      }
      if (n > 1 && e.dataTransfer.setDragImage) {
        var ghost = document.getElementById('tlDragGhost');
        if (ghost) { ghost.textContent = n + ' timelines'; ghost.style.display = 'block'; e.dataTransfer.setDragImage(ghost, 12, 12); }
      }
    });
    el.addEventListener('dragend', function(){
      tlDragging = null;
      el.querySelectorAll('.dragging').forEach(function(s2){ s2.classList.remove('dragging'); });
      el.querySelectorAll('.drop-target').forEach(function(f){ f.classList.remove('drop-target'); });
      el.classList.remove('drop-target-root');
      var ghost = document.getElementById('tlDragGhost'); if (ghost) ghost.style.display = 'none';
    });
    el.addEventListener('dragleave', function(e){
      if (!tlDragging) return;
      if (e.relatedTarget && el.contains(e.relatedTarget)) return;
      el.querySelectorAll('.drop-target').forEach(function(f){ f.classList.remove('drop-target'); });
      el.classList.remove('drop-target-root');
    });
    el.addEventListener('dragover', function(e){
      if (!tlDragging) return;
      e.preventDefault();
      el.querySelectorAll('.drop-target').forEach(function(f){ f.classList.remove('drop-target'); });
      var folder = e.target.closest('.pf-folder');
      if (folder) { folder.classList.add('drop-target'); el.classList.remove('drop-target-root'); }
      else el.classList.add('drop-target-root');
    });
    el.addEventListener('drop', function(e){
      if (!tlDragging) return;
      e.preventDefault();
      var folder = e.target.closest('.pf-folder');
      el.querySelectorAll('.drop-target').forEach(function(f){ f.classList.remove('drop-target'); });
      el.classList.remove('drop-target-root');
      tlMoveSelection(folder ? (folder.getAttribute('data-folder-name') || '') : '');
    });
    el.addEventListener('contextmenu', function(e){
      var head = e.target.closest('.pf-folder-head');
      if (head) {
        e.preventDefault();
        var fname = head.parentNode.getAttribute('data-folder-name') || '';
        ctx.innerHTML = '';
        addCtx('Rename', function(){ tlRenameFolderInline(head.parentNode); });
        addCtx('Delete', function(){ tlDeleteFolder(fname); });
        openCtx(e.pageX, e.pageY);
        return;
      }
      var item = e.target.closest('.tl-item');
      if (!item) {
        e.preventDefault();
        ctx.innerHTML = '';
        addCtx('New folder', startNewTimelineFolder);
        openCtx(e.pageX, e.pageY);
        return;
      }
      e.preventDefault();
      var row = tlRowOf(item);
      if (!tlSelHas(row)) { tlSel = [row]; tlAnchor = row; tlPaintSelection(); }
      var eids = [], seenEids = {};
      for (var i = 0; i < tlSel.length; i++) {
        if (tlSel[i].name) {
          var eidOne = parseInt(tlSel[i].name, 10);
          if (!isNaN(eidOne) && !seenEids[eidOne]) { seenEids[eidOne] = true; eids.push(eidOne); }
        } else {
          for (var tk in tlLabels) {
            if (tlLabels.hasOwnProperty(tk) && tlLabels[tk].folder === tlSel[i].folder) {
              var eidF = parseInt(tk, 10);
              if (!isNaN(eidF) && !seenEids[eidF]) { seenEids[eidF] = true; eids.push(eidF); }
            }
          }
        }
      }
      var n = eids.length;
      ctx.innerHTML = '';
      if (n === 1 && row.name) addCtx('Rename', function(){ tlRenameItemInline(item); });
      var anyInFolder = tlSel.some(function(r){ return !!r.folder; });
      if (anyInFolder) addCtx('Move to root' + (n > 1 ? ' (' + n + ')' : ''), function(){ tlMoveSelection(''); });
      var data = tlTreeData();
      for (var f = 0; f < data.folders.length; f++) (function(fname2){
        if (tlSel.every(function(r){ return r.folder === fname2; })) return;
        addCtx('Move to "' + fname2 + '"' + (n > 1 ? ' (' + n + ')' : ''), function(){ tlMoveSelection(fname2); });
      })(data.folders[f].name);
      if (n > 0) {
        addCtx('Delete' + (n > 1 ? ' (' + n + ')' : ''), function(){
          var label = (n === 1 && tlLabels[String(eids[0])]) ? tlLabels[String(eids[0])].leaf : '';
          var msg = (n === 1)
            ? ('Delete timeline "' + (label || eids[0]) + '" from the map?')
            : ('Delete ' + n + ' timelines from the map?');
          showConfirm(msg, function(){
            if (eids.indexOf(selectedTlEid) !== -1) tlCloseEditor();
            requestDelete(eids);
          }, n === 1 ? 'Delete timeline' : 'Delete timelines', 'Delete');
        });
      }
      openCtx(e.pageX, e.pageY);
    });
    document.addEventListener('keydown', function(e){
      if (e.key !== 'Escape' || e.defaultPrevented) return;
      if (document.getElementById('panel-timelines').style.display === 'none') return;
      if (!tlSel.length || tlSel.length === 1 && tlSel[0].name) return;
      if (dialogs.count() || (pageKeys.belongsToControl(e.target) && e.target.id !== 'timelineFilter')) return;
      tlSel = []; tlAnchor = null; tlPaintSelection();
    });
  })();

  var createTimelineBtnEl = document.getElementById('createTimelineBtn');
  if (createTimelineBtnEl) createTimelineBtnEl.addEventListener('click', tlCreateTimeline);
  // The node canvas (timeline_canvas.js) over tlModel. Its edits record undo steps and report back
  // here for the dirty state and the inspector.
  tlCanvas = timelineCanvas.createView({
    doc: document,
    model: function(){ return tlModel; },
    esc: esc,
    entityLabel: tlTabLabel,
    entityTitle: function(tab){ return tlEntityLabel(tab.entity); },
    entityNote: function(tab){ return tlRuntimeTargetNote(tab.entity); },
    eventLabel: function(ev){ return ev.eventDef || '(pick an event)'; },
    changed: tlRecomputeDirty,
    selectionChanged: renderTlInspector,
    contextMenu: function(x, y, items){
      ctx.innerHTML = '';
      for (var i = 0; i < items.length; i++) addCtx(items[i].label, items[i].fn);
      openCtx(x, y);
    },
    useSelection: function(tab){ tlUseSelectionTarget = tab; post({cmd:'tlUseSelection'}); },
    toast: toast
  });
  tlCanvas.mount();
  // Canvas keys (undo, redo, delete, select all, Escape) while focus is in the editor but not typing.
  document.addEventListener('keydown', function(e){
    if (e.defaultPrevented || !tlModel) return;
    if (document.getElementById('panel-timelines').style.display === 'none') return;
    if (dialogs.count() || pageKeys.belongsToControl(e.target)) return;
    var ed = document.getElementById('tlEditor');
    if (!ed || !ed.contains(e.target)) return;
    if (tlCanvas.onKey(e)) e.preventDefault();
  });
  // Inspector: Runs-on entity picker ("Use current selection" reads the live SnapMap editor selection),
  // the event call's time, event and arguments, and the bottom-anchored icon actions.
  (function(){
    var inspEl = document.getElementById('tlInspector');
    var bodyEl = document.getElementById('tlBody');
    if (!bodyEl || !inspEl) return;
    inspEl.addEventListener('click', function(e){
      if (!tlModel) return;
      var btn = e.target.closest('button');
      var id = btn ? btn.id : '';
      if (id === 'tlUseSelection') {
        tlUseSelectionTarget = tlModel.tabs[tlModel.active] || null;
        post({cmd:'tlUseSelection'});
        return;
      }
      var descPanel = e.target.closest('.desc-panel');
      if (descPanel) {
        // Toggle explanations without rebuilding editable rows. Keep open state across later rebuilds;
        // a text-selection drag must not close the panel before copying.
        var descKey2 = descPanel.getAttribute('data-desckey');
        var isOpen2 = descPanel.classList.contains('open');
        if (isOpen2) {
          if (!window.getSelection().toString()) { tlDescOpen[descKey2] = false; descPanel.classList.remove('open'); }
        } else if (e.target.closest('.desc-toggle')) {
          tlDescOpen[descKey2] = true; descPanel.classList.add('open');
        }
        return;
      }
      var chrono = e.target.closest('.tl-chrono-row');
      if (chrono) { tlCanvas.select(chrono.getAttribute('data-cid'), {center: true}); return; }
      if (!btn) return;
      var ins = tlCanvas.inspect();
      if (id === 'tlAddEntity') { tlCanvas.addEntity(); return; }
      if (id === 'tlInspLayout') { tlCanvas.autoLayout(); return; }
      if (ins.kind === 'entity') {
        if (id === 'tlAddEventcall') tlCanvas.addEventTo(ins.tab.cid, null);   // blank time -> no eventTime committed (the editor's default)
        else if (id === 'tlDisconnectEntity') tlCanvas.disconnect([ins.tab.cid]);
        else if (id === 'tlConnectEntity') tlCanvas.connectEntity(ins.tab.cid);
        else if (id === 'tlRemoveEntity') tlCanvas.remove([ins.tab.cid]);
        return;
      }
      if (ins.kind === 'event') {
        if (id === 'tlDupEvent') tlCanvas.duplicate([ins.ev.cid]);
        else if (id === 'tlDisconnectEvent') tlCanvas.disconnect([ins.ev.cid]);
        else if (id === 'tlRemoveEvent') tlCanvas.remove([ins.ev.cid]);
        return;
      }
      if (ins.kind === 'wires') {
        if (id === 'tlDisconnectWires') tlCanvas.disconnect(ins.wires.map(function(w){ return w.cid; }));
        return;
      }
      if (ins.kind === 'multi') {
        var picked = tlCanvas.selection().nodes;
        if (id === 'tlSetApply') tlApplySetTime();
        else if (id === 'tlShiftApply') tlApplyShift();
        else if (id === 'tlDisconnectSel') tlCanvas.disconnect(ins.disconnectCids || []);
        else if (id === 'tlDupSel') tlCanvas.duplicate(picked);
        else if (id === 'tlAddEventToSel') tlCanvas.addEventToMany(ins.tabs.map(function(t){ return t.cid; }));
        else if (id === 'tlDeleteSel') tlCanvas.deleteSelection();
      }
    });
    bodyEl.addEventListener('keydown', function(e){
      if (e.key !== 'Enter' || !e.target) return;
      if (e.target.id === 'tlSetTime') { e.preventDefault(); tlApplySetTime(); }
      else if (e.target.id === 'tlShiftDelta') { e.preventDefault(); tlApplyShift(); }
    });
    // Resizable Timeline Inspector splitter: matches .pane-splitter drag/keyboard/dblclick behavior and
    // keeps its width across tab switches and inspector close/reopen without using browser storage.
    (function initTlInspectorSplitter(){
      var splitter = document.getElementById('tlInspSplitter');
      var editorEl = document.getElementById('tlEditor');
      var stageEl = editorEl && editorEl.querySelector('.tl-stage');
      if (!splitter || !editorEl || !stageEl) return;
      var MIN_W = 220, CANVAS_MIN = 220, DEFAULT_W = 300;
      var savedW = null;
      var dragState = null;
      function maxWidth() {
        var sw = stageEl.getBoundingClientRect().width;
        if (!sw || sw <= 0) return 640;
        return Math.max(MIN_W, Math.round(sw - CANVAS_MIN));
      }
      function applyWidth(px) {
        var mx = maxWidth();
        var clamped = Math.max(MIN_W, Math.min(mx, Math.round(px)));
        savedW = clamped;
        editorEl.style.setProperty('--tl-insp-w', clamped + 'px');
        splitter.setAttribute('aria-valuemin', String(MIN_W));
        splitter.setAttribute('aria-valuemax', String(mx));
        splitter.setAttribute('aria-valuenow', String(clamped));
      }
      function resetWidth() {
        savedW = null;
        editorEl.style.removeProperty('--tl-insp-w');
        splitter.setAttribute('aria-valuenow', String(DEFAULT_W));
      }
      splitter.addEventListener('pointerdown', function(e){
        if (e.button !== 0 || splitter.offsetWidth === 0) return;
        e.preventDefault();
        dragState = { pointer: e.pointerId, offset: e.clientX - splitter.getBoundingClientRect().left };
        splitter.classList.add('dragging');
        document.body.classList.add('pane-resizing');
        splitter.setPointerCapture(e.pointerId);
      });
      splitter.addEventListener('pointermove', function(e){
        if (!dragState || dragState.pointer !== e.pointerId) return;
        var stageRight = stageEl.getBoundingClientRect().right;
        var splitLeft = e.clientX - dragState.offset;
        applyWidth(stageRight - (splitLeft + splitter.offsetWidth));
      });
      function endDrag(e){
        if (!dragState || dragState.pointer !== e.pointerId) return;
        dragState = null;
        splitter.classList.remove('dragging');
        document.body.classList.remove('pane-resizing');
        try { splitter.releasePointerCapture(e.pointerId); } catch (ignore) {}
        if (savedW !== null) applyWidth(savedW);
      }
      splitter.addEventListener('pointerup', endDrag);
      splitter.addEventListener('pointercancel', endDrag);
      splitter.addEventListener('dblclick', function(e){ e.preventDefault(); resetWidth(); });
      splitter.addEventListener('keydown', function(e){
        var cur = savedW !== null ? savedW : DEFAULT_W;
        var mx = maxWidth();
        if (e.key === 'ArrowLeft') cur += 16;
        else if (e.key === 'ArrowRight') cur -= 16;
        else if (e.key === 'Home') cur = mx;
        else if (e.key === 'End') cur = MIN_W;
        else return;
        e.preventDefault();
        applyWidth(cur);
      });
      window.addEventListener('resize', function(){
        if (savedW !== null && stageEl.getBoundingClientRect().width > 0) applyWidth(savedW);
      });
    }());
    // Pick on mousedown before blur closes the combo. Typing updates only the local value
    // and filtered options so the input keeps focus and its cursor position.
    bodyEl.addEventListener('focusin', function(e){
      if (e.target && e.target.id === 'tlRunsOn') {
        tlEntityComboActive = -1;
        tlRenderEntityCombo(true);
        var listEl = document.querySelector('#tlBody .entity-picker .combo-list');
        if (listEl) listEl.style.display = 'block';
      } else if (e.target && e.target.classList.contains('ev-eventdef')) {
        var row = e.target.closest('.event-row');
        if (row) { tlRenderEventCombo(row, true); var evListEl = row.querySelector('.combo-list'); if (evListEl) evListEl.style.display = 'block'; }
      } else if (e.target && e.target.closest && e.target.closest('.ev-arg-combo')) {
        var argCombo3 = e.target.closest('.ev-arg-combo');
        tlRenderArgCombo(argCombo3, true);
        var argListEl3 = argCombo3.querySelector('.combo-list');
        if (argListEl3) argListEl3.style.display = 'block';
      }
    });
    bodyEl.addEventListener('input', function(e){
      if (!tlModel || !e.target || e.target.id === 'tlShiftDelta') return;
      tlMarkDirty(tlInputKey(e.target));   // one gate for every typed edit below (Runs-on, time, eventDef, arg inputs incl. combo picks that re-dispatch 'input')
      if (e.target.id === 'tlRunsOn') {
        var runsTab = tlModel.tabs[tlModel.active];
        if (runsTab) runsTab.entity = e.target.value;
        var runsOnNote = document.getElementById('tlRunsOnNote');
        if (runsOnNote) runsOnNote.textContent = tlRuntimeTargetNote(e.target.value);
        tlEntityComboActive = -1;
        tlRenderEntityCombo();
        var listEl = document.querySelector('#tlBody .entity-picker .combo-list');
        if (listEl) listEl.style.display = 'block';
        tlCanvas.render();
      } else if (e.target.classList.contains('ev-time')) {
        // Keep the time exactly as typed; commit converts a whole number of milliseconds to eventTime.
        var timeEv = tlRowEvent(e.target.closest('.event-row'));
        if (timeEv) timeEv.time = e.target.value;
        var timeNote = document.getElementById('tlTimeNote');
        if (timeNote) timeNote.textContent = tlTimeNote(e.target.value);
        tlCanvas.render();
      } else if (e.target.classList.contains('ev-eventdef')) {
        var evRow = e.target.closest('.event-row');
        var defEv = tlRowEvent(evRow);
        if (defEv) defEv.eventDef = e.target.value;
        if (evRow) { tlRenderEventCombo(evRow); var evListEl2 = evRow.querySelector('.combo-list'); if (evListEl2) evListEl2.style.display = 'block'; }
        tlCanvas.render();
      } else if (e.target.classList.contains('ev-arg-input') && e.target.type === 'text') {
        var argEv = tlRowEvent(e.target.closest('.event-row'));
        var argIdx = parseInt(e.target.getAttribute('data-argidx'), 10);
        // Consume a picked option's raw value once; later typing must use the new field text.
        var pickedVal = e.target.getAttribute('data-picked-value');
        var writeVal = (pickedVal !== null) ? pickedVal : e.target.value;
        if (pickedVal !== null) e.target.removeAttribute('data-picked-value');
        if (argEv && !isNaN(argIdx)) {
          var argEntry = (eventCatalogByName[argEv.eventDef] || {}).args;
          argEntry = argEntry && argEntry[argIdx];
          var declKey = e.target.getAttribute('data-declkey');
          var assetKey = e.target.getAttribute('data-assetkey');
          var vecKey = e.target.getAttribute('data-veckey');
          var vecType = e.target.getAttribute('data-vectype');
          if (vecKey && vecType) {
            // vecn kind -- nested one level deeper ({"<type>":{<comp>:value}}), same shape as decl but keyed
            // by the arg's own type name instead of "decl".
            if (!argEv.args[argIdx] || typeof argEv.args[argIdx][vecType] !== 'object') { var vecSeed = {}; vecSeed[vecType] = {}; argEv.args[argIdx] = vecSeed; }
            argEv.args[argIdx][vecType][vecKey] = writeVal;
          } else if (declKey) {
            // decl kind -- nested one level deeper ({"decl":{<shortName>:value}}), so it needs its own write
            // path rather than the flat argEntry.type/assetKey the scalar/asset kinds below use.
            if (!argEv.args[argIdx] || typeof argEv.args[argIdx].decl !== 'object') argEv.args[argIdx] = { decl: {} };
            argEv.args[argIdx].decl[declKey] = writeVal;
          } else if (assetKey) {
            // Asset arguments use their forced commit key; tagName writes string rather than its catalog type.
            if (!argEv.args[argIdx]) argEv.args[argIdx] = {};
            argEv.args[argIdx][assetKey] = writeVal;
          } else if (argEntry) {
            // argEntry.type is the on-disk KEY (matches the engine's item[k]-by-type-name shape) -- writing
            // through it, not a hardcoded key, is what lets one input handle float/int/text/entity uniformly.
            if (!argEv.args[argIdx]) argEv.args[argIdx] = {};
            argEv.args[argIdx][argEntry.type] = writeVal;
          }
        }
        // decl/enum/asset arg-combo -- re-render + keep the list open while typing, same live-filter
        // behavior as the entity-picker/eventDef combos (separate from the write logic above, which applies
        // regardless of whether this input happens to live inside a combo).
        var argCombo3b = e.target.closest('.ev-arg-combo');
        if (argCombo3b) { tlRenderArgCombo(argCombo3b); var argListEl3b = argCombo3b.querySelector('.combo-list'); if (argListEl3b) argListEl3b.style.display = 'block'; }
        tlCanvas.render();
      }
    });
    // #tlRunsOn ArrowUp/ArrowDown move tlEntityComboActive through the CURRENTLY rendered list (same
    // "only while open" rule as the Inherit/Classname Combo()); Enter accepts the highlighted option, same
    // effect as clicking it (mousedown handler further below). Enter in the shift field applies it.
    bodyEl.addEventListener('keydown', function(e){
      if (e.target && e.target.id === 'tlShiftDelta' && e.key === 'Enter') { e.preventDefault(); tlApplyShift(); return; }
      if (!(e.target && e.target.id === 'tlRunsOn')) return;
      var listEl = document.querySelector('#tlBody .entity-picker .combo-list');
      if (!listEl || listEl.style.display === 'none') return;
      // no showAll here -- re-render with the CURRENT typed value (like the 'input' handler does), so
      // paging through a narrowed list doesn't silently snap back to the full unfiltered set.
      if (e.key === 'ArrowDown') { e.preventDefault(); if (tlEntityComboItems.length) { tlEntityComboActive = Math.min(tlEntityComboItems.length - 1, tlEntityComboActive + 1); tlRenderEntityCombo(); } }
      else if (e.key === 'ArrowUp') { e.preventDefault(); if (tlEntityComboItems.length) { tlEntityComboActive = Math.max(0, tlEntityComboActive - 1); tlRenderEntityCombo(); } }
      else if (e.key === 'Enter' && tlEntityComboActive >= 0 && tlEntityComboActive < tlEntityComboItems.length && tlModel && tlModel.tabs[tlModel.active]) {
        e.preventDefault();
        tlMarkDirty();
        var picked = tlEntityComboItems[tlEntityComboActive];
        e.target.value = picked.label;
        tlModel.tabs[tlModel.active].entity = picked.id;
        listEl.style.display = 'none';
        var pickedNote = document.getElementById('tlRunsOnNote'); if (pickedNote) pickedNote.textContent = '';
        tlCanvas.render();
      }
    });
    bodyEl.addEventListener('change', function(e){
      if (e.target && e.target.classList.contains('ev-arg-input') && e.target.type === 'checkbox' && tlModel) {
        var boolEv = tlRowEvent(e.target.closest('.event-row'));
        var boolArgIdx = parseInt(e.target.getAttribute('data-argidx'), 10);
        if (boolEv && !isNaN(boolArgIdx)) {
          var boolEntry = (eventCatalogByName[boolEv.eventDef] || {}).args;
          boolEntry = boolEntry && boolEntry[boolArgIdx];
          if (boolEntry) {
            tlMarkDirty();
            if (!boolEv.args[boolArgIdx]) boolEv.args[boolArgIdx] = {};
            boolEv.args[boolArgIdx][boolEntry.type] = e.target.checked;
            tlCanvas.render();
          }
        }
      }
    });
    bodyEl.addEventListener('mousedown', function(e){
      var arrow = e.target.closest('.entity-picker .combo-arrow');
      if (arrow) {
        e.preventDefault();
        var listEl = arrow.parentNode.querySelector('.combo-list');
        if (!listEl) return;
        if (listEl.style.display === 'block') { listEl.style.display = 'none'; }
        else { tlRenderEntityCombo(true); listEl.style.display = 'block'; document.getElementById('tlRunsOn').focus(); }
        return;
      }
      var opt = e.target.closest('.entity-picker .combo-opt');
      if (opt && tlModel && tlModel.tabs[tlModel.active]) {
        e.preventDefault();
        tlMarkDirty();
        document.getElementById('tlRunsOn').value = opt.textContent;
        tlModel.tabs[tlModel.active].entity = opt.getAttribute('data-id');
        var pickedNote = document.getElementById('tlRunsOnNote'); if (pickedNote) pickedNote.textContent = '';
        var ownList = opt.closest('.combo-list');
        if (ownList) ownList.style.display = 'none';
        tlCanvas.render();
        return;
      }
      // Handle argument combos before generic event-row combos so they cannot be mistaken for eventDef.
      var argArrow = e.target.closest('.ev-arg-combo .combo-arrow');
      if (argArrow) {
        e.preventDefault();
        var argCombo = argArrow.closest('.ev-arg-combo');
        var argListEl = argCombo.querySelector('.combo-list');
        if (!argListEl) return;
        if (argListEl.style.display === 'block') { argListEl.style.display = 'none'; }
        else { tlRenderArgCombo(argCombo, true); argListEl.style.display = 'block'; argCombo.querySelector('.ev-arg-input').focus(); }
        return;
      }
      var argOpt = e.target.closest('.ev-arg-combo .combo-opt');
      if (argOpt) {
        e.preventDefault();
        var argCombo2 = argOpt.closest('.ev-arg-combo');
        var argInput = argCombo2.querySelector('.ev-arg-input');
        argInput.value = argOpt.textContent;   // the FRIENDLY display text stays in the field (decl/enum: same as the value; asset: e.g. a model name, not its raw index/path)
        // Pass the picked raw value to the input handler once, then clear it for later typing.
        argInput.setAttribute('data-picked-value', argOpt.getAttribute('data-value'));
        // dispatch 'input' instead of duplicating the nested/flat write logic a third time -- the existing
        // delegated input listener (below) already writes to the right slot based on data-declkey/data-assetkey.
        argInput.dispatchEvent(new Event('input', { bubbles: true }));
        var argListEl2 = argCombo2.querySelector('.combo-list');
        if (argListEl2) argListEl2.style.display = 'none';
        return;
      }
      var evArrow = e.target.closest('.event-row .combo-arrow');
      if (evArrow) {
        e.preventDefault();
        var evRow2 = evArrow.closest('.event-row');
        var evListEl3 = evArrow.parentNode.querySelector('.combo-list');
        if (!evListEl3 || !evRow2) return;
        if (evListEl3.style.display === 'block') { evListEl3.style.display = 'none'; }
        else { tlRenderEventCombo(evRow2, true); evListEl3.style.display = 'block'; evRow2.querySelector('.ev-eventdef').focus(); }
        return;
      }
      var evOpt = e.target.closest('.event-row .combo-opt');
      if (evOpt && tlModel) {
        e.preventDefault();
        var evRow3 = evOpt.closest('.event-row');
        var pickedEv = tlRowEvent(evRow3);
        if (pickedEv) {
          tlMarkDirty();
          var picked = evOpt.textContent;
          evRow3.querySelector('.ev-eventdef').value = picked;
          pickedEv.eventDef = picked;
          // Picking a different event replaces arguments with correctly shaped catalog defaults.
          var pickedSchema = eventCatalogByName[picked];
          var pickedTab = tlRowTab(evRow3);
          var pickedSlug = (pickedTab && pickedTab.entity) ? tlResolveEntitySlug(pickedTab.entity) : null;
          pickedEv.args = pickedSchema ? pickedSchema.args.map(function(a){
            var pickedAsset = tlAssetCategoryFor(a, pickedSlug);
            return tlDefaultArgValue(a.type, pickedAsset ? pickedAsset.commitKey : null);
          }) : [];
        }
        var ownEvList = evOpt.closest('.combo-list');
        if (ownEvList) ownEvList.style.display = 'none';
        renderTlBody();   // args just changed -- safe to re-render (this isn't a mid-keystroke input)
      }
    });
    // Close a dropdown only when focus leaves its whole combo, including the arrow button. Leaving a
    // field also ends its undo step, so typing there again later is a step of its own.
    bodyEl.addEventListener('focusout', function(e){
      tlCanvas.breakCoalesce();
      var combo = e.target && e.target.closest && e.target.closest('.entity-picker .combo');
      if (combo && !combo.contains(e.relatedTarget)) {
        var listEl = combo.querySelector('.combo-list');
        if (listEl) listEl.style.display = 'none';
      }
      var evCombo = e.target && e.target.closest && e.target.closest('.event-row .combo');
      if (evCombo && !evCombo.contains(e.relatedTarget)) {
        var evListEl4 = evCombo.querySelector('.combo-list');
        if (evListEl4) evListEl4.style.display = 'none';
      }
    });
  })();
  // Close dropdowns on outside clicks using current DOM nodes after any row rebuild.
  document.addEventListener('mousedown', function(e){
    var evCombos = document.querySelectorAll('#tlBody .event-row .combo');
    for (var i = 0; i < evCombos.length; i++) {
      if (!evCombos[i].contains(e.target)) {
        var evListEl5 = evCombos[i].querySelector('.combo-list');
        if (evListEl5) evListEl5.style.display = 'none';
      }
    }
    var combo = document.querySelector('#tlBody .entity-picker .combo');
    if (combo && !combo.contains(e.target)) {
      var listEl = combo.querySelector('.combo-list');
      if (listEl) listEl.style.display = 'none';
    }
  });
  // Revert fetches fresh timeline data and discards local edits; repeated row selection does not.
  document.getElementById('revertTimelineBtn').addEventListener('click', function(){
    if (!tlModel) return;
    tlRevertPending = true;   // the reply replaces the model and clears its undo history
    post({cmd:'openTimeline', eid: tlModel.eid});
  });
  document.getElementById('saveTimelineBtn').addEventListener('click', doSaveTimeline);

  }


if (typeof module !== 'undefined' && module.exports) {
  module.exports = {
    tlSplitName: tlSplitName,
    tlJoinName: tlJoinName,
    tlLeafForMove: tlLeafForMove,
    tlTreeData: tlTreeData,
    tlTagMap: tlTagMap,
    parseTimeline: parseTimeline,
    tlStripNoModuleSuffix: tlStripNoModuleSuffix,
    tlFindEntity: tlFindEntity,
    tlResolveCommitRef: tlResolveCommitRef,
    tlBuildPatchedEntityJson: tlBuildPatchedEntityJson,
    tlRuntimeTargetNote: tlRuntimeTargetNote,
    tlEntityLabel: tlEntityLabel,
    tlResolveEntityEid: tlResolveEntityEid,
    tlDefaultArgValue: tlDefaultArgValue,
    tlArgLabel: tlArgLabel,
    initTimelinesEditor: initTimelinesEditor
  };
}
