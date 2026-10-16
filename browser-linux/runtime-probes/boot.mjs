#!/usr/bin/env bun
import {chromium} from 'playwright-core';
import {mkdir} from 'node:fs/promises';
import path from 'node:path';

const origin = process.env.STING_BROWSER_URL || 'http://127.0.0.1:8788';
const mode = process.env.STING_BOOT_MODE || 'cold';
const samples = Number(process.env.STING_BOOT_SAMPLES || 3);
if (!['cold', 'resume'].includes(mode) || !Number.isInteger(samples) || samples < 1 || samples > 31) throw Error('Invalid bounded boot measurement profile');
const output = path.resolve(import.meta.dir, '../.deps/boot-proof-' + mode);
await mkdir(output, {recursive: true});
const browser = await chromium.launch({executablePath: process.env.CHROMIUM || '/usr/bin/chromium', headless: true, args: ['--no-sandbox']});
const results = [];
try {
  for (let sample = 0; sample < samples; sample++) {
    const context = await browser.newContext({viewport: {width: 1280, height: 1000}});
    const page = await context.newPage();
    const errors = [];
    page.on('dialog', dialog => dialog.accept());
    page.on('pageerror', error => errors.push(error.stack || String(error)));
    const started = performance.now();
    try {
      const response = await page.goto(origin + '/?startup=' + mode);
      if (!response?.ok() || response.headers()['cross-origin-opener-policy'] !== 'same-origin' || response.headers()['cross-origin-embedder-policy'] !== 'require-corp') throw Error('Boot surface lacks required isolation');
      await page.selectOption('#transport', 'relay');
      await page.selectOption('#auth-mode', 'guest');
      await page.click('#start');
      await page.waitForFunction(() => document.querySelector('iframe')?.contentWindow?.stingVM?.ready() || !document.querySelector('#start').disabled, null, {timeout: 300000});
      const state = await page.evaluate(() => ({ready: document.querySelector('iframe')?.contentWindow?.stingVM?.ready(), status: document.querySelector('#status').textContent}));
      if (!state.ready) throw Error('Actual Linux boot failed: ' + state.status);
      const elapsed_ms = performance.now() - started;
      const frame = page.frames().find(frame => frame.url().endsWith('/vm.html'));
      const serial = await frame.evaluate(() => stingVM.transcript());
      const marker = serial.match(/STING_LINUX_READY[^\r\n]*/)?.[0];
      if (!marker || errors.length) throw Error('Missing real Linux ready record or browser error: ' + errors.join('; '));
      if (mode === 'resume' && !/(?:^| )startup=resume(?: |$)/.test(marker)) throw Error('Requested resume was not actually observed');
      if (mode === 'cold' && /(?:^| )startup=resume(?: |$)/.test(marker)) throw Error('Cold timing accidentally measured resume');
      const result = {sample, mode, elapsed_ms, marker, browser_errors: errors};
      results.push(result);
      await Bun.write(path.join(output, sample + '.serial.txt'), serial);
      await page.screenshot({path: path.join(output, sample + '.png'), fullPage: true});
      console.log(JSON.stringify(result));
      await page.click('#stop');
    } catch (error) {
      await page.screenshot({path: path.join(output, sample + '-failure.png'), fullPage: true}).catch(() => {});
      const surface = await page.evaluate(() => ({
        status: document.getElementById('status').textContent,
        serial: document.querySelector('iframe')?.contentWindow?.stingVM?.transcript()
          || document.getElementById('vm').textContent,
      })).catch(() => ({status:'Page unavailable'}));
      await Bun.write(path.join(output, sample + '-failure.json'), JSON.stringify({error: String(error.stack || error), browser_errors: errors, ...surface}, null, 2) + '\n');
      throw error;
    } finally {
      await context.close();
    }
  }
  const sorted = results.map(row => row.elapsed_ms).sort((a, b) => a - b);
  const middle = Math.floor(sorted.length / 2);
  const median_ms = sorted.length % 2 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2;
  await Bun.write(path.join(output, 'results.json'), JSON.stringify({scope: 'Fresh isolated browser contexts; navigation/assets/compilation through observed real Linux readiness. Shared host/page caches; no globally cold-cache or SLA claim.', mode, samples, median_ms, results}, null, 2) + '\n');
  console.log(JSON.stringify({mode, samples, median_ms}));
} finally {
  await browser.close();
}
