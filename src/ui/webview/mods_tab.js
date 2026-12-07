/* The Mods tab: the player's mods, the content of the maps on this computer, and the selected mod's details with the
   few actions a player uses. Renders the one document the backend (backend/modui.c) posts as {kind:'mods', data}
   (docs/webview-ui.md); all text goes through textContent. Browser global plus CommonJS test export, pure ASCII. */
var modsTab = (function () {
  var STATES = {
    ready: {label: 'Ready', tone: 'ok'},
    attention: {label: 'Needs attention', tone: 'warn'}
  };
  /* The row states a player sees: ready, or needs attention with its cause. */
  var STATUS = {
    ok:   {icon: 'check', label: 'Ready'},
    warn: {icon: 'triangle-alert', label: 'Needs attention'}
  };
  var YOUR_MODS = 'Your mods';
  var READY_TEXT = 'Ready to use.';
  /* A mod that cannot be used and whose cause the backend did not send. */
  var UNUSABLE_TEXT = 'This mod cannot be used right now; press Refresh.';
  /* The informational hint: near-identical mods are two mods (identity is the salt); nothing merges. */
  function sameFilesText(s) {
    return 'Carries ' + plural(s.count, 'file') + ' that ' + s.name + ' also carries. They stay two separate mods.';
  }
  var IN_MAP_TEXT = 'In this map';
  /* The one glyph of a mod the open map uses, wherever that shows (row, In this map block, This map window, Prefabs
     tab); the block shows the same glyph dimmed for every other state. */
  var IN_MAP_GLYPH = {tone: 'map', icon: 'map', label: IN_MAP_TEXT};
  var NOT_IN_MAP_GLYPH = {tone: 'mapoff', icon: 'map', label: 'Not in this map'};
  /* There is no folder watcher: Refresh is how a changed mod is read again. */
  var REFRESH_TEXT = "After you change a mod's files, press Refresh to see the change.";
  /* The Map rules block (docs/authoring.md, "Map rules"). */
  var RULES_LINE = 'Placing its objects never turns a rule on; a rule travels with the map only while it is on.';
  var RULES_NO_MAP = 'Open a map in the editor to turn its rules on or off.';
  /* An action whose files landed while the game did not take its part (the host's applyPending). */
  var APPLY_PENDING_TEXT = 'The game has not taken the change yet; press Refresh to bring it in.';
  var EMPTY_TEXT = 'No mods yet. Add a mod folder or ZIP you have with Install.';
  /* The list's Maps on this computer entry selects this key (no mod folder can be named with a colon); the details
     pane then shows the content of the maps on this computer instead of a mod. */
  var CONTENT_KEY = ':maps';
  /* The two *Preview actions are dry runs that answer with the confirmation's consequence list; mapAddMod has the
     whole open map use the selected mod (its row names the map root) and removes nothing, so it has none. */
  var ACTIONS = ['install', 'rescan', 'openFolder', 'openFile', 'mapAddMod', 'addToMine',
                 'mapRemoveModPreview', 'mapRemoveMod', 'uninstallPreview', 'uninstall', 'chooseRegistry',
                 'modFiles', 'modFileText', 'content', 'mapUpdate', 'mapRule'];
  /* The Files view's two reads change nothing: the host answers them without a fresh document. */
  var READS = {modFiles: true, modFileText: true};
  /* What each file of a mod is to the game, as one phrase (the backend's "class"). */
  var FILE_CLASSES = {
    descriptor: 'About the mod: its name, requirements and Toybox text',
    add: 'New file',
    script: 'A script; it runs in the maps that use this mod',
    borrow: "A game file under this mod's own name",
    edit: 'Your edit of a game file',
    replace: 'Replaces a game file',
    editor: 'An editor tweak, on this computer only',
    surface: 'A game file SnapMap cannot see on its own',
    '': 'Not part of the mod; Snapmap+ ignores it'
  };
  var NOT_SERVED_TITLE = 'Snapmap+ builds a mod from mod.json and its folders (materials, meshes, scripts and the rest) when you press Refresh; this file is not in that build.';
  /* Where a game file's bytes come from: the archive the install bridge matched. */
  var FILE_SOURCES = {
    gameresources: "from the game's campaign and multiplayer files",
    snap_gameresources: "from the game's SnapMap files",
    loose: 'from a file in your install',
    '': 'from your install'
  };
  /* How an author names their own files and strings: by the folder for what each is, never the salt
     (Refresh files them under the mod, modauthor.h). One sentence, where the author sees it. */
  function folderRuleText(folder) {
    var f = str(folder) || "<the mod's folder name>";
    return 'Put each new file in the folder for what it is (materials, images, meshes, animations, effects, entities, sounds, scripts), and in your files name it by that folder and its path, as in materials/crate.';
  }
  /* What removing a mod from a map severs: wires and timeline references to its placed entities.
     Other reference kinds are not consequences of the removal and are not shown. */
  var REF_KINDS = {wire: 'wire', timeline: 'timeline'};
  var MAP_STATES = {installed: 'ok', active: 'ok'};
  /* A map needs the files its rows list and a mod folder provides them; whether a Play can download them depends on
     the map, so the line says only what is true in every case. */
  var NOT_INSTALLED = 'not installed on this computer';
  var MAP_CAUSES = {missing: NOT_INSTALLED, incomplete: 'installed, but it lacks files this map uses',
                    skipped: 'installed, but it cannot be used right now'};
  /* Under the Uninstall confirmation's scope line: what Ctrl+Z and the Recycle Bin can still do. */
  var UNINSTALL_HEAD = {
    undo: 'Undo history is cleared. The folder can be restored from the Recycle Bin by hand. Uninstalling:',
    plain: 'The folder can be restored from the Recycle Bin by hand. Uninstalling:'
  };
  function uninstallHead(pv) { return pv && pv.install && pv.install.undoCleared ? UNINSTALL_HEAD.undo : UNINSTALL_HEAD.plain; }
  /* The saved maps that use the mod (the dry run's savedMaps), and the undo history. */
  function savedMapsText(n) {
    return n === 1 ? '1 of your saved maps uses it; it will open without its objects until you restore it from the Recycle Bin.'
                   : n + ' of your saved maps use it; they will open without its objects until you restore it from the Recycle Bin.';
  }
  /* The scope sentence under each confirmation's title, so the two dialogs read differently. */
  var SCOPE = {
    mapRemoveMod: 'Only this map changes. The mod stays installed on this computer and keeps its Toybox rows.',
    uninstallUsed: 'Removes the mod from this computer. The open map is cleaned of it first.',
    uninstallUnused: 'Removes the mod from this computer. The open map does not use it.'
  };
  function confirmScope(pv) { return pv.action === 'uninstall' ? (pv.map ? SCOPE.uninstallUsed : SCOPE.uninstallUnused) : SCOPE.mapRemoveMod; }
  var BORROWS_NOTE = "Game files are never stored or uploaded with the mod; Snapmap+ reads them from your install.";
  var NEEDS_NOTE = 'Every player needs Snapmap+ to play a map that uses this mod.';
  var CLOSURE_MISS_NOTE = 'Play read these files from your folder, but nothing the map places reaches them, so a published copy of the map would not have them. Name each from what uses it, or declare it in a script.';
  /* A folder of editor tweaks only (facts.editorOnly): a map never records it. */
  var EDITOR_ONLY_NOTE = "Changes only this computer's editor; maps made with it need nothing.";
  var USE_TITLE = 'Use this mod in the whole open map; the map carries what the mod changes in it when you save';
  /* A downloaded map's mod: the short view, its map, Add to my mods and Remove. */
  var ADD_MINE_TITLE = "Copy this map's objects of the mod into your own mods, so your own maps can use them";
  /* Editor tweaks always apply in this computer's editor, a downloaded map included; a map never
     records them and Play never sees them. */
  var EDITOR_TWEAKS_TEXT = 'they apply in your editor whatever map is open and are never saved with a map or used at Play';
  var NOTHING_CHANGED_TEXT = 'Changes nothing of the game; it only adds.';

  /* ---- mod scripts (docs/webview-ui.md "Scripts"): what the builder reads of them without running (the row's
     "scripts") and how they ran in the current or last Play (the row's "scriptRun", then modsScripts answers). */
  /* The events a script binds on an object, as a player says them (the static pass's words). */
  var SCRIPT_EVENTS = {spawn: 'when it spawns', think: 'every frame', remove: 'when it is removed',
                       damage: 'when it takes damage', death: 'when it dies', anim: 'on its animation events'};
  var SCRIPT_EVENT_ORDER = ['spawn', 'think', 'damage', 'death', 'anim', 'remove'];
  /* The row's state while a Play's script stopped: the stop line itself, until the next Play. */
  var SCRIPT_STOP = {tone: 'stop', icon: 'triangle-alert', label: 'Script stopped'};
  var SCRIPT_RUN_TEXT = {
    running: 'Running in this Play.',
    waiting: 'They start when the Play begins.',
    ended: 'They ran in the last Play.',
    none: 'They run when you play a map that uses this mod.'
  };
  var SCRIPT_LOG_NOTE = "The log keeps every line of the current or last Play: the scripts' print and warn lines, " +
                        'and the line that says why they stopped. This window shows the newest lines; Copy log copies them all. ' +
                        'The next Play starts it again.';
  var SCRIPT_LOG_EMPTY = 'Nothing logged yet.';
  var SCRIPT_DYNAMIC_TEXT = 'Some names are set while the map runs, so they are not listed here.';
  /* The player's setting for maps whose mods carry scripts: on by default. */
  var SCRIPTED_MAPS_KEY = 'mods.scripted_maps';
  var SCRIPTED_MAPS_LABEL = 'Play Maps Whose Mods Include Scripts';
  var SCRIPTED_MAPS_NOTE = 'When this is off, Snapmap+ refuses a map whose mods include scripts before it downloads anything.';
  /* How often the tab asks for the script log while it shows a mod with scripts. */
  var SCRIPT_POLL_MS = 1000;
  /* "a", "a and b", "a, b and c". */
  function joinWords(list) {
    if (list.length < 2) return list.join('');
    return list.slice(0, -1).join(', ') + ' and ' + list[list.length - 1];
  }
  function quoted(list) { return list.map(function (n) { return '"' + n + '"'; }); }
  /* The scripts' plain lines, in the details pane's order: the objects they drive and when, the
     Script nodes they answer and fire, and whether some names are only known while running. */
  function scriptLines(s) {
    var out = [];
    if (!s) return out;
    s.entities.forEach(function (e) {
      var words = SCRIPT_EVENT_ORDER.filter(function (k) { return e.events.indexOf(k) >= 0; }).map(function (k) { return SCRIPT_EVENTS[k]; });
      out.push({text: 'Drives ' + e.name + (words.length ? ' ' + joinWords(words) : '') + '.', kind: 'drives', name: e.name});
    });
    if (s.inputs.length)
      out.push({text: 'Answers the Script ' + (s.inputs.length === 1 ? 'node' : 'nodes') + ' named ' + joinWords(quoted(s.inputs)) +
                      ': a wire into one runs the script.', kind: 'inputs'});
    if (s.outputs.length)
      out.push({text: 'Fires the Script ' + (s.outputs.length === 1 ? 'node' : 'nodes') + ' named ' + joinWords(quoted(s.outputs)) +
                      '; wire what should happen to its On Fired.', kind: 'outputs'});
    if (s.dynamic > 0) out.push({text: SCRIPT_DYNAMIC_TEXT, kind: 'dynamic'});
    if (!out.length) out.push({text: 'Drives no object and no Script node; the scripts run when the map starts.', kind: 'none'});
    return out;
  }
  /* The scripts' run in a sentence: the stop line while stopped, else the state. */
  function scriptRunText(run) {
    if (run && run.status === 'stopped' && run.stop) return run.stop;
    return SCRIPT_RUN_TEXT[run && has(SCRIPT_RUN_TEXT, run.status) ? run.status : 'none'];
  }
  /* A script's text for the Files view's highlighting, in the decl tokens' shape ({start, end,
     type: cmt | str | num | ident | punc, isKey, isBool}): Lua comments (-- and --[[ ]]), strings
     ('', "", [[ ]]), numbers, its keywords and true, false and nil. */
  var LUA_KEYWORDS = {'and': 1, 'break': 1, 'do': 1, 'else': 1, 'elseif': 1, 'end': 1, 'for': 1, 'function': 1, 'goto': 1,
                      'if': 1, 'in': 1, 'local': 1, 'not': 1, 'or': 1, 'repeat': 1, 'return': 1, 'then': 1, 'until': 1, 'while': 1};
  var LUA_BOOLS = {'true': 1, 'false': 1, 'nil': 1};
  function luaLongEnd(t, i) {
    /* at "[", "[=", ...: the index after the matching closing bracket, or -1 when this is no long bracket */
    var m = /^\[(=*)\[/.exec(t.slice(i, i + 64));
    if (!m) return -1;
    var close = ']' + m[1] + ']', at = t.indexOf(close, i + m[0].length);
    return at < 0 ? t.length : at + close.length;
  }
  function luaTokens(text) {
    var t = str(text), out = [], i = 0, n = t.length, c, j, e;
    while (i < n) {
      c = t[i];
      if (/\s/.test(c)) { i++; continue; }
      if (c === '-' && t[i + 1] === '-') {
        e = t[i + 2] === '[' ? luaLongEnd(t, i + 2) : -1;
        if (e < 0) { e = t.indexOf('\n', i); if (e < 0) e = n; }
        out.push({start: i, end: e, type: 'cmt'});
        i = e;
        continue;
      }
      if (c === '"' || c === "'") {
        for (j = i + 1; j < n && t[j] !== c && t[j] !== '\n'; j++) if (t[j] === '\\') j++;
        e = Math.min(n, j + 1);
        out.push({start: i, end: e, type: 'str'});
        i = e;
        continue;
      }
      if (c === '[' && (e = luaLongEnd(t, i)) > 0) { out.push({start: i, end: e, type: 'str'}); i = e; continue; }
      var num = /^(0[xX][0-9a-fA-F.]+([pP][+-]?\d+)?|\d+\.?\d*([eE][+-]?\d+)?|\.\d+([eE][+-]?\d+)?)/.exec(t.slice(i, i + 80));
      if (num) { out.push({start: i, end: i + num[0].length, type: 'num'}); i += num[0].length; continue; }
      var id = /^[A-Za-z_][A-Za-z0-9_]*/.exec(t.slice(i, i + 256));
      if (id) {
        out.push({start: i, end: i + id[0].length, type: 'ident', isKey: has(LUA_KEYWORDS, id[0]), isBool: has(LUA_BOOLS, id[0])});
        i += id[0].length;
        continue;
      }
      out.push({start: i, end: i + 1, type: 'punc'});
      i++;
    }
    return out;
  }
  function isScript(path) { return /\.lua$/i.test(str(path)); }

  /* What the editor says about a placed entity a mod's scripts use (the Entities tab): a Script node with the names
     its mod's scripts answer and fire, or an object a script drives; null when none uses it. `mods` is the tab's model. */
  var SCRIPT_NODE_RE = /^mods\/([^\/]+)\/script$/i;
  function scriptModFor(mods, salt) {
    var found = null;
    arr(mods).forEach(function (b) {
      if (b.salt.toLowerCase() !== salt.toLowerCase() || !b.scripts) return;
      if (!found) found = b;
    });
    return found;
  }
  function scriptEntityInfo(mods, inherit, name) {
    var inh = str(inherit).replace(/\\/g, '/'), nm = str(name), m = SCRIPT_NODE_RE.exec(inh);
    if (m) {
      var b = scriptModFor(mods, m[1]);
      if (!b) return null;
      var s = b.scripts, mod = title(b), choices = [];
      s.inputs.forEach(function (n) { choices.push({name: n, what: 'a wire into it runs the script'}); });
      s.outputs.forEach(function (n) { if (s.inputs.indexOf(n) < 0) choices.push({name: n, what: 'the script fires it'}); });
      var text;
      if (s.inputs.indexOf(nm) >= 0) text = 'Script node: runs "' + nm + '" in ' + mod + '.';
      else if (s.outputs.indexOf(nm) >= 0) text = 'Script node: the scripts of ' + mod + ' fire it as "' + nm + '"; wire its On Fired.';
      else if (!nm) text = 'Script node of ' + mod + ': give it the name of something its scripts handle or fire.';
      else text = 'No script in ' + mod + ' uses the name "' + nm + '"; pick a name its scripts use.';
      if (s.inputs.indexOf(nm) < 0 && s.outputs.indexOf(nm) < 0 && s.dynamic > 0)
        text += ' Names its scripts set while running are not listed.';
      return {kind: 'node', mod: mod, used: s.inputs.indexOf(nm) >= 0 || s.outputs.indexOf(nm) >= 0, text: text, choices: choices};
    }
    var own = /^mods\/([^\/]+)\/(.+)$/i.exec(inh);
    if (!own) return null;
    var d = scriptModFor(mods, own[1]);
    if (!d) return null;
    var rel = own[2].toLowerCase();
    for (var i = 0; i < d.scripts.entities.length; i++)
      if (d.scripts.entities[i].name.toLowerCase() === rel)
        return {kind: 'driven', mod: title(d), used: true, text: 'Driven by a script in ' + title(d) + '.', choices: []};
    return null;
  }
  /* A clash names "<game file>/<path>" (modregistry.h), shown as "<path> in <game file>": the
     path starts at the first top-level decl member the slot names. */
  var TOP_MEMBERS = ['edit', 'editorVars', 'inherit', 'events', 'aliases', 'init', 'class'];
  function slotText(slot) {
    var parts = str(slot).split('/'), i;
    for (i = 2; i < parts.length; i++) {
      if (TOP_MEMBERS.indexOf(parts[i]) >= 0) return parts.slice(i).join('/') + ' in ' + parts.slice(0, i).join('/');
    }
    return str(slot);
  }

  function str(v) { return typeof v === 'string' ? v : (v === null || v === undefined ? '' : String(v)); }
  function num(v) { var n = Number(v); return isFinite(n) ? n : 0; }
  function arr(v) { return Array.isArray(v) ? v : []; }
  function bool(v) { return v === true; }
  function obj(v) { return v && typeof v === 'object' && !Array.isArray(v) ? v : null; }
  function has(o, k) { return Object.prototype.hasOwnProperty.call(o, k); }

  function normNames(v) { return arr(v).map(str).filter(function (s) { return s.length > 0; }); }
  function normCvars(v) {
    var r = obj(v), c = r && obj(r.cvars);
    if (!c) return [];
    return Object.keys(c).sort().map(function (k) { return {name: k, value: str(c[k])}; });
  }
  /* requirements.commands: console lines run when the mod starts and stops. */
  function normCommands(v) {
    var r = obj(v), c = r && obj(r.commands);
    return {activate: c ? normNames(c.activate) : [], deactivate: c ? normNames(c.deactivate) : []};
  }
  /* The derived facts (payload facts): null when the backend did not send them (a mod that is not built). */
  function normFacts(v) {
    var f = obj(v);
    if (!f) return null;
    var reg = obj(f.registries) || {};
    return {adds: num(f.adds), editor: num(f.editor), replaces: num(f.replaces),
            editorOnly: bool(f.editorOnly), editorTweaks: normNames(f.editorTweaks),
            replacements: arr(f.replacements).map(function (r) { r = obj(r) || {}; return {path: str(r.path), edits: bool(r.edits)}; })
              .filter(function (r) { return r.path.length > 0; }),
            edits: arr(f.edits).map(function (e) {
              e = obj(e) || {};
              return {file: str(e.file), ops: num(e.ops), set: num(e.set), remove: num(e.remove), list: num(e.list),
                      keyed: num(e.keyed), bag: num(e.bag), drop: num(e.drop)};
            }).filter(function (e) { return e.file.length > 0; }),
            conductor: normNames(reg.conductor),
            stringEdits: normNames(reg.stringEdits),
            stockBanks: normStockBanks(reg.banks, f.stockBanks)};
  }
  /* registries.banks (the builder's list) with facts.stockBanks (this session's state of each). */
  function normStockBanks(names, states) {
    var byName = {};
    arr(states).forEach(function (s) { s = obj(s) || {}; if (str(s.bank)) byName[str(s.bank)] = s; });
    return normNames(names).map(function (n) {
      var s = byName[n] || {};
      return {bank: n, state: str(s.state) || 'not loaded', ms: num(s.ms), result: num(s.result)};
    });
  }
  function normBorrows(v) {
    v = obj(v) || {};
    var paths = normNames(v.paths);
    return {count: Math.max(num(v.count), paths.length), paths: paths};
  }
  function normSame(v) {
    v = obj(v);
    return v && str(v.name) && num(v.count) > 0 ? {name: str(v.name), folder: str(v.folder), count: num(v.count)} : null;
  }
  function normMisses(v) {
    return (Array.isArray(v) ? v : []).map(function (m) {
      m = obj(m) || {};
      return {file: str(m.file), request: str(m.request), fix: str(m.fix)};
    }).filter(function (m) { return m.file; });
  }
  /* A mod's map rules (docs/authoring.md, "Map rules"): the default rule "map" and each rules/<id>/ rule, with its name
     and description; on, in a map's entry, when the open map turns it on. */
  function normRules(v) {
    return arr(v).map(function (r) {
      r = obj(r) || {};
      return {root: str(r.root), name: str(r.name), description: str(r.description), on: bool(r.on)};
    }).filter(function (r) { return r.root === 'map' || /^rule\/[a-z0-9][a-z0-9-]*$/.test(r.root); });
  }
  /* The name a rule shows: its own, else the default rule's words, else its id. */
  function ruleTitle(r) {
    if (r.name) return r.name;
    return r.root === 'map' ? 'Changes for the whole map' : r.root.slice(5);
  }
  function normMod(b) {
    b = b && typeof b === 'object' ? b : {};
    var state = has(STATES, b.state) ? b.state : 'attention';
    return {key: str(b.key), salt: str(b.salt), name: str(b.name), author: str(b.author),
            size: num(b.size), files: num(b.files), state: state, cause: str(b.cause),
            editorRows: num(b.editorRows), modules: num(b.modules), folder: str(b.folder),
            /* the organizing folder it sits in under mods\ ("" at the top, and for a map's mods) */
            group: str(b.group),
            description: str(b.description), cvars: normCvars(b.requirements), commands: normCommands(b.requirements),
            editorRowNames: normNames(b.editorRowNames),
            publishedMaps: b.publishedMaps === undefined || b.publishedMaps === null ? -1 : num(b.publishedMaps),
            facts: normFacts(b.facts), borrows: normBorrows(b.borrows), sameFilesAs: normSame(b.sameFilesAs),
            rules: normRules(b.rules),
            /* the builder's warnings in plain words; a warning is not attention */
            warnings: normNames(b.warnings),
            scripts: normScripts(b.scripts), scriptRun: normRun(b.scriptRun),
            /* what the game read of it in Play that nothing the map places reaches, each with its fix */
            closureMisses: normMisses(b.closureMisses),
            /* its sound banks whose new bytes the game hears only after a restart */
            restartBanks: normNames(b.restartBanks)};
  }
  /* The block's "scripts" member: null for a mod without scripts. */
  function normScripts(v) {
    v = obj(v);
    if (!v) return null;
    return {files: num(v.files),
            entities: arr(v.entities).map(function (e) { e = obj(e) || {}; return {name: str(e.name), events: normNames(e.events)}; })
              .filter(function (e) { return e.name.length > 0; }),
            inputs: normNames(v.inputs), outputs: normNames(v.outputs), dynamic: num(v.dynamic), node: bool(v.node)};
  }
  var RUN_STATES = {none: 1, running: 1, stopped: 1, ended: 1, waiting: 1};
  /* A mod's scripts in the current or last Play: null when no Play has run them. */
  function normRun(v) {
    v = obj(v);
    if (!v) return null;
    return {status: has(RUN_STATES, v.status) ? str(v.status) : 'none', stop: str(v.stop), lines: num(v.lines)};
  }
  function title(b) { return b.name || b.folder || b.key; }
  function cmp(x, y) { return x < y ? -1 : x > y ? 1 : 0; }
  /* The list's one order inside a group: the display name without case, then the folder. */
  function compareMods(a, b) {
    return cmp(title(a).toLowerCase(), title(b).toLowerCase()) || cmp(a.key, b.key);
  }

  /* The host's payload as the tab uses it. error is set for an unusable payload. */
  function normalize(payload) {
    if (!payload || typeof payload !== 'object' || Array.isArray(payload))
      return {ok: false, error: 'The mods list is unavailable.', mods: [], root: '', gen: 0, v: 0, map: null};
    var mods = arr(payload.mods).map(normMod);
    mods.sort(compareMods);
    return {ok: true, error: payload.storeReadable === false ? 'The mods folder cannot be read.' : '',
            root: str(payload.root), gen: num(payload.gen), v: num(payload.v), mods: mods,
            map: normMap(payload.map)};
  }

  /* The open map (the document's map object). null: no map object at all; open false: no map is
     open (entities -1). Absent fields stay null and are left out of the modal. */
  function normRef(r) { r = obj(r) || {}; return {kind: str(r.kind), name: str(r.name)}; }
  function normRefs(v) { return arr(v).map(normRef).filter(function (r) { return has(REF_KINDS, r.kind); }); }
  function normMapMod(m) {
    m = obj(m) || {};
    var names = normNames(m.placedEntities);
    return {key: str(m.key), salt: str(m.salt), name: str(m.name), state: str(m.state) || 'missing',
            placedEntities: names, placedCount: Math.max(num(m.placedCount), names.length),
            references: normRefs(m.references), size: num(m.size), usesMap: bool(m.usesMap),
            nothingPlaced: bool(m.nothingPlaced), update: str(m.update),
            /* the objects of it the map places, as the Toybox names them; placed modules; written with units */
            objects: normNames(m.objects), placedModules: num(m.placedModules), pinned: bool(m.pinned),
            viaNeeds: bool(m.viaNeeds), rules: normRules(m.rules)};
  }
  /* What two mods of a map cannot both have, by kind: its badge, what the row names, and the badge's hover. */
  var CLASH_KINDS = {
    decl: {badge: 'Field', title: 'These mods set this field of a game file to different values.'},
    binary: {badge: 'File', title: 'These mods replace this game file with different files.'},
    cvar: {badge: 'Console setting', title: 'These mods ask for different values of this console setting.'},
    hook: {badge: 'Script', title: 'These mods each have a script that answers this, and only one can answer.'}
  };
  function normClash(c) {
    c = obj(c) || {};
    var kind = has(CLASH_KINDS, str(c.kind)) ? str(c.kind) : 'decl';
    return {slot: str(c.slot), kind: kind, what: str(c.what), chosen: str(c.chosen), serving: str(c.serving),
            providers: arr(c.providers).map(function (p) {
              p = obj(p) || {};
              return {id: str(p.id), name: str(p.name) || 'a mod', value: str(p.value)};
            }).filter(function (p) { return p.id.length > 0; })};
  }
  /* The row's name: the field in its game file, the game file, the console setting, the script call. */
  function clashText(c) {
    if (c.kind === 'binary') return c.what || c.slot;
    if (c.kind === 'cvar') return c.what || c.slot;
    if (c.kind === 'hook') return 'on.' + (c.what || c.slot);
    return slotText(c.slot);
  }
  /* A mod as a choice: its name, with the value it asks for a console setting. */
  function clashOption(c, p) { return c.kind === 'cvar' && p.value ? p.name + ' (' + p.value + ')' : p.name; }
  /* What a map uses of Snapmap+ itself, as the product's entry words it. */
  var USE_TEXTS = {
    'module-sizes': 'a module resized past its stock size',
    'navigation': 'a Blocking Box marked for AI navigation',
    'direct-actors': 'an actor placed directly',
    'stock-content': "DOOM campaign content SnapMap does not offer"
  };
  /* The map's audience: SnapMap when it has no mod and uses no Snapmap+ feature, else Snapmap+ (search tag, notice). */
  function audienceText(m) {
    if (m.audience !== 'snapmapplus') {
      return {head: 'Plays in SnapMap',
              line: 'It uses no mod and no Snapmap+ feature, so players without Snapmap+ can play it. Publishing leaves its description and tags as you wrote them.'};
    }
    var why = m.uses.map(function (w) { return USE_TEXTS[w] || w; });
    var parts = [];
    if (m.mods && m.mods.length) parts.push(m.mods.length === 1 ? 'a mod' : m.mods.length + ' mods');
    parts = parts.concat(why);
    var reason = parts.length ? 'It uses ' + (parts.length > 1 ? parts.slice(0, -1).join(', ') + ' and ' + parts[parts.length - 1] : parts[0]) + '. ' : '';
    return {head: 'Needs Snapmap+',
            line: reason + 'Publishing gives it the mods search tag, and its description begins with this line' +
                  (m.noticeRoom > 0 ? ', followed by the first ' + m.noticeRoom + ' characters of yours:' : ':')};
  }
  function normMap(m) {
    m = obj(m);
    if (!m) return null;
    var open = m.entities !== -1 || !!m.name;
    var pub = obj(m.published), up = obj(m.uploaded);
    return {open: open, name: str(m.name), saved: num(m.saved), entities: num(m.entities),
            published: pub ? {state: str(pub.state), at: num(pub.at)} : null,
            uploaded: up ? {claimed: bool(up.claimed), at: num(up.at)} : null,
            mods: Array.isArray(m.mods) ? m.mods.map(normMapMod) : null,
            vanilla: typeof m.vanilla === 'boolean' ? m.vanilla : null,
            audience: str(m.audience), uses: arr(m.uses).map(str).filter(Boolean), notice: str(m.notice),
            noticeRoom: num(m.noticeRoom),
            clashes: arr(m.registryClashes).map(normClash).filter(function (c) { return c.slot && c.providers.length > 1; })};
  }
  /* A dry run's consequence list (mapRemoveModPreview, uninstallPreview). */
  function normPreview(v) {
    v = obj(v);
    if (!v) return null;
    var mp = obj(v.map), ins = obj(v.install), names = mp ? normNames(mp.entities) : [];
    return {action: str(v.action), key: str(v.key), name: str(v.name),
            map: mp ? {name: str(mp.name), entities: names, entityCount: Math.max(num(mp.entityCount), names.length),
                       references: normRefs(mp.references), manifestRow: bool(mp.manifestRow), usesMap: bool(mp.usesMap),
                       tagRemoved: bool(mp.tagRemoved), vanillaAfter: bool(mp.vanillaAfter), published: bool(mp.published)} : null,
            /* Uninstall moves the folder to the Recycle Bin; savedMaps is -1 when the saves could not be read. */
            install: ins ? {folder: str(ins.folder), disposition: 'recycle',
                            savedMaps: ins.savedMaps === undefined || ins.savedMaps === null ? -1 : num(ins.savedMaps),
                            undoCleared: bool(ins.undoCleared),
                            /* another folder of the mod that stays installed: maps open with it */
                            keptBuild: str(ins.keptBuild)} : null,
            /* uninstallPreview only: the Toybox rows uninstalling takes out of the editor */
            editorRows: normNames(v.editorRows)};
  }
  function mapModStatus(r) {
    var tone = MAP_STATES[r.state] || 'warn';
    var cause = tone === 'ok' ? STATUS.ok.label : (MAP_CAUSES[r.state] || MAP_CAUSES.skipped);
    return {tone: tone, icon: STATUS[tone].icon, label: STATUS[tone].label, cause: cause};
  }
  /* ---- a mod and the open map (docs/webview-ui.md, "A mod and the open map"): one state, said with the same words
     and glyph everywhere. It is read from the document's map.mods (the rows the open map's save would write) and
     matched to a mod by its namespace, so every folder of the mod shows the map's use of it. */
  var MAP_STATE = {
    noMap: 'No map open',
    out: 'Not in this map',
    editorOnly: 'Not used by maps',
    inPrefix: 'In this map: '
  };
  var MAP_LINES = {
    placeNoMap: 'Open a map in the editor, then place its objects from the Toybox.',
    wholeNoMap: 'Open a map in the editor to use it in the whole map.',
    place: 'Place its objects from the Toybox; the map then carries their pieces.',
    whole: 'It has nothing to place, so a map uses it as a whole.',
    editorOnly: "It changes only this computer's editor; a map never carries it.",
    carriesObjects: "The map carries these objects' pieces.",
    carriesMap: 'The map carries what the mod changes in the whole map.',
    carriesNeeded: 'The map carries the pieces those objects need; it goes when they go.',
    published: 'The map holds its own published copy of this mod.'
  };
  var USE_TEXT = 'Use in this map', REMOVE_TEXT = 'Remove from map';
  function sameId(a, b) { return !!a && !!b && a.toLowerCase() === b.toLowerCase(); }
  /* The map's entry of a mod: by its namespace, else by its folder. */
  function mapEntry(map, b) {
    var list = map && map.open && map.mods ? map.mods : [], i;
    for (i = 0; b && i < list.length; i++) if (sameId(list[i].salt, b.salt)) return list[i];
    for (i = 0; b && i < list.length; i++) if (list[i].key && list[i].key === b.key) return list[i];
    return null;
  }
  /* What an author can place of it: its Toybox rows, its modules, or demons it lists for SnapMap's encounters. */
  function placeable(b) {
    return !!b && (b.editorRows > 0 || b.modules > 0 || !!(b.facts && b.facts.conductor.length));
  }
  /* "2 objects placed (Tyrant and Arachnotron)": the objects the map places of the mod. */
  function objectsText(e) {
    var names = e.objects.slice(0, 3), n = e.objects.length || e.placedCount + e.placedModules;
    var more = e.objects.length > 3 ? e.objects.length - 3 : 0;
    if (more) names.push(more + ' more');
    return plural(n, 'object') + ' placed' + (names.length ? ' (' + joinWords(names) + ')' : '');
  }
  function placedObjects(e) { return e.objects.length || e.placedCount || e.placedModules; }
  function activeRules(e) { return (e && e.rules ? e.rules : []).filter(function (r) { return r.on; }); }
  /* What the map uses of the mod, as a phrase after "In this map: " (and, capitalised, in the This map window). */
  function usesText(e) {
    var named = activeRules(e).filter(function (r) { return r.root !== 'map'; });
    if (e.usesMap) return placedObjects(e) ? 'the whole map uses it, and ' + objectsText(e) : 'the whole map uses it';
    if (named.length) {
      var rtext = plural(named.length, 'map rule') + ' on';
      return placedObjects(e) ? objectsText(e) + ', and ' + rtext : rtext;
    }
    if (placedObjects(e)) return objectsText(e);
    return 'needed by other objects in the map';
  }
  function capital(s) { return s ? s.charAt(0).toUpperCase() + s.slice(1) : s; }
  /* The one state of a mod and the open map: {state, head, line, action ('use', 'remove' or ''), entry, glyph}. */
  function mapState(map, b) {
    var e, out, hasRules;
    if (b && b.facts && b.facts.editorOnly)
      return {state: 'editorOnly', head: MAP_STATE.editorOnly, line: MAP_LINES.editorOnly, action: '', entry: null};
    if (!map || !map.open)
      return {state: 'noMap', head: MAP_STATE.noMap, line: placeable(b) ? MAP_LINES.placeNoMap : MAP_LINES.wholeNoMap,
              action: '', entry: null};
    e = mapEntry(map, b);
    if (!e) {
      out = {state: 'out', head: MAP_STATE.out, action: '', entry: null};
      if (placeable(b)) out.line = MAP_LINES.place;
      else { out.line = MAP_LINES.whole; out.action = 'use'; }
      return out;
    }
    hasRules = e.usesMap || activeRules(e).length > 0;
    return {state: hasRules ? 'map' : placedObjects(e) ? 'objects' : 'needed', head: MAP_STATE.inPrefix + usesText(e),
            line: hasRules ? MAP_LINES.carriesMap : placedObjects(e) ? MAP_LINES.carriesObjects : MAP_LINES.carriesNeeded,
            action: hasRules || placedObjects(e) ? 'remove' : '', entry: e};
  }
  function inMapState(s) { return s.state === 'map' || s.state === 'objects' || s.state === 'needed'; }
  function refText(r) { return REF_KINDS[r.kind] + ': ' + r.name; }
  /* The content answer: the storage line and one row per kept map's mod ({text, token}); "rows" runs parallel to
     "lines", "" naming the storage line, a token the map mod Add to my mods copies. */
  function normContent(d) {
    d = obj(d) || {};
    var lines = arr(d.lines).map(str), rows = arr(d.rows), out = {storage: str(d.storage), rows: [], known: true}, i;
    for (i = 0; i < lines.length; i++) {
      if (!lines[i]) continue;
      if (rows[i] === null || str(rows[i])) out.rows.push({text: lines[i], token: str(rows[i])});
      else if (!out.storage) out.storage = lines[i];
    }
    return out;
  }
  /* One content line the backend wrote, "A map you kept|played: NAME, N objects, SIZE[ (SHARED of it shared with other maps)].[ NOTE]",
     taken apart for the content view; null when it is not that shape. NAME may hold commas: the match anchors from the right. */
  var CONTENT_LINE = /^A map you (kept|played): (.+), (\d+) objects?, (\d[\d.,]* ?[A-Za-z]+)(?: \((\d[\d.,]* ?[A-Za-z]+) of it shared with other maps\))?\.(?: (.+))?$/;
  function parseContentLine(text) {
    var m = CONTENT_LINE.exec(str(text));
    if (!m) return null;
    return {kind: m[1], name: m[2], objects: parseInt(m[3], 10), size: m[4], shared: m[5] || '', note: m[6] || ''};
  }
  /* The storage line, "Map content: SIZE for N map(s)."; null when it is not that shape. */
  function parseStorageLine(text) {
    var m = /^Map content: (\d[\d.,]* ?[A-Za-z]+) for (\d+) maps?\.$/.exec(str(text));
    return m ? {size: m[1], maps: parseInt(m[2], 10)} : null;
  }
  /* The consequence lines of a dry run, in the order the confirmation lists them. Each line is
     {text, list?} where list is the names behind a count. */
  function consequenceLines(pv) {
    var out = [];
    if (pv.map) {
      var m = pv.map, where = m.name ? ' from ' + m.name : '';
      if (m.entityCount > 0) out.push({text: 'Deletes ' + plural(m.entityCount, 'placed entity', 'placed entities') + where + '.', list: m.entities});
      if (m.references.length) out.push({text: 'Severs ' + plural(m.references.length, 'wire or timeline reference') + ' to those entities.',
                                         list: m.references.map(refText)});
      if (m.manifestRow) out.push({text: m.usesMap ? "Removes the mod from the map's list of mods; the whole map used it."
                                                    : "Removes the mod's row from the map's list of mods."});
      if (m.vanillaAfter) out.push({text: 'The map then needs no mods and plays without Snapmap+.'});
      if (m.published) out.push({text: "The map's content in the mod store is unaffected until you publish the map again."});
    }
    if (pv.action === 'uninstall' && pv.editorRows.length)
      out.push({text: 'Removes ' + plural(pv.editorRows.length, 'Toybox row') + ' from the editor (' + pv.editorRows.join(', ') + ').'});
    if (pv.install) {
      out.push({text: 'Moves its folder, ' + pv.install.folder + ', to the Windows Recycle Bin.'});
      if (pv.install.keptBuild)
        out.push({text: 'Another folder of this mod, ' + pv.install.keptBuild + ', stays installed; maps that use the mod open with it.'});
      else if (pv.install.savedMaps > 0) out.push({text: savedMapsText(pv.install.savedMaps)});
    }
    return out;
  }

  function formatSize(bytes) {
    var n = num(bytes);
    if (n < 1024) return n + ' B';
    if (n < 1024 * 1024) return (n / 1024).toFixed(n < 10240 ? 1 : 0) + ' KB';
    if (n < 1024 * 1024 * 1024) return (n / 1048576).toFixed(n < 10485760 ? 1 : 0) + ' MB';
    return (n / 1073741824).toFixed(1) + ' GB';
  }
  function plural(n, one, many) { return n + ' ' + (n === 1 ? one : (many || one + 's')); }
  function pad2(n) { return (n < 10 ? '0' : '') + n; }
  /* Local "YYYY-MM-DD HH:MM" from Unix seconds; '' when unknown. */
  function formatDate(sec) {
    var s = num(sec);
    if (s <= 0) return '';
    var d = new Date(s * 1000);
    return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' + pad2(d.getHours()) + ':' + pad2(d.getMinutes());
  }
  /* The row's second line: the size, and whether the mod runs scripts. */
  function subText(b) {
    return formatSize(b.size) + (b.scripts ? ', runs scripts' : '');
  }

  /* One of the two states, its one-line cause (the icon's hover title) and the details sentence; a ready mod whose
     script stopped shows the stop line as its state until the next Play, and is not attention. */
  function statusInfo(b) {
    if (b.state !== 'ready') {
      var cause = b.cause || UNUSABLE_TEXT;
      return {tone: 'warn', icon: STATUS.warn.icon, label: STATUS.warn.label, cause: cause, sentence: cause};
    }
    if (b.scriptRun && b.scriptRun.status === 'stopped' && b.scriptRun.stop)
      return {tone: SCRIPT_STOP.tone, icon: SCRIPT_STOP.icon, label: SCRIPT_STOP.label, cause: b.scriptRun.stop, sentence: b.scriptRun.stop};
    return {tone: 'ok', icon: STATUS.ok.icon, label: STATUS.ok.label, cause: READY_TEXT, sentence: READY_TEXT};
  }
  function needsAttention(b) { return statusInfo(b).tone === 'warn'; }

  function filterMods(mods, query) {
    var q = str(query).trim().toLowerCase();
    if (!q) return mods.slice();
    return mods.filter(function (b) { return (b.name + '\n' + b.folder + '\n' + b.group).toLowerCase().indexOf(q) !== -1; });
  }

  /* A name as the page shows it: without the mod's own namespace (mods/<salt>/), which only the
     Files view's paths show. */
  function bareName(text, salt) {
    var t = str(text);
    if (!salt) return t;
    var at = t.toLowerCase().indexOf('mods/' + salt.toLowerCase() + '/');
    return at < 0 ? t : t.slice(0, at) + t.slice(at + salt.length + 6);
  }

  /* What the edits of one game file do, each part with its kind: 'set' (fields set, entries added
     or replaced) or 'removed' (fields or entries removed). */
  function editParts(e) {
    var parts = [];
    if (e.set) parts.push({text: plural(e.set, 'field set', 'fields set'), kind: 'set'});
    if (e.remove) parts.push({text: plural(e.remove, 'field removed', 'fields removed'), kind: 'removed'});
    if (e.list) parts.push({text: plural(e.list, 'list entry', 'list entries') + ' added', kind: 'set'});
    if (e.keyed) parts.push({text: plural(e.keyed, 'named entry', 'named entries') + ' added or replaced', kind: 'set'});
    if (e.bag) parts.push({text: plural(e.bag, 'entry', 'entries') + ' added', kind: 'set'});
    if (e.drop) parts.push({text: plural(e.drop, 'entry', 'entries') + ' removed', kind: 'removed'});
    return parts;
  }
  function editFile(e) { return e.file.replace(/^generated\/decls\//, '').replace(/\.decl$/, ''); }
  var NO_EDIT_TEXT = 'no change from the game\'s text';
  /* One edited game file: its name and what the edits do. */
  function editLine(e) {
    var parts = editParts(e);
    return editFile(e) + ': ' + (parts.length ? parts.map(function (p) { return p.text; }).join(', ') : NO_EDIT_TEXT);
  }

  /* Colour in the details pane (docs/webview-ui.md): the Decl Text editor's token hues, each kind with a hover
     title. A path splits into its folder (dimmed), the mod's namespace mods/<key>/ and its file name; a path
     without that namespace is the game's. */
  var PATH_TITLES = {own: 'the mod\'s own file', edit: 'a game file this mod edits', replace: 'a game file this mod replaces',
                     borrow: 'a game file this mod reads from your install'};
  function ownSpan(path, keys) {
    var p = '/' + str(path);
    for (var i = 0; i < keys.length; i++) {
      if (!keys[i]) continue;
      var at = p.indexOf('/mods/' + keys[i] + '/');
      if (at >= 0) return {at: at, len: keys[i].length + 6};
    }
    return null;
  }
  /* [{text, cls}] for one path: cls is 'mk-dir', 'mk-own', 'mk-game' or '' (the text colour). */
  function pathParts(path, keys) {
    path = str(path);
    var out = [], own = ownSpan(path, arr(keys));
    function push(text, cls) { if (text) out.push({text: text, cls: cls}); }
    var rest = own ? path.slice(own.at + own.len) : path, cut = rest.lastIndexOf('/') + 1;
    if (own) { push(path.slice(0, own.at), 'mk-dir'); push(path.substr(own.at, own.len), 'mk-own'); }
    push(rest.slice(0, cut), 'mk-dir');
    push(rest.slice(cut), own ? '' : 'mk-game');
    return out;
  }
  function modKeys(b) { return [b.salt]; }
  function pathKind(path, b) {
    if (ownSpan(path, modKeys(b))) return 'own';
    var edited = b.facts && b.facts.edits.some(function (e) { return e.file === path; });
    return edited ? 'edit' : 'replace';
  }
  /* A mod folder's path under mods\ for Open in Explorer: the row's key. */
  function folderArg(b) { return b.key; }
  /* A console value as the editor shows it: a number in the number hue, anything else a string. */
  function valueClass(v) { return /^-?\d+(\.\d+)?$/.test(str(v).trim()) ? 'mk-num' : 'mk-str'; }

  /* What the mod changes in the game, as {text, list?, kind?, items?} lines in the details pane's order: edited
     game files, changed texts, replaced files, listed encounters, loaded sound banks and editor tweaks. */
  function changeLines(b) {
    var f = b.facts, out = [];
    if (!f) return out;
    if (f.edits.length) {
      out.push({text: 'Edits ' + plural(f.edits.length, 'game file') + '; a map that uses this mod gets the game\'s text with these edits.',
                list: f.edits.map(editLine), kind: 'edits', items: f.edits});
    }
    /* A strings key the game or Snapmap+ defines changes that text where the mod's edits apply. */
    if (f.stringEdits.length) {
      out.push({text: 'Changes the text of ' + plural(f.stringEdits.length, 'game string') + (f.editorOnly || f.editor
                  ? ' in your editor.' : ' in a map that uses it.'),
                list: f.stringEdits.map(function (k) { return '#str_' + k; }), kind: 'strings'});
    }
    /* An edited copy is an edit, never a replacement. */
    var other = f.replacements.filter(function (r) { return !r.edits; });
    if (other.length || f.replaces > 0) {
      out.push({text: 'Replaces ' + plural(Math.max(other.length, f.replaces), 'game file') + ' for the maps that use it.',
                list: other.map(function (r) { return r.path; }), kind: 'replaces'});
    }
    if (f.conductor.length) {
      out.push({text: 'Adds ' + plural(f.conductor.length, 'encounter') + ' to the encounter list of a map that uses it.',
                list: f.conductor.map(function (c) { return bareName(c, b.salt); }), kind: 'encounters',
                items: f.conductor.map(function (c) { return bareName(c, b.salt); })});
    }
    if (f.stockBanks.length) {
      out.push({text: "Loads the game's " + f.stockBanks.map(function (s) { return s.bank; }).join(', ') +
                ' sounds, which SnapMap leaves out, for a map that uses it.',
                list: f.stockBanks.map(function (s) {
                  return s.bank + ': ' + (s.state === 'loaded' && s.ms ? 'loaded (' + s.ms + ' ms)' :
                                          s.state === 'failed' ? 'did not load; restart DOOM and try again' : s.state);
                }), kind: 'banks', items: f.stockBanks});
    }
    if (f.editor) out.push({text: 'Tweaks ' + plural(f.editor, 'editor file') + ' on this computer only: ' + EDITOR_TWEAKS_TEXT + '.',
                            list: f.editorTweaks});
    return out;
  }

  function actionMessage(action, arg) {
    if (ACTIONS.indexOf(action) < 0) return null;
    var m = {cmd: 'modsAction', action: action};
    if (arg !== undefined && arg !== null && arg !== '') m.arg = str(arg);
    return m;
  }

  /* ---- the Files view: the backend's modFiles answer as the modal uses it */
  function normFile(f) {
    f = obj(f) || {};
    var cls = typeof f['class'] === 'string' && has(FILE_CLASSES, f['class']) ? f['class'] : '';
    /* the mod's own .lua is one of its scripts (the builder files them as new files) */
    if (cls === 'add' && isScript(f.path)) cls = 'script';
    var where = str(f.container), why = obj(f.why);
    return {path: str(f.path).replace(/\\/g, '/'), size: num(f.size), text: f.kind === 'text', cls: cls, game: bool(f.game),
            container: has(FILE_SOURCES, where) ? where : '', inFolder: f.inFolder !== false, cause: str(f.cause),
            /* what a map must place for the file to travel with it, and the files that lead to it */
            why: why ? {root: str(why.root), roots: num(why.roots),
                        via: arr(why.via).map(function (p) { return str(p).replace(/\\/g, '/'); }).filter(function (p) { return p.length > 0; })} : null};
  }
  function normFiles(d) {
    d = obj(d) || {};
    var files = arr(d.files).map(normFile).filter(function (f) { return f.path.length > 0; });
    files.sort(function (a, b) { return cmp(a.path.toLowerCase(), b.path.toLowerCase()); });
    return {key: str(d.key), name: str(d.name), cause: str(d.cause), files: files};
  }
  /* "Why included": the one sentence for a file's reason, and the chain of files that leads to it. A file nothing
     reaches says how to fix that, in the words the closure-miss line uses. */
  function whyIncluded(f) {
    var w = f.why;
    if (!w) return null;
    var name = f.path.replace(/\.[^./]*$/, '');
    if (!w.root) {
      return {text: 'Nothing a map places reaches this file, so a published map does not carry it. Name it in the file that uses it, or add uses("' + name + '") to one of the mod\'s scripts.',
              chain: [], missing: true};
    }
    var more = w.roots > 1 ? ', and with ' + (w.roots - 1) + ' more of the mod\'s objects' : '';
    var text = w.root === 'support' ? "A map gets this file when it places any of the mod's objects."
             : w.root === 'map' ? "A map gets this file when it turns on the mod's changes for the whole map."
             : w.root.indexOf('rule/') === 0 ? 'A map gets this file when it turns on the rule ' + w.root.slice(5) + '.'
             : 'A map gets this file when it places ' + w.root + more + '.';
    return {text: text, chain: w.via.concat([f.path]), missing: false};
  }
  function fileLeaf(path) { var s = str(path); return s.slice(s.lastIndexOf('/') + 1); }
  /* A game file the mod carries unchanged: read-only, shown muted with the game glyph. */
  /* Keep in step with ui_mods_allowed_open_extension in webview_mods.cpp. */
  var OPEN_FILE_EXTS = {
    '.json': true, '.decl': true, '.lua': true, '.txt': true, '.md': true, '.cfg': true,
    '.png': true, '.jpg': true, '.jpeg': true, '.webp': true, '.tga': true, '.dds': true,
    '.wav': true, '.ogg': true, '.glb': true, '.gltf': true, '.lwo': true, '.bimage': true, '.wem': true
  };
  function canOpenInEditor(path) {
    var p = str(path);
    var slash = p.lastIndexOf('/');
    var nameStart = slash >= 0 ? slash + 1 : 0;
    var dot = p.lastIndexOf('.');
    if (dot <= nameStart || dot + 1 >= p.length) return false;
    return !!OPEN_FILE_EXTS[p.slice(dot).toLowerCase()];
  }
  function gameFile(f) { return f.game && f.cls !== 'edit'; }
  /* The file's phrases under its path: what it is, where a game file comes from, the size of what has no text. */
  function fileMeta(f) {
    var out = [FILE_CLASSES[f.cls]];
    if (f.game) out.push(FILE_SOURCES[f.container]);
    if (!f.text || !f.inFolder) out.push(formatSize(f.size));
    return out;
  }
  function gameTitle(f) {
    return "The game's own file, " + FILE_SOURCES[f.container] + '. The mod does not carry it.';
  }
  /* The folder tree of the files the filter keeps, with file and problem counts; a folder holding only one folder
     shows as one row ("cm/models/x"). */
  function fileTree(files, query) {
    var q = str(query).trim().toLowerCase();
    function dir(name, path) { return {name: name, path: path, dirs: [], files: [], byName: {}, count: 0, attn: 0}; }
    var root = dir('', '');
    files.forEach(function (f) {
      if (q && f.path.toLowerCase().indexOf(q) < 0) return;
      var parts = f.path.split('/'), node = root, i;
      for (i = 0; i < parts.length - 1; i++) {
        var k = parts[i].toLowerCase();
        if (!has(node.byName, k)) {
          node.byName[k] = dir(parts[i], (node.path ? node.path + '/' : '') + parts[i]);
          node.dirs.push(node.byName[k]);
        }
        node = node.byName[k];
      }
      node.files.push(f);
    });
    function finish(n) {
      n.dirs.forEach(finish);
      n.dirs.sort(function (a, b) { return cmp(a.name.toLowerCase(), b.name.toLowerCase()); });
      n.files.sort(function (a, b) { return cmp(fileLeaf(a.path).toLowerCase(), fileLeaf(b.path).toLowerCase()); });
      n.count = n.files.length;
      n.attn = n.files.filter(function (f) { return !!f.cause; }).length;
      n.dirs.forEach(function (d) { n.count += d.count; n.attn += d.attn; });
      /* A folder above mods/ (a decl type, cooked/model) keeps its own row: it says what the files are. */
      n.dirs = n.dirs.map(function (d) {
        while (!d.files.length && d.dirs.length === 1 && !/^mods(\/|$)/i.test(d.dirs[0].name)) {
          var c = d.dirs[0];
          c.name = d.name + '/' + c.name;
          d = c;
        }
        return d;
      });
    }
    finish(root);
    return root;
  }

  /* env: {document, byId(id), post(message), toast(text, kind), tokens(text)?}.
     tokens returns the decl language's tokens for the Files view's highlighting; menu shows the page's context
     menu. Which organizing folders are closed lasts for the session only. */
  function create(env) {
    var doc = env.document, byId = env.byId;
    var model = normalize(null), loaded = false, waiting = false, busy = '', quiet = false, selectedKey = '';
    var windowVisible = true, related = false, watching = false, needsPaint = false;
    var view = [], filter = '', attnOnly = false, lastError = '', rowNodes = {}, closedGroups = {};
    /* The Files modal: the mod it shows, the last modFiles answer, the selected file and its text,
       the filter, the folders opened or closed by hand, and the file and hint a new mod opens on. */
    var fm = {open: false, key: '', data: null, loading: false, error: '', sel: '', text: null, asked: '', filter: '',
              dirs: {}, want: '', hint: '', opener: null, openerId: '', closeBtn: null, list: null, pane: null, visible: [],
              titleNode: null, stateNode: null, selNode: null};
    /* Map content on disk: the backend's content answer (the storage line and one line per map), and
       whether the next answer is the result of the Remove button. */
    var content = {storage: '', rows: [], known: false}, contentSweep = false, contentDue = false, contentLoading = false, contentError = '';
    var reveal = '';   /* a mod the last action made or installed: its organizing folder opens */
    /* The map modal: open, which page ('list' or 'confirm'), the dry run the confirmation shows,
       what opened the confirmation ('map' or 'uninstall') and the element focus returns to. */
    var modal = {open: false, page: 'list', preview: null, from: 'map', opener: null}, modalButtons = [];

    function el(tag, cls, text) {
      var n = doc.createElement(tag);
      if (cls) n.className = cls;
      if (text !== undefined && text !== null) n.textContent = str(text);
      return n;
    }
    function icon(name) {
      var ns = 'http://www.w3.org/2000/svg';
      var svg = doc.createElementNS ? doc.createElementNS(ns, 'svg') : doc.createElement('svg');
      var use = doc.createElementNS ? doc.createElementNS(ns, 'use') : doc.createElement('use');
      svg.setAttribute('class', 'ui-icon');
      svg.setAttribute('aria-hidden', 'true');
      svg.setAttribute('focusable', 'false');
      use.setAttribute('href', '#icon-' + name);
      svg.appendChild(use);
      return svg;
    }
    function statusIcon(info) {
      var s = el('span', 'mods-status-icon ' + info.tone);
      s.setAttribute('role', 'img');
      s.setAttribute('aria-label', info.label);
      s.setAttribute('data-status', info.tone);
      s.appendChild(icon(info.icon));
      return s;
    }
    function clear(n) { while (n && n.firstChild) n.removeChild(n.firstChild); }
    function mark(box, text, cls, tip) {
      var s = el('span', cls, text);
      if (tip) s.title = tip;
      box.appendChild(s);
      return s;
    }
    function markPath(box, path, keys, noGame) {
      pathParts(path, keys).forEach(function (p) { mark(box, p.text, noGame && p.cls === 'mk-game' ? '' : p.cls); });
    }
    /* One path line in the details pane; the line's hover names its kind. */
    function pathLine(path, b, kind) {
      var d = el('div', 'mods-path');
      d.title = PATH_TITLES[kind || pathKind(path, b)];
      markPath(d, path, modKeys(b));
      return d;
    }
    /* One entry of a fact's list, coloured by the fact's kind. */
    function factItem(l, i, b) {
      var item = l.items ? l.items[i] : null, d;
      if (l.kind === 'replaces') return pathLine(l.list[i], b, 'replace');
      if (l.kind === 'edits') {
        d = el('div', 'mods-path');
        var name = d.appendChild(el('span', ''));
        name.title = PATH_TITLES.edit;
        markPath(name, editFile(item), []);
        mark(d, ': ', '');
        var parts = editParts(item);
        if (!parts.length) mark(d, NO_EDIT_TEXT, '');
        parts.forEach(function (p, j) {
          if (j) mark(d, ', ', '');
          if (p.kind === 'set') mark(d, p.text, 'mk-set', 'what this mod sets or adds in the game\'s text');
          else mark(d, p.text, 'mk-removed', 'what this mod removes from the game\'s text');
        });
        return d;
      }
      if (l.kind === 'encounters') {
        d = el('div', 'mods-path');
        d.title = 'an encounter this mod adds';
        mark(d, 'encounter ', '');
        mark(d, item, 'mk-str');
        return d;
      }
      if (l.kind === 'banks') {
        d = el('div', 'mods-path');
        mark(d, item.bank, 'mk-game', 'a game sound bank, read from your install');
        mark(d, l.list[i].slice(item.bank.length), '');
        return d;
      }
      return el('div', '', l.list[i]);
    }

    function setStatus(text, tone) {
      var s = byId('modsStatus');
      if (!s) return;
      s.textContent = str(text);
      s.className = 'mods-status' + (tone ? ' ' + tone : '');
    }
    /* Install and Refresh build off the game's thread for as long as it takes; the host
       says when the game takes the change (modsProgress, phase "game"). */
    var GAME_PHASE_TEXT = 'Bringing the change into the game...';
    var BUSY_TEXT = {install: 'Installing and building...', rescan: 'Reading your mods and building what changed...',
                     mapRemoveModPreview: 'Reading what removing it changes...', uninstallPreview: 'Reading what uninstalling it changes...',
                     mapRemoveMod: 'Removing the mod from the map...', uninstall: 'Uninstalling...',
                     mapAddMod: 'Adding the mod to the map...', chooseRegistry: 'Saving the choice...',
                     mapUpdate: 'Updating the map to your version...', mapRule: 'Changing the map rule...',
                     addToMine: 'Copying it into your mods...',
                     content: 'Removing the content of maps you only played...'};

    function selectedMod() {
      for (var i = 0; i < model.mods.length; i++) if (model.mods[i].key === selectedKey) return model.mods[i];
      return null;
    }
    function attentionCount() { return model.mods.filter(needsAttention).length; }

    function syncMapMenuItem() {
      var mm = model.map && model.map.open && model.map.mods ? model.map.mods.length : -1;
      var mb = byId('modsMapBtn');
      if (mb) {
        mb.disabled = !loaded;
        mb.title = mm >= 0 ? 'This map: its details and the ' + plural(mm, 'mod') + ' it uses' : 'This map: its details and the mods it uses';
        mb.setAttribute('aria-label', mb.title);
      }
      var mc = byId('modsMapCount');
      if (mc) mc.textContent = '(' + (mm >= 0 ? mm : 0) + ')';
    }
    function workshopBusy() {
      return !!(env.workshop && typeof env.workshop.isBusy === 'function' && env.workshop.isBusy());
    }
    function missingGetLabel(r) {
      var name = str(r && r.name).trim();
      return name ? 'Get ' + name + ' from the Workshop' : 'Get from the Workshop';
    }
    function recoverableMissingMods() {
      if (!loaded || !model.map || !model.map.open || !model.map.mods || !env.workshop) return [];
      return model.map.mods.filter(function (r) {
        return r.state === 'missing' && /^[a-z][a-z0-9]{7}$/.test(r.salt) && !env.workshop.subscribed(r.salt);
      });
    }
    function renderMissingBanner() {
      var box = byId('modsMissingBanner');
      if (!box) return;
      clear(box);
      var missing = recoverableMissingMods();
      if (!missing.length) { box.hidden = true; return; }
      box.hidden = false;
      var wsBusy = workshopBusy();
      missing.forEach(function (r) {
        var rawName = str(r.name).trim();
        var item = el('div', 'st-banner warn mods-missing-item');
        item.setAttribute('data-id', r.salt);
        item.appendChild(icon('triangle-alert'));
        item.appendChild(el('span', 'st-banner-text',
          'This map is missing ' + (rawName ? rawName : 'a mod') + '.'));
        var btn = textButton('btn primary st-btn small mods-missing-get', missingGetLabel(r),
          'Subscribe to ' + (rawName || 'this mod') + '; it downloads in the background and the map uses it at its next load');
        btn.disabled = !!busy || wsBusy;
        btn.addEventListener('click', function () {
          if (env.workshop.subscribe(r.salt, rawName) && typeof env.workshop.open === 'function') {
            env.workshop.open('subscribed', btn);
          }
        });
        item.appendChild(btn);
        box.appendChild(item);
      });
    }
    function renderButtons() {
      var b = selectedMod(), sel = !!b;
      ['modsInstallBtn', 'modsRefreshBtn', 'modsUninstallBtn'].forEach(function (id) {
        var n = byId(id);
        if (n) n.disabled = !!busy || (!sel && id === 'modsUninstallBtn');
      });
      /* Browse files and Publish sit in the details pane's hero card (renderDetail), so they are looked up by id each
         time and may not exist; Files needs only a selection, Publish waits for any running action. */
      var fb = byId('modsFilesBtn');
      if (fb) fb.disabled = !sel;
      var pb = byId('modsPublishBtn');
      if (pb) pb.disabled = !!busy;
      syncMapMenuItem();
      renderMissingBanner();
      renderInMap();
      modalButtons.forEach(function (n) { n.disabled = !!busy || (n.getAttribute('data-ws-action') === '1' && workshopBusy()); });
    }
    /* The open map's entry of a mod, and its one state (mapState, above). */
    function mapUses(b) { return mapEntry(model.map, b); }
    function editorOnly(b) { return !!(b && b.facts && b.facts.editorOnly); }
    function stateOf(b) { return mapState(loaded ? model.map : null, b); }
    /* The details pane's This map block: one calm flat section, no duplicate pill or icon, concise status and right-aligned action. */
    function inMapStatusText(s) {
      var e = s.entry;
      if (!inMapState(s) || !e) return s.head;
      var names = e.objects.slice(0, 3), n = e.objects.length || e.placedCount + e.placedModules;
      var more = e.objects.length > 3 ? e.objects.length - 3 : 0;
      if (more) names.push(more + ' more');
      var objPhrase = plural(n, 'object') + ' placed' + (names.length ? ': ' + names.join(', ') : '');
      var named = activeRules(e).filter(function (r) { return r.root !== 'map'; });
      if (e.usesMap) return placedObjects(e) ? 'The whole map uses it, and ' + objPhrase : 'The whole map uses it';
      if (named.length) {
        var rtext = plural(named.length, 'map rule') + ' on';
        return placedObjects(e) ? objPhrase + ', and ' + rtext : capital(rtext);
      }
      if (placedObjects(e)) return objPhrase;
      return 'Needed by other objects in this map';
    }
    function renderInMap() {
      var box = byId('modsInMap'), b = selectedMod(), s, head, acts, btn, e;
      if (!box) return;
      clear(box);
      if (!b) return;
      s = stateOf(b);
      e = s.entry;
      box.setAttribute('data-state', s.state);
      head = el('div', 'st-section-head');
      head.appendChild(el('div', 'st-section-title mods-section-head', 'This map'));
      if (needsAttention(b) && !inMapState(s)) {
        box.appendChild(head);
        box.appendChild(el('div', 'mods-line muted', 'Fix the issue above before using this mod in a map.'));
        return;
      }
      acts = el('div', 'st-section-actions mods-inmap-actions');
      if (s.action === 'use') {
        btn = el('button', 'btn primary st-btn small', USE_TEXT);
        btn.type = 'button';
        btn.title = USE_TITLE;
        btn.disabled = !!busy;
        btn.addEventListener('click', function () { act('mapAddMod', b.key); });
        acts.appendChild(btn);
      } else if (s.action === 'remove') {
        btn = el('button', 'btn st-btn small ghost danger', REMOVE_TEXT);
        btn.type = 'button';
        btn.title = 'Remove ' + title(b) + ' and everything that uses it from this map';
        btn.disabled = !!busy;
        btn.addEventListener('click', function () {
          if (busy) return;
          modal.from = 'details';
          modal.opener = btn;
          act('mapRemoveModPreview', b.key);
        });
        acts.appendChild(btn);
      }
      if (acts.firstChild) head.appendChild(acts);
      box.appendChild(head);
      var stLine = el('div', 'mods-inmap-status' + (inMapState(s) ? '' : ' muted'), inMapStatusText(s));
      box.appendChild(stLine);
      if (!inMapState(s) && s.line) box.appendChild(el('div', 'mods-line muted', s.line));
      if (e && e.pinned) box.appendChild(el('div', 'mods-line muted', MAP_LINES.published));
      if (e && e.update) {
        var ub = el('div', 'mods-inmap-update');
        ub.appendChild(el('span', 'mods-inmap-update-text', e.update));
        btn = el('button', 'btn st-btn small', 'Update');
        btn.type = 'button';
        btn.title = 'Use the version of ' + title(b) + ' you have installed for every object of it in this map';
        btn.disabled = !!busy;
        btn.addEventListener('click', function () { act('mapUpdate', e.salt); });
        ub.appendChild(btn);
        box.appendChild(ub);
      }
      renderRules(box, b, e);
    }
    /* The mod's map rules in the open map: one switch each with its name and what it does. */
    function renderRules(box, b, e) {
      var rules = b.rules || [], list, open = !!(loaded && model.map && model.map.open);
      if (!rules.length || editorOnly(b)) return;
      var sub = el('div', 'mods-rules-block');
      sub.appendChild(el('div', 'mods-rules-head', 'Map rules'));
      sub.appendChild(el('div', 'mods-line muted', open ? RULES_LINE : RULES_NO_MAP));
      list = el('div', 'mods-rules');
      rules.forEach(function (r) {
        var on = false, row = el('div', 'st-row mods-rule'), sw = el('button', 'mods-switch'), text = el('div', 'st-row-copy mods-rule-text');
        var ctl = el('div', 'st-row-control');
        sw.type = 'button';
        if (e) e.rules.forEach(function (x) { if (x.root === r.root) on = x.on; });
        sw.setAttribute('role', 'switch');
        sw.setAttribute('aria-checked', on ? 'true' : 'false');
        sw.setAttribute('data-root', r.root);
        sw.title = (on ? 'Turn off ' : 'Turn on ') + ruleTitle(r) + ' in this map';
        sw.disabled = !!busy || !open || needsAttention(b);
        sw.addEventListener('click', function () {
          if (busy) return;
          act('mapRule', b.key + '\t' + r.root + '\t' + (on ? '0' : '1'));
        });
        text.appendChild(el('div', 'mods-rule-name st-row-title', ruleTitle(r)));
        if (r.description) text.appendChild(el('div', 'mods-line muted st-row-desc', r.description));
        ctl.appendChild(sw);
        row.appendChild(text);
        row.appendChild(ctl);
        list.appendChild(row);
      });
      sub.appendChild(list);
      box.appendChild(sub);
    }
    function setBusy(action) {
      busy = action || '';
      renderButtons();
      renderContent();
      if (busy) setStatus(BUSY_TEXT[busy] || 'Working...', 'busy');
    }

    /* ---- Map content on disk: "Maps on this computer", with the backend's content answer (the storage line and
       one line per map) and the one action, Remove content of maps you only played. The list holds a single entry
       (CONTENT_KEY); the details pane shows the content. */
    function contentEntry() {
      var on = selectedKey === CONTENT_KEY;
      var area = el('div', 'mods-area mods-content-area mods-content');
      area.setAttribute('data-group', 'area:content');
      area.appendChild(el('div', 'mods-area-head mods-content-head', 'On this computer'));
      var row = el('div', 'mods-row mods-content-entry' + (on ? ' selected' : ''));
      row.setAttribute('role', 'option');
      row.setAttribute('data-key', CONTENT_KEY);
      row.setAttribute('aria-selected', on ? 'true' : 'false');
      row.title = content.storage || 'The content of the maps on this computer';
      var glyph = el('span', 'mods-status-icon content');
      glyph.setAttribute('aria-hidden', 'true');
      glyph.appendChild(icon('hard-drive'));
      row.appendChild(glyph);
      var text = el('div', 'mods-row-text');
      var total = parseStorageLine(content.storage);
      text.appendChild(el('div', 'mods-row-name', 'Maps on this computer'));
      text.appendChild(el('div', 'mods-row-sub', total ? total.size + ', ' + plural(total.maps, 'map') : plural(content.rows.length, 'map mod')));
      row.appendChild(text);
      row.addEventListener('click', function () { select(CONTENT_KEY); });
      rowNodes[CONTENT_KEY] = row;
      area.appendChild(row);
      return area;
    }
    function contentButton(cls, label, tip, small) {
      var b = el('button', 'btn st-btn' + (small ? ' small' : '') + (cls ? ' ' + cls : ''), label);
      b.type = 'button';
      b.title = tip;
      return b;
    }
    /* A kept or played map's mod: flat hairline row, no repeated icons, plain text button. */
    function contentLine(r) {
      var p = parseContentLine(r.text);
      var row = el('div', 'mods-content-line');
      row.setAttribute('role', 'listitem');
      if (p) {
        var body = el('div', 'mods-content-body');
        body.setAttribute('aria-hidden', 'true');
        var top = el('div', 'mods-content-top');
        top.appendChild(el('span', 'mods-content-name', p.name));
        top.appendChild(el('span', 'mods-content-tag', p.kind === 'kept' ? 'Kept' : 'Played'));
        body.appendChild(top);
        var meta = el('div', 'st-dot-meta mods-content-meta');
        meta.appendChild(el('span', '', plural(p.objects, 'object')));
        meta.appendChild(el('span', '', p.size));
        if (p.shared) meta.appendChild(el('span', '', p.shared + ' shared'));
        body.appendChild(meta);
        if (p.note) {
          var missing = /missing/i.test(p.note);
          var note = el('div', 'mods-content-note' + (missing ? ' warn' : ''));
          if (missing) note.appendChild(icon('triangle-alert'));
          note.appendChild(el('span', '', p.note));
          body.appendChild(note);
        }
        row.appendChild(body);
        row.appendChild(el('span', 'mods-content-text mods-content-sr', r.text));
      } else row.appendChild(el('span', 'mods-content-text mods-content-raw', r.text));
      if (r.token) {
        var add = contentButton('mods-content-add', 'Add to my mods', ADD_MINE_TITLE, true);
        add.disabled = !!busy;
        add.addEventListener('click', function () { act('addToMine', r.token); });
        row.appendChild(add);
      }
      return row;
    }
    /* The details pane for CONTENT_KEY: flat top summary + single hairline-divided card list. */
    function renderContentView(box) {
      box.className = 'panel-body pad mods-side mods-insp mods-content-view';
      if (!content.known) { box.appendChild(el('div', 'mods-content-loading', 'Reading the map content...')); return; }
      var total = parseStorageLine(content.storage);
      var played = playedCount();

      var sum = el('section', 'st-section mods-content-summary');
      var hrow = el('div', 'mods-content-headrow');
      hrow.appendChild(el('span', 'mods-content-title', 'Maps on this computer'));
      if (total) hrow.appendChild(el('span', 'mods-content-total', total.size + ' across ' + plural(total.maps, 'map')));
      else if (content.storage) hrow.appendChild(el('span', 'mods-content-total', content.storage));
      sum.appendChild(hrow);
      sum.appendChild(el('p', 'mods-content-intro',
        'Maps you saved or published always stay. Maps you only played can be cleared to free space; playing one again gets their content back.'));
      var bar = el('div', 'mods-content-bar');
      bar.appendChild(el('span', 'mods-content-played', played > 0 ? plural(played, 'played map') : 'No played maps to clear'));
      var rm = contentButton('mods-content-remove', 'Clear played maps',
                             'Maps you kept are not touched; playing one of the others again gets its content back', false);
      rm.disabled = !!busy || contentLoading || played === 0;
      rm.addEventListener('click', function () { sweepContent(); });
      bar.appendChild(rm);
      sum.appendChild(bar);
      box.appendChild(sum);

      var maps = el('section', 'st-section mods-content-maps');
      var mhead = el('div', 'st-section-head');
      mhead.appendChild(el('div', 'st-section-title', 'Mods that maps brought'));
      mhead.appendChild(el('span', 'mods-content-played', String(content.rows.length)));
      maps.appendChild(mhead);
      var mcard = el('div', 'st-card st-plain mods-content-list-card');
      if (content.rows.length) {
        var list = el('div', 'mods-content-lines');
        list.setAttribute('role', 'list');
        content.rows.forEach(function (r) { list.appendChild(contentLine(r)); });
        mcard.appendChild(list);
      } else {
        var empty = el('div', 'empty-state mods-content-empty');
        empty.appendChild(el('p', '', "No maps have brought mods' content yet."));
        mcard.appendChild(empty);
      }
      maps.appendChild(mcard);
      box.appendChild(maps);

      var published = env.workshop ? env.workshop.publishedLines() : [];
      if (published.length) {
        var pub = el('section', 'st-section mods-content-published');
        var phead = el('div', 'st-section-head');
        phead.appendChild(el('div', 'st-section-title', 'Your published maps'));
        pub.appendChild(phead);
        var pcard = el('div', 'st-card st-plain mods-content-list-card');
        var plist = el('div', 'mods-content-lines');
        plist.setAttribute('role', 'list');
        published.forEach(function (line) {
          var row = el('div', 'mods-content-line mods-content-release');
          row.setAttribute('role', 'listitem');
          row.appendChild(el('span', 'mods-content-text', line));
          var again = contentButton('mods-content-add', 'Republish', 'How to publish the map again with the release you have now', true);
          again.addEventListener('click', function () { setStatus(env.workshop.republishText, 'ok'); env.toast(env.workshop.republishText, 'ok'); });
          row.appendChild(again);
          plist.appendChild(row);
        });
        pcard.appendChild(plist);
        pub.appendChild(pcard);
        box.appendChild(pub);
      }
    }
    function renderContent() {
      storageChanged();
      if (!loaded || !content.known) return;
      if (windowVisible && sl.visible) {
        renderList();
        if (selectedKey === CONTENT_KEY) renderDetail();
      } else needsPaint = true;
    }
    /* The Settings modal's Mods page mirrors the mods folder and the map content: it hears every change here. */
    function storageChanged() { if (env.storageChanged) env.storageChanged(); }
    function playedCount() { return content.rows.filter(function (r) { return /^A map you played\b/.test(r.text); }).length; }
    function storageInfo() {
      return {loaded: loaded, root: model.root, busy: busy, sweeping: busy === 'content',
              content: {known: content.known, loading: contentLoading, storage: content.storage, error: contentError,
                        maps: content.rows.length, played: playedCount()}};
    }
    /* Remove content of maps you only played: the one sweep, wherever it is asked from. */
    function sweepContent() {
      if (contentLoading) return false;
      contentSweep = true;
      if (!act('content', 'removePlayed')) { contentSweep = false; return false; }
      return true;
    }
    /* Read the map content again unless a read or another action is running (the Settings modal asks at open). */
    function refreshStorage() {
      ensureLoaded();
      if (!busy && !contentLoading) { contentLoading = true; contentError = ''; storageChanged(); read('content'); return true; }
      return false;
    }
    function askContent() {
      contentDue = false;
      if (!busy && !contentLoading) { contentLoading = true; contentError = ''; storageChanged(); read('content'); }
    }
    function onContentResult(ok, message, data) {
      var swept = contentSweep;
      contentSweep = false;
      contentLoading = false;
      if (ok) {
        contentError = '';
        content = normContent(data);
      } else {
        contentError = str(message) || 'Could not read the map content.';
      }
      if (swept) {
        setBusy('');
        setStatus(message, ok ? 'ok' : 'err');
        if (message) env.toast(message, ok ? 'ok' : 'err');
      } else renderContent();
    }

    /* ---- the list: "Your mods" (organizing folders first), then one group per downloaded map holding the mods
       it brought; a closed group hides its rows for the session. view is the rows shown, in arrow-key order. */
    function computeView() {
      var shown = filterMods(model.mods, filter);
      if (attnOnly) shown = shown.filter(needsAttention);
      view = shown;
      return shown;
    }
    /* The Maps on this computer entry shows once the content answer came, while no filter narrows the list. */
    function contentShown() { return content.known && (content.rows.length || !!content.storage) && !str(filter).trim() && !attnOnly; }
    function groupClosed(g) { return closedGroups[g] === true && !str(filter).trim() && !attnOnly; }
    /* One collapsible group: an area ('area' kind: Your mods, or a map) or an organizing folder. */
    function groupRow(id, label, members, fill, area) {
      var closed = groupClosed(id);
      var f = el('div', 'pf-folder ' + (area ? 'mods-area' : 'mods-folder') + (closed ? '' : ' pf-open'));
      f.setAttribute('data-group', id);
      var head = el('div', 'pf-folder-head' + (area ? ' mods-area-head' : ''));
      head.setAttribute('role', 'button');
      head.setAttribute('aria-expanded', closed ? 'false' : 'true');
      head.title = area ? label : 'Folder ' + id;
      var caret = el('span', 'pf-caret');
      caret.appendChild(icon('chevron-down'));
      head.appendChild(caret);
      head.appendChild(el('span', 'pf-fname', label));
      head.appendChild(el('span', 'pf-fcount', String(members.length)));
      var attn = members.filter(needsAttention).length;
      if (closed && attn) {
        var w = statusIcon({tone: 'warn', icon: STATUS.warn.icon, label: plural(attn, 'mod needs', 'mods need') + ' attention'});
        w.title = w.getAttribute('aria-label');
        head.appendChild(w);
      }
      head.addEventListener('click', function () { closedGroups[id] = !groupClosed(id); renderList(); });
      f.appendChild(head);
      var body = el('div', 'pf-folder-body');
      if (!closed) fill(body);
      f.appendChild(body);
      return f;
    }
    function installModButton() {
      var b = el('button', 'btn primary mods-install-btn', 'Install mods');
      b.type = 'button';
      b.title = 'Install mods: mod ZIPs, or the mod.json of a mod folder; Snapmap+ copies them into your mods and builds them';
      b.addEventListener('click', function () { if (!busy) act('install'); });
      return b;
    }
    /* The open map uses the mod: the rows its save would write name the mod's namespace. */
    function inMap(b) { return inMapState(stateOf(b)); }
    function renderList() {
      var box = byId('modsList');
      if (!box) return;
      clear(box);
      rowNodes = {};
      var shown = computeView();
      if (!loaded) { box.appendChild(el('div', 'list-empty', waiting ? 'Reading your mods...' : 'Open this tab to list your mods.')); return; }
      if (lastError) { box.appendChild(el('div', 'list-empty mods-error', lastError)); return; }
      if (!model.mods.length) {
        var card = el('div', 'list-empty mods-empty');
        card.appendChild(el('div', '', EMPTY_TEXT));
        card.appendChild(el('div', '', REFRESH_TEXT));
        card.appendChild(installModButton());
        box.appendChild(card);
      } else if (!shown.length) {
        box.appendChild(el('div', 'list-empty', attnOnly ? 'No mod that needs attention matches the filter.' : 'No mod matches the filter.'));
        return;
      }
      var own = shown;
      view = [];
      if (own.length) {
        box.appendChild(groupRow('area:own', YOUR_MODS, own, function (body) {
          var groups = {}, names = [], root = [];
          own.forEach(function (b) {
            if (!b.group) { root.push(b); return; }
            if (!has(groups, b.group)) { groups[b.group] = []; names.push(b.group); }
            groups[b.group].push(b);
          });
          names.sort(function (x, y) { return cmp(x.toLowerCase(), y.toLowerCase()) || cmp(x, y); });
          names.forEach(function (g) {
            body.appendChild(groupRow(g, g.replace(/\\/g, '/'), groups[g], function (inner) {
              groups[g].forEach(function (b) { inner.appendChild(modRow(b)); view.push(b); });
            }, false));
          });
          root.forEach(function (b) { body.appendChild(modRow(b)); view.push(b); });
        }, true));
      }
      if (contentShown()) box.appendChild(contentEntry());
    }
    function modRow(b) {
      var info = statusInfo(b), on = b.key === selectedKey, ms = stateOf(b), used = inMapState(ms);
      var row = el('div', 'mods-row' + (on ? ' selected' : ''));
      row.setAttribute('role', 'option');
      row.setAttribute('data-key', b.key);
      row.setAttribute('aria-selected', on ? 'true' : 'false');
      if (used) row.setAttribute('data-in-map', 'true');
      /* One glyph: needs attention wins, then a stopped script, then in this map, then installed;
         the cause is the hover. */
      row.title = info.cause + (used ? (/\.$/.test(info.cause) ? ' ' : '. ') + ms.head + '.' : '');
      row.appendChild(statusIcon(info.tone === 'ok' && used ? IN_MAP_GLYPH : info));
      var text = el('div', 'mods-row-text');
      text.appendChild(el('div', 'mods-row-name', title(b)));
      text.appendChild(el('div', 'mods-row-sub', subText(b)));
      row.appendChild(text);
      row.addEventListener('click', function () { select(b.key); });
      rowNodes[b.key] = row;
      return row;
    }

    /* Open the groups a mod sits in; 1 when one was closed. */
    function openGroupsOf(b) {
      var opened = 0;
      if (!b) return 0;
      if (groupClosed('area:own')) { closedGroups['area:own'] = false; opened = 1; }
      if (b.group && groupClosed(b.group)) { closedGroups[b.group] = false; opened = 1; }
      return opened;
    }
    function select(key) {
      selectedKey = key;
      /* A mod in a closed group opens its group. */
      if (openGroupsOf(selectedMod())) renderList();
      /* Restyle in place: this keeps the scroll anchor. */
      Object.keys(rowNodes).forEach(function (k) {
        var r = rowNodes[k], on = k === key;
        if (r.classList) r.classList.toggle('selected', on);
        else r.className = (r.className.replace(/\s*\bselected\b/g, '') + (on ? ' selected' : '')).trim();
        r.setAttribute('aria-selected', on ? 'true' : 'false');
        if (on && r.scrollIntoView) r.scrollIntoView({block: 'nearest'});
      });
      renderDetail();
      renderButtons();
    }
    /* Arrow keys, Home and End move the selection over the rows shown; Page Up and Page Down
       scroll natively. */
    function onListKey(e) {
      var keys = {ArrowDown: 1, ArrowUp: -1, Home: -Infinity, End: Infinity};
      var order = view.map(function (b) { return b.key; });
      if (contentShown()) order.push(CONTENT_KEY);
      if (!order.length || !has(keys, e.key)) return;
      var at = order.indexOf(selectedKey);
      var step = keys[e.key];
      var next = step === -Infinity ? 0 : step === Infinity ? order.length - 1 : at < 0 ? 0 : Math.max(0, Math.min(order.length - 1, at + step));
      if (e.preventDefault) e.preventDefault();
      select(order[next]);
    }

    /* ---- the selected mod */
    function section(box, name, label) {
      var s = el('section', 'mods-section');
      s.setAttribute('data-section', name);
      s.appendChild(el('div', 'mods-section-head', label));
      box.appendChild(s);
      return s;
    }
    function field(box, label, value) {
      var r = el('div', 'mods-field');
      r.appendChild(el('span', 'mods-field-label', label));
      var v = typeof value === 'object' && value !== null ? value : el('span', 'mods-field-value', value);
      if (v.className.indexOf('mods-field-value') < 0) v.className += ' mods-field-value';
      r.appendChild(v);
      box.appendChild(r);
      return r;
    }
    function detailEmpty(box, empty) {
      var wrap = el('div', 'empty-state mods-detail-empty');
      var ic = el('span', 'empty-state-icon');
      ic.appendChild(icon('puzzle'));
      wrap.appendChild(ic);
      wrap.appendChild(el('strong', '', empty ? 'No mods installed' : 'Select a mod'));
      var p = el('p', '');
      p.appendChild(el('span', '', 'Mods add custom objects, assets, and scripts to your maps.'));
      p.appendChild(el('br', ''));
      p.appendChild(el('span', '', empty
        ? 'Use Install to add a mod folder or ZIP.'
        : 'Select a mod from the list to see its details.'));
      wrap.appendChild(p);
      box.appendChild(wrap);
    }
    /* A list line that opens to show its names. */
    function listLine(box, text, items, item) {
      if (!items || !items.length) { box.appendChild(el('div', 'mods-line', text)); return null; }
      var d = el('details', 'st-disclosure mods-paths');
      d.appendChild(el('summary', '', text));
      var dl = el('div', 'st-disclosure-body mods-paths-list');
      items.forEach(function (n, i) { dl.appendChild(item ? item(i) : el('div', '', n)); });
      d.appendChild(dl);
      box.appendChild(d);
      return dl;
    }
    /* ---- the details pane's flat hairline sections (the Mod Details inspector block) */
    function flatSection(box, name, label, extraCls) {
      var root = el('section', 'st-section mods-section' + (extraCls ? ' ' + extraCls : ''));
      root.setAttribute('data-section', name);
      var head = el('div', 'st-section-head');
      head.appendChild(el('div', 'st-section-title mods-section-head', label));
      var actions = el('div', 'st-section-actions');
      root.appendChild(head);
      box.appendChild(root);
      return {root: root, head: head, actions: actions};
    }
    function sectionActions(c, node) { if (!c.actions.firstChild) c.head.appendChild(c.actions); c.actions.appendChild(node); }
    function pill(text, tone) { return el('span', 'st-pill' + (tone ? ' ' + tone : ''), text); }
    function banner(tone, iconName, text, textCls) {
      var d = el('div', 'st-banner ' + tone);
      d.appendChild(icon(iconName));
      d.appendChild(el('span', 'st-banner-text' + (textCls ? ' ' + textCls : ''), text));
      return d;
    }
    function textButton(cls, text, title) {
      var b = el('button', cls, text);
      b.type = 'button';
      if (title) b.title = title;
      return b;
    }
    function kvRow(dl, label, value) {
      dl.appendChild(el('dt', '', label));
      var dd = el('dd', '');
      if (typeof value === 'object' && value !== null) dd.appendChild(value); else dd.textContent = str(value);
      dl.appendChild(dd);
    }
    function focusOpener(opener, id) {
      var n = id ? byId(id) : null;
      if (!n && opener && opener.isConnected !== false) n = opener;
      if (!n) n = byId('modsList');
      if (n && n.focus) n.focus();
    }
    function onFilesClick() { var b = selectedMod(); if (b) openFiles(b.key, byId('modsFilesBtn')); }
    function onUninstallClick() {
      var b = selectedMod();
      if (!b || busy) return;
      modal.opener = byId('modsUninstallBtn');
      act('uninstallPreview', b.key);
    }
    function renderWarnings(box, b) {
      b.restartBanks.forEach(function (bank) {
        box.appendChild(banner('warn', 'triangle-alert', 'Restart DOOM to hear the new ' + bank + '.')).className += ' mods-same';
      });
      if (b.warnings.length) {
        var ws = el('section', 'st-section mods-section mods-warncard');
        ws.setAttribute('data-section', 'warnings');
        var wt = el('div', 'st-section-title mods-section-head');
        wt.appendChild(icon('triangle-alert'));
        wt.appendChild(el('span', '', 'Warnings'));
        ws.appendChild(wt);
        b.warnings.forEach(function (w) { ws.appendChild(el('div', 'mods-line mods-warning', w)); });
        box.appendChild(ws);
      }
      if (b.closureMisses.length) {
        var ms = el('section', 'st-section mods-section mods-warncard');
        ms.setAttribute('data-section', 'closure-misses');
        var mt = el('div', 'st-section-title mods-section-head');
        mt.appendChild(icon('triangle-alert'));
        mt.appendChild(el('span', '', 'Not carried by a published map'));
        ms.appendChild(mt);
        ms.appendChild(el('div', 'mods-note st-note', CLOSURE_MISS_NOTE));
        b.closureMisses.forEach(function (m) {
          ms.appendChild(el('div', 'mods-line mods-warning', m.file + (m.fix ? ': add ' + m.fix + ' to one of its scripts' : '')));
        });
        box.appendChild(ms);
      }
    }
    function renderTechnicalDetails(box, b) {
      var changeItems = b.facts ? changeLines(b) : [];
      var hasChanges = changeItems.length > 0;
      var hasBorrows = !!(b.facts && b.borrows.count > 0);
      var hasConsole = !!(b.cvars.length || b.commands.activate.length || b.commands.deactivate.length);
      var hasSharing = b.publishedMaps > 0;
      if (!hasChanges && !hasBorrows && !hasConsole && !hasSharing) return;

      var parts = [];
      if (hasChanges) parts.push('changes ' + plural(changeItems.length, 'area'));
      if (hasBorrows) parts.push('borrows ' + plural(b.borrows.count, 'game file'));
      if (hasConsole) {
        var cn = b.cvars.length + b.commands.activate.length + b.commands.deactivate.length;
        parts.push(plural(cn, 'console setting'));
      }
      if (hasSharing) parts.push(plural(b.publishedMaps, 'published map'));
      if (parts.length) parts[0] = capital(parts[0]);

      var sec = el('section', 'st-section mods-section');
      sec.setAttribute('data-section', 'technical');
      var det = el('details', 'st-disclosure mods-tech-details');
      var sum = el('summary', '');
      sum.appendChild(el('span', '', 'Technical details'));
      sum.appendChild(el('span', 'mods-tech-summary', '-- ' + parts.join(', ')));
      det.appendChild(sum);
      var body = el('div', 'mods-tech-body');

      if (hasChanges) {
        var cg = el('div', 'mods-tech-group');
        cg.setAttribute('data-section', 'changes');
        cg.appendChild(el('div', 'mods-tech-label', 'What it changes in the game'));
        changeItems.forEach(function (l) { listLine(cg, l.text, l.list, function (i) { return factItem(l, i, b); }); });
        body.appendChild(cg);
      }
      if (hasBorrows) {
        var bg = el('div', 'mods-tech-group');
        bg.setAttribute('data-section', 'borrows');
        bg.appendChild(el('div', 'mods-tech-label', 'What it borrows from the game'));
        var listed = listLine(bg, plural(b.borrows.count, 'game file') + ', read from your install', b.borrows.paths, function (i) {
          return pathLine(b.borrows.paths[i], b, 'borrow');
        });
        if (b.borrows.count > b.borrows.paths.length)
          (listed || bg).appendChild(el('div', 'mods-line muted', 'and ' + (b.borrows.count - b.borrows.paths.length) + ' more'));
        bg.appendChild(el('div', 'mods-note st-note', BORROWS_NOTE));
        body.appendChild(bg);
      }
      if (hasConsole) {
        var rg = el('div', 'mods-tech-group');
        rg.setAttribute('data-section', 'requirements');
        rg.appendChild(el('div', 'mods-tech-label', 'Console settings'));
        var kv = el('dl', 'st-kv mods-kv');
        if (b.cvars.length) {
          var cl = el('div', 'mods-rows-list mono');
          b.cvars.forEach(function (cv) {
            var r = cl.appendChild(el('div', ''));
            mark(r, cv.name, 'mk-key', 'a console setting this mod needs');
            mark(r, ' ' + cv.value, valueClass(cv.value), 'the value it is set to while a map uses this mod');
          });
          kvRow(kv, 'Needs', cl);
        }
        [['activate', 'Commands when used'], ['deactivate', 'Commands when no longer used']].forEach(function (k) {
          var cmds = b.commands[k[0]];
          if (!cmds.length) return;
          var ll = el('div', 'mods-rows-list mono');
          cmds.forEach(function (line) { ll.appendChild(el('div', '', line)); });
          kvRow(kv, k[1], ll);
        });
        rg.appendChild(kv);
        rg.appendChild(el('div', 'mods-note st-note', editorOnly(b) ? EDITOR_ONLY_NOTE : NEEDS_NOTE));
        body.appendChild(rg);
      }
      if (hasSharing) {
        var sg = el('div', 'mods-tech-group');
        sg.setAttribute('data-section', 'sharing');
        sg.appendChild(el('div', 'mods-tech-label', 'Sharing'));
        sg.appendChild(el('div', 'mods-line', 'Used by ' + plural(b.publishedMaps, 'of your published maps', 'of your published maps') + '.'));
        body.appendChild(sg);
      }

      det.appendChild(body);
      sec.appendChild(det);
      box.appendChild(sec);
    }
    var detailShown = null;
    function renderDetail() {
      var box = byId('modsDetail');
      if (!box) return;
      clear(box);
      sl.box = sl.stateNode = sl.copy = null;
      if (selectedKey !== detailShown) { box.scrollTop = 0; detailShown = selectedKey; }
      if (selectedKey === CONTENT_KEY) { renderContentView(box); return; }
      var b = selectedMod();
      if (!b) {
        box.className = 'panel-body placeholder';
        if (loaded && !lastError) detailEmpty(box, !model.mods.length);
        return;
      }
      box.className = 'panel-body pad mods-side mods-insp';
      renderHero(box, b);
      /* Hoist real warnings, closure misses, and restartBanks above map/technical details. */
      renderWarnings(box, b);
      /* This map & Map rules: single calm flat section. */
      var inmap = el('section', 'st-section mods-section mods-inmap');
      inmap.id = 'modsInMap';
      inmap.setAttribute('data-section', 'inmap');
      box.appendChild(inmap);
      renderInMap();

      if (b.editorRowNames.length || b.editorRows > 0) {
        var adds = flatSection(box, 'adds', 'What it adds').root;
        if (b.editorRowNames.length) {
          var list = el('div', 'mods-chips');
          b.editorRowNames.forEach(function (n) { list.appendChild(el('span', 'mods-rows-item', n)).title = 'a Toybox row this mod adds'; });
          adds.appendChild(list);
        } else {
          adds.appendChild(el('div', 'mods-line muted', plural(b.editorRows, 'Toybox row')));
        }
      }

      if (b.scripts) {
        renderScriptsMerged(box, b);
      }

      renderTechnicalDetails(box, b);
    }
    /* Hero: 15px title, status pill ONLY when broken/stopped, quiet dot metadata, plain-text action bar. */
    function renderHero(box, b) {
      var info = statusInfo(b), hero = el('section', 'st-section mods-hero');
      hero.setAttribute('data-section', 'identity');
      var head = el('div', 'mods-detail-head');
      head.appendChild(el('span', 'mods-detail-name', title(b)));
      if (info.tone !== 'ok') {
        var pills = el('span', 'mods-detail-pills');
        pills.appendChild(pill(info.label, info.tone === 'stop' ? 'danger' : 'warn'));
        head.appendChild(pills);
      }
      hero.appendChild(head);
      if (info.tone !== 'ok') {
        hero.appendChild(banner(info.tone === 'stop' ? 'danger' : 'warn', 'triangle-alert', info.sentence,
                                'mods-detail-sentence ' + info.tone));
      }
      var release = env.workshop && b.state === 'ready' ? env.workshop.ownedRelease(b.salt) : 0;
      var meta = el('div', 'st-dot-meta mods-hero-meta');
      if (b.author) meta.appendChild(el('span', '', 'by ' + b.author));
      if (b.editorRows > 0) meta.appendChild(el('span', '', plural(b.editorRows, 'Toybox row')));
      if (b.scripts) meta.appendChild(el('span', '', 'Runs scripts'));
      if (release) meta.appendChild(el('span', '', 'Workshop release ' + release));
      meta.appendChild(el('span', '', plural(b.files, 'file') + ' (' + formatSize(b.size) + ')'));
      hero.appendChild(meta);
      if (b.description) hero.appendChild(el('p', 'mods-detail-desc', b.description));
      var path = el('div', 'st-mono mods-hero-path', b.key);
      path.setAttribute('data-section', 'files');
      path.title = 'This mod is in the folder ' + b.key;
      hero.appendChild(path);
      if (b.sameFilesAs) hero.appendChild(el('div', 'mods-line muted mods-same', sameFilesText(b.sameFilesAs)));

      var bar = el('div', 'st-toolbar mods-hero-actions');
      if (env.workshop && b.state === 'ready') {
        var pub = textButton('btn primary st-btn mods-publish', release ? 'Publish update' : 'Publish to the Workshop',
          release ? 'Publish your changes as the next release; only the files that changed are sent'
                  : 'Publish this mod to the Workshop so anyone can subscribe to it');
        pub.id = 'modsPublishBtn';
        pub.disabled = !!busy;
        pub.addEventListener('click', function () { env.workshop.publish({key: b.key, salt: b.salt, name: title(b)}, pub); });
        bar.appendChild(pub);
      }
      var fb = textButton('btn st-btn', 'Browse files', "Browse this mod's files");
      fb.id = 'modsFilesBtn';
      fb.setAttribute('aria-haspopup', 'dialog');
      fb.addEventListener('click', onFilesClick);
      bar.appendChild(fb);
      var ob = textButton('btn st-btn mods-open-folder', 'Open folder', 'Open this folder in Explorer');
      ob.addEventListener('click', function () { act('openFolder', folderArg(b)); });
      bar.appendChild(ob);
      bar.appendChild(el('span', 'st-grow'));
      var ub = textButton('btn st-btn ghost danger mods-uninstall', 'Uninstall',
        'Uninstall the selected mod; you see everything it changes before you decide');
      ub.id = 'modsUninstallBtn';
      ub.disabled = !!busy;
      ub.addEventListener('click', onUninstallClick);
      bar.appendChild(ub);
      hero.appendChild(bar);
      box.appendChild(hero);
    }

    /* ---- merged Scripts + Script log section */
    var sl = {visible: false, timer: null, salt: '', lines: [], total: 0, box: null, stateNode: null, copy: null, copyWanted: ''};
    function firstScript(b) { return 'scripts/'; }
    function logLines(b) { return sl.salt && b && sl.salt.toLowerCase() === b.salt.toLowerCase() ? sl.lines : null; }
    function renderScriptsMerged(box, b) {
      var c = flatSection(box, 'scripts', 'Scripts');
      var stopped = !!(b.scriptRun && b.scriptRun.status === 'stopped');
      var smeta = el('span', 'st-dot-meta mods-scripts-meta');
      smeta.appendChild(el('span', '', plural(b.scripts.files, 'file')));
      sl.stateNode = smeta.appendChild(el('span', 'mods-script-run' + (stopped ? ' stop' : ''), scriptRunText(b.scriptRun)));
      c.head.appendChild(smeta);
      var sf = textButton('btn st-btn small mods-scripts-open', 'Open scripts', "Read this mod's scripts in the Files view");
      sf.id = 'modsScriptsBtn';
      sf.addEventListener('click', function () { openFiles(b.key, sf, firstScript(b)); });
      sectionActions(c, sf);
      var copy = textButton('btn st-btn small mods-log-copy', 'Copy log', SCRIPT_LOG_NOTE);
      copy.addEventListener('click', function () {
        var lines = logLines(b);
        if (!lines || !lines.length) return;
        sl.copyWanted = b.salt;
        env.post({cmd: 'modsScripts', salt: b.salt, full: 1});
      });
      sectionActions(c, copy);
      sl.copy = copy;
      scriptLines(b.scripts).forEach(function (l) { c.root.appendChild(el('div', 'mods-line', l.text)); });
      var log = el('div', 'mods-log');
      log.setAttribute('role', 'log');
      log.setAttribute('aria-label', 'Script log of ' + title(b));
      log.setAttribute('tabindex', '0');
      sl.box = c.root.appendChild(log);
      fillLog(b);
      askScripts();
    }
    function fillLog(b) {
      var box = sl.box;
      if (!box) return;
      var lines = logLines(b);
      var prevTop = box.scrollTop || 0;
      var atEnd = !box.scrollHeight || prevTop + box.clientHeight >= box.scrollHeight - 4;
      clear(box);
      if (!lines) box.appendChild(el('div', 'muted', 'Reading the log...'));
      else if (!lines.length) box.appendChild(el('div', 'muted', SCRIPT_LOG_EMPTY));
      if (lines && sl.total > lines.length)
        box.appendChild(el('div', 'muted', 'The newest ' + plural(lines.length, 'line') + ' of ' + sl.total + '; Copy log copies them all.'));
      if (lines) lines.forEach(function (l) { box.appendChild(el('div', /^Script stopped: /.test(l) ? 'mods-log-stop' : '', l)); });
      box.scrollTop = atEnd ? box.scrollHeight : prevTop;
      if (sl.copy) sl.copy.disabled = !lines || !lines.length;
    }
    function selectedScriptSalt() { var b = selectedMod(); return b && b.scripts ? b.salt : ''; }
    function askScripts() { if (windowVisible && sl.visible) env.post({cmd: 'modsScripts', salt: selectedScriptSalt()}); }
    /* The page's timer (env.every / env.cancel): the one repeating request the tab makes. */
    function every(ms, fn) { return env.every ? env.every(fn, ms) : null; }
    function stopEvery(t) { if (env.cancel) env.cancel(t); }
    /* Ask while the tab shows a mod with scripts; stop when it hides or none is left. */
    function syncScriptPoll() {
      var want = windowVisible && sl.visible && model.mods.some(function (b) { return !!b.scripts; });
      if (want && sl.timer === null) sl.timer = every(SCRIPT_POLL_MS, askScripts);
      else if (!want && sl.timer !== null) { stopEvery(sl.timer); sl.timer = null; }
    }
    function onScripts(d) {
      var data = obj(d && d.data);
      if (!data) return;
      var runs = {}, sel = selectedMod(), changed = false, selChanged = false;
      arr(data.mods).forEach(function (m) { m = obj(m) || {}; if (str(m.salt)) runs[str(m.salt).toLowerCase()] = normRun(m); });
      model.mods.forEach(function (b) {
        if (!b.scripts) return;
        var k = b.salt.toLowerCase(), nr = has(runs, k) ? runs[k] : null;
        if (JSON.stringify(nr) === JSON.stringify(b.scriptRun)) return;
        b.scriptRun = nr;
        changed = true;
        if (b === sel) selChanged = true;
      });
      if (data.full === true) {
        /* the whole log Copy log asked for: copied, not shown */
        var all = arr(data.log).map(str);
        if (sl.copyWanted && str(data.salt).toLowerCase() === sl.copyWanted.toLowerCase() && all.length) {
          if (env.copy) env.copy(all.join('\n') + '\n');
          env.toast('Copied ' + plural(all.length, 'line') + ' of the script log.', 'ok');
        }
        sl.copyWanted = '';
        return;
      }
      sl.salt = str(data.salt);
      sl.lines = arr(data.log).map(str);
      sl.total = typeof data.total === 'number' ? data.total : sl.lines.length;
      if (changed) renderList();
      if (selChanged) renderDetail();
      else if (sel && sel.scripts) {
        if (sl.stateNode) {
          sl.stateNode.textContent = scriptRunText(sel.scriptRun);
          sl.stateNode.className = 'mods-script-run' + (sel.scriptRun && sel.scriptRun.status === 'stopped' ? ' stop' : '');
        }
        fillLog(sel);
      }
    }

    /* ---- the map modal: the open map's details and the mods it uses. It reuses the decl editor's
       focus modal (overlay shown with display flex, aria-hidden, backdrop and Escape close it) and
       renders only from the last document and the last dry run, never from its own bookkeeping. */
    function modalButton(text, cls, fn, label) {
      var b = el('button', 'btn' + (cls ? ' ' + cls : ''), text);
      b.type = 'button';
      if (label) { b.title = label; b.setAttribute('aria-label', label); }
      b.disabled = !!busy;
      b.addEventListener('click', fn);
      modalButtons.push(b);
      return b;
    }
    function modName(key, name) {
      for (var i = 0; i < model.mods.length; i++) if (key && model.mods[i].key === key) return title(model.mods[i]);
      return name || 'A mod that is not installed';
    }
    /* keep: open on the page already set (a confirmation from the details pane). */
    function openMap(opener, keep) {
      modal.open = true;
      syncWatch();
      if (!keep) { modal.page = 'list'; modal.preview = null; modal.from = 'map'; }
      if (opener !== undefined) modal.opener = opener;
      showOverlay(true);
      renderModal();
      if (modal.closeBtn && modal.closeBtn.focus) modal.closeBtn.focus();
    }
    function closeMap() {
      if (!modal.open) return;
      modal.open = false;
      syncWatch();
      modal.page = 'list';
      modal.preview = null;
      showOverlay(false);
      var host = byId('modsMapHost');
      clear(host);
      modalButtons = [];
      /* The details pane is drawn again after an action, so the button that opened the window may be gone: focus its
         new copy by id, else the list. */
      var back = modal.opener;
      if (back && back.isConnected === false) back = (back.id && byId(back.id)) || byId('modsList');
      if (back && back.focus) back.focus();
      modal.opener = null;
    }
    function showOverlay(on) {
      var ov = byId('modsMapModal');
      if (!ov) return;
      ov.style.display = on ? 'flex' : 'none';
      ov.setAttribute('aria-hidden', on ? 'false' : 'true');
    }
    function modalHead(host, text) {
      var head = el('div', 'mods-map-head');
      var t = el('div', 'modal-title', text);
      t.id = 'modsMapTitle';
      head.appendChild(t);
      var x = el('button', 'btn icon icon-button mods-map-close');
      x.type = 'button';
      x.title = 'Close (Esc)';
      x.setAttribute('aria-label', 'Close');
      x.appendChild(icon('x'));
      x.addEventListener('click', closeMap);
      head.appendChild(x);
      modal.closeBtn = x;
      host.appendChild(head);
    }
    function renderModal() {
      var host = byId('modsMapHost');
      if (!host || !modal.open) return;
      clear(host);
      modalButtons = [];
      if (modal.page === 'confirm' && modal.preview) { renderConfirm(host, modal.preview); return; }
      var m = model.map;
      modalHead(host, m && m.open && m.name ? m.name : 'This map');
      var body = el('div', 'mods-map-body');
      host.appendChild(body);
      if (!m || !m.open) {
        body.appendChild(el('div', 'mods-note', 'Open a map in the editor to see the mods it uses.'));
        return;
      }
      var det = section(body, 'map', 'Map details');
      if (m.name) field(det, 'Name', m.name);
      if (m.published) {
        var pubd = m.published.state === 'published';
        field(det, 'Published', pubd ? (m.published.at ? 'Yes, ' + formatDate(m.published.at) : 'Yes') : 'Not published');
      }
      /* Published: its mod content went with it, unless the store could not be reached then (sent at the next start). */
      if (m.published && m.uploaded && !m.uploaded.claimed)
        field(det, 'Its mods', 'Snapmap+ sends its mod content to the mod store the next time DOOM starts.');
      if (m.mods) {
        /* The size a player downloads is known for content the map holds as published; your own mods' rows are
           sized at the publish, which sends only the pieces of the objects placed. */
        var total = m.mods.reduce(function (a, r) { return a + r.size; }, 0);
        var all = m.mods.length && m.mods.every(function (r) { return r.pinned; });
        field(det, 'Mods', plural(m.mods.length, 'mod') + (m.mods.length ? ', ' + formatSize(total) + (all ? ' for a player to download' : '') : ''));
      }
      if (m.saved) field(det, 'Last saved', formatDate(m.saved));
      if (m.clashes.length) {
        var cs = section(body, 'clashes', 'Choices between mods');
        cs.appendChild(el('div', 'mods-note', 'Several mods of this map want the same thing in different ways: a field of a game file, a game file, a console setting, or a script that only one mod can answer. Pick whose this map uses; it applies now and is saved with the map\'s next save.'));
        m.clashes.forEach(function (c) {
          var sel = el('select', 'mods-clash');
          sel.setAttribute('data-slot', c.slot);
          sel.setAttribute('data-kind', c.kind);
          /* No choice: the first mod the map lists decides, and this option clears a choice. */
          var first = el('option', '', 'The first mod the map lists (' + clashOption(c, c.providers[0]) + ')');
          first.value = '';
          if (!c.chosen) first.selected = true;
          sel.appendChild(first);
          c.providers.forEach(function (p) {
            var o = el('option', '', clashOption(c, p));
            o.value = p.id;
            if (c.chosen && p.id === c.chosen) o.selected = true;
            sel.appendChild(o);
          });
          sel.value = c.chosen;
          sel.disabled = !!busy;
          sel.addEventListener('change', function () { act('chooseRegistry', c.slot + '\t' + str(sel.value)); });
          modalButtons.push(sel);
          var value = el('span', 'mods-clash-value');
          var badge = el('span', 'badge mods-clash-kind', CLASH_KINDS[c.kind].badge);
          badge.title = CLASH_KINDS[c.kind].title;
          value.appendChild(badge);
          value.appendChild(sel);
          /* What the map uses now, when it is not the mod the list above shows (the game decides some by itself) */
          var expected = c.chosen || c.providers[0].id;
          var used = c.providers.filter(function (p) { return p.id === c.serving; })[0];
          if (used && c.serving !== expected) value.appendChild(el('span', 'mods-clash-used', 'Used now: ' + used.name));
          field(cs, clashText(c), value);
        });
      }
      if (m.audience) {
        var who = section(body, 'mapAudience', 'Who can play it');
        var aud = audienceText(m);
        who.appendChild(el('div', 'mods-audience-head', aud.head));
        who.appendChild(el('div', 'mods-line muted', aud.line));
        if (m.notice) who.appendChild(el('div', 'mods-audience-notice', m.notice));
      }
      if (!m.mods) return;
      var list = section(body, 'mapMods', 'Mods in this map');
      if (!m.mods.length) {
        list.appendChild(el('div', 'mods-vanilla', m.vanilla === false ? 'This map lists no mods.'
          : 'This map uses no mods now; it plays without Snapmap+.'));
        return;
      }
      m.mods.forEach(function (r) { list.appendChild(mapModRow(r)); });
    }
    function mapModRow(r) {
      var info = mapModStatus(r), installed = info.tone === 'ok';
      var row = el('div', 'mods-map-row');
      row.setAttribute('data-key', r.key || r.salt);
      row.title = installed ? MAP_STATE.inPrefix + usesText(r) + '.' : info.cause;
      row.appendChild(statusIcon(installed ? IN_MAP_GLYPH : info));
      var text = el('div', 'mods-row-text');
      text.appendChild(el('div', 'mods-row-name', modName(r.key, r.name)));
      text.appendChild(el('div', 'mods-row-sub', formatSize(r.size)));
      text.appendChild(el('div', 'mods-map-uses' + (r.usesMap ? ' mods-map-level' : ''),
                          capital(usesText(r)) + (installed ? '' : '; ' + info.cause)));
      if (r.usesMap) row.setAttribute('data-uses-map', 'true');
      if (r.references.length) text.appendChild(el('div', 'mods-map-uses', 'Also used by ' + r.references.map(refText).join(', ')));
      if (r.pinned) text.appendChild(el('div', 'mods-map-uses', MAP_LINES.published));
      if (r.update) text.appendChild(el('div', 'mods-map-uses', r.update));
      row.appendChild(text);
      var name = modName(r.key, r.name);
      var rawName = str(r.name).trim();
      /* A mod the map uses that is on no folder here: the row offers the Workshop (the id is the mod's own). */
      if (r.state === 'missing' && env.workshop && /^[a-z][a-z0-9]{7}$/.test(r.salt) && !env.workshop.subscribed(r.salt)) {
        var getBtn = modalButton(missingGetLabel(r), 'primary', function () {
          env.workshop.subscribe(r.salt, rawName);
        }, 'Subscribe to ' + (rawName || 'this mod') + '; it downloads in the background and the map uses it at its next load');
        getBtn.setAttribute('data-ws-action', '1');
        if (workshopBusy()) getBtn.disabled = true;
        row.appendChild(getBtn);
      }
      if (r.update) row.appendChild(modalButton('Update', '', function () { act('mapUpdate', r.salt); },
        'Use the version of ' + name + ' you have installed for every object of it in this map'));
      /* Remove from map where the block offers it: a mod the map uses as a whole, or whose objects it places. */
      if (r.usesMap || placedObjects(r)) row.appendChild(modalButton(REMOVE_TEXT, 'danger', function () {
        modal.from = 'map';
        act('mapRemoveModPreview', r.key || r.salt);
      }, 'Remove ' + name + ' and everything that uses it from this map'));
      return row;
    }
    function renderConfirm(host, pv) {
      var name = pv.name || modName(pv.key, '');
      var uninstall = pv.action === 'uninstall';
      var verb = 'Uninstall';
      modalHead(host, uninstall ? verb + ' ' + name + '?' : 'Remove ' + name + ' from ' + (pv.map && pv.map.name ? pv.map.name : 'this map') + '?');
      var body = el('div', 'mods-map-body');
      host.appendChild(body);
      body.appendChild(el('div', 'mods-note mods-scope', confirmScope(pv)));
      body.appendChild(el('div', 'mods-note', uninstall
        ? uninstallHead(pv)
        : 'Ctrl+Z in the editor brings the entities back, also after a Play round. Removing it:'));
      var ul = el('ul', 'mods-consequences');
      consequenceLines(pv).forEach(function (c) {
        var li = el('li', '', c.text);
        if (c.list && c.list.length) {
          if (c.list.length > 5) {
            var d = el('details', 'pc-limits-details');
            d.appendChild(el('summary', '', 'Show all ' + c.list.length));
            var dl = el('div', 'mods-paths-list mods-names');
            c.list.forEach(function (n) { dl.appendChild(el('div', '', n)); });
            d.appendChild(dl);
            li.appendChild(d);
          } else {
            var sl = el('div', 'mods-consequence-names');
            c.list.forEach(function (n) { sl.appendChild(el('div', '', n)); });
            li.appendChild(sl);
          }
        }
        ul.appendChild(li);
      });
      body.appendChild(ul);
      /* The footer stays at the dialog's bottom edge; the consequence list scrolls above it. */
      var acts = el('div', 'modal-actions mods-map-foot');
      acts.appendChild(modalButton('Cancel', '', function () {
        if (modal.from === 'uninstall' || modal.from === 'details') closeMap();
        else { modal.page = 'list'; modal.preview = null; renderModal(); }
      }));
      acts.appendChild(modalButton(uninstall ? verb : 'Remove from map', 'danger-solid', function () {
        act(uninstall ? 'uninstall' : 'mapRemoveMod', pv.key);
      }));
      host.appendChild(acts);
    }
    /* Escape closes; Tab stays inside the dialog. */
    function onModalKey(e) {
      if (!modal.open) return;
      if (e.key === 'Escape') { if (e.preventDefault) e.preventDefault(); closeMap(); return; }
      if (e.key !== 'Tab') return;
      var host = byId('modsMapHost');
      var f = host && host.querySelectorAll ? Array.prototype.filter.call(host.querySelectorAll('button, summary, [tabindex="0"]'),
        function (n) { return !n.disabled && n.offsetParent !== null; }) : [];
      if (!f.length) return;
      var first = f[0], last = f[f.length - 1], at = doc.activeElement;
      if (e.shiftKey && (at === first || !host.contains(at))) { e.preventDefault(); last.focus(); }
      else if (!e.shiftKey && (at === last || !host.contains(at))) { e.preventDefault(); first.focus(); }
    }

    /* ---- the Files modal (read-only): the mod folder as a tree with a filter, and the selected file's path, kind
       and text. Its two reads (modFiles, modFileText) skip the page's busy state: they change nothing. */
    function filesOverlay(on) {
      var ov = byId('modsFilesModal');
      if (!ov) return;
      ov.style.display = on ? 'flex' : 'none';
      ov.setAttribute('aria-hidden', on ? 'false' : 'true');
    }
    function read(action, arg) {
      var m = actionMessage(action, arg);
      if (m) env.post(m);
    }
    function openFiles(key, opener, want, hint) {
      if (!key) return;
      fm.open = true;
      fm.key = key;
      fm.data = null;
      fm.loading = true;
      fm.error = '';
      fm.sel = '';
      fm.text = null;
      fm.asked = '';
      fm.filter = '';
      fm.dirs = {};
      fm.want = str(want);
      fm.hint = str(hint);
      if (opener !== undefined) { fm.opener = opener; fm.openerId = opener && opener.id ? opener.id : ''; }
      filesOverlay(true);
      renderFiles();
      read('modFiles', key);
    }
    function closeFiles() {
      if (!fm.open) return;
      fm.open = false;
      filesOverlay(false);
      clear(byId('modsFilesHost'));
      fm.list = fm.pane = fm.closeBtn = fm.titleNode = fm.stateNode = fm.selNode = null;
      /* The pane may have been drawn again while the modal was open; its button is found again by id. */
      focusOpener(fm.opener, fm.openerId);
      fm.opener = null;
      fm.openerId = '';
    }
    function fileOf(path) {
      var files = fm.data ? fm.data.files : [];
      for (var i = 0; i < files.length; i++) if (files[i].path === path) return files[i];
      return null;
    }
    function selectFile(path) {
      var f = fileOf(path);
      fm.sel = path;
      fm.text = null;
      fm.asked = '';
      if (f && f.text && f.inFolder) {
        fm.asked = path;
        fm.text = {loading: true};
        read('modFileText', fm.key + '\t' + path);
      }
      renderFileTree();
      renderFilePane();
    }
    function filesTitle() {
      var b = null;
      for (var i = 0; i < model.mods.length; i++) if (model.mods[i].key === fm.key) b = model.mods[i];
      return {name: b ? title(b) : (fm.data && fm.data.name) || fm.key, info: b ? statusInfo(b) : null};
    }
    /* The title and the one-line state follow each document (a rebuild, a pushed change). */
    function renderFilesTitle() {
      if (!fm.open || !fm.titleNode) return;
      var t = filesTitle();
      fm.titleNode.textContent = t.name;
      fm.stateNode.textContent = t.info ? t.info.sentence : '';
      fm.stateNode.className = 'mf-state' + (t.info && t.info.tone === 'warn' ? ' warn' : '');
    }
    function renderFiles() {
      var host = byId('modsFilesHost');
      if (!host || !fm.open) return;
      clear(host);
      var t = filesTitle();
      var head = el('div', 'mods-map-head mf-head');
      var name = el('div', 'modal-title', t.name);
      name.id = 'modsFilesTitle';
      head.appendChild(name);
      fm.titleNode = name;
      fm.stateNode = el('span', 'mf-state');
      head.appendChild(fm.stateNode);
      renderFilesTitle();
      var x = el('button', 'btn icon icon-button mods-map-close');
      x.type = 'button';
      x.title = 'Close (Esc)';
      x.setAttribute('aria-label', 'Close');
      x.appendChild(icon('x'));
      x.addEventListener('click', closeFiles);
      head.appendChild(x);
      fm.closeBtn = x;
      host.appendChild(head);
      var body = el('div', 'mf-body');
      var tree = el('div', 'mf-tree');
      var filterWrap = el('div', 'search-field mf-filter-wrap');
      filterWrap.appendChild(icon('search'));
      var input = el('input', 'mf-filter');
      input.type = 'text';
      input.value = fm.filter;
      input.setAttribute('placeholder', 'Filter files...');
      input.setAttribute('aria-label', 'Filter files');
      input.addEventListener('input', function () { fm.filter = str(input.value); renderFileTree(); });
      filterWrap.appendChild(input);
      tree.appendChild(filterWrap);
      fm.list = el('div', 'mf-list list');
      fm.list.setAttribute('role', 'tree');
      fm.list.setAttribute('aria-label', 'Files of ' + t.name);
      fm.list.addEventListener('keydown', onFilesListKey);
      tree.appendChild(fm.list);
      body.appendChild(tree);
      fm.pane = el('div', 'mf-file');
      body.appendChild(fm.pane);
      host.appendChild(body);
      renderFileTree();
      renderFilePane();
      if (!inside(byId('modsFilesModal'), doc.activeElement)) focusIn(fm.closeBtn);
    }
    /* A render rebuilds the node that had focus, which then falls to the page's body, outside the
       modal, where Escape and Tab do not reach the modal's own listener. So focus is put back:
       on the selected file when it was in the tree, else on the close button. */
    function inside(node, n) {
      for (; node && n; n = n.parentNode) if (n === node) return true;
      return false;
    }
    function focusIn(n) { if (n && n.focus) n.focus(); }
    /* Folders on the selected file's path, and the first level, start open; a filter opens all. */
    function dirOpen(d, depth) {
      if (str(fm.filter).trim()) return true;
      if (has(fm.dirs, d.path)) return fm.dirs[d.path];
      return depth === 0 || (!!fm.sel && fm.sel.toLowerCase().indexOf(d.path.toLowerCase() + '/') === 0);
    }
    function fileGlyph(cls, name, label) {
      var g = el('span', 'mf-g' + (cls ? ' ' + cls : ''));
      g.setAttribute('role', 'img');
      g.setAttribute('aria-label', label);
      g.title = label;
      g.appendChild(icon(name));
      return g;
    }
    function fileRow(f) {
      var on = f.path === fm.sel;
      var r = el('div', 'pf-item mf-item' + (gameFile(f) ? ' mf-ro' : '') + (on ? ' selected' : ''));
      r.setAttribute('role', 'treeitem');
      r.setAttribute('data-path', f.path);
      r.setAttribute('aria-selected', on ? 'true' : 'false');
      r.setAttribute('tabindex', on ? '0' : '-1');
      r.title = f.path;
      r.appendChild(el('span', 'mf-name', fileLeaf(f.path)));
      /* One glyph at most: a problem, else the game's own file; the mod's own files have none. */
      if (f.cause) r.appendChild(fileGlyph('attn', 'triangle-alert', f.cause));
      else if (gameFile(f)) r.appendChild(fileGlyph('', 'gamepad-2', gameTitle(f)));
      r.addEventListener('click', function () { selectFile(f.path); });
      if (on) fm.selNode = r;
      fm.visible.push(f.path);
      return r;
    }
    function treeInto(box, node, depth) {
      node.files.forEach(function (f) { box.appendChild(fileRow(f)); });
      node.dirs.forEach(function (d) {
        var open = dirOpen(d, depth);
        var fo = el('div', 'pf-folder' + (open ? ' pf-open' : ''));
        var head = el('div', 'pf-folder-head');
        head.setAttribute('role', 'treeitem');
        head.setAttribute('aria-expanded', open ? 'true' : 'false');
        head.title = d.path;
        var caret = el('span', 'pf-caret');
        caret.appendChild(icon('chevron-down'));
        head.appendChild(caret);
        head.appendChild(el('span', 'pf-fname', d.name));
        head.appendChild(el('span', 'pf-fcount', String(d.count)));
        if (!open && d.attn) head.appendChild(fileGlyph('attn', 'triangle-alert', 'A file in this folder has a problem'));
        head.addEventListener('click', function () { fm.dirs[d.path] = !open; renderFileTree(); });
        fo.appendChild(head);
        var body = el('div', 'pf-folder-body');
        if (open) treeInto(body, d, depth + 1);
        fo.appendChild(body);
        box.appendChild(fo);
      });
    }
    function renderFileTree() {
      var box = fm.list;
      if (!box) return;
      var hadFocus = inside(box, doc.activeElement);
      clear(box);
      fm.visible = [];
      fillFileTree(box);
      if (hadFocus || !inside(byId('modsFilesModal'), doc.activeElement)) focusIn(fm.selNode || fm.closeBtn);
    }
    function fillFileTree(box) {
      fm.selNode = null;
      if (fm.loading) { box.appendChild(el('div', 'list-empty', 'Reading the files...')); return; }
      if (fm.error) { box.appendChild(el('div', 'list-empty mods-error', fm.error)); return; }
      var root = fileTree(fm.data.files, fm.filter);
      if (!root.count) { box.appendChild(el('div', 'list-empty', fm.data.files.length ? 'No file matches the filter.' : 'The folder holds no files.')); return; }
      treeInto(box, root, 0);
    }
    /* Arrow keys walk the files shown. */
    function onFilesListKey(e) {
      var step = e.key === 'ArrowDown' ? 1 : e.key === 'ArrowUp' ? -1 : 0;
      if (!step || !fm.visible.length) return;
      if (e.preventDefault) e.preventDefault();
      var at = fm.visible.indexOf(fm.sel);
      selectFile(fm.visible[Math.max(0, Math.min(fm.visible.length - 1, at < 0 ? 0 : at + step))]);
    }
    /* The Decl Text editor primitive, read-only: line numbers, the highlighted text, and a
       read-only textarea above it for selection and copy. */
    function codeEditor(text, label, script) {
      var t = str(text).replace(/\r\n?/g, '\n');
      var ed = el('div', 'code-editor mf-editor');
      /* a final line break ends the last line; it does not start another */
      var lines = Math.max(1, t.split('\n').length - (/\n$/.test(t) ? 1 : 0)), digits = Math.max(2, String(lines).length), nums = [];
      for (var i = 1; i <= lines; i++) nums.push(i);
      if (ed.style && ed.style.setProperty) ed.style.setProperty('--ceGutterW', (Math.ceil(digits * 6.9) + 12) + 'px');
      var gut = el('div', 'ce-gutter');
      gut.setAttribute('aria-hidden', 'true');
      var gl = el('div', '', nums.join('\n'));
      gut.appendChild(gl);
      ed.appendChild(gut);
      var pre = el('pre');
      pre.setAttribute('aria-hidden', 'true');
      var code = el('code');
      var toks = null;
      try { toks = script ? luaTokens(t) : env.tokens ? env.tokens(t) : null; } catch (err) { toks = null; }
      if (toks && toks.length) {
        var last = 0;
        toks.forEach(function (tk) {
          if (tk.start > last) code.appendChild(el('span', '', t.slice(last, tk.start)));
          var cls = tk.type === 'cmt' ? 'tk-cmt' : tk.type === 'str' ? 'tk-str' : tk.type === 'num' ? 'tk-num'
                  : tk.isBool ? 'tk-bool' : tk.isKey ? 'tk-key' : tk.type === 'ident' ? 'tk-ident' : tk.type === 'bad' ? 'tk-bad' : 'tk-punc';
          code.appendChild(el('span', cls, t.slice(tk.start, tk.end)));
          last = tk.end;
        });
        code.appendChild(el('span', '', t.slice(last) + '\n'));
      } else code.textContent = t + '\n';
      pre.appendChild(code);
      ed.appendChild(pre);
      var ta = el('textarea');
      ta.readOnly = true;
      ta.setAttribute('readonly', 'readonly');
      ta.setAttribute('spellcheck', 'false');
      ta.setAttribute('wrap', 'off');
      ta.setAttribute('aria-label', label);
      ta.value = t;
      ta.addEventListener('scroll', function () {
        pre.scrollTop = ta.scrollTop;
        pre.scrollLeft = ta.scrollLeft;
        gl.style.transform = 'translateY(' + (-ta.scrollTop) + 'px)';
      });
      ed.appendChild(ta);
      return ed;
    }
    function problemStrip(box, cause) {
      if (!cause) return;
      var bar = el('div', 'problems has mf-problems');
      bar.setAttribute('role', 'list');
      var p = el('div', 'prob');
      p.setAttribute('role', 'listitem');
      var sev = el('span', 'sev err');
      sev.appendChild(icon('triangle-alert'));
      p.appendChild(sev);
      p.appendChild(el('span', '', cause));
      bar.appendChild(p);
      box.appendChild(bar);
    }
    function renderFilePane() {
      var pane = fm.pane;
      if (!pane) return;
      clear(pane);
      if (fm.loading || fm.error) return;
      var f = fileOf(fm.sel);
      if (!f) { pane.appendChild(el('div', 'mf-binary', 'Select a file to see it.')); return; }
      var head = el('div', 'mf-fhead');
      var cut = f.path.lastIndexOf('/') + 1;
      var path = el('div', 'mf-path');
      if (cut > 0) path.appendChild(el('span', 'dir', f.path.slice(0, cut)));
      path.appendChild(el('span', '', f.path.slice(cut)));
      head.appendChild(path);
      var meta = el('div', 'mf-meta');
      fileMeta(f).forEach(function (m, i) {
        var s = el('span', '', m);
        if (i === 0 && !f.cls) s.title = NOT_SERVED_TITLE;
        meta.appendChild(s);
      });
      head.appendChild(meta);
      /* The view is read-only: Open in editor hands a safe text or asset file of the folder to the system's editor. */
      if (f.inFolder && canOpenInEditor(f.path)) {
        var ed = el('button', 'btn mf-open', 'Open in editor');
        ed.type = 'button';
        ed.title = 'Open this file in your editor; press Refresh in the Mods tab after you save it';
        ed.addEventListener('click', function () { act('openFile', fm.key + '\t' + f.path); });
        head.appendChild(ed);
      }
      pane.appendChild(head);
      var why = whyIncluded(f);
      if (why) {
        /* collapsed until asked for; open by itself for a file a published map would not carry */
        var det = el('details', 'mf-why' + (why.missing ? ' mf-why-missing' : ''));
        det.appendChild(el('summary', '', why.missing ? 'Not carried by a published map' : 'Why included'));
        det.appendChild(el('div', 'mf-why-text', why.text));
        if (why.chain.length > 1) {
          var chain = el('ol', 'mf-why-chain');
          why.chain.forEach(function (p) { chain.appendChild(el('li', '', p)); });
          det.appendChild(chain);
        }
        if (why.missing) det.open = true;
        pane.appendChild(det);
      }
      if (fm.hint && f.path === fm.want) pane.appendChild(el('div', 'mf-hint', fm.hint));
      var tx = fm.text && fm.asked === f.path ? fm.text : null;
      if (!f.text) pane.appendChild(el('div', 'mf-binary', 'A binary file: it has no text to show here.'));
      else if (!f.inFolder) pane.appendChild(el('div', 'mf-binary', "The mod's folder does not hold this file; Snapmap+ reads it from your install."));
      else if (!tx || tx.loading) pane.appendChild(el('div', 'mf-binary', 'Reading the file...'));
      else if (tx.error) pane.appendChild(el('div', 'mf-binary mods-error', tx.error));
      else {
        if (tx.productBlock) pane.appendChild(el('div', 'mf-hint', "Snapmap+ manages the mod's ID."));
        pane.appendChild(codeEditor(tx.text, 'Text of ' + fileLeaf(f.path), isScript(f.path)));
      }
      problemStrip(pane, (tx && tx.cause) || f.cause);
    }
    function onFilesResult(action, ok, message, data) {
      if (!fm.open) return;
      if (action === 'modFiles') {
        if (data && str(data.key) && str(data.key) !== fm.key) return;
        fm.loading = false;
        if (!ok) { fm.error = message || 'The files could not be read.'; renderFiles(); return; }
        fm.data = normFiles(data);
        var pick = fileOf(fm.want) ? fm.want : '';
        /* a folder asked for ("scripts/"): its file with a problem, else its first */
        if (!pick && /\/$/.test(fm.want)) {
          var under = fm.data.files.filter(function (f) { return f.path.toLowerCase().indexOf(fm.want.toLowerCase()) === 0; });
          under.forEach(function (f) { if (!pick && f.cause) pick = f.path; });
          if (!pick && under.length) pick = under[0].path;
        }
        fm.data.files.forEach(function (f) { if (!pick && f.cause) pick = f.path; });
        if (!pick && fileOf('mod.json')) pick = 'mod.json';
        if (!pick && fm.data.files.length) pick = fm.data.files[0].path;
        renderFiles();
        if (pick) selectFile(pick);
        return;
      }
      /* modFileText: a refusal does not name its file, so it answers the file last asked for. */
      if (!fm.asked || (data && str(data.path) && str(data.path) !== fm.asked)) return;
      fm.text = ok ? {text: str(data && data.text), productBlock: bool(data && data.productBlock), cause: str(data && data.cause)}
                   : {error: message || 'The file could not be read.'};
      renderFilePane();
    }
    function onFilesKey(e) {
      if (!fm.open) return;
      if (e.key === 'Escape') { if (e.preventDefault) e.preventDefault(); closeFiles(); return; }
      trapTab(e, byId('modsFilesHost'));
    }

    function trapTab(e, host) {
      if (e.key !== 'Tab' || !host || !host.querySelectorAll) return;
      var f = Array.prototype.filter.call(host.querySelectorAll('button, input, textarea, summary, [tabindex="0"]'),
        function (n) { return !n.disabled && n.offsetParent !== null; });
      if (!f.length) return;
      var first = f[0], last = f[f.length - 1], at = doc.activeElement;
      if (e.shiftKey && (at === first || !inside(host, at))) { e.preventDefault(); last.focus(); }
      else if (!e.shiftKey && (at === last || !inside(host, at))) { e.preventDefault(); first.focus(); }
    }

    function renderHead() {
      var badge = byId('modsBadge');
      if (badge) badge.textContent = String(model.mods.length);
      var n = attentionCount(), at = byId('modsAttnBtn');
      if (n === 0 && attnOnly) attnOnly = false;
      if (at) {
        clear(at);
        at.appendChild(icon('triangle-alert'));
        at.style.display = loaded && n > 0 ? '' : 'none';
        at.setAttribute('aria-pressed', attnOnly ? 'true' : 'false');
        at.className = 'btn icon icon-button mods-attn';
        at.title = plural(n, 'mod needs', 'mods need') + ' attention: ' + (attnOnly ? 'show every mod' : 'show only these');
        at.setAttribute('aria-label', at.title);
      }
      var rootLine = byId('modsRoot');
      if (rootLine) { rootLine.textContent = model.root; rootLine.title = 'Open the mods folder in Explorer: ' + model.root; }
    }

    function renderAll() {
      if (selectedKey && selectedKey !== CONTENT_KEY && !selectedMod()) selectedKey = '';
      if (reveal && selectedMod() && selectedKey === reveal) {
        openGroupsOf(selectedMod());
        reveal = '';
      }
      renderFilesTitle();
      renderHead();
      renderList();
      renderDetail();
      renderModal();
      renderButtons();
    }
    function setAttnOnly(on) {
      attnOnly = !!on && attentionCount() > 0;
      renderHead();
      renderList();
    }

    /* ---- requests */
    function act(action, arg) {
      if (busy) { env.toast('Another mods action is still running.', 'warn'); return false; }
      var m = actionMessage(action, arg);
      if (!m) return false;
      quiet = false;
      if (action !== 'openFolder' && action !== 'openFile') setBusy(action);
      env.post(m);
      return true;
    }
    function syncWatch() {
      var want = windowVisible && (sl.visible || modal.open || related);
      if (watching === want) return;
      watching = want;
      if (env.watch) env.watch(want);
    }
    function ensureLoaded() {
      if (loaded || waiting || busy || !windowVisible) return false;
      waiting = true;
      env.post({cmd: 'modsList'});
      return true;
    }
    /* Refresh, the one rescan: every changed folder is built again and the host follows with a fresh document. Quiet:
       its result shows only when it failed or a change still needs a restart or the next map open. */
    function refresh() {
      if (busy || waiting) return false;
      waiting = true;
      quiet = true;
      contentDue = true;
      setBusy('rescan');
      env.post(actionMessage('rescan'));
      if (!loaded) renderList();
      return true;
    }

    /* ---- messages */
    function onMods(d) {
      waiting = false;
      loaded = true;
      if (!d || d.data === null || d.data === undefined) {
        lastError = d && d.error ? str(d.error) : 'The mods list is unavailable.';
        model = normalize(null);
      } else {
        model = normalize(d.data);
        lastError = model.ok ? model.error : 'The mods list is unavailable.';
      }
      needsPaint = !windowVisible || !(sl.visible || modal.open || fm.open);
      if (!needsPaint) renderAll();
      else syncMapMenuItem();
      syncScriptPoll();
      if (contentDue && windowVisible && sl.visible) askContent();
      /* The page's other parts that read the mods (the Entities tab's script labels, the Settings modal's Mods page). */
      if (env.changed) env.changed();
      storageChanged();
    }
    function onResult(d) {
      var action = str(d.action), data = d.data && typeof d.data === 'object' ? d.data : {};
      var message = str(d.message || data.message), ok = d.ok === true || data.ok === true;
      /* The Files view's reads: answered to the modal only, never to the busy state or the status line. */
      if (has(READS, action)) { onFilesResult(action, ok, message, data); return true; }
      if (action === 'content') { onContentResult(ok, message, data); return true; }
      var wasQuiet = quiet && action === 'rescan';
      quiet = false;
      setBusy('');
      if (action === 'install' && data.cancelled) { setStatus('', ''); return; }
      /* The file work landed but the game did not take its part yet: Refresh brings it in. */
      if (d.applyPending) message = (message ? message + ' ' : '') + APPLY_PENDING_TEXT;
      if (wasQuiet) {
        /* A failed rescan is followed by a document unless the host cannot reach the backend at all. */
        waiting = false;
        if (!ok && !loaded) { loaded = true; lastError = message || 'The mods list is unavailable.'; renderAll(); }
        setStatus(message, ok ? (message ? 'ok' : '') : 'err');
        if (message) env.toast(message, ok ? 'ok' : 'err');
        return;
      }
      if (action === 'mapRemoveModPreview' || action === 'uninstallPreview') {
        var pv = ok ? normPreview(data.preview) : null;
        setStatus(pv ? '' : message, pv ? '' : 'err');
        if (!pv) { env.toast(message || 'The game could not say what this would change.', 'err'); return; }
        if (action === 'uninstallPreview') { modal.from = 'uninstall'; pv.action = 'uninstall'; }
        else pv.action = 'mapRemoveMod';
        modal.preview = pv;
        modal.page = 'confirm';
        if (!modal.open) openMap(undefined, true); else { renderModal(); if (modal.closeBtn && modal.closeBtn.focus) modal.closeBtn.focus(); }
        return;
      }
      setStatus(message, ok ? 'ok' : 'err');
      if (message) env.toast(message, ok ? 'ok' : 'err');
      if ((action === 'install' || action === 'addToMine') && ok && data.key) reveal = selectedKey = str(data.key);
      if (action === 'uninstall' && ok) { selectedKey = ''; modal.opener = byId('modsList'); }
      /* After the real action the modal shows the next document: the list, or nothing after an
         uninstall started from the details pane. A refusal goes back the same way. */
      if (action === 'mapRemoveMod' || action === 'uninstall') {
        if (modal.from === 'uninstall' || modal.from === 'details') closeMap();
        else if (modal.open) { modal.page = 'list'; modal.preview = null; renderModal(); }
      }
    }

    /* ---- wiring */
    function bind() {
      var on = function (id, ev, fn) { var n = byId(id); if (n) n.addEventListener(ev, fn); };
      /* Install: one Windows Open dialog for mod ZIPs and a mod folder's mod.json (the host's picker). */
      on('modsInstallBtn', 'click', function () { if (!busy) act('install'); });
      /* The mods folder: the foot's path opens it in Explorer. */
      on('modsRoot', 'click', function () { act('openFolder'); });
      on('modsRoot', 'keydown', function (e) {
        if (e.key === 'Enter' || e.key === ' ') { if (e.preventDefault) e.preventDefault(); act('openFolder'); }
      });
      /* Browse files, Publish and Uninstall are built into the details pane's hero card (renderHero), which wires
         their clicks (onFilesClick, onUninstallClick); there is nothing to bind to them here. */
      on('modsMapBtn', 'click', function () { openMap(byId('modsMapBtn')); });
      on('modsMapModal', 'keydown', onModalKey);
      on('modsMapModal', 'mousedown', function (e) { if (e.target === byId('modsMapModal')) closeMap(); });
      on('modsRefreshBtn', 'click', function () { refresh(); });
      on('modsFilesModal', 'keydown', onFilesKey);
      /* While the Files modal is open, Escape and Tab from anywhere in the page are its own, as the
         expanded Decl Text modal's Escape is (a key from inside reaches the modal's listener). */
      if (doc.addEventListener) doc.addEventListener('keydown', function (e) {
        if (fm.open && !inside(byId('modsFilesModal'), e.target)) onFilesKey(e);
      });
      on('modsFilesModal', 'mousedown', function (e) { if (e.target === byId('modsFilesModal')) closeFiles(); });
      on('modsAttnBtn', 'click', function () { setAttnOnly(!attnOnly); });
      on('modsFilter', 'input', function () { filter = str(byId('modsFilter').value); renderList(); });
      on('modsList', 'keydown', onListKey);
      /* The setting for scripts from downloaded maps: a checkbox item of the Settings menu, with its one sentence. */
      var sm = byId('menuScriptedMaps'), smNote = byId('menuScriptedMapsNote'), smLabel = byId('menuScriptedMapsLabel');
      if (smLabel) smLabel.textContent = SCRIPTED_MAPS_LABEL;
      if (smNote) smNote.textContent = SCRIPTED_MAPS_NOTE;
      if (sm) {
        sm.setAttribute('aria-checked', scriptedMaps ? 'true' : 'false');
        sm.title = SCRIPTED_MAPS_NOTE;
        sm.addEventListener('click', function () {
          scriptedMaps = !scriptedMaps;
          sm.setAttribute('aria-checked', scriptedMaps ? 'true' : 'false');
          if (env.saveSetting) env.saveSetting(SCRIPTED_MAPS_KEY, scriptedMaps);
        });
      }
      renderHead();
      renderButtons();
    }
    var scriptedMaps = true;
    /* The saved setting, read by the page at start. */
    function setScriptedMaps(on) {
      scriptedMaps = on !== false;
      var sm = byId('menuScriptedMaps');
      if (sm) sm.setAttribute('aria-checked', scriptedMaps ? 'true' : 'false');
    }

    return {
      bind: bind,
      show: function () {
        if (sl.visible) return;
        sl.visible = true;
        syncWatch();
        if (needsPaint) { renderAll(); needsPaint = false; }
        if (!content.known) contentDue = true;
        if (lastError && !model.ok) loaded = false;
        if (ensureLoaded() && !loaded) renderList();
        if (contentDue && !waiting && !busy) askContent();
        syncScriptPoll();
      },
      hide: function () { sl.visible = false; syncWatch(); syncScriptPoll(); },
      setWindowVisible: function (on) {
        windowVisible = on;
        syncWatch();
        syncScriptPoll();
        if (on && sl.visible && needsPaint) { renderAll(); needsPaint = false; }
        if (on && (sl.visible || modal.open || related)) ensureLoaded();
      },
      setRelated: function (on) {
        related = on;
        syncWatch();
        if (on) ensureLoaded();
      },
      setScriptedMaps: setScriptedMaps,
      /* The Entities tab: what a placed entity is to its mod's scripts (scriptEntityInfo), from the
         last document; ensureLoaded asks for one (no rescan) when none came yet. */
      scriptInfo: function (inherit, name) { return scriptEntityInfo(model.mods, inherit, name); },
      ensureLoaded: ensureLoaded,
      refresh: refresh,
      /* The Prefabs tab: a mod's state in the open map, by its namespace (mapState). */
      mapStateOf: function (salt) {
        var b = null, i;
        for (i = 0; i < model.mods.length && !b; i++) if (sameId(model.mods[i].salt, salt)) b = model.mods[i];
        return loaded ? mapState(model.map, b || {salt: salt, key: '', editorRows: 0, modules: 0, facts: null}) : null;
      },
      act: act,
      select: select,
      /* The Settings modal's Mods page: the mods folder and the map content, read and swept from there too. */
      storage: storageInfo,
      sweepContent: sweepContent,
      refreshStorage: refreshStorage,
      openFolder: function () { return act('openFolder'); },
      /* Show the Maps on this computer view (the page switches to the Mods tab first). */
      /* Settings' View maps: the content view, with the list's entry in sight (a filter for mods would hide it). */
      showContent: function () {
        var f = byId('modsFilter');
        if (filter || attnOnly) {
          filter = '';
          if (f) f.value = '';
          attnOnly = false;
          renderHead();
          renderList();
        }
        select(CONTENT_KEY);
        if (!content.known && !contentLoading) {
          if (!busy && !waiting) askContent();
          else contentDue = true;
        }
      },
      clearSelection: function () { if (selectedKey) select(''); },
      setAttentionOnly: setAttnOnly,
      openMap: function () { openMap(); },
      closeMap: closeMap,
      openFiles: function (key, want, hint) { openFiles(key, undefined, want, hint); },
      closeFiles: closeFiles,
      selectFile: selectFile,
      openNewMod: function () { openNewMod(); },
      /* the Workshop's list changed: the details pane's Publish button, inline recovery banner, and open This map modal follow it */
      repaint: function () { if (loaded && windowVisible && (sl.visible || modal.open)) renderAll(); else needsPaint = true; },
      onMessage: function (d) {
        if (!d || typeof d !== 'object') return false;
        if (d.kind === 'mods') { onMods(d); return true; }
        /* the Workshop window's answers are its own (mods_workshop.js) */
        if (d.kind === 'modsActionResult' && env.workshop && env.workshop.onResult(d)) return true;
        if (d.kind === 'modsActionResult') { onResult(d); return true; }
        if (d.kind === 'modsProgress') { if (busy && d.phase === 'game') setStatus(GAME_PHASE_TEXT, 'busy'); return true; }
        if (d.kind === 'modsScripts') { onScripts(d); return true; }
        return false;
      },
      state: function () {
        return {model: model, loaded: loaded, waiting: waiting, busy: busy, selectedKey: selectedKey, view: view, error: lastError,
                scripts: {polling: sl.timer !== null, visible: sl.visible, salt: sl.salt, lines: sl.lines.slice()},
                attentionOnly: attnOnly, closedGroups: Object.keys(closedGroups).filter(function (g) { return closedGroups[g]; }),
                modal: {open: modal.open, page: modal.page, from: modal.from, preview: modal.preview},
                files: {open: fm.open, key: fm.key, loading: fm.loading, error: fm.error, data: fm.data, selected: fm.sel,
                        text: fm.text, want: fm.want, hint: fm.hint}};
      }
    };
  }

  return {STATES: STATES, STATUS: STATUS, ACTIONS: ACTIONS, CONTENT_KEY: CONTENT_KEY, YOUR_MODS: YOUR_MODS, READY_TEXT: READY_TEXT, REFRESH_TEXT: REFRESH_TEXT,
          APPLY_PENDING_TEXT: APPLY_PENDING_TEXT,
          EMPTY_TEXT: EMPTY_TEXT, BORROWS_NOTE: BORROWS_NOTE, NEEDS_NOTE: NEEDS_NOTE, EDITOR_ONLY_NOTE: EDITOR_ONLY_NOTE,
          IN_MAP_TEXT: IN_MAP_TEXT, IN_MAP_GLYPH: IN_MAP_GLYPH, compareMods: compareMods,
          sameFilesText: sameFilesText, bareName: bareName, ADD_MINE_TITLE: ADD_MINE_TITLE, folderRuleText: folderRuleText,
          normalize: normalize, formatSize: formatSize, formatDate: formatDate, statusInfo: statusInfo, subText: subText,
          filterMods: filterMods, actionMessage: actionMessage, consequenceLines: consequenceLines, normPreview: normPreview,
          mapModStatus: mapModStatus, UNINSTALL_HEAD: UNINSTALL_HEAD, uninstallHead: uninstallHead, savedMapsText: savedMapsText,
          SCOPE: SCOPE, create: create, normContent: normContent, parseContentLine: parseContentLine, parseStorageLine: parseStorageLine, MAP_STATE: MAP_STATE, MAP_LINES: MAP_LINES, mapState: mapState, mapEntry: mapEntry,
          inMapState: inMapState, usesText: usesText, placeable: placeable, NOT_IN_MAP_GLYPH: NOT_IN_MAP_GLYPH,
          EDITOR_TWEAKS_TEXT: EDITOR_TWEAKS_TEXT, NOTHING_CHANGED_TEXT: NOTHING_CHANGED_TEXT,
          changeLines: changeLines, slotText: slotText, CLASH_KINDS: CLASH_KINDS, normClash: normClash, clashText: clashText,
          clashOption: clashOption, whyIncluded: whyIncluded, normRules: normRules, ruleTitle: ruleTitle, audienceText: audienceText, normMap: normMap, pathParts: pathParts, editParts: editParts, valueClass: valueClass, folderArg: folderArg,
          PATH_TITLES: PATH_TITLES,
          FILE_CLASSES: FILE_CLASSES, FILE_SOURCES: FILE_SOURCES, normFiles: normFiles,
          fileTree: fileTree, fileMeta: fileMeta, canOpenInEditor: canOpenInEditor,
          scriptLines: scriptLines, scriptRunText: scriptRunText, scriptEntityInfo: scriptEntityInfo,
          luaTokens: luaTokens, SCRIPT_RUN_TEXT: SCRIPT_RUN_TEXT, SCRIPT_LOG_NOTE: SCRIPT_LOG_NOTE, SCRIPT_LOG_EMPTY: SCRIPT_LOG_EMPTY,
          SCRIPT_DYNAMIC_TEXT: SCRIPT_DYNAMIC_TEXT, SCRIPT_POLL_MS: SCRIPT_POLL_MS,
          SCRIPTED_MAPS_KEY: SCRIPTED_MAPS_KEY, SCRIPTED_MAPS_LABEL: SCRIPTED_MAPS_LABEL, SCRIPTED_MAPS_NOTE: SCRIPTED_MAPS_NOTE};
})();

if (typeof module !== 'undefined' && module.exports) module.exports = modsTab;
