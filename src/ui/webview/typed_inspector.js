/* Shared typed-property inspector component and decl sh_props editor.
 * Used by both the Entities tab (placed entity sh_props) and the Settings tab
 * (Map Settings and Editor Settings). Pure ASCII, no host dependencies. */
var SnapmapTypedInspector = (function () {
  'use strict';

  var TYPES = {
    bool: 'bool',
    boolean: 'bool',
    int: 'int',
    integer: 'int',
    float: 'float',
    number: 'float',
    string: 'string',
    enum: 'enum',
    vec3: 'vec3',
    color: 'color',
    decl: 'decl',
    asset: 'decl'
  };

  function normalizeType(raw) {
    if (!raw || typeof raw !== 'string') return 'bool';
    var key = raw.toLowerCase();
    return TYPES[key] || 'string';
  }

  function isFiniteNum(v) {
    return typeof v === 'number' && isFinite(v);
  }

  function cleanZero(n) {
    return n === 0 ? 0 : n;
  }

  function clampNum(n, min, max) {
    var out = n;
    if (isFiniteNum(min) && out < min) out = min;
    if (isFiniteNum(max) && out > max) out = max;
    return cleanZero(out);
  }

  function humanizeKey(key) {
    var s = String(key || '').replace(/[_\-]+/g, ' ').replace(/([a-z0-9])([A-Z])/g, '$1 $2').trim();
    if (!s) return '';
    return s.replace(/\b[a-z]/g, function (c) { return c.toUpperCase(); });
  }

  function normalizeOptions(raw) {
    var out = [];
    if (!Array.isArray(raw)) return out;
    for (var i = 0; i < raw.length; i++) {
      var item = raw[i];
      if (typeof item === 'string') {
        out.push({ value: item, label: item });
      } else if (item && typeof item === 'object' && typeof item.value === 'string') {
        out.push({
          value: item.value,
          label: typeof item.label === 'string' && item.label.length ? item.label : item.value
        });
      }
    }
    return out;
  }

  function cloneValue(type, v) {
    var t = normalizeType(type);
    if (t === 'vec3') {
      var p = v && typeof v === 'object' ? v : {};
      return {
        x: isFiniteNum(Number(p.x)) ? cleanZero(Number(p.x)) : 0,
        y: isFiniteNum(Number(p.y)) ? cleanZero(Number(p.y)) : 0,
        z: isFiniteNum(Number(p.z)) ? cleanZero(Number(p.z)) : 0
      };
    }
    if (t === 'color') {
      var c = v && typeof v === 'object' ? v : {};
      var r = isFiniteNum(Number(c.r)) ? clampNum(Number(c.r), 0, 1) : 1;
      var g = isFiniteNum(Number(c.g)) ? clampNum(Number(c.g), 0, 1) : 1;
      var b = isFiniteNum(Number(c.b)) ? clampNum(Number(c.b), 0, 1) : 1;
      var a = c.a === undefined ? 1 : (isFiniteNum(Number(c.a)) ? clampNum(Number(c.a), 0, 1) : 1);
      return { r: r, g: g, b: b, a: a };
    }
    if (t === 'bool') return !!v;
    if (t === 'int') return isFiniteNum(Number(v)) ? cleanZero(Math.round(Number(v))) : 0;
    if (t === 'float') return isFiniteNum(Number(v)) ? cleanZero(Number(v)) : 0;
    return v === undefined || v === null ? '' : String(v);
  }

  function defaultForField(field) {
    var t = normalizeType(field.type);
    var hasDef = field.defaultValue !== undefined;
    var def = hasDef ? field.defaultValue : field['default'];
    if (def !== undefined) {
      var checked = validateValue(field, def, { clamp: true });
      if (checked.ok) return cloneValue(t, checked.value);
    }
    if (t === 'bool') return false;
    if (t === 'int') return clampNum(0, field.min, field.max);
    if (t === 'float') return clampNum(0, field.min, field.max);
    if (t === 'enum') return field.options && field.options.length ? field.options[0].value : '';
    if (t === 'vec3') return { x: 0, y: 0, z: 0 };
    if (t === 'color') return { r: 1, g: 1, b: 1, a: 1 };
    return '';
  }

  function normalizeField(raw) {
    var f = raw && typeof raw === 'object' ? raw : {};
    var type = normalizeType(f.type);
    var min = isFiniteNum(f.min) ? f.min : null;
    var max = isFiniteNum(f.max) ? f.max : null;
    if (min !== null && max !== null && min > max) {
      var swap = min; min = max; max = swap;
    }
    var step = isFiniteNum(f.step) && f.step > 0 ? f.step : null;
    var options = type === 'enum' ? normalizeOptions(f.options || f.values) : [];
    var norm = {
      key: String(f.key || f.id || f.name || ''),
      label: typeof f.label === 'string' && f.label.length ? f.label : humanizeKey(f.key || f.id || f.name || ''),
      description: typeof f.description === 'string' ? f.description : '',
      group: typeof f.group === 'string' ? f.group : '',
      type: type,
      min: min,
      max: max,
      step: step,
      options: options,
      assetKind: typeof f.assetKind === 'string' ? f.assetKind : (typeof f.declType === 'string' ? f.declType : ''),
      readOnly: !!f.readOnly,
      defaultValue: undefined
    };
    var rawDef = f.defaultValue !== undefined ? f.defaultValue : f['default'];
    norm.defaultValue = rawDef !== undefined ? defaultForField(Object.assign({}, norm, { defaultValue: rawDef })) : defaultForField(norm);
    return norm;
  }

  function valuesEqual(type, a, b) {
    var t = normalizeType(type);
    if (t === 'bool') return !!a === !!b;
    if (t === 'int') return Number(a) === Number(b);
    if (t === 'float') return Math.abs(Number(a) - Number(b)) <= 1e-6;
    if (t === 'vec3') {
      if (!a || !b) return false;
      return Math.abs(Number(a.x) - Number(b.x)) <= 1e-6 &&
             Math.abs(Number(a.y) - Number(b.y)) <= 1e-6 &&
             Math.abs(Number(a.z) - Number(b.z)) <= 1e-6;
    }
    if (t === 'color') {
      if (!a || !b) return false;
      return Math.abs(Number(a.r) - Number(b.r)) <= 1e-6 &&
             Math.abs(Number(a.g) - Number(b.g)) <= 1e-6 &&
             Math.abs(Number(a.b) - Number(b.b)) <= 1e-6 &&
             Math.abs(Number(a.a) - Number(b.a)) <= 1e-6;
    }
    return String(a === undefined || a === null ? '' : a) === String(b === undefined || b === null ? '' : b);
  }

  function parseNumeric(raw) {
    if (typeof raw === 'number') return isFinite(raw) ? raw : NaN;
    if (typeof raw === 'string') {
      var trimmed = raw.trim();
      if (!trimmed.length) return NaN;
      var n = Number(trimmed);
      return isFinite(n) ? n : NaN;
    }
    return NaN;
  }

  function validateValue(field, raw, opts) {
    var f = field && field.type ? field : normalizeField(field);
    var t = normalizeType(f.type);
    var shouldClamp = !opts || opts.clamp !== false;

    if (t === 'bool') {
      if (typeof raw === 'boolean') return { ok: true, value: raw, clamped: false, error: null };
      if (raw === 'true' || raw === 1 || raw === '1') return { ok: true, value: true, clamped: false, error: null };
      if (raw === 'false' || raw === 0 || raw === '0') return { ok: true, value: false, clamped: false, error: null };
      return { ok: false, value: false, clamped: false, error: 'Choose on or off.' };
    }

    if (t === 'int') {
      var n = parseNumeric(raw);
      if (!isFinite(n)) return { ok: false, value: 0, clamped: false, error: 'Enter a whole number.' };
      if (Math.floor(n) !== n) {
        if (!shouldClamp) return { ok: false, value: Math.round(n), clamped: false, error: 'Enter a whole number.' };
        n = Math.round(n);
      }
      var clampedInt = false;
      var loI = isFiniteNum(f.min) ? Math.ceil(f.min) : null;
      var hiI = isFiniteNum(f.max) ? Math.floor(f.max) : null;
      if (loI !== null && n < loI) {
        if (!shouldClamp) return { ok: false, value: n, clamped: false, error: 'Value must be at least ' + loI + '.' };
        n = loI; clampedInt = true;
      }
      if (hiI !== null && n > hiI) {
        if (!shouldClamp) return { ok: false, value: n, clamped: false, error: 'Value must be at most ' + hiI + '.' };
        n = hiI; clampedInt = true;
      }
      return { ok: true, value: cleanZero(n), clamped: clampedInt, error: null };
    }

    if (t === 'float') {
      var fn = parseNumeric(raw);
      if (!isFinite(fn)) return { ok: false, value: 0, clamped: false, error: 'Enter a number.' };
      var clampedF = false;
      if (isFiniteNum(f.min) && fn < f.min) {
        if (!shouldClamp) return { ok: false, value: fn, clamped: false, error: 'Value must be at least ' + f.min + '.' };
        fn = f.min; clampedF = true;
      }
      if (isFiniteNum(f.max) && fn > f.max) {
        if (!shouldClamp) return { ok: false, value: fn, clamped: false, error: 'Value must be at most ' + f.max + '.' };
        fn = f.max; clampedF = true;
      }
      return { ok: true, value: cleanZero(fn), clamped: clampedF, error: null };
    }

    if (t === 'enum') {
      if (typeof raw !== 'string') return { ok: false, value: '', clamped: false, error: 'Choose one of the available options.' };
      var options = f.options || [];
      if (options.length) {
        var found = false;
        for (var i = 0; i < options.length; i++) {
          if (options[i].value === raw) { found = true; break; }
        }
        if (!found) return { ok: false, value: raw, clamped: false, error: 'Choose one of the available options.' };
      }
      return { ok: true, value: raw, clamped: false, error: null };
    }

    if (t === 'vec3') {
      if (!raw || typeof raw !== 'object') {
        return { ok: false, value: { x: 0, y: 0, z: 0 }, clamped: false, error: 'Enter X, Y, and Z numbers.' };
      }
      var vx = parseNumeric(raw.x), vy = parseNumeric(raw.y), vz = parseNumeric(raw.z);
      if (!isFinite(vx) || !isFinite(vy) || !isFinite(vz)) {
        return { ok: false, value: { x: 0, y: 0, z: 0 }, clamped: false, error: 'Enter valid X, Y, and Z numbers.' };
      }
      return { ok: true, value: { x: cleanZero(vx), y: cleanZero(vy), z: cleanZero(vz) }, clamped: false, error: null };
    }

    if (t === 'color') {
      if (!raw || typeof raw !== 'object') {
        return { ok: false, value: { r: 1, g: 1, b: 1, a: 1 }, clamped: false, error: 'Enter color values between 0 and 1.' };
      }
      var cr = parseNumeric(raw.r), cg = parseNumeric(raw.g), cb = parseNumeric(raw.b);
      var ca = raw.a === undefined ? 1 : parseNumeric(raw.a);
      if (!isFinite(cr) || !isFinite(cg) || !isFinite(cb) || !isFinite(ca)) {
        return { ok: false, value: { r: 1, g: 1, b: 1, a: 1 }, clamped: false, error: 'Enter color values between 0 and 1.' };
      }
      var clampedC = false;
      var chans = [cr, cg, cb, ca];
      for (var ci = 0; ci < 4; ci++) {
        if (chans[ci] < 0 || chans[ci] > 1) {
          if (!shouldClamp) return { ok: false, value: { r: cr, g: cg, b: cb, a: ca }, clamped: false, error: 'Color values must be between 0 and 1.' };
          chans[ci] = clampNum(chans[ci], 0, 1);
          clampedC = true;
        }
      }
      return {
        ok: true,
        value: { r: cleanZero(chans[0]), g: cleanZero(chans[1]), b: cleanZero(chans[2]), a: cleanZero(chans[3]) },
        clamped: clampedC,
        error: null
      };
    }

    /* string or decl */
    if (raw === null || raw === undefined) return { ok: true, value: '', clamped: false, error: null };
    if (typeof raw === 'object') return { ok: false, value: '', clamped: false, error: 'Enter text.' };
    return { ok: true, value: String(raw), clamped: false, error: null };
  }

  function colorToHex(col) {
    var c = cloneValue('color', col);
    function byteHex(n) {
      var b = Math.max(0, Math.min(255, Math.round(n * 255)));
      var h = b.toString(16);
      return h.length < 2 ? '0' + h : h;
    }
    return '#' + byteHex(c.r) + byteHex(c.g) + byteHex(c.b);
  }

  function hexToRgb(hex) {
    var m = /^#?([0-9a-fA-F]{6})$/.exec(String(hex || '').trim());
    if (!m) return null;
    var n = parseInt(m[1], 16);
    function round3(v) { return Math.round(v * 1000) / 1000; }
    return {
      r: round3(((n >> 16) & 255) / 255),
      g: round3(((n >> 8) & 255) / 255),
      b: round3((n & 255) / 255)
    };
  }

  /* ---- Headless state model (validation, clamping, reset, dirty tracking) ---- */

  function createModel(rawFields, initialValues) {
    var fields = [];
    var byKey = {};
    var base = {};
    var values = {};
    var errors = {};

    function load(nextFields, nextValues, resetBase) {
      fields = [];
      byKey = {};
      var src = Array.isArray(nextFields) ? nextFields : [];
      var vals = nextValues && typeof nextValues === 'object' ? nextValues : {};
      var newBase = resetBase !== false ? {} : base;
      var newValues = {};
      errors = {};
      for (var i = 0; i < src.length; i++) {
        var f = normalizeField(src[i]);
        if (!f.key || byKey[f.key]) continue;
        fields.push(f);
        byKey[f.key] = f;
        var hasVal = Object.prototype.hasOwnProperty.call(vals, f.key) && vals[f.key] !== undefined;
        var seed = hasVal ? vals[f.key] : (src[i].value !== undefined ? src[i].value : f.defaultValue);
        var checked = validateValue(f, seed, { clamp: true });
        var v = checked.ok ? cloneValue(f.type, checked.value) : cloneValue(f.type, f.defaultValue);
        newValues[f.key] = v;
        if (resetBase !== false || !Object.prototype.hasOwnProperty.call(newBase, f.key)) {
          newBase[f.key] = cloneValue(f.type, v);
        }
      }
      base = newBase;
      values = newValues;
    }

    load(rawFields, initialValues, true);

    function getFields() { return fields.slice(); }
    function getField(key) { return byKey[key] || null; }
    function getValue(key) {
      var f = byKey[key];
      return f ? cloneValue(f.type, values[key]) : undefined;
    }
    function getValues() {
      var out = {};
      for (var i = 0; i < fields.length; i++) {
        var f = fields[i];
        out[f.key] = cloneValue(f.type, values[f.key]);
      }
      return out;
    }
    function setValue(key, raw, opts) {
      var f = byKey[key];
      if (!f) return { ok: false, changed: false, value: undefined, clamped: false, error: 'Unknown property.' };
      if (f.readOnly) return { ok: false, changed: false, value: getValue(key), clamped: false, error: 'This property is read-only.' };
      var res = validateValue(f, raw, opts);
      if (!res.ok) {
        errors[key] = res.error;
        return { ok: false, changed: false, value: getValue(key), clamped: false, error: res.error };
      }
      delete errors[key];
      var changed = !valuesEqual(f.type, values[key], res.value);
      values[key] = cloneValue(f.type, res.value);
      return { ok: true, changed: changed, value: cloneValue(f.type, res.value), clamped: res.clamped, error: null };
    }
    function resetField(key) {
      var f = byKey[key];
      if (!f) return { changed: false, value: undefined };
      delete errors[key];
      var changed = !valuesEqual(f.type, values[key], f.defaultValue);
      values[key] = cloneValue(f.type, f.defaultValue);
      return { changed: changed, value: cloneValue(f.type, values[key]) };
    }
    function resetAll() {
      var count = 0;
      errors = {};
      for (var i = 0; i < fields.length; i++) {
        var f = fields[i];
        if (f.readOnly) continue;
        if (!valuesEqual(f.type, values[f.key], f.defaultValue)) {
          values[f.key] = cloneValue(f.type, f.defaultValue);
          count++;
        }
      }
      return count;
    }
    function revert() {
      errors = {};
      for (var i = 0; i < fields.length; i++) {
        var f = fields[i];
        values[f.key] = cloneValue(f.type, base[f.key]);
      }
    }
    function commit() {
      errors = {};
      for (var i = 0; i < fields.length; i++) {
        var f = fields[i];
        base[f.key] = cloneValue(f.type, values[f.key]);
      }
    }
    function isFieldDirty(key) {
      var f = byKey[key];
      return f ? !valuesEqual(f.type, values[key], base[key]) : false;
    }
    function isFieldAtDefault(key) {
      var f = byKey[key];
      return f ? valuesEqual(f.type, values[key], f.defaultValue) : true;
    }
    function getDirtyKeys() {
      var keys = [];
      for (var i = 0; i < fields.length; i++) {
        if (isFieldDirty(fields[i].key)) keys.push(fields[i].key);
      }
      return keys;
    }
    function isDirty() { return getDirtyKeys().length > 0; }
    function getDirtyChanges() {
      var out = {};
      for (var i = 0; i < fields.length; i++) {
        var f = fields[i];
        if (isFieldDirty(f.key)) out[f.key] = cloneValue(f.type, values[f.key]);
      }
      return out;
    }
    function getErrors() {
      var out = {};
      for (var k in errors) if (Object.prototype.hasOwnProperty.call(errors, k)) out[k] = errors[k];
      return out;
    }
    function hasErrors() {
      for (var k in errors) if (Object.prototype.hasOwnProperty.call(errors, k)) return true;
      return false;
    }

    return {
      load: load,
      getFields: getFields,
      getField: getField,
      getValue: getValue,
      getValues: getValues,
      setValue: setValue,
      resetField: resetField,
      resetAll: resetAll,
      revert: revert,
      commit: commit,
      isFieldDirty: isFieldDirty,
      isFieldAtDefault: isFieldAtDefault,
      getDirtyKeys: getDirtyKeys,
      isDirty: isDirty,
      getDirtyChanges: getDirtyChanges,
      getErrors: getErrors,
      hasErrors: hasErrors
    };
  }

  /* ---- Decl sh_props parser and surgical patcher ---- */

  function scanDeclTokens(text) {
    var toks = [];
    var i = 0, n = text.length;
    while (i < n) {
      var c = text.charAt(i);
      if (c === ' ' || c === '\t' || c === '\r' || c === '\n') { i++; continue; }
      if (c === '/' && text.charAt(i + 1) === '/') {
        while (i < n && text.charAt(i) !== '\n') i++;
        continue;
      }
      if (c === '/' && text.charAt(i + 1) === '*') {
        i += 2;
        while (i < n && !(text.charAt(i) === '*' && text.charAt(i + 1) === '/')) i++;
        i = Math.min(n, i + 2);
        continue;
      }
      if (c === '"') {
        var s = i++;
        while (i < n) {
          if (text.charAt(i) === '\\') { i += 2; continue; }
          if (text.charAt(i) === '"') { i++; break; }
          if (text.charAt(i) === '\n') break;
          i++;
        }
        toks.push({ type: 'str', start: s, end: i, text: text.slice(s, i) });
        continue;
      }
      if (/[0-9]/.test(c) || ((c === '-' || c === '.') && /[0-9.]/.test(text.charAt(i + 1)))) {
        var m = /^-?(?:[0-9]+\.?[0-9]*|\.[0-9]+)(?:[eE][-+]?[0-9]+)?/.exec(text.slice(i));
        if (m) {
          toks.push({ type: 'num', start: i, end: i + m[0].length, text: m[0] });
          i += m[0].length;
          continue;
        }
      }
      if (/[A-Za-z_#$]/.test(c)) {
        var s2 = i;
        while (i < n && /[A-Za-z0-9_#$/.]/.test(text.charAt(i))) i++;
        if (text.charAt(i) === '[') {
          var j = i + 1;
          while (j < n && /[0-9]/.test(text.charAt(j))) j++;
          if (j > i + 1 && text.charAt(j) === ']') i = j + 1;
        }
        toks.push({ type: 'ident', start: s2, end: i, text: text.slice(s2, i) });
        continue;
      }
      if ('{}=;(),!'.indexOf(c) !== -1) {
        toks.push({ type: 'punc', start: i, end: i + 1, text: c });
        i++;
        continue;
      }
      i++;
    }
    return toks;
  }

  function decodeDeclString(tokText) {
    if (!tokText || tokText.charAt(0) !== '"') return String(tokText || '');
    var end = tokText.charAt(tokText.length - 1) === '"' && tokText.length >= 2 ? tokText.length - 1 : tokText.length;
    var out = '';
    for (var i = 1; i < end; i++) {
      var c = tokText.charAt(i);
      if (c === '\\' && i + 1 < end) {
        var nx = tokText.charAt(++i);
        if (nx === 'n') out += '\n';
        else if (nx === 'r') out += '\r';
        else if (nx === 't') out += '\t';
        else out += nx;
      } else {
        out += c;
      }
    }
    return out;
  }

  function encodeDeclString(s) {
    var str = String(s === undefined || s === null ? '' : s);
    var out = '"';
    for (var i = 0; i < str.length; i++) {
      var c = str.charAt(i);
      if (c === '\\') out += '\\\\';
      else if (c === '"') out += '\\"';
      else if (c === '\n') out += '\\n';
      else if (c === '\r') out += '\\r';
      else if (c === '\t') out += '\\t';
      else out += c;
    }
    return out + '"';
  }

  function matchTokenBrace(toks, openIdx) {
    var depth = 0;
    for (var i = openIdx; i < toks.length; i++) {
      if (toks[i].text === '{') depth++;
      else if (toks[i].text === '}' && --depth === 0) return i;
    }
    return -1;
  }

  function parseBlockDirectEntries(toks, openIdx, closeIdx) {
    var entries = [];
    var i = openIdx + 1;
    while (i < closeIdx) {
      var kt = toks[i];
      if (!kt) break;
      if (kt.type !== 'ident' && kt.type !== 'str') { i++; continue; }
      var keyName = kt.type === 'str' ? decodeDeclString(kt.text) : kt.text;
      var j = i + 1;
      /* tolerate named wrappers such as `entityDef foo { ... }` */
      if (j + 1 < closeIdx && (toks[j].type === 'ident' || toks[j].type === 'str') && toks[j + 1].text === '{') {
        j++;
      }
      if (j >= closeIdx || (toks[j].text !== '=' && toks[j].text !== '{')) { i++; continue; }
      var hasEq = toks[j].text === '=';
      if (hasEq) j++;
      if (j < closeIdx && toks[j].text === '!') j++;
      if (j >= closeIdx) break;
      if (toks[j].text === '{') {
        var closeB = matchTokenBrace(toks, j);
        if (closeB < 0 || closeB > closeIdx) break;
        var endTokIdx = closeB;
        if (endTokIdx + 1 < closeIdx && toks[endTokIdx + 1].text === ';') endTokIdx++;
        entries.push({
          key: keyName,
          kind: 'block',
          keyTok: kt,
          openIdx: j,
          closeIdx: closeB,
          valStart: toks[j].start,
          valEnd: toks[closeB].end,
          entryStart: kt.start,
          entryEnd: toks[endTokIdx].end,
          hasSemi: endTokIdx !== closeB
        });
        i = endTokIdx + 1;
      } else if (toks[j].text === '(') {
        var items = [];
        var k = j + 1;
        while (k < closeIdx && toks[k].text !== ')') {
          if (toks[k].text !== ',') items.push(toks[k]);
          k++;
        }
        var endP = k < closeIdx ? k : closeIdx - 1;
        var endS = endP;
        if (endS + 1 < closeIdx && toks[endS + 1].text === ';') endS++;
        entries.push({
          key: keyName,
          kind: 'tuple',
          keyTok: kt,
          items: items,
          valStart: toks[j].start,
          valEnd: toks[endP].end,
          entryStart: kt.start,
          entryEnd: toks[endS].end,
          hasSemi: endS !== endP
        });
        i = endS + 1;
      } else {
        var valToks = [];
        var m = j;
        while (m < closeIdx && toks[m].text !== ';' && toks[m].text !== '}') {
          if (toks[m].text === '{') {
            var skip = matchTokenBrace(toks, m);
            if (skip < 0) break;
            m = skip + 1;
            continue;
          }
          valToks.push(toks[m]);
          m++;
        }
        var hasSemi = m < closeIdx && toks[m].text === ';';
        var lastVal = valToks.length ? valToks[valToks.length - 1] : kt;
        entries.push({
          key: keyName,
          kind: valToks.length > 1 ? 'tuple' : 'scalar',
          keyTok: kt,
          items: valToks,
          valTok: valToks[0] || null,
          valStart: valToks.length ? valToks[0].start : kt.end,
          valEnd: lastVal.end,
          entryStart: kt.start,
          entryEnd: hasSemi ? toks[m].end : lastVal.end,
          hasSemi: hasSemi
        });
        i = hasSemi ? m + 1 : m;
      }
    }
    return entries;
  }

  function findEditBlockInTokens(toks) {
    function search(openIdx, closeIdx) {
      var entries = parseBlockDirectEntries(toks, openIdx, closeIdx);
      for (var i = 0; i < entries.length; i++) {
        var e = entries[i];
        if (e.kind !== 'block') continue;
        if (e.key === 'edit') return e;
        if (e.key === 'entity' || e.key === 'entityDef' || e.key === 'state') {
          var hit = search(e.openIdx, e.closeIdx);
          if (hit) return hit;
        }
      }
      /* also check anonymous outer { ... } wrapper */
      for (var j = openIdx + 1; j < closeIdx; j++) {
        if (toks[j].text === '{' && (j === openIdx + 1 || (toks[j - 1].text !== '=' && toks[j - 1].type !== 'ident' && toks[j - 1].type !== 'str'))) {
          var cb = matchTokenBrace(toks, j);
          if (cb > j) {
            var nested = search(j, cb);
            if (nested) return nested;
            j = cb;
          }
        }
      }
      return null;
    }
    return search(-1, toks.length);
  }

  function findEditBlock(text) {
    var toks = scanDeclTokens(text || '');
    var e = findEditBlockInTokens(toks);
    if (!e) return null;
    return {
      keyStart: e.entryStart,
      open: toks[e.openIdx].start,
      close: toks[e.closeIdx].start,
      end: e.entryEnd
    };
  }

  function findShPropsBlock(text) {
    var toks = scanDeclTokens(text || '');
    var edit = findEditBlockInTokens(toks);
    if (!edit) return null;
    var children = parseBlockDirectEntries(toks, edit.openIdx, edit.closeIdx);
    for (var i = 0; i < children.length; i++) {
      if (children[i].key === 'sh_props' && children[i].kind === 'block') {
        var b = children[i];
        return {
          keyStart: b.entryStart,
          open: toks[b.openIdx].start,
          close: toks[b.closeIdx].start,
          end: b.entryEnd
        };
      }
    }
    return null;
  }

  function inferEntryValue(toks, entry) {
    if (entry.kind === 'block') {
      var sub = parseBlockDirectEntries(toks, entry.openIdx, entry.closeIdx);
      var map = {};
      for (var i = 0; i < sub.length; i++) {
        if (sub[i].kind === 'scalar' && sub[i].valTok && sub[i].valTok.type === 'num') {
          map[sub[i].key] = Number(sub[i].valTok.text);
        }
      }
      if ('r' in map && 'g' in map && 'b' in map) {
        return {
          type: 'color',
          value: {
            r: clampNum(map.r, 0, 1),
            g: clampNum(map.g, 0, 1),
            b: clampNum(map.b, 0, 1),
            a: 'a' in map ? clampNum(map.a, 0, 1) : 1
          }
        };
      }
      if ('x' in map && 'y' in map && 'z' in map) {
        return {
          type: 'vec3',
          value: { x: cleanZero(map.x), y: cleanZero(map.y), z: cleanZero(map.z) }
        };
      }
      return null;
    }
    if (entry.kind === 'tuple') {
      var nums = [];
      for (var ti = 0; ti < entry.items.length; ti++) {
        if (entry.items[ti].type === 'num') nums.push(Number(entry.items[ti].text));
      }
      if (nums.length === 3) {
        return { type: 'vec3', value: { x: cleanZero(nums[0]), y: cleanZero(nums[1]), z: cleanZero(nums[2]) } };
      }
      if (nums.length === 4) {
        return {
          type: 'color',
          value: {
            r: clampNum(nums[0], 0, 1),
            g: clampNum(nums[1], 0, 1),
            b: clampNum(nums[2], 0, 1),
            a: clampNum(nums[3], 0, 1)
          }
        };
      }
      return null;
    }
    var tk = entry.valTok;
    if (!tk) return null;
    if (tk.type === 'ident' && (tk.text === 'true' || tk.text === 'false')) {
      return { type: 'bool', value: tk.text === 'true' };
    }
    if (tk.type === 'num') {
      var isFloat = tk.text.indexOf('.') !== -1 || tk.text.indexOf('e') !== -1 || tk.text.indexOf('E') !== -1;
      var numVal = Number(tk.text);
      return { type: isFloat ? 'float' : 'int', value: cleanZero(numVal) };
    }
    if (tk.type === 'str') {
      return { type: 'string', value: decodeDeclString(tk.text) };
    }
    if (tk.type === 'ident') {
      return { type: 'string', value: tk.text };
    }
    return null;
  }

  function parseShPropsEntries(text) {
    var toks = scanDeclTokens(text || '');
    var edit = findEditBlockInTokens(toks);
    if (!edit) return { hasBlock: false, values: {}, inferredFields: [], order: [] };
    var children = parseBlockDirectEntries(toks, edit.openIdx, edit.closeIdx);
    var sh = null;
    for (var i = 0; i < children.length; i++) {
      if (children[i].key === 'sh_props' && children[i].kind === 'block') { sh = children[i]; break; }
    }
    if (!sh) return { hasBlock: false, values: {}, inferredFields: [], order: [] };
    var props = parseBlockDirectEntries(toks, sh.openIdx, sh.closeIdx);
    var values = {}, inferredFields = [], order = [];
    for (var j = 0; j < props.length; j++) {
      var inf = inferEntryValue(toks, props[j]);
      if (!inf) continue;
      var key = props[j].key;
      values[key] = inf.value;
      if (order.indexOf(key) === -1) {
        order.push(key);
        inferredFields.push(normalizeField({
          key: key,
          label: humanizeKey(key),
          type: inf.type,
          defaultValue: inf.value
        }));
      }
    }
    return { hasBlock: true, values: values, inferredFields: inferredFields, order: order };
  }

  function extractShProps(text, schemaFields) {
    var parsed = parseShPropsEntries(text);
    var schema = Array.isArray(schemaFields) && schemaFields.length ? schemaFields : null;
    if (!parsed.hasBlock && !schema) {
      return { active: false, hasBlock: false, fields: [], values: {} };
    }
    var fields = [];
    var values = {};
    var seen = {};
    if (schema) {
      for (var i = 0; i < schema.length; i++) {
        var f = normalizeField(schema[i]);
        if (!f.key || seen[f.key]) continue;
        seen[f.key] = true;
        fields.push(f);
        if (Object.prototype.hasOwnProperty.call(parsed.values, f.key)) {
          var checked = validateValue(f, parsed.values[f.key], { clamp: true });
          values[f.key] = checked.ok ? checked.value : cloneValue(f.type, f.defaultValue);
        } else {
          values[f.key] = cloneValue(f.type, f.defaultValue);
        }
      }
    }
    for (var j = 0; j < parsed.inferredFields.length; j++) {
      var inf = parsed.inferredFields[j];
      if (seen[inf.key]) continue;
      seen[inf.key] = true;
      fields.push(inf);
      values[inf.key] = cloneValue(inf.type, parsed.values[inf.key]);
    }
    return { active: fields.length > 0, hasBlock: parsed.hasBlock, fields: fields, values: values };
  }

  function formatNumber(n, forceInt) {
    if (!isFinite(n)) return '0';
    var v = forceInt ? Math.round(n) : n;
    if (v === 0) v = 0;
    return String(v);
  }

  function formatDeclValue(value, field, indent) {
    var t = normalizeType(field && field.type ? field.type : typeof value);
    var ind = typeof indent === 'string' ? indent : '\t\t';
    var unit = ind.indexOf('\t') >= 0 || !ind.length ? '\t' : '    ';
    var inner = ind + unit;
    if (t === 'bool') return value ? 'true;' : 'false;';
    if (t === 'int') return formatNumber(Number(value), true) + ';';
    if (t === 'float') return formatNumber(Number(value), false) + ';';
    if (t === 'vec3') {
      var v = cloneValue('vec3', value);
      return '{\n' +
        inner + 'x = ' + formatNumber(v.x, false) + ';\n' +
        inner + 'y = ' + formatNumber(v.y, false) + ';\n' +
        inner + 'z = ' + formatNumber(v.z, false) + ';\n' +
        ind + '}';
    }
    if (t === 'color') {
      var c = cloneValue('color', value);
      return '{\n' +
        inner + 'r = ' + formatNumber(c.r, false) + ';\n' +
        inner + 'g = ' + formatNumber(c.g, false) + ';\n' +
        inner + 'b = ' + formatNumber(c.b, false) + ';\n' +
        inner + 'a = ' + formatNumber(c.a, false) + ';\n' +
        ind + '}';
    }
    return encodeDeclString(value) + ';';
  }

  function lineIndentAt(text, pos) {
    var ls = text.lastIndexOf('\n', pos - 1) + 1;
    var m = /^[ \t]*/.exec(text.slice(ls, pos));
    return m ? m[0] : '';
  }

  function detectChildIndent(text, blockOpen, blockClose, entries) {
    if (entries && entries.length) return lineIndentAt(text, entries[0].entryStart);
    var base = lineIndentAt(text, blockOpen);
    var step = base.indexOf('\t') >= 0 || !base.length ? '\t' : '    ';
    return base + step;
  }

  function updateShPropKey(declText, key, value, field) {
    var text = typeof declText === 'string' ? declText : '';
    var toks = scanDeclTokens(text);
    var edit = findEditBlockInTokens(toks);
    if (!edit) {
      var formatted0 = formatDeclValue(value, field, '\t\t');
      var created = 'edit = {\n\tsh_props = {\n\t\t' + key + ' = ' + formatted0 + '\n\t}\n}';
      return text.trim().length ? (text.replace(/\s*$/, '\n') + created) : created;
    }
    var editChildren = parseBlockDirectEntries(toks, edit.openIdx, edit.closeIdx);
    var sh = null;
    for (var i = 0; i < editChildren.length; i++) {
      if (editChildren[i].key === 'sh_props' && editChildren[i].kind === 'block') { sh = editChildren[i]; break; }
    }
    if (!sh) {
      var editOpenPos = toks[edit.openIdx].start;
      var editClosePos = toks[edit.closeIdx].start;
      var shIndent = detectChildIndent(text, editOpenPos, editClosePos, editChildren);
      var step = shIndent.indexOf('\t') >= 0 || !shIndent.length ? '\t' : '    ';
      var propIndent = shIndent + step;
      var body = shIndent + 'sh_props = {\n' +
        propIndent + key + ' = ' + formatDeclValue(value, field, propIndent) + '\n' +
        shIndent + '}\n';
      var insertPos = text.lastIndexOf('\n', editClosePos) + 1;
      if (insertPos <= editOpenPos) {
        return text.slice(0, editClosePos) + '\n' + body + lineIndentAt(text, editOpenPos) + text.slice(editClosePos);
      }
      return text.slice(0, insertPos) + body + text.slice(insertPos);
    }

    var shOpenPos = toks[sh.openIdx].start;
    var shClosePos = toks[sh.closeIdx].start;
    var shEntries = parseBlockDirectEntries(toks, sh.openIdx, sh.closeIdx);
    for (var j = 0; j < shEntries.length; j++) {
      if (shEntries[j].key === key) {
        var existing = shEntries[j];
        var entryInd = lineIndentAt(text, existing.entryStart);
        var nextText = key + ' = ' + formatDeclValue(value, field, entryInd);
        return text.slice(0, existing.entryStart) + nextText + text.slice(existing.entryEnd);
      }
    }

    var childInd = detectChildIndent(text, shOpenPos, shClosePos, shEntries);
    var line = childInd + key + ' = ' + formatDeclValue(value, field, childInd) + '\n';
    var closeLineStart = text.lastIndexOf('\n', shClosePos) + 1;
    if (closeLineStart <= shOpenPos) {
      var closeInd = lineIndentAt(text, sh.entryStart);
      return text.slice(0, shClosePos) + '\n' + line + closeInd + text.slice(shClosePos);
    }
    return text.slice(0, closeLineStart) + line + text.slice(closeLineStart);
  }

  function patchShProps(declText, valuesMap, fields) {
    var text = typeof declText === 'string' ? declText : '';
    var map = valuesMap && typeof valuesMap === 'object' ? valuesMap : {};
    var byKey = {};
    var order = [];
    if (Array.isArray(fields)) {
      for (var i = 0; i < fields.length; i++) {
        var nf = normalizeField(fields[i]);
        if (nf.key && !byKey[nf.key]) {
          byKey[nf.key] = nf;
          if (Object.prototype.hasOwnProperty.call(map, nf.key)) order.push(nf.key);
        }
      }
    }
    for (var k in map) {
      if (Object.prototype.hasOwnProperty.call(map, k) && order.indexOf(k) === -1) order.push(k);
    }
    for (var oi = 0; oi < order.length; oi++) {
      var pk = order[oi];
      text = updateShPropKey(text, pk, map[pk], byKey[pk] || null);
    }
    return text;
  }

  /* ---- Reusable DOM Inspector Component ---- */

  function mount(container, opts) {
    var options = opts || {};
    var doc = options.document || (container && container.ownerDocument) || (typeof document !== 'undefined' ? document : null);
    var model = createModel(options.fields || [], options.values || {});
    var onChange = typeof options.onChange === 'function' ? options.onChange : null;
    var onDirtyChange = typeof options.onDirtyChange === 'function' ? options.onDirtyChange : null;
    var onErrorChange = typeof options.onErrorChange === 'function' ? options.onErrorChange : null;
    var onStateChange = typeof options.onStateChange === 'function' ? options.onStateChange : null;
    var emptyText = typeof options.emptyText === 'string' ? options.emptyText : 'No properties to edit.';
    var showGroups = options.showGroups !== false;
    var showReset = options.showReset !== false;
    var layout = options.layout === 'settings' ? 'settings' : 'stacked';
    var rowsByKey = {};
    var lastDirty = model.isDirty();
    var lastHasErrors = model.hasErrors();

    function notifyState() {
      var nowDirty = model.isDirty();
      var nowErr = model.hasErrors();
      var dirtyChanged = nowDirty !== lastDirty;
      var errChanged = nowErr !== lastHasErrors;
      if (dirtyChanged) {
        lastDirty = nowDirty;
        if (onDirtyChange) onDirtyChange(nowDirty, model);
      }
      if (errChanged) {
        lastHasErrors = nowErr;
        if (onErrorChange) onErrorChange(nowErr, model);
      }
      if ((dirtyChanged || errChanged) && onStateChange) {
        onStateChange({ dirty: nowDirty, hasErrors: nowErr }, model);
      }
    }

    function refreshRowMeta(key) {
      var r = rowsByKey[key];
      if (!r) return;
      var dirty = model.isFieldDirty(key);
      var atDef = model.isFieldAtDefault(key);
      var err = model.getErrors()[key] || '';
      if (r.row && r.row.classList) {
        r.row.classList.toggle('ti-dirty', dirty);
        r.row.classList.toggle('ti-invalid', !!err);
      }
      if (r.resetBtn) r.resetBtn.disabled = atDef || !!r.field.readOnly;
      if (r.errEl) {
        r.errEl.textContent = err;
        r.errEl.style.display = err ? '' : 'none';
      }
    }

    function applyControlValue(key) {
      var r = rowsByKey[key];
      if (!r || !r.sync) return;
      r.sync(model.getValue(key));
      refreshRowMeta(key);
    }

    function commitEdit(key, raw, validateOpts) {
      var res = model.setValue(key, raw, validateOpts);
      refreshRowMeta(key);
      if (res.ok) {
        if (res.clamped && rowsByKey[key] && rowsByKey[key].sync) rowsByKey[key].sync(res.value);
        if (res.changed && onChange) onChange(key, res.value, model);
      }
      notifyState();
      return res;
    }

    function makeEl(tag, cls, text) {
      var el = doc.createElement(tag);
      if (cls) el.className = cls;
      if (text !== undefined) el.textContent = text;
      return el;
    }

    function buildControl(field, value) {
      var key = field.key;
      var t = field.type;
      var wrap = makeEl('div', 'ti-control ti-type-' + t);
      var sync = null;

      if (t === 'bool') {
        var lbl = makeEl('label', 'ti-toggle');
        var chk = makeEl('input', 'ti-toggle-input');
        chk.type = 'checkbox';
        chk.checked = !!value;
        chk.disabled = !!field.readOnly;
        chk.setAttribute('aria-label', field.label);
        var track = makeEl('span', 'ti-toggle-track');
        var stateText = layout === 'settings' ? null : makeEl('span', 'ti-toggle-text', value ? 'On' : 'Off');
        chk.addEventListener('change', function () {
          if (stateText) stateText.textContent = chk.checked ? 'On' : 'Off';
          commitEdit(key, chk.checked);
        });
        lbl.appendChild(chk);
        lbl.appendChild(track);
        if (stateText) lbl.appendChild(stateText);
        wrap.appendChild(lbl);
        sync = function (v) {
          chk.checked = !!v;
          if (stateText) stateText.textContent = chk.checked ? 'On' : 'Off';
        };
      } else if (t === 'int' || t === 'float') {
        var hasRange = field.min !== null && field.max !== null;
        var slider = null;
        if (hasRange) {
          slider = makeEl('input', 'ti-slider');
          slider.type = 'range';
          slider.min = String(field.min);
          slider.max = String(field.max);
          slider.step = field.step !== null ? String(field.step) : (t === 'int' ? '1' : '0.01');
          slider.value = String(value);
          slider.disabled = !!field.readOnly;
          slider.setAttribute('aria-label', field.label + ' slider');
          wrap.appendChild(slider);
        }
        var num = makeEl('input', 'ti-num');
        num.type = 'number';
        if (field.min !== null) num.min = String(field.min);
        if (field.max !== null) num.max = String(field.max);
        num.step = field.step !== null ? String(field.step) : (t === 'int' ? '1' : 'any');
        num.value = String(value);
        num.disabled = !!field.readOnly;
        num.setAttribute('aria-label', field.label);
        if (slider) {
          slider.addEventListener('input', function () {
            num.value = slider.value;
            commitEdit(key, slider.value, { clamp: true });
          });
        }
        num.addEventListener('input', function () {
          var res = commitEdit(key, num.value, { clamp: false });
          if (res.ok && slider) slider.value = String(res.value);
        });
        num.addEventListener('change', function () {
          var res = commitEdit(key, num.value, { clamp: true });
          if (res.ok) {
            num.value = String(res.value);
            if (slider) slider.value = String(res.value);
          }
        });
        wrap.appendChild(num);
        sync = function (v) {
          num.value = String(v);
          if (slider) slider.value = String(v);
        };
      } else if (t === 'enum') {
        if (layout === 'settings' && field.options.length === 2) {
          var seg = makeEl('div', 'ti-segmented');
          seg.setAttribute('role', 'group');
          seg.setAttribute('aria-label', field.label);
          var segBtns = [];
          function syncSeg(v) {
            var sv = String(v);
            for (var si = 0; si < segBtns.length; si++) {
              var on = segBtns[si].val === sv;
              if (segBtns[si].btn.classList) segBtns[si].btn.classList.toggle('active', on);
              segBtns[si].btn.setAttribute('aria-pressed', on ? 'true' : 'false');
            }
          }
          for (var si = 0; si < field.options.length; si++) {
            (function (opt) {
              var btn = makeEl('button', 'ti-seg-btn', opt.label);
              btn.type = 'button';
              btn.disabled = !!field.readOnly;
              btn.addEventListener('click', function () {
                if (field.readOnly) return;
                commitEdit(key, opt.value);
                syncSeg(model.getValue(key));
              });
              seg.appendChild(btn);
              segBtns.push({ val: opt.value, btn: btn });
            }(field.options[si]));
          }
          syncSeg(value);
          wrap.appendChild(seg);
          sync = syncSeg;
        } else {
          var sel = makeEl('select', 'ti-select');
          sel.disabled = !!field.readOnly;
          sel.setAttribute('aria-label', field.label);
          for (var oi = 0; oi < field.options.length; oi++) {
            var opt = doc.createElement('option');
            opt.value = field.options[oi].value;
            opt.textContent = field.options[oi].label;
            sel.appendChild(opt);
          }
          sel.value = String(value);
          sel.addEventListener('change', function () {
            commitEdit(key, sel.value);
          });
          wrap.appendChild(sel);
          sync = function (v) { sel.value = String(v); };
        }
      } else if (t === 'vec3') {
        var axes = ['x', 'y', 'z'];
        var axisInputs = {};
        var grid = makeEl('div', 'ti-vec3');
        function readVec() {
          return { x: axisInputs.x.value, y: axisInputs.y.value, z: axisInputs.z.value };
        }
        axes.forEach(function (axis) {
          var cell = makeEl('label', 'ti-axis');
          cell.appendChild(makeEl('span', 'ti-axis-lbl', axis.toUpperCase()));
          var inp = makeEl('input', 'ti-num ti-axis-num');
          inp.type = 'number';
          inp.step = 'any';
          inp.value = String(value[axis]);
          inp.disabled = !!field.readOnly;
          inp.setAttribute('aria-label', field.label + ' ' + axis.toUpperCase());
          inp.addEventListener('input', function () { commitEdit(key, readVec(), { clamp: false }); });
          inp.addEventListener('change', function () {
            var res = commitEdit(key, readVec(), { clamp: true });
            if (res.ok) inp.value = String(res.value[axis]);
          });
          inp.addEventListener('paste', function (e) {
            if (field.readOnly) return;
            var clip = (e.clipboardData && e.clipboardData.getData) ? e.clipboardData.getData('text/plain') : '';
            var parseFn = (typeof window !== 'undefined' && typeof window.parseVec3Text === 'function') ? window.parseVec3Text : null;
            var parsed = parseFn ? parseFn(clip) : null;
            if (!parsed) return;
            e.preventDefault();
            axisInputs.x.value = String(parsed.x);
            axisInputs.y.value = String(parsed.y);
            axisInputs.z.value = String(parsed.z);
            var res = commitEdit(key, readVec(), { clamp: true });
            if (res.ok) axes.forEach(function (ax) { axisInputs[ax].value = String(res.value[ax]); });
          });
          axisInputs[axis] = inp;
          cell.appendChild(inp);
          grid.appendChild(cell);
        });
        wrap.appendChild(grid);
        sync = function (v) {
          axes.forEach(function (axis) { axisInputs[axis].value = String(v[axis]); });
        };
      } else if (t === 'color') {
        var swatch = makeEl('input', 'ti-color-swatch');
        swatch.type = 'color';
        swatch.value = colorToHex(value);
        swatch.disabled = !!field.readOnly;
        swatch.setAttribute('aria-label', field.label + ' color');
        var chans = ['r', 'g', 'b', 'a'];
        var chInputs = {};
        var rgba = makeEl('div', 'ti-rgba');
        function readColor() {
          return { r: chInputs.r.value, g: chInputs.g.value, b: chInputs.b.value, a: chInputs.a.value };
        }
        swatch.addEventListener('input', function () {
          var rgb = hexToRgb(swatch.value);
          if (!rgb) return;
          var cur = model.getValue(key);
          var next = { r: rgb.r, g: rgb.g, b: rgb.b, a: cur ? cur.a : 1 };
          var res = commitEdit(key, next, { clamp: true });
          if (res.ok) {
            chInputs.r.value = String(res.value.r);
            chInputs.g.value = String(res.value.g);
            chInputs.b.value = String(res.value.b);
          }
        });
        wrap.appendChild(swatch);
        chans.forEach(function (ch) {
          var cell = makeEl('label', 'ti-axis');
          cell.appendChild(makeEl('span', 'ti-axis-lbl', ch.toUpperCase()));
          var inp = makeEl('input', 'ti-num ti-axis-num');
          inp.type = 'number';
          inp.min = '0';
          inp.max = '1';
          inp.step = '0.01';
          inp.value = String(value[ch]);
          inp.disabled = !!field.readOnly;
          inp.setAttribute('aria-label', field.label + ' ' + ch.toUpperCase());
          inp.addEventListener('input', function () {
            var res = commitEdit(key, readColor(), { clamp: false });
            if (res.ok) swatch.value = colorToHex(res.value);
          });
          inp.addEventListener('change', function () {
            var res = commitEdit(key, readColor(), { clamp: true });
            if (res.ok) {
              chans.forEach(function (c2) { chInputs[c2].value = String(res.value[c2]); });
              swatch.value = colorToHex(res.value);
            }
          });
          chInputs[ch] = inp;
          cell.appendChild(inp);
          rgba.appendChild(cell);
        });
        wrap.appendChild(rgba);
        sync = function (v) {
          swatch.value = colorToHex(v);
          chans.forEach(function (ch) { chInputs[ch].value = String(v[ch]); });
        };
      } else {
        /* string or decl */
        var txt = makeEl('input', t === 'decl' ? 'ti-text ti-decl' : 'ti-text');
        txt.type = 'text';
        txt.value = String(value);
        txt.disabled = !!field.readOnly;
        txt.placeholder = t === 'decl'
          ? 'Asset path...'
          : 'Enter text...';
        txt.setAttribute('aria-label', field.label);
        txt.addEventListener('input', function () { commitEdit(key, txt.value); });
        wrap.appendChild(txt);
        if (t === 'decl' && field.assetKind) {
          wrap.appendChild(makeEl('span', 'ti-kind-badge', field.assetKind));
        }
        sync = function (v) {
          if (txt.value !== String(v)) txt.value = String(v);
        };
      }

      return { wrap: wrap, sync: sync };
    }

    function render() {
      if (!container || !doc) return;
      container.innerHTML = '';
      rowsByKey = {};
      var fields = model.getFields();
      if (!fields.length) {
        container.appendChild(makeEl('div', 'ti-empty', emptyText));
        return;
      }
      var list = makeEl('div', layout === 'settings' ? 'ti-list ti-layout-settings' : 'ti-list');
      var lastGroup = null;
      var currentCard = null;
      for (var i = 0; i < fields.length; i++) {
        var f = fields[i];
        var grpName = (showGroups && f.group) ? f.group : '';
        if (layout === 'settings') {
          if (!currentCard || grpName !== lastGroup) {
            lastGroup = grpName;
            var section = makeEl('div', 'ti-group-section');
            if (grpName) section.appendChild(makeEl('div', 'ti-group-head', grpName));
            currentCard = makeEl('div', 'ti-group-card');
            section.appendChild(currentCard);
            list.appendChild(section);
          }
        } else if (showGroups && f.group && f.group !== lastGroup) {
          lastGroup = f.group;
          list.appendChild(makeEl('div', 'ti-group-head', f.group));
        }
        var row = makeEl('div', 'ti-row');
        row.setAttribute('data-ti-key', f.key);
        row.setAttribute('data-ti-type', f.type);
        if (f.readOnly && row.classList) row.classList.add('ti-readonly');

        var resetBtn = null;
        if (showReset) {
          resetBtn = makeEl('button', 'btn ti-reset-btn', 'Reset');
          resetBtn.type = 'button';
          resetBtn.title = 'Reset to default';
          resetBtn.setAttribute('aria-label', 'Reset ' + f.label + ' to default');
          (function (fieldKey) {
            resetBtn.addEventListener('click', function () {
              var res = model.resetField(fieldKey);
              applyControlValue(fieldKey);
              if (res.changed && onChange) onChange(fieldKey, res.value, model);
              notifyState();
            });
          }(f.key));
        }

        var ctrl = buildControl(f, model.getValue(f.key));
        var errEl = makeEl('div', 'ti-error');
        errEl.setAttribute('role', 'alert');
        errEl.style.display = 'none';

        if (layout === 'settings') {
          var main = makeEl('div', 'ti-row-main');
          var copy = makeEl('div', 'ti-row-copy');
          var labelWrap = makeEl('div', 'ti-label-wrap');
          var labelEl = makeEl('span', 'ti-label', f.label);
          if (f.description) labelEl.title = f.description;
          labelWrap.appendChild(labelEl);
          var dot = makeEl('span', 'ti-dirty-dot');
          dot.setAttribute('aria-hidden', 'true');
          labelWrap.appendChild(dot);
          copy.appendChild(labelWrap);
          if (f.description) copy.appendChild(makeEl('div', 'ti-desc', f.description));
          main.appendChild(copy);
          if (resetBtn) ctrl.wrap.appendChild(resetBtn);
          main.appendChild(ctrl.wrap);
          row.appendChild(main);
          row.appendChild(errEl);
          currentCard.appendChild(row);
        } else {
          var head = makeEl('div', 'ti-row-head');
          var labelWrap2 = makeEl('div', 'ti-label-wrap');
          var dot2 = makeEl('span', 'ti-dirty-dot');
          dot2.setAttribute('aria-hidden', 'true');
          labelWrap2.appendChild(dot2);
          var labelEl2 = makeEl('span', 'ti-label', f.label);
          if (f.description) labelEl2.title = f.description;
          labelWrap2.appendChild(labelEl2);
          head.appendChild(labelWrap2);
          if (resetBtn) head.appendChild(resetBtn);
          row.appendChild(head);
          if (f.description) row.appendChild(makeEl('div', 'ti-desc', f.description));
          row.appendChild(ctrl.wrap);
          row.appendChild(errEl);
          list.appendChild(row);
        }
        rowsByKey[f.key] = { field: f, row: row, resetBtn: resetBtn, errEl: errEl, sync: ctrl.sync };
        refreshRowMeta(f.key);
      }
      container.appendChild(list);
    }

    function setState(nextFields, nextValues, resetBase) {
      model.load(nextFields, nextValues, resetBase);
      render();
      notifyState();
    }

    function syncValues(nextValues) {
      if (!nextValues || typeof nextValues !== 'object') return;
      var fields = model.getFields();
      for (var i = 0; i < fields.length; i++) {
        var f = fields[i];
        if (!Object.prototype.hasOwnProperty.call(nextValues, f.key)) continue;
        model.setValue(f.key, nextValues[f.key], { clamp: true });
        applyControlValue(f.key);
      }
      notifyState();
    }

    function refreshAll() {
      var fields = model.getFields();
      for (var i = 0; i < fields.length; i++) applyControlValue(fields[i].key);
      notifyState();
    }

    function destroy() {
      if (container) container.innerHTML = '';
      rowsByKey = {};
    }

    render();

    return {
      getModel: function () { return model; },
      setState: setState,
      syncValues: syncValues,
      refreshAll: refreshAll,
      render: render,
      destroy: destroy
    };
  }

  return {
    // Until the backend supplies installed skins, keep an existing key
    // selectable even if its mod has been removed.
    playerHudSchema: function (text, schema) {
      var saved = parseShPropsEntries(text || '').values;
      var fields = schema ? schema.properties : [
        {key: 'sh_player_hud', label: 'HUD Theme', type: 'enum', defaultValue: 'default'},
        {key: 'sh_player_crosshair', label: 'Crosshair', type: 'enum', defaultValue: 'default'},
        {key: 'sh_player_font', label: 'HUD Font', type: 'enum', defaultValue: 'default'},
        {key: 'sh_apply_on_spawn', label: 'Apply On Spawn', type: 'bool', defaultValue: false}
      ];
      return {label: 'Player HUD', properties: fields.map(function (field) {
        if (field.type !== 'enum') return field;
        var options = field.options || [{value: 'default', label: 'Default'}];
        var key = saved[field.key];
        if (typeof key === 'string' && key && !options.some(function (o) { return o.value === key; }))
          options = options.concat([{value: key, label: key + (schema ? ' (unavailable)' : '')}]);
        return Object.assign({}, field, {options: options});
      })};
    },
    playerSkinSchema: function (text, schema) {
      var fields = schema ? schema.properties : [
        { key: 'sh_player_skin', type: 'enum', label: 'Skin', defaultValue: 'default', options: [
          {value: 'default', label: 'Default Armor'}, {value: 'bare_hands', label: 'Bare Hands'},
          {value: 'praetor', label: 'Praetor Suit'}
        ] },
        { key: 'sh_apply_on_spawn', type: 'bool', label: 'Apply On Spawn', defaultValue: false }
      ];
      var saved = parseShPropsEntries(text || '').values.sh_player_skin;
      if (typeof saved === 'string' && /^mods\/[a-z0-9_-]+\/player_skins\/[a-z0-9_-]+$/.test(saved) &&
          !fields[0].options.some(function (o) { return o.value === saved; })) {
        fields = fields.slice();
        fields[0] = Object.assign({}, fields[0], {
          options: fields[0].options.concat([{ value: saved, label: saved + ' (unavailable)' }])
        });
      }
      return { label: 'Player Skin', properties: fields };
    },
    normalizeType: normalizeType,
    normalizeField: normalizeField,
    defaultForField: defaultForField,
    cloneValue: cloneValue,
    valuesEqual: valuesEqual,
    validateValue: validateValue,
    colorToHex: colorToHex,
    hexToRgb: hexToRgb,
    createModel: createModel,
    mount: mount,
    declProps: {
      findEditBlock: findEditBlock,
      findShPropsBlock: findShPropsBlock,
      parseShPropsEntries: parseShPropsEntries,
      extractShProps: extractShProps,
      formatDeclValue: formatDeclValue,
      updateShPropKey: updateShPropKey,
      patchShProps: patchShProps
    }
  };
}());
if (typeof module !== 'undefined' && module.exports) module.exports = SnapmapTypedInspector;
