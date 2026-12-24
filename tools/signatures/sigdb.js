// sigdb.js -- the engine signature tables, src/sdk/sigs/**/*.json, read and checked. One JSON file per script module
// (src/sdk/sigs/<module>.json) and one per product feature (src/sdk/sigs/backend/<feature>.json); every entry names
// one engine function of build 13954591 by a masked byte pattern and its RVA in each executable. The generator
// (gen_signatures.js) and the script API generator's `needs` check (G9) read the tables through this module.
//
//   const sigdb = require('./sigdb');
//   const db = sigdb.load(root);        // throws sigdb.SigError with a plain message on a bad table
//   db.byName.get('HandsCanZoom')       // { name, file, pattern, bytes, mask, rva_vk, rva_gl, doc, detours, checks }
//   sigdb.hasBothRenderers(entry)       // G9: a `needs` signature records an RVA in both executables
'use strict';
const fs = require('fs');
const path = require('path');

const SIG_DIR = path.join('src', 'sdk', 'sigs');
const PATTERN_MAX = 256;               // SIG_MAX_PATTERN in src/backend/signatures.c
const NAME = /^[A-Za-z][A-Za-z0-9_]*$/;
const HEX = /^0x[0-9A-F]+$/;
const ENTRY_KEYS = ['name', 'doc', 'pattern', 'rva_vk', 'rva_gl', 'detours', 'checks'];
const DETOUR_KEYS = ['in', 'steal', 'at', 'call_at', 'replay', 'relocates', 'stub_ret', 'decoded'];
const CHECK_KEYS = ['call_at', 'lea_at', 'target', 'string', 'callee_loads'];

class SigError extends Error {}
const fail = (where, what) => { throw new SigError(`${where}: ${what}`); };

function readJson(file, rel) {
  const text = fs.readFileSync(file, 'utf8').replace(/\r\n/g, '\n');
  if (!/^[\x09\x0a\x0d\x20-\x7e]*$/.test(text)) fail(rel, 'holds a character outside ASCII');
  try { return { json: JSON.parse(text), text }; } catch (e) { return fail(rel, `is not valid JSON (${e.message})`); }
}

// Every table file under src/sdk/sigs, as paths relative to that directory with forward slashes, sorted.
function listFiles(root) {
  const base = path.join(root, SIG_DIR);
  const out = [];
  const walk = (dir) => {
    if (!fs.existsSync(dir)) return;
    for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
      const p = path.join(dir, e.name);
      if (e.isDirectory()) walk(p);
      else if (e.name.endsWith('.json')) out.push(path.relative(base, p).split(path.sep).join('/'));
    }
  };
  walk(base);
  return out.sort();
}

// "48 8B ?? ..." (a string or an array of strings, joined with a space) into bytes and a mask.
function parsePattern(pattern, where) {
  const text = Array.isArray(pattern) ? pattern.join(' ') : pattern;
  if (typeof text !== 'string' || !text.trim()) fail(where, 'needs a "pattern" of hex bytes and ?? wildcards');
  const bytes = [], mask = [];
  for (const tok of text.trim().split(/\s+/)) {
    if (tok === '?' || tok === '??') { bytes.push(0); mask.push(0); continue; }
    if (!/^[0-9A-Fa-f]{2}$/.test(tok)) fail(where, `pattern token "${tok}" is neither a hex byte nor ??`);
    bytes.push(parseInt(tok, 16)); mask.push(1);
  }
  if (bytes.length > PATTERN_MAX) fail(where, `pattern is ${bytes.length} bytes; the resolver takes at most ${PATTERN_MAX}`);
  if (!mask[0]) fail(where, 'pattern starts with a wildcard; start it at the first fixed byte and move the RVAs');
  return { bytes, mask };
}

function patternText(bytes, mask) {
  return bytes.map((b, i) => (mask[i] ? b.toString(16).toUpperCase().padStart(2, '0') : '??')).join(' ');
}

function parseHex(v, where, what, { nullable = false, max = 0xffffffff } = {}) {
  if (v === null && nullable) return null;
  if (typeof v !== 'string' || !HEX.test(v)) fail(where, `${what} must be an upper-case hex string like "0x1A2B"${nullable ? ' or null' : ''}`);
  const n = parseInt(v, 16);
  if (n > max) fail(where, `${what} ${v} is out of range`);
  return n;
}

function checkKeys(obj, allowed, where) {
  for (const k of Object.keys(obj)) if (!allowed.includes(k)) fail(where, `has an unknown field "${k}" (allowed: ${allowed.join(', ')})`);
}

function readDetour(d, where) {
  if (!d || typeof d !== 'object' || Array.isArray(d)) fail(where, 'a detour is an object');
  checkKeys(d, DETOUR_KEYS, where);
  if (typeof d.in !== 'string' || !d.in) fail(where, 'a detour names the source file that installs it in "in"');
  const out = { in: d.in, at: 0, call_at: null, steal: 0, policy: 'replays', reloc: 0 };
  if (d.at !== undefined) out.at = parseHex(d.at, where, '"at"', { max: 0xffff });
  if (d.call_at !== undefined) out.call_at = parseHex(d.call_at, where, '"call_at"', { max: 0xffff });
  if (d.decoded !== undefined) {
    if (d.decoded !== true) fail(where, '"decoded" is true or absent');
    if (d.steal !== undefined) fail(where, 'a decoded window has no fixed "steal"');
    out.policy = d.replay === 'never' ? 'never' : 'replays';
    out.decoded = true;
  } else {
    if (!Number.isInteger(d.steal) || d.steal < 5 || d.steal > 32)
      fail(where, '"steal" is the byte count the hook overwrites, 5 to 32 (14 for an absolute jump)');
    out.steal = d.steal;
  }
  const policies = ['replay', 'relocates', 'stub_ret'].filter((k) => d[k] !== undefined);
  if (policies.length > 1) fail(where, `a detour takes one of "replay", "relocates" and "stub_ret", not ${policies.join(' and ')}`);
  if (d.replay !== undefined) {
    if (d.replay !== 'never') fail(where, '"replay" is "never" (the trampoline never runs) or absent');
    out.policy = 'never';
  }
  if (d.relocates !== undefined) { out.policy = 'relocates'; out.reloc = parseHex(d.relocates, where, '"relocates"', { max: 0xff }); }
  if (d.stub_ret !== undefined) { out.policy = 'stub'; out.reloc = parseHex(d.stub_ret, where, '"stub_ret"', { max: 0xff }); }
  if (out.policy === 'relocates' && out.reloc >= out.steal)
    fail(where, '"relocates" must point inside a fixed window');
  if (out.policy === 'stub' && (!out.reloc || out.reloc > out.steal))
    fail(where, '"stub_ret" must end an instruction within a fixed window');
  return out;
}

function readCheck(c, where) {
  if (!c || typeof c !== 'object' || Array.isArray(c)) fail(where, 'a check is an object');
  checkKeys(c, CHECK_KEYS, where);
  if (c.call_at !== undefined && c.target !== undefined && c.lea_at === undefined && c.string === undefined && c.callee_loads === undefined)
    return { kind: 'call', at: parseHex(c.call_at, where, '"call_at"', { max: 0xffff }), target: c.target };
  if (c.lea_at !== undefined && typeof c.string === 'string' && c.call_at === undefined && c.target === undefined && c.callee_loads === undefined)
    return { kind: 'lea_string', at: parseHex(c.lea_at, where, '"lea_at"', { max: 0xffff }), text: c.string };
  if (c.call_at !== undefined && typeof c.callee_loads === 'string' && c.target === undefined && c.lea_at === undefined && c.string === undefined)
    return { kind: 'callee_lea_string', at: parseHex(c.call_at, where, '"call_at"', { max: 0xffff }), text: c.callee_loads };
  return fail(where, 'a check is { "call_at", "target" }, { "lea_at", "string" } or { "call_at", "callee_loads" }');
}

function readEntry(e, rel, index) {
  const where0 = `${rel}: entry ${index + 1}`;
  if (!e || typeof e !== 'object' || Array.isArray(e)) fail(where0, 'is not an object');
  if (typeof e.name !== 'string' || !NAME.test(e.name)) fail(where0, 'needs a "name" that is a C identifier starting with a letter');
  const where = `${rel}: "${e.name}"`;
  checkKeys(e, ENTRY_KEYS, where);
  if (e.doc !== undefined && (typeof e.doc !== 'string' || !e.doc.trim())) fail(where, '"doc" is a sentence saying which engine function this is, or absent');
  const { bytes, mask } = parsePattern(e.pattern, where);
  const rva_vk = parseHex(e.rva_vk, where, '"rva_vk"', { nullable: true });
  const rva_gl = parseHex(e.rva_gl, where, '"rva_gl"', { nullable: true });
  if (e.rva_vk === undefined || e.rva_gl === undefined) fail(where, 'needs both "rva_vk" and "rva_gl" (null for a renderer without it)');
  if (rva_vk === null && rva_gl === null) fail(where, 'records no RVA in either executable');
  if (rva_vk === 0 || rva_gl === 0) fail(where, 'an RVA of 0 is not an address; use null for a renderer without the function');
  const detours = e.detours === undefined ? [] : e.detours;
  const checks = e.checks === undefined ? [] : e.checks;
  if (!Array.isArray(detours)) fail(where, '"detours" is a list');
  if (!Array.isArray(checks)) fail(where, '"checks" is a list');
  return {
    name: e.name, file: rel, doc: e.doc || '', pattern: patternText(bytes, mask), bytes, mask, rva_vk, rva_gl,
    detours: detours.map((d, i) => readDetour(d, `${where}: detour ${i + 1}`)),
    checks: checks.map((c, i) => readCheck(c, `${where}: check ${i + 1}`)),
  };
}

// Reads and checks every table. Returns { files: [{ rel, doc, entries, text }], entries (sorted by name), byName }.
function load(root) {
  const files = [];
  const byName = new Map();
  for (const rel of listFiles(root)) {
    const { json, text } = readJson(path.join(root, SIG_DIR, rel), rel);
    if (!json || typeof json !== 'object' || Array.isArray(json)) fail(rel, 'is an object with "doc" and "signatures"');
    checkKeys(json, ['doc', 'signatures'], rel);
    if (!Array.isArray(json.doc) || !json.doc.every((l) => typeof l === 'string')) fail(rel, '"doc" is a list of lines');
    if (!Array.isArray(json.signatures)) fail(rel, '"signatures" is a list');
    const entries = json.signatures.map((e, i) => readEntry(e, rel, i));
    for (const e of entries) {
      const prior = byName.get(e.name);
      if (prior) fail(`${rel}: "${e.name}"`, `is also defined in ${prior.file}; a signature name is global`);
      byName.set(e.name, e);
    }
    files.push({ rel, doc: json.doc, entries, text });
  }
  const entries = [...byName.values()].sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
  const byRva = new Map();
  for (const e of entries) {
    for (const c of e.checks) if (c.kind === 'call' && !byName.has(c.target))
      fail(`${e.file}: "${e.name}"`, `checks a call to "${c.target}", which no signature table defines`);
    for (const d of e.detours) if (!fs.existsSync(path.join(root, 'src', d.in)))
      fail(`${e.file}: "${e.name}"`, `names "${d.in}" as the file that installs its detour, but src/${d.in} does not exist ("in" is relative to src/)`);
    for (const renderer of ['rva_vk', 'rva_gl']) {
      if (e[renderer] === null) continue;
      const key = renderer + '/' + e[renderer];
      const other = byRva.get(key);
      if (other) fail(`${e.file}: "${e.name}"`, `shares ${renderer} with "${other.name}" (${other.file})`);
      byRva.set(key, e);
    }
  }
  return { files, entries, byName };
}

function hasBothRenderers(entry) { return !!entry && entry.rva_vk !== null && entry.rva_gl !== null; }

// ---------------------------------------------------------------- canonical layout

const hex = (n) => (n === null ? null : `0x${n.toString(16).toUpperCase()}`);
const q = (s) => JSON.stringify(s);
const BYTES_PER_LINE = 24;

function patternJson(entry, indent) {
  const toks = entry.pattern.split(' ');
  if (toks.length <= BYTES_PER_LINE) return q(entry.pattern);
  const lines = [];
  for (let i = 0; i < toks.length; i += BYTES_PER_LINE) lines.push(q(toks.slice(i, i + BYTES_PER_LINE).join(' ')));
  return `[\n${lines.map((l) => `${indent}  ${l}`).join(',\n')}\n${indent}]`;
}

function detourJson(d) {
  const parts = [`"in": ${q(d.in)}`];
  if (d.decoded) parts.push('"decoded": true'); else parts.push(`"steal": ${d.steal}`);
  if (d.at) parts.push(`"at": ${q(hex(d.at))}`);
  if (d.call_at !== null) parts.push(`"call_at": ${q(hex(d.call_at))}`);
  if (d.policy === 'never') parts.push('"replay": "never"');
  if (d.policy === 'relocates') parts.push(`"relocates": ${q(hex(d.reloc))}`);
  if (d.policy === 'stub') parts.push(`"stub_ret": ${q(hex(d.reloc))}`);
  return `{ ${parts.join(', ')} }`;
}

function checkJson(c) {
  if (c.kind === 'call') return `{ "call_at": ${q(hex(c.at))}, "target": ${q(c.target)} }`;
  if (c.kind === 'lea_string') return `{ "lea_at": ${q(hex(c.at))}, "string": ${q(c.text)} }`;
  return `{ "call_at": ${q(hex(c.at))}, "callee_loads": ${q(c.text)} }`;
}

// The canonical text of one table file: { doc, signatures } with each entry's fields in a fixed order.
function format(doc, entries) {
  const out = ['{', `  "doc": [${doc.length ? '\n' + doc.map((l) => `    ${q(l)}`).join(',\n') + '\n  ' : ''}],`];
  if (!entries.length) { out.push('  "signatures": []', '}', ''); return out.join('\n'); }
  out.push('  "signatures": [');
  entries.forEach((e, i) => {
    const f = [`      "name": ${q(e.name)}`, ...(e.doc ? [`      "doc": ${q(e.doc)}`] : []), `      "pattern": ${patternJson(e, '      ')}`,
      `      "rva_vk": ${q(hex(e.rva_vk))}`, `      "rva_gl": ${q(hex(e.rva_gl))}`];
    if (e.detours.length) f.push(`      "detours": [\n${e.detours.map((d) => `        ${detourJson(d)}`).join(',\n')}\n      ]`);
    if (e.checks.length) f.push(`      "checks": [\n${e.checks.map((c) => `        ${checkJson(c)}`).join(',\n')}\n      ]`);
    out.push(`    {\n${f.join(',\n')}\n    }${i + 1 < entries.length ? ',' : ''}`);
  });
  out.push('  ]', '}', '');
  return out.join('\n');
}

module.exports = { SigError, SIG_DIR, PATTERN_MAX, load, listFiles, parsePattern, patternText, hasBothRenderers, format, hex };
