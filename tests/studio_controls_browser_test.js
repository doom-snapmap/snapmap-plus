/* Standalone browser check. Put playwright-core on NODE_PATH and run
 * node tests/studio_controls_browser_test.js [screenshot-directory] with Edge installed. */
'use strict';
const assert = require('node:assert/strict');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright-core');

async function check(page, theme, width) {
  await page.setViewportSize({width, height: 660});
  await page.evaluate(dark => applyTheme(dark, false), theme === 'dark');
  const rows = page.locator('.pf-item:visible');
  const button = page.locator('#prefabLoadBtn');
  await rows.first().click();
  await page.waitForFunction(() => !document.getElementById('prefabLoadBtn').disabled);
  const enabled = await button.evaluate(el => getComputedStyle(el).backgroundColor);
  await rows.nth(1).click({modifiers: ['Control']});
  assert.equal(await button.isDisabled(), true);
  assert.equal(await page.locator('.pf-item.selected').count(), 2);
  const style = await button.evaluate(el => {
    const probe = document.createElement('span');
    probe.style.color = 'var(--muted)';
    probe.style.backgroundColor = 'var(--panel2)';
    el.parentElement.appendChild(probe);
    const expected = getComputedStyle(probe), actual = getComputedStyle(el);
    const values = {muted: expected.color, panel: expected.backgroundColor,
      color: actual.color, background: actual.backgroundColor, cursor: actual.cursor};
    probe.remove();
    return values;
  });
  assert.equal(style.color, style.muted);
  assert.equal(style.background, style.panel);
  assert.notEqual(style.background, enabled);
  assert.equal(style.cursor, 'default');
  if (process.argv[2]) await page.screenshot({path: path.join(process.argv[2], theme + '-' + width + '.png')});
  console.log(theme, width, style.color, style.background);
}

async function checkExplorerChrome(page) {
  const result = await page.evaluate(() => {
    const host = document.createElement('div'), canvas = document.createElement('canvas');
    host.className = 'ab-model-view';
    host.append(canvas);
    document.body.append(host);
    const viewer = window.AssetExplorer.create({
      host, canvas, world:true, title:'Test level', name:'fixture',
      invalidate() {}, setView() {}, highlight() {},
      getView() { return {eye:[0, -100, 50], dir:[0, 1, 0], distance:100, fov:1}; },
      request(args, cb) {
        if (args.op === 'open') cb({revision:1, mins:[0, 0, 0], maxs:[80, 80, 120]});
      }
    });
    viewer.open(false);
    const close = document.querySelector('.ae-header [aria-label="Close expanded viewer"]');
    const style = el => {
      const s = getComputedStyle(el);
      return [s.width, s.height, s.borderWidth, s.borderStyle, s.borderColor, s.backgroundColor, s.borderRadius];
    };
    const reference = style(document.getElementById('amClose'));
    const buttons = [...document.querySelectorAll('.ae-header .icon-button')].map(style);
    const header = close.closest('.ae-header');
    const fits = header.scrollWidth <= header.clientWidth;
    close.click();
    const restored = host.parentNode === document.body && !viewer.active();
    host.remove();
    return {reference, buttons, fits, restored};
  });
  assert(result.restored && result.fits);
  assert.equal(result.buttons.length, 3);
  for (const button of result.buttons) assert.deepEqual(button, result.reference);
}
(async () => {
  const browser = await chromium.launch({channel: 'msedge'});
  try {
    const page = await browser.newPage();
    page.setDefaultTimeout(6000);
    await page.goto(pathToFileURL(path.resolve(__dirname, '../src/ui/webview/mockup.html')).href);
    await page.locator('#tab-prefabs').click();
    for (const theme of ['dark', 'light']) {
      for (const width of [1120, 720]) {
        await check(page, theme, width);
        await checkExplorerChrome(page);
      }
    }
  } finally { await browser.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });
