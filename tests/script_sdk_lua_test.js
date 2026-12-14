// script_sdk_lua_test.js -- the script SDK's embedded libraries (src/backend/script/script_sdk_lua.c) are what
// src/sdk/lua gives. The file is generated and checked in, so a Lua change that is not regenerated fails here.
const { execFileSync } = require('child_process');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('path');
const gen = path.join(__dirname, '..', 'tools', 'gen_script_sdk.js');
try {
  console.log(execFileSync(process.execPath, [gen, '--check'], { encoding: 'utf8' }).trim());
} catch (e) {
  console.error((e.stderr || e.message || '').toString().trim());
  process.exit(1);
}

// Check API namespaces even on branches the offline fixtures cannot enter.
// Local kits can share a name with a built-in module (e.g. enemy_snapmap).
const root = path.join(__dirname, '..');
const { rows, namespaces } = require('../tools/gen_script_api').load(root);
const calls = new Set(rows.filter(r => r.ns).map(r => r.ns + '.' + r.leaf));
const globals = new Set(namespaces.filter(ns => ns.global).map(ns => ns.name));
const dir = path.join(root, 'src/sdk/lua');
for (const name of fs.readdirSync(dir).filter(f => f.endsWith('.lua'))) {
  const source = fs.readFileSync(path.join(dir, name), 'utf8').replace(/--[^\n]*/g, '');
  const kits = new Set([...source.matchAll(/\blocal\s+(\w+)\s*=\s*require\s*\(/g)].map(m => m[1]));
  for (const [, ns, fn] of source.matchAll(/\b(\w+)\.(\w+)\s*\(/g)) {
    if (!globals.has(ns) || kits.has(ns)) continue;
    assert(calls.has(ns + '.' + fn), name + ' uses an unknown API call ' + ns + '.' + fn);
  }
  for (const [, hook] of source.matchAll(/\bon\.unhook\("(\w+)"/g)) {
    assert(calls.has('on.' + hook), name + ' unhooks an unknown hook ' + hook);
  }
  assert.doesNotMatch(source, /(?<![.:\w])(?:is_client|local_player|world_to_screen|play_effect|stop_effect)\s*\(/, name);
}
