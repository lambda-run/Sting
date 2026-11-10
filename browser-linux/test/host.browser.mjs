#!/usr/bin/env bun
// Drives the real app.mjs in a real Chromium against the fake guest and
// asserts the host state machine, OPFS commits and UI gating end to end.
// Run: bun browser-linux/test/host.browser.mjs   (CHROMIUM=/path/to/chrome)
import {chromium} from 'playwright-core';
import {mkdir} from 'node:fs/promises';
import path from 'node:path';
import {startHarness} from './harness-server.mjs';

const executablePath = process.env.CHROMIUM || process.env.HOME + '/.local/bin/google-chrome';
const output = path.resolve(process.env.STING_HOST_HARNESS_OUTPUT || path.join(import.meta.dir, '../.deps/host-harness'));
await mkdir(output, {recursive: true});
const harness = startHarness();
const browser = await chromium.launch({executablePath, headless: true, args: ['--no-sandbox']});
const results = [];
function check(condition, message) { if (!condition) throw Error(message); }
async function scenario(name, body) {
  const context = await browser.newContext({viewport: {width: 1280, height: 900}});
  const page = await context.newPage();
  page.on('dialog', dialog => dialog.accept());
  const errors = [];
  page.on('pageerror', error => errors.push(String(error.stack || error)));
  const transitions = [];
  await page.exposeFunction('recordTransition', record => transitions.push(record.from + ' --' + record.event + '--> ' + record.to));
  await page.addInitScript(() => window.addEventListener('sting:state', event => window.recordTransition(event.detail)));
  const api = {
    page, errors, transitions,
    state: () => page.evaluate(() => stingHost.state()),
    waitState: (state, timeout = 15000) => page.waitForFunction(expected => stingHost.state() === expected && document.body.dataset.state === expected, state, {timeout}),
    status: () => page.locator('#status').textContent(),
    pointer: () => page.evaluate(async () => {
      const directory = await navigator.storage.getDirectory();
      try { return JSON.parse(await (await (await directory.getFileHandle('sting-current.json')).getFile()).text()); }
      catch (error) { if (error.name === 'NotFoundError') return null; throw error; }
    }),
    rejected: () => page.evaluate(() => stingHost.rejected()),
    frame: () => page.frames().find(frame => frame.url().endsWith('/vm.html')),
  };
  try {
    await page.goto(harness.origin + '/?scenario=' + name);
    await body(api);
    check(!errors.length, 'Page errors: ' + errors.join('\n'));
    await page.screenshot({path: path.join(output, name + '.png'), fullPage: true});
    results.push({scenario: name, ok: true, transitions});
    console.log('ok   ' + name + ': ' + transitions.join(', '));
  } catch (error) {
    await page.screenshot({path: path.join(output, name + '-failure.png'), fullPage: true}).catch(() => {});
    results.push({scenario: name, ok: false, error: String(error.stack || error), transitions, status: await api.status().catch(() => null)});
    console.error('FAIL ' + name + ': ' + error.message + '\n  transitions: ' + transitions.join(', '));
  } finally {
    await context.close();
  }
}
try {
  await scenario('ok', async api => {
    check(await api.state() === 'stopped', 'initial state must be stopped');
    check(!await api.page.locator('#start').isDisabled() && await api.page.locator('#save').isDisabled(), 'initial gating');
    await api.page.click('#start');
    await api.waitState('idle');
    check(await api.page.locator('#start').isDisabled(), 'start disabled while running');
    check(!await api.page.locator('#save').isDisabled() && !await api.page.locator('#cancel').isDisabled(), 'save/cancel enabled at idle');
    check((await api.page.locator('#save-status').getAttribute('data-state')) === 'idle', 'save-status reflects idle');
    check(await api.pointer() === null, 'no disk committed before first save');
    await api.page.click('#save');
    await api.page.waitForFunction(() => stingHost.save() === null && stingHost.state() === 'idle', null, {timeout: 15000});
    const pointer = await api.pointer();
    check(pointer?.bytes === 65536 && /^sting-disk-/.test(pointer.file), 'save committed a 64 KiB ext4 pointer: ' + JSON.stringify(pointer));
    check((await api.status()).includes('saved atomically'), 'save status: ' + await api.status());
    await api.page.click('#stop');
    await api.waitState('stopped');
    check(await api.page.locator('#vm pre[role=log]').count() === 1, 'serial transcript retained after stop');
    await api.page.click('#start');
    await api.waitState('idle');
    check(await api.frame().evaluate(() => stingVM.bootDiskBytes()) === 65536, 'restored disk handed to the guest');
    await api.page.click('#cancel');
    await api.page.click('#stop');
    await api.waitState('stopped');
    check(!(await api.rejected()).length, 'no out-of-order guest messages in the happy path: ' + JSON.stringify(await api.rejected()));
    const sequence = api.transitions.join(' ');
    for (const expected of ['stopped --start--> starting', 'starting --frame--> booting', 'booting --ready--> foreground', 'foreground --idle--> idle', 'idle --save--> saving', 'saving --saved--> foreground', 'idle --stop--> stopping', 'stopping --done--> stopped']) {
      check(sequence.includes(expected), 'missing transition ' + expected);
    }
  });
  await scenario('save-fail', async api => {
    await api.page.click('#start');
    await api.waitState('idle');
    await api.page.click('#save');
    await api.page.waitForFunction(() => stingHost.save() === null && stingHost.state() === 'idle', null, {timeout: 15000});
    check((await api.status()).startsWith('Save failed'), 'failure surfaced: ' + await api.status());
    check(await api.pointer() === null, 'nothing committed on a refused freeze');
    check(!await api.page.locator('#save').isDisabled(), 'Save is available again after the guest re-idles');
    await api.page.click('#stop');
    await api.waitState('stopped');
  });
  await scenario('boot-fail', async api => {
    await api.page.click('#start');
    await api.waitState('stopped');
    check((await api.status()).includes('kernel panic'), 'panic surfaced: ' + await api.status());
    check(!await api.page.locator('#start').isDisabled(), 'start re-enabled after a failed boot');
    check(api.transitions.includes('booting --stop--> stopping') && api.transitions.at(-1) === 'stopping --done--> stopped', 'failed boot goes through stopping');
  });
  await scenario('hang', async api => {
    await api.page.click('#start');
    await api.waitState('booting');
    check(await api.page.locator('#save').isDisabled() && await api.page.locator('#cancel').isDisabled(), 'no save/cancel before readiness');
    check(!await api.page.locator('#stop').isDisabled(), 'stop available while booting');
    await api.page.click('#stop');
    await api.waitState('stopped');
  });
  await scenario('recovery', async api => {
    await api.page.click('#start');
    await api.waitState('idle');
    await api.page.click('#save');
    await api.page.waitForFunction(() => stingHost.save() === null && stingHost.state() === 'idle', null, {timeout: 15000});
    await api.page.click('#stop');
    await api.waitState('stopped');
    await api.page.click('#recovery-open');
    await api.page.waitForFunction(() => !document.getElementById('recovery').hidden);
    check(api.transitions.includes('stopped --inspect--> inspecting') && api.transitions.includes('inspecting --done--> stopped'), 'inspection is a state');
    check((await api.page.locator('#recovery-note').textContent()).includes('structurally valid'), 'committed image validated');
    check(await api.page.locator('#recovery-images option').count() === 2, 'one candidate listed');
    await api.page.click('#discard');
    await api.page.waitForFunction(() => document.getElementById('status').textContent.includes('discarded explicitly'));
    check(api.transitions.includes('stopped --discard--> discarding'), 'discard is a state');
    const pointer = await api.pointer();
    check(pointer?.file === null && pointer.bytes === 0, 'tombstone written: ' + JSON.stringify(pointer));
    await api.page.click('#start');
    await api.waitState('idle');
    check(await api.frame().evaluate(() => stingVM.bootDiskBytes()) === null, 'fresh disk after discard');
    await api.page.click('#stop');
    await api.waitState('stopped');
  });
} finally {
  await browser.close();
  harness.stop();
}
await Bun.write(path.join(output, 'results.json'), JSON.stringify(results, null, 2) + '\n');
const failed = results.filter(result => !result.ok);
if (failed.length) { console.error(failed.length + ' host harness scenario(s) failed; see ' + output); process.exit(1); }
console.log('Host harness passed ' + results.length + ' scenarios; evidence in ' + output);
