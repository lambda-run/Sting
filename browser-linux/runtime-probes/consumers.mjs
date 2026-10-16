#!/usr/bin/env bun
import {chromium} from 'playwright-core';
import {mkdir} from 'node:fs/promises';
import path from 'node:path';

const origin = process.env.STING_BROWSER_URL || 'http://127.0.0.1:8788';
const output = path.resolve(import.meta.dir, '../.deps/consumer-proof');
await mkdir(output, {recursive: true});
const browser = await chromium.launch({executablePath: process.env.CHROMIUM || '/usr/bin/chromium', headless: true, args: ['--no-sandbox']});
const results = [];
try {
  for (const consumer of [
    {name: 'poll', url: '/poll-proof.html', state: 'pollProbe', marker: 'STING_POLL_PROBE_OK', observer: 20000},
    {name: 'ffi', url: '/execution-proof.html?probe=ffi', state: 'executionProbe', marker: 'STING_EXECUTION_PROBE_OK', observer: 35000},
    {name: 'coroutine', url: '/execution-proof.html?probe=coroutine', state: 'executionProbe', marker: '/emscripten/pthread-stacks', observer: 35000},
  ]) {
    const context = await browser.newContext({viewport: {width: 1280, height: 900}});
    const page = await context.newPage();
    const errors = [];
    page.on('pageerror', error => errors.push(error.stack || String(error)));
    const started = performance.now();
    try {
      const response = await page.goto(origin + consumer.url);
      if (!response?.ok() || response.headers()['cross-origin-opener-policy'] !== 'same-origin' || response.headers()['cross-origin-embedder-policy'] !== 'require-corp') throw Error('Actual consumer surface lacks isolation or content');
      await page.waitForFunction(name => globalThis[name]?.error || globalThis[name]?.exitCode !== null && globalThis[name]?.exitCode !== undefined, consumer.state, {timeout: consumer.observer});
      const state = await page.evaluate(name => globalThis[name], consumer.state);
      const status = await page.locator('#status').textContent();
      const result = {consumer: consumer.name, elapsed_ms: performance.now() - started, status, ...state, browser_errors: errors};
      results.push(result);
      await Bun.write(path.join(output, consumer.name + '.json'), JSON.stringify(result, null, 2) + '\n');
      await page.screenshot({path: path.join(output, consumer.name + '.png'), fullPage: true});
      if (state.error || state.exitCode !== 0 || !state.transcript.includes(consumer.marker) || errors.length) throw Error('Actual ' + consumer.name + ' consumer failed: ' + JSON.stringify(result));
      console.log(JSON.stringify({consumer: consumer.name, exit: state.exitCode, elapsed_ms: result.elapsed_ms, status}));
    } catch (error) {
      await page.screenshot({path: path.join(output, consumer.name + '-failure.png'), fullPage: true}).catch(() => {});
      const diagnostics = await page.evaluate(name => globalThis[name], consumer.state).catch(() => null);
      await Bun.write(path.join(output, consumer.name + '-failure.json'), JSON.stringify({error: String(error.stack || error), diagnostics, browser_errors: errors}, null, 2) + '\n');
      throw error;
    } finally {
      await context.close();
    }
  }
  await Bun.write(path.join(output, 'results.json'), JSON.stringify({scope: 'Actual compiled Emscripten descriptors, FFI and QEMU coroutines; not Linux VM acceptance', origin, results}, null, 2) + '\n');
} finally {
  await browser.close();
}
