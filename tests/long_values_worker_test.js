'use strict';
/* node tests/long_values_worker_test.js <miniflare module> <snapmap-web checkout>
 * Exercise current map units and Workshop releases against the real Worker on loopback.
 * The map names two skins. Only the release should include the deep, unrelated file. */
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { promisify } = require('node:util');
const runClient = promisify(require('node:child_process').execFile);

const [miniflarePath, webRoot] = process.argv.slice(2);
if (!miniflarePath || !webRoot) {
  console.error('usage: node tests/long_values_worker_test.js <miniflare module> <snapmap-web checkout>');
  process.exit(2);
}
const { Miniflare } = require(path.resolve(miniflarePath));
const exe = path.join(__dirname, 'obj', 'claim_roundtrip.exe');
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'snapmap-plus-long-values-'));

function fixture(folder) {
  const descriptor = {
    name: 'Long Name '.padEnd(2000, 'n'), author: 'Author '.padEnd(2000, 'a'),
    homepage: 'https://example.test/'.padEnd(10000, 'h'),
    'snapmap-plus': { format: 2, salt: 'testlong' },
    player_skins: ['first', 'second'].map(id => ({ id, name: id, first_person: 'meshes/' + id + '.md6' })),
  };
  const folders = Array.from({ length: 60 }, (_, i) => ('f' + i + '_').padEnd(80, 'x')).join('/');
  const prefix = 'generated/image/mods/testlong/';
  const request = (prefix + folders + '/deep').padEnd(5000 - '.bimage'.length, 'z') + '.bimage';
  const image = 'images/' + request.slice(prefix.length);
  const payload = Buffer.from('test image at the end of a 5000-byte request');
  fs.mkdirSync(path.join(folder, 'meshes'), { recursive: true });
  fs.writeFileSync(path.join(folder, 'mod.json'), JSON.stringify(descriptor));
  for (const skin of descriptor.player_skins)
    fs.writeFileSync(path.join(folder, skin.first_person + '.decl'), '{ userProps { } }\n');
  fs.mkdirSync(path.dirname(path.join(folder, image)), { recursive: true });
  fs.writeFileSync(path.join(folder, image), payload);
  return { descriptor, image, payload };
}

async function run() {
  assert.ok(fs.existsSync(exe), 'build claim_roundtrip first (tests\\run-tests.ps1 -Only claim_roundtrip)');
  const root = path.resolve(webRoot);
  const mf = new Miniflare({
    name: 'long-values-store',
    modules: true, modulesRoot: root, scriptPath: path.join(root, 'api/worker.js'),
    modulesRules: [{ type: 'ESModule', include: ['**/*.js'] }],
    compatibilityDate: '2026-07-01',
    durableObjects: { WRITE_QUOTAS: { className: 'CommunityQuota', useSQLite: true },
                      UNIT_REGISTRY: { className: 'UnitRegistry', useSQLite: true },
                      MOD_CHECKER: { className: 'ModChecker', useSQLite: true } },
    durableObjectsPersist: path.join(scratch, 'objects'),
    kvNamespaces: ['SESSIONS'], r2Buckets: ['MEDIA', 'MODS'], r2Persist: path.join(scratch, 'r2'),
    host: '127.0.0.1', port: 0,
    outboundService: () => { throw new Error('unexpected external request'); },
  });
  try {
    const url = String(await mf.ready).replace(/\/$/, '');
    const folder = path.join(scratch, 'a'.repeat(200), 'b'.repeat(200), 'c'.repeat(180), 'mods', 'pack');
    assert.ok(folder.length > 600);
    const { descriptor, image, payload } = fixture(folder);
    const names = descriptor.player_skins.map(s => 'mods/testlong/player_skins/' + s.id);
    const work = path.join(scratch, 'work');
    const { stdout } = await runClient(exe, ['store=' + url, 'work=' + work, 'mod=' + folder,
      'doom=fixture', 'names=' + names.join(',')], { timeout: 600000 });
    assert.match(stdout, /units  [a-f0-9]{16} \(1 files\)  [a-f0-9]{16} \(1 files\)/);
    assert.match(stdout, /ok  +read the published map row intact/);
    assert.match(stdout, /ok  +player: both units fetched at once and the row composed whole/);
    assert.match(stdout, /ok  +download and install the identical release/);
    const installed = path.join(work, 'installed');
    const meta = JSON.parse(fs.readFileSync(path.join(installed, 'mod.json'), 'utf8'));
    for (const key of ['name', 'author', 'homepage', 'player_skins'])
      assert.deepEqual(meta[key], descriptor[key]);
    assert.deepEqual(fs.readFileSync(path.join(installed, image)), payload);
    const bucket = await mf.getR2Bucket('MODS');
    assert.ok((await bucket.list()).objects.length > 0, 'the Worker stored the file bytes');
  } finally { await mf.dispose(); }
  console.log('long values: build, archive, publish to the Worker, map rows, download and install passed');
}

run().catch(error => { console.error(error); process.exitCode = 1; }).finally(() => {
  if (path.dirname(scratch) !== os.tmpdir() || fs.lstatSync(scratch).isSymbolicLink()) throw new Error('unexpected test directory');
  fs.rmSync(scratch, { recursive: true, force: true });
});
