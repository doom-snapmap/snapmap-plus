/* settings_modal.js -- Settings modal: Editor, Map, Mods, Workshop & Publishing and Rawmaps sections,
 * search filtering, typed-inspector mounting, apply/revert/reset and live sync polling.
 * Loaded into the WebView page and Node test sandboxes. Pure ASCII. */
  var BUILTIN_EDITOR_SETTINGS = [
    {
      key: 'theme',
      label: 'Appearance',
      description: 'Color theme for the Snapmap+ window.',
      group: 'Window',
      type: 'enum',
      options: [
        { value: 'light', label: 'Light' },
        { value: 'dark', label: 'Dark' }
      ],
      defaultValue: 'light'
    },
    {
      key: 'navmesh.enabled',
      label: 'Custom navigation',
      description: 'Serve custom navigation data saved with the map.',
      group: 'Navigation',
      type: 'bool',
      defaultValue: true
    },
    {
      key: 'navmesh.preview',
      label: 'Navigation preview',
      description: 'Draw custom navigation floors in the editor.',
      group: 'Navigation',
      type: 'bool',
      defaultValue: true
    },
    {
      key: 'navmesh.embed_in_saved_maps',
      label: 'Keep navigation on save',
      description: 'Store custom navigation data inside saved maps.',
      group: 'Navigation',
      type: 'bool',
      defaultValue: true
    }
  ];
  var BUILTIN_EDITOR_KEYS = {};
  BUILTIN_EDITOR_SETTINGS.forEach(function (f) { BUILTIN_EDITOR_KEYS[f.key] = true; });

  /* The Mods page's typed inspector: the one setting, saved through the existing mods.scripted_maps config key. */
  var BUILTIN_MODS_SETTINGS = [
    {
      key: (typeof modsTab !== 'undefined' ? modsTab.SCRIPTED_MAPS_KEY : 'mods.scripted_maps'),
      label: 'Play maps whose mods include scripts',
      description: (typeof modsTab !== 'undefined' ? modsTab.SCRIPTED_MAPS_NOTE : ''),
      group: 'Playing',
      type: 'bool',
      defaultValue: true
    }
  ];
  var BUILTIN_MODS_KEYS = {};
  BUILTIN_MODS_SETTINGS.forEach(function (f) { BUILTIN_MODS_KEYS[f.key] = true; });

  var BUILTIN_MAP_SETTINGS = [
    {
      key: '__map.render_unlocked',
      label: 'Unlock View Distance',
      description: 'Raises far clip to maximum and stretches environment fog in the editor and Play. Saved with this map.',
      group: 'World & Rendering',
      type: 'bool',
      defaultValue: false
    },
    {
      key: '__map.bounds_unlocked',
      label: 'Unlock Map Bounds',
      description: 'Widens buildable space beyond the native 16,000-unit limit. Players need Snapmap+ to load the map.',
      group: 'World & Rendering',
      type: 'bool',
      defaultValue: false
    }
  ];

  var SETTINGS_SECTIONS = {
    editor: {
      title: 'Editor',
      subtitle: 'Configure window appearance and custom navigation.'
    },
    map: {
      title: 'Map',
      subtitle: 'Configure view distance, buildable bounds, and mod settings saved with the open map.'
    },
    mods: {
      title: 'Mods',
      subtitle: 'Choose which maps may run mod scripts, and manage the mods folder and the content maps bring.'
    },
    publishing: {
      title: 'Workshop & Publishing',
      subtitle: 'Link this PC to your Workshop account and keep the key that proves what you published is yours.'
    },
    rawmaps: {
      title: 'Rawmaps',
      subtitle: 'Choose where Save Rawmap writes exported map files.'
    }
  };

  var settingsBuiltinValues = {
    theme: (typeof document !== 'undefined' && document.documentElement && document.documentElement.classList.contains('dark')) ? 'dark' : 'light',
    'navmesh.enabled': true,
    'navmesh.preview': true,
    'navmesh.embed_in_saved_maps': true,
    'mods.scripted_maps': true
  };
  var settingsMapBuiltinValues = {
    '__map.render_unlocked': false,
    '__map.bounds_unlocked': false
  };
  var settingsModMapFields = [];
  var settingsModEditorFields = [];
  var settingsMapOpen = false;
  var settingsNavRequested = false;
  var settingsActiveSection = 'editor';
  var mapSettingsInspector = null;
  var editorSettingsInspector = null;
  var modsSettingsInspector = null;

  function settingsSetSection(section, keepQuery) {
    if (!SETTINGS_SECTIONS[section]) section = 'editor';
    settingsActiveSection = section;
    var filterEl = document.getElementById('settingsFilter');
    if (!keepQuery && filterEl && filterEl.value) filterEl.value = '';
    var meta = SETTINGS_SECTIONS[section];
    var titleEl = document.getElementById('settingsSectionTitle');
    var subEl = document.getElementById('settingsSectionSub');
    if (titleEl) titleEl.textContent = meta.title;
    if (subEl) subEl.textContent = meta.subtitle;
    var navBtns = document.querySelectorAll('#settingsModal .settings-nav-item');
    for (var i = 0; i < navBtns.length; i++) {
      var on = navBtns[i].getAttribute('data-settings-section') === section;
      navBtns[i].classList.toggle('active', on);
      navBtns[i].setAttribute('aria-selected', on ? 'true' : 'false');
    }
    var panes = document.querySelectorAll('#settingsModal .settings-section');
    for (var j = 0; j < panes.length; j++) {
      panes[j].hidden = panes[j].getAttribute('data-settings-pane') !== section;
    }
    if (!keepQuery) settingsApplySearch();
    settingsSyncExternalRows();
  }

  /* An inspector host whose groups are all filtered away is hidden too, so the pane's spacing does not leave a gap. */
  function settingsSyncHostVisibility(pane) {
    pane.querySelectorAll('[data-settings-host]').forEach(function (h) {
      var groups = h.querySelectorAll('.ti-group-section');
      var any = groups.length === 0;
      for (var i = 0; i < groups.length; i++) if (!groups[i].hidden) { any = true; break; }
      h.hidden = !any;
    });
  }

  function settingsApplySearch() {
    var filterEl = document.getElementById('settingsFilter');
    var q = filterEl ? filterEl.value.trim().toLowerCase() : '';
    var tokens = q ? q.split(/\s+/) : [];
    var panes = document.querySelectorAll('#settingsModal .settings-section');
    var emptyEl = document.getElementById('settingsSearchEmpty');
    var titleEl = document.getElementById('settingsSectionTitle');
    var subEl = document.getElementById('settingsSectionSub');
    var mapNote = document.getElementById('mapSettingsNote');
    if (!tokens.length) {
      var meta = SETTINGS_SECTIONS[settingsActiveSection] || SETTINGS_SECTIONS.editor;
      if (titleEl) titleEl.textContent = meta.title;
      if (subEl) subEl.textContent = meta.subtitle;
      for (var p = 0; p < panes.length; p++) {
        var pane = panes[p];
        pane.hidden = pane.getAttribute('data-settings-pane') !== settingsActiveSection;
        var catHead = pane.querySelector('.settings-search-cat-head');
        if (catHead) catHead.hidden = true;
        pane.querySelectorAll('.ti-group-section, .settings-group').forEach(function (g) { g.hidden = false; });
        pane.querySelectorAll('.ti-row, .settings-row').forEach(function (r) {
          r.hidden = false;
          r.classList.remove('settings-row-last');
        });
        settingsSyncHostVisibility(pane);
      }
      if (mapNote) mapNote.hidden = !!settingsMapOpen;
      if (emptyEl) emptyEl.hidden = true;
      return;
    }
    var totalMatches = 0;
    for (var i = 0; i < panes.length; i++) {
      var sec = panes[i];
      var secKey = sec.getAttribute('data-settings-pane') || '';
      var secTitle = (SETTINGS_SECTIONS[secKey] && SETTINGS_SECTIONS[secKey].title) || secKey;
      var secMatches = 0;
      var groups = sec.querySelectorAll('.ti-group-section, .settings-group');
      for (var g = 0; g < groups.length; g++) {
        var grp = groups[g];
        var gHead = grp.querySelector('.ti-group-head, .settings-group-head');
        var gText = gHead ? gHead.textContent : '';
        var rows = grp.querySelectorAll('.ti-row, .settings-row');
        var lastVisible = null;
        var grpMatches = 0;
        for (var r = 0; r < rows.length; r++) {
          var row = rows[r];
          row.classList.remove('settings-row-last');
          var hay = (secTitle + ' ' + gText + ' ' + (row.getAttribute('data-field-key') || row.getAttribute('data-ti-key') || '') + ' ' +
                     (row.getAttribute('data-keywords') || '') + ' ' + (row.textContent || '')).toLowerCase();
          var hit = true;
          for (var t = 0; t < tokens.length; t++) {
            if (hay.indexOf(tokens[t]) < 0) { hit = false; break; }
          }
          row.hidden = !hit;
          if (hit) { grpMatches++; lastVisible = row; }
        }
        if (lastVisible) lastVisible.classList.add('settings-row-last');
        grp.hidden = grpMatches === 0;
        secMatches += grpMatches;
      }
      sec.hidden = secMatches === 0;
      settingsSyncHostVisibility(sec);
      var head = sec.querySelector('.settings-search-cat-head');
      if (head) head.hidden = secMatches === 0;
      if (secKey === 'map' && mapNote) mapNote.hidden = !!settingsMapOpen || secMatches === 0;
      totalMatches += secMatches;
    }
    if (titleEl) titleEl.textContent = 'Search results';
    if (subEl) subEl.textContent = totalMatches
      ? (totalMatches + (totalMatches === 1 ? ' matching setting' : ' matching settings'))
      : 'No settings match your filter.';
    if (emptyEl) emptyEl.hidden = totalMatches > 0;
  }

  function settingsUpdateButtons() {
    var mapModel = mapSettingsInspector ? mapSettingsInspector.getModel() : null;
    var edModel = editorSettingsInspector ? editorSettingsInspector.getModel() : null;
    var modsModel = modsSettingsInspector ? modsSettingsInspector.getModel() : null;
    var dirty = (mapModel && mapModel.isDirty()) || (edModel && edModel.isDirty()) || (modsModel && modsModel.isDirty());
    var hasErr = (mapModel && mapModel.hasErrors()) || (edModel && edModel.hasErrors()) || (modsModel && modsModel.hasErrors());
    var anyNotDefault = false;
    [mapModel, edModel, modsModel].forEach(function (m) {
      if (!m) return;
      m.getFields().forEach(function (f) {
        if (!f.readOnly && !m.isFieldAtDefault(f.key)) anyNotDefault = true;
      });
    });
    var applyBtn = document.getElementById('settingsApplyBtn');
    var revertBtn = document.getElementById('settingsRevertBtn');
    var resetBtn = document.getElementById('settingsResetBtn');
    var dirtyNote = document.getElementById('settingsDirtyNote');
    if (applyBtn) applyBtn.disabled = !dirty || hasErr;
    if (revertBtn) revertBtn.disabled = !dirty;
    if (resetBtn) resetBtn.disabled = !anyNotDefault;
    if (dirtyNote) dirtyNote.textContent = hasErr ? 'Fix invalid values' : (dirty ? 'Unsaved changes' : '');
  }

  function settingsRebuildInspectors(resetBase) {
    if (typeof SnapmapTypedInspector === 'undefined') return;
    var mapHost = document.getElementById('mapSettingsHost');
    var edHost = document.getElementById('editorSettingsHost');
    var modsHost = document.getElementById('modsSettingsHost');
    var mapNote = document.getElementById('mapSettingsNote');

    var allMapFields = BUILTIN_MAP_SETTINGS.map(function (f) {
      return Object.assign({}, f, { readOnly: !settingsMapOpen });
    }).concat(settingsModMapFields.map(function (f) {
      return Object.assign({}, f, {
        group: f.group || 'Mod Settings',
        readOnly: !settingsMapOpen || !!f.readOnly
      });
    }));
    var mapValues = Object.assign({}, settingsMapBuiltinValues);
    settingsModMapFields.forEach(function (f) {
      if (f.value !== undefined) mapValues[f.key] = f.value;
    });

    var allEditorFields = BUILTIN_EDITOR_SETTINGS.concat(settingsModEditorFields.map(function (f) {
      return Object.assign({}, f, { group: f.group || 'Mod Settings' });
    }));
    var edValues = Object.assign({}, settingsBuiltinValues);
    settingsModEditorFields.forEach(function (f) {
      if (f.value !== undefined) edValues[f.key] = f.value;
    });

    var modsValues = Object.assign({}, settingsBuiltinValues);

    if (mapNote) {
      if (!settingsMapOpen) {
        mapNote.textContent = 'Open a map in the editor to change map settings.';
        mapNote.hidden = false;
      } else {
        mapNote.textContent = '';
        mapNote.hidden = true;
      }
    }

    if (mapHost) {
      if (!mapSettingsInspector) {
        mapSettingsInspector = SnapmapTypedInspector.mount(mapHost, {
          document: document,
          fields: allMapFields,
          values: mapValues,
          layout: 'settings',
          showReset: false,
          showGroups: true,
          emptyText: 'No map settings available.',
          onChange: function () { settingsUpdateButtons(); },
          onDirtyChange: function () { settingsUpdateButtons(); },
          onErrorChange: function () { settingsUpdateButtons(); }
        });
      } else {
        mapSettingsInspector.setState(allMapFields, mapValues, resetBase !== false);
      }
    }
    if (edHost) {
      if (!editorSettingsInspector) {
        editorSettingsInspector = SnapmapTypedInspector.mount(edHost, {
          document: document,
          fields: allEditorFields,
          values: edValues,
          layout: 'settings',
          showReset: false,
          showGroups: true,
          emptyText: 'No editor settings available.',
          onChange: function () { settingsUpdateButtons(); },
          onDirtyChange: function () { settingsUpdateButtons(); },
          onErrorChange: function () { settingsUpdateButtons(); }
        });
      } else {
        editorSettingsInspector.setState(allEditorFields, edValues, resetBase !== false);
      }
    }
    if (modsHost) {
      if (!modsSettingsInspector) {
        modsSettingsInspector = SnapmapTypedInspector.mount(modsHost, {
          document: document,
          fields: BUILTIN_MODS_SETTINGS,
          values: modsValues,
          layout: 'settings',
          showReset: false,
          showGroups: true,
          emptyText: 'No mod settings available.',
          onChange: function () { settingsUpdateButtons(); },
          onDirtyChange: function () { settingsUpdateButtons(); },
          onErrorChange: function () { settingsUpdateButtons(); }
        });
      } else {
        modsSettingsInspector.setState(BUILTIN_MODS_SETTINGS, modsValues, resetBase !== false);
      }
    }
    settingsApplySearch();
    settingsUpdateButtons();
  }

  function settingsOnConfigValue(d) {
    if (!d || d.result !== 1 || (!BUILTIN_EDITOR_KEYS[d.key] && !BUILTIN_MODS_KEYS[d.key])) return;
    try {
      var parsed = JSON.parse(d.valueJson);
      settingsBuiltinValues[d.key] = parsed;
      var insp = BUILTIN_MODS_KEYS[d.key] ? modsSettingsInspector : editorSettingsInspector;
      if (insp && !insp.getModel().isFieldDirty(d.key)) {
        var patch = {};
        patch[d.key] = parsed;
        insp.syncValues(patch);
        insp.getModel().commit();
        insp.refreshAll();
        settingsUpdateButtons();
      }
    } catch (e) {}
  }

  var settingsLastSyncSig = '';
  var settingsModalOpen = false;
  var settingsSyncTimer = null;

  function settingsReceiveState(d) {
    var nextSig = '';
    try {
      nextSig = JSON.stringify([
        !!d.mapOpen,
        !!d.mapRenderUnlocked,
        !!d.mapBoundsUnlocked,
        d.mapSettings || [],
        d.editorSettings || []
      ]);
    } catch (e) {}
    if (d.logicNodeSchemas && typeof d.logicNodeSchemas === 'object') {
      logicNodeSchemas = d.logicNodeSchemas;
      if (loaded) {
        refreshEntityProps(false);
        if (lastDescData) renderDesc(lastDescData);
      }
    }
    if (d.declComments && typeof d.declComments === 'object') {
      entityDeclComments = d.declComments;
      if (loaded && loadedEid >= 0 && !isDirty()) {
        var curEntId = entityIdString(loadedEid);
        var curComments = curEntId && entityDeclComments[curEntId];
        if (Array.isArray(curComments) && curComments.length &&
            typeof declLanguage.extractComments === 'function' &&
            typeof declLanguage.applyComments === 'function' &&
            declLanguage.extractComments(loaded.decl).length === 0) {
          var hydrated = declLanguage.applyComments(loaded.decl, curComments);
          loaded.decl = hydrated;
          document.getElementById('declText').value = hydrated;
          refreshDecl();
          updateDirty();
        }
      }
    }
    if (nextSig && nextSig === settingsLastSyncSig && mapSettingsInspector && editorSettingsInspector && modsSettingsInspector) return;
    settingsLastSyncSig = nextSig;

    var prevMapDirty = mapSettingsInspector ? mapSettingsInspector.getModel().getDirtyChanges() : {};
    var prevEdDirty = editorSettingsInspector ? editorSettingsInspector.getModel().getDirtyChanges() : {};
    var prevModsDirty = modsSettingsInspector ? modsSettingsInspector.getModel().getDirtyChanges() : {};
    settingsMapOpen = !!d.mapOpen;
    if (typeof d.mapRenderUnlocked === 'boolean') settingsMapBuiltinValues['__map.render_unlocked'] = d.mapRenderUnlocked;
    if (typeof d.mapBoundsUnlocked === 'boolean') settingsMapBuiltinValues['__map.bounds_unlocked'] = d.mapBoundsUnlocked;
    settingsModMapFields = Array.isArray(d.mapSettings) ? d.mapSettings : [];
    settingsModEditorFields = Array.isArray(d.editorSettings) ? d.editorSettings : [];
    settingsRebuildInspectors(true);
    if (mapSettingsInspector && Object.keys(prevMapDirty).length) mapSettingsInspector.syncValues(prevMapDirty);
    if (editorSettingsInspector && Object.keys(prevEdDirty).length) editorSettingsInspector.syncValues(prevEdDirty);
    if (modsSettingsInspector && Object.keys(prevModsDirty).length) modsSettingsInspector.syncValues(prevModsDirty);
    settingsApplySearch();
    settingsUpdateButtons();
  }

  function settingsReceiveApplyResult(d) {
    if (!d) return;
    if (d.scope === 'declComments') {
      if (!d.ok) toast(d.error || 'Declaration comments could not be saved.', 'warn');
      return;
    }
    if (d.ok) {
      settingsLastSyncSig = '';
      toast('Settings saved.', 'ok');
    } else {
      settingsLastSyncSig = '';
      toast(d.error || 'Settings could not be saved.', 'warn');
      post({ cmd: 'settingsLoad' });
    }
  }

  var settingsModalEl = null;
  function stopSettingsSync() {
    settingsModalOpen = false;
    if (settingsSyncTimer) { clearInterval(settingsSyncTimer); settingsSyncTimer = null; }
  }
  function closeSettingsModal() {
    stopSettingsSync();
    var filterEl = document.getElementById('settingsFilter');
    if (filterEl && filterEl.value) {
      filterEl.value = '';
      settingsApplySearch();
    }
    var ov = settingsModalEl || document.getElementById('settingsModal');
    if (ov) dialogs.close(ov);
  }
  function openSettingsModal(section) {
    if (section) settingsSetSection(section);
    settingsModalOpen = true;
    refreshSettingsTab();
    if (typeof modsUi !== 'undefined' && modsUi && typeof modsUi.refreshStorage === 'function') modsUi.refreshStorage();
    if (typeof wsUi !== 'undefined' && wsUi && typeof wsUi.refresh === 'function') wsUi.refresh();
    settingsSyncExternalRows();
    if (!settingsSyncTimer) {
      settingsSyncTimer = setInterval(function () {
        if (settingsModalOpen) post({ cmd: 'settingsLoad' });
      }, 750);
    }
    var ov = settingsModalEl || document.getElementById('settingsModal');
    if (ov) {
      dialogs.open(ov, {onEscape: closeSettingsModal, focus: document.getElementById('settingsCloseBtn')});
    }
  }
  function bindSettingsModalChrome() {
    settingsModalEl = document.getElementById('settingsModal');
    var closeBtn = document.getElementById('settingsCloseBtn');
    if (closeBtn) closeBtn.addEventListener('click', closeSettingsModal);
    var settingsFilterEl = document.getElementById('settingsFilter');
    if (settingsFilterEl) {
      settingsFilterEl.addEventListener('input', settingsApplySearch);
      settingsFilterEl.addEventListener('keydown', function (e) {
        if (e.key === 'Escape' && settingsFilterEl.value) {
          e.preventDefault();
          e.stopPropagation();
          settingsFilterEl.value = '';
          settingsApplySearch();
        }
      });
    }
    if (settingsModalEl) settingsModalEl.addEventListener('click', function (e) {
      if (e.target === settingsModalEl) closeSettingsModal();
    });
    var navBtns = Array.prototype.slice.call(document.querySelectorAll('#settingsModal .settings-nav-item'));
    navBtns.forEach(function (btn) {
      btn.addEventListener('click', function () {
        settingsSetSection(btn.getAttribute('data-settings-section'));
        if (settingsModalOpen) post({ cmd: 'settingsLoad' });
      });
      btn.addEventListener('keydown', function (e) {
        if (e.key !== 'ArrowDown' && e.key !== 'ArrowUp') return;
        e.preventDefault();
        var idx = navBtns.indexOf(btn);
        var next = navBtns[(idx + (e.key === 'ArrowDown' ? 1 : navBtns.length - 1)) % navBtns.length];
        if (next) {
          next.focus();
          settingsSetSection(next.getAttribute('data-settings-section'));
          if (settingsModalOpen) post({ cmd: 'settingsLoad' });
        }
      });
    });
  }

  function refreshSettingsTab() {
    if (!settingsNavRequested) {
      settingsNavRequested = true;
      configGet('navmesh.enabled');
      configGet('navmesh.preview');
      configGet('navmesh.embed_in_saved_maps');
    }
    settingsRebuildInspectors(false);
    post({ cmd: 'settingsLoad' });
    post({ cmd: 'rawmapStatus' });
  }

  /* The rows that mirror the mods folder, the map content and the Workshop link: their texts follow the Mods tab and the
   * Workshop window, which own the data. Each part is guarded, so the rows stay quiet where those are absent. */
  function settingsSetText(el, text) {
    if (el && el.textContent !== text) el.textContent = text;
  }
  function settingsSyncExternalRows() {
    if (typeof document === 'undefined') return;
    var byId = function (id) { return document.getElementById(id); };
    var mods = (typeof modsUi !== 'undefined' && modsUi && typeof modsUi.storage === 'function') ? modsUi.storage() : null;
    var ws = (typeof wsUi !== 'undefined' && wsUi && typeof wsUi.linkState === 'function') ? wsUi.linkState() : null;

    settingsSetText(byId('settingsModsRoot'), (mods && mods.root) ? String(mods.root) : 'Open the Mods tab once to read it.');
    var content = mods && mods.content;
    var contentNote = 'No map content stored on this computer.';
    if (content && content.known && content.storage) contentNote = String(content.storage);
    else if (content && content.loading) contentNote = 'Reading the map content...';
    else if (content && content.error) contentNote = String(content.error);
    else if (!content || !content.known) contentNote = 'Open the Mods tab once to read it.';
    settingsSetText(byId('settingsContentNote'), contentNote);
    var openBtn = byId('settingsModsOpenFolder');
    if (openBtn) openBtn.disabled = !mods;
    var viewBtn = byId('settingsContentView');
    if (viewBtn) viewBtn.disabled = !mods;
    var sweepBtn = byId('settingsContentSweep');
    if (sweepBtn) {
      settingsSetText(sweepBtn, (mods && mods.sweeping) ? 'Clearing...' : 'Clear played maps');
      sweepBtn.disabled = !mods || !!mods.busy || !!(content && content.loading) || !!(content && content.known && content.played === 0);
    }

    var statusEl = byId('settingsWsStatus');
    var linked = !!(ws && ws.known && ws.linked);
    var tone = linked ? ' ok' : ((ws && ws.known && ws.linking) ? ' accent' : '');
    var label = !ws || !ws.known ? 'Checking...' : (linked ? 'Linked' : (ws.linking ? 'Linking...' : 'Not linked'));
    if (statusEl) statusEl.className = 'settings-ws-status' + tone;
    settingsSetText(byId('settingsWsStatusText'), label);
    var linkBtn = byId('settingsWsLink');
    if (linkBtn) {
      settingsSetText(linkBtn, linked ? 'Open Workshop' : 'Link this PC...');
      linkBtn.disabled = !ws;
    }
  }

  function bindSettingsExternalRows() {
    var on = function (id, fn) {
      var el = document.getElementById(id);
      if (el) el.addEventListener('click', function () { fn(el); });
    };
    on('settingsModsOpenFolder', function () {
      if (typeof modsUi !== 'undefined' && modsUi && typeof modsUi.openFolder === 'function') modsUi.openFolder();
    });
    on('settingsContentView', function () {
      closeSettingsModal();
      if (typeof showModsContent === 'function') showModsContent();
    });
    on('settingsContentSweep', function () {
      if (typeof modsUi !== 'undefined' && modsUi && typeof modsUi.sweepContent === 'function') modsUi.sweepContent();
    });
    on('settingsWsLink', function () {
      closeSettingsModal();
      var opener = document.getElementById('menuSettingsBtn') || document.getElementById('modsWorkshopBtn');
      if (typeof openWorkshopAccount === 'function') openWorkshopAccount(opener);
    });
  }

  function bindSettingsActions() {
    var applyBtn = document.getElementById('settingsApplyBtn');
    var revertBtn = document.getElementById('settingsRevertBtn');
    var resetBtn = document.getElementById('settingsResetBtn');
    if (applyBtn) applyBtn.addEventListener('click', function () {
      var mapChanges = mapSettingsInspector ? mapSettingsInspector.getModel().getDirtyChanges() : {};
      var edChanges = editorSettingsInspector ? editorSettingsInspector.getModel().getDirtyChanges() : {};
      var modsChanges = modsSettingsInspector ? modsSettingsInspector.getModel().getDirtyChanges() : {};
      var modEditorChanges = {};
      var builtinChanged = false;
      [edChanges, modsChanges].forEach(function (changes) {
        for (var k in changes) {
          if (!Object.prototype.hasOwnProperty.call(changes, k)) continue;
          var v = changes[k];
          if (BUILTIN_EDITOR_KEYS[k] || BUILTIN_MODS_KEYS[k]) {
            builtinChanged = true;
            settingsBuiltinValues[k] = v;
            if (typeof applyBuiltinEditorSetting === 'function') {
              applyBuiltinEditorSetting(k, v);
            } else {
              configSet(k, v);
            }
          } else {
            modEditorChanges[k] = v;
          }
        }
      });
      var hasMapChanges = Object.keys(mapChanges).length > 0;
      var hasModEdChanges = Object.keys(modEditorChanges).length > 0;
      if (hasMapChanges) {
        if (Object.prototype.hasOwnProperty.call(mapChanges, '__map.render_unlocked'))
          settingsMapBuiltinValues['__map.render_unlocked'] = !!mapChanges['__map.render_unlocked'];
        if (Object.prototype.hasOwnProperty.call(mapChanges, '__map.bounds_unlocked'))
          settingsMapBuiltinValues['__map.bounds_unlocked'] = !!mapChanges['__map.bounds_unlocked'];
        post({ cmd: 'settingsApply', scope: 'map', changes: mapChanges, changesJson: JSON.stringify(mapChanges) });
      }
      if (hasModEdChanges) {
        post({ cmd: 'settingsApply', scope: 'editor', changes: modEditorChanges, changesJson: JSON.stringify(modEditorChanges) });
      }
      if (mapSettingsInspector) { mapSettingsInspector.getModel().commit(); mapSettingsInspector.refreshAll(); }
      if (editorSettingsInspector) { editorSettingsInspector.getModel().commit(); editorSettingsInspector.refreshAll(); }
      if (modsSettingsInspector) { modsSettingsInspector.getModel().commit(); modsSettingsInspector.refreshAll(); }
      settingsUpdateButtons();
      if (builtinChanged && !hasMapChanges && !hasModEdChanges) toast('Settings saved.', 'ok');
    });
    if (revertBtn) revertBtn.addEventListener('click', function () {
      if (mapSettingsInspector) { mapSettingsInspector.getModel().revert(); mapSettingsInspector.refreshAll(); }
      if (editorSettingsInspector) { editorSettingsInspector.getModel().revert(); editorSettingsInspector.refreshAll(); }
      if (modsSettingsInspector) { modsSettingsInspector.getModel().revert(); modsSettingsInspector.refreshAll(); }
      settingsUpdateButtons();
    });
    if (resetBtn) resetBtn.addEventListener('click', function () {
      if (mapSettingsInspector) { mapSettingsInspector.getModel().resetAll(); mapSettingsInspector.refreshAll(); }
      if (editorSettingsInspector) { editorSettingsInspector.getModel().resetAll(); editorSettingsInspector.refreshAll(); }
      if (modsSettingsInspector) { modsSettingsInspector.getModel().resetAll(); modsSettingsInspector.refreshAll(); }
      settingsUpdateButtons();
    });
    bindSettingsExternalRows();
    settingsSetSection('editor');
    settingsRebuildInspectors(true);
  }

  function initSettingsModal() {
    if (typeof document === 'undefined') return;
    if (typeof window !== 'undefined' && window.addEventListener) {
      window.addEventListener('focus', function () {
        if (settingsModalOpen) post({ cmd: 'settingsLoad' });
      });
    }
    bindSettingsModalChrome();
    bindSettingsActions();
  }

if (typeof module !== 'undefined' && module.exports) {
  module.exports = {
    BUILTIN_EDITOR_SETTINGS: BUILTIN_EDITOR_SETTINGS,
    BUILTIN_EDITOR_KEYS: BUILTIN_EDITOR_KEYS,
    BUILTIN_MODS_SETTINGS: BUILTIN_MODS_SETTINGS,
    BUILTIN_MODS_KEYS: BUILTIN_MODS_KEYS,
    BUILTIN_MAP_SETTINGS: BUILTIN_MAP_SETTINGS,
    SETTINGS_SECTIONS: SETTINGS_SECTIONS,
    settingsBuiltinValues: settingsBuiltinValues,
    settingsMapBuiltinValues: settingsMapBuiltinValues,
    settingsSetSection: settingsSetSection,
    settingsApplySearch: settingsApplySearch,
    settingsUpdateButtons: settingsUpdateButtons,
    settingsRebuildInspectors: settingsRebuildInspectors,
    settingsOnConfigValue: settingsOnConfigValue,
    settingsSyncExternalRows: settingsSyncExternalRows,
    settingsReceiveState: settingsReceiveState,
    settingsReceiveApplyResult: settingsReceiveApplyResult,
    openSettingsModal: openSettingsModal,
    closeSettingsModal: closeSettingsModal,
    refreshSettingsTab: refreshSettingsTab,
    initSettingsModal: initSettingsModal
  };
}
