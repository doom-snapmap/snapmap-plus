/* Declaration language services. Each instance owns its schema cache and has no DOM or host dependency. */
var SnapmapDecl = (function () {
  function create(schema) {
    var SCHEMA = schema || null;
    var rollupCache = Object.create(null);
    var editorBlocks = {
      'door interaction': {initalState: 'r:idTypeInfoGraphPath'},
      vec3: {x:'n:float', y:'n:float', z:'n:float'},
      color: {r:'n:float', g:'n:float', b:'n:float', a:'n:float'}
    };
    var own = function (obj, key) { return Object.prototype.hasOwnProperty.call(obj, key); };
    var renderParmsMap = Object.create(null), renderParmNames = [];
    var superScriptsMap = Object.create(null), superScriptNames = [];
    var baseListsMap = Object.create(null);
    var nonEditMap = Object.create(null);
    if (SCHEMA) {
      if (SCHEMA.renderParms) {
        renderParmNames = Object.keys(SCHEMA.renderParms).sort();
        for (var rpi = 0; rpi < renderParmNames.length; rpi++) {
          var rpk = renderParmNames[rpi], rpv = SCHEMA.renderParms[rpk];
          renderParmsMap[rpk.toLowerCase()] = {
            name: rpk,
            kind: Array.isArray(rpv) ? (rpv[0] || 'Vec4') : 'Vec4',
            defVal: Array.isArray(rpv) ? (rpv[1] || '') : ''
          };
        }
      }
      if (Array.isArray(SCHEMA.superScripts)) {
        superScriptNames = SCHEMA.superScripts.slice();
        for (var ssi = 0; ssi < superScriptNames.length; ssi++)
          superScriptsMap[superScriptNames[ssi].toLowerCase()] = superScriptNames[ssi];
      }
      if (SCHEMA.baseLists) {
        for (var blk in SCHEMA.baseLists) if (own(SCHEMA.baseLists, blk))
          baseListsMap[blk.toLowerCase()] = SCHEMA.baseLists[blk];
      }
      if (SCHEMA.nonEditFields) {
        for (var nek in SCHEMA.nonEditFields) if (own(SCHEMA.nonEditFields, nek)) {
          var neSet = Object.create(null), neArr = SCHEMA.nonEditFields[nek] || [];
          for (var nei = 0; nei < neArr.length; nei++) neSet[neArr[nei]] = true;
          nonEditMap[nek] = neSet;
        }
      }
    }

    // schema field specs are compact strings: "b" bool | "n:<t>" number | "s" string | "r:<t>" ref
    // (string-valued pointer) | "S:<struct>" nested block | "e:<enum>" | "A:<elem-spec>" array |
    // "L:<elem-spec>" idList (num + item[k]) | "o:<label>" unchecked
    function specArg(spec) { return spec.length > 2 ? spec.slice(2) : ''; }
    function specLabel(spec) {
      var k = spec[0], a = specArg(spec);
      if (k === 'A' || k === 'L') return specLabel(a) + '[]';
      return k === 'b' ? 'bool' : k === 's' ? 'string' : (a || '?');
    }
    function unq(s) {
      if (s.charAt(0) === '"') s = s.slice(1);
      if (s.charAt(s.length - 1) === '"') s = s.slice(0, -1);
      return s;
    }
    function stripIdx(s) { return s.replace(/\[\d+\]$/, ''); }
    // runtime inheritance rollup: a struct's own fields merged over its parent chain (child wins).
    // The slice stores own-fields + a parent pointer; resolving here keeps the table ~4x smaller.
    function fieldsFor(structName) {
      if (!SCHEMA || !structName) return null;
      if (own(editorBlocks, structName)) return editorBlocks[structName];
      if (own(rollupCache, structName)) return rollupCache[structName];
      var chain = [], seen = Object.create(null), cur = structName;
      while (cur && own(SCHEMA.structs, cur) && !seen[cur]) { seen[cur] = true; chain.push(SCHEMA.structs[cur]); cur = SCHEMA.structs[cur].p; }
      var merged = null;
      if (chain.length) {
        merged = Object.create(null);
        for (var i = chain.length - 1; i >= 0; i--) { var f = chain[i].f; for (var k in f) merged[k] = f[k]; }
      }
      // GridApplyEntityTree writes the interaction graph path when applying door
      // properties, even on a cap without a reflected interaction component.
      // Preserve the engine spelling. props.initialState is a different field.
      if (merged && merged.props === 'S:snapDoorProperties_t' && !merged.interaction) {
        merged.interaction = 'S:door interaction';
      }
      rollupCache[structName] = merged;
      return merged;
    }

    // -- tokenizer: comments, strings, numbers, identifiers (incl. list keys like item[0] and
    //    path idents like af/heavy), and the punctuation {}=;(),! the real decl corpus uses
    function tokenizeDecl(text) {
      var toks = [], i = 0, n = text.length, line = 0, m;
      function push(type, start, end, extra) {
        var tk = {type:type, start:start, end:end, line:line, text:text.slice(start,end)};
        if (extra) for (var k in extra) tk[k] = extra[k];
        toks.push(tk);
      }
      while (i < n) {
        var ch = text[i];
        if (ch === '\n') { line++; i++; continue; }
        if (ch === ' ' || ch === '\t' || ch === '\r') { i++; continue; }
        if (ch === '/' && text[i+1] === '/') { var c1 = i; while (i < n && text[i] !== '\n') i++; push('cmt', c1, i); continue; }
        if (ch === '/' && text[i+1] === '*') {
          var c2 = i, startLine = line; i += 2;
          while (i < n && !(text[i] === '*' && text[i+1] === '/')) { if (text[i] === '\n') line++; i++; }
          var closed = i < n; i = Math.min(n, i + 2);
          var save = line; line = startLine; push('cmt', c2, i, {unterminated: !closed}); line = save;
          continue;
        }
        if (ch === '"') {
          var s = i; i++;
          var term = false;
          while (i < n) {
            if (text[i] === '\\') { i += text[i+1] && text[i+1] !== '\n' ? 2 : 1; continue; }
            if (text[i] === '"') { term = true; i++; break; }
            if (text[i] === '\n') break;
            i++;
          }
          push('str', s, i, {unterminated: !term});
          continue;
        }
        if (/[0-9]/.test(ch) || (ch === '-' && /^(?:[0-9]|\.[0-9])/.test(text.slice(i+1,i+3))) || (ch === '.' && /[0-9]/.test(text[i+1] || ''))) {
          m = /^-?(?:[0-9]+\.?[0-9]*|\.[0-9]+)(?:[eE][-+]?[0-9]+)?/.exec(text.slice(i));
          push('num', i, i + m[0].length); i += m[0].length; continue;
        }
        if (/[A-Za-z_#$]/.test(ch)) {
          var s2 = i; while (i < n && /[A-Za-z0-9_#$/.]/.test(text[i])) i++;
          // list keys serialize as name[N] -- absorb the index into the identifier
          if (text[i] === '[') { var j = i + 1; while (j < n && /[0-9]/.test(text[j])) j++; if (j > i + 1 && text[j] === ']') i = j + 1; }
          push('ident', s2, i); continue;
        }
        if ('{}=;(),!'.indexOf(ch) !== -1) { push('punc', i, i + 1); i++; continue; }
        push('bad', i, i + 1); i++;
      }
      Object.defineProperty(toks, 'source', {value: text, enumerable: false});
      return toks;
    }

    // Show contiguous indexed siblings in numeric order, not the engine's lexical key order.
    // Token spans ignore braces in strings/comments. Length-preserving replacements let
    // nested runs be normalized before parents without invalidating their offsets.
    function naturalizeIndexedDecl(text) {
      if (!text || text.indexOf('[') === -1) return text;
      var all = tokenizeDecl(text);
      var sig = [];
      for (var ai = 0; ai < all.length; ai++) if (all[ai].type !== 'cmt') sig.push(all[ai]);
      if (!sig.length) return text;

      var scopes = [{id:0, depth:0, open:-1, close:sig.length}];
      var scopeStack = [0], scopeOf = [], braceMate = {};
      for (var i = 0; i < sig.length; i++) {
        var token = sig[i];
        scopeOf[i] = scopeStack[scopeStack.length - 1];
        if (token.text === '{') {
          var child = {id:scopes.length, depth:scopeStack.length, open:i, close:-1};
          scopes.push(child);
          scopeStack.push(child.id);
        } else if (token.text === '}' && scopeStack.length > 1) {
          var childId = scopeStack.pop();
          scopes[childId].close = i;
          braceMate[scopes[childId].open] = i;
        }
      }

      var candidates = [];
      for (var ti = 0; ti < sig.length; ti++) {
        var keyToken = sig[ti];
        if (keyToken.type !== 'ident' && keyToken.type !== 'str') continue;
        var keyText = keyToken.text;
        if (keyToken.type === 'str' && keyText.length >= 2) keyText = keyText.slice(1, -1);
        var indexed = /^(.*)\[([0-9]+)\]$/.exec(keyText);
        if (!indexed || !indexed[1]) continue;

        var valueAt = ti + 1;
        if (!sig[valueAt] || (sig[valueAt].text !== '=' && sig[valueAt].text !== '{')) continue;
        if (sig[valueAt].text === '=') valueAt++;
        if (sig[valueAt] && sig[valueAt].text === '!') valueAt++;
        if (!sig[valueAt]) continue;

        var endSig = -1;
        if (sig[valueAt].text === '{') {
          if (braceMate[valueAt] === undefined) continue;
          endSig = braceMate[valueAt];
          if (sig[endSig + 1] && sig[endSig + 1].text === ';') endSig++;
        } else {
          for (var scan = valueAt; scan < sig.length; scan++) {
            if (scopeOf[scan] !== scopeOf[ti]) continue;
            if (sig[scan].text === ';') { endSig = scan; break; }
            if (sig[scan].text === '}') break;
          }
        }
        if (endSig < valueAt) continue;
        candidates.push({
          scope: scopeOf[ti],
          depth: scopes[scopeOf[ti]].depth,
          base: indexed[1],
          index: parseInt(indexed[2], 10),
          tokenAt: ti,
          endSig: endSig,
          start: keyToken.start,
          end: sig[endSig].end
        });
      }

      var lists = {};
      for (var ci = 0; ci < candidates.length; ci++) {
        var listKey = candidates[ci].scope + '\u0000' + candidates[ci].base;
        if (!lists[listKey]) lists[listKey] = [];
        lists[listKey].push(candidates[ci]);
      }
      var runs = [];
      for (var lk in lists) {
        var siblings = lists[lk], run = [];
        siblings.sort(function(a, b) { return a.tokenAt - b.tokenAt; });
        for (var li = 0; li <= siblings.length; li++) {
          var current = li < siblings.length ? siblings[li] : null;
          var previous = run.length ? run[run.length - 1] : null;
          if (!current || (previous && current.tokenAt !== previous.endSig + 1)) {
            if (run.length > 1) {
              var needsSort = false;
              for (var ri = 1; ri < run.length; ri++)
                if (run[ri - 1].index > run[ri].index) { needsSort = true; break; }
              if (needsSort) runs.push(run);
            }
            run = [];
          }
          if (current) run.push(current);
        }
      }
      if (!runs.length) return text;

      runs.sort(function(a, b) {
        return b[0].depth - a[0].depth || b[0].start - a[0].start;
      });
      var normalized = text;
      for (var r = 0; r < runs.length; r++) {
        var slots = runs[r], bodies = [], gaps = [];
        for (var si = 0; si < slots.length; si++) {
          bodies.push(normalized.slice(slots[si].start, slots[si].end));
          if (si + 1 < slots.length) gaps.push(normalized.slice(slots[si].end, slots[si + 1].start));
        }
        var order = [];
        for (var oi = 0; oi < slots.length; oi++) order.push(oi);
        order.sort(function(a, b) { return slots[a].index - slots[b].index || a - b; });
        var replacement = '';
        for (var pi = 0; pi < order.length; pi++) {
          replacement += bodies[order[pi]];
          if (pi < gaps.length) replacement += gaps[pi];
        }
        normalized = normalized.slice(0, slots[0].start) + replacement +
                     normalized.slice(slots[slots.length - 1].end);
      }
      return normalized;
    }

    // -- parser: entries of `key = value;` / `key { ... }`; value = { block } | ( tuple ) |
    //    scalar | bare multi-scalar (`size = 32 32 32;`) | `! { ... }` (override-block prefix).
    //    Wrappers (`entityDef <name> { ... }`, a bare outer `{ ... }`) parse as normal entries.
    function parseDecl(toks) {
      var diags = [];
      var sig = []; for (var i = 0; i < toks.length; i++) if (toks[i].type !== 'cmt') sig.push(toks[i]);
      var pos = 0;
      function peek(o) { return sig[pos + (o || 0)] || null; }
      function next() { return sig[pos++] || null; }
      function diag(tok, sev, msg) { if (tok) diags.push({tok: tok, sev: sev, msg: msg, cat: 'structural'}); }

      for (var k = 0; k < sig.length; k++) {
        var tk = sig[k], nx = sig[k + 1];
        if (tk.type === 'ident') {
          if (tk.text === 'true' || tk.text === 'false') tk.isBool = true;
          else if (nx && (nx.text === '=' || nx.text === '{')) tk.isKey = true;
        }
        // quoted keys exist too: `"bool" "" "zeroTransform" = true;` -- the last string is the key
        else if (tk.type === 'str' && nx && (nx.text === '=' || nx.text === '{')) tk.isKey = true;
      }
      for (var u = 0; u < toks.length; u++) {
        if (toks[u].unterminated) diag(toks[u], 'err', toks[u].type === 'str' ? 'Unterminated string.' : "Unterminated '/*' comment.");
        if (toks[u].type === 'bad') diag(toks[u], 'err', "Unexpected character '" + toks[u].text + "'.");
      }

      function isScalarTok(t) { return t && (t.type === 'num' || t.type === 'str' || t.type === 'ident'); }
      function parseTuple(open) {
        var items = [];
        while (true) {
          var t = peek();
          // stop (without consuming) at a token that clearly belongs to the enclosing statement,
          // so one unclosed '(' doesn't cascade into unrelated diagnostics
          if (!t || t.text === '}' || t.text === ';') { diag(open, 'err', "Unclosed '(' -- missing ')'."); return {kind:'tuple', items:items, closed:false}; }
          if (t.text === ')') { next(); return {kind:'tuple', items:items, closed:true}; }
          if (t.text === ',') { next(); continue; }
          if (t.text === '(') { next(); var inner = parseTuple(t); items = items.concat(inner.items); continue; }
          if (isScalarTok(t)) { items.push(next()); continue; }
          diag(next(), 'err', "Unexpected '" + t.text + "' inside ( ... ).");
        }
      }
      function parseValue(keyTok, depth) {
        var v = peek(), reset = false;
        if (v && v.text === '!') { reset = true; next(); v = peek(); }   // override-block prefix: `key = ! { ... }`
        if (!v || v.text === '}' || v.isKey) { diag(keyTok, 'err', "Missing value for '" + keyTok.text + "'."); return null; }
        if (v.text === '{') {
          var openBrace = next();
          var blk = parseEntries(depth + 1);
          if (!blk.closed) diag(openBrace, 'err', "Unclosed '{' -- missing '}'.");
          var semi = (peek() && peek().text === ';') ? next() : null;   // ';' after '}' is optional
          return {kind:'block', entries: blk.entries, reset: reset, openTok: openBrace, closeTok: blk.closeTok,
                  end: semi ? semi.end : (blk.closeTok ? blk.closeTok.end : openBrace.end)};
        }
        if (v.text === '(') {
          var openParen = next();
          var tp = parseTuple(openParen);
          var semiTp = null;
          if (peek() && peek().text === ';') semiTp = next();
          else if (tp.closed) diag(openParen, 'err', "Missing ';' after ( ... ).");
          tp.reset = reset;
          tp.end = semiTp ? semiTp.end : (tp.closeTok ? tp.closeTok.end : openParen.end);
          return tp;
        }
        if (isScalarTok(v)) {
          next();
          // bare multi-scalar: `size = 32 32 32;` -- absorb following non-key scalars into a tuple
          var items = [v];
          while (isScalarTok(peek()) && !peek().isKey) items.push(next());
          var semiSc = null;
          if (peek() && peek().text === ';') semiSc = next();
          else diag(items[items.length - 1], 'err', "Missing ';' after this value.");
          var endPos = semiSc ? semiSc.end : items[items.length - 1].end;
          return items.length > 1 ? {kind:'tuple', items: items, reset: reset, end: endPos}
                                  : {kind:'scalar', val: v, reset: reset, end: endPos};
        }
        diag(v, 'err', "Unexpected '" + v.text + "' after '" + keyTok.text + "'.");
        next();
        return null;
      }
      function parseEntries(depth) {
        var entries = [];
        while (true) {
          var t = peek();
          if (!t) return {entries: entries, closed: depth === 0, closeTok: null};
          if (t.text === '}') {
            if (depth === 0) { diag(next(), 'err', "Unmatched '}'."); continue; }
            var closeBrace = next();
            return {entries: entries, closed: true, closeTok: closeBrace};
          }
          if (t.text === '{') {   // anonymous block (a decl file's outer { ... } wrapper)
            var open = next();
            var blk = parseEntries(depth + 1);
            if (!blk.closed) diag(open, 'err', "Unclosed '{' -- missing '}'.");
            entries = entries.concat(blk.entries);
            continue;
          }
          if (t.type === 'str' && !t.isKey) { next(); continue; }   // stray annotation strings ("idReferenceMap" "" edit = {) -- shipped decls carry them
          if ((t.type === 'ident' && !t.isBool) || (t.type === 'str' && t.isKey)) {
            var key = next();
            // `entityDef <name> { ... }` -- the name token sits between the key and its block
            if (peek() && (peek().type === 'ident' || peek().type === 'str') && peek(1) && peek(1).text === '{') next();
            var nx2 = peek();
            if (nx2 && (nx2.text === '=' || nx2.text === '{')) {
              if (nx2.text === '=') next();
              var val = parseValue(key, depth);
              if (val) entries.push({key: key, kind: val.kind, entries: val.entries, items: val.items, val: val.val,
                                     reset: !!val.reset, openTok: val.openTok || null, closeTok: val.closeTok || null, end: val.end});
              continue;
            }
            diag(key, 'err', "Expected '=' after '" + key.text + "'.");
            // A partial key typed above another property must not swallow
            // the next block and turn its children into top-level fields.
            while (peek() && !peek().isKey && peek().text !== ';' && peek().text !== '}') next();
            if (peek() && peek().text === ';') next();
            continue;
          }
          diag(next(), 'err', "Unexpected '" + t.text + "' -- expected a field name" + (depth ? " or '}'" : '') + '.');
        }
      }
      var root = parseEntries(0);
      if (typeof toks.source === 'string') Object.defineProperty(root.entries, 'source', {value: toks.source, enumerable: false});
      return {rootEntries: root.entries, diags: diags};
    }

    // Schema diagnostics are advisory because the table is build-derived. Engine Save remains authoritative.
    var SCHEMA_SEV = { 'unknown-field': 'warn', 'type': 'warn', 'enum-value': 'warn', 'top': 'warn' };
    var DECL_META_KEYS = { inherit:1, 'class':1, expandInheritance:1, poolCount:1, poolGranularity:1,
                           editorVars:1, systemVars:1, entity:1, entityDef:1 };
    var VEC_NUM_RE = /^[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?$/;
    function kindWord(spec) {
      var k = spec[0];
      return k === 'b' ? 'true or false' : k === 'n' ? 'a number (' + specArg(spec) + ')'
           : k === 's' ? 'a string' : k === 'r' ? 'a name/path (' + specArg(spec) + ')'
           : k === 'e' ? 'a ' + specArg(spec) + ' value'
           : k === 'L' ? 'a { num = ...; item[0] = ... } list' : 'a value';
    }
    function sdiag(diags, tok, cat, msg, extra) {
      var d = {tok: tok, sev: (extra && extra.sev) || SCHEMA_SEV[cat] || 'warn', cat: cat, msg: msg};
      if (extra) {
        if (extra.crash) d.crash = true;
        if (extra.fix) d.fix = extra.fix;
      }
      diags.push(d);
    }
    function editDistanceBounded(a, b, maxD) {
      var la = a.length, lb = b.length;
      if (Math.abs(la - lb) > maxD) return maxD + 1;
      var prev = new Array(lb + 1), cur = new Array(lb + 1);
      for (var j = 0; j <= lb; j++) prev[j] = j;
      for (var i = 1; i <= la; i++) {
        cur[0] = i;
        var rowMin = cur[0];
        var ca = a.charCodeAt(i - 1);
        for (var k = 1; k <= lb; k++) {
          var cost = ca === b.charCodeAt(k - 1) ? 0 : 1;
          var v = Math.min(prev[k] + 1, cur[k - 1] + 1, prev[k - 1] + cost);
          if (i > 1 && k > 1 && ca === b.charCodeAt(k - 2) && a.charCodeAt(i - 2) === b.charCodeAt(k - 1))
            v = Math.min(v, (prev2 ? prev2[k - 2] : v) + 1);
          cur[k] = v;
          if (v < rowMin) rowMin = v;
        }
        if (rowMin > maxD) return maxD + 1;
        var prev2 = prev;
        prev = cur;
        cur = prev2 || new Array(lb + 1);
      }
      return prev[lb];
    }
    function bestCatalogGuess(name, candidates) {
      if (!name || !candidates || !candidates.length) return '';
      var q = name.toLowerCase();
      if (q.length < 2 || q.length > 160) return '';
      for (var i = 0; i < candidates.length; i++) {
        if (candidates[i].toLowerCase() === q) return candidates[i];
      }
      var maxD = q.length >= 6 ? 2 : 1;
      var best = '', bestD = maxD + 1, ties = 0;
      for (var c = 0; c < candidates.length; c++) {
        var cand = candidates[c], cl = cand.toLowerCase();
        if (Math.abs(cl.length - q.length) > maxD) continue;
        var d = editDistanceBounded(q, cl, maxD);
        if (d < bestD) { bestD = d; best = cand; ties = 1; }
        else if (d === bestD) { ties++; }
      }
      return (bestD <= maxD && ties === 1) ? best : '';
    }
    function stripNoModuleSuffix(id) {
      var s = String(id || '');
      return (s.length >= 12 && s.slice(-12) === ' (no module)') ? s.slice(0, -12) : s;
    }
    function shortEntityLabel(id) {
      var s = stripNoModuleSuffix(id);
      var sl = s.lastIndexOf('/');
      return sl >= 0 ? s.slice(sl + 1) : s;
    }
    function resolveInheritedListsMap(inherit, context) {
      var out = Object.create(null);
      var base = inherit ? baseListsMap[String(inherit).toLowerCase()] : null;
      if (base) {
        for (var bk in base) if (own(base, bk)) out[bk] = base[bk];
      }
      if (context && context.inheritedLists && typeof context.inheritedLists === 'object') {
        for (var ck in context.inheritedLists) if (own(context.inheritedLists, ck))
          out[ck] = context.inheritedLists[ck];
      }
      return out;
    }
    function mergeEditsToSingleFix(sourceText, label, edits) {
      if (typeof sourceText !== 'string' || !edits || !edits.length) return null;
      var sorted = edits.slice().sort(function (a, b) { return a.from - b.from || a.to - b.to; });
      for (var i = 1; i < sorted.length; i++) {
        if (sorted[i].from < sorted[i - 1].to) return null;
      }
      var from = sorted[0].from, to = sorted[sorted.length - 1].to;
      var out = '', pos = from;
      for (var j = 0; j < sorted.length; j++) {
        out += sourceText.slice(pos, sorted[j].from) + sorted[j].insert;
        pos = sorted[j].to;
      }
      out += sourceText.slice(pos, to);
      return {label: label, from: from, to: to, insert: out};
    }
    function buildListCompactFix(e, numEntry, explicitNum, itemEntries, baseNum, sourceText) {
      if (typeof sourceText !== 'string' || !e.openTok || !e.closeTok) return null;
      var dedup = Object.create(null), unique = [];
      for (var i = 0; i < itemEntries.length; i++) {
        var it = itemEntries[i];
        if (!own(dedup, it.idx)) unique.push(it);
        dedup[it.idx] = it;
      }
      unique.sort(function (a, b) { return a.idx - b.idx; });
      var above = [];
      for (var u = 0; u < unique.length; u++) {
        if (unique[u].idx >= baseNum) above.push(unique[u]);
      }
      var targetNum = baseNum + above.length;
      var edits = [], reindexed = false;
      if (numEntry && numEntry.val) {
        if (explicitNum !== targetNum)
          edits.push({from: numEntry.val.start, to: numEntry.val.end, insert: String(targetNum)});
      } else if (!numEntry && targetNum !== baseNum && e.entries.length) {
        var firstStart = e.entries[0].key.start;
        var ls = sourceText.lastIndexOf('\n', firstStart - 1);
        var indent = ls >= 0 ? (/^[\t ]*/.exec(sourceText.slice(ls + 1, firstStart)) || [''])[0] : '\t';
        edits.push({from: firstStart, to: firstStart, insert: 'num = ' + targetNum + ';\n' + indent});
      }
      for (var a = 0; a < above.length; a++) {
        var wantIdx = baseNum + a;
        if (above[a].idx !== wantIdx) {
          var kt = above[a].entry.key;
          var newKey = kt.type === 'str' ? JSON.stringify('item[' + wantIdx + ']') : ('item[' + wantIdx + ']');
          edits.push({from: kt.start, to: kt.end, insert: newKey});
          reindexed = true;
        }
      }
      if (!edits.length) return null;
      var lbl = reindexed ? ('Compact list (num = ' + targetNum + ')')
              : (numEntry ? ('Set num = ' + targetNum) : ('Insert num = ' + targetNum));
      return mergeEditsToSingleFix(sourceText, lbl, edits);
    }
    function checkRenderParmVec4Value(valTok, parmName, defVal, diags) {
      var raw = unq(valTok.text).trim();
      if (!raw) {
        sdiag(diags, valTok, 'renderparm-value',
          "Vec4 renderParm '" + parmName + "' cannot be empty (expected '{ x, y, z, w }' or a number).",
          {sev: 'err', fix: {label: 'Insert default Vec4', from: valTok.start, to: valTok.end, insert: JSON.stringify(defVal || '{ 0, 0, 0, 0 }')}});
        return;
      }
      var hasOpen = raw.charAt(0) === '{', hasClose = raw.charAt(raw.length - 1) === '}';
      if (hasOpen || hasClose) {
        var inner = raw.replace(/^\{/, '').replace(/\}$/, '').trim();
        var tokens = inner ? inner.split(/[\s,]+/).filter(Boolean) : [];
        var allNums = tokens.length >= 1 && tokens.length <= 4 && tokens.every(function (t) { return VEC_NUM_RE.test(t); });
        var fmtFix = allNums ? {label: 'Format Vec4', from: valTok.start, to: valTok.end, insert: JSON.stringify('{ ' + tokens.join(', ') + ' }')} : null;
        if (!hasOpen || !hasClose) {
          sdiag(diags, valTok, 'renderparm-value',
            "Unclosed '{ ... }' in Vec4 renderParm '" + parmName + "'.", {sev: 'err', fix: fmtFix});
          return;
        }
        if (!inner) {
          sdiag(diags, valTok, 'renderparm-value',
            "Vec4 renderParm '" + parmName + "' has an empty '{ }' vector constant.",
            {sev: 'err', fix: {label: 'Insert default Vec4', from: valTok.start, to: valTok.end, insert: JSON.stringify(defVal || '{ 0, 0, 0, 0 }')}});
          return;
        }
        var commaParts = inner.split(',');
        if (commaParts.length > 4 || tokens.length > 4) {
          sdiag(diags, valTok, 'renderparm-value',
            "Vec4 renderParm '" + parmName + "' has more than 4 components.", {sev: 'err'});
          return;
        }
        for (var ci = 0; ci < commaParts.length; ci++) {
          var part = commaParts[ci].trim();
          if (!VEC_NUM_RE.test(part)) {
            var missingComma = /\s/.test(part) && allNums;
            sdiag(diags, valTok, 'renderparm-value',
              missingComma
                ? ("Missing comma in Vec4 renderParm '" + parmName + "' (DOOM requires '{ x, y, z, w }').")
                : ("Invalid numeric term in Vec4 renderParm '" + parmName + "' (expected '{ x, y, z, w }')."),
              {sev: 'err', fix: fmtFix});
            return;
          }
        }
        return;
      }
      if (VEC_NUM_RE.test(raw)) return;   // DOOM broadcasts a single bare float across x, y, z, w
      var stripped = raw.replace(/^\(/, '').replace(/\)$/, '').trim();
      var bareNums = stripped ? stripped.split(/[\s,]+/).filter(Boolean) : [];
      if (bareNums.length >= 1 && bareNums.length <= 4 && bareNums.every(function (t) { return VEC_NUM_RE.test(t); })) {
        sdiag(diags, valTok, 'renderparm-value',
          "Vec4 renderParm '" + parmName + "' requires '{ ... }' braces (without braces DOOM reads only the first number).",
          {sev: 'err', fix: {label: 'Wrap in { ... }', from: valTok.start, to: valTok.end, insert: JSON.stringify('{ ' + bareNums.join(', ') + ' }')}});
      } else {
        sdiag(diags, valTok, 'renderparm-value',
          "Vec4 renderParm '" + parmName + "' expects '{ x, y, z, w }' or a numeric constant.", {sev: 'err'});
      }
    }
    function checkRenderParmItem(se, idx, inheritedParmName, requiresParm, diags) {
      if (se.kind !== 'block' || !se.entries) return;
      var parmEntry = null, valEntry = null;
      for (var i = 0; i < se.entries.length; i++) {
        var k = unq(se.entries[i].key.text);
        if (k === 'parm') parmEntry = se.entries[i];
        else if (k === 'value') valEntry = se.entries[i];
      }
      var effectiveParm = '';
      if (parmEntry) {
        if (parmEntry.kind === 'scalar' && parmEntry.val && (parmEntry.val.type === 'str' || parmEntry.val.type === 'ident')) {
          var rawParm = unq(parmEntry.val.text).trim();
          if (!rawParm) {
            sdiag(diags, parmEntry.val, 'renderparm',
              "Play crash: empty renderParm 'parm' resolves to NULL and crashes DOOM on Play.",
              {sev: 'err', crash: true});
          } else if (renderParmNames.length) {
            var info = renderParmsMap[rawParm.toLowerCase()];
            if (!info) {
              var guess = bestCatalogGuess(rawParm, renderParmNames);
              var fix = guess ? {label: "Use '" + guess + "'", from: parmEntry.val.start, to: parmEntry.val.end, insert: JSON.stringify(guess)} : null;
              sdiag(diags, parmEntry.val, 'renderparm',
                "Play crash: '" + rawParm + "' is not a known DOOM 2016 renderParm (resolves to NULL on Play)." +
                (guess ? " Did you mean '" + guess + "'?" : ''),
                {sev: 'err', crash: true, fix: fix});
            } else {
              effectiveParm = info.name;
            }
          }
        }
      } else if (requiresParm) {
        sdiag(diags, se.key, 'renderparm',
          "Play crash: '" + unq(se.key.text) + "' omits 'parm', leaving a NULL renderParm slot on Play.",
          {sev: 'err', crash: true});
      } else if (inheritedParmName) {
        effectiveParm = inheritedParmName;
      }
      if (effectiveParm && valEntry && valEntry.kind === 'scalar' && valEntry.val && valEntry.val.type === 'str') {
        var rpMeta = renderParmsMap[effectiveParm.toLowerCase()];
        if (rpMeta && rpMeta.kind === 'Vec4') {
          checkRenderParmVec4Value(valEntry.val, rpMeta.name, rpMeta.defVal, diags);
        }
      }
    }
    function isJointFieldPath(path, owner) {
      if (!path) return null;
      if (path === 'bindInfo.bindToJoint' || /\.bindInfo\.bindToJoint$/.test(path)) return {target: 'parent', kind: 'joint'};
      if (path === 'bindInfo.bindToTag' || /\.bindInfo\.bindToTag$/.test(path)) return {target: 'parent', kind: 'tag'};
      if (/(?:^|\.)aimPointJoints\.item\[\d+\]\.name$/.test(path) || owner === 'idActor_idActorConstant_aimPointJoint_t')
        return {target: 'self', kind: 'joint'};
      if (/(?:^|\.)radiusDamageJoints\.item\[\d+\]$/.test(path)) return {target: 'self', kind: 'joint'};
      return null;
    }
    function checkJointOrEntityValue(e, spec, owner, diags, path, rctx) {
      if (!rctx || e.kind !== 'scalar' || !e.val || !(e.val.type === 'str' || e.val.type === 'ident')) return;
      var raw = unq(e.val.text).trim();
      if (!raw) return;
      if (spec === 'r:idSSObject*' && superScriptNames.length) {
        if (!own(superScriptsMap, raw.toLowerCase())) {
          var ssGuess = bestCatalogGuess(raw, superScriptNames);
          var ssFix = ssGuess ? {label: "Use '" + ssGuess + "'", from: e.val.start, to: e.val.end, insert: JSON.stringify(ssGuess)} : null;
          sdiag(diags, e.val, 'superscript',
            "'" + raw + "' is not a known DOOM 2016 SuperScript (idSSObject) class." +
            (ssGuess ? " Did you mean '" + ssGuess + "'?" : ''),
            {sev: 'warn', fix: ssFix});
        }
        return;
      }
      if (spec === 'r:idEntity*' && rctx.mapEntitySet && rctx.mapEntities && rctx.mapEntities.length) {
        var normRef = stripNoModuleSuffix(raw);
        if (!own(rctx.mapEntitySet, raw) && !own(rctx.mapEntitySet, normRef)) {
          var entPool = rctx.selfEntityId
            ? rctx.mapEntities.filter(function (id) { return id !== rctx.selfEntityId; })
            : rctx.mapEntities;
          var entGuess = bestCatalogGuess(normRef, entPool);
          var entFix = entGuess ? {label: "Use '" + shortEntityLabel(entGuess) + "'", from: e.val.start, to: e.val.end, insert: JSON.stringify(entGuess)} : null;
          sdiag(diags, e.val, 'entity-ref',
            "Target entity '" + raw + "' does not exist in the open map." +
            (entGuess ? " Did you mean '" + entGuess + "'?" : ''),
            {sev: 'warn', fix: entFix});
        }
        return;
      }
      var jf = isJointFieldPath(path, owner);
      if (jf && !(jf.target === 'self' && unq(e.key.text) === 'type')) {
        var rig = jf.target === 'parent' ? rctx.parentRig : rctx.selfRig;
        if (!rig) return;
        if (rig.skinned === false) {
          sdiag(diags, e.val, 'static-joint',
            "Model '" + (rig.name || 'static mesh') + "' has no .md6 skeleton; " + jf.kind + " '" + raw + "' is ignored.",
            {sev: 'warn', fix: {label: 'Clear ' + jf.kind, from: e.val.start, to: e.val.end, insert: '""'}});
          return;
        }
        var names = jf.kind === 'tag' ? rig.tags : rig.joints;
        if (rig.skinned && Array.isArray(names) && names.length) {
          var low = raw.toLowerCase(), found = false;
          for (var ji = 0; ji < names.length; ji++) {
            if (names[ji].toLowerCase() === low) { found = true; break; }
          }
          if (!found) {
            var jGuess = bestCatalogGuess(raw, names);
            var jFix = jGuess ? {label: "Use '" + jGuess + "'", from: e.val.start, to: e.val.end, insert: JSON.stringify(jGuess)} : null;
            sdiag(diags, e.val, 'unknown-joint',
              (jf.kind === 'tag' ? "Tag '" : "Joint '") + raw + "' does not exist on skeleton '" + (rig.skeleton || rig.name || 'model') + "'." +
              (jGuess ? " Did you mean '" + jGuess + "'?" : ''),
              {sev: 'warn', fix: jFix});
          }
        }
      }
    }
    function checkEntry(e, spec, owner, diags, path, rctx) {
      var k = spec[0];
      if (spec === 'o:idTypeInfoGraphPath') { spec = 'r:idTypeInfoGraphPath'; k = 'r'; }
      if (k === 'o') return;   // unmapped types: unchecked by design
      if (k === 'L') {
        var listElem = specArg(spec);
        if (e.kind !== 'block') {
          sdiag(diags, e.key, 'type', "'" + e.key.text + "' expects a { num = ...; item[0] = ... } list block.");
          return;
        }
        var baseInfo = (rctx && rctx.inhLists && path && own(rctx.inhLists, path)) ? rctx.inhLists[path] : null;
        var baseNum = (e.reset || !baseInfo) ? 0 : (baseInfo.num || 0);
        var numEntry = null, explicitNum = null, byIndex = Object.create(null), itemEntries = [];
        for (var li = 0; li < e.entries.length; li++) {
          var le = e.entries[li], lk = unq(le.key.text);
          if (lk === 'num') {
            numEntry = le;
            checkEntry(le, 'n:int', owner, diags, path ? (path + '.num') : 'num', rctx);
            if (le.kind === 'scalar' && le.val && le.val.type === 'num' && /^-?\d+$/.test(le.val.text)) {
              var pn = parseInt(le.val.text, 10);
              if (pn < 0) sdiag(diags, le.val, 'type', "'num' cannot be negative.", {sev: 'err'});
              else explicitNum = pn;
            }
            continue;
          }
          var im = /^item\[(\d+)\]$/.exec(lk);
          if (im) {
            var idx = parseInt(im[1], 10);
            if (own(byIndex, idx)) {
              sdiag(diags, le.key, 'list-duplicate', "Duplicate list slot 'item[" + idx + "]' overwrites the earlier entry.");
            }
            byIndex[idx] = le;
            itemEntries.push({idx: idx, entry: le});
            var itemPath = path ? (path + '.item[' + idx + ']') : ('item[' + idx + ']');
            if (listElem === 'S:idSSObjectPtr' && le.kind === 'scalar') {
              checkEntry(le, 'r:idSSObject*', owner, diags, itemPath, rctx);
            } else {
              checkEntry(le, listElem, owner, diags, itemPath, rctx);
            }
            if (listElem === 'S:idRenderParm') {
              var inhParm = (!e.reset && baseInfo && baseInfo.items && idx < baseNum) ? (baseInfo.items[idx] || '') : '';
              checkRenderParmItem(le, idx, inhParm, e.reset || idx >= baseNum, diags);
            }
            continue;
          }
          unknownField(diags, le, unq(e.key.text) + ' list', ['num', 'item[0]']);
        }
        var effectiveNum = explicitNum !== null ? explicitNum : baseNum;
        var holes = [], orphans = [];
        for (var hi = baseNum; hi < effectiveNum; hi++) {
          if (!own(byIndex, hi)) holes.push(hi);
        }
        for (var oi = 0; oi < itemEntries.length; oi++) {
          if (itemEntries[oi].idx >= effectiveNum) orphans.push(itemEntries[oi]);
        }
        if (holes.length || orphans.length) {
          var compactFix = buildListCompactFix(e, numEntry, explicitNum, itemEntries, baseNum, rctx && rctx.source);
          if (holes.length) {
            var isCrashList = (listElem === 'S:idRenderParm' || listElem === 'S:idSSObjectPtr');
            var holeTarget = numEntry ? (numEntry.val || numEntry.key) : e.key;
            var baseNote = baseNum > 0 ? (' (inherits 0..' + (baseNum - 1) + ')') : '';
            var holeRange = holes.length === 1
              ? ('item[' + holes[0] + ']')
              : ('item[' + holes[0] + ']..item[' + holes[holes.length - 1] + '] (' + holes.length + ' slots)');
            var holeMsg = (isCrashList ? 'Play crash: ' : '') + "'" + unq(e.key.text) + "' sets num = " + effectiveNum +
              baseNote + ' without ' + holeRange + (isCrashList ? ', leaving NULL slot(s) on Play.' : '.');
            sdiag(diags, holeTarget, 'list-hole', holeMsg,
              {sev: isCrashList ? 'err' : 'warn', crash: isCrashList, fix: compactFix});
          }
          for (var orpIdx = 0; orpIdx < orphans.length; orpIdx++) {
            var orp = orphans[orpIdx];
            var orpMsg = numEntry === null
              ? ("'" + unq(orp.entry.key.text) + "' is ignored by DOOM because 'num' is omitted (effective num = " + effectiveNum + ").")
              : ("'" + unq(orp.entry.key.text) + "' is ignored by DOOM because num = " + effectiveNum +
                 (effectiveNum > 0 ? (' only reads 0..' + (effectiveNum - 1)) : ' reads 0 items') + '.');
            sdiag(diags, orp.entry.key, 'list-orphan', orpMsg, {sev: 'warn', fix: compactFix});
          }
        }
        return;
      }
      if (k === 'A') {
        var elem = specArg(spec);
        if (e.kind === 'block') {
          // array wrapper block: `mat = { mat[0] = {...}; mat[1] = {...}; }` -- check indexed rows
          // against the element spec; tolerate serializer bookkeeping keys (num etc.)
          var base = stripIdx(unq(e.key.text));
          for (var j = 0; j < e.entries.length; j++) {
            var se = e.entries[j], sk = unq(se.key.text);
            if (stripIdx(sk) === base && sk !== base) checkEntry(se, elem, owner, diags, path ? (path + '.' + sk) : sk, rctx);
            else if (sk === 'num') checkEntry(se, 'n:int', owner, diags, path ? (path + '.num') : 'num', rctx);
            else if (sk !== stripIdx(sk)) unknownField(diags, se, base, [base]);
          }
        } else if (e.kind === 'tuple') {
          if (elem[0] === 'n') {
            for (var m = 0; m < e.items.length; m++)
              if (e.items[m].type !== 'num') sdiag(diags, e.items[m], 'type', "'" + e.key.text + "' ( ... ) components should be numbers.");
          }
        } else if (e.kind === 'scalar') {
          checkEntry({key: e.key, kind: 'scalar', val: e.val}, elem, owner, diags, path, rctx);
        }
        return;
      }
      if (k === 'S') {
        if (e.kind === 'block') { var sub = fieldsFor(specArg(spec)); if (sub) checkBlock(e.entries, sub, specArg(spec), diags, false, false, null, path, rctx); }
        else if (e.kind === 'tuple') {
          for (var j2 = 0; j2 < e.items.length; j2++)
            if (e.items[j2].type !== 'num') sdiag(diags, e.items[j2], 'type', "'" + e.key.text + "' ( ... ) components should be numbers (" + specArg(spec) + ').');
        }
        else sdiag(diags, e.key, 'type', "'" + e.key.text + "' expects a { ... } block or ( ... ) tuple (" + specArg(spec) + ').');
        return;
      }
      if (e.kind === 'block' || e.kind === 'tuple') { sdiag(diags, e.key, 'type', "'" + e.key.text + "' expects " + kindWord(spec) + '.'); return; }
      var v = e.val;
      if (k === 'b') {
        var boolOk = (v.type === 'ident' && v.isBool) || (v.type === 'num' && (v.text === '0' || v.text === '1'));
        if (!boolOk) sdiag(diags, v, 'type', "'" + e.key.text + "' expects true or false (bool).");
      }
      else if (k === 'n' && v.type !== 'num') sdiag(diags, v, 'type', "'" + e.key.text + "' expects a number (" + specArg(spec) + ').');
      else if ((k === 's' || k === 'r') && !(v.type === 'str' || v.type === 'ident')) sdiag(diags, v, 'type', "'" + e.key.text + "' expects " + kindWord(spec) + '.');
      else if (k === 's' || k === 'r') {
        checkJointOrEntityValue(e, spec, owner, diags, path, rctx);
      }
      else if (k === 'e' && v.type !== 'num') {
        var vals = SCHEMA.enums[specArg(spec)];
        if (vals && vals.length) {
          // flag enums serialize as ONE string of space-separated constants -- check each token
          var match, words = /[^\s"]+/g;
          while ((match = words.exec(v.text))) {
            var word = match[0];
            if (vals.indexOf(word) >= 0) continue;
            var guess = correction(word, vals);
            var bad = {start: v.start + match.index, end: v.start + match.index + word.length,
                       line: v.line, type: v.type, text: word, tokenStart: v.start};
            sdiag(diags, bad, 'enum-value', "'" + word + "' is not a known " + specArg(spec) + ' value.' +
              (guess ? " Did you mean '" + guess + "'?" : ''));
          }
        }
      }
    }
    var SH_CUSTOM_EDIT_FIELDS = {
      sh_node_type: 's',
      sh_pin_name: 's',
      sh_pin_dir: 's',
      sh_props: 'o:logic node properties'
    };

    // The editor supplies the class separately. A standalone snippet may have
    // only an inherit or existing node fields. Never infer a node from a prefix.
    function logicNode(entries, cls, inherit) {
      if (cls) return /^idSnapMapLogic_Relay$/i.test(cls);
      var marker = false;
      for (var i = 0; i < entries.length; i++) {
        var e = entries[i], key = unq(e.key.text);
        if (key === 'class' && e.val) cls = unq(e.val.text);
        if (key === 'inherit' && e.val) inherit = unq(e.val.text);
        if (key === 'edit' && e.entries)
          marker = e.entries.some(function(f){ return /^(sh_node_type|sh_props)$/.test(unq(f.key.text)); });
        if ((key === 'entity' || key === 'entityDef') && e.entries)
          return logicNode(e.entries, cls, inherit);
      }
      if (cls) return /^idSnapMapLogic_Relay$/i.test(cls);
      return marker || /^custom\/player_(?:skin|hud)$/i.test(inherit || '') || /^(?:snapmaps\/)?logic\/relay/i.test(inherit || '');
    }

    function schemaFieldsFromExtra(extraSchema) {
      if (!extraSchema) return null;
      var list = Array.isArray(extraSchema) ? extraSchema : (Array.isArray(extraSchema.properties) ? extraSchema.properties : null);
      if (!list || !list.length) return null;
      var out = Object.create(null);
      for (var i = 0; i < list.length; i++) {
        var f = list[i];
        if (!f || typeof f !== 'object') continue;
        var k = String(f.key || f.name || f.id || '');
        if (!k) continue;
        var t = String(f.type || 'string').toLowerCase();
        if (t === 'bool' || t === 'boolean') out[k] = { spec: 'b', field: f };
        else if (t === 'int' || t === 'integer') out[k] = { spec: 'n:int', field: f };
        else if (t === 'float' || t === 'number') out[k] = { spec: 'n:float', field: f };
        else if (t === 'vec3') out[k] = { spec: 'S:vec3', field: f };
        else if (t === 'color') out[k] = { spec: 'S:color', field: f };
        else if (t === 'enum') out[k] = { spec: 'o:enum', field: f };
        else if (t === 'decl' || t === 'asset') out[k] = { spec: 'r:decl', field: f };
        else out[k] = { spec: 's', field: f };
      }
      return out;
    }

    function fieldSpec(table, name) {
      if (!table) return null;
      if (own(table, name)) return table[name];
      if (table.__listElem && /^item\[\d+\]$/.test(name)) return table.__listElem;
      var base = stripIdx(name);
      if (base !== name && own(table, base) && table[base][0] === 'A') return specArg(table[base]);
      return null;
    }
    // A single unambiguous edit (also handle swapped neighbours). Scope suggestions
    // to the current block and keep the diagnostic on the actual misspelling.
    function correction(name, candidates) {
      var q = name.toLowerCase(), match = '', count = 0;
      if (q.length < 2 || q.length > 128) return '';
      for (var i = 0; i < candidates.length; i++) {
        var v = candidates[i].toLowerCase();
        if (q === v) return candidates[i];
        if (Math.abs(q.length - v.length) > 1) continue;
        var j = 0;
        while (j < q.length && q[j] === v[j]) j++;
        if (q.length === v.length) {
          if (q.slice(j+1) !== v.slice(j+1) &&
              !(q[j+1] === v[j] && q[j] === v[j+1] && q.slice(j+2) === v.slice(j+2))) continue;
        } else if (q.length > v.length ? q.slice(j+1) !== v.slice(j) : q.slice(j) !== v.slice(j+1)) continue;
        match = candidates[i]; count++;
      }
      return count === 1 ? match : '';
    }
    function unknownField(diags, entry, owner, names) {
      var name = unq(entry.key.text), guess = correction(name, names);
      sdiag(diags, entry.key, 'unknown-field', "'" + name + "' is not a known field of " + owner + '.' +
        (guess ? " Did you mean '" + guess + "'?" : ''));
    }
    function optionValues(field) {
      var opts = field.options || field.values || [];
      if (!Array.isArray(opts)) return [];
      return opts.map(function (v) {
        if (v && typeof v === 'object') v = v.value;
        return v === undefined || v === null ? '' : String(v);
      }).filter(Boolean);
    }
    function checkProperties(entries, props, diags) {
      if (!props) return; // A relay can have a mod-defined schema that has not arrived yet.
      entries.forEach(function (e) {
        var key = unq(e.key.text), entry = props[key];
        if (!entry) { unknownField(diags, e, 'sh_props', Object.keys(props)); return; }
        checkEntry(e, entry.spec, 'sh_props', diags);
        if (entry.spec === 'o:enum') {
          var vals = optionValues(entry.field);
          if (vals.length && (!e.val || vals.indexOf(unq(e.val.text)) < 0))
            sdiag(diags, e.val || e.key, 'enum-value', "'" + key + "' expects one of " + vals.slice(0, 5).join(', ') + '.');
        }
        if (entry.spec[0] === 'n' && e.val && e.val.type === 'num') {
          var n = Number(e.val.text), f = entry.field;
          if (entry.spec === 'n:int' && !Number.isInteger(n))
            sdiag(diags, e.val, 'type', "'" + key + "' expects a whole number.");
          else if ((typeof f.min === 'number' && n < f.min) || (typeof f.max === 'number' && n > f.max))
            sdiag(diags, e.val, 'type', "'" + key + "' must be " + (n < f.min ? 'at least ' + f.min : 'at most ' + f.max) + '.');
        }
      });
    }
    function checkBlock(entries, table, owner, diags, suppressUnknown, node, props, prefixPath, rctx) {
      for (var i = 0; i < entries.length; i++) {
        var e = entries[i], keyName = unq(e.key.text), spec = fieldSpec(table, keyName);
        if (!spec && (node || props) && keyName === 'sh_props') {
          if (e.kind !== 'block') sdiag(diags, e.key, 'type', "'sh_props' expects a { ... } block.");
          else checkProperties(e.entries, props, diags);
          continue;
        }
        if (!spec && node) spec = fieldSpec(SH_CUSTOM_EDIT_FIELDS, keyName);
        if (!spec) {
          var isAlias = SCHEMA.aliases && SCHEMA.aliases.indexOf(stripIdx(keyName)) !== -1;
          if (!suppressUnknown && !isAlias) unknownField(diags, e, owner, Object.keys(table));
          continue;
        }
        if (own(nonEditMap, owner) && own(nonEditMap[owner], keyName)) {
          sdiag(diags, e.key, 'non-edit-field',
            "'" + keyName + "' on " + owner + " is a runtime-only flag without __edit serialization; SnapMap ignores it on save.");
        }
        var childPath = prefixPath ? (prefixPath + '.' + keyName) : keyName;
        checkEntry(e, spec, owner, diags, childPath, rctx);
      }
    }
    function explicitClass(entries) {
      for (var i = 0; i < entries.length; ++i) {
        var e = entries[i], key = unq(e.key.text);
        if (key === 'class' && e.val) return unq(e.val.text);
        if ((key === 'entityDef' || key === 'entity') && e.entries) return explicitClass(e.entries);
      }
      return '';
    }
    function explicitInherit(entries) {
      for (var i = 0; i < entries.length; ++i) {
        var e = entries[i], key = unq(e.key.text);
        if (key === 'inherit' && e.val) return unq(e.val.text);
        if ((key === 'entityDef' || key === 'entity') && e.entries) return explicitInherit(e.entries);
      }
      return '';
    }
    function boundProperties(extra, node, inherit) {
      return node || (extra && inherit && extra.boundTo === inherit) ? schemaFieldsFromExtra(extra) : null;
    }
    function buildRelationalContext(rootEntries, inherit, context) {
      var inhLists = SCHEMA ? resolveInheritedListsMap(inherit, context) : Object.create(null);
      var mapEnts = [], mapSet = null;
      if (context && Array.isArray(context.mapEntities) && context.mapEntities.length) {
        mapSet = Object.create(null);
        for (var i = 0; i < context.mapEntities.length; i++) {
          var raw = String(context.mapEntities[i] || '');
          if (!raw) continue;
          var clean = stripNoModuleSuffix(raw);
          if (!own(mapSet, clean)) mapEnts.push(clean);
          mapSet[raw] = true;
          mapSet[clean] = true;
        }
      }
      return {
        source: rootEntries && typeof rootEntries.source === 'string' ? rootEntries.source : (context && context.source) || null,
        inhLists: inhLists,
        mapEntities: mapEnts,
        mapEntitySet: mapSet,
        selfEntityId: (context && context.selfEntityId) ? stripNoModuleSuffix(context.selfEntityId) : '',
        selfRig: (context && context.selfRig) || null,
        parentRig: (context && context.parentRig) || null
      };
    }
    function inheritedListsSummary(inherit, rootEntries, context) {
      if (!SCHEMA) return [];
      var effInherit = inherit || (rootEntries ? explicitInherit(rootEntries) : '');
      var map = resolveInheritedListsMap(effInherit, context);
      var keys = Object.keys(map).sort();
      if (!keys.length) return [];
      var editState = Object.create(null);
      function scanEdit(entries, prefix) {
        if (!entries) return;
        for (var i = 0; i < entries.length; i++) {
          var e = entries[i], k = unq(e.key.text);
          var p = prefix ? (prefix + '.' + k) : k;
          if (own(map, p)) editState[p] = {overridden: true, reset: !!e.reset};
          if (e.kind === 'block') scanEdit(e.entries, p);
        }
      }
      function findEdit(entries) {
        if (!entries) return;
        for (var i = 0; i < entries.length; i++) {
          var e = entries[i], k = unq(e.key.text);
          if ((k === 'entity' || k === 'entityDef') && e.kind === 'block') findEdit(e.entries);
          else if (k === 'edit' && e.kind === 'block') scanEdit(e.entries, '');
        }
      }
      findEdit(rootEntries);
      var out = [];
      for (var j = 0; j < keys.length; j++) {
        var pk = keys[j], info = map[pk], st = editState[pk];
        if (!info || !info.num) continue;
        out.push({
          path: pk,
          num: info.num,
          items: Array.isArray(info.items) ? info.items.slice() : [],
          overridden: !!(st && st.overridden),
          reset: !!(st && st.reset)
        });
      }
      return out;
    }
    // Returns 'exact' (class in the schema), 'base' (unknown class -> checked against the idEntity
    // base fields, unknown-key warnings suppressed since we can't know its own fields), or false.
    function schemaCheck(rootEntries, className, diags, inherit, extraSchema, context) {
      if (!SCHEMA) return false;
      className = className || explicitClass(rootEntries);
      inherit = inherit || explicitInherit(rootEntries);
      var node = logicNode(rootEntries, className, inherit);
      var props = boundProperties(extraSchema, node, inherit);
      var rctx = buildRelationalContext(rootEntries, inherit, context);
      var mode = 'exact';
      var clsFields = fieldsFor(className);
      if (!clsFields) { clsFields = fieldsFor('idEntity'); mode = clsFields ? 'base' : false; }
      function walk(entries) {
        for (var i = 0; i < entries.length; i++) {
          var e = entries[i], key = unq(e.key.text);
          if ((key === 'entity' || key === 'entityDef') && e.kind === 'block') { walk(e.entries); continue; }
          if (key === 'edit') {
            if (e.kind !== 'block') diags.push({tok: e.key, sev: 'err', cat: 'structural', msg: "'edit' expects a { ... } block."});
            else if (clsFields) checkBlock(e.entries, clsFields, mode === 'base' ? 'idEntity (base)' : className, diags, mode === 'base', node, props, '', rctx);
            continue;
          }
          if (own(DECL_META_KEYS, key)) continue;
          sdiag(diags, e.key, 'top', "'" + key + "' -- unexpected top-level key (expected inherit / class / edit / editorVars ...).");
        }
      }
      walk(rootEntries);
      return mode;
    }

    function esc(s) { return String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/"/g,'&quot;'); }
    // -- overlay renderer: colored tokens + squiggles into the <pre> behind the textarea --
    function renderHl(text, toks, diags) {
      var byStart = {}, parts = {};
      for (var i = 0; i < diags.length; i++) {
        var d = diags[i], id = d.tok.tokenStart === undefined ? d.tok.start : d.tok.tokenStart;
        if (d.tok.tokenStart !== undefined) {
          (parts[id] || (parts[id] = [])).push(d.tok);
          continue;
        }
        if (!byStart[id] || (d.sev === 'err' && byStart[id].sev !== 'err')) byStart[id] = d;
      }
      var h = '', last = 0;
      for (var j = 0; j < toks.length; j++) {
        var tk = toks[j];
        h += esc(text.slice(last, tk.start));
        var cls = tk.type === 'cmt' ? 'tk-cmt'
                : tk.type === 'str' ? 'tk-str'
                : tk.type === 'num' ? 'tk-num'
                : tk.isBool ? 'tk-bool'
                : tk.isKey ? 'tk-key'
                : tk.type === 'ident' ? 'tk-ident'
                : tk.type === 'bad' ? 'tk-bad' : 'tk-punc';
        var dg = byStart[tk.start];
        if (dg) cls += dg.sev === 'err' ? ' sq-err' : ' sq-warn';
        h += '<span class="' + cls + '">';
        var words = !dg && parts[tk.start], pos = tk.start;
        if (words) for (var w = 0; w < words.length; w++) {
          var span = words[w];
          h += esc(text.slice(pos, span.start)) + '<span class="sq-warn">' + esc(span.text) + '</span>';
          pos = span.end;
        }
        h += esc(text.slice(pos, tk.end)) + '</span>';
        last = tk.end;
      }
      h += esc(text.slice(last)) + '\n';
      return h;
    }

    // Reconstruct the current block from the prefix. The rest of a partially
    // typed token still belongs to the replacement range. Never edit comments.
    function acContext(tokens, cur) {
      var stack = [], pending = '', previous = '', state = 'key', token = null;
      var from = cur, to = cur, prefix = '', quoted = false, inTuple = 0;
      for (var i = 0; i < tokens.length; i++) {
        var tk = tokens[i];
        if (tk.start > cur) break;
        if (tk.type === 'cmt') {
          if (cur < tk.end || (cur === tk.end && (tk.unterminated || tk.text.slice(0, 2) === '//'))) return null;
          continue;
        }
        if (tk.type === 'str' && (cur < tk.end || (tk.unterminated && cur === tk.end))) {
          if (cur > tk.start) {
            token = tk; quoted = true;
            from = tk.start + 1; to = tk.end - (tk.unterminated ? 0 : 1);
          }
          break;
        }
        if (tk.end >= cur && (tk.type === 'ident' || tk.type === 'num')) {
          token = tk; from = tk.start; to = tk.end; break;
        }
        if (tk.start === cur) break;
        if (tk.text === '=') { pending = previous; state = 'value'; }
        else if (tk.text === '{') {
          stack.push(pending || previous || null);
          state = 'key'; pending = previous = '';
        } else if (tk.text === '}' || tk.text === ';') {
          if (tk.text === '}') stack.pop();
          state = 'key'; pending = previous = ''; inTuple = 0;
        } else if (tk.text === '(') inTuple++;
        else if (tk.text === ')') { inTuple--; state = 'done'; }
        else if (tk.type === 'ident' || tk.type === 'str' || tk.type === 'num') {
          if (state === 'value') state = 'done';
          if (previous !== 'entityDef') previous = unq(tk.text);
        }
      }
      if (inTuple || state === 'done') return null;
      if (token) prefix = token.text.slice(from - token.start, cur - token.start);
      return {stack: stack, pending: pending, state: state, prefix: prefix, from: from, to: to, token: token, quoted: quoted};
    }
    function normalizedEditStack(stack) {
      var s = stack.slice();
      while (s.length && (s[0] === 'entity' || s[0] === 'entityDef' || s[0] === null)) s.shift();
      return s;
    }
    function listWrapperTable(elemSpec, listPath, rctx) {
      var tbl = Object.create(null);
      Object.defineProperty(tbl, '__listElem', {value: elemSpec, enumerable: false});
      tbl.num = 'n:int';
      var baseInfo = (rctx && rctx.inhLists && listPath && own(rctx.inhLists, listPath)) ? rctx.inhLists[listPath] : null;
      var slotCount = Math.min(12, Math.max(1, (baseInfo && baseInfo.num ? baseInfo.num + 1 : 1)));
      for (var s = 0; s < slotCount; s++) tbl['item[' + s + ']'] = elemSpec;
      return tbl;
    }
    function findSiblingFieldInOpenBlock(tokens, cursor, targetKey) {
      var openIdx = -1, depth = 0;
      for (var i = 0; i < tokens.length; i++) {
        if (tokens[i].start >= cursor) break;
        if (tokens[i].type === 'cmt') continue;
        if (tokens[i].text === '{') { openIdx = i; }
      }
      // Walk backward properly respecting nested closed blocks before cursor
      openIdx = -1; depth = 0;
      for (var b = tokens.length - 1; b >= 0; b--) {
        var tb = tokens[b];
        if (tb.start >= cursor || tb.type === 'cmt') continue;
        if (tb.text === '}') depth++;
        else if (tb.text === '{') {
          if (depth === 0) { openIdx = b; break; }
          depth--;
        }
      }
      if (openIdx < 0) return '';
      var d2 = 0;
      for (var j = openIdx + 1; j < tokens.length; j++) {
        var tk = tokens[j];
        if (tk.type === 'cmt') continue;
        if (tk.text === '{') { d2++; continue; }
        if (tk.text === '}') {
          if (d2 === 0) break;
          d2--;
          continue;
        }
        if (d2 === 0 && (tk.type === 'ident' || tk.type === 'str') && unq(tk.text) === targetKey) {
          var eq = tokens[j + 1], val = tokens[j + 2];
          if (eq && eq.text === '=' && val && (val.type === 'str' || val.type === 'ident'))
            return unq(val.text).trim();
        }
      }
      return '';
    }
    function tableForStack(stack, cls, node, props, rctx) {
      if (!SCHEMA) return null;
      if (!stack.length) return {edit: 'o:the editable block'};
      if (stack[0] !== 'edit') return null;
      var table = fieldsFor(cls) || fieldsFor('idEntity');
      if (!table) return null;
      if (stack.length === 1) {
        if (!node && !props) return table;
        return Object.assign(Object.create(null), node ? SH_CUSTOM_EDIT_FIELDS : {sh_props: SH_CUSTOM_EDIT_FIELDS.sh_props}, table);
      }
      if (stack[1] === 'sh_props' && props) {
        table = Object.create(null);
        for (var pk in props) table[pk] = props[pk].spec;
      }
      for (var i = stack[1] === 'sh_props' && props ? 2 : 1; i < stack.length; i++) {
        var key = stack[i], spec = fieldSpec(table, key);
        if (!spec) return null;
        if (spec[0] === 'A') {
          // A serializer can wrap indexed rows inside another block with the
          // same name, e.g. mat = { mat[0] = { x = 1; } }.
          if (i + 1 < stack.length && stripIdx(stack[i+1]) === key) i++;
          spec = specArg(spec);
        } else if (spec[0] === 'L') {
          var elemSpec = specArg(spec);
          if (i === stack.length - 1) {
            return listWrapperTable(elemSpec, stack.slice(1).join('.'), rctx);
          }
          if (!/^item\[\d+\]$/.test(stack[i + 1])) return null;
          i++;
          spec = elemSpec;
        }
        if (spec[0] !== 'S') return null;
        table = fieldsFor(specArg(spec));
        if (!table) return null;
      }
      return table;
    }
    // Reference kinds are keyed by reflected type, never by a property's spelling.
    // A catalog is optional. Its absence is not evidence that a mod asset is invalid.
    var ASSET_TYPES = {
      'idMaterial*':'material', 'idImage*':'image', 'idRenderModel*':'model', 'idStrClipModel':'model',
      'idSoundShader*':'sound', 'idDeclFX*':'fx', 'idDeclParticle*':'particle', 'idDeclRibbon*':'ribbon',
      'idDeclElectricBolt*':'ebolt', 'idDeclFlare*':'flare', 'idDeclEnv*':'env', 'idDeclSkins*':'skin',
      'idDeclSnapEditorEntity*':'snapDef', 'idDeclEntityDef*':'entityDef', 'idDeclWeapon*':'weapon',
      'idDeclProjectile*':'projectile', 'idDeclPerk*':'perk', 'idDeclAmmo*':'ammo', 'idDeclDamage*':'damage',
      'idDeclExplosion*':'explosion', 'idDeclStatusEffect*':'statusEffect', 'idDeclThrowable*':'throwable',
      'idDeclInventory*':'inventory', 'idDeclLootDrop*':'lootDrop', 'idDeclSnapAIEncounter*':'encounter',
      'idDeclRumble*':'rumble', 'idDeclTable*':'table', 'idDeclBreakable*':'breakable', 'idDeclGoreBehavior*':'gore'
    };
    function referenceItems(names, kind, query, quoted, close) {
      var first = [], contains = [];
      for (var i = 0; i < names.length && first.length < 60; i++) {
        var name = names[i], at = query ? name.toLowerCase().indexOf(query) : 0;
        if (at < 0 || (at && contains.length >= 60)) continue;
        var literal = JSON.stringify(name);
        (at ? contains : first).push({label: name, type: kind, insert: quoted ? literal.slice(1, -1) + close : literal});
      }
      return first.concat(contains).slice(0, 60);
    }
    function complete(declTokens, cursor, className, forced, extraSchema, inherit, catalog, context) {
      var ctx = acContext(declTokens, cursor), none = {items: [], from: cursor, to: cursor};
      if (!ctx || !SCHEMA || (!forced && !ctx.prefix && !ctx.quoted)) return none;
      var stack = normalizedEditStack(ctx.stack);
      var root = className ? [] : parseDecl(declTokens).rootEntries;
      className = className || explicitClass(root);
      var effInherit = inherit || (root.length ? explicitInherit(root) : '');
      var node = logicNode(root, className, inherit);
      var props = boundProperties(extraSchema, node, inherit);
      var rctx = buildRelationalContext(root, effInherit, context);
      var table = tableForStack(stack, className, node, props, rctx);
      if (!table) return none;
      var out = [], query = ctx.prefix.toLowerCase(), close = ctx.quoted && ctx.token.unterminated ? '"' : '';
      function add(label, type, raw) {
        if (query && raw.toLowerCase().indexOf(query) !== 0) return;
        out.push({label: label, type: type});
      }
      if (ctx.state === 'key') {
        var nonEditOwner = null;
        if (stack.length >= 2 && stack[stack.length - 1] === 'flags') nonEditOwner = nonEditMap.idEntity_entityFlags_t;
        for (var k in table) {
          if (nonEditOwner && own(nonEditOwner, k)) continue;
          add(k + close, specLabel(table[k]), k);
        }
        if (forced && !out.length && query) {
          var guess = correction(query, Object.keys(table));
          if (guess) out.push({label: guess + close, type: specLabel(table[guess])});
        }
        out.sort(function (a, b) {
          if (table.__listElem) {
            if (a.label.indexOf('num') === 0 && b.label.indexOf('num') !== 0) return -1;
            if (b.label.indexOf('num') === 0 && a.label.indexOf('num') !== 0) return 1;
          }
          return a.label < b.label ? -1 : 1;
        });
      } else {
        var spec = fieldSpec(table, ctx.pending);
        if (!spec) return none;
        var valPath = stack.length > 1 ? (stack.slice(1).join('.') + '.' + ctx.pending) : ctx.pending;
        var jf = isJointFieldPath(valPath, '');
        if (spec === 'r:idDeclRenderParm*' && renderParmNames.length) {
          out = referenceItems(renderParmNames, 'renderParm', query, ctx.quoted, close).map(function (it) {
            var meta = renderParmsMap[it.label.toLowerCase()];
            return {label: it.label, type: meta ? meta.kind : 'renderParm', insert: it.insert};
          });
        } else if (ctx.pending === 'value' && stack.length >= 3 && own(table, 'parm') && own(table, 'value')) {
          var activeParm = findSiblingFieldInOpenBlock(declTokens, cursor, 'parm');
          if (!activeParm) {
            var lp = stack.slice(1, -1).join('.'), itemMatch = /^item\[(\d+)\]$/.exec(stack[stack.length - 1]);
            var bInfo = lp && own(rctx.inhLists, lp) ? rctx.inhLists[lp] : null;
            if (bInfo && bInfo.items && itemMatch) activeParm = bInfo.items[parseInt(itemMatch[1], 10)] || '';
          }
          var rpMeta = activeParm ? renderParmsMap[activeParm.toLowerCase()] : null;
          if (rpMeta) {
            if ((rpMeta.kind === 'Tex2D' || rpMeta.kind === 'TexCube' || rpMeta.kind === 'Tex3D') && catalog && (forced || query.length >= 2)) {
              var imgNames = catalog('image');
              if (!imgNames) return {items: [], from: ctx.from, to: ctx.to, pending: 'image'};
              out = referenceItems(imgNames, 'image', query, ctx.quoted, close);
            } else if (rpMeta.defVal) {
              out = referenceItems([rpMeta.defVal], rpMeta.kind, query, ctx.quoted, close);
            }
          }
        } else if (spec === 'r:idSSObject*' && superScriptNames.length) {
          out = referenceItems(superScriptNames, 'idSSObject', query, ctx.quoted, close);
        } else if (spec === 'r:idEntity*' && rctx.mapEntities && rctx.mapEntities.length) {
          var selfMod = '';
          if (rctx.selfEntityId && rctx.selfEntityId.indexOf('/') > 0)
            selfMod = rctx.selfEntityId.slice(0, rctx.selfEntityId.indexOf('/') + 1);
          var sameMod = [], otherMod = [];
          for (var ei = 0; ei < rctx.mapEntities.length; ei++) {
            var me = rctx.mapEntities[ei];
            if (me === rctx.selfEntityId) continue;
            if (selfMod && me.indexOf(selfMod) === 0) sameMod.push(me);
            else otherMod.push(me);
          }
          out = referenceItems(sameMod.concat(otherMod), 'entity', query, ctx.quoted, close);
        } else if (jf) {
          var rig = jf.target === 'parent' ? rctx.parentRig : rctx.selfRig;
          var rigList = rig && rig.skinned ? (jf.kind === 'tag' ? rig.tags : rig.joints) : null;
          if (Array.isArray(rigList) && rigList.length) {
            out = referenceItems(rigList, jf.kind, query, ctx.quoted, close);
          }
        } else {
          var custom = props && stack.length === 2 && stack[1] === 'sh_props' && props[ctx.pending];
          var kind = custom && custom.field.assetKind || ASSET_TYPES[specArg(spec)];
          if (catalog && kind && (forced || query.length >= 2)) {
            var names = catalog(kind);
            if (!names) return {items: [], from: ctx.from, to: ctx.to, pending: kind};
            out = referenceItems(names, kind, query, ctx.quoted, close);
          } else if (spec === 'b' && !ctx.quoted) {
            ['true', 'false'].forEach(function (v) { add(v, 'bool', v); });
          } else if (spec[0] === 'e' || (custom && spec === 'o:enum')) {
            var vals = custom ? optionValues(custom.field) : (SCHEMA.enums[specArg(spec)] || []);
            var used = [];
            if (!custom && ctx.quoted) {
              // Flags share one quoted string. Replace only the flag under the caret.
              var right = ctx.token.text.slice(cursor - ctx.token.start, ctx.to - ctx.token.start);
              var left = ctx.prefix.slice(0, ctx.prefix.search(/\S*$/));
              var tail = right.replace(/^\S*/, '');
              query = ctx.prefix.slice(left.length).toLowerCase();
              ctx.from += left.length; ctx.to -= tail.length;
              used = (left + ' ' + tail).split(/\s+/);
            }
            var available = vals.filter(function (v) { return used.indexOf(v) < 0; });
            if (forced && query && !available.some(function (v) { return v.toLowerCase().indexOf(query) === 0; })) {
              var corrected = correction(query, available);
              if (corrected) { query = ''; available = [corrected]; }
            }
            available.forEach(function (v) {
              var literal = JSON.stringify(v);
              add(ctx.quoted ? literal.slice(1, -1) + close : literal, custom ? 'enum' : specArg(spec), v);
            });
          }
        }
      }
      return {items: out.slice(0, 60), from: ctx.from, to: ctx.to};
    }

    // Comments anchor to the nearest field path across serializer round trips.
    function lineIndentOf(line) {
      var m = /^[\t ]*/.exec(line || '');
      return m ? m[0] : '';
    }
    function buildAnchorIndex(text) {
      var toks = tokenizeDecl(text || '');
      var lines = (text || '').split(/\r?\n/);
      var blocks = [];
      var blocksByPath = {};
      var entries = [];
      var entriesByPath = {};
      var rootBlock = { path: '', openLine: -1, closeLine: lines.length, indent: '', childIndent: '', seenKeys: {} };
      blocks.push(rootBlock);
      blocksByPath[''] = rootBlock;
      var bstack = [rootBlock];
      var lastNonCmtByLine = {};
      var sig = [];
      for (var i = 0; i < toks.length; i++) {
        if (toks[i].type !== 'cmt') {
          sig.push(toks[i]);
          lastNonCmtByLine[toks[i].line] = toks[i];
        }
      }
      var si = 0;
      function makePath(parentPath, keyText, seenMap) {
        var k = unq(keyText);
        var count = (seenMap[k] || 0) + 1;
        seenMap[k] = count;
        var seg = count > 1 ? (k + '#' + count) : k;
        return parentPath ? (parentPath + '.' + seg) : seg;
      }
      while (si < sig.length) {
        var tk = sig[si];
        var cur = bstack[bstack.length - 1];
        if (tk.text === '{') {
          var anonPath = makePath(cur.path, '$block', cur.seenKeys);
          var anon = { path: anonPath, openLine: tk.line, closeLine: lines.length, indent: lineIndentOf(lines[tk.line]), childIndent: lineIndentOf(lines[tk.line]) + '\t', seenKeys: {} };
          blocks.push(anon);
          blocksByPath[anon.path] = anon;
          bstack.push(anon);
          si++;
          continue;
        }
        if (tk.text === '}') {
          if (bstack.length > 1) {
            cur.closeLine = tk.line;
            bstack.pop();
          }
          si++;
          continue;
        }
        if (tk.type === 'ident' || tk.type === 'str') {
          var keyTok = tk;
          var next = sig[si + 1];
          var isAssign = next && next.text === '=';
          var isDirectBlock = next && next.text === '{';
          if (isAssign || isDirectBlock) {
            var ePath = makePath(cur.path, keyTok.text, cur.seenKeys);
            var keyIndent = lineIndentOf(lines[keyTok.line]);
            if (cur.openLine >= 0 && cur.childIndent === cur.indent + '\t') cur.childIndent = keyIndent;
            var valIdx = isAssign ? (si + 2) : (si + 1);
            var valTok = sig[valIdx];
            if (valTok && valTok.text === '{') {
              var entBlock = { path: ePath, block: cur.path, keyLine: keyTok.line, endLine: valTok.line, indent: keyIndent, isBlock: true };
              entries.push(entBlock);
              entriesByPath[ePath] = entBlock;
              var childBlk = { path: ePath, openLine: valTok.line, closeLine: lines.length, indent: keyIndent, childIndent: keyIndent + '\t', seenKeys: {} };
              blocks.push(childBlk);
              blocksByPath[ePath] = childBlk;
              bstack.push(childBlk);
              si = valIdx + 1;
              continue;
            }
            var endLine = keyTok.line;
            var j = valIdx;
            if (valTok && valTok.text === '(') {
              while (j < sig.length && sig[j].text !== ')') j++;
              if (j < sig.length) { endLine = sig[j].line; j++; }
            } else if (j < sig.length) {
              endLine = sig[j].line;
              j++;
            }
            if (j < sig.length && sig[j].text === ';') {
              endLine = sig[j].line;
              j++;
            }
            var ent = { path: ePath, block: cur.path, keyLine: keyTok.line, endLine: endLine, indent: keyIndent, isBlock: false };
            entries.push(ent);
            entriesByPath[ePath] = ent;
            si = j;
            continue;
          }
        }
        si++;
      }
      return { toks: toks, lines: lines, blocks: blocks, blocksByPath: blocksByPath, entries: entries, entriesByPath: entriesByPath, lastNonCmtByLine: lastNonCmtByLine };
    }

    function extractComments(text) {
      if (!text || (text.indexOf('//') === -1 && text.indexOf('/*') === -1)) return [];
      var idx = buildAnchorIndex(text);
      var out = [];
      for (var i = 0; i < idx.toks.length; i++) {
        var tk = idx.toks[i];
        if (tk.type !== 'cmt') continue;
        // Check if any non-comment token appears earlier on the same line.
        var hasBeforeOnLine = false;
        for (var p = i - 1; p >= 0 && idx.toks[p].line === tk.line; p--) {
          if (idx.toks[p].type !== 'cmt') { hasBeforeOnLine = true; break; }
        }
        // Find deepest enclosing block covering tk.line.
        var encl = idx.blocks[0];
        for (var b = 1; b < idx.blocks.length; b++) {
          var blk = idx.blocks[b];
          if (blk.openLine <= tk.line && tk.line <= blk.closeLine) {
            if (blk.openLine >= encl.openLine) encl = blk;
          }
        }
        if (hasBeforeOnLine) {
          // Inline trailing comment on an entry line or block open/close line.
          var matchedEnt = null;
          for (var e = 0; e < idx.entries.length; e++) {
            if (idx.entries[e].keyLine === tk.line || idx.entries[e].endLine === tk.line) {
              matchedEnt = idx.entries[e];
            }
          }
          if (matchedEnt) {
            out.push({ kind: 'inline', path: matchedEnt.path, block: matchedEnt.block, text: tk.text });
          } else if (encl && encl.closeLine === tk.line && encl.path) {
            out.push({ kind: 'closeInline', path: encl.path, block: encl.path, text: tk.text });
          } else if (encl && encl.openLine === tk.line && encl.path) {
            out.push({ kind: 'openInline', path: encl.path, block: encl.path, text: tk.text });
          } else {
            out.push({ kind: 'footer', path: encl ? encl.path : '', block: encl ? encl.path : '', text: tk.text });
          }
        } else {
          // Standalone comment line(s): anchor to the next entry inside the same enclosing block.
          var firstBlock = idx.blocks.length > 1 ? idx.blocks[1] : null;
          if (firstBlock && tk.line < firstBlock.openLine && encl === idx.blocks[0]) {
            out.push({ kind: 'fileTop', path: '', block: '', text: tk.text });
            continue;
          }
          var nextEnt = null;
          for (var ne = 0; ne < idx.entries.length; ne++) {
            if (idx.entries[ne].block === encl.path && idx.entries[ne].keyLine > tk.line) {
              nextEnt = idx.entries[ne];
              break;
            }
          }
          if (nextEnt) {
            out.push({ kind: 'before', path: nextEnt.path, block: encl.path, text: tk.text });
          } else {
            out.push({ kind: 'footer', path: encl.path, block: encl.path, text: tk.text });
          }
        }
      }
      return out;
    }

    function applyComments(text, comments) {
      if (!text || !Array.isArray(comments) || !comments.length) return text;
      var eol = text.indexOf('\r\n') !== -1 ? '\r\n' : '\n';
      var idx = buildAnchorIndex(text);
      var lines = idx.lines.slice();
      var beforeLine = {};   // lineIdx -> [strings]
      var inlineLine = {};   // lineIdx -> [strings]
      var fileTop = [];

      function pushBefore(lineNo, str) {
        if (!beforeLine[lineNo]) beforeLine[lineNo] = [];
        beforeLine[lineNo].push(str);
      }
      function pushInline(lineNo, str) {
        if (!inlineLine[lineNo]) inlineLine[lineNo] = [];
        inlineLine[lineNo].push(str);
      }
      function fallbackBlock(blockPath) {
        if (blockPath && idx.blocksByPath[blockPath]) return idx.blocksByPath[blockPath];
        if (idx.blocksByPath.edit) return idx.blocksByPath.edit;
        if (idx.blocks.length > 1) return idx.blocks[1];
        return null;
      }

      for (var i = 0; i < comments.length; i++) {
        var c = comments[i];
        if (!c || typeof c.text !== 'string' || !c.text) continue;
        var kind = c.kind || 'before';
        if (kind === 'fileTop') {
          fileTop.push(c.text);
          continue;
        }
        if (kind === 'inline') {
          var entI = idx.entriesByPath[c.path];
          if (entI) {
            var targetL = entI.endLine;
            if (lines[targetL] !== undefined && lines[targetL].indexOf(c.text) === -1) pushInline(targetL, c.text);
            continue;
          }
          var fbI = fallbackBlock(c.block);
          if (fbI && fbI.closeLine < lines.length) pushBefore(fbI.closeLine, fbI.childIndent + c.text);
          else fileTop.push(c.text);
          continue;
        }
        if (kind === 'openInline') {
          var blkO = idx.blocksByPath[c.path];
          if (blkO && blkO.openLine >= 0 && blkO.openLine < lines.length) {
            if (lines[blkO.openLine].indexOf(c.text) === -1) pushInline(blkO.openLine, c.text);
            continue;
          }
        }
        if (kind === 'closeInline') {
          var blkC = idx.blocksByPath[c.path];
          if (blkC && blkC.closeLine >= 0 && blkC.closeLine < lines.length) {
            if (lines[blkC.closeLine].indexOf(c.text) === -1) pushInline(blkC.closeLine, c.text);
            continue;
          }
        }
        if (kind === 'before') {
          var entB = idx.entriesByPath[c.path];
          if (entB) {
            pushBefore(entB.keyLine, entB.indent + c.text);
            continue;
          }
          var fbB = fallbackBlock(c.block);
          if (fbB && fbB.closeLine < lines.length) pushBefore(fbB.closeLine, fbB.childIndent + c.text);
          else fileTop.push(c.text);
          continue;
        }
        // footer
        var blkF = fallbackBlock(c.path || c.block);
        if (blkF && blkF.closeLine < lines.length) pushBefore(blkF.closeLine, blkF.childIndent + c.text);
        else fileTop.push(c.text);
      }

      var result = [];
      for (var t = 0; t < fileTop.length; t++) result.push(fileTop[t]);
      for (var ln = 0; ln < lines.length; ln++) {
        if (beforeLine[ln]) {
          for (var bi = 0; bi < beforeLine[ln].length; bi++) result.push(beforeLine[ln][bi]);
        }
        var lineText = lines[ln];
        if (inlineLine[ln]) lineText += ' ' + inlineLine[ln].join(' ');
        result.push(lineText);
      }
      return result.join(eol);
    }

    return {
      tokenize: tokenizeDecl,
      parse: parseDecl,
      checkSchema: schemaCheck,
      inheritedLists: inheritedListsSummary,
      naturalize: naturalizeIndexedDecl,
      highlight: renderHl,
      complete: complete,
      extractComments: extractComments,
      applyComments: applyComments
    };
  }
  return {create: create};
}());
if (typeof module !== 'undefined' && module.exports) module.exports = SnapmapDecl;
