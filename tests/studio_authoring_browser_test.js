/* Standalone Studio browser check with playwright-core on NODE_PATH and Edge installed.
 * node tests/studio_authoring_browser_test.js [screenshot-directory] */
'use strict';
const assert = require('node:assert/strict');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright-core');

async function capture(page, key) {
  if (process.argv[2]) await page.screenshot({path: path.join(process.argv[2], key + '.png')});
}

async function check(page, width, theme) {
  const key = 'studio-' + width + '-' + theme;
  await page.setViewportSize({width, height: 740});
  await page.evaluate(dark => applyTheme(dark, false), theme === 'dark');
  await page.locator('#tab-entities').click();
  for (const relay of [false, true]) {
    const labels = await page.evaluate(isRelay => {
      const decl = 'edit = {\n\tsh\n\tspawnPosition = {\n\t\tx = 0;\n\t}\n}';
      showState({ok: true, eid: 82, classname: isRelay ? 'idSnapMapLogic_Relay' : 'idAI2',
        inherit: isRelay ? 'snapmaps/logic/relay' : 'ai/demon/imp_coop', decl});
      declText.focus();
      declText.setSelectionRange(12, 12);
      refreshDecl();
      acOpen(false);
      return acPopup.innerText.split('\n');
    }, relay);
    assert(labels.length > 1);
    for (const name of ['sh_node_type', 'sh_pin_name', 'sh_pin_dir', 'sh_props'])
      assert.equal(labels.includes(name), relay);
    assert.equal(await page.evaluate(() => acPopup.getBoundingClientRect().right <= innerWidth), true);
    if (relay) await capture(page, key + '-relay');
    await page.evaluate(() => acClose());
  }

  await page.locator('#tab-mods').click();
  await page.evaluate(() => {
    const action = 'uninstallPreview';
    const preview = {action: 'uninstall', key: 'demo', name: 'Studio Kit', editorRows: [],
      install: {folder: 'demo', disposition: 'recycle', savedMaps: 1, savedMapNames: ['Studio Crossing'],
        rawmaps: ['Lab.json', 'Transit.json'], prefabs: ['Arch', 'Column', 'Door', 'Floor', 'Ramp', 'Wall']}};
    onMessage({kind: 'modsActionResult', action, ok: true, data: {action, ok: true, preview}});
  });
  const host = page.locator('#modsMapHost');
  assert.match(await host.innerText(), /Studio Crossing/);
  assert.match(await host.innerText(), /Transit.json/);
  const summary = host.locator('summary');
  assert.equal(await summary.innerText(), 'Show all 6');
  assert.equal(await host.locator('details').evaluate(el => el.open), false);
  await summary.click();
  assert.match(await host.innerText(), /Wall/);
  assert.equal(await host.evaluate(el => el.scrollWidth <= el.clientWidth), true);
  await capture(page, key + '-uninstall');
  await host.getByRole('button', {name: 'Cancel'}).click();
  console.log('Studio authoring passed', theme, width);
}

(async () => {
  const browser = await chromium.launch({channel: 'msedge'});
  try {
    const page = await browser.newPage();
    page.setDefaultTimeout(5000);
    await page.goto(pathToFileURL(path.resolve(__dirname, '../src/ui/webview/mockup.html')).href);
    for (const width of [1440, 900]) for (const theme of ['dark', 'light']) await check(page, width, theme);
  } finally {
    await browser.close();
  }
})().catch(err => { console.error(err); process.exitCode = 1; });
