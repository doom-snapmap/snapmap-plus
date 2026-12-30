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
  const enabled = await button.evaluate(el => {
    const s = getComputedStyle(el);
    return {color: s.color, border: s.borderColor, background: s.backgroundColor};
  });
  await rows.nth(1).click({modifiers: ['Control']});
  assert.equal(await button.isDisabled(), true);
  assert.equal(await page.locator('.pf-item.selected').count(), 2);
  const style = await button.evaluate(el => {
    const probe = document.createElement('span');
    probe.style.color = 'color-mix(in srgb, var(--accentStrongText) 48%, var(--panel2))';
    probe.style.borderColor = 'color-mix(in srgb, var(--accent) 28%, var(--border))';
    probe.style.backgroundColor = 'var(--panel2)';
    probe.style.borderStyle = 'solid';
    probe.style.borderWidth = '1px';
    el.parentElement.appendChild(probe);
    const expected = getComputedStyle(probe), actual = getComputedStyle(el);
    const mutedProbe = document.createElement('span');
    mutedProbe.style.color = 'var(--muted)';
    el.parentElement.appendChild(mutedProbe);
    const mutedColor = getComputedStyle(mutedProbe).color;
    const values = {
      fadedText: expected.color, fadedBorder: expected.borderColor, panel: expected.backgroundColor,
      muted: mutedColor,
      color: actual.color, border: actual.borderColor, background: actual.backgroundColor, cursor: actual.cursor
    };
    probe.remove();
    mutedProbe.remove();
    return values;
  });
  assert.equal(style.color, style.fadedText);
  assert.equal(style.border, style.fadedBorder);
  assert.equal(style.background, style.panel);
  assert.notEqual(style.color, enabled.color);
  assert.notEqual(style.border, enabled.border);
  assert.notEqual(style.color, style.muted);
  assert.equal(style.cursor, 'default');
  if (process.argv[2]) await page.screenshot({path: path.join(process.argv[2], theme + '-' + width + '.png')});
  console.log(theme, width, style.color, style.background);
}

async function checkExplorerChrome(page, theme, width) {
  const result = await page.evaluate(() => {
    const host = document.createElement('div'), canvas = document.createElement('canvas');
    host.className = 'ab-model-view';
    canvas.className = 'ab-model-canvas';
    host.append(canvas);
    document.body.append(host);
    const viewer = window.AssetExplorer.create({
      host, canvas, world:true, title:'Test level', name:'fixture',
      invalidate() {}, setView() {}, highlight() {},
      getView() { return {eye:[0, -100, 50], dir:[0, 1, 0], distance:100, fov:1}; },
      request(args, cb) {
        if (args.op === 'open') cb({revision:1, mins:[0, 0, 0], maxs:[80, 80, 120], floor:[40, 40, 0], forward:[0, 1, 0]});
      }
    });
    viewer.open();
    const close = document.querySelector('.ae-header [aria-label="Close expanded viewer"]');
    const style = el => {
      const s = getComputedStyle(el);
      return [s.width, s.height, s.borderWidth, s.borderStyle, s.borderColor, s.backgroundColor, s.borderRadius];
    };
    const reference = style(document.getElementById('amClose'));
    const buttons = [...document.querySelectorAll('.ae-header .icon-button')].map(style);
    const header = close.closest('.ae-header');
    const fits = header.scrollWidth <= header.clientWidth;
    const headerHasSplit = !!header.querySelector('.ab-split');
    const headerHasStatus = !!header.querySelector('.ae-status');
    const rect = el => el.getBoundingClientRect().toJSON();
    const viewport = document.querySelector('.ae-viewport');
    const before = [rect(viewport), rect(canvas)];
    const inspect = [...header.querySelectorAll('button')].find(b => b.textContent === 'Inspect');
    const orbit = [...header.querySelectorAll('button')].find(b => b.textContent === 'Orbit');
    const fly = [...header.querySelectorAll('button')].find(b => b.textContent === 'Fly');
    const isolate = [...header.querySelectorAll('button')].find(b => b.textContent === 'Isolate');
    const heights = [fly, orbit, isolate, inspect, ...header.querySelectorAll('.icon-button')]
      .map(el => Math.round(el.getBoundingClientRect().height));
    const glyphs = [fly, orbit, isolate, inspect,
      header.querySelector('[aria-label="View settings"]'), close]
      .map(el => el.querySelector('use')?.getAttribute('href'));
    const activeColors = el => {
      const s = getComputedStyle(el);
      return [s.backgroundColor, s.borderColor, s.color];
    };
    const snapActive = activeColors(document.getElementById('tlSnapBtn'));
    const orbitCursor = getComputedStyle(canvas).cursor;
    inspect.click();
    const drawer = document.querySelector('.ae-drawer');
    const splitBox = drawer.querySelector('.ae-drawer-foot .ab-split');
    const splitHeight = Math.round(splitBox.getBoundingClientRect().height);
    const splitGlyph = splitBox.querySelector('.ab-split-main use')?.getAttribute('href');
    const inspectCursor = getComputedStyle(canvas).cursor;
    const opened = !drawer.hidden && getComputedStyle(drawer).position === 'absolute' &&
      inspect.getAttribute('aria-expanded') === 'true';
    const orbitColors = activeColors(orbit), flyColors = activeColors(fly), inspectColors = activeColors(inspect);
    const after = [rect(viewport), rect(canvas)];
    fly.click();
    viewer.escape();
    const resumeClass = document.querySelector('.ae-modal').classList.contains('ae-resume');
    const resumeCursor = getComputedStyle(canvas).cursor;
    return {reference, buttons, fits, headerHasSplit, headerHasStatus, before, after, opened,
      snapActive, orbitColors, flyColors, inspectColors, heights, glyphs,
      splitHeight, splitGlyph, orbitCursor, inspectCursor, resumeClass, resumeCursor};
  });
  if (process.argv[2]) {
    await page.locator('.ae-header').screenshot({
      path: path.join(process.argv[2], 'explorer-header-' + theme + '-' + width + '.png')
    });
  }
  const restored = await page.evaluate(() => {
    const host = document.querySelector('.ab-model-view');
    document.querySelector('.ae-header [aria-label="Close expanded viewer"]').click();
    const ok = host.parentNode === document.body && !document.querySelector('.ae-overlay');
    host.remove();
    return ok;
  });
  assert(restored && result.fits && result.opened);
  assert.equal(result.headerHasSplit, false);
  assert.equal(result.headerHasStatus, false);
  assert.deepEqual(result.before, result.after);
  assert.deepEqual(result.heights, [28, 28, 28, 28, 28, 28]);
  assert.deepEqual(result.glyphs, ['#icon-navigation', '#icon-orbit', '#icon-focus', '#icon-sliders', '#icon-settings', '#icon-x']);
  assert.equal(result.splitHeight, 28);
  assert.equal(result.splitGlyph, '#icon-plus');
  assert.equal(result.orbitCursor, 'default');
  assert.equal(result.inspectCursor, 'default');
  assert.equal(result.resumeClass, true);
  assert.equal(result.resumeCursor, 'default');
  assert.deepEqual(result.orbitColors, result.snapActive);
  assert.deepEqual(result.inspectColors, result.snapActive);
  assert.notDeepEqual(result.flyColors, result.snapActive);
  assert.equal(result.buttons.length, 2);
  for (const button of result.buttons) assert.deepEqual(button, result.reference);
}

async function checkStatusbarCamera(page, theme, width) {
  await page.setViewportSize({width, height: 660});
  await page.evaluate(dark => applyTheme(dark, false), theme === 'dark');
  const cam = await page.evaluate(() => {
    document.getElementById('camX').value = '-2819.479';
    document.getElementById('camY').value = '-519.53741';
    document.getElementById('camZ').value = '164.384506';
    const ids = ['camX', 'camY', 'camZ', 'camCopyBtn'];
    const rects = ids.map(id => document.getElementById(id).getBoundingClientRect());
    const heights = rects.map(r => Math.round(r.height));
    const tops = rects.map(r => Math.round(r.top));
    const btn = document.getElementById('camCopyBtn');
    const bs = getComputedStyle(btn);
    const fs = getComputedStyle(document.getElementById('camX'));
    const bar = document.querySelector('.status-camera');
    const fits = bar.scrollWidth <= bar.clientWidth + 1;
    const rowTops = [...bar.children].map(el => Math.round(el.getBoundingClientRect().top));
    let copied = null;
    const origClip = navigator.clipboard && navigator.clipboard.writeText;
    if (navigator.clipboard) navigator.clipboard.writeText = async txt => { copied = txt; };
    btn.click();
    const checkHref = btn.querySelector('use')?.getAttribute('href');
    if (navigator.clipboard && origClip) navigator.clipboard.writeText = origClip;
    setIcon(btn, 'copy');
    btn.classList.remove('copied');
    const parsedDecl = window.parseVec3Text('{ x = 12.5; y = -34; z = 56.25; }');
    const parsedTuple = window.parseVec3Text('10, -20.5, 30');
    const parsedSingle = window.parseVec3Text('42');
    return {
      heights, tops, fits, rowTops, copied, checkHref,
      btnBorder: bs.borderStyle, btnRadius: bs.borderRadius, fieldRadius: fs.borderRadius,
      parsedDecl, parsedTuple, parsedSingle
    };
  });
  assert.deepEqual(cam.heights, [22, 22, 22, 22]);
  assert.equal(new Set(cam.tops).size, 1);
  assert.equal(new Set(cam.rowTops).size, 1);
  assert.equal(cam.fits, true);
  assert.equal(cam.btnBorder, 'solid');
  assert.equal(cam.btnRadius, cam.fieldRadius);
  assert.equal(cam.copied, '{ x = -2819.479; y = -519.53741; z = 164.384506; }');
  assert.equal(cam.checkHref, '#icon-check');
  assert.deepEqual(cam.parsedDecl, {x: 12.5, y: -34, z: 56.25});
  assert.deepEqual(cam.parsedTuple, {x: 10, y: -20.5, z: 30});
  assert.equal(cam.parsedSingle, null);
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
        await checkExplorerChrome(page, theme, width);
        await checkStatusbarCamera(page, theme, width);
      }
    }
  } finally { await browser.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });
