/* settings_modal.js -- Settings modal: Editor, Map, Rawmaps and Publishing sections,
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
    },
    {
      key: (typeof modsTab !== 'undefined' ? modsTab.SCRIPTED_MAPS_KEY : 'mods.scripted_maps'),
      label: 'Play maps whose mods include scripts',
      description: (typeof modsTab !== 'undefined' ? modsTab.SCRIPTED_MAPS_NOTE : ''),
      group: 'Playing',
      type: 'bool',
      defaultValue: true
    }
  ];
  var BUILTIN_EDITOR_KEYS = {};
  BUILTIN_EDITOR_SETTINGS.forEach(function (f) { BUILTIN_EDITOR_KEYS[f.key] = true; });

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
      subtitle: 'Configure window appearance, custom navigation, and mod script permissions.'
    },
    map: {
      title: 'Map',
      subtitle: 'Configure view distance, buildable bounds, and mod settings saved with the open map.'
    },
    rawmaps: {
      title: 'Rawmaps',
      subtitle: 'Choose where Save Rawmap writes exported map files.'
    },
    publishing: {
      title: 'Publishing',
      subtitle: 'Manage the signing key that proves you own the maps and mods you publish.'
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
          var hay = (secTitle + ' ' + gText + ' ' + (row.getAttribute('data-field-key') || '') + ' ' + (row.textContent || '')).toLowerCase();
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
    var dirty = (mapModel && mapModel.isDirty()) || (edModel && edModel.isDirty());
    var hasErr = (mapModel && mapModel.hasErrors()) || (edModel && edModel.hasErrors());
    var anyNotDefault = false;
    [mapModel, edModel].forEach(function (m) {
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
          onDirtyChange: function () { settingsUpdateButtons(); }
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
          onDirtyChange: function () { settingsUpdateButtons(); }
        });
      } else {
        editorSettingsInspector.setState(allEditorFields, edValues, resetBase !== false);
      }
    }
    settingsApplySearch();
    settingsUpdateButtons();
  }

  function settingsOnConfigValue(d) {
    if (!d || d.result !== 1 || !BUILTIN_EDITOR_KEYS[d.key]) return;
    try {
      var parsed = JSON.parse(d.valueJson);
      settingsBuiltinValues[d.key] = parsed;
      if (editorSettingsInspector && !editorSettingsInspector.getModel().isFieldDirty(d.key)) {
        var patch = {};
        patch[d.key] = parsed;
        editorSettingsInspector.syncValues(patch);
        editorSettingsInspector.getModel().commit();
        editorSettingsInspector.refreshAll();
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
    if (nextSig && nextSig === settingsLastSyncSig && mapSettingsInspector && editorSettingsInspector) return;
    settingsLastSyncSig = nextSig;

    var prevMapDirty = mapSettingsInspector ? mapSettingsInspector.getModel().getDirtyChanges() : {};
    var prevEdDirty = editorSettingsInspector ? editorSettingsInspector.getModel().getDirtyChanges() : {};
    settingsMapOpen = !!d.mapOpen;
    if (typeof d.mapRenderUnlocked === 'boolean') settingsMapBuiltinValues['__map.render_unlocked'] = d.mapRenderUnlocked;
    if (typeof d.mapBoundsUnlocked === 'boolean') settingsMapBuiltinValues['__map.bounds_unlocked'] = d.mapBoundsUnlocked;
    settingsModMapFields = Array.isArray(d.mapSettings) ? d.mapSettings : [];
    settingsModEditorFields = Array.isArray(d.editorSettings) ? d.editorSettings : [];
    settingsRebuildInspectors(true);
    if (mapSettingsInspector && Object.keys(prevMapDirty).length) mapSettingsInspector.syncValues(prevMapDirty);
    if (editorSettingsInspector && Object.keys(prevEdDirty).length) editorSettingsInspector.syncValues(prevEdDirty);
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

  function bindSettingsActions() {
    var applyBtn = document.getElementById('settingsApplyBtn');
    var revertBtn = document.getElementById('settingsRevertBtn');
    var resetBtn = document.getElementById('settingsResetBtn');
    if (applyBtn) applyBtn.addEventListener('click', function () {
      var mapChanges = mapSettingsInspector ? mapSettingsInspector.getModel().getDirtyChanges() : {};
      var edChanges = editorSettingsInspector ? editorSettingsInspector.getModel().getDirtyChanges() : {};
      var modEditorChanges = {};
      var builtinChanged = false;
      for (var k in edChanges) {
        if (!Object.prototype.hasOwnProperty.call(edChanges, k)) continue;
        var v = edChanges[k];
        if (BUILTIN_EDITOR_KEYS[k]) {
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
      settingsUpdateButtons();
      if (builtinChanged && !hasMapChanges && !hasModEdChanges) toast('Settings saved.', 'ok');
    });
    if (revertBtn) revertBtn.addEventListener('click', function () {
      if (mapSettingsInspector) { mapSettingsInspector.getModel().revert(); mapSettingsInspector.refreshAll(); }
      if (editorSettingsInspector) { editorSettingsInspector.getModel().revert(); editorSettingsInspector.refreshAll(); }
      settingsUpdateButtons();
    });
    if (resetBtn) resetBtn.addEventListener('click', function () {
      if (mapSettingsInspector) { mapSettingsInspector.getModel().resetAll(); mapSettingsInspector.refreshAll(); }
      if (editorSettingsInspector) { editorSettingsInspector.getModel().resetAll(); editorSettingsInspector.refreshAll(); }
      settingsUpdateButtons();
    });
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
    BUILTIN_MAP_SETTINGS: BUILTIN_MAP_SETTINGS,
    SETTINGS_SECTIONS: SETTINGS_SECTIONS,
    settingsBuiltinValues: settingsBuiltinValues,
    settingsMapBuiltinValues: settingsMapBuiltinValues,
    settingsSetSection: settingsSetSection,
    settingsApplySearch: settingsApplySearch,
    settingsUpdateButtons: settingsUpdateButtons,
    settingsRebuildInspectors: settingsRebuildInspectors,
    settingsOnConfigValue: settingsOnConfigValue,
    settingsReceiveState: settingsReceiveState,
    settingsReceiveApplyResult: settingsReceiveApplyResult,
    openSettingsModal: openSettingsModal,
    closeSettingsModal: closeSettingsModal,
    refreshSettingsTab: refreshSettingsTab,
    initSettingsModal: initSettingsModal
  };
}
