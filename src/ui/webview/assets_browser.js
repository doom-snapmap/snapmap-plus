/* assets_browser.js -- Declaration patcher and Assets tab / Apply-asset picker modal:
 * catalog fetch, tree and folder indexing, pins, Asset Workbench host, export menus,
 * carrier/apply/place rules, new-entity prefab staging, preview and sound audition.
 * Loaded into the WebView page and Node test sandboxes. Pure ASCII. */
  /* Patch displayed declaration text directly to preserve float spelling and make
   * changes visible and reversible. Skip strings when scanning braces. */

  function dpMatchBrace(s, open) {          /* index of the '}' closing the '{' at `open` */
    var depth = 0, inStr = false;
    for (var i = open; i < s.length; i++) {
      var c = s.charAt(i);
      if (inStr) { if (c === '"') inStr = false; continue; }
      if (c === '"') { inStr = true; continue; }
      if (c === '{') depth++;
      else if (c === '}' && --depth === 0) return i;
    }
    return -1;
  }
  /* Walk one block's DIRECT children, skipping nested blocks and strings. Calls back with the
   * key name and the index just past it. */
  function dpEachEntry(s, open, close, fn) {
    var i = open + 1, inStr = false;
    while (i < close) {
      var c = s.charAt(i);
      if (inStr) { if (c === '"') inStr = false; i++; continue; }
      if (c === '"') { inStr = true; i++; continue; }
      if (c === '{') { i = dpMatchBrace(s, i); if (i < 0) return; i++; continue; }
      var m = /^([A-Za-z_]\w*(?:\[\d+\])?)\s*=?\s*/.exec(s.slice(i, i + 96));
      if (m && (i === open + 1 || /[\s;}{]/.test(s.charAt(i - 1)))) {
        if (fn(m[1], i, i + m[0].length) === false) return;
        i += m[1].length;
        continue;
      }
      i++;
    }
  }
  function dpFindChild(s, open, close, key) {   /* direct child by name -> {at, after} or null */
    var hit = null;
    dpEachEntry(s, open, close, function (k, at, after) {
      if (k === key) { hit = {at: at, after: after}; return false; }
    });
    return hit;
  }
  function dpFindBlock(s, open, close, key) {   /* direct child that is a { } block */
    var h = dpFindChild(s, open, close, key);
    if (!h) return null;
    var o = s.indexOf('{', h.after - 1);
    if (o < 0) return null;
    var c = dpMatchBrace(s, o);
    return c < 0 ? null : {at: h.at, open: o, close: c};
  }
  function dpIndentOf(s, at) {                  /* the whitespace starting the line `at` sits on */
    var ls = s.lastIndexOf('\n', at - 1) + 1;
    var m = /^[ \t]*/.exec(s.slice(ls, at));
    return m ? m[0] : '\t';
  }
  // Insert before the brace itself if its line already contains a sibling.
  function dpInsertAt(s, open, close) {
    var line = s.lastIndexOf('\n', close) + 1;
    return line <= open || /\S/.test(s.slice(line, close)) ? close : line;
  }
  /* The indent one level inside a block: copy a sibling's, else add to the block's own. */
  function dpInnerIndent(s, open, close) {
    var inner = null;
    dpEachEntry(s, open, close, function (k, at) { inner = dpIndentOf(s, at); return false; });
    if (inner) return inner;
    var base = dpIndentOf(s, s.lastIndexOf('\n', open) + 1 === 0 ? open : open);
    return base + (base.indexOf('\t') >= 0 || base === '' ? '\t' : '    ');
  }

  /* Set `key = <literal>;` among a block's direct children -- replacing the existing line if there
   * is one, otherwise inserting just before the block's closing brace. */
  function dpSetScalar(s, open, close, key, literal) {
    var h = dpFindChild(s, open, close, key);
    if (h) {
      var end = s.indexOf(';', h.after);
      var nl  = s.indexOf('\n', h.after);
      if (end < 0 || (nl >= 0 && nl < end)) end = (nl < 0 ? close : nl) - 1;
      return s.slice(0, h.at) + key + ' = ' + literal + ';' + s.slice(end + 1);
    }
    var ind = dpInnerIndent(s, open, close);
    var lineStart = dpInsertAt(s, open, close);
    return s.slice(0, lineStart) + ind + key + ' = ' + literal + ';\n' + s.slice(lineStart);
  }
  /* Find `key = { }` among direct children, creating an empty one if absent. Returns the new text
   * plus the block's brace positions. */
  function dpEnsureBlock(s, open, close, key) {
    var b = dpFindBlock(s, open, close, key);
    if (b) return {text: s, open: b.open, close: b.close};
    var ind = dpInnerIndent(s, open, close);
    var lineStart = dpInsertAt(s, open, close);
    var ins = ind + key + ' = {\n' + ind + '}\n';
    var text = s.slice(0, lineStart) + ins + s.slice(lineStart);
    var o = text.indexOf('{', lineStart + ind.length + key.length);
    return {text: text, open: o, close: dpMatchBrace(text, o)};
  }

  /* renderParms is an INDEXED array: `num = N;` then item[0..N-1], each `{ parm = ..; value = ..; }`.
   * Replace the item whose parm is `parm` if there is one -- a second item with the same parm would
   * be ambiguous -- otherwise append item[num] and bump num. */
  function dpSetRenderParm(s, rmOpen, rmClose, parm, value) {
    var made = dpEnsureBlock(s, rmOpen, rmClose, 'renderParms');
    s = made.text;
    var open = made.open, close = made.close;

    var items = [], num = 0;
    dpEachEntry(s, open, close, function (k, at, after) {
      var im = /^item\[(\d+)\]$/.exec(k);
      if (im) items.push({idx: +im[1], at: at, after: after});
      else if (k === 'num') {
        var vm = /\s*(\d+)/.exec(s.slice(after));
        if (vm) num = +vm[1];
      }
    });
    for (var i = 0; i < items.length; i++) {
      var o = s.indexOf('{', items[i].after - 1);
      if (o < 0) continue;
      var c = dpMatchBrace(s, o);
      var p = dpFindChild(s, o, c, 'parm');
      if (!p) continue;
      var pm = /\s*"([^"]*)"/.exec(s.slice(p.after));
      if (pm && pm[1] === parm) return dpSetScalar(s, o, c, 'value', '"' + value + '"');
    }
    /* Not present -- append. The index is `num`, which is what the engine reads, not items.length:
     * they can disagree if a decl was hand-edited, and num is the authority. */
    var next = Math.max(num, items.length);
    var ind  = dpInnerIndent(s, open, close);
    var deep = ind + (ind.indexOf('\t') >= 0 ? '\t' : '    ');
    var lineStart = dpInsertAt(s, open, close);
    var block = ind + 'item[' + next + '] = {\n'
              + deep + 'parm = "' + parm + '";\n'
              + deep + 'value = "' + value + '";\n'
              + ind + '}\n';
    s = s.slice(0, lineStart) + block + s.slice(lineStart);
    /* re-locate the block: the insert moved its closing brace */
    var re = dpFindBlock(s, rmOpen, dpMatchBrace(s, rmOpen), 'renderParms');
    return dpSetScalar(s, re.open, re.close, 'num', String(next + 1));
  }

  /* Remove the matching renderParm, close indexed gaps, and update num. Rewrite
   * backward so changing string lengths cannot invalidate later offsets. */
  function dpRemoveRenderParm(s, rmOpen, parm) {
    var b = dpFindBlock(s, rmOpen, dpMatchBrace(s, rmOpen), 'renderParms');
    if (!b) return s;
    var items = [];
    dpEachEntry(s, b.open, b.close, function (k, at, after) {
      if (/^item\[\d+\]$/.test(k)) items.push({at: at, after: after});
    });
    var cutFrom = -1, cutTo = -1;
    for (var i = 0; i < items.length; i++) {
      var o = s.indexOf('{', items[i].after - 1);
      if (o < 0) continue;
      var c = dpMatchBrace(s, o);
      if (c < 0) continue;
      var p = dpFindChild(s, o, c, 'parm');
      if (!p) continue;
      var pm = /\s*"([^"]*)"/.exec(s.slice(p.after));
      if (!pm || pm[1] !== parm) continue;
      /* Cut whole LINES, so the entry leaves no blank line and no orphaned indent behind. */
      cutFrom = s.lastIndexOf('\n', items[i].at) + 1;
      cutTo = s.indexOf('\n', c);
      cutTo = (cutTo < 0) ? s.length : cutTo + 1;
      break;
    }
    if (cutFrom < 0) return s;
    s = s.slice(0, cutFrom) + s.slice(cutTo);

    var b2 = dpFindBlock(s, rmOpen, dpMatchBrace(s, rmOpen), 'renderParms');
    if (!b2) return s;
    var keys = [];
    dpEachEntry(s, b2.open, b2.close, function (k, at) {
      if (/^item\[\d+\]$/.test(k)) keys.push({at: at, len: k.length});
    });
    for (var j = keys.length - 1; j >= 0; j--)
      s = s.slice(0, keys[j].at) + 'item[' + j + ']' + s.slice(keys[j].at + keys[j].len);

    var b3 = dpFindBlock(s, rmOpen, dpMatchBrace(s, rmOpen), 'renderParms');
    return dpSetScalar(s, b3.open, b3.close, 'num', String(keys.length));
  }

  /* The whole decl is one `edit = { }`; some entities' text is just the braces' contents. Return
   * the edit block's braces, creating the wrapper if the text is empty. */
  function dpEditBlock(s) {
    var end = s.length;
    var b = dpFindBlock(s, -1, end, 'edit');
    if (b) return {text: s, open: b.open, close: b.close};
    var o = s.indexOf('{');
    if (o >= 0) { var c = dpMatchBrace(s, o); if (c > 0) return {text: s, open: o, close: c}; }
    var text = 'edit = {\n}\n';
    return {text: text, open: text.indexOf('{'), close: dpMatchBrace(text, text.indexOf('{'))};
  }

  /* Write several scalars into ONE nested block of `edit`. The block is re-resolved before every
   * write because dpSetScalar returns text, not offsets, so every position shifts under it. */
  function dpSetInBlock(s, blockKey, pairs) {
    for (var i = 0; i < pairs.length; i++) {
      var e = dpEditBlock(s);
      var b = dpEnsureBlock(e.text, e.open, e.close, blockKey);
      s = dpSetScalar(b.text, b.open, b.close, pairs[i][0], pairs[i][1]);
    }
    return s;
  }

  /* Build the patched decl for one carrier. Returns null when the carrier cannot be written. */
  /* Virtual mapping needs a virtual-textured carrier; a new blocking volume
   * inherits entitybase, which cannot display it. */
  var VM_BLOCK_MATERIAL = 'material/snapmap/dynamic_block_textured';

  // All stock hotSpot atlases share this directory. Some unrelated icons
  // and effects also have "hotspot" in their filenames.
  var HOTSPOT_MODEL = 'industrial/metal_panels_darkgrey.hotspot';
  var BLOCK_MODEL = 'models/mapobjects/snapmaps/box_trigger.lwo';
  function abHotspot(name, extra) {
    return /(^|[\\/])hotspots[\\/]/i.test(name) || !!(extra && extra.hotspot);
  }

  function dpApply(decl, type, carrier, name, rect, extra) {
    var e = dpEditBlock(decl || '');
    var s = e.text, open = e.open, close = e.close;

    if (carrier === 'stamp') return dpSetScalar(s, open, close, 'material', neStr(name));

    if (extra && extra.blocking && (carrier === 'cm' || carrier === 'vm')) {
      if (carrier === 'cm' && abHotspot(name, extra))
        return dpSetInBlock(s, 'renderModelInfo', [['model', neStr(HOTSPOT_MODEL)], ['customMaterial', neStr(name)]]);
      var block = dpFindBlock(s, open, close, 'renderModelInfo');
      var model = block && dpFindChild(s, block.open, block.close, 'model');
      if (model && /^"[^"]+\.hotspot"/i.test(s.slice(model.after, block.close))) {
        // The old atlas cannot host virtualmapping. Restore the stock box
        // and its texture carrier together without changing scale or collision.
        var reset = [['model', neStr(BLOCK_MODEL)]];
        if (carrier === 'vm') reset.push(['customMaterial', neStr(VM_BLOCK_MATERIAL)]);
        s = dpSetInBlock(s, 'renderModelInfo', reset);
        close = dpMatchBrace(s, open);
      }
    }

    /* customMaterial and model both live in renderModelInfo, which is created when missing --
     * absence does NOT mean the entity cannot render (a trigger legitimately can), and the engine
     * refuses the save if it really is wrong. */
    /* By-name materials may not use the triplanar program that reads ramp1 and
     * bloommaskscale. Those controls belong to the Virtual Mapping carrier. */
    if (carrier === 'cm' || carrier === 'm') {
      var rm = dpEnsureBlock(s, open, close, 'renderModelInfo');
      return dpSetScalar(rm.text, rm.open, rm.close,
                         carrier === 'cm' ? 'customMaterial' : 'model', '"' + name + '"');
    }
    if (carrier === 'vm') {
      if (!rect) return null;
      var rm2 = dpEnsureBlock(s, open, close, 'renderModelInfo');
      /* When renderModelInfo has no customMaterial yet (e.g. applying Virtual Mapping
       * to a placed _world.bmodel or idProp_Coop prop), supply dynamic_block_textured
       * while preserving any explicit custom triplanar material already present. */
      if (!dpFindChild(rm2.text, rm2.open, rm2.close, 'customMaterial')) {
        var withCm = dpSetScalar(rm2.text, rm2.open, rm2.close, 'customMaterial', '"' + VM_BLOCK_MATERIAL + '"');
        var eCm = dpEditBlock(withCm);
        rm2 = dpEnsureBlock(eCm.text, eCm.open, eCm.close, 'renderModelInfo');
      }
      /* (w, h, x, y) / 245760 -- verified against a known atlas rect. */
      var v = '{ ' + [rect.w, rect.h, rect.x, rect.y]
              .map(function (n) { return String(n / 245760); }).join(', ') + ' }';
      var out = dpSetRenderParm(rm2.text, rm2.open, rm2.close, 'virtualmapping', v);
      /* Write only supplied companion values. Re-resolve block bounds after each
       * edit because previous writes can shift them. */
      var pairs = [];
      if (extra && extra.ramp)  pairs.push(['ramp1', extra.ramp]);
      if (extra && extra.bloom) pairs.push(['bloommaskscale', extra.bloom]);
      for (var pi = 0; pi < pairs.length; pi++) {
        var e2 = dpEditBlock(out);
        var rmN = dpEnsureBlock(e2.text, e2.open, e2.close, 'renderModelInfo');
        out = dpSetRenderParm(rmN.text, rmN.open, rmN.close, pairs[pi][0], pairs[pi][1]);
      }
      /* No ramp removes the existing value. Do it last, after other offset-changing edits. */
      if (extra && extra.rampRemove) {
        var e3 = dpEditBlock(out);
        var rmR = dpEnsureBlock(e3.text, e3.open, e3.close, 'renderModelInfo');
        out = dpRemoveRenderParm(rmR.text, rmR.open, 'ramp1');
      }
      return out;
    }
    /* clipModelName belongs inside clipModelInfo. Preserve the inherited type;
     * CLIPMODEL_AUTO accepts an explicit named model. */
    if (carrier === 'cl')
      return dpSetInBlock(decl || '', 'clipModelInfo', [['clipModelName', '"' + name + '"']]);
    /* A module writes BOTH halves: the geometry, then the collision derived from its path. */
    if (carrier === 'mod') {
      var clip = abModuleClip(name);
      if (!clip) return null;
      var withModel = dpSetInBlock(decl || '', 'renderModelInfo', [['model', '"' + name + '"']]);
      return dpApply(withModel, type, 'cl', clip, null);
    }
    var flat = {f: 'fxDecl', s: 'sound', p: 'particleSystem', li: 'lightMaterial'}[carrier];
    if (flat) return dpSetScalar(s, open, close, flat, '"' + name + '"');
    return null;
  }

  /* Shared asset catalogs back two independent views: the Assets tab and entity
   * modal. Apply patches and saves the selected entity's displayed declaration. */

  /* Backend SH_ASSET_* IDs must match snapmap_plus_iface.h. Reference-only
   * types can be browsed and copied but have no Apply carrier. */
  /* Deliberately NOT an AB_TYPES row: it is a qualifier on Materials, not a category to browse.
   * Must match SH_ASSET_VTONLY in src/common/snapmap_plus_iface.h. */
  var AB_KIND_VTONLY = 12;
  /* Soundbank rows arrive as event|bank and supply sound-folder grouping. */
  var AB_KIND_SNDBANK = 13;
  /* Qualifiers, like VTONLY: Lights rows that exist only as a lightatlas resource (no light material
   * to apply), and Models rows that are staticParticleModel meshes (no model field takes them).
   * Must match SH_ASSET_LIGHTATLAS and SH_ASSET_PARTMESH. */
  var AB_KIND_LIGHTATLAS = 47;
  var AB_KIND_PARTMESH = 48;
  /* Request flags on a backend kind: read the SnapMap row or the Campaign row of a name. */
  var AB_FLAG_SNAPMAP = 0x100, AB_FLAG_CAMPAIGN = 0x200;

  /* Explorer order. Rows with group:'gameplay' sit in the collapsible Gameplay & Logic folder after
   * the top-level catalogs; the rest are top level. `kind` is the backend SH_ASSET_* id. */
  var AB_GROUPS = [{id:'gameplay', label:'Gameplay & Logic'}];
  var AB_TYPES = [
    {id:'material',  kind:0, label:'Materials', icon:'swatch-book', tone:'violet'},
    {id:'model',     kind:2, label:'Models', icon:'box', tone:'blue'},
    {id:'module',    kind:9, label:'Modules', icon:'layers', tone:'module'},
    {id:'sound',     kind:3, label:'Sounds', icon:'volume-2', tone:'teal'},
    {id:'fx',        kind:4, label:'FX', icon:'sparkles', tone:'violet'},
    {id:'particle',  kind:5, label:'Particles', icon:'flame', tone:'rust'},
    {id:'bmodel',    kind:10, label:'Brush models', icon:'package', tone:'rust'},
    {id:'clipmodel', kind:11, label:'Clip models', icon:'shield', tone:'teal'},
    {id:'image',     kind:1, label:'Images', icon:'image', tone:'green',
      guide:'Copy the image path to use it in a material in your mod.'},
    {id:'decal',     kind:6, label:'Decal atlases', icon:'grid', tone:'green',
      guide:'This sheet contains several decals. Choose an individual decal under Materials to apply it.'},
    {id:'light',     kind:16, label:'Lights', icon:'sun', tone:'gold'},
    {id:'swf',       kind:15, label:'SWF / Flash', icon:'film', tone:'violet',
      guide:'Copy the movie path to use it on a screen in your mod.'},
    {id:'animation', kind:19, label:'Animations', icon:'circle-play', tone:'green',
      guide:'Copy the animation path for a model or script in your mod.'},
    {id:'env',       kind:20, label:'Environments', icon:'cloud-fog', tone:'teal',
      guide:'Copy the environment name to reference its fog, sky and lighting setup in your mod.'},
    {id:'skin',      kind:21, label:'Skins', icon:'shirt', tone:'violet',
      guide:'Copy the skin name to swap the materials of a model in your mod.'},
    {id:'ribbon',    kind:22, label:'Ribbons', icon:'spline', tone:'rust',
      guide:'Copy the ribbon name for a trail or beam effect in your mod.'},
    {id:'flare',     kind:23, label:'Flares', icon:'aperture', tone:'gold',
      guide:'Copy the flare name for a light glow in your mod.'},
    {id:'ebolt',     kind:24, label:'Electric bolts', icon:'zap', tone:'blue',
      guide:'Copy the bolt name for an electric arc effect in your mod.'},
    {id:'icon',      kind:25, label:'Icons', icon:'sticker', tone:'green',
      guide:'Copy the icon name for a Toybox tile, a custom icon or a reticle in your mod.'},
    {id:'font',      kind:26, label:'Fonts', icon:'type', tone:'blue',
      guide:'Copy the font name for text on a screen in your mod.'},
    {id:'video',     kind:27, label:'Videos', icon:'clapperboard', tone:'violet',
      guide:'Copy the video path to play it on a screen in your mod.'},
    {id:'snapDef',   kind:7, label:'Editor defs', icon:'sliders', tone:'blue', group:'gameplay',
      guide:'Copy the editor ID or a property ID for a Toybox tile in your mod.'},
    {id:'entityDef', kind:8, label:'Entity defs', icon:'braces', tone:'violet', group:'gameplay'},
    {id:'weapon',    kind:18, label:'Weapons', icon:'crosshair', tone:'rust', group:'gameplay',
      guide:'Copy the weapon name to reference it in your mod.'},
    {id:'projectile',kind:17, label:'Projectiles', icon:'target', tone:'rust', group:'gameplay',
      guide:'Copy the projectile name for a weapon in your mod.'},
    {id:'perk',      kind:14, label:'Perks', icon:'award', tone:'gold', group:'gameplay',
      guide:'Copy the perk name to grant it through your map logic.'},
    {id:'ammo',      kind:28, label:'Ammo', icon:'battery-full', tone:'gold', group:'gameplay',
      guide:'Copy the ammo name to reference it from a weapon or pickup in your mod.'},
    {id:'upgrade',   kind:29, label:'Upgrades', icon:'arrow-up', tone:'green', group:'gameplay',
      guide:'Copy the upgrade name to grant it through your map logic.'},
    {id:'damage',    kind:30, label:'Damage', icon:'heart-crack', tone:'rust', group:'gameplay',
      guide:'Copy the damage name for a hazard, weapon or projectile in your mod.'},
    {id:'explosion', kind:31, label:'Explosions', icon:'bomb', tone:'rust', group:'gameplay',
      guide:'Copy the explosion name for a projectile or breakable in your mod.'},
    {id:'statusEffect', kind:32, label:'Status effects', icon:'activity', tone:'teal', group:'gameplay',
      guide:'Copy the status effect name to apply it through your map logic.'},
    {id:'throwable', kind:33, label:'Throwables', icon:'hand', tone:'rust', group:'gameplay',
      guide:'Copy the throwable name for an equipment slot in your mod.'},
    {id:'inventory', kind:34, label:'Inventory items', icon:'backpack', tone:'gold', group:'gameplay',
      guide:'Copy the item name to give it through your map logic.'},
    {id:'lootDrop',  kind:35, label:'Loot drops', icon:'gift', tone:'gold', group:'gameplay',
      guide:'Copy the loot drop name for a demon or container in your mod.'},
    {id:'encounter', kind:36, label:'Encounters', icon:'swords', tone:'rust', group:'gameplay',
      guide:'Copy the encounter name to reference its waves in your mod.'},
    {id:'callout',   kind:37, label:'Callouts', icon:'megaphone', tone:'teal', group:'gameplay',
      guide:'Copy the callout name for an announcer line in your mod.'},
    {id:'screenShake', kind:38, label:'Screen shakes', icon:'move', tone:'blue', group:'gameplay',
      guide:'Copy the shake name for an impact or event in your mod.'},
    {id:'rumble',    kind:39, label:'Rumble', icon:'vibrate', tone:'blue', group:'gameplay',
      guide:'Copy the rumble name for controller feedback in your mod.'},
    {id:'table',     kind:40, label:'Tables', icon:'table', tone:'green', group:'gameplay',
      guide:'Copy the table name for a curve or color ramp in your mod.'},
    {id:'impact',    kind:41, label:'Impact effects', icon:'circle-dot', tone:'rust', group:'gameplay',
      guide:'Copy the impact effect name for a projectile in your mod.'},
    {id:'breakable', kind:42, label:'Breakables', icon:'hammer', tone:'rust', group:'gameplay',
      guide:'Copy the breakable name for a destructible prop in your mod.'},
    {id:'sync',      kind:43, label:'Sync interactions', icon:'handshake', tone:'violet', group:'gameplay',
      guide:'Copy the sync interaction name for a glory kill or paired animation in your mod.'},
    {id:'gore',      kind:44, label:'Gore', icon:'droplet', tone:'rust', group:'gameplay',
      guide:'Copy the gore name for wounds and dismemberment in your mod.'},
    {id:'ai',        kind:45, label:'AI & Factions', icon:'brain', tone:'violet', group:'gameplay',
      guide:'Copy the AI or faction name for a demon in your mod.'},
    {id:'skeleton',  kind:46, label:'Skeletons & Ragdolls', icon:'bone', tone:'blue', group:'gameplay',
      guide:'Copy the skeleton or ragdoll name for a model in your mod.'}
  ];


  /* Pair palette module geometry with its collision file:
   * maps/modules/palettes/mega_blessed/<family>/<name>.bmodel
   * maps/modules/<family>/<name>/_combo/world.bcm
   * Return null for non-module paths. */
  function abModuleClip(path) {
    var m = /^maps\/modules\/palettes\/mega_blessed\/([^\/]+)\/(.+)\.bmodel$/i.exec(path || '');
    return m ? 'maps/modules/' + m[1] + '/' + m[2] + '/_combo/world.bcm' : null;
  }
  /* Pair palette module geometry with its SnapMap module decl name for Blueprint placement:
   * maps/modules/palettes/mega_blessed/<family>/<name>.bmodel -> maps/modules/<family>/<name>.decl */
  function abCustomModule(path) {
    var decl = abModuleDecl(path);
    return !!decl && /^maps\/modules\/mods\/[^/]+\/.+\.decl$/i.test(decl);
  }
  function abModuleDecl(path) {
    var m = /^maps\/modules\/palettes\/mega_blessed\/([^\/]+)\/(.+)\.bmodel$/i.exec(path || '');
    return m ? 'maps/modules/' + m[1] + '/' + m[2] + '.decl' : null;
  }
  function abType(id) {
    for (var i = 0; i < AB_TYPES.length; i++) if (AB_TYPES[i].id === id) return AB_TYPES[i];
    return null;
  }
  var AB_MAX_HITS = 400;              /* cap the filter result DOM; the filter is what narrows */

  /* Cross-platform texture rectangles from a contributor-tested library; unlisted rectangles stay unknown,
   * so add entries only with platform evidence. Identity is the rectangle, whether or not SnapMap has a
   * named decl. Format: name|w|h|x|y|hasDecl; virtualmapping = (w,h,x,y) / 245760. */
  var AB_XPLAT_RAW = [
    'material/snapmap/dynamic_block_textured_hell_cave_facade|3840|3840|88320|138240|1',
    'models/mapobjects/ca/ca_mp_sacrilegious/ca_hell_hellsack_flat|3840|3840|92160|203520|0',
    'models/mapobjects/hell_terrain/cave_facade_b|3840|3840|15360|203520|0',
    'models/mapobjects/hell_terrain/cave_facade|3840|3840|19200|138240|1',
    'models/mapobjects/prop/jump_pads/jump_pad_templar_tile|3840|3840|7680|199680|0',
    'models/mapobjects/templar/vortex_arch|960|3840|66240|195840|0',
    'models/maps/game/dlc_3/mp_boneyard/egg_sack_pile|1920|1920|99840|228480|0',
    'models/monsters/cacodemon/cacodemon_e_eye_mp|120|120|7200|189120|1',
    'models/monsters/cyberdemon/cyberdemon_eyes|960|960|52800|13440|1',
    'mp/wires/mp_ca_wires_01|1920|1920|67200|224640|1',
    'textures/biomechanic/metal_tile_floor_01|1920|1920|15360|190080|0',
    'textures/biomechanic/pipe_red_01|240|1920|5040|192000|1',
    'textures/biomechanic/red_tile_01|1920|1920|17280|190080|1',
    'textures/biomechanic/tan_tile_01|1920|1920|19200|190080|1',
    'textures/bluecollar/walls/bc_panels_steel|3840|3840|153600|161280|1',
    'textures/bone/boneyard/by_bone_ground_01|3840|3840|69120|215040|0',
    'textures/bone/boneyard/by_bone_wall_01|3840|3840|111360|211200|0',
    'textures/bone/decay|1920|1920|96000|224640|0',
    'textures/bone/id_bone_ivory|1920|1920|97920|224640|0',
    'textures/ca/blockout/walls/beige|240|240|7200|189360|0',
    'textures/ca/blockout/walls/grey_3_white|240|240|7440|189120|0',
    'textures/common/red|120|120|66600|214680|0',
    'textures/exterior/pipes/ext_pipe_huge_copper|960|7680|77760|15360|0',
    'textures/exterior/pipes/pc_ext_pipe_huge_steel|960|7680|76800|15360|0',
    'textures/exterior/trims_steel_ext|3840|3840|119040|7680|0',
    'textures/exterior/walls/wall_tiles_04_drk_02|3840|3840|107520|0|0',
    'textures/gore/boneyard/by_gore_ground_01|3840|3840|107520|211200|0',
    'textures/gore/boneyard/by_gore_ground_02|3840|3840|111360|207360|0',
    'textures/gore/boneyard/by_gore_wall_01|3840|1920|80640|238080|0',
    'textures/gore/boneyard/by_gore_wall_02|3840|3840|107520|207360|0',
    'textures/gore/boneyard/by_gore_wall_03|3840|3840|111360|203520|0',
    'textures/gore/boneyard/by_meat_01|1920|1920|96000|226560|0',
    'textures/gore/egg_skin|3840|3840|107520|203520|0',
    'textures/gore/sinue|960|3840|66240|192000|0',
    'textures/gore/tendril_floor|3840|3840|111360|199680|0',
    'textures/gore/tendril_lrg|1920|3840|67200|195840|0',
    'textures/gore/tendril_tile|3840|3840|107520|199680|0',
    'textures/hell_ext/walls/stone_wall_02_tile_tall|1920|1920|49920|128640|1',
    'textures/hell_ext/walls/stone_wall_02|1920|1920|51840|128640|1',
    'textures/industrial/catwalks/catwalk01_top_256_dirty|7680|7680|153600|184320|0',
    'textures/industrial/catwalks/catwalk01_top_256|7680|7680|168960|176640|1',
    'textures/industrial/floors/gratefloor_t_junction_centers_iwk|3840|3840|149760|203520|0',
    'textures/industrial/greeble_panels_darker_grey_ind_drk|3840|3840|11520|207360|1',
    'textures/industrial/walls/metal_tiles_lrg_drk|3840|3840|157440|157440|1',
    'textures/industrial/walls/panel_maint_1_cyan|3840|3840|111360|7680|1',
    'textures/industrial/walls/panel_maint_1_darkgrey_darker|3840|3840|7680|211200|1',
    'textures/industrial/walls/panel_maint_1_yellow|3840|3840|19200|211200|0',
    'textures/mp/mp_cataclysm/cable_bundle_01_blue|1920|3840|67200|199680|1',
    'textures/mp/mp_cataclysm/cable_bundle_01_red|1920|3840|53760|130560|1',
    'textures/mp/mp_graphite/ca_mp_graphite_elevator_trim|3840|3840|119040|103680|1',
    'textures/mp/mp_graphite/ca_mp_graphite_hangar_panels_01|3840|3840|142080|0|0',
    'textures/pipes/ind_pipe_huge_grey|960|7680|222720|122880|1',
    'textures/skies/dlc1/hell/hell_buildings/brick_top|960|480|6720|128160|0',
    'textures/skies/dlc2/cliff_kit/gears|120|120|7320|189240|0',
    'textures/skies/dlc2/cliff_kit/vista_cliff_wall|3840|3840|11520|211200|0',
    'textures/skies/dlc2/cliff_kit/wood|120|120|7200|189240|0',
    'textures/skies/dlc3/outbreak/ob_ship_lights_engine|120|120|66840|214560|0',
    'textures/skies/dlc3/outbreak/ob_ship_lights_small|480|120|66240|214560|0',
    'textures/skies/dlc3/outbreak/ob_vista_ship_haul|1920|1920|113280|226560|0',
    'textures/skies/dlc3/outbreak/ob_vista_ship_paint|1920|1920|111360|228480|0',
    'textures/skies/dlc3/outbreak/ob_vistaship_haul_black|120|120|66840|214320|0',
    'textures/skies/dlc3/outbreak/ob_vistaship_haul_smooth|1920|1920|92160|230400|0',
    'textures/skies/dlc3/outbreak/ob_vistaship_haul_white|1920|1920|103680|232320|0',
    'textures/skies/dlc3/vortex/vortex_brick_detail|3840|1920|111360|190080|0',
    'textures/skies/dlc3/vortex/vortex_brick|3840|3840|76800|226560|0',
    'textures/skies/dlc3/vortex/vortex_marble_trim|1920|1920|111360|232320|0',
    'textures/skies/dlc3/vortex/vortex_metal|3840|1920|72960|190080|0',
    'textures/skies/mars_terrain/mars_dunes|3840|3840|88320|49920|0',
    'textures/snapmaps/snapedit_logic_model_icon_bg|3840|3840|215040|11520|1',
    'textures/swatches/mp_molten/ind_molten_dark_gray|480|480|6720|189600|0',
    'textures/swatches/mp_molten/ind_molten_green|480|480|7200|189600|0',
    'textures/swatches/mp_outbreak/outbreak_blk|1920|1920|107520|236160|0',
    'textures/swatches/mp_outbreak/outbreak_blu|1920|1920|109440|236160|0',
    'textures/swatches/mp_outbreak/outbreak_drkgry|1920|1920|97920|238080|0',
    'textures/swatches/mp_outbreak/outbreak_green|1920|1920|96000|238080|0',
    'textures/swatches/mp_outbreak/outbreak_gry|1920|1920|94080|238080|0',
    'textures/swatches/mp_outbreak/outbreak_org|1920|1920|92160|238080|0',
    'textures/swatches/mp_outbreak/outbreak_red|1920|1920|107520|215040|0',
    'textures/swatches/mp_outbreak/outbreak_tan|1920|1920|99840|234240|0',
    'textures/swatches/mp_outbreak/outbreak_wht|1920|1920|99840|236160|0',
    'textures/templar/banners_02|1920|1920|103680|234240|0',
    'textures/templar/banners|1920|1920|97920|128640|0',
    'textures/templar/brick01|3840|3840|99840|142080|0',
    'textures/templar/brick02|3840|3840|103680|138240|0',
    'textures/templar/cave_facade|3840|3840|69120|234240|0',
    'textures/templar/column_02_dark_marble|3840|3840|72960|230400|0',
    'textures/templar/floor|1920|1920|113280|149760|0',
    'textures/templar/glass_stain|1920|1920|115200|144000|0',
    'textures/templar/gold_bright_01_hotspot|1920|1920|103680|236160|0',
    'textures/templar/gold_dull_01_hotspot|1920|1920|113280|232320|0',
    'textures/templar/gold_smooth_01_hotspot|1920|1920|107520|234240|0',
    'textures/templar/grate|960|960|88320|148800|0',
    'textures/templar/metal01|1920|1920|105600|128640|0',
    'textures/templar/metal_dull|1920|1920|92160|128640|0',
    'textures/templar/metal_trim_clock|3840|1920|99840|140160|0',
    'textures/templar/metal_trim_dull|3840|1920|111360|128640|0',
    'textures/templar/metal_trim|3840|1920|84480|151680|0',
    'textures/templar/metal_vortex_brass|1920|1920|109440|234240|0',
    'textures/templar/releif_marble_dark|3840|3840|84480|222720|0',
    'textures/templar/releif_marble_white|3840|3840|76800|234240|0',
    'textures/templar/releif_marble|3840|3840|88320|222720|0',
    'textures/templar/releif_sandstone|3840|3840|107520|145920|0',
    'textures/templar/releif|3840|3840|92160|145920|0',
    'textures/templar/rocks_vortex|1920|1920|105600|236160|0',
    'textures/templar/rocks|1920|1920|115200|134400|0',
    'textures/templar/rubble_01_vortex|1920|1920|109440|232320|0',
    'textures/templar/rubble_01|1920|1920|107520|128640|0',
    'textures/templar/stairs|3840|3840|76800|153600|0',
    'textures/templar/stone01_brown|1920|1920|103680|136320|0',
    'textures/templar/stone01_vortex_dark|1920|1920|109440|230400|0',
    'textures/templar/stone01_vortex|1920|1920|107520|232320|0',
    'textures/templar/stone01|1920|1920|94080|128640|0',
    'textures/templar/stone_floor|3840|3840|103680|142080|0',
    'textures/templar/stone_wall_01_hotspot_gold|1920|1920|107520|230400|0',
    'textures/templar/stone_wall_01_hotspot_marble|1920|1920|105600|238080|0',
    'textures/templar/stone_wall_01_hotspot_wide_gold|1920|1920|103680|238080|0',
    'textures/templar/stone_wall_01_hotspot_wide|1920|1920|115200|132480|0',
    'textures/templar/stone_wall_01_hotspot|1920|1920|111360|140160|0',
    'textures/templar/stone_wall_01_marble|1920|1920|101760|238080|0',
    'textures/templar/stone_wall_01_sandstone_hotspot_wide|1920|1920|107520|140160|0',
    'textures/templar/stone_wall_01_sandstone_hotspot|1920|1920|109440|142080|0',
    'textures/templar/stone_wall_02_hotspot_marble_dark|1920|1920|111360|215040|0',
    'textures/templar/stone_wall_02_hotspot_marble_white|1920|1920|109440|216960|0',
    'textures/templar/stone_wall_02_hotspot_marble|1920|1920|99840|238080|0',
    'textures/templar/stone_wall_02_hotspot_wide_gold|1920|1920|67200|220800|0',
    'textures/templar/stone_wall_02_hotspot_wide_marble_dark|1920|1920|103680|228480|0',
    'textures/templar/stone_wall_02_hotspot_wide_marble_white|1920|1920|105600|226560|0',
    'textures/templar/stone_wall_02_hotspot_wide_marble|1920|1920|105600|228480|0',
    'textures/templar/stone_wall_02_hotspot_wide|1920|1920|115200|128640|0',
    'textures/templar/stone_wall_02_hotspot|1920|1920|107520|142080|0',
    'textures/templar/stone_wall_02_marble_dark_dirt|1920|1920|99840|226560|0',
    'textures/templar/stone_wall_02_marble_dark|1920|1920|101760|228480|0',
    'textures/templar/stone_wall_02_marble_dirt|1920|1920|103680|224640|0',
    'textures/templar/stone_wall_02_marble_white_dirt|1920|1920|103680|222720|0',
    'textures/templar/stone_wall_02_marble_white|1920|1920|105600|222720|0',
    'textures/templar/stone_wall_02_marble|1920|1920|103680|226560|0',
    'textures/templar/stone_wall_02_sandstone_hotspot_wide|1920|1920|113280|140160|0',
    'textures/templar/stone_wall_02_sandstone_hotspot|1920|1920|109440|140160|0',
    'textures/templar/stone_wall_02_sandstone_vortex_hotspot_wide|1920|1920|96000|228480|0',
    'textures/templar/stone_wall_02_sandstone_vortex_hotspot|1920|1920|101760|222720|0',
    'textures/templar/stone_wall_02_tiling_sandstone_dark|1920|1920|115200|213120|0',
    'textures/templar/stone_wall_02_tiling_sandstone|1920|1920|67200|218880|0',
    'textures/templar/stone_wall_03_hotspot_marble_dark|1920|1920|115200|209280|0',
    'textures/templar/stone_wall_03_hotspot_marble_white|1920|1920|115200|207360|0',
    'textures/templar/stone_wall_03_hotspot_marble|1920|1920|115200|211200|0',
    'textures/templar/stone_wall_03_hotspot_wide_marble_dark|1920|1920|115200|203520|0',
    'textures/templar/stone_wall_03_hotspot_wide_marble_white|1920|1920|115200|201600|0',
    'textures/templar/stone_wall_03_hotspot_wide_marble|1920|1920|115200|205440|0',
    'textures/templar/templar_wood|3840|3840|96000|138240|0',
    'textures/templar/trim_01_sandstone|3840|1920|111360|138240|0',
    'textures/templar/trim_01|3840|1920|99840|138240|0',
    'textures/templar/trim_02_sandstone|3840|1920|103680|134400|0',
    'textures/templar/trim_02|3840|1920|84480|149760|0',
    'textures/templar/vortex/bricks_marble_large_01_bright|3840|3840|88320|226560|0',
    'textures/templar/vortex/bricks_marble_large_01_dark|3840|3840|69120|230400|0',
    'textures/templar/vortex/bricks_marble_large_01|3840|3840|84480|226560|0',
    'textures/templar/vortex/keystone_large_01|3840|3840|72960|234240|0',
    'textures/templar/vortex/rocks_sandstone_small_01|1920|1920|67200|230400|0',
    'textures/templar/vortex/shrine_column_large_01|3840|3840|76800|230400|0',
    'textures/templar/vortex/shrine_crate_small_01|1920|1920|103680|220800|0',
    'textures/templar/vortex/shrine_inset_large_01|3840|3840|80640|230400|0',
    'textures/templar/vortex/shrine_inset_large_02|3840|3840|80640|226560|0',
    'textures/templar/vortex/shrine_inset_small_01|3840|3840|80640|234240|0',
    'textures/templar/vortex/shrine_inset_small_02|3840|3840|84480|230400|0',
    'textures/templar/vortex/stairs_marble_large_01_bright|3840|3840|84480|234240|0',
    'textures/templar/vortex/stairs_marble_large_01_dark|3840|3840|88320|234240|0',
    'textures/templar/vortex/stairs_marble_large_01|3840|3840|88320|230400|0',
    'textures/templar/vortex/vortex_column_01|3840|3840|92160|215040|0',
    'textures/templar/vortex_grate|1920|120|92160|189120|0',
    'textures/templar/wood_tile|3840|3840|92160|138240|0',
    'textures/terrain/ground/marsrock_ground_02_tiled_c_dark|1920|1920|97920|222720|1',
    'textures/terrain/lava/lava_molten_metal|960|960|4800|191040|0',
    'textures/users/dorian/frame_large_tile_01_lightgrey_0s|3840|3840|99840|84480|1',
    'textures/whitecollar/lab/black_tile_01|1920|1920|115200|192000|0',
    'textures/whitecollar/lab/dark_grey_01|1920|1920|101760|218880|0',
    'textures/whitecollar/lab/grey_tile_01|1920|1920|101760|215040|0',
    'textures/whitecollar/lab/orange_tile_01|1920|1920|97920|226560|0',
    'textures/whitecollar/lab/red_tile_01|1920|1920|94080|228480|0',
    'textures/whitecollar/lab/steel_tile_01|1920|1920|92160|228480|0',
    'textures/whitecollar/lab/tan_tile_01|1920|1920|92160|226560|0',
    'textures/whitecollar/lab/wc_trim_1_lab|1920|1920|92160|224640|0',
    'textures/whitecollar/lab/wc_trim_2_lab|1920|1920|94080|222720|0',
    'textures/whitecollar/lab/wc_trim_3_lab|1920|1920|92160|222720|0',
    'textures/whitecollar/lab/white_tile_01|1920|1920|67200|207360|0',
    'textures/whitecollar/wc_floor_marble_pink|3840|3840|3840|69120|1',
    'textures/whitecollar/wc_floor_org|3840|3840|107520|49920|1',
    'textures/whitecollar/wc_floor_red|3840|3840|38400|138240|1',
    'textures/whitecollar/wc_greeble_d3_2c|3840|3840|92160|218880|1',
    'textures/whitecollar/wc_greeble_d3_4b_darker|3840|3840|26880|149760|1',
    'textures/whitecollar/wc_panel_1a|3840|3840|145920|157440|1',
    'textures/whitecollar/wc_panel_1b|3840|3840|149760|153600|1',
    'textures/whitecollar/wc_panel_maint_1d|3840|3840|138240|157440|1',
    'textures/whitecollar/wc_panel_maint_tall_1a|3840|3840|142080|153600|1',
    'textures/whitecollar/wc_panel_tall_1_darkblue|3840|3840|103680|207360|1',
    'textures/whitecollar/wc_space_caps|1920|1920|32640|128640|0',
    'material/snapmap/dynamic_block_textured_gore_blobby|1920|1920|80640|149760|1',
    'material/snapmap/dynamic_block_textured_gore_floor|3840|3840|84480|145920|1',
    'material/snapmap/dynamic_block_textured_gore_floor_02|1920|1920|82560|149760|1',
    'material/snapmap/dynamic_block_textured_gore_meat_01|1920|1920|80640|151680|1',
    'material/snapmap/dynamic_block_textured_gore_wormy|1920|1920|82560|151680|1',
    'material/snapmap/dynamic_block_textured_hell_brickpattern01|3840|3840|84480|138240|1',
    'material/snapmap/dynamic_block_textured_hell_cave_rock_01|3840|3840|84480|142080|1',
    'material/snapmap/dynamic_block_textured_hell_floor_tile01|3840|3840|88320|142080|1',
    'material/snapmap/dynamic_block_textured_hell_skull_tile|960|960|81600|142080|1',
    'material/snapmap/dynamic_block_textured_industrial_floor_interior_02|3840|3840|76800|145920|1',
    'material/snapmap/dynamic_block_textured_industrial_floor_interior_04|1920|1920|82560|142080|1',
    'material/snapmap/dynamic_block_textured_industrial_metal_tile|3840|3840|80640|145920|1',
    'material/snapmap/dynamic_block_textured_industrial_snap_non_slip|3840|3840|76800|149760|1',
    'material/snapmap/dynamic_block_textured_industrial_tile_diamondplate|1920|1920|80640|144000|1',
    'material/snapmap/dynamic_block_textured_industrial_tile_hex|1920|1920|82560|144000|1',
    'textures/snapmaps/hotspots/bc_wall_panel_darkred|3840|3840|19200|192000|0',
    'textures/snapmaps/hotspots/brick_01_tile|1920|1920|7680|190080|0',
    'textures/snapmaps/hotspots/ind_panels_02_grey_hotspot|3840|3840|7680|195840|0',
    'textures/snapmaps/hotspots/ind_panels_02_org|3840|3840|15360|195840|0',
    'textures/snapmaps/hotspots/ind_panels_light_grey_hotspot|3840|3840|11520|195840|0',
    'textures/snapmaps/hotspots/ind_panels_steel|3840|3840|19200|195840|0',
    'textures/snapmaps/hotspots/panel_maint_1_gray_hotspot|3840|3840|15360|192000|0',
    'textures/snapmaps/hotspots/panel_maint_1_green|3840|3840|23040|192000|0',
    'textures/snapmaps/hotspots/stone_wall_01_hotspot|1920|1920|9600|190080|0',
    'textures/snapmaps/hotspots/stone_wall_02_sandstone_hotspot|1920|1920|11520|190080|0',
    'textures/snapmaps/hotspots/stone_wall_02_tile|1920|1920|5760|190080|0',
    'textures/snapmaps/hotspots/wc_panel_1b|3840|3840|34560|222720|0',
    'textures/snapmaps/hotspots/wc_panel_1c|3840|3840|30720|226560|0',
    'textures/snapmaps/hotspots/wc_panel_maint_1a_red|3840|3840|23040|195840|0'
  ];

  /* VMTR rectangles and material declarations are separate registries. A texture
   * can be usable through virtualmapping without a name SnapMap can resolve.
   * Atlas membership alone says nothing about cross-platform appearance. */
  var AB_XPLAT = (function () {
    var m = {};
    for (var i = 0; i < AB_XPLAT_RAW.length; i++) {
      var p = AB_XPLAT_RAW[i].split('|');
      m[p[0].toLowerCase()] = { n: p[0], w: +p[1], h: +p[2], x: +p[3], y: +p[4], d: p[5] === '1' };
    }
    return m;
  })();
  var AB_XPLAT_NAMES = AB_XPLAT_RAW.map(function (s) { return s.split('|')[0]; }).sort();
  function abXplatOf(name) { return AB_XPLAT[(name || '').toLowerCase()] || null; }

  /* Fetch atlas-only names for local carrier checks. Until this set arrives,
   * abHasDecl permits the common by-name case and refreshes when data is known. */
  var abVtOnly = null;
  function abHasDecl(name) {
    if (!abVtOnly) return true;                    /* not fetched yet -- do not disable on a guess */
    return !abVtOnly[(name || '').toLowerCase()];
  }
  function abIsVtOnly(name) {
    return !abHasDecl(name);
  }
  /* The same idea for Lights and Models: names that are only a lightatlas resource, and
   * staticParticleModel meshes. Both stay browsable and copyable; neither has a carrier. */
  var abQualifiers = {};               /* backend kind -> {lowercased name: 1}, null until fetched */
  var AB_QUALIFIER_OF = {light: AB_KIND_LIGHTATLAS, model: AB_KIND_PARTMESH};
  function abQualified(kind, name) {
    var set = abQualifiers[kind];
    return !!set && !!set[(name || '').toLowerCase()];
  }
  function abFetchQualifier(type) {
    var kind = AB_QUALIFIER_OF[type];
    if (kind !== undefined && !abQualifiers[kind]) abRequestKind(kind);
  }

  /* Soundbank grouping arrives separately. Keep sound paths flat until it lands;
   * names absent from the manifest go under no bank. */
  var abSndBank = null;               /* lowercased sound name -> bank */
  var AB_NO_BANK = '(no bank)';

  /* Pins form one cross-type shortlist. Each entry retains its asset type so
   * preview and Apply use the right carrier. Both mounts share one setting. */
  var AB_PINS_KEY = 'assets.pins';
  var abPinsReady = false;
  var abPins = [];                    /* [{type, name}] in the order they were pinned */
  var abPinIx = Object.create(null);                   /* lowercased name -> type, for O(1) lookup while rendering */

  function abPinKey(name) { return (name || '').toLowerCase(); }
  function abPinTypeOf(name) { return abPinIx[abPinKey(name)] || null; }
  function abIsPinned(name) { return !!abPinIx[abPinKey(name)]; }

  /* Rebuild the derived index and the Favorites list. Called after any
   * change to abPins, including the initial load. */
  function abPinsRebuild() {
    abPinIx = Object.create(null);
    var names = [];
    for (var i = 0; i < abPins.length; i++) {
      var p = abPins[i];
      if (!p || !p.name || !p.type) continue;
      abPinIx[abPinKey(p.name)] = p.type;
      /* Hide unavailable rooms without removing a saved favorite. */
      if (p.type === 'module' && abCustomModule(p.name) &&
          !(abSources.module && abSources.module[abPinKey(p.name)])) continue;
      names.push(p.name);
    }
    abNames['pinned'] = names;
    abTrees['pinned'] = null;         /* the folder tree is derived; force a rebuild */
  }

  /* Toggle. Pinning stores the type the asset was found under, which is what makes the cross-type
   * list work. Unpinning drops it wherever it is. */
  function abPinToggle(type, name) {
    if (!abPinsReady || !name) return;
    if (abIsPinned(name)) {
      var keep = [];
      for (var i = 0; i < abPins.length; i++)
        if (abPinKey(abPins[i].name) !== abPinKey(name)) keep.push(abPins[i]);
      abPins = keep;
    } else {
      abPins.push({type: type, name: name});
    }
    abPinsRebuild();
    configSet(AB_PINS_KEY, abPins);
    abRefreshFavorites();
  }

  function abPinsLoad(valueJson) {
    var list;
    try { list = JSON.parse(valueJson); } catch (e) { list = []; }
    if (!Array.isArray(list)) list = [];
    var out = [], seen = Object.create(null);
    for (var i = 0; i < list.length; i++) {
      var p = list[i];
      if (p && typeof p.name === 'string' && typeof p.type === 'string' && p.type && p.name) {
        var key = abPinKey(p.name);
        if (!seen[key]) { seen[key] = 1; out.push({type: p.type, name: p.name}); }
      }
    }
    abPins = out;
    abPinsReady = true;
    abPinsRebuild();
    abRefreshFavorites();
  }

  function abBankOf(name) {
    if (!abSndBank) return null;
    return abSndBank[(name || '').toLowerCase()] || AB_NO_BANK;
  }

  /* Atlas rects learned at runtime, for materials outside the baked table. Filled by onMaterialRect
   * from the same backend lookup the preview uses (.vmtr by name), so it costs one round-trip per
   * asset per session and nothing thereafter. */
  var abRectCache = {};
  /* Prefer baked dimensions, then cached runtime rectangles; unknown sizes use square tiling. */
  function abRectOf(name) {
    return abXplatOf(name) || abRectCache[(name || '').toLowerCase()] || null;
  }

  /* Material dimensions (from atlas rect or image/pages header) and model collision placement info,
   * queried asynchronously on selection and cached per session for aspect-matched volumes/decals
   * and accurate prop clip models. */
  var abDimsCache = {};
  var abPendingDims = {};
  var abModelInfoCache = {};
  var abPendingPlacement = {};
  var abEntityInfoCache = {};
  var abPendingEntityInfo = {};
  var abEntityReqSeq = 0;
  var abPendingNewEntity = null;

  function abDimsOf(name) {
    var r = abRectOf(name);
    if (r && r.w > 0 && r.h > 0) return {w: r.w, h: r.h};
    return abDimsCache[(name || '').toLowerCase()] || null;
  }
  function abModelPlacementOf(name) {
    return abModelInfoCache[(name || '').toLowerCase()] || null;
  }
  function abEntityPlacementOf(name) {
    return abEntityInfoCache[(name || '').toLowerCase()] || null;
  }
  function abRequestEntityPlacement(m, name) {
    var key = String(name || '').toLowerCase();
    if (!key || abPendingEntityInfo[key]) return;
    var pst = m ? abStageSelection(m) : null;
    var ak = (pst && pst.type === 'entityDef' && typeof pst.assetKind === 'number') ? pst.assetKind : 8;
    var id = - (++abEntityReqSeq);
    abPendingEntityInfo[key] = id;
    abPendingEntityInfo['#' + id] = name;
    post({cmd: 'assetRequest', id: id, op: 'inspect', assetKind: ak, name: name,
          stage: 'gameplay', action: 'placement', args: ''});
  }
  function abRecordEntityPlacement(name, info) {
    if (!name || !info) return;
    var key = String(name).toLowerCase();
    abEntityInfoCache[key] = {
      className: info.className || '',
      model: info.model || '',
      placeable: !!info.placeable && !!info.className
    };
    for (var i = 0; i < abMounts.length; i++)
      if (abMounts[i].type === 'entityDef' && String(abMounts[i].sel || '').toLowerCase() === key)
        abRenderInsp(abMounts[i]);
    if (abPendingNewEntity && String(abPendingNewEntity.name || '').toLowerCase() === key) {
      var pn = abPendingNewEntity;
      abPendingNewEntity = null;
      if (pn.m && pn.m.type === 'entityDef' && String(pn.m.sel || '').toLowerCase() === key)
        abNewEntity(pn.m);
    }
  }
  function onEntityPlacementResult(msg) {
    var own = typeof msg.id === 'number' && msg.id < 0;
    if (own) {
      var reqName = abPendingEntityInfo['#' + msg.id];
      delete abPendingEntityInfo['#' + msg.id];
      if (reqName) delete abPendingEntityInfo[String(reqName).toLowerCase()];
      if (msg.ok && msg.data) {
        abRecordEntityPlacement(msg.data.name || reqName, msg.data);
      } else if (abPendingNewEntity && reqName &&
                 String(abPendingNewEntity.name || '').toLowerCase() === String(reqName).toLowerCase()) {
        abPendingNewEntity = null;
        toast((msg && msg.error) ? msg.error : 'Could not inspect this entity definition.', 'err');
      }
      return true;
    }
    if (msg.ok && msg.data && msg.data.entityPlacement && msg.data.name) {
      delete abPendingEntityInfo[String(msg.data.name).toLowerCase()];
      abRecordEntityPlacement(msg.data.name, msg.data.entityPlacement);
    }
    return false;
  }
  function abMaterialAspectY(dims) {
    var w = dims && dims.w > 0 ? dims.w : 0;
    var h = dims && dims.h > 0 ? dims.h : 0;
    return (w > 0 && h > 0) ? Math.max(16, Math.min(1024, Math.round(128.0 * w / h))) : 128.0;
  }
  function onMaterialDims(d) {
    if (!d || !d.name) return;
    var key = String(d.name).toLowerCase();
    delete abPendingDims[key];
    var w = d.data && typeof d.data.width === 'number' ? d.data.width : (typeof d.w === 'number' ? d.w : 0);
    var h = d.data && typeof d.data.height === 'number' ? d.data.height : (typeof d.h === 'number' ? d.h : 0);
    abDimsCache[key] = {w: w, h: h, projectable: d.ok && d.data ? d.data.projectable : undefined};
    for (var i = 0; i < abMounts.length; i++)
      if (abMounts[i].sel === d.name) abRenderInsp(abMounts[i]);
  }
  function abStampReason(name) {
    if (abIsVtOnly(name)) return 'A decal names its material. SnapMap cannot load this texture by name.';
    var info = abDimsCache[String(name || '').toLowerCase()];
    if (!info) return 'Checking whether this material can be projected.';
    if (typeof info.projectable !== 'boolean') return 'Could not read the material. Select it again to retry.';
    return info.projectable ? null : 'This material has no decal atlas map to project.';
  }
  function onModelPlacementInfo(d) {
    if (!d || !d.name) return;
    var key = String(d.name).toLowerCase();
    delete abPendingPlacement[key];
    var info = d.ok && d.data;
    if (info) abModelInfoCache[key] = {
      hasClip: !!info.hasClip,
      clipModel: info.clipModel || '',
      sameNameClip: !!info.sameNameClip,
      hasBounds: !!info.hasBounds,
      bounds: Array.isArray(info.bounds) ? info.bounds : null
    };
    for (var i = 0; i < abMounts.length; i++)
      if (abMounts[i].sel === d.name) abRenderInsp(abMounts[i]);
  }

  /* Triplanar tiling uses ramp1 = 426 / texture repeat period in world units; the material default of one
   * repeat per 426 units stretches visibly on small blocks, so periods scale by atlas aspect for
   * nonsquare textures. The stored X component is mirrored below. */
  var AB_RAMP_CONST = 426;
  /* Suggested repeat periods; computed rates round-trip through decimal text. */
  var AB_RAMP_RATES = [4, 16, 32, 64, 80, 128, 192, 256, 384, 512, 768, 1024];
  var AB_RAMP_DEFAULT = 80;          /* default tile period */
  var AB_BLOOM_DEFAULT = 100;        /* what working libraries default to; the renderparm's own is 8 */

  /* Bloom is user-controlled. Suggestions are shortcuts, not texture properties;
   * free numeric input supports values between or beyond them. */
  var AB_BLOOM_VALUES = [0, 1, 5, 8, 10, 20, 32, 50, 80, 100, 128, 200, 300];
  function abBloomValue(v) { return '{ ' + v + ', 0, 0, 0 }'; }

  /* Tile periods (Nx, Ny) for a texture at a base rate, aspect-corrected. */
  function abRampPeriods(xp, base) {
    if (!xp || !xp.w || !xp.h || xp.w === xp.h) return {x: base, y: base};
    return (xp.w > xp.h) ? {x: base, y: base * (xp.h / xp.w)}
                         : {x: base * (xp.w / xp.h), y: base};
  }
  /* Mirror the first component to match the source texture library. */
  function abRampValue(xp, base) {
    var p = abRampPeriods(xp, base);
    var fmt = function (n) { return String(AB_RAMP_CONST / n); };
    return '{ -' + fmt(p.x) + ', ' + fmt(p.y) + ', 0, 0 }';
  }
  /* Show one period for square/unknown textures and both for nonsquare textures. */
  function abRampLabel(xp, base) {
    var r = function (n) { return Math.round(n * 1000) / 1000; };
    if (!xp || !xp.w || !xp.h) return base + ' units';
    var p = abRampPeriods(xp, base);
    return (p.x === p.y) ? (base + ' units') : (r(p.x) + ' &times; ' + r(p.y) + ' units');
  }

  var AB_FAVORITES = {id:'pinned', label:'Favorites', icon:'star', tone:'gold'};
  var AB_ROW_HEIGHT = 24;
  var AB_WINDOW_ROWS = 128;
  var AB_WINDOW_STEP = 32;
  function abHasTarget() {
    return primaryEid >= 0 && !!loaded && loadedEid === primaryEid;
  }
  function abTargetClass() {
    return document.getElementById('fClassname').value || loaded.classname || '';
  }
  function abTargetName() {
    return document.getElementById('fDisplayname').value || ('entity ' + primaryEid);
  }
  function abCategoryVisible(m, type) {
    if (m.picker && Array.isArray(m.picker.types) && m.picker.types.indexOf(type) < 0) return false;
    if (m.xplat && type !== 'material') return false;
    return m.matchClass === null || abCarriers(type, '').some(function(opt){
      return opt.ok && !opt.blueprintOnly && !abApplyDenied(opt.id, m.matchClass);
    });
  }
  function abUpdateSelection(m) {
    var cls = !m.picker && m.matches && abHasTarget() ? abTargetClass() : null;
    var changed = cls !== m.matchClass;
    m.matchClass = cls;
    if (m.sel && !abCategoryVisible(m, m.type)) abForgetPreview(m);
    if (m.mode === 'modal') {
      document.getElementById('amFor').textContent = m.picker
        ? (m.picker.badge || '')
        : (abHasTarget() ? 'for ' + abTargetName() : 'No entity selected');
    }
    /* A new compatibility filter is a new view: folders fall back to opening on their own. */
    if (changed) { m.groups = {}; abSetQuery(m, m.q, true); }
    else { abSyncToolbar(m); abRenderTree(m); }
    abRenderInsp(m);
  }
  function abRefreshSelection() {
    if (abMounts) abMounts.forEach(abUpdateSelection);
  }
  function abSyncToolbar(m) {
    var matches = m.el('matches'), matchLabel = m.el('matchLabel');
    var filtersRow = matchLabel && matchLabel.closest ? matchLabel.closest('.ab-filters') : null;
    if (filtersRow) filtersRow.hidden = !!m.picker;
    matches.disabled = !!m.picker || !abHasTarget();
    matches.checked = !matches.disabled && m.matches;
    matchLabel.hidden = matches.disabled;
    matchLabel.title = matches.disabled ? 'Select an entity first to filter by compatibility.'
      : 'Show assets you can apply to the selected entity.';
    var curSrc = m.xplat ? 'all' : m.source;
    var srcBtn = m.el('srcBtn'), srcMenu = m.el('srcMenu'), xplatItem = m.el('xplat');
    if (xplatItem) xplatItem.setAttribute('aria-checked', String(!!m.xplat));
    if (srcBtn) {
      srcBtn.classList.toggle('active', m.xplat || m.source !== 'all');
      var srcLabel = m.xplat ? 'Cross-platform textures' : (curSrc === 'snapmap' ? 'SnapMap' : curSrc === 'campaign' ? 'Campaign' : 'All');
      srcBtn.title = 'Filter assets (' + srcLabel + ')';
    }
    if (srcMenu) {
      srcMenu.querySelectorAll('[data-src]').forEach(function(button) {
        var active = button.dataset.src === curSrc;
        button.disabled = m.xplat;
        button.setAttribute('aria-checked', String(active));
      });
    }
  }
  var abNames = {};                   /* type -> sorted name array (undefined = never fetched) */
  /* The cross-platform set is baked, so seed it here: it is never fetched, and leaving it undefined
   * would make abRenderTree show "Loading the catalog..." forever. */
  abNames['material@xplat'] = AB_XPLAT_NAMES;
  /* Seeded empty for the same reason: Favorites is never fetched from the catalog, it is rebuilt from
   * abPins. Left undefined it would sit on "Loading the catalog..." forever for a user with no pins. */
  abNames['pinned'] = [];

  var abTrees = {};                   /* type -> folder tree built from abNames[type] */
  var abCounts = {};                  /* scalar counts survive catalog eviction */
  var abSourceCounts = {};
  var abSources = {};                 /* type -> { lowercasedName: 'snapmap' | 'campaign' } */
  var abCatalogLru = [];
  var AB_CATALOG_CACHE_LIMIT = 5;
  var abMounts = [];                  /* every mounted browser */
  var abActive = null;                /* the mount that owns the in-flight preview request */

  /* Expanded branches, visible search results and either inspector own their catalogs.
   * Trim back to the usual budget as soon as a branch releases its data. */
  function abTrimCatalogs() {
    while (abCatalogLru.length > AB_CATALOG_CACHE_LIMIT) {
      var index = abCatalogLru.findIndex(function(type) {
        return !abMounts.some(function(m) {
          return m.open.has(type) || (m.searchRoots && m.searchRoots.has(type)) ||
            (m.sel && m.type === type) || (abFavoritesOpen(m) && abPins.some(function(p) { return p.type === type; }));
        });
      });
      if (index < 0) return;
      var old = abCatalogLru.splice(index, 1)[0];
      delete abNames[old];
      delete abSources[old];
      delete abTrees[old];
      delete abTrees[old + '@snapmap'];
      delete abTrees[old + '@campaign'];
    }
  }
  function abTouchCatalog(type) {
    var index = abCatalogLru.indexOf(type);
    if (index >= 0) abCatalogLru.splice(index, 1);
    abCatalogLru.push(type);
    abTrimCatalogs();
  }
  function abCatalogResident(type) {
    for (var i = 0; i < abCatalogLru.length; i++) if (abCatalogLru[i] === type) return true;
    return false;
  }

  /* Source pack for a catalog item ('snapmap' or 'campaign'). Defaults to 'snapmap'. */
  function abSourceOf(type, name) {
    var map = abSources[type];
    if (!map || !name) return 'snapmap';
    return map[String(name).toLowerCase()] || 'snapmap';
  }
  /* Merge newline-separated SnapMap and Campaign listings, deduplicating case-insensitively
   * so SnapMap wins overlaps and Campaign-exclusive assets keep source 'campaign'. */
  function abMergeAssetSources(snapText, campaignText) {
    var sources = Object.create(null), names = [], snapCount = 0, campaignCount = 0;
    var sLines = (snapText || '').split('\n');
    for (var i = 0; i < sLines.length; i++) {
      var s = sLines[i];
      if (!s) continue;
      var k = s.toLowerCase();
      if (sources[k]) continue;
      sources[k] = 'snapmap';
      names.push(s);
      snapCount++;
    }
    var cLines = (campaignText || '').split('\n');
    for (var j = 0; j < cLines.length; j++) {
      var c = cLines[j];
      if (!c) continue;
      var ck = c.toLowerCase();
      if (sources[ck]) continue;
      sources[ck] = 'campaign';
      names.push(c);
      campaignCount++;
    }
    names.sort();
    return {names: names, sources: sources, snapCount: snapCount, campaignCount: campaignCount};
  }
  /* Filter a catalog's name list by source ('all', 'snapmap', or 'campaign'). */
  function abFilterBySource(type, names, source) {
    if (!names || !source || source === 'all' || type === 'pinned' || type === 'material@xplat')
      return names || [];
    var out = [];
    for (var i = 0; i < names.length; i++)
      if (abSourceOf(type, names[i]) === source) out.push(names[i]);
    return out;
  }

  /* Build folders from placement paths, which may add soundbank grouping. Keep
   * each leaf's real asset path unchanged for copy, preview, and Apply. */
  function abBuildTree(names, place) {
    var root = {dirs:Object.create(null), dirKeys:[], files:[], n:0};
    for (var i = 0; i < names.length; i++) {
      var p = (place ? place(names[i]) : names[i]).split('/'), node = root;
      for (var j = 0; j < p.length - 1; j++) {
        if (!node.dirs[p[j]]) { node.dirs[p[j]] = {dirs:Object.create(null), dirKeys:[], files:[], n:0}; node.dirKeys.push(p[j]); }
        node = node.dirs[p[j]];
      }
      node.files.push({name: p[p.length - 1], path: names[i]});
    }
    (function count(n) {
      n.n = n.files.length;
      n.dirKeys.sort();
      for (var k = 0; k < n.dirKeys.length; k++) n.n += count(n.dirs[n.dirKeys[k]]);
      n.files.sort(function(a,b){ return a.name < b.name ? -1 : a.name > b.name ? 1 : 0; });
      return n.n;
    })(root);
    return root;
  }
  /* Group sounds under one preferred bank so shared events appear only once. */
  function abBankPlace(name) { return abBankOf(name) + '/' + name; }
  /* Pins are a flat cross-type list. Show full paths to distinguish similar names. */
  function abBuildFlat(names) {
    var root = {dirs:Object.create(null), dirKeys:[], files:[], n: names.length};
    for (var i = 0; i < names.length; i++) root.files.push({name: names[i], path: names[i]});
    root.files.sort(function(a,b){ return a.name < b.name ? -1 : a.name > b.name ? 1 : 0; });
    return root;
  }
  function abTree(type, source) {
    if (type === 'pinned') {
      if (!abTrees['pinned']) abTrees['pinned'] = abBuildFlat(abNames['pinned'] || []);
      return abTrees['pinned'];
    }
    var src = (source && source !== 'all' && type !== 'material@xplat') ? source : 'all';
    var key = (src === 'all') ? type : (type + '@' + src);
    if (!abTrees[key]) {
      var list = abFilterBySource(type, abNames[type], src);
      abTrees[key] = abBuildTree(list, type === 'sound' && abSndBank ? abBankPlace : null);
    }
    return abTrees[key];
  }
  function abEsc(s) { return String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/"/g,'&quot;'); }

  /* Map asset types to the engine fields each carrier writes. */
  function abCarriers(type, path) {
    if (type === 'material') {
      if (abHasTarget() && abIsStamp(abTargetClass()))
        return [{id:'stamp', label:'Decal material', ok:true, why:'Change the material projected by the selected decal.'}];
      /* Conservatively omit by-name application for base-game-only material decls.
       * Their absence from SnapMap lookup is inferred from resource mounting, not
       * live-tested here for every material. Virtual mapping remains available. */
      var xp = abXplatOf(path);
      /* A by-name carrier needs a decl accessible to SnapMap; atlas rows alone are insufficient. */
      var noDecl = !abHasDecl(path);
      // A cross-platform rectangle can predate its stock atlas declaration.
      // The mounted catalog takes precedence over that historical flag.
      var byName = !noDecl && (!xp || xp.d || abHotspot(path));
      return [
        {id:'cm', label:'Custom Material', ok:byName,
         why: byName ? 'Use the material by name on the selected surface.'
             : 'Use Virtual Mapping for this texture. SnapMap cannot load it by name.'},
        {id:'vm', label:'Virtual Mapping', ok:true,
         why: xp ? 'Places the same texture on PC, Xbox and PlayStation.'
                 : 'Use a region of the texture atlas. Its appearance can vary by platform.'}
      ];
    }
    if (type === 'model')    return abQualified(AB_KIND_PARTMESH, path) ? []
                                  : [{id:'m', label:'Model', ok:true,
                                      why:'Use this model for the selected entity.'}];
    /* A module can be used in Object mode (as a solid prop with paired collision or geometry-only)
     * or placed directly in Blueprint mode as an actual SnapMap room module. */
    if (type === 'module')   return [{id:'mod', label:'Solid object', ok:!!abModuleClip(path),
                                      why: abModuleClip(path)
                                        ? 'Room geometry and collision together (Object mode).'
                                        : 'The collision shape for this room is unavailable.'},
                                     {id:'m', label:'Geometry only', ok:true,
                                      why:'Render model only, walk-through (Object mode).'},
                                     {id:'bp', label:'Module (Blueprint)', ok:!!abModuleDecl(path),
                                      why:'Actual SnapMap room module with native portals and snapping (Blueprint mode).',
                                      blueprintOnly:true}];
    if (type === 'bmodel')   return [{id:'m', label:'Model', ok:true,
                                      why:'Use this piece for the visible surface of a room.'}];
    if (type === 'clipmodel')return [{id:'cl', label:'Clip model', ok:true,
                                      why:'Use this shape to make an existing model solid.'}];
    /* Music sound shaders can audition and apply to speakers, without music-system control. */
    if (type === 'sound')    return [{id:'s', label:'Sound', ok:true,
                                      why:'Play this sound on a speaker.'}];
    if (type === 'fx')       return [{id:'f', label:'FX', ok:true,
                                      why:'Use this effect on the selected effect entity.'}];
    if (type === 'particle') return [{id:'p', label:'Particle', ok:true,
                                      why:'Use this particle on the selected emitter.'}];
    if (type === 'entityDef') return [{id:'inh', label:'Entity definition (Inherit)', ok:true,
                                      why:'Use this definition as the base for the selected entity.'}];
    /* The light MATERIAL is the asset; point vs spot is only which entity carries it, and that is
     * the Create-as dropdown. Writes lightMaterial, which sits flat in the edit block -- the same
     * field the editor surfaces as the light's own type dropdown. */
    if (type === 'light')    return abQualified(AB_KIND_LIGHTATLAS, path) ? []
                                  : [{id:'li', label:'Light material', ok:true,
                                      why:'Set the projection of an existing light, or create a point light or spotlight.'}];
    return [];
  }

  /* ---- Asset Workbench: the Assets tab's center stage and inspector drawer (assets_workbench.js).
   * The tab mirrors Timelines: explorer | stage toolbar + stage + transport | splitter | inspector,
   * whose sticky footer carries Apply and Place in map. The modal keeps the two-pane picker. */
  var AB_INSP_MIN = 220, AB_INSP_MAX = 640, AB_INSP_DEFAULT = 300, AB_STAGE_MIN = 220;
  var AB_INSP_WIDTH_KEY = 'assets.inspector_width', AB_INSP_OPEN_KEY = 'assets.inspector_open', AB_STAGE_PREFS_KEY = 'assets.stage_prefs';
  function abWorkbenchMarkup() {
    return '<div class="panel right-pane ab-workbench" data-ab="wb">'
      + '<div class="panel-head ab-workbench-head"><div data-ab="wbTitle"><span class="panel-title">Asset Workbench</span></div>'
      + '<span class="ab-status" data-ab="pvstatus" role="status"></span><div data-ab="headActions" class="ab-head-actions"></div></div>'
      + '<div class="ab-export-progress" data-ab="exportProgress" hidden>'
      + '<div class="mods-ws-prog-head"><span class="mods-ws-prog-stage" data-ab="exportLabel"></span>'
      + '<span class="mods-ws-prog-meta" data-ab="exportCount"></span></div>'
      + '<div class="mods-ws-prog-track" data-ab="exportTrack" role="progressbar" aria-label="Asset export">'
      + '<div class="mods-ws-prog-fill" data-ab="exportFill"></div></div></div>'
      + '<div class="panel-body placeholder" data-ab="wbEmpty">'
      + emptyStateHtml('folder-open', 'Select an asset', EMPTY_ASSETS) + '</div>'
      + '<div class="panel-body ab-wb-body" data-ab="wbBody" hidden>'
      + '<div class="tl-toolbar ab-toolbar" role="toolbar" aria-label="Asset stage">'
      + '<div class="ab-stage-tools" data-ab="tools"></div><span class="spacer"></span>'
      + '<button type="button" class="btn tl-tool" data-ab="inspBtn" aria-pressed="true" aria-controls="abInspector"'
      + ' title="Show or hide the inspector" aria-label="Inspector">' + iconSvg('sliders') + '<span>Inspector</span></button></div>'
      + '<div class="tl-stage">'
      + '<div class="ab-stage-col"><div class="ab-stage-canvas" data-ab="canvas"></div>'
      + '<div class="ab-transport" data-ab="transport" hidden></div></div>'
      + '<div class="tl-insp-splitter" data-ab="inspSplit" role="separator" tabindex="0"'
      + ' aria-label="Resize asset stage and Inspector" aria-orientation="vertical"'
      + ' aria-valuemin="' + AB_INSP_MIN + '" aria-valuemax="' + AB_INSP_MAX + '" aria-valuenow="' + AB_INSP_DEFAULT + '"'
      + ' title="Drag to resize Inspector; double-click to reset"></div>'
      + '<aside class="tl-inspector ab-inspector" id="abInspector" aria-label="Inspector">'
      + '<div class="ab-insp-scroll" data-ab="insp"></div>'
      + '<div class="tl-insp-foot" data-ab="foot"></div></aside>'
      + '</div></div></div>';
  }
  /* The source of the selected row, for the header and the backend read. */
  function abSelSource(m) {
    if (!m.sel) return '';
    if (m.type === 'material' && abXplatOf(m.sel) && (m.xplat || !abSources.material || !abSources.material[m.sel.toLowerCase()]))
      return 'xplat';
    if (m.type === 'video') return 'loose';
    return abSources[m.type] ? abSourceOf(m.type, m.sel) : '';
  }
  function abSourceLabel(src) {
    return src === 'campaign' ? 'Campaign' : src === 'snapmap' ? 'SnapMap' : src === 'xplat' ? 'Cross-platform'
      : src === 'loose' ? 'Game folder' : '';
  }
  function abStageSelection(m) {
    var t = abType(m.type);
    if (!m.sel || !t) return null;
    var src = abSelSource(m);
    return {type: m.type, path: m.sel, kind: t.kind,
      assetKind: t.kind | (src === 'campaign' ? AB_FLAG_CAMPAIGN : AB_FLAG_SNAPMAP),
      source: src || 'snapmap', label: m.sel.slice(m.sel.lastIndexOf('/') + 1), typeLabel: t.label};
  }
  /* Copy items for the footer's Copy icon: the active stage's choices, or just the path. */
  function abCopyItems(m) {
    var list = m && m.wb && m.wb.copyItems ? m.wb.copyItems() : null;
    if (Array.isArray(list) && list.length) return list;
    return [{label:'Copy path', text:m.sel, title:'Copy path', icon:'copy'}];
  }
  function abEdMode() {
    return typeof edMode !== 'undefined' && edMode ? edMode : {known: false, entityMode: 0, blueprint: 0, modules: -1, mapOpen: -1};
  }
  /* The name and file actions must stay available when the drawer is collapsed. */
  function abHeader(m, sel) {
    var title = m.el('wbTitle'), actions = m.el('headActions');
    if (!title || !actions) return;
    if (!sel) {
      m.headerText = m.headerActions = '';
      title.innerHTML = '<span class="panel-title">Asset Workbench</span>';
      actions.innerHTML = '';
      return;
    }
    var src = abSourceLabel(sel.source);
    var html = abTypeIcon(abType(sel.type)) + '<strong title="' + abEsc(sel.path) + '">' + abEsc(sel.label) + '</strong>'
      + '<span class="ab-head-type">' + abEsc(sel.typeLabel) + '</span>'
      + (src ? '<span class="ab-head-src">' + abEsc(src) + '</span>' : '');
    if (m.headerText !== html || !title.innerHTML) title.innerHTML = html;
    m.headerText = html;
    var copyList = abCopyItems(m);
    var copyHtml = '';
    if (copyList.length > 1) {
      copyHtml = '<button type="button" class="btn st-btn ab-copy-menu-btn" data-ab-copy-menu="1" title="Copy..."'
        + ' aria-label="Copy" aria-haspopup="menu" aria-expanded="false">' + iconSvg('copy') + '<span>Copy</span></button>';
    } else {
      var one = copyList[0];
      var cTitle = abEsc(one.title || one.label || 'Copy path');
      copyHtml = '<button type="button" class="btn st-btn" data-copy="' + abEsc(one.text) + '" title="' + cTitle
        + '" aria-label="' + cTitle + '">' + iconSvg(one.icon || 'copy') + '<span>Copy</span></button>';
    }
    var buttons = abStar(sel.path, false, true) + copyHtml
      + '<button type="button" class="btn st-btn ab-export-btn" data-ab-export="1" title="Export..." aria-label="Export" aria-haspopup="menu" aria-expanded="false">' + iconSvg('upload') + '<span>Export</span></button>';
    if (buttons !== m.headerActions || !actions.innerHTML) actions.innerHTML = buttons;
    m.headerActions = buttons;
  }
  /* Target status plus the single-row compact actions in the inspector's sticky footer. */
  function abDefaultFooter(m) {
    if (!m.sel) return '';
    var em = abEdMode();
    var opts = abCarriers(m.type, m.sel).filter(function(opt){ return opt.ok; });
    var isBp = m.type === 'module' && m.carrier === 'bp';
    var applyOpts = opts.filter(function(opt){ return !opt.blueprintOnly; });
    var reason = applyOpts.length ? abApplyReason(m) : null;
    var place = abNewOptions(m.type, m.sel);
    var placeReason = place ? abPlaceReason(m) : null;
    var name = abHasTarget() ? abEsc(abTargetName()) : '';
    if (!isBp && !place && !applyOpts.length) return '';
    var status = isBp && em.known && !em.blueprint ? 'Object mode' :
      (reason && !place && !name ? 'Select a compatible entity' : '');
    var h = (status ? '<div class="ab-foot-target"><span class="ab-foot-target-text">' + status + '</span></div>' : '')
      + '<div class="ab-foot-row">';
    if (isBp) {
      h += '<button type="button" class="btn' + (placeReason ? '' : ' primary') + ' ab-foot-primary" data-ab-new="1"'
        + (placeReason ? ' disabled title="' + abEsc(placeReason) + '"' : ' title="Place this room module under the Blueprint cursor (Space places, Esc cancels)"')
        + '>' + iconSvg('plus') + '<span>Place in Blueprint</span></button>';
    } else if (place || applyOpts.length) {
      var applyLabel = name ? 'Apply to ' + name : 'Apply to selection';
      if (place && applyOpts.length) {
        var mainApply = !reason;
        var mainDisabled = mainApply ? false : !!placeReason;
        var allDisabled = !!reason && !!placeReason;
        h += '<div class="ab-split-btn">';
        if (mainApply) {
          h += '<button type="button" class="btn primary ab-split-main" data-ab-apply="1" title="' + applyLabel + '"><span>' + applyLabel + '</span></button>';
        } else {
          h += '<button type="button" class="btn' + (mainDisabled ? '' : ' primary') + ' ab-split-main" data-ab-new="1"'
            + (mainDisabled ? ' disabled title="' + abEsc(placeReason) + '"' : '') + '>'
            + iconSvg('plus') + '<span>Place in map</span></button>';
        }
        h += '<button type="button" class="btn' + (allDisabled ? '' : ' primary') + ' icon icon-button ab-split-caret" data-ab-map-menu="1"'
          + (allDisabled ? ' disabled title="' + abEsc(placeReason || reason) + '"' : ' title="More map actions"')
          + ' aria-label="More map actions" aria-haspopup="menu" aria-expanded="false">'
          + iconSvg('chevron-down') + '</button></div>';
      } else if (place) {
        h += '<button type="button" class="btn' + (placeReason ? '' : ' primary') + ' ab-foot-primary" data-ab-new="1"'
          + (placeReason ? ' disabled title="' + abEsc(placeReason) + '"' : '') + '>'
          + iconSvg('plus') + '<span>Place in map</span></button>';
      } else {
        h += '<button type="button" class="btn' + (reason ? '' : ' primary') + ' ab-foot-primary" data-ab-apply="1"'
          + (reason ? ' disabled title="' + abEsc(reason) + '"' : '') + '><span>' + applyLabel + '</span></button>';
      }
    }
    h += '</div>';
    return h;
  }

  /* ---- Asset export: the footer's Export menu and the explorer's folder action. The host opens the
   * Windows Save dialog (one file) or folder picker (labels ending in "...") and answers with
   * exportAssetStarted, exportAssetProgress and exportAssetResult. */
  var AB_EXPORT_MESH = ['model', 'module', 'bmodel', 'clipmodel', 'skeleton'];
  var AB_EXPORT_PICTURE = ['image', 'light', 'icon', 'font', 'swf'];
  var AB_EXPORT_DECL = ['animation', 'skin', 'env', 'fx', 'particle', 'ribbon', 'flare', 'ebolt'];
  /* The Export menu for one asset type: [{format, label}]. opts.variants: the sound's recording count. */
  function abExportItems(type, opts) {
    opts = opts || {};
    var raw = {format:'raw', label:'Export Raw archive file'};
    var t = abType(type);
    /* A skeleton row is an md6skl (GLB joints) or an articulatedFigure decl; OBJ has no joints. */
    if (type === 'skeleton')
      return [{format:'glb', label:'Export GLB (Blender, exact names)'}, {format:'decl', label:'Export Decl (.decl)'}, raw];
    if (AB_EXPORT_MESH.indexOf(type) >= 0)
      return [{format:'glb', label:'Export GLB (Blender, exact names)'}, {format:'obj', label:'Export OBJ + MTL...'}, raw];
    if (type === 'material' || type === 'decal')
      return [{format:'png', label:'Export PNG'}, {format:'channels', label:'Export All Channels + Decl...'}, raw];
    if (AB_EXPORT_PICTURE.indexOf(type) >= 0) return [{format:'png', label:'Export PNG'}, raw];
    if (type === 'sound') {
      var out = [{format:'wav', label:'Export WAV'}];
      if (typeof opts.variants === 'number' && opts.variants > 1) out.push({format:'wav_all', label:'Export All Variants (WAV)...'});
      out.push({format:'raw', label:'Export Raw (.wem)'});
      return out;
    }
    if (type === 'video') return [raw];
    if (AB_EXPORT_DECL.indexOf(type) >= 0 || (t && t.group === 'gameplay'))
      return [{format:'decl', label:'Export Decl (.decl)'}, raw];
    return [raw];
  }
  /* The host command for the selected asset: the same name and kind the Workbench reads. */
  function abExportMessage(m, format) {
    var sel = abStageSelection(m);
    if (!sel) return null;
    var msg = {cmd:'exportAsset', type:sel.type, name:sel.path, assetKind:sel.assetKind, format:format};
    if (sel.type === 'sound') {
      var st = m.wb ? m.wb.getApplyState() : {};
      msg.variant = typeof st.variant === 'number' && isFinite(st.variant) && st.variant >= 0 ? Math.floor(st.variant) : 0;
    }
    return msg;
  }
  /* Category roots and their subfolders take a folder export; Favorites, the Gameplay & Logic folder,
   * the Cross-platform texture list and soundbank folders (not name prefixes) do not. */
  function abExportFolderOk(m, r) {
    if (m.mode !== 'tab' || m.xplat || !r || (r.kind !== 'category' && r.kind !== 'folder')) return false;
    if (r.type === 'pinned' || !abType(r.type)) return false;
    if (r.kind === 'folder' && r.type === 'sound' && abSndBank) return false;
    return true;
  }
  function abExportFolderMessage(m, r, mode) {
    var t = abType(r.type), src = m.xplat ? 'all' : m.source;
    if (!t) return null;
    return {cmd:'exportAssetFolder', type:r.type,
      assetKind:t.kind | (src === 'snapmap' ? AB_FLAG_SNAPMAP : src === 'campaign' ? AB_FLAG_CAMPAIGN : 0),
      prefix:r.kind === 'category' ? '' : String(r.path || '').replace(/\/+$/, ''), mode:mode};
  }
  var AB_EXPORT_FOLDER_ITEMS = [{mode:'converted', label:'Export folder (Converted: PNG / GLB / WAV / Decl)...'},
                                {mode:'raw', label:'Export folder (Raw archive files)...'}];

  /* One menu serves both: a .menu-popup on the page body, fixed over the trigger so neither the sticky
   * footer nor the explorer's scrolling clips it. Built once; its items are rebuilt at each open. */
  var abExportMenuEl = null, abExportMenuState = null;
  function abExportMenuEnsure() {
    if (abExportMenuEl) return abExportMenuEl;
    var menu = document.createElement('div');
    menu.className = 'menu-popup ab-export-menu';
    menu.setAttribute('role', 'menu');
    menu.hidden = true;
    menu.addEventListener('click', function(e){
      var b = e.target && e.target.closest ? e.target.closest('[data-ab-export-item]') : null;
      var st = abExportMenuState;
      if (!b || !st || b.disabled) return;
      var item = st.items[Number(b.getAttribute('data-ab-export-item'))];
      abExportMenuClose(true);
      if (item && !item.disabled) st.pick(item);
    });
    menu.addEventListener('keydown', function(e){
      if (typeof pageKeys !== 'undefined' && pageKeys.menuKey && pageKeys.menuKey(menu, e, document)) { e.preventDefault(); return; }
      if (e.key === 'Escape') { e.preventDefault(); if (e.stopPropagation) e.stopPropagation(); abExportMenuClose(true); }
      else if (e.key === 'Tab') abExportMenuClose(false);
    });
    document.body.appendChild(menu);
    /* Outside presses, scrolling and resizing close it; its own triggers toggle it on click. */
    document.addEventListener('pointerdown', function(e){
      if (!abExportMenuState) return;
      var t = e.target;
      if (t && t.closest && t.closest('.ab-export-menu, [data-ab-export], [data-ab-export-folder], [data-ab-copy-menu], [data-ab-map-menu]')) return;
      abExportMenuClose(false);
    }, true);
    document.addEventListener('scroll', function(e){
      if (abExportMenuState && !(e.target && menu.contains && menu.contains(e.target))) abExportMenuClose(false);
    }, true);
    window.addEventListener('resize', function(){ abExportMenuClose(false); });
    abExportMenuEl = menu;
    return menu;
  }
  function abExportMenuClose(focusBack) {
    var st = abExportMenuState;
    abExportMenuState = null;
    if (abExportMenuEl) abExportMenuEl.hidden = true;
    if (!st) return;
    if (st.trigger.setAttribute) st.trigger.setAttribute('aria-expanded', 'false');
    if (!focusBack) return;
    var to = st.trigger.isConnected === false ? st.fallback() : st.trigger;
    if (to && to.focus) to.focus({preventScroll:true});
  }
  /* Opens the menu over `trigger` (up: above it, as from the footer), or closes it when that trigger
   * already holds it open. key names the trigger across re-renders. */
  function abExportMenuToggle(trigger, key, items, pick, opts) {
    if (abExportMenuState && abExportMenuState.key === key && abExportMenuEl && !abExportMenuEl.hidden) { abExportMenuClose(true); return; }
    abExportMenuClose(false);
    if (typeof closeMenus === 'function') closeMenus();
    var menu = abExportMenuEnsure();
    menu.innerHTML = '';
    menu.setAttribute('aria-label', opts.label);
    items.forEach(function(it, i){
      var b = document.createElement('button');
      b.type = 'button';
      b.setAttribute('role', 'menuitem');
      b.setAttribute('data-ab-export-item', String(i));
      if (it.disabled) b.disabled = true;
      b.title = it.title !== undefined ? it.title
        : (/\.\.\.$/.test(it.label) ? 'Choose a folder for the files' : 'Choose where to save the file');
      if (it.icon) b.innerHTML = iconSvg(it.icon) + '<span>' + abEsc(it.label) + '</span>';
      else b.textContent = it.label;
      menu.appendChild(b);
    });
    abExportMenuState = {key:key, trigger:trigger, items:items, pick:pick, up:!!opts.up, alignRight:!!opts.alignRight,
      fallback:opts.fallback || function(){ return null; }};
    trigger.setAttribute('aria-expanded', 'true');
    menu.hidden = false;
    abExportMenuPlace();
    if (opts.focus) {
      var list = menu.querySelectorAll('[role="menuitem"]'), first = null;
      for (var fi = 0; fi < list.length; fi++) if (!list[fi].disabled) { first = list[fi]; break; }
      if (!first && list.length) first = list[0];
      if (first) first.focus();
    }
  }
  function abExportMenuPlace() {
    var st = abExportMenuState, menu = abExportMenuEl;
    if (!st || !menu || !st.trigger.getBoundingClientRect) return;
    var r = st.trigger.getBoundingClientRect(), w = menu.offsetWidth || 0, h = menu.offsetHeight || 0;
    var vw = window.innerWidth || 0, vh = window.innerHeight || 0;
    var left = st.alignRight ? r.right - w : (st.up ? r.left : r.right - w);
    var top = st.up ? r.top - h - 4 : r.bottom + 2;
    if (st.up && top < 4) top = r.bottom + 4;
    if (!st.up && vh && top + h > vh - 4) top = Math.max(4, r.top - h - 2);
    if (vw) left = Math.min(left, vw - w - 4);
    menu.style.left = Math.round(Math.max(4, left)) + 'px';
    menu.style.top = Math.round(Math.max(4, top)) + 'px';
  }
  /* The header's Export button: the selected asset's formats. */
  function abExportOpen(m, trigger, focus) {
    if (!m.sel || m.mode !== 'tab') return;
    var st = m.wb ? m.wb.getApplyState() : {};
    abExportMenuToggle(trigger, 'foot', abExportItems(m.type, {variants: st.variants}), function(item){
      var msg = abExportMessage(m, item.format);
      if (msg) post(msg);
    }, {label:'Export', up:false, focus:focus,
        fallback:function(){ return m.el('headActions').querySelector('[data-ab-export]'); }});
  }
  /* The header's Copy menu when a stage offers more than one copy target. */
  function abCopyMenuOpen(m, trigger, focus) {
    if (!m.sel || m.mode !== 'tab') return;
    abExportMenuToggle(trigger, 'copy', abCopyItems(m), function(item){
      if (item && item.text) abCopy(item.text);
    }, {label:'Copy', up:false, focus:focus,
        fallback:function(){ return m.el('headActions').querySelector('[data-ab-copy-menu]'); }});
  }
  /* The footer's split primary caret menu: Place in map + Apply to selection. */
  function abMapMenuOpen(m, trigger, focus) {
    if (!m.sel || m.mode !== 'tab') return;
    var opts = abCarriers(m.type, m.sel).filter(function(opt){ return opt.ok && !opt.blueprintOnly; });
    var reason = opts.length ? abApplyReason(m) : null, place = abNewOptions(m.type, m.sel);
    var placeReason = place ? abPlaceReason(m) : null;
    var name = abHasTarget() ? abTargetName() : '';
    var items = [];
    if (place) items.push({action:'new', label:'Place in map',
      title:placeReason || 'Place a new entity using this asset', icon:'plus', disabled:!!placeReason});
    if (opts.length) items.push({action:'apply', label:name ? 'Apply to ' + name : 'Apply to selection',
      title:reason || (name ? 'Apply to ' + name : 'Apply to selection'), icon:'check', disabled:!!reason});
    if (!items.length) return;
    abExportMenuToggle(trigger, 'map', items, function(item){
      if (item.action === 'new') abNewEntity(m);
      else if (item.action === 'apply') abApply(m);
    }, {label:'Map actions', up:true, alignRight:true, focus:focus,
        fallback:function(){ return m.el('foot').querySelector('[data-ab-map-menu]'); }});
  }
  /* A folder row's Export folder action: converted or raw, everything under the folder. */
  function abExportFolderOpen(m, r, trigger, focus) {
    if (!abExportFolderOk(m, r)) return;
    var row = {kind:r.kind, type:r.type, path:r.path};
    abExportMenuToggle(trigger, 'folder:' + r.key, AB_EXPORT_FOLDER_ITEMS, function(item){
      var msg = abExportFolderMessage(m, row, item.mode);
      if (msg) post(msg);
    }, {label:'Export folder', focus:focus, fallback:function(){ return m.el('tree'); }});
  }
  /* Host replies. Text from the host goes to the page only as text (toast, status). */
  var abExportActivity = null;
  function abRenderExportProgress(m) {
    var wrap = m && m.el('exportProgress');
    if (!wrap) return;
    var state = abExportActivity;
    wrap.hidden = !state;
    if (!state) return;
    var d = state.progress, folder = state.op === 'folder';
    var total = folder && d.assetsTotal != null ? d.assetsTotal : d.total;
    var done = folder && d.assetsDone != null ? d.assetsDone : d.done;
    total = Math.max(0, Math.floor(Number(total) || 0));
    done = Math.max(0, Math.min(total, Math.floor(Number(done) || 0)));
    var count = total ? (folder ? 'Assets ' : 'Materials ') + done + ' / ' + total : '';
    if (folder && d.stage === 'materials') count += ' (materials ' + d.done + ' / ' + d.total + ')';
    if (d.stage === 'writing') count += (count ? ' - ' : '') + 'Writing files...';
    m.el('exportLabel').textContent = state.label;
    m.el('exportCount').textContent = count;
    var track = m.el('exportTrack'), fill = m.el('exportFill');
    fill.classList.toggle('indeterminate', !total);
    fill.style.width = total ? (100 * done / total) + '%' : '';
    if (total) {
      track.setAttribute('aria-valuemin', '0');
      track.setAttribute('aria-valuemax', String(total));
      track.setAttribute('aria-valuenow', String(done));
    } else {
      track.removeAttribute('aria-valuemin');
      track.removeAttribute('aria-valuemax');
      track.removeAttribute('aria-valuenow');
    }
    track.setAttribute('aria-valuetext', count || state.label);
  }
  function abExportHostMessage(d) {
    var message = typeof d.message === 'string' ? d.message : '';
    if (d.kind === 'exportAssetStarted') {
      abExportActivity = {op:d.op, label:message || 'Exporting...', progress:{}};
      abRenderExportProgress(abTabMount);
      if (!abTabMount && message) toast(message);
      return;
    }
    if (d.kind === 'exportAssetProgress') {
      if (abExportActivity && abExportActivity.op === d.op) {
        abExportActivity.progress = d;
        abRenderExportProgress(abTabMount);
      }
      return;
    }
    if (d.kind !== 'exportAssetResult') return;
    if (!d.busy && abExportActivity && abExportActivity.op === d.op) {
      abExportActivity = null;
      abRenderExportProgress(abTabMount);
    }
    if (d.cancelled) return;
    var failed = Number(d.failed) || 0;
    if (!d.ok) toast(message || 'The export did not finish.', 'err');
    else if (failed > 0) toast(message || 'Some files could not be exported.', 'warn');
    else toast(message || 'Exported.', 'ok');
  }
  function abRelatedCard(m, items) {
    if (!items.length) return '';
    return '<section class="ab-card ab-related"><h3>Related assets</h3>' + items.map(function(it) {
      var t = abType(it.type);
      return '<button type="button" class="ab-related-link" data-ab-jump="' + abEsc(it.type) + '" data-ab-path="'
        + abEsc(it.path) + '" title="Show ' + abEsc(it.path) + '">' + (t ? abTypeIcon(t) : '')
        + '<span>' + abEsc(it.label || it.path) + '</span></button>';
    }).join('') + '</section>';
  }
  /* Built-in links; a stage adds its own through spec.related(ctx). */
  function abRelatedItems(m) {
    var out = [];
    if (m.type === 'module' && abModuleClip(m.sel)) out.push({type:'clipmodel', path:abModuleClip(m.sel), label:'Collision shape'});
    return out.concat(m.wb ? m.wb.related() : []);
  }
  /* Select an asset from a link: open its folder path, then select it. */
  function abJumpToAsset(m, type, path) {
    var t = abType(type);
    if (!t || !path) return;
    if (m.q) { m.el('q').value = ''; abSetQuery(m, ''); }
    m.open.add(type);
    if (t.group) m.groups['group:' + t.group] = true;
    var parts = path.split('/');
    for (var i = 1; i < parts.length; i++)
      m.open.add(JSON.stringify(['folder', type, type, parts.slice(0, i).join('/')]));
    abFetch(type);
    abSelect(m, path, type);
    abRenderTree(m);
    var r = m.rows.find(function(row){ return row.kind === 'file' && row.type === type && row.path === path; });
    if (r) abCursor(m, r);
  }
  function abSetInspectorOpen(m, open, save) {
    m.inspOpen = !!open;
    var btn = m.el('inspBtn');
    btn.setAttribute('aria-pressed', open ? 'true' : 'false');
    m.el('wb').classList.toggle('ab-insp-closed', !open);
    if (save) configSet(AB_INSP_OPEN_KEY, !!open);
    if (m.wb) m.wb.resize();
  }
  function abSetInspectorWidth(m, px, save) {
    var stage = m.el('wb').querySelector('.tl-stage');
    var room = stage && stage.getBoundingClientRect ? stage.getBoundingClientRect().width : 0;
    var max = room > 0 ? Math.max(AB_INSP_MIN, Math.min(AB_INSP_MAX, Math.round(room - AB_STAGE_MIN))) : AB_INSP_MAX;
    var w = Math.max(AB_INSP_MIN, Math.min(max, Math.round(px)));
    m.inspW = w;
    m.el('wb').style.setProperty('--tl-insp-w', w + 'px');
    var sp = m.el('inspSplit');
    sp.setAttribute('aria-valuemax', String(max));
    sp.setAttribute('aria-valuenow', String(w));
    if (save) configSet(AB_INSP_WIDTH_KEY, w);
    if (m.wb) m.wb.resize();
  }
  /* The persisted drawer and stage preference state, read once at start-up. */
  function abWorkbenchConfig(d) {
    var m = typeof abTabMount !== 'undefined' ? abTabMount : null;
    if (!m || !m.wb || d.result !== 1) return;
    var v;
    try { v = JSON.parse(d.valueJson); } catch (e) { return; }
    if (d.key === AB_INSP_WIDTH_KEY && typeof v === 'number' && isFinite(v)) abSetInspectorWidth(m, v, false);
    else if (d.key === AB_INSP_OPEN_KEY && typeof v === 'boolean') abSetInspectorOpen(m, v, false);
    else if (d.key === AB_STAGE_PREFS_KEY && v && typeof v === 'object' && !Array.isArray(v) && m.wb.loadPrefs) m.wb.loadPrefs(v);
  }
  /* A stage's sandbox settings become the Apply settings: its ramp and bloom are the Tile every and Bloom
   * mask values Virtual Mapping writes (abVmExtra), so Apply and Place in map carry what the stage shows. */
  function abStageApplyState(m, state) {
    if (!state) return;
    var r = state.ramp, b = state.bloom;
    if (r === 'keep' || r === 'none' || (typeof r === 'number' && isFinite(r) && r > 0)) m.ramp = r;
    if (b === 'none' || (typeof b === 'number' && isFinite(b) && b >= 0)) m.bloom = b;
  }
  /* What a stage previews: the current Apply settings and the atlas rectangle Virtual Mapping will write. */
  function abStageMapping(m) {
    return {carrier: m.carrier, ramp: m.ramp === undefined ? AB_RAMP_DEFAULT : m.ramp,
      bloom: m.bloom === undefined ? AB_BLOOM_DEFAULT : m.bloom, rect: m.sel ? abRectOf(m.sel) : null,
      rates: AB_RAMP_RATES.slice(), rampConst: AB_RAMP_CONST, rampDefault: AB_RAMP_DEFAULT, bloomDefault: AB_BLOOM_DEFAULT,
      canApply: !!m.sel && abCarriers(m.type, m.sel).some(function(opt){ return opt.ok && opt.id === 'vm'; })};
  }
  /* The drawer's own Tile every and Bloom mask changed: tell the stage. */
  function abStageMappingChanged(m) { if (m.wb) m.wb.dispatch({kind: 'abMapping'}); }
  function abWorkbenchInit(m) {
    m.inspOpen = true;
    m.inspW = AB_INSP_DEFAULT;
    m.applyState = {};
    var prefsTimer = 0;
    function saveStagePrefs(all) {
      if (prefsTimer) clearTimeout(prefsTimer);
      prefsTimer = setTimeout(function(){
        prefsTimer = 0;
        var out = {};
        Object.keys(all).forEach(function(k){
          var v = all[k];
          if (typeof v === 'boolean' || (typeof v === 'number' && isFinite(v))) out[k] = v;
          else if (typeof v === 'string' && v.length <= 240) out[k] = v;
        });
        configSet(AB_STAGE_PREFS_KEY, out);
      }, 150);
    }
    m.wb = assetsWorkbench.createWorkbench({
      hosts: {toolbar: m.el('tools'), canvas: m.el('canvas'), transport: m.el('transport')},
      helpers: {
        post: post, copy: abCopy, toast: toast, iconSvg: iconSvg,
        savePrefs: saveStagePrefs,
        jumpToAsset: function(type, path){ abJumpToAsset(m, type, path); },
        getTarget: function(){
          return abHasTarget() ? {eid: primaryEid, name: abTargetName(), className: abTargetClass()} : null;
        },
        setApplyState: function(state){ m.applyState = state; abStageApplyState(m, state); abRenderFoot(m); },
        renderIdentity: function(){ var t = abType(m.type); return t ? abIdentity(m, t) : ''; },
        renderDefaultFooter: function(){ return abDefaultFooter(m); },
        renderPlaceCard: function(){
          if (!m.sel) return '';
          var place = abNewOptions(m.type, m.sel);
          return place ? abPlaceCard(m, place, false, false) : '';
        },
        highlight: function(text){
          return typeof declLanguage !== 'undefined' && declLanguage.highlight && declLanguage.tokenize
            ? declLanguage.highlight(text, declLanguage.tokenize(text), []) : abEsc(text);
        }
      },
      extendContext: function(ctx){
        ctx.explorerPlacement = {
          context:function () { return abEdMode().context || 0; },
          reason:function () {
            if (abExtractPending || abPreparingAsset) return 'Wait for the current placement to finish.';
            if (!abEdMode().context) return 'Open a SnapMap in Object mode first.';
            if (editorSelCount > 0) return 'Deselect the current object in SnapMap first.';
            return abPlaceReason(m) || '';
          },
          begin:function (data, props, context, done) {
            var reason = this.reason();
            if (data.activationFailed) reason = 'Refresh Mods before trying to place it again.';
            if (context !== this.context()) reason = 'The map changed. Choose Place again in the open map.';
            if (reason) { done(abExtractNotice(data) + reason); return; }
            abPlaceExtracted(data, props, context, done);
          }
        };
        ctx.readEditorSheets = function(done) {
          if (abIdsPending) { done({message:'Another tile is loading.'}); return; }
          abIdsPending = {mount:m, tile:m.sel, done:done};
          post({cmd:'modsAction', action:'editorIds', arg:m.sel});
        };
        ctx.paintPreview = function(){ abApplyImage(m); };
        ctx.getMapping = function(){ return abStageMapping(m); };
        ctx.openMaterialPicker = function(opts){ abOpenMaterialPicker(opts); };
      },
      refreshInspector: function(){ abRenderInsp(m); }
    });
    var origWbDispatch = m.wb.dispatch;
    m.wb.dispatch = function(msg) {
      if (msg && msg.kind === 'modelPlacementInfoResult') { onModelPlacementInfo(msg); return; }
      if (msg && msg.kind === 'materialDimsResult') { onMaterialDims(msg); return; }
      if (msg && msg.kind === 'assetResult' && onEntityPlacementResult(msg)) return;
      origWbDispatch(msg);
    };
    m.el('inspBtn').addEventListener('click', function(){ abSetInspectorOpen(m, !m.inspOpen, true); });
    var sp = m.el('inspSplit'), drag = null;
    sp.addEventListener('pointerdown', function(e){
      if (e.button !== 0) return;
      e.preventDefault();
      drag = {pointer: e.pointerId, offset: e.clientX - sp.getBoundingClientRect().left};
      sp.classList.add('dragging');
      document.body.classList.add('pane-resizing');
      sp.setPointerCapture(e.pointerId);
    });
    sp.addEventListener('pointermove', function(e){
      if (!drag || drag.pointer !== e.pointerId) return;
      var right = m.el('wb').querySelector('.tl-stage').getBoundingClientRect().right;
      abSetInspectorWidth(m, right - (e.clientX - drag.offset + sp.offsetWidth), false);
    });
    function end(e){
      if (!drag || drag.pointer !== e.pointerId) return;
      drag = null;
      sp.classList.remove('dragging');
      document.body.classList.remove('pane-resizing');
      try { sp.releasePointerCapture(e.pointerId); } catch (ignore) {}
      abSetInspectorWidth(m, m.inspW, true);
    }
    sp.addEventListener('pointerup', end);
    sp.addEventListener('pointercancel', end);
    sp.addEventListener('dblclick', function(e){ e.preventDefault(); abSetInspectorWidth(m, AB_INSP_DEFAULT, true); });
    sp.addEventListener('keydown', function(e){
      var w = m.inspW;
      if (e.key === 'ArrowLeft') w += 16;
      else if (e.key === 'ArrowRight') w -= 16;
      else if (e.key === 'Home') w = AB_INSP_MAX;
      else if (e.key === 'End') w = AB_INSP_MIN;
      else return;
      e.preventDefault();
      abSetInspectorWidth(m, w, true);
    });
    window.addEventListener('resize', function(){ if (m.inspW !== AB_INSP_DEFAULT) abSetInspectorWidth(m, m.inspW, false); m.wb.resize(); });
  }
  /* Material and image pixels: the same asynchronous preview the modal shows, at stage size. */
  if (typeof assetsWorkbench !== 'undefined' && assetsWorkbench && typeof assetsWorkbench.registerStage === 'function') {
  assetsWorkbench.registerStage('image', {
    types: ['material', 'image'],
    priority: 0,
    title: function(){ return 'Texture preview'; },
    renderToolbar: function(el, ctx){
      var fit = ctx.getPref ? ctx.getPref('image.fit', true) !== false : true;
      ctx.imageFit = fit;
      el.innerHTML = '<button type="button" class="btn tl-tool" data-ab-fit="1" aria-pressed="' + String(fit) + '" title="Scale the texture to the stage">Fit</button>'
        + '<button type="button" class="btn tl-tool" data-ab-fit="0" aria-pressed="' + String(!fit) + '" title="Show one texel per pixel">Actual size</button>';
      var buttons = el.querySelectorAll('[data-ab-fit]');
      buttons.forEach(function(b){
        b.addEventListener('click', function(){
          var isFit = b.getAttribute('data-ab-fit') === '1';
          ctx.imageFit = isFit;
          if (ctx.setPref) ctx.setPref('image.fit', isFit);
          buttons.forEach(function(o){ o.setAttribute('aria-pressed', String(o === b)); });
          if (ctx.previewBox) ctx.previewBox.classList.toggle('ab-actual', !isFit);
        });
      });
    },
    mountStage: function(canvas, transport, ctx){
      var fit = ctx.imageFit !== undefined ? ctx.imageFit : (ctx.getPref ? ctx.getPref('image.fit', true) !== false : true);
      canvas.innerHTML = '<div class="ab-stage-preview' + (fit ? '' : ' ab-actual') + '"><img class="ab-stage-img" data-ab="img" alt="Texture preview" hidden>'
        + '<div class="ab-preview-note" data-ab="nothumb">Loading a preview...</div>'
        + '<span class="ab-dims" data-ab="dims"></span></div>';
      ctx.previewBox = canvas.querySelector('.ab-stage-preview');
      ctx.paintPreview();
    },
    unmount: function(ctx){ ctx.previewBox = null; }
  });
  }

  /* A mount: `mode` is 'tab' (open browsing) or 'modal' (scoped to the Entities-tab selection). */
  function abMount(host, mode) {
    var m = {host:host, mode:mode, type:null, source:'all', q:'', sel:null, carrier:'cm', xplat:false, matches:false, matchClass:null,
             open:new Set(), searchRoots:null, searchFolded:new Set(), rows:[], vrows:[], winStart:-1, winEnd:-1, scrollQueued:false,
             cursor:null, kbSelectTimer:null, groups:{}};
    host.innerHTML =
        '<div class="panel left-pane"><div class="panel-head"><span class="panel-title">Assets</span>'
      + '<span class="badge" data-ab="cnt" title="Assets in known catalogs">0</span></div>'
      + '<div class="panel-toolbar"><div class="filter-row">'
      + '<div class="search-field">' + iconSvg('search')
      + '<input type="text" data-ab="q" aria-label="Filter assets" placeholder="Filter assets..."></div>'
      + '<div class="menu filter-wrap">'
      + '<button type="button" class="icon-button filter-btn" data-ab="srcBtn" aria-haspopup="menu" aria-expanded="false" aria-label="Filter assets" title="Filter assets (All)">' + iconSvg('funnel') + '</button>'
      + '<div class="menu-popup filter-menu" data-ab="srcMenu" role="menu" aria-label="Asset filters" hidden>'
      + ['All','SnapMap','Campaign'].map(function(label) {
          var val = label.toLowerCase();
          return '<button type="button" role="menuitemradio" aria-checked="' + (val === 'all' ? 'true' : 'false') + '" data-src="' + val + '"><span>' + label + '</span><span class="filter-check" aria-hidden="true">' + iconSvg('check') + '</span></button>';
        }).join('')
      + '<div class="menu-sep" role="separator"></div>'
      + '<button type="button" role="menuitemcheckbox" aria-checked="false" data-ab="xplat" title="Show the ' + AB_XPLAT_NAMES.length
      + ' textures tested with Virtual Mapping on PC, Xbox and PlayStation."><span>Cross-platform textures</span><span class="filter-check" aria-hidden="true">' + iconSvg('check') + '</span></button>'
      + '</div></div></div>'
      + '<div class="opts-row ab-filters">'
      + '<label class="ui-check" data-ab="matchLabel"><input type="checkbox" data-ab="matches">'
      + '<span>Matches selection</span></label></div></div>'
      + '<div class="panel-body list ab-tree" data-ab="tree" tabindex="0" role="tree" aria-label="Asset explorer"></div>'
      + '<div class="ab-search-note" data-ab="notice" role="status" hidden></div></div>'
      + (typeof abSplitterHtml === 'function' ? abSplitterHtml(mode)
      : ('<div class="pane-splitter" role="separator" tabindex="0" aria-orientation="vertical" aria-label="Resize asset explorer"'
      + ' data-split-variable="--split-primary"'
      + (mode === 'tab' ? ' data-split-shared="app"' : ' data-split-setting="assets.modal_split"')
      + ' data-split-side="before" data-split-label="Assets"'
      + ' data-min-before="180" data-min-after="220"'
      + ' title="Drag to resize. Double-click to reset."></div>'))
      + (mode === 'tab' ? abWorkbenchMarkup()
      : '<div class="panel right-pane ab-insp"><div class="panel-head"><span class="panel-title">Asset details</span>'
      + '<span class="ab-status" data-ab="pvstatus" role="status"></span></div>'
      + '<div class="panel-body pad" data-ab="insp"></div></div>');
    m.el = function(n){ return host.querySelector('[data-ab="' + n + '"]'); };

    m.el('q').addEventListener('input', function(){ abSetQuery(m, this.value); });
    var srcBtn = m.el('srcBtn'), srcMenu = m.el('srcMenu');
    function abSetSrcMenu(open, focusChecked) {
      if (!srcBtn || !srcMenu) return;
      if (open && srcBtn.disabled) return;
      if (open && typeof closeMenus === 'function') closeMenus();
      srcMenu.hidden = !open;
      srcBtn.classList.toggle('open', !!open);
      srcBtn.setAttribute('aria-expanded', open ? 'true' : 'false');
      if (open && focusChecked) {
        var cur = srcMenu.querySelector('[aria-checked="true"]:not(:disabled)') || srcMenu.querySelector('button:not(:disabled)');
        if (cur) cur.focus();
      }
    }
    if (srcBtn) {
      srcBtn.addEventListener('click', function(e){
        if (e && e.stopPropagation) e.stopPropagation();
        abSetSrcMenu(srcMenu.hidden, false);
      });
      srcBtn.addEventListener('keydown', function(e){
        if (e.key === 'ArrowDown' || e.key === 'Enter' || e.key === ' ') {
          e.preventDefault();
          abSetSrcMenu(true, true);
        }
      });
    }
    if (srcMenu) {
      srcMenu.addEventListener('click', function(e){
        var xp = e.target.closest('[data-ab="xplat"]');
        if (xp) {
          m.xplat = !m.xplat;
          if (m.xplat) m.open.add('material@xplat');
          abSetSrcMenu(false, false);
          abClearSelection(m);
          abSetQuery(m, m.q, true);
          if (!m.xplat && abFavoritesOpen(m)) abFetchFavoriteTypes();
          return;
        }
        var b = e.target.closest('[data-src]');
        if (!b || b.disabled) return;
        m.source = b.dataset.src;
        abSetSrcMenu(false, false);
        abClearSelection(m);
        abSyncToolbar(m); abRenderTree(m);
      });
      srcMenu.addEventListener('keydown', function(e){
        if (typeof pageKeys !== 'undefined' && pageKeys.menuKey && pageKeys.menuKey(srcMenu, e, document)) {
          e.preventDefault(); return;
        }
        if (e.key === 'Escape' || e.key === 'Tab') {
          if (e.key === 'Escape') e.preventDefault();
          abSetSrcMenu(false, false);
          if (e.key === 'Escape' && srcBtn) srcBtn.focus();
        }
      });
    }
    if (document.addEventListener) {
      document.addEventListener('pointerdown', function(e){
        if (srcMenu && !srcMenu.hidden && (!e.target || !e.target.closest || !e.target.closest('.filter-wrap'))) {
          abSetSrcMenu(false, false);
        }
      });
    }
    m.el('matches').addEventListener('change', function(){
      if (this.disabled) return;
      m.matches = this.checked;
      abUpdateSelection(m);
    });
    var tree = m.el('tree');
    tree.addEventListener('scroll', function(){
      if (m.scrollQueued) return;
      m.scrollQueued = true;
      var raf = typeof requestAnimationFrame === 'function' ? requestAnimationFrame : function(fn){ fn(); };
      raf(function(){ m.scrollQueued = false; abRenderWindow(m, false); });
    }, {passive: true});
    tree.addEventListener('click', function(e){
      var target = e.target.closest('[data-row]');
      if (!target) return;
      var row = m.rows[Number(target.dataset.row)];
      /* The folder's Export action: no toggle, no selection, and no re-render under the menu. */
      var exf = e.target.closest('[data-ab-export-folder]');
      if (exf) { abCursor(m, row, false); abExportFolderOpen(m, row, exf, e.detail === 0); return; }
      abCursor(m, row);
      tree.focus({preventScroll:true});
      if (e.target.closest('[data-pin]')) { abPinToggle(row.type, row.path); return; }
      if (e.target.closest('[data-copy]')) { abCopy(row.path); return; }
      abActivate(m, row);
    });
    tree.addEventListener('dblclick', function(e){
      if (!m.picker) return;
      var target = e.target.closest('[data-row]');
      if (!target) return;
      var row = m.rows[Number(target.dataset.row)];
      if (row && row.kind === 'file') { abSelect(m, row.path, row.type); abPickAsset(m); }
    });
    /* Clicking another row can leave the same tree focused and still matching
       :focus-visible after arrow navigation. Keep the cursor for the next key. */
    tree.addEventListener('pointerdown', function(){ tree.setAttribute('data-pointer', ''); });
    tree.addEventListener('blur', function(){ tree.removeAttribute('data-pointer'); });
    tree.addEventListener('keydown', function(e){
      tree.removeAttribute('data-pointer');
      abOnKey(m, e);
    });
    m.el('q').addEventListener('keydown', function(e){ abOnKey(m, e); });
    m.el('insp').addEventListener('focusin', function(e){
      if (e.target.matches('[data-ab="path"]')) e.target.select();
    });
    /* One handler for the inspector and, on the Assets tab, its sticky footer. */
    function inspClick(e){
      if (e.target.matches('[data-ab="path"]')) { e.target.select(); return; }
      var ex = e.target.closest ? e.target.closest('[data-ab-export]') : null;
      if (ex) { abExportOpen(m, ex, e.detail === 0); return; }
      var cm = e.target.closest ? e.target.closest('[data-ab-copy-menu]') : null;
      if (cm) { abCopyMenuOpen(m, cm, e.detail === 0); return; }
      var mm = e.target.closest ? e.target.closest('[data-ab-map-menu]') : null;
      if (mm) { abMapMenuOpen(m, mm, e.detail === 0); return; }
      if (e.target.closest('[data-pin]')) {
        abPinToggle(m.type, m.sel);
        var pin = m.el(m.wb ? 'headActions' : 'insp').querySelector('[data-pin]');
        if (pin) pin.focus({preventScroll:true});
        return;
      }
      var jump = e.target.closest ? e.target.closest('[data-ab-jump]') : null;
      if (jump) { abJumpToAsset(m, jump.getAttribute('data-ab-jump'), jump.getAttribute('data-ab-path')); return; }
      var cp = e.target.closest ? e.target.closest('[data-copy]') : null;
      if (cp) { abCopy(cp.getAttribute('data-copy')); return; }
      if (e.target.closest && e.target.closest('[data-editor-ids]')) {
        if (abIdsPending) return;
        abIdsPending = {mount:m, tile:m.sel};
        m.editorIds = null;
        abRenderInsp(m);
        post({cmd:'modsAction', action:'editorIds', arg:m.sel});
        return;
      }
      var ap = e.target.closest ? e.target.closest('[data-ab-apply]') : null;
      if (ap && !ap.disabled) { abApply(m); return; }
      var pk = e.target.closest ? e.target.closest('[data-ab-pick]') : null;
      if (pk && !pk.disabled) { abPickAsset(m); return; }
      var ne = e.target.closest ? e.target.closest('[data-ab-new]') : null;
      if (ne && !ne.disabled) { abNewEntity(m); return; }
      var au = e.target.closest ? e.target.closest('[data-ab-audition]') : null;
      if (au) abAudition(m.sel);
    }
    /* Entities-style tokenized .ab-combo dropdowns inside inspector cards (Place in map, Virtual Mapping). */
    function abIsOwnedCombo(c) {
      return !!(c && c.getAttribute && c.getAttribute('data-ab-combo-owned') === '1');
    }
    function abCloseCombos(except) {
      var open = m.el('insp').querySelectorAll ? m.el('insp').querySelectorAll('.ab-combo') : [];
      for (var i = 0; i < open.length; i++) {
        if (open[i] === except || abIsOwnedCombo(open[i])) continue;
        var l = open[i].querySelector('.combo-list');
        if (l) l.style.display = 'none';
        open[i].setAttribute('aria-expanded', 'false');
      }
    }
    /* An open list is shown whole: the inspector scrolls just far enough when the list would end below its edge.
       The pane's last control (Create as) opens past that edge otherwise, and its options would be cut off. */
    function abOpenCombo(combo, list) {
      abCloseCombos(combo);
      list.style.display = 'block';
      combo.setAttribute('aria-expanded', 'true');
      if (list.scrollIntoView) list.scrollIntoView({block: 'nearest'});
    }
    function abCommitCombo(combo, value, label) {
      var input = combo.querySelector('.ab-combo-input');
      if (input) input.value = label;
      var opts = combo.querySelectorAll ? combo.querySelectorAll('.combo-opt') : [];
      for (var i = 0; i < opts.length; i++) {
        var on = opts[i].getAttribute('data-value') === String(value);
        opts[i].classList.toggle('active', on);
        opts[i].setAttribute('aria-selected', on ? 'true' : 'false');
      }
      abCloseCombos(null);
      var key = combo.getAttribute('data-ab');
      if (key === 'newvariant') { m.variant = String(value); abRenderInsp(m); }
      else if (key === 'moduleuse') {
        m.carrier = String(value);
        m.moduleCarrierPinned = true;
        abRenderInsp(m);
      }
      else if (key === 'ramp') {
        var rv = String(value);
        m.ramp = /^\d+$/.test(rv) ? +rv : rv;
        abStageMappingChanged(m);
      }
    }
    m.el('insp').addEventListener('mousedown', function(e){
      var opt = e.target && e.target.closest ? e.target.closest('.ab-combo .combo-opt') : null;
      if (opt) {
        var combo = opt.closest('.ab-combo');
        if (!combo || abIsOwnedCombo(combo)) return;
        e.preventDefault();
        if (opt.classList.contains('disabled') || opt.getAttribute('aria-disabled') === 'true') return;
        abCommitCombo(combo, opt.getAttribute('data-value'), abComboOptLabel(opt));
        return;
      }
      var hit = e.target && e.target.closest ? e.target.closest('.ab-combo .ab-combo-input, .ab-combo .combo-arrow') : null;
      if (hit) {
        var c = hit.closest('.ab-combo'), list = c ? c.querySelector('.combo-list') : null;
        if (!c || !list || abIsOwnedCombo(c)) return;
        e.preventDefault();
        var open = list.style.display === 'block';
        if (open) { abCloseCombos(c); list.style.display = 'none'; c.setAttribute('aria-expanded', 'false'); }
        else abOpenCombo(c, list);
        if (!open) { var inp = c.querySelector('.ab-combo-input'); if (inp && inp.focus) inp.focus(); }
      }
    });
    m.el('insp').addEventListener('keydown', function(e){
      var combo = e.target && e.target.closest ? e.target.closest('.ab-combo') : null;
      if (!combo || abIsOwnedCombo(combo)) return;
      var list = combo.querySelector('.combo-list'), opts = combo.querySelectorAll ? combo.querySelectorAll('.combo-opt') : [];
      if (!list || !opts.length) return;
      var open = list.style.display === 'block', cur = 0;
      for (var i = 0; i < opts.length; i++) if (opts[i].classList.contains('active')) { cur = i; break; }
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
        e.preventDefault();
        if (!open) { abOpenCombo(combo, list); return; }
        var next = (cur + (e.key === 'ArrowDown' ? 1 : -1) + opts.length) % opts.length;
        for (var j = 0; j < opts.length; j++) opts[j].classList.toggle('active', j === next);
      } else if (e.key === 'Enter' || e.key === ' ') {
        e.preventDefault();
        if (!open) abOpenCombo(combo, list);
        else abCommitCombo(combo, opts[cur].getAttribute('data-value'), abComboOptLabel(opts[cur]));
      } else if (e.key === 'Escape' && open) {
        e.preventDefault();
        abCloseCombos(null);
      }
    });
    m.el('insp').addEventListener('focusout', function(e){
      var combo = e.target && e.target.closest ? e.target.closest('.ab-combo') : null;
      if (combo && !abIsOwnedCombo(combo) && !(e.relatedTarget && combo.contains && combo.contains(e.relatedTarget))) abCloseCombos(null);
    });
    if (document.addEventListener) document.addEventListener('pointerdown', function(e){
      var inside = e.target && e.target.closest ? e.target.closest('.ab-combo') : null;
      abCloseCombos(inside);
    }, true);
    m.el('insp').addEventListener('click', inspClick);
    if (mode === 'tab') {
      m.el('foot').addEventListener('click', inspClick);
      m.el('headActions').addEventListener('click', inspClick);
      function menuKey(e){
        if (e.key !== 'ArrowDown' || !e.target || !e.target.closest) return;
        var ex = e.target.closest('[data-ab-export]');
        if (ex) { e.preventDefault(); if (!abExportMenuState || abExportMenuState.key !== 'foot') abExportOpen(m, ex, true); return; }
        var cm = e.target.closest('[data-ab-copy-menu]');
        if (cm) { e.preventDefault(); if (!abExportMenuState || abExportMenuState.key !== 'copy') abCopyMenuOpen(m, cm, true); return; }
        var mm = e.target.closest('[data-ab-map-menu]');
        if (mm) { e.preventDefault(); if (!abExportMenuState || abExportMenuState.key !== 'map') abMapMenuOpen(m, mm, true); }
      }
      m.el('headActions').addEventListener('keydown', menuKey);
      m.el('foot').addEventListener('keydown', menuKey);
      abWorkbenchInit(m);
    }
    m.el('insp').addEventListener('change', function(e){
      if (e.target && e.target.name === 'abCarrier-' + mode) { m.carrier = e.target.value; abRenderInsp(m); return; }
      if (e.target && e.target.getAttribute) {
        var w = e.target.getAttribute('data-ab');
        /* The ramp select carries numbers plus the two string modes, so only digits are coerced. */
        if (w === 'centerModel') { m.originalOrigin = !e.target.checked; return; }
        if (w === 'hotspot') { m.hotspot = e.target.checked; return; }
        if (w === 'newvariant') { m.variant = e.target.value; return; }
        if (w === 'ramp')  { var rv = e.target.value; m.ramp = /^\d+$/.test(rv) ? +rv : rv; abStageMappingChanged(m); return; }
        /* Blank means "do not write it". Anything unparseable is treated the same rather than
         * writing NaN into a renderparm. */
        if (w === 'bloom') {
          var bvv = (e.target.value || '').trim();
          m.bloom = (bvv === '' || isNaN(parseFloat(bvv))) ? 'none' : parseFloat(bvv);
          abStageMappingChanged(m);
          return;
        }
      }
    });
    abMounts.push(m);
    if (mode === 'tab') abRenderExportProgress(m);
    abSyncToolbar(m);
    abRenderTree(m); abRenderInsp(m);
    return m;
  }

  /* Apply patches and saves the displayed declaration. A refused save keeps the
   * edit dirty. Virtual Mapping waits for its atlas-rectangle response first. */
  var abPendingVM = null;         /* {mount, name} while a rect lookup is in flight */

  /* Restrict material/model carriers to supported renderable classes. Anchor
   * matches so similarly named logic actions cannot pass as geometry. */
  function abRenderTargetOk(cls) {
    cls = cls || '';
    if (/^idSnapMapAction/i.test(cls)) return false;
    return /^idVolume_Blocking/i.test(cls)
        || /^idVolume_Trigger/i.test(cls)
        || /^idTrigger/i.test(cls)
        || /_Trigger$/i.test(cls)
        || /^idProp/i.test(cls)
        || /^idAI2/i.test(cls)
        || /^idMover/i.test(cls)
        || /^idSnapMapCapEntity/i.test(cls)
        || /^idDynamicSnapMapEntity/i.test(cls);
  }

  /* The player spawn. Its appearance is not the mapper's to change and nothing it could carry means
   * anything, so it is refused for every carrier before any per-carrier rule is consulted. */
  function abNoApplyEver(cls) { return /^idSnapMapGameEntity_ComboStart/i.test(cls); }

  /* Sound, particle, light, and FX carriers each have their own class rules below. */

  /* Model swaps also permit interactables, except the named classes whose
   * appearance identifies their mechanic. Use exact matches for exceptions. */
  var AB_MODEL_DENY = ['idInteractable_Obstacle_SnapDoor',
                       'idInteractable_WorldCache',
                       'idInteractable_EliteGuard_Coop'];
  function abModelTargetOk(cls) {
    cls = cls || '';
    for (var i = 0; i < AB_MODEL_DENY.length; i++)
      if (cls.toLowerCase() === AB_MODEL_DENY[i].toLowerCase()) return false;
    return abRenderTargetOk(cls) || /^idInteractable/i.test(cls);
  }

  /* Gate sound, particle, and light carriers to classes that read those fields. */
  function abIsSpeaker(cls)  { return /^idSnapMapGameEntity_Speaker/i.test(cls) || /^idSpeaker/i.test(cls); }
  function abIsLight(cls)    { return /^idSnapMapGameEntity_Light/i.test(cls) || /^idLight/i.test(cls); }
  function abIsEmitter(cls)  { return /^idSnapMapParticleEmitter/i.test(cls) || /^idParticleEmitter/i.test(cls); }
  function abIsStamp(cls)    { return /^idDynamicStampEntity(?:_|$)/i.test(cls); }
  /* FX carriers match selectable SnapMap FX classes, not every story-mode class
   * whose declarations happen to contain fxDecl. */
  function abIsFxEntity(cls) {
    return /^idVolume_ToggleableDamageOverTime/i.test(cls)
        || /^idLaserHazard/i.test(cls)
        || abIsStamp(cls);
  }

  /* The one place that decides whether `carrier` may be written to `cls`. Returns null when it may,
   * or the reason it may not. */
  function abApplyDenied(carrier, cls) {
    cls = cls || '';
    if (abNoApplyEver(cls)) return 'Nothing can be applied to this entity';
    if (carrier === 'stamp') return abIsStamp(cls) ? null : 'Select a Decal object to change its projected material.';
    /* Geometry and collision follow the model rule -- anything that can wear a model can wear brush
     * geometry, and the clip model is the same surface seen by physics rather than the renderer.
     * Variables and the player spawn are excluded by abRenderTargetOk matching neither. */
    if (carrier === 'm' || carrier === 'mod' || carrier === 'cl')
      return abModelTargetOk(cls) ? null : 'This entity cannot take a model';
    if (carrier === 'cm' || carrier === 'vm')
      return abRenderTargetOk(cls) ? null : 'This entity cannot take a material';
    if (carrier === 's')
      return abIsSpeaker(cls) ? null
           : 'A sound goes on a Speaker; this entity has no sound to replace';
    if (carrier === 'li')
      return abIsLight(cls) ? null
           : 'A light material goes on a Light; this entity would ignore it';
    if (carrier === 'p')
      return abIsEmitter(cls) ? null
           : 'A particle goes on a Particle Emitter; this entity has none to replace';
    if (carrier === 'f')
      return abIsFxEntity(cls) ? null
           : 'An FX goes on an FX entity; this entity has none of its own to replace';
    return null;
  }

  function abPlaceReason(m) {
    var em = abEdMode();
    if (!m || !m.sel) return 'Select an asset first.';
    if (m.type === 'module' && m.carrier === 'bp') {
      if (!abModuleDecl(m.sel)) return 'This module cannot be placed in Blueprint mode.';
      if (em.known && em.mapOpen === 0) return 'Open a SnapMap in Blueprint mode first.';
      if (em.known && !em.blueprint) return 'Switch to Blueprint mode (Tab in the editor) to place as a room module.';
      return null;
    }
    if ((m.type === 'model' || m.type === 'bmodel') && abPendingPlacement[m.sel.toLowerCase()])
      return 'Reading model bounds...';
    if (m.type === 'entityDef') {
      var ep = abEntityPlacementOf(m.sel);
      if (ep && !ep.placeable) return 'This definition has no placeable entity class.';
    }
    if (em.known && em.mapOpen === 0) return 'Open a SnapMap in Object mode first.';
    if (em.known && !em.entityMode) return 'Switch to Object mode (Tab in the editor) to place in map.';
    return null;
  }
  function abApplyReason(m) {
    var em = abEdMode();
    if (m.type === 'module' && m.carrier === 'bp') return 'Blueprint room modules cannot be applied to an entity.';
    if (em.known && !em.entityMode) return 'Switch to Object mode (Tab in the editor) to apply to an entity.';
    if (!abHasTarget()) return 'Select an entity on the Entities tab to apply this asset.';
    if (isDirty()) return 'Save or revert your changes in Entity State first, then apply.';
    var denied = abApplyDenied(m.carrier, abTargetClass());
    if (!denied && m.carrier === 'stamp') denied = abStampReason(m.sel);
    if (!denied && m.carrier === 'inh' && (!m.sel.trim() || (inheritItems && inheritItems.indexOf(m.sel) < 0)))
      return 'This definition is unavailable in the Inherit list.';
    return denied;
  }
  function abApply(m) {
    if (!m.sel || !abHasTarget()) { toast('Select a single entity on the Entities tab first', 'warn'); return; }
    var denied = abApplyReason(m);
    if (denied) { toast(denied, isDirty() ? 'warn' : 'err'); return; }
    if (m.type === 'entityDef' && m.carrier === 'inh') {
      var inherit = document.getElementById('fInherit');
      var clsBox = document.getElementById('fClassname');
      var epApply = abEntityPlacementOf(m.sel);
      var nextCls = (epApply && epApply.placeable && epApply.className) ? epApply.className : '';
      if (inherit.value === m.sel && (!nextCls || !clsBox || clsBox.value === nextCls)) {
        toast('This entity already uses that definition.');
        return;
      }
      inherit.value = m.sel;
      if (nextCls && clsBox && clsBox.value !== nextCls) clsBox.value = nextCls;
      updateDirty();
      if (doSave() && m.mode === 'modal') abCloseModal();
      return;
    }
    if (m.carrier === 'vm') {
      /* A cross-platform entry already carries its rect, verified against the .vmtr row it came from,
       * so skip the backend round-trip. It would return the same numbers -- megapreview reads the same
       * tables -- but there is no reason to wait a frame for an answer we shipped with. */
      var xp = abRectOf(m.sel);
      if (xp) { abApplyNow(m, m.sel, 'vm', {w: xp.w, h: xp.h, x: xp.x, y: xp.y}); return; }
      abPendingVM = {m: m, name: m.sel, eid: primaryEid}; post({cmd:'materialRect', name: m.sel}); return;
    }
    abApplyNow(m, m.sel, m.carrier, null);
  }
  /* Ramp/bloom options apply to Virtual Mapping's triplanar carrier. Keep existing
   * preserves a present ramp but supplies a useful default when absent. No ramp
   * removes an override and renumbers the remaining renderParms. */
  function abVmExtra(m, name) {
    if (m.carrier !== 'vm') return null;
    var xp = abRectOf(name);
    var out = {};
    var box = document.getElementById('declText');
    var hasRamp = box && /\bramp1\b/.test(box.value || '');
    if (m.ramp === 'keep') { if (!hasRamp) out.ramp = abRampValue(xp, AB_RAMP_DEFAULT); }
    else if (m.ramp === 'none') { if (hasRamp) out.rampRemove = 1; }
    else out.ramp = abRampValue(xp, m.ramp || AB_RAMP_DEFAULT);
    if (m.bloom !== 'none')
      out.bloom = abBloomValue(m.bloom === undefined ? AB_BLOOM_DEFAULT : m.bloom);
    return out;
  }
  /* The model stage's look (asset_stage_model.js): the skin and the material or virtual texture the author
   * tried on the model. Read live from the Workbench, which clears it when the selection changes, and only
   * for the asset it was chosen on. */
  function abModelLook(m, name) {
    if (!m.wb || (m.carrier !== 'm' && m.carrier !== 'mod')) return null;
    var cur = m.wb.current();
    if (!cur || cur.id !== 'model' || cur.path !== name) return null;
    var st = m.wb.getApplyState(), o = st.override, look = {};
    if (typeof st.skinIndex === 'number') look.skin = st.skinIndex;
    if (o && o.name) {
      if (o.mode === 'vt' && o.rect) look.vt = {name: o.name, rect: o.rect,
        ramp: abRampValue(o.rect, o.period || AB_RAMP_DEFAULT),
        bloom: abBloomValue(typeof o.bloom === 'number' ? o.bloom : AB_BLOOM_DEFAULT)};
      else look.material = o.name;
    }
    return (look.skin !== undefined || look.vt || look.material) ? look : null;
  }
  /* Write a look into an entity declaration that carries the model. Default skin (-1) is written only to
   * replace a skin the entity already has. */
  function abApplyLook(s, look) {
    if (!look) return s;
    if (look.skin >= 0 || (look.skin === -1 && /\bcustomSkinIndex\b/.test(s)))
      s = dpSetInBlock(s, 'renderModelInfo', [['customSkinIndex', String(look.skin)]]);
    if (look.vt) {
      s = dpApply(s, 'material', 'vm', look.vt.name, look.vt.rect, {ramp: look.vt.ramp, bloom: look.vt.bloom});
      s = dpApply(s, 'material', 'cm', VM_BLOCK_MATERIAL, null);
    } else if (look.material) s = dpApply(s, 'material', 'cm', look.material, null);
    return s;
  }
  function abApplyNow(m, name, carrier, rect) {
    var box = document.getElementById('declText');
    var extra = abVmExtra(m, name) || {};
    if (m.type === 'material') {
      extra.blocking = /^idVolume_Blocking$/i.test(abTargetClass());
      extra.hotspot = m.hotspot;
    }
    var next = dpApply(box.value, m.type, carrier, name, rect, extra);
    if (next === null) { toast('This asset cannot be applied that way to this entity.', 'err'); return; }
    next = abApplyLook(next, abModelLook(m, name));
    if (next === box.value) { toast('This entity already uses that asset.'); return; }
    box.value = next;
    refreshDecl(); updateDirty();
    /* Name what was applied; the saveResult toast that follows says whether it stuck. */
    var who = document.getElementById('fDisplayname').value || 'the selected entity';
    toast('Applied ' + name + ' to ' + who + '; saving...');
    /* Explain a refused render-asset target. */
    /* Save validates class/inherit; a refusal leaves the patch dirty for correction. */
    doSave();
    if (m.mode === 'modal') abCloseModal();
  }
  function onMaterialRect(d) {
    /* Cache every returned rectangle before checking pending operations; selection
   * previews also request dimensions for aspect-correct tiling labels. */
    if (d.ok) {
      abRectCache[(d.name || '').toLowerCase()] = {w: d.w, h: d.h, x: d.x, y: d.y};
      /* Re-render whichever mount is showing this asset so the rate labels pick the aspect up. */
      for (var mi = 0; mi < abMounts.length; mi++)
        if (abMounts[mi].sel === d.name) abRenderInsp(abMounts[mi]);
    }
    /* Selection also requests dimensions. Only the matching answer may finish a pending action. */
    var pa = abPendingVM, pn = (typeof abPendingNewVM !== 'undefined' ? abPendingNewVM : null);
    var p;
    if (pa && d.name === pa.name) { p = pa; abPendingVM = null; }
    else if (pn && d.name === pn.name) { p = pn; abPendingNewVM = null; }
    if (!p || p.m.sel !== d.name || p.m.type !== 'material' || p.m.carrier !== 'vm') return;
    if (p === pa && p.eid !== primaryEid) return;
    if (!d.ok) {
      toast('This material cannot be applied with Virtual Mapping; use Custom Material.', 'err');
      return;
    }
    if (p === pa) abApply(p.m);
    else abNewEntityNow(p.m, p.opt, d.name, abRectOf(d.name));
  }

  function abCopy(text) {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(text).then(function(){ toast('Copied ' + text); },
                                               function(){ abCopyFallback(text); });
    } else abCopyFallback(text);
  }
  function abCopyFallback(text) {
    var ta = document.createElement('textarea');
    ta.value = text; ta.style.position = 'fixed'; ta.style.opacity = '0';
    document.body.appendChild(ta); ta.select();
    try { document.execCommand('copy'); toast('Copied ' + text); } catch (e) { toast('Copy failed'); }
    document.body.removeChild(ta);
  }

  function abCatalogKey(m, type) {
    return m.xplat && type === 'material' ? 'material@xplat' : type;
  }
  function abFavoritesOpen(m) { return (m.searchRoots || m.open).has('pinned'); }
  function abRefreshFavorites() {
    if (abMounts.some(function(m){ return !m.xplat && abFavoritesOpen(m); })) abFetchFavoriteTypes();
    abMounts.forEach(abRenderTree);
    abMounts.forEach(abRenderInsp);
  }
  function abFetchFavoriteTypes() {
    new Set(abPins.map(function(pin){ return pin.type; })).forEach(abFetchNames);
  }
  function abSetQuery(m, value, reset) {
    m.q = value;
    if (!value.trim()) { m.searchRoots = null; m.searchFolded.clear(); }
    else if (!m.searchRoots || reset) {
      m.searchFolded.clear();
      var keys = AB_TYPES.filter(function(t){ return abCategoryVisible(m, t.id); })
        .map(function(t){ return abCatalogKey(m, t.id); });
      var active = keys.filter(function(key){ return m.open.has(key); });
      if (m.open.has('pinned')) active.push('pinned');
      m.searchRoots = new Set(active.length ? active : keys.filter(function(key){ return !!abNames[key]; }));
    }
    abSyncToolbar(m); abRenderTree(m); abTrimCatalogs();
  }
  function abTypeIcon(t) {
    return '<span class="ab-icon ab-' + t.tone + '">' + iconSvg(t.icon) + '</span>';
  }
  function abMatchLabel(text, query) {
    var at = query ? text.toLowerCase().indexOf(query) : -1;
    if (at < 0) return abEsc(text);
    return abEsc(text.slice(0, at)) + '<mark>' + abEsc(text.slice(at, at + query.length)) + '</mark>'
      + abEsc(text.slice(at + query.length));
  }
  function abStar(path, inTree, header) {
    var saved = abIsPinned(path), label = saved ? 'Remove from Favorites' : 'Add to Favorites';
    return '<button type="button" class="' + (header ? 'btn st-btn ab-pin' : 'icon-button ab-pin' + (inTree ? ' ab-quick' : ' btn')) + (saved ? ' on' : '')
      + '" data-pin' + (inTree ? ' tabindex="-1"' : '') + (abPinsReady ? '' : ' disabled')
      + ' aria-pressed="' + saved + '" aria-label="' + label + '" title="' + label + '">' + iconSvg('star')
      + (header ? '<span>' + (saved ? 'Favorited' : 'Favorite') + '</span>' : '') + '</button>';
  }
  /* Mount at most AB_WINDOW_ROWS rows at once, stepping in AB_WINDOW_STEP chunks with overscan. */
  function abWindowBounds(total, scrollTop) {
    if (total <= 0) return {start:0, end:0};
    var first = Math.max(0, Math.floor((scrollTop || 0) / AB_ROW_HEIGHT));
    var block = Math.floor(first / AB_WINDOW_STEP) * AB_WINDOW_STEP;
    var start = Math.max(0, block - AB_WINDOW_STEP);
    if (start + AB_WINDOW_ROWS > total) start = Math.max(0, total - AB_WINDOW_ROWS);
    return {start:start, end:Math.min(total, start + AB_WINDOW_ROWS)};
  }
  function abRowAttrs(m, r) {
    return ' role="treeitem" aria-level="' + r.depth + '" data-row="' + r.index + '" id="ab-' + m.mode + '-' + r.index + '"';
  }
  function abRenderRow(m, r, query) {
    var d = Math.max(0, (r.depth || 1) - 1);
    var nestCls = d > 0 ? ' ab-nested' : '';
    var nestStyle = d > 0 ? ' style="--ab-d:' + d + '"' : '';
    if (r.kind === 'note') {
      return '<div class="ab-note' + nestCls + '"' + nestStyle + '>' + r.text + '</div>';
    }
    var isKb = r.key === m.cursor;
    if (r.kind === 'category' || r.kind === 'folder' || r.kind === 'group') {
      return '<div class="pf-folder-head ab-folder-head' + (r.kind === 'group' ? ' ab-group-head' : '') + (r.expanded ? ' pf-open' : '') + nestCls + (isKb ? ' kb' : '') + '"'
        + nestStyle + abRowAttrs(m, r) + ' aria-expanded="' + r.expanded + '"><span class="pf-caret">' + iconSvg('chevron-down') + '</span>'
        + r.icon + '<span class="pf-fname" title="' + abEsc(r.label) + '">' + abEsc(r.label) + '</span>'
        + '<span class="ab-count">' + (r.count == null ? '&ndash;' : r.count.toLocaleString()) + '</span>'
        + (abExportFolderOk(m, r) ? '<button type="button" class="icon-button ab-quick ab-export-quick" tabindex="-1" data-ab-export-folder="1"'
          + ' aria-haspopup="menu" aria-expanded="false" aria-label="Export folder" title="Export folder...">' + iconSvg('upload') + '</button>' : '')
        + '</div>';
    }
    var t = abType(r.type);
    var selected = m.sel === r.path && m.type === r.type;
    var campaign = abSourceOf(r.type, r.path) === 'campaign';
    var cut = r.label.lastIndexOf('/'), name = abMatchLabel(r.label.slice(cut + 1), query);
    if (query.indexOf('/') >= 0) name = abMatchLabel(r.label, query);
    else if (cut >= 0) name += ' <span class="ab-location">' + abMatchLabel(r.label.slice(0, cut), query) + '</span>';
    return '<div class="entity-item ab-file' + (selected ? ' selected' : '') + nestCls + (isKb ? ' kb' : '') + '"'
      + nestStyle + abRowAttrs(m, r) + ' aria-selected="' + selected + '" title="' + abEsc(r.path) + '">'
      + (t ? abTypeIcon(t) : iconSvg('folder'))
      + '<span class="ab-name">' + name + '</span>'
      + (campaign ? '<span class="ab-campaign">Campaign</span>' : '')
      + abStar(r.path, true) + '<button type="button" class="icon-button ab-quick" tabindex="-1" data-copy="'
      + abEsc(r.path) + '" aria-label="Copy path" title="Copy path">' + iconSvg('copy') + '</button></div>';
  }
  function abRenderWindow(m, force) {
    var tree = m.el('tree'), vrows = m.vrows || [], total = vrows.length;
    var b = abWindowBounds(total, tree.scrollTop);
    if (!force && b.start === m.winStart && b.end === m.winEnd) return;
    var query = m.q.trim().toLowerCase();
    var active = document.activeElement, restoreFocus = tree.contains(active) && active !== tree;
    var html = '';
    if (b.start > 0)
      html += '<div class="ab-window-spacer" aria-hidden="true" style="height:' + (b.start * AB_ROW_HEIGHT) + 'px"></div>';
    for (var i = b.start; i < b.end; i++) html += abRenderRow(m, vrows[i], query);
    if (b.end < total)
      html += '<div class="ab-window-spacer" aria-hidden="true" style="height:' + ((total - b.end) * AB_ROW_HEIGHT) + 'px"></div>';
    tree.innerHTML = html;
    m.winStart = b.start; m.winEnd = b.end;
    if (restoreFocus) tree.focus({preventScroll:true});
    var cur = m.rows.find(function(r){ return r.key === m.cursor; });
    if (cur && cur.vindex >= b.start && cur.vindex < b.end) {
      var el = tree.querySelector('[data-row="' + cur.index + '"]');
      if (el) {
        el.classList.add('kb');
        el.querySelectorAll('button').forEach(function(btn){ btn.tabIndex = 0; });
        tree.setAttribute('aria-activedescendant', el.id);
      }
    }
  }
  function abRenderTree(m) {
    var tree = m.el('tree'), query = m.q.trim().toLowerCase(), roots = m.searchRoots || m.open;
    var source = m.xplat ? 'all' : m.source;
    var types = AB_TYPES.filter(function(t){ return abCategoryVisible(m, t.id); });
    var visibleTypes = new Set(types.map(function(t){ return t.id; }));
    var total = 0, hits = 0, shown = 0, truncated = false;
    var rows = [], vrows = [];
    var scroll = tree.scrollTop || 0;
    function row(kind, parent, type, path) {
      var key = JSON.stringify([kind, parent ? parent.scope : '', type, path]);
      var item = {kind:kind, type:type, path:path, parent:parent, key:key, scope:parent ? parent.scope : type,
                  depth:parent ? parent.depth + 1 : 1, index:rows.length, vindex:vrows.length};
      rows.push(item);
      vrows.push(item);
      return item;
    }
    function note(parent, message) {
      vrows.push({kind:'note', depth:parent ? parent.depth + 1 : 1, text:message});
    }
    function file(parent, type, path, label) {
      var r = row('file', parent, type, path);
      r.label = label;
    }
    function branch(parent, node) {
      var length = node.dirKeys.length + node.files.length;
      if (!length) {
        note(parent, parent.type === 'pinned' && !abPins.length
          ? 'No favorites yet. Click the star on any asset to save it here.' : 'No assets match these filters.');
        return;
      }
      for (var i = 0; i < node.dirKeys.length; i++) {
        var dir = node.dirKeys[i], child = node.dirs[dir];
        var path = parent.path ? parent.path + '/' + dir : dir;
        var r = row('folder', parent, parent.type, path);
        var open = m.open.has(r.key);
        r.label = dir;
        r.icon = '<span class="tree-icon">' + iconSvg(open ? 'folder-open' : 'folder') + '</span>';
        r.count = child.n;
        r.expanded = open;
        if (open) branch(r, child);
      }
      for (var j = 0; j < node.files.length; j++) {
        var f = node.files[j];
        var type = parent.type === 'pinned' ? abPinTypeOf(f.path) : parent.type;
        file(parent, type, f.path, f.name);
      }
    }
    /* A category row, under `group` when it belongs to a folder. A collapsed folder still counts
     * its categories (and their matches) without listing them. Returns the category's count. */
    function category(t, group) {
      var key = abCatalogKey(m, t.id), pinned = t === AB_FAVORITES;
      if (query && !pinned && roots.size && !roots.has(key)) return 0;
      var listed = !group || group.expanded;
      var root = listed ? row('category', group || null, t.id, '') : {kind:'category', type:t.id, depth:2};
      root.scope = key;
      var open = listed && roots.has(key) && !(query && m.searchFolded.has(key)), names = abNames[key];
      var pendingSource = pinned && source !== 'all' && abPins.some(function(p){ return visibleTypes.has(p.type) && !abSources[p.type]; });
      if (pinned && (source !== 'all' || m.xplat || m.matchClass !== null)) {
        names = names.filter(function(name) {
          var type = abPinTypeOf(name);
          return visibleTypes.has(type) && (!m.xplat || abXplatOf(name))
            && (source === 'all' || (abSources[type] && abSourceOf(type, name) === source));
        });
      }
      var count = pinned || key === 'material@xplat' ? names.length : source === 'all' ? abCounts[key]
        : abSourceCounts[key] && abSourceCounts[key][source];
      if (!pinned) total += count || 0;
      var matches = [];
      if (query && roots.has(key) && names) {
        count = 0;
        for (var i = 0; i < names.length; i++) {
          var path = names[i];
          if (path.toLowerCase().indexOf(query) < 0 || (!pinned && source !== 'all' && abSourceOf(t.id, path) !== source)) continue;
          count++;
          if (!open) continue;
          if (shown < AB_MAX_HITS) { matches.push(path); shown++; }
          else truncated = true;
        }
        hits += count;
      }
      root.label = t.label;
      root.icon = abTypeIcon(t);
      root.count = pendingSource ? null : count;
      root.expanded = open;
      var known = root.count;
      if (!open) return known;
      if (!names || (pinned && !abPinsReady) || pendingSource) { note(root, 'Loading assets...'); return known; }
      if (!query) {
        var node = pinned && names !== abNames[key] ? abBuildFlat(names) : abTree(key, source);
        branch(root, node);
        return known;
      }
      if (pinned && !abPins.length) { note(root, 'No favorites yet. Click the star on any asset to save it here.'); return known; }
      for (var k = 0; k < matches.length; k++) file(root, pinned ? abPinTypeOf(matches[k]) : t.id, matches[k], matches[k]);
      return known;
    }
    /* A folder of categories. It opens on its own while a search or the Matches selection filter
     * narrows its contents, until the user folds it; an explicit toggle always wins. */
    function group(g, members) {
      var listed = members.filter(function(t){
        return !query || !roots.size || roots.has(abCatalogKey(m, t.id));
      });
      if (!listed.length) return;
      var gkey = 'group:' + g.id, state = m.groups[gkey];
      var r = row('group', null, gkey, '');
      r.scope = gkey;
      r.label = g.label;
      r.expanded = state !== undefined ? state : (m.matchClass !== null || (!!query && roots.size > 0));
      r.icon = '<span class="tree-icon">' + iconSvg(r.expanded ? 'folder-open' : 'folder') + '</span>';
      var sum = 0, any = false;
      listed.forEach(function(t){
        var n = category(t, r);
        if (typeof n === 'number') { sum += n; any = true; }
      });
      r.count = any ? sum : null;
    }
    category(AB_FAVORITES);
    types.forEach(function(t){ if (!t.group) category(t); });
    AB_GROUPS.forEach(function(g){
      group(g, types.filter(function(t){ return t.group === g.id; }));
    });
    if (!types.length) note(null, m.xplat
      ? 'No matching textures. The selected entity cannot take a material.'
      : 'No assets can be applied to the selected entity.');
    m.rows = rows;
    m.vrows = vrows;
    var current = rows.find(function(r){ return r.key === m.cursor; });
    m.cursor = (current || rows[0]) ? (current || rows[0]).key : null;
    if (tree.scrollTop !== undefined) tree.scrollTop = Math.min(scroll, vrows.length * AB_ROW_HEIGHT);
    abRenderWindow(m, true);
    m.el('cnt').textContent = (query ? hits : total).toLocaleString();
    m.el('cnt').hidden = !query && types.some(function(t){ return abCounts[t.id] === undefined; });
    m.el('cnt').title = query ? 'Matching assets' : 'Assets in known catalogs';
    var notice = m.el('notice');
    notice.textContent = !query || !types.length ? '' : truncated ? 'Showing first ' + AB_MAX_HITS + ' matches'
      : roots.size ? hits + (hits === 1 ? ' match' : ' matches') : 'Open a category to search its assets.';
    notice.hidden = !notice.textContent;
  }
  /* Mirror the backend's single audition slot. A new sound replaces the previous
   * one, and an empty name stops it. soundPreviewResult corrects local state. */
  var abSoundPlaying = null;

  /* Hold preview mode while the browser is visible and this window has focus.
   * Changing its cvars suspends/resumes audio, so avoid toggling them per sound.
   * Blur closes the session, stops auditioning, and restores editor audio. */
  var abSessionOn = false;
  var abWinFocused = (typeof document !== 'undefined' && typeof document.hasFocus === 'function') ? document.hasFocus() : true;
  function abBrowserOnScreen() {
    return assetModalOpen() ||
           document.getElementById('panel-assets').style.display !== 'none';
  }
  function abSyncSoundSession() { abSoundSession(abBrowserOnScreen() && abWinFocused); }
  function abSoundSession(on) {
    on = !!on;
    if (on === abSessionOn) return;
    abSessionOn = on;
    /* Closing the backend session stops the emitter; clear only the displayed playback state. */
    if (!on) {
      if (abSoundPlaying) { abSoundPlaying = null; abRefreshModalInspectors(); }
      if (typeof abTabMount !== 'undefined' && abTabMount && abTabMount.wb)
        abTabMount.wb.dispatch({kind: 'soundSessionOff'});
    }
    post({cmd:'soundSession', on: on ? 1 : 0});
  }
  if (typeof window !== 'undefined' && window.addEventListener) {
    window.addEventListener('focus', function(){ abWinFocused = true;  abSyncSoundSession(); });
    window.addEventListener('blur',  function(){ abWinFocused = false; abSyncSoundSession(); });
  }

  function abAudition(path) {
    if (!path) return;
    if (abSoundPlaying === path) { abAuditionStop(); return; }
    abSoundPlaying = path;                 /* optimistic, so the button answers the click at once */
    abRefreshInspectors();
    post({cmd:'soundPreview', name: path});
  }
  function abAuditionStop() {
    if (!abSoundPlaying) return;
    abSoundPlaying = null;
    abRefreshInspectors();
    post({cmd:'soundPreview', name: ''});
  }
  /* The one line naming the features that are off this session (feature_health.h). */
  function showFeaturesOff(line) {
    var bar = document.getElementById('featuresOff');
    if (!bar || bar.textContent === line) return;
    bar.textContent = line;
    bar.hidden = !line;
  }

  function onSoundPreviewResult(d) {
    /* Apply backend results only to the current request; a late refusal must not clear newer playback. */
    if (d.playing) { if (d.name) abSoundPlaying = d.name; }
    else if (d.name && abSoundPlaying === d.name) {
      toast(d.reason || 'That sound could not be played. Open a map in the SnapMap editor and try again.', 'err');
      abSoundPlaying = null;
    }
    /* Only modal pickers render the legacy play card here; the Workbench audio stage handles
     * soundPreviewResult directly without tearing down its inspector buttons or sliders. */
    abRefreshModalInspectors();
  }

  var AB_KB_SELECT_DELAY = 120;
  function abCursor(m, row, scroll) {
    if (!row) { m.cursor = null; return; }
    var tree = m.el('tree');
    m.cursor = row.key;
    if (scroll !== false) {
      var rowTop = row.vindex * AB_ROW_HEIGHT, rowBottom = rowTop + AB_ROW_HEIGHT;
      var viewH = Math.max(tree.clientHeight || 0, AB_ROW_HEIGHT);
      var st = tree.scrollTop || 0;
      if (rowTop < st) tree.scrollTop = rowTop;
      else if (rowBottom > st + viewH) tree.scrollTop = rowBottom - viewH;
      abRenderWindow(m, false);
    }
    var old = tree.querySelector('.kb');
    if (old) {
      old.classList.remove('kb');
      old.querySelectorAll('button').forEach(function(b){ b.tabIndex = -1; });
    }
    var el = tree.querySelector('[data-row="' + row.index + '"]');
    if (!el) return;
    el.classList.add('kb');
    el.querySelectorAll('button').forEach(function(b){ b.tabIndex = 0; });
    tree.setAttribute('aria-activedescendant', el.id);
    if (scroll !== false) el.scrollIntoView({block:'nearest'});
  }
  function abActivate(m, r) {
    if (r.kind === 'file') {
      if (m.sel !== r.path || m.type !== r.type) abSelect(m, r.path, r.type);
      return;
    }
    if (r.kind === 'group') {
      m.groups[r.scope] = !r.expanded;
      abRenderTree(m);
      return;
    }
    var category = r.kind === 'category', key = category ? r.scope : r.key;
    var set = category && m.searchRoots ? m.searchRoots : m.open;
    if (r.expanded) {
      if (m.searchRoots && category) m.searchFolded.add(key); else set.delete(key);
    } else {
      if (category) m.searchFolded.delete(key);
      set.add(key);
      if (category && r.type === 'pinned' && !m.xplat) abFetchFavoriteTypes();
      else if (category && r.scope !== 'material@xplat') abFetch(r.type);
    }
    abTrimCatalogs(); abRenderTree(m);
  }
  function abOnKey(m, e) {
    if (e.defaultPrevented || e.altKey || e.ctrlKey || e.metaKey || e.target.closest('button')) return;
    var input = e.target === m.el('q'), key = e.key;
    if (input && key !== 'ArrowDown' && key !== 'ArrowUp' && key !== 'Enter') return;
    var r = m.rows.find(function(row){ return row.key === m.cursor; }) || m.rows[0];
    var next = null;
    if (input && (key === 'ArrowDown' || key === 'ArrowUp' || key === 'Enter')) {
      var matches = m.q.trim() ? m.rows.filter(function(row){ return row.kind === 'file'; }) : [];
      var candidates = matches.length ? matches : m.rows;
      next = candidates[key === 'ArrowUp' ? candidates.length - 1 : 0];
      if (key === 'Enter') { abCursor(m, next); abActivate(m, next); next = null; }
    } else if (key === 'ArrowDown' || key === 'ArrowUp') {
      next = m.rows[Math.max(0, Math.min(m.rows.length - 1, r.index + (key === 'ArrowDown' ? 1 : -1)))];
    } else if (key === 'ArrowRight') {
      if (r.expanded === false) abActivate(m, r);
      else if (m.rows[r.index + 1] && m.rows[r.index + 1].parent === r) next = m.rows[r.index + 1];
    } else if (key === 'ArrowLeft' || key === 'Backspace') {
      if (r.expanded) abActivate(m, r); else next = r.parent;
    } else if (key === 'Enter' || key === ' ') abActivate(m, r);
    else return;
    e.preventDefault(); e.stopPropagation();
    clearTimeout(m.kbSelectTimer);
    if (input) m.el('tree').focus();
    if (!next) return;
    abCursor(m, next);
    if (next.kind === 'file') m.kbSelectTimer = setTimeout(function() {
      if (m.cursor === next.key && m.el('tree') === document.activeElement) abActivate(m, next);
    }, AB_KB_SELECT_DELAY);
  }

  var abIdsPending = null;
  function abEditorIdsResult(msg) {
    var pending = abIdsPending, data = msg.data || {};
    if (!pending || (data.tile && data.tile !== pending.tile)) return;
    abIdsPending = null;
    if (pending.mount.sel !== pending.tile) return;
    pending.mount.editorIds = {tile:pending.tile, pages:data.sheets || [],
      message:data.message || msg.message || ''};
    if (pending.done) pending.done(pending.mount.editorIds);
    else abRenderInsp(pending.mount);
  }
  function abEditorBindings(m, path) {
    var result = m.editorIds;
    if (abIdsPending && abIdsPending.mount === m && abIdsPending.tile === path)
      return '<div class="ab-sect">Reading property IDs&hellip;</div>';
    if (!result || result.tile !== path)
      return '<div class="ab-sect"><button class="btn" data-editor-ids="1">Show property IDs</button></div>';
    if (!result.pages.length)
      return '<div class="ab-sect">' + abEsc(result.message || 'This tile has no property sheets.')
        + (result.message ? ' <button class="btn" data-editor-ids="1">Retry</button>' : '') + '</div>';
    function copy(id) {
      return '<button class="btn" data-copy="' + abEsc(id) + '" title="Copy ID">' + abEsc(id) + '</button>';
    }
    return result.pages.map(function(page) {
      return '<div class="ab-sect"><div class="panel-title">' + copy(page.id) + '</div>'
        + page.properties.map(copy).join(' ') + '</div>';
    }).join('');
  }
  function abIdentity(m, t) {
    var path = m.sel, type = m.type, leaf = path.slice(path.lastIndexOf('/') + 1);
    var src = type === 'material' && abXplatOf(path) && (m.xplat || !abSources[type] || !abSources[type][path.toLowerCase()])
      ? 'Cross-platform' : abSources[type]
      ? (abSourceOf(type, path) === 'campaign' ? 'Campaign' : 'SnapMap') : '';
    var h = '<section class="ab-card ab-summary"><div class="ab-identity">' + abTypeIcon(t)
      + '<div class="ab-heading"><div class="ab-category">' + abEsc(t.label) + (src ? ' - ' + src : '') + '</div>'
      + '<strong>' + abEsc(leaf) + '</strong></div>' + abStar(path, false) + '</div>';
    /* The Workbench's audio stage carries its own audition controls; the modal keeps this one. */
    if (type === 'sound' && !m.wb) {
      var on = abSoundPlaying === path, bank = abBankOf(path);
      h += '<div class="ab-audition' + (on ? ' playing' : '') + '">'
        + '<button type="button" class="btn ab-play icon-button" data-ab-audition="1" title="'
        +   (on ? 'Stop preview' : 'Play sound') + '">'
        +   iconSvg(on ? 'square' : 'play') + '</button>'
        + '<span role="status">' + (on ? 'Playing' : 'Preview sound') + '</span>'
        + (bank && bank !== AB_NO_BANK ? '<span class="ab-bank" title="Soundbank">' + abEsc(bank) + '</span>' : '')
        + '</div>';
    } else if (abPreviewable(type) && !m.wb) {
      h += '<div class="ab-preview"><img class="ab-thumb" data-ab="img" alt="Texture preview" hidden>'
        + '<div class="ab-preview-note" data-ab="nothumb">Loading a preview...</div>'
        + '<span class="ab-dims" data-ab="dims"></span></div>';
    } else if (type === 'module' || type === 'bmodel' || type === 'clipmodel') {
      var hasPair = (type === 'module' && abModuleClip(path)) ||
                    (type === 'bmodel' && abModelPlacementOf(path) && abModelPlacementOf(path).hasClip);
      var note = type === 'clipmodel' ? 'An invisible shape that makes a model solid.'
        : hasPair ? ''
        : 'Geometry only. This piece has no paired collision shape.';
      if (note) h += '<div class="ab-description">' + note + '</div>';
    } else if (type === 'light' && abQualified(AB_KIND_LIGHTATLAS, path)) {
      h += '<div class="ab-description">A baked light atlas. It has no light material for a light to use.</div>';
    } else if (type === 'model' && abQualified(AB_KIND_PARTMESH, path)) {
      h += '<div class="ab-description">A mesh that particles draw. No model field can use it.</div>';
    }
    return h + '</section>';
  }
  /* An option may carry `why`, one line saying what choosing it does: the list then shows it under the
   * option's title, as Apply to selection shows it under each carrier. data-label keeps the title alone
   * for the closed field. */
  function abComboHtml(attr, options, current, ariaLabel) {
    var cur = String(current), shown = options.length ? options[0].label : '';
    for (var i = 0; i < options.length; i++) if (String(options[i].value) === cur) { shown = options[i].label; break; }
    var h = '<div class="combo ab-combo" data-ab="' + abEsc(attr) + '" role="combobox" aria-haspopup="listbox" aria-expanded="false">'
      + '<input type="text" class="ab-combo-input" readonly aria-label="' + abEsc(ariaLabel) + '" value="' + abEsc(shown) + '">'
      + '<button type="button" class="combo-arrow icon-button" tabindex="-1" aria-label="Show ' + abEsc(ariaLabel) + ' options">'
      + iconSvg('chevron-down') + '</button><div class="combo-list" role="listbox">';
    for (var j = 0; j < options.length; j++) {
      var o = options[j], active = String(o.value) === cur, dis = !!o.disabled;
      h += '<div class="combo-opt' + (active ? ' active' : '') + (dis ? ' disabled' : '')
        + '" role="option" aria-selected="' + (active ? 'true' : 'false') + '"'
        + (dis ? ' aria-disabled="true"' : '')
        + ' data-value="' + abEsc(o.value) + '" data-label="' + abEsc(o.label) + '">'
        + (o.why ? '<span class="combo-opt-title">' + abEsc(o.label) + '</span><span class="why">' + abEsc(o.why) + '</span>'
                 : abEsc(o.label)) + '</div>';
    }
    return h + '</div></div>';
  }
  function abComboOptLabel(opt) {
    var label = opt.getAttribute('data-label');
    return label !== null && label !== undefined ? label : opt.textContent;
  }
  function abReferenceCard(m, t) {
    var path = m.sel, type = m.type;
    if (m.wb) return '';
    return '<section class="ab-card ab-reference"><h3>Copy &amp; reference</h3>'
      + (t.guide ? '<p class="ab-description">' + t.guide + '</p>' : '')
      + '<div class="ab-pathrow"><input type="text" readonly data-ab="path" aria-label="Asset path" value="' + abEsc(path) + '">'
      + (type === 'snapDef' ? '<button class="btn" data-copy="' + abEsc(path) + '">Copy editor ID</button>'
        : '<button class="btn" data-copy="' + abEsc(path) + '" title="Copy path">' + iconSvg('copy') + ' Copy</button>')
      + '</div>' + (type === 'snapDef' ? abEditorBindings(m, path) : '') + '</section>';
  }
  function abMappingFields(m) {
    var xpSel = abRectOf(m.sel);
    var rampSel = (m.ramp === undefined) ? AB_RAMP_DEFAULT : m.ramp;
    var rampOpts = [
      {value: 'keep', label: 'Keep the entity\u2019s own (write ' + AB_RAMP_DEFAULT + ' if it has none)'},
      {value: 'none', label: 'No ramp -- leave it unset (one tile per 426 units)'}
    ];
    for (var ri = 0; ri < AB_RAMP_RATES.length; ri++) {
      var rr = AB_RAMP_RATES[ri];
      rampOpts.push({value: String(rr), label: abRampLabel(xpSel, rr)});
    }
    var h = '<div class="ab-field"><span>Tile every'
       + abComboHtml('ramp', rampOpts, String(rampSel), 'Tile every')
       + '<span class="why">' + (xpSel && xpSel.w !== xpSel.h
            ? 'This texture is ' + xpSel.w + '&times;' + xpSel.h + ', so the rate is aspect-corrected '
            + 'to fit one undistorted copy.'
            : 'Distance between texture repeats on the surface.') + '</span></span></div>'
       + '<label class="ab-field"><span>Bloom mask'
       + '<input type="number" step="any" min="0" data-ab="bloom" list="abBloom-' + m.mode + '" '
       +   'placeholder="Keep current value" value="'
       +   (m.bloom === 'none' ? '' : (m.bloom === undefined ? AB_BLOOM_DEFAULT : m.bloom)) + '">'
       + '<datalist id="abBloom-' + m.mode + '">';
    for (var bi = 0; bi < AB_BLOOM_VALUES.length; bi++)
      h += '<option value="' + AB_BLOOM_VALUES[bi] + '">';
    return h + '</datalist>'
       + '<span class="why">Raises or lowers how emissive this material is. 100 is a good default. '
       + 'Turn it down for anything already emissive. Leave it blank to leave the entity&rsquo;s '
       + 'own setting alone.</span></span></label>';
  }
  function abApplyCard(m, opts, reason, inline) {
    /* In the Workbench drawer, modules own their unified "Use in map" card, and single-carrier
     * types with no mapping controls skip this card because the sticky footer carries Apply. */
    if (!inline && m.type === 'module') return '';
    if (!inline && opts.length <= 1 && m.carrier !== 'vm') return '';
    var name = abHasTarget() ? abEsc(abTargetName()) : '';
    var h = '<section class="ab-card ab-apply"><h3>Apply to selection</h3>'
      + (inline ? '<div class="ab-target">' + (name ? 'Selected: <strong>' + name + '</strong>' : 'No entity selected') + '</div>' : '');
    opts.forEach(function(opt) {
      if (opts.length === 1) h += '<div class="ab-method"><b>' + opt.label + '</b> ' + opt.why + '</div>';
      else h += '<label class="ab-opt"><input type="radio" name="abCarrier-' + m.mode + '" value="' + opt.id + '"'
        + (opt.id === m.carrier ? ' checked' : '') + '><span><b>' + opt.label + '</b><span class="why">'
        + opt.why + '</span></span></label>';
    });
    if (m.carrier === 'vm') h += abMappingFields(m);
    if (m.carrier === 'cm') {
      if (abHotspot(m.sel)) h += '<p class="ab-description">Panels tile as you resize a blocking volume.</p>';
      else h += '<label class="ab-opt"><input type="checkbox" data-ab="hotspot"' + (m.hotspot ? ' checked' : '')
        + '><span>Use hotspot tiling<span class="why">For panel atlases on blocking volumes.</span></span></label>';
    }
    if (reason && inline) h += '<p class="ab-description">' + abEsc(reason) + '</p>';
    if (!inline) return h + '</section>';
    return h + '<button class="btn' + (reason ? '' : ' primary') + '" data-ab-apply="1"' + (reason ? ' disabled' : '') + '>'
      + (m.mode === 'modal' ? 'Apply to entity' : name ? 'Apply to ' + name : 'Apply to selection') + '</button></section>';
  }
  function abModuleUseCard(m, inline) {
    var all = abCarriers('module', m.sel);
    var items = all.map(function(o){ return {value: o.id, label: o.label, disabled: !o.ok}; });
    var cur = all.some(function(o){ return o.ok && o.id === m.carrier; }) ? m.carrier
      : (all.find(function(o){ return o.ok; }) || all[0]).id;
    var active = all.find(function(o){ return o.id === cur; }) || all[0];
    var placeReason = abPlaceReason(m);
    var isBp = cur === 'bp';
    var hint = placeReason || active.why;
    var h = '<section class="ab-card ab-place ab-module-use"><h3>' + (abCustomModule(m.sel) ? 'Custom module' : 'Use in map') + '</h3>'
      + '<div class="ab-place-row"><span class="ab-place-label">Use as</span>'
      + abComboHtml('moduleuse', items, cur, 'Use as') + '</div>'
      + '<p class="ab-description' + (placeReason ? ' ab-mode-warn' : '') + '">' + abEsc(hint) + '</p>';
    if (!inline) return h + '</section>';
    return h + '<button class="btn' + (placeReason ? '' : ' primary') + '" data-ab-new="1"'
      + (placeReason ? ' disabled title="' + abEsc(placeReason) + '"' : '') + '>'
      + (isBp ? 'Place in Blueprint' : 'Place in map') + '</button></section>';
  }
  function abPlaceCard(m, newOpts, primary, inline) {
    if (m.type === 'module') return abModuleUseCard(m, inline);
    if (!inline && newOpts.length <= 1) return '';
    var placeReason = abPlaceReason(m);
    var h = '<section class="ab-card ab-place"><h3>Place in map</h3>';
    if (newOpts.length > 1) {
      var fallbackOpt = newOpts.find(function(o){ return !o.disabled; }) || newOpts[0];
      var cur = newOpts.some(function(o){ return !o.disabled && o.id === m.variant; }) ? m.variant : fallbackOpt.id;
      var items = newOpts.map(function(o){ return {value: o.id, label: o.label, why: o.why, disabled: !!o.disabled}; });
      var active = newOpts.find(function(o){ return o.id === cur; });
      h += '<div class="ab-place-row"><span class="ab-place-label">Create as</span>'
        + abComboHtml('newvariant', items, cur, 'Create as') + '</div>';
      /* The closed field shows a title only, so the chosen option's line stays readable under it. */
      if (active && active.why && (inline || !placeReason)) h += '<p class="ab-description">' + abEsc(active.why) + '</p>';
    } else h += '<p class="ab-description">Creates a new ' + newOpts[0].label + ' using this asset.</p>';
    if ((m.type === 'model' || m.type === 'bmodel') && abModelCenter(abModelPlacementOf(m.sel)))
      h += '<label class="ab-opt"><input type="checkbox" data-ab="centerModel"' + (m.originalOrigin ? '' : ' checked')
        + '><span>Center on cursor<span class="why">Turn off for pieces that share an origin. The pivot must stay inside a room.</span></span></label>';
    if (placeReason && !inline) h += '<p class="ab-description ab-mode-warn">' + abEsc(placeReason) + '</p>';
    if (!inline) return h + '</section>';
    return h + '<button class="btn' + (primary && !placeReason ? ' primary' : '') + '" data-ab-new="1"'
      + (placeReason ? ' disabled title="' + abEsc(placeReason) + '"' : '') + '>Place in map</button></section>';
  }
  function abPickerActionCard(m) {
    var pk = m.picker;
    if (!pk) return '';
    var label = pk.actionLabel || 'Choose';
    return '<section class="ab-card ab-picker-action">'
      + '<button type="button" class="btn primary" data-ab-pick="1">' + abEsc(label) + '</button>'
      + '</section>';
  }
  function abRenderInsp(m) {
    var body = m.el('insp');
    var empty = '<div class="placeholder ab-empty">' + emptyStateHtml('folder-open', 'Select an asset', EMPTY_ASSETS) + '</div>';
    if (m.wb) {
      var stageSel = abStageSelection(m);
      var stageKey = stageSel ? JSON.stringify([stageSel.type, stageSel.path, stageSel.assetKind]) : '';
      /* Another asset (or none): stop a game-side preview and drop a menu that named the old one. While
       * the Entities-tab picker is open the preview is the picker's own, and closing it stops it. */
      if (stageKey !== (m.wbKey || '')) {
        m.wbKey = stageKey;
        body.scrollTop = 0;
        if (typeof assetModalOpen !== 'function' || !assetModalOpen()) abAuditionStop();
        if (abExportMenuState && (abExportMenuState.key === 'foot' || abExportMenuState.key === 'copy' || abExportMenuState.key === 'map')) abExportMenuClose(false);
      }
      var wbEmpty = m.el('wbEmpty'), wbBody = m.el('wbBody');
      if (wbEmpty) wbEmpty.hidden = !!stageSel;
      if (wbBody) wbBody.hidden = !stageSel;
      m.wb.show(stageSel, '');
      abHeader(m, stageSel);
    }
    if (!m.sel) {
      body.innerHTML = m.wb ? '' : empty;
      if (m.wb) m.el('foot').innerHTML = '';
      return;
    }
    var t = abType(m.type) || AB_FAVORITES;
    if (m.picker) {
      body.innerHTML = abIdentity(m, t) + abPickerActionCard(m) + abReferenceCard(m, t);
      abApplyImage(m);
      return;
    }
    var opts = abCarriers(m.type, m.sel).filter(function(opt){ return opt.ok; });
    if (m.type === 'module') {
      var em = abEdMode();
      var validCarrier = opts.some(function(opt){ return opt.id === m.carrier; });
      if (!validCarrier || (!m.moduleCarrierPinned && em.known)) {
        var wantBp = em.known && em.blueprint && opts.some(function(opt){ return opt.id === 'bp'; });
        m.carrier = wantBp ? 'bp' : (opts.find(function(opt){ return !opt.blueprintOnly; }) || opts[0] || {id:''}).id;
      }
    } else if (!opts.some(function(opt){ return opt.id === m.carrier; })) {
      m.carrier = opts.length ? opts[0].id : '';
    }
    var applyOpts = opts.filter(function(opt){ return !opt.blueprintOnly; });
    var reason = applyOpts.length ? abApplyReason(m) : null, place = abNewOptions(m.type, m.sel);
    /* The tab's drawer keeps the settings here and the buttons in its sticky footer. */
    var inline = !m.wb;
    var inlinePlace = !!(m.wb && m.wb.placesOwnCard && m.wb.placesOwnCard());
    body.innerHTML = (m.wb ? '<div class="ab-stage-insp" data-ab="stageInsp"></div>' : abIdentity(m, t))
      + (applyOpts.length ? abApplyCard(m, applyOpts, reason, inline) : '')
      + (place && !inlinePlace ? abPlaceCard(m, place, !applyOpts.length || !!reason, inline) : '') + abReferenceCard(m, t)
      + (m.wb ? abRelatedCard(m, abRelatedItems(m)) : '');
    if (m.wb) abRenderFoot(m);
    abApplyImage(m);
  }
  /* The drawer's stage sections and footer: the stage's own footer, or Apply / Place. */
  function abRenderFoot(m) {
    if (!m.wb) return;
    var foot = m.el('foot');
    if (!m.wb.renderInspector(m.el('stageInsp'), foot)) foot.innerHTML = abDefaultFooter(m);
  }
  /* Paint whatever pixels this mount already has for its selection. Kept separate from
   * abRenderInsp so an image reply does not have to rebuild the whole inspector. */
  function abApplyImage(m) {
    var img = m.el('img'), no = m.el('nothumb'), dims = m.el('dims');
    if (!img || !no) return;
    if (m.pvUri) {
      img.onload = function(){ if (dims) dims.textContent = img.naturalWidth + ' x ' + img.naturalHeight; };
      img.src = m.pvUri; img.hidden = false; no.hidden = true;
    } else {
      img.hidden = true; img.removeAttribute('src');
      no.hidden = false; no.textContent = m.pvNote || 'Loading a preview...';
      if (dims) dims.textContent = '';
    }
  }
  function abStatus(m, s) {
    var e = m.el('pvstatus');
    if (e) e.textContent = m.wb ? '' : s || '';
  }

  /* Request asynchronous decoding. The worker signals success or failure. */

  /* Drop complete preview data URIs when no view presents them to release strings and pixels. */
  function abForgetPreview(m) {
    if (abPendingVM && abPendingVM.m === m) abPendingVM = null;
    if (abPendingNewVM && abPendingNewVM.m === m) abPendingNewVM = null;
    var hadRequest = !!(m.sel || m.pvUri);
    m.sel = null;
    m.pvUri = null;
    m.pvNote = null;
    clearTimeout(m.kbSelectTimer);
    abStatus(m, '');
    if (m.mode === 'modal') document.getElementById('amPath').textContent = 'Nothing selected.';
    if (hadRequest && abActive === m) post({cmd:'cancelPreview'});
  }

  /* Only materials and images have pixel previews; the other stages request their own data. */
  function abPreviewable(type) { return type === 'material' || type === 'image'; }

  function abPreviewKind(m) {
    var selectedType = abType(m.type);
    return selectedType ? selectedType.kind : -1;
  }

  function abRequestPreview(m, path) {
    post({cmd:'requestPreview', name:path, assetKind:abPreviewKind(m)});
  }

  function abClearSelection(m) {
    if (!m || !m.sel) return;
    abForgetPreview(m);
    m.editorIds = null;
    abPaintSelection(m);
    abRenderInsp(m);
  }

  /* A selection changes only the matching leaves. Keep the current scroll position,
   * keyboard focus and the rest of a large search result in place. */
  function abPaintSelection(m) {
    var tree = m.el('tree');
    tree.querySelectorAll('[aria-selected="true"]').forEach(function(el) {
      el.classList.remove('selected'); el.setAttribute('aria-selected','false');
    });
    m.rows.forEach(function(r) {
      if (r.kind !== 'file' || r.path !== m.sel || r.type !== m.type) return;
      var el = tree.querySelector('[data-row="' + r.index + '"]');
      if (!el) return; /* The virtual tree paints the selection when the row enters view. */
      el.classList.add('selected'); el.setAttribute('aria-selected','true');
    });
  }
  function abSelect(m, path, type) {
    abForgetPreview(m);
    if (type !== m.type || path !== m.sel) {
      m.hotspot = false;
      if (type === 'material' && abHotspot(path)) m.carrier = 'cm';
    }
    if (type !== m.type) m.variant = null;
    m.editorIds = null;
    m.type = type;
    m.sel = path;
    abActive = m;
    if (m.mode === 'modal') {
      var pe = document.getElementById('amPath');
      if (pe) pe.textContent = path;
    }
    if (type === 'sound' && !abSndBank) abRequestKind(AB_KIND_SNDBANK);
    abFetchQualifier(type);
    if (type === 'entityDef' && m.mode === 'modal' && !abEntityPlacementOf(path)) {
      abRequestEntityPlacement(m, path);
    }
    if ((type === 'model' || type === 'bmodel') && !abQualified(AB_KIND_PARTMESH, path)) {
      var pkey = String(path).toLowerCase();
      if (!abModelPlacementOf(path) && !abPendingPlacement[pkey]) {
        var pst = abStageSelection(m);
        abPendingPlacement[pkey] = 1;
        post({cmd:'modelPlacementInfo', name: path, assetKind: pst ? pst.assetKind : 2});
      }
    }
    if (!abPreviewable(m.type)) {
      abStatus(m, '');
      abPaintSelection(m); abRenderInsp(m);
      return;
    }
    m.pvNote = 'Loading a preview...';
    abPaintSelection(m); abRenderInsp(m);
    abStatus(m, 'Requesting...');
    if (type === 'material' && !abVtOnly) abRequestKind(AB_KIND_VTONLY);
    abRequestPreview(m, path);
    /* Fetch missing atlas dimensions for aspect-correct tiling; baked and cached
     * rectangles need no request. Unknown dimensions retain the square fallback. */
    if (m.type === 'material' && !abRectOf(path)) post({cmd:'materialRect', name: path});
    if (m.type === 'material') {
      var dkey = String(path).toLowerCase();
      if ((!abDimsCache[dkey] || typeof abDimsCache[dkey].projectable !== 'boolean') && !abPendingDims[dkey]) {
        var dst = abStageSelection(m);
        abPendingDims[dkey] = 1;
        post({cmd:'materialDims', name: path, assetKind: dst ? dst.assetKind : 0});
      }
    }
  }

  function onPreviewRequested(d) {
    var m = abActive; if (!m) return;
    if (!m.sel || d.name !== m.sel || !abPreviewable(m.type)) return;
    if (!d.ok) {
      m.pvUri = null;
      m.pvNote = 'No preview for this asset.';
      abStatus(m, 'no preview'); abApplyImage(m);
      return;
    }
    abStatus(m, 'decoding...');
  }
  function onPreviewImage(d) {
    var m = abActive; if (!m) return;
    if (!m.sel || d.name !== m.sel || !abPreviewable(m.type)) return;
    if (d.ok && d.uri) {
      m.pvUri = d.uri; m.pvNote = null;
      abStatus(m, ''); abApplyImage(m);
    } else if (d.reason) {
      /* The decode failed and the backend says why: stop waiting and show it. */
      m.pvUri = null; m.pvNote = d.reason;
      abStatus(m, 'no preview'); abApplyImage(m);
    }
  }

  /* Fetch an expanded catalog with its qualifier: atlas-only names for materials
   * or bank grouping for sounds. Unvisited rows keep no catalog in memory. */
  var abPendingKinds = {};
  function abRequestKind(kind) {
    if (abPendingKinds[kind]) return;
    abPendingKinds[kind] = 1;
    post({cmd:'listAssets', assetKind:kind});
  }
  function abFetchNames(type) {
    var t = abType(type);
    if (!t) return;
    abTouchCatalog(type);
    if (!abNames[type]) abRequestKind(t.kind);
  }
  function abFetch(type) {
    abFetchNames(type);
    if (type === 'material' && !abVtOnly) abRequestKind(AB_KIND_VTONLY);
    if (type === 'sound' && !abSndBank) abRequestKind(AB_KIND_SNDBANK);
    abFetchQualifier(type);
  }
  /* Only the Modules list includes dynamic mod rows. Both mounts share
   * that catalog. Discard a reply already in flight before asking again. */
  var abCatalogRevision = null;
  function abModsPublished(revision) {
    var before = abCatalogRevision;
    abCatalogRevision = revision;
    if (before === null || before === revision) return;
    post({cmd:'settingsLoad'}); /* Player skins, HUDs, scripts and settings. */
    var kind = abType('module').kind;
    delete abNames.module;
    delete abSources.module;
    delete abCounts.module;
    delete abSourceCounts.module;
    delete abTrees.module;
    delete abTrees['module@snapmap'];
    delete abTrees['module@campaign'];
    abPinsRebuild();
    abMounts.forEach(function(m) {
      if (m.type === 'module' && abCustomModule(m.sel)) abClearSelection(m);
    });
    if (abPendingKinds[kind]) abPendingKinds[kind] = 2;
    else if (abCatalogResident('module')) abRequestKind(kind);
    abMounts.forEach(abRenderTree);
  }
  function onAssetList(d) {
    if (abPendingKinds[d.assetKind] === 2) {
      delete abPendingKinds[d.assetKind];
      if (abCatalogResident('module')) abRequestKind(d.assetKind);
      return;
    }
    delete abPendingKinds[d.assetKind];
    if (d.assetKind === AB_KIND_SNDBANK) {
      var map = {};
      var bl = (d.names || '').split('\n');
      for (var b = 0; b < bl.length; b++) {
        if (!bl[b]) continue;
        var cut = bl[b].lastIndexOf('|');       /* last '|' -- a name could contain one, a bank cannot */
        if (cut < 0) continue;
        var nm = bl[b].slice(0, cut), bk = bl[b].slice(cut + 1);
        if (!nm || !bk) continue;
        map[nm.toLowerCase()] = bk;
      }
      abSndBank = map;
      /* Rebuild each source view with the new bank folders. */
      abTrees['sound'] = null;
      abTrees['sound@snapmap'] = null;
      abTrees['sound@campaign'] = null;
      abMounts.forEach(abRenderTree);
      abMounts.forEach(function(m){ if (m.type === 'sound') abRenderInsp(m); });
      return;
    }
    if (d.assetKind === AB_KIND_LIGHTATLAS || d.assetKind === AB_KIND_PARTMESH) {
      var q = {}, qn = (d.names || '').split('\n');
      for (var qi = 0; qi < qn.length; qi++) if (qn[qi]) q[qn[qi].toLowerCase()] = 1;
      abQualifiers[d.assetKind] = q;
      for (var qm = 0; qm < abMounts.length; qm++) abRenderInsp(abMounts[qm]);
      return;
    }
    if (d.assetKind === AB_KIND_VTONLY) {
      var vt = {};
      var vn = (d.names || '').split('\n');
      for (var v = 0; v < vn.length; v++) if (vn[v]) vt[vn[v].toLowerCase()] = 1;
      abVtOnly = vt;
      /* Re-render: any inspector already on screen was drawn under the "assume it has a decl"
       * default and may be offering a carrier this name cannot actually use. */
      for (var k = 0; k < abMounts.length; k++) abRenderInsp(abMounts[k]);
      return;
    }
    var t = null;
    for (var i = 0; i < AB_TYPES.length; i++) if (AB_TYPES[i].kind === d.assetKind) t = AB_TYPES[i];
    if (!t) return;
    var merged = abMergeAssetSources(d.names || '', d.campaignNames || '');
    var names = merged.names;
    abCounts[t.id] = names.length;
    abSourceCounts[t.id] = {snapmap:merged.snapCount, campaign:merged.campaignCount};
    /* A late response still supplies a count after a collapsed folder was evicted. */
    if (!abCatalogResident(t.id)) { abMounts.forEach(abRenderTree); return; }
    abNames[t.id] = names;
    abSources[t.id] = merged.sources;
    if (t.id === 'module') abPinsRebuild();
    abTrees[t.id] = null;
    abTrees[t.id + '@snapmap'] = null;
    abTrees[t.id + '@campaign'] = null;
    abMounts.forEach(abRenderTree);
    abMounts.forEach(function(m){ if (m.type === t.id) abRenderInsp(m); });
    if (!names.length)
      toast('The game\'s ' + t.label.toLowerCase() + ' list could not be read; restart DOOM. If it persists, use Send feedback.', 'err');
  }
  /* Build a one-entity prefab for the native Load/Place path. Author JSON as text
   * to preserve decimal points in engine float fields; indexed lists use item[N] keys. */

  /* Which inherit + class each asset type is created as. `variants` gives a type more than one
   * option, and `why` is the one line the Create as list shows under an option's title; sounds have
   * three speaker flavours that differ only in a flag the def already carries, so New Entity picks the
   * def and writes no flag of its own. */
  var AB_NEW = {
    material: [{id:'blocking', label:'Blocking volume',
                why:'Solid resizable box textured with this material.',
                inherit:'snapmaps/volume/blocking',        cls:'idVolume_Blocking'},
               {id:'decal',    label:'Projected decal',
                why:'Stamps this material onto walls, floors, and props inside its box (like SnapMap\'s Decal object).',
                inherit:'snapmaps/fx/decal_coop',          cls:'idDynamicStampEntity_Coop'}],
    model:    [{id:'prop',        label:'Prop',
                inherit:'snapmaps/props/new/barrel01',     cls:'idProp_Coop'},
               {id:'nocollision', label:'Prop (no collision)',
                inherit:'snapmaps/props/new/barrel01',     cls:'idProp_Coop'}],
    /* A module uses prop geometry plus its paired collision file; the carrier chooses both. */
    module:   [{id:'prop',     label:'Module',
                inherit:'snapmaps/props/new/barrel01',     cls:'idProp_Coop'}],
    bmodel:   [{id:'prop',     label:'Prop (geometry only)',
                inherit:'snapmaps/props/new/barrel01',     cls:'idProp_Coop'},
               {id:'solid',    label:'Prop (solid)',
                inherit:'snapmaps/props/new/barrel01',     cls:'idProp_Coop'}],
    fx:       [{id:'fx',       label:'FX volume',
                inherit:'snapmaps/hazards/windy_dust',     cls:'idVolume_ToggleableDamageOverTime'}],
    sound:    [{id:'2d',       label:'2D speaker',
                inherit:'snapmaps/audio/2d_speaker',       cls:'idSnapMapGameEntity_Speaker'},
               {id:'3d',       label:'3D speaker',
                inherit:'snapmaps/audio/3d_speaker',       cls:'idSnapMapGameEntity_Speaker'},
               {id:'room',     label:'Roomtone',
                inherit:'snapmaps/audio/roomtone_speaker', cls:'idSnapMapGameEntity_Speaker'}],
    /* Build the emitter over snapmaps/unknown with explicit class and edit fields;
     * the nominal snap_emitter editor definition is not placeable. */
    particle: [{id:'emitter',  label:'Particle emitter',
                inherit:'snapmaps/unknown',                cls:'idSnapMapParticleEmitter'}],
    /* The point/spot editor definitions select the corresponding entity bases,
     * whose inherited fields supply the cone, white color, and other light defaults. */
    light:    [{id:'point',    label:'Point light',
                inherit:'snapmaps/light/user_dynamic_point', cls:'idSnapMapGameEntity_Light'},
               {id:'spot',     label:'Spotlight',
                inherit:'snapmaps/light/user_dynamic_spot',  cls:'idSnapMapGameEntity_Light'}],
    entityDef:[{id:'entity',   label:'Entity',
                inherit:'',                                  cls:''}]
  };
  function abNewOptions(type, path) {
    if (path && ((type === 'light' && abQualified(AB_KIND_LIGHTATLAS, path))
              || (type === 'model' && abQualified(AB_KIND_PARTMESH, path)))) return null;
    if (type === 'material') {
      var reason = abStampReason(path);
      return AB_NEW.material.map(function(o){
        return o.id === 'decal' && reason
          ? Object.assign({}, o, {disabled: true, why: reason})
          : o;
      });
    }
    return AB_NEW[type] || null;
  }

  function neNum(v) {                       /* always keep a decimal point */
    if (!isFinite(v)) v = 0;
    var s = String(v);
    return s.indexOf('.') >= 0 || s.indexOf('e') >= 0 ? s : s + '.0';
  }
  function neStr(s) { return '"' + String(s).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"'; }
  // Native paste rotates both the mesh and its local translation by the
  // same yaw. Cancel the mesh center locally, leaving camera distance alone.
  // Keep ordinary floor and edge pivots within the bounds' enclosing sphere.
  function abModelCenter(info) {
    var b = info && info.hasBounds && info.bounds;
    if (!Array.isArray(b) || b.length !== 6 || !b.every(Number.isFinite)) return null;
    var center = [], distance2 = 0, radius2 = 0;
    for (var i = 0; i < 3; i++) {
      var half = (b[i + 3] - b[i]) / 2;
      if (half < 0) return null;
      center[i] = b[i] + half;
      distance2 += center[i] * center[i];
      radius2 += half * half;
    }
    return radius2 > 0 && distance2 > radius2 ? center : null;
  }
  var NE_GRAB_DISTANCE = 200;   /* the editor's own minimum cursor distance */
  function neCam() { return {x: 0, y: 0, z: 0}; }

  /* The blocking volume def ships renderParms num=3. An instance override REPLACES the block rather
   * than merging into it, so a new entity that wants virtualmapping has to restate those three and
   * append its own as item[3] -- exactly the shape the def has, plus one. */
  var NE_BLOCKING_PARMS = [
    {parm:'custompatternalbedo0',  value:'{ 0.5, 0.5, 0.5, 1 }'},
    {parm:'custompattern2albedo0', value:'{ 0.5, 0.5, 0.5, 1 }'},
    {parm:'custombloomalbedo',     value:'{ 0.5, 0.5, 0.5, 0 }'}
  ];
  function neParms(list, ind) {
    var out = ind + '"renderParms" : {\n' + ind + '   "num" : ' + list.length + ',\n';
    for (var i = 0; i < list.length; i++)
      out += ind + '   "item[' + i + ']" : { "parm" : ' + neStr(list[i].parm)
           + ', "value" : ' + neStr(list[i].value) + ' }'
           + (i < list.length - 1 ? ',' : '') + '\n';
    return out + ind + '}';
  }

  /* renderModelInfo for a placed model, with the model stage's look (abModelLook) when there is one. */
  function neModelInfo(name, look, I) {
    var rows = [I + '   "model" : ' + neStr(name)];
    if (look && look.skin >= 0) rows.push(I + '   "customSkinIndex" : ' + look.skin);
    if (look && look.vt) {
      var r = look.vt.rect;
      var v = '{ ' + [r.w, r.h, r.x, r.y].map(function (n) { return String(n / 245760); }).join(', ') + ' }';
      rows.push(I + '   "customMaterial" : ' + neStr(VM_BLOCK_MATERIAL));
      rows.push(neParms([{parm:'virtualmapping', value:v}, {parm:'ramp1', value:look.vt.ramp},
                         {parm:'bloommaskscale', value:look.vt.bloom}], I + '   '));
    } else if (look && look.material) rows.push(I + '   "customMaterial" : ' + neStr(look.material));
    return I + '"renderModelInfo" : {\n' + rows.join(',\n') + '\n' + I + '}';
  }
  /* The `edit` object for a new entity of this type. Mirrors the decl, but in the prefab's JSON
   * spelling (nested objects, "item[N]" keys). */
  function neEditBody(type, carrier, name, rect, cam, extra) {
    var I = '               ';
    if ((type === 'model' || type === 'bmodel') && extra && !extra.originalOrigin) {
      var center = abModelCenter(extra.placement);
      if (center) cam = {x: -center[0], y: -center[1], z: -center[2]};
    }
    var pos = I + '"spawnPosition" : { "x" : ' + neNum(cam.x) + ', "y" : ' + neNum(cam.y)
                + ', "z" : ' + neNum(cam.z) + ' }';
    var variant = (extra && extra.variant) || '';
    if (type === 'material') {
      var dims = (extra && extra.dims) || rect || abDimsOf(name);
      var spanY = abMaterialAspectY(dims);
      if (variant === 'decal' || carrier === 'decal') {
        return I + '"material" : ' + neStr(name) + ',\n'
             + I + '"depth" : 16.0,\n'
             + I + '"size" : { "x" : ' + neNum(spanY) + ', "y" : 128.0 },\n' + pos;
      }
      var boxVec = '{ "x" : 16.0, "y" : ' + neNum(spanY) + ', "z" : 128.0 }';
      var inner;
      if (carrier === 'vm' && rect) {
        var v = '{ ' + [rect.w, rect.h, rect.x, rect.y]
                .map(function (n) { return String(n / 245760); }).join(', ') + ' }';
        /* Override the def's customMaterial too. snapmaps/volume/blocking inherits
         * material/snapmap/entitybase, which will not show a virtual-textured surface -- the parm
         * would land and the box would look untouched. */
        /* A new virtual-textured volume needs an explicit ramp instead of the stretched
         * carrier default. Bloom follows the caller's selected value. */
        var nePar = NE_BLOCKING_PARMS.concat([{parm:'virtualmapping', value:v}]);
        var neXp  = abRectOf(name) || rect;
        var neRamp = (extra && extra.ramp) ? extra.ramp : abRampValue(neXp, AB_RAMP_DEFAULT);
        nePar = nePar.concat([{parm:'ramp1', value: neRamp}]);
        if (!extra || extra.bloom)
          nePar = nePar.concat([{parm:'bloommaskscale',
                                 value: (extra && extra.bloom) ? extra.bloom
                                                               : abBloomValue(AB_BLOOM_DEFAULT)}]);
        inner = I + '   "customMaterial" : ' + neStr(VM_BLOCK_MATERIAL) + ',\n'
              + I + '   "scale" : ' + boxVec + ',\n'
              + neParms(nePar, I + '   ');
      } else {
        /* By-name carrier. ramp1/bloommaskscale are inert here (only Virtual Mapping carries the triplanar
         * program that reads them). The procedural model tiles when the box changes size. */
        inner = (abHotspot(name, extra) ? I + '   "model" : ' + neStr(HOTSPOT_MODEL) + ',\n' : '')
              + I + '   "customMaterial" : ' + neStr(name) + ',\n'
              + I + '   "scale" : ' + boxVec;
      }
      return I + '"renderModelInfo" : {\n' + inner + '\n' + I + '},\n'
           + I + '"clipModelInfo" : {\n' + I + '   "size" : ' + boxVec + '\n' + I + '},\n' + pos;
    }
    if (type === 'model') {
      var modGeo = neModelInfo(name, extra && extra.look, I);
      if (variant === 'nocollision' || carrier === 'nocollision') {
        return modGeo + ',\n'
             + I + '"clipModelInfo" : { "type" : "CLIPMODEL_NONE" },\n' + pos;
      }
      var mp = (extra && extra.placement) || abModelPlacementOf(name);
      if (mp && mp.hasClip && mp.clipModel && !mp.sameNameClip) {
        return modGeo + ',\n'
             + I + '"clipModelInfo" : {\n'
             + I + '   "clipModelName" : ' + neStr(mp.clipModel) + '\n'
             + I + '},\n' + pos;
      }
      return modGeo + ',\n' + pos;
    }
    if (type === 'bmodel') {
      var bmGeo = neModelInfo(name, extra && extra.look, I);
      if (extra && extra.box) {
        return bmGeo + ',\n' + I + '"clipModelInfo" : ' + JSON.stringify(extra.box) + ',\n' + pos;
      }
      if (variant === 'solid' || carrier === 'solid') {
        var bmp = (extra && extra.placement) || abModelPlacementOf(name);
        if (bmp && bmp.hasClip && bmp.clipModel && !bmp.sameNameClip) {
          return bmGeo + ',\n'
               + I + '"clipModelInfo" : {\n'
               + I + '   "clipModelName" : ' + neStr(bmp.clipModel) + '\n'
               + I + '},\n' + pos;
        }
        return bmGeo + ',\n' + pos;
      }
      return bmGeo + ',\n'
           + I + '"clipModelInfo" : { "type" : "CLIPMODEL_NONE" },\n' + pos;
    }
    if (type === 'module') {
      var geo = neModelInfo(name, extra && extra.look, I);
      /* carrier 'm' is the geometry-only choice; 'mod' pairs the collision in. */
      var clip = (carrier === 'm') ? null : abModuleClip(name);
      if (!clip) {
        return geo + ',\n'
             + I + '"clipModelInfo" : { "type" : "CLIPMODEL_NONE" },\n' + pos;
      }
      /* No `type` line: the inherited CLIPMODEL_AUTO honours clipModelName, so naming the clip model is the
       * whole edit. */
      return geo + ',\n'
           + I + '"clipModelInfo" : {\n'
           + I + '   "clipModelName" : ' + neStr(clip) + '\n'
           + I + '},\n' + pos;
    }
    /* Straight into the edit block, exactly as the shipped defs do it -- snapmaps/light/dynamic_spot
     * is literally `edit = { lightMaterial = "lights/biground1"; }`. Everything else about the light
     * -- cone, colour, intensity -- comes from the inherited def. */
    if (type === 'light') return I + '"lightMaterial" : ' + neStr(name) + ',\n' + pos;
    if (type === 'fx')    return I + '"fxDecl" : ' + neStr(name) + ',\n' + pos;
    if (type === 'sound') return I + '"sound" : ' + neStr(name) + ',\n' + pos;
    if (type === 'particle')
      /* Inheriting snapmaps/unknown means nothing comes for free, so this restates every field a
       * real placed emitter carries -- including the four func/emitter would have supplied, plus
       * an explicit 32x32x32 CLIPMODEL_NONE box so native Properties never clamps (0,0,0) to 1x1x1. */
      return I + '"castShadows" : true,\n'
           + I + '"clipModelInfo" : { "type" : "CLIPMODEL_NONE", "size" : { "x" : 32.0, "y" : 32.0, "z" : 32.0 } },\n'
           + I + '"dormancy" : { "delay" : 5, "distance" : 4096 },\n'
           + I + '"fadeIn" : 0,\n'
           + I + '"fadeOut" : 0,\n'
           + I + '"flags" : { "canBecomeDormant" : true },\n'
           + I + '"particleSystem" : ' + neStr(name) + ',\n'
           + I + '"spawnOrientation" : { "mat" : { "mat[0]" : { "x" : 0.0000001311, "y" : 1.0 },\n'
           + I + '                                 "mat[1]" : { "x" : -1.0, "y" : 0.0000001311 } } },\n'
           + pos + ',\n'
           + I + '"translucencyScale" : 1';
    return pos;
  }

  /* Preserve the complete prefab root shape, including grab state and type.
   * Empty connection maps and allocation counts describe the single-entity case. */
  function nePersistentInts(n) {
    var one = '{ "bounds" : { "maxRange" : 10000, "minRange" : -10000, "~type" : "idRange < int >" },'
            + ' "info" : { "customIcon" : { "targetType" : "idDeclSnapCustomIcon", "value" : null,'
            + ' "~type" : "|pointer" }, "name" : "", "~type" : "snapVarInfo_t" },'
            + ' "initialValue" : 0, "~type" : "snapVarInteger_t" }';
    var out = [];
    for (var i = 0; i < n; i++) out.push(one);
    return out.join(', ');
  }

  function neeSkeleton() {
    function vec(x, y, z) {
      return '{ "x" : ' + neNum(x) + ', "y" : ' + neNum(y) + ', "z" : ' + neNum(z)
           + ', "~type" : "idVec3" }';
    }
    var mm = '{ "keyValues" : [ 0, 0 ], "values" : [], "~type" : "idIndexMultimap" }';
    var emptyMM = '{ "keyValues" : [], "values" : [], "~type" : "idIndexMultimap" }';
    return '   "cameraYaw" : 0.0,\n'
      + '   "grabAxis" : {\n'
      + '      "mat" : [ ' + vec(1,0,0) + ', ' + vec(0,1,0) + ', ' + vec(0,0,1) + ' ],\n'
      + '      "~type" : "idMat3"\n'
      + '   },\n'
      /* The ONLY placement distance -- see neCam(). Must keep its decimal point: written as an
       * integer the float field does not parse and the entity lands on the camera. */
      + '   "grabDistance" : ' + neNum(NE_GRAB_DISTANCE) + ',\n'
      + '   "references" : {\n'
      + '      "entityEntRefs" : ' + mm + ',\n'
      + '      "entityVarRefs" : ' + mm + ',\n'
      + '      "~type" : "idSnapReferences"\n'
      + '   },\n'
      + '   "targets" : {\n'
      + '      "connections" : [],\n'
      + '      "entitySources" : ' + emptyMM + ',\n'
      + '      "entityTargets" : ' + emptyMM + ',\n'
      + '      "~type" : "idSnapTargets"\n'
      + '   },\n'
      /* Preserve the 16-slot persistentInteger block and matching allocation count. */
      + '   "variables" : {\n'
      + '      "allocCount" : [ 0, 0, 0, 0, 0, 0, 0, 0, 0, 16 ],\n'
      + '      "boolean" : [], "cachedEntity" : [], "color" : [], "customEvent" : [],\n'
      + '      "integer" : [], "number" : [],\n'
      + '      "persistentInteger" : [ ' + nePersistentInts(16) + ' ],\n'
      + '      "playerResource" : [], "string" : [], "teamResource" : [],\n'
      + '      "~type" : "idSnapVariables"\n'
      + '   },\n'
      + '   "~type" : "idSnapEntityPrefab",\n'
      + '   "~version" : 0,\n';
  }

  function neePrefab(opt, editBody, displayName) {
    return '{\n'
      + neeSkeleton()
      + '   "entities" : [\n'
      + '      {\n'
      + '         "customIcon" : { "targetType" : "idDeclSnapCustomIcon", "value" : null, "~type" : "|pointer" },\n'
      + '         "displayName" : ' + neStr(displayName || opt.cls) + ',\n'
      + '         "entityDef" : {\n'
      + '            "className" : ' + neStr(opt.cls) + ',\n'
      + '            "inherit" : ' + neStr(opt.inherit) + ',\n'
      + '            "name" : "",\n'
      + '            "state" : {\n'
      + '               "edit" : {\n'
      + editBody + '\n'
      + '               }\n'
      + '            },\n'
      + '            "targetType" : "idDeclEntityDef",\n'
      + '            "~type" : "idDeclEntityDef",\n'
      + '            "~version" : 26\n'
      + '         },\n'
      + '         "isMegaModel" : false,\n'
      + '         "layerMask" : 1,\n'
      + '         "pinned" : true,\n'
      + '         "restrictionMask" : 0,\n'
      + '         "uniqueId" : 0,\n'
      + '         "~type" : "idSnapEntity"\n'
      + '      }\n'
      + '   ]\n'
      + '}\n';
  }

  var abPendingNewVM = null;      /* {mount, opt, name} while a rect lookup is in flight */

  function abNewEntity(m) {
    if (abPreparingAsset) { toast('Wait for the asset or press Esc to cancel placement.', 'warn'); return; }
    var opts = abNewOptions(m.type, m.sel);
    if (!opts || !m.sel) return;
    var placeReason = abPlaceReason(m);
    if (placeReason) {
      toast(placeReason, 'warn');
      return;
    }
    if (m.type === 'module' && m.carrier === 'bp') {
      var modDecl = abModuleDecl(m.sel);
      if (!modDecl) { toast('This module cannot be placed in Blueprint mode.', 'warn'); return; }
      var leaf = m.sel.slice(m.sel.lastIndexOf('/') + 1).replace(/\.bmodel$/i, '');
      post({cmd:'placeModuleAsset', moduleName: modDecl, label: leaf, context: abEdMode().context || 0});
      abNewFromModal = (m.mode === 'modal');
      return;
    }
    /* Refuse a visible selection immediately; the host also checks hover and
     * selection before queueing the native paste action. */
    if (editorSelCount > 0) {
      toast('Deselect in the 3D view first -- a new entity cannot be pasted over a selection', 'warn');
      return;
    }
    var sel = m.el('newvariant');
    var chosenId = (sel && sel.value) ? sel.value : m.variant;
    var opt = opts.find(function(o){ return !o.disabled; }) || opts[0];
    if (chosenId) {
      for (var i = 0; i < opts.length; i++)
        if (!opts[i].disabled && opts[i].id === chosenId) opt = opts[i];
    }
    if (m.type === 'entityDef') {
      var epNew = abEntityPlacementOf(m.sel);
      if (!epNew) {
        abPendingNewEntity = {m: m, name: m.sel};
        abRequestEntityPlacement(m, m.sel);
        return;
      }
      if (!epNew.placeable || !epNew.className) {
        toast('This definition has no placeable entity class.', 'warn');
        return;
      }
      abNewEntityNow(m, {id:'entity', label:'Entity', inherit: m.sel, cls: epNew.className}, m.sel, null);
      return;
    }
    if (m.type === 'material' && opt.id !== 'decal' && m.carrier === 'vm') {
      /* Same shortcut as abApply: a baked cross-platform entry already knows its rect. */
      var xpn = abRectOf(m.sel);
      if (xpn) { abNewEntityNow(m, opt, m.sel, {w: xpn.w, h: xpn.h, x: xpn.x, y: xpn.y}); return; }
      abPendingNewVM = {m: m, opt: opt, name: m.sel};
      post({cmd:'materialRect', name: m.sel});
      return;
    }
    abNewEntityNow(m, opt, m.sel, null);
  }
  function abNewEntityNow(m, opt, name, rect) {
    var look = abModelLook(m, name);
    var extra = Object.assign({}, abVmExtra(m, name) || {});
    if (look) extra.look = look;
    if (opt && opt.id) extra.variant = opt.id;
    var dims = rect || abDimsOf(name);
    if (dims) extra.dims = dims;
    var placement = abModelPlacementOf(name);
    extra.hotspot = m.hotspot;
    extra.originalOrigin = m.originalOrigin;
    if (placement) extra.placement = placement;
    var body = neEditBody(m.type, m.carrier, name, rect, neCam(), extra);
    /* Name it after the asset, so the placed entity is identifiable in the entity list rather than
     * arriving as a bare class name among however many others share that class. */
    var leaf = name.slice(name.lastIndexOf('/') + 1);
    post({cmd:'newEntity', asset: name, label: opt.label + ': ' + name, context: abEdMode().context || 0,
          json: neePrefab(opt, body, opt.label + ' ' + leaf)});
    abNewFromModal = (m.mode === 'modal');
  }
  /* Wait for host acceptance before feedback or closing; hover can still refuse the request. */
  var abNewFromModal = false;
  var abPreparingAsset = false;
  var abExtractPending = null;
  function abExtractNotice(data) {
    if (!data.modName) return '';
    if (data.createdMod) return 'Created ' + data.modName + ' in Mods and saved the prop. ';
    return (data.reused ? 'Reused the prop in ' : 'Saved the prop to ') + data.modName + '. ';
  }
  function abPlaceExtracted(data, props, context, done) {
    var solid = props.collision !== 'none';
    var opt = AB_NEW.bmodel[solid ? 1 : 0];
    var extra = {variant:opt.id, placement:{hasBounds:true, bounds:data.min.concat(data.max)}};
    if (data.clipModel) extra.box = {type:'CLIPMODEL_CUSTOM', clipModelName:data.clipModel};
    else if (props.collision === 'box') {
      extra.box = {type:'CLIPMODEL_BOX', size:{}, offset:{}};
      ['x','y','z'].forEach(function (axis, i) {
        extra.box.size[axis] = Math.max(1, data.max[i] - data.min[i]);
        extra.box.offset[axis] = (data.max[i] + data.min[i]) / 2;
      });
    }
    var body = neEditBody('bmodel', 'm', data.model, null, neCam(), extra);
    abNewFromModal = false;
    abExtractPending = {label:'Prop: ' + data.label, done:done, notice:abExtractNotice(data)};
    post({cmd:'newEntity', asset:data.model, label:abExtractPending.label, context:context,
      json:neePrefab(opt, body, data.label)});
  }
  function abCancelPlacement(e) {
    if (abPreparingAsset && e.key === 'Escape' && !e.repeat)
      post({cmd:'newEntity', cancel:1});
  }
  // The expanded viewer covers the normal toast. Give it the same recovery steps as the editor.
  function abPlacementProblem(d) {
    if (d.reason) return d.reason;
    if (d.placed === 'unknown') return 'Check the 3D view before trying again. The editor has not confirmed placement.';
    if (d.result === -2) return 'Aim at empty space in SnapMap, then try placing again.';
    if (d.result === -3) return 'Deselect the current object in SnapMap first.';
    if (d.result === -4) return 'Switch to Object mode in SnapMap first.';
    if (d.result === -5) return 'Another placement is in progress. Try again when it finishes.';
    if (d.result === -6) return 'Placement cancelled.';
    if (d.result === -7) return 'The map changed. Place the asset again in the open map.';
    if (d.result === -8) return 'The editor is busy. Try placing the asset again.';
    if (d.reason) return d.reason;
    return 'Check the editor and try placement again.';
  }
  function onNewEntityResult(d) {
    var saved = '';
    if (abExtractPending && d.label === abExtractPending.label && d.result !== 3) {
      var pending = abExtractPending;
      abExtractPending = null;
      saved = pending.notice;
      var accepted = (d.result === 1 || d.result === 2) && d.placed !== 'failed' && d.placed !== 'unknown';
      pending.done(accepted ? '' : saved + abPlacementProblem(d));
    }
    if (d.result === -5) { toast(abPlacementProblem(d), 'warn'); return; }
    abPreparingAsset = d.result === 3;
    if (abPreparingAsset) { toast('Preparing the selected asset. Press Esc to cancel placement.', 'info'); return; }
    if ((d.placed === 'failed' || d.result === -1) && d.reason) { toast('Could not place the asset. ' + d.reason, 'warn'); return; }
    if ((d.result <= -2 && d.result >= -8) || d.placed === 'unknown') {
      toast(abPlacementProblem(d), d.result === -6 ? 'info' : 'warn');
      return;
    }
    if (d.result === 2 || d.placed === 'staged') {
      toast(saved + 'Copied to editor clipboard (press Ctrl+V in Object mode): ' + (d.reason || d.label || 'editor could not pick it up'), 'warn');
      return;
    }
    if (d.result !== 1)  { toast('Could not start the new entity. ' + EDITOR_NOT_ANSWERED, 'err'); return; }
    toast(saved + 'Ready to place: ' + d.label + ' (Space/click to place, Esc to cancel)', 'ok');
    if (abNewFromModal) abCloseModal();
  }
  function onPlaceModuleAssetResult(d) {
    if (d.result === 1) {
      toast('Ready to place in Blueprint: ' + (d.label || 'module') + ' (Space to place, Esc to cancel)', 'ok');
      if (abNewFromModal) abCloseModal();
      return;
    }
    if (d.result === -4 || d.result === -5 || d.result === -7) {
      toast(d.message || 'Switch to Blueprint mode (Tab in the editor) to place as a room module.', 'warn');
      return;
    }
    toast(d.message || 'Could not place module in Blueprint.', 'err');
  }

  /* The two browser mounts: the Assets tab and the modal (created by initAssetsBrowser). */
  var abTabMount = null;
  var abModalMount = null;

  /* Re-render every mounted browser's inspector. Called whenever the thing Apply is gated on
   * changes: the selection, or the entity state landing from the backend. */
  function abRefreshInspectors() {
    for (var i = 0; i < abMounts.length; i++) abRenderInsp(abMounts[i]);
  }
  function abRefreshModalInspectors() {
    for (var i = 0; i < abMounts.length; i++) if (abMounts[i].mode !== 'tab') abRenderInsp(abMounts[i]);
  }

  function assetModalOpen() { return dialogs.isOpen(document.getElementById('assetModal')); }
  var amOverlay = null;
  function abPickAsset(m) {
    if (!m || !m.picker || !m.sel) return;
    var cb = m.picker.onPick, sel = m.sel, type = m.type;
    abCloseModal();
    if (typeof cb === 'function') cb(sel, type);
  }
  function abOpenPicker(opts) {
    abModalMount.picker = opts || null;
    var titleEl = document.getElementById('amTitle');
    if (titleEl) titleEl.textContent = (opts && opts.title) ? opts.title : 'Apply asset';
    abModalMount.matches = opts ? false : (primaryEid >= 0);
    if (opts && Array.isArray(opts.types) && opts.types.length === 1) {
      var only = opts.types[0];
      abModalMount.open.add(only);
      abFetchNames(only);
    }
    abUpdateSelection(abModalMount);
    if (opts && opts.current && opts.types && opts.types.length === 1) {
      abSelect(abModalMount, opts.types[0], opts.current);
    } else {
      document.getElementById('amPath').textContent = abModalMount.sel || 'Nothing selected.';
    }
    dialogs.open(amOverlay || document.getElementById('assetModal'), {onEscape: abCloseModal, focus: abModalMount.el('q')});
    queueSplitConstrain();
    abActive = abModalMount;
    abSyncSoundSession();   /* the modal is the browser too -- same mode, same one decision */
  }
  function abOpenMaterialPicker(opts) {
    opts = opts || {};
    abOpenPicker({
      title: 'Try Material / VT',
      badge: opts.targetLabel ? 'on ' + opts.targetLabel : '',
      types: ['material'],
      actionLabel: 'Try on model',
      current: opts.current || '',
      onPick: opts.onPick
    });
  }
  function abOpenModal() {
    abOpenPicker(null);
  }
  function abCloseModal() {
    dialogs.close(amOverlay || document.getElementById('assetModal'));
    abModalMount.picker = null;
    abForgetPreview(abModalMount);
    abRenderTree(abModalMount); abRenderInsp(abModalMount);
    abActive = abTabMount;
    /* Recompute preview mode after closing: the Assets tab may still be visible. */
    abAuditionStop();
    abSyncSoundSession();
  }
  function initAssetsBrowser() {
    if (typeof document === 'undefined') return;
    window.addEventListener('keydown', abCancelPlacement, true);
    abTabMount = abMount(document.getElementById('abTabHost'), 'tab');
    abModalMount = abMount(document.getElementById('abModalHost'), 'modal');
    amOverlay = document.getElementById('assetModal');
    var browseBtn = document.getElementById('browseAssetsBtn');
    if (browseBtn) browseBtn.addEventListener('click', abOpenModal);
    var closeBtn = document.getElementById('amClose');
    if (closeBtn) closeBtn.addEventListener('click', abCloseModal);
    /* Copy remains available in the row and inspector. */
    if (amOverlay) amOverlay.addEventListener('mousedown', function(e){ if (e.target === amOverlay) abCloseModal(); });
  }
if (typeof module !== 'undefined' && module.exports) {
  module.exports = {
    dpMatchBrace: dpMatchBrace,
    dpApply: dpApply,
    AB_KIND_VTONLY: AB_KIND_VTONLY,
    AB_TYPES: AB_TYPES,
    AB_XPLAT: AB_XPLAT,
    abType: abType,
    abXplatOf: abXplatOf,
    abCarriers: abCarriers,
    abExportItems: abExportItems,
    abBuildTree: abBuildTree,
    abMergeAssetSources: abMergeAssetSources,
    abNewOptions: abNewOptions,
    neePrefab: neePrefab,
    initAssetsBrowser: initAssetsBrowser
  };
}
