// A small Chrome DevTools Protocol driver over Node's built-in WebSocket, so
// the browser suite needs no npm packages: launch headless Chromium, open a
// page, evaluate, click and type with real input events, take screenshots.

import { spawn } from 'node:child_process';
import { mkdirSync, readFileSync, existsSync, writeFileSync, rmSync } from 'node:fs';
import path from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';

export async function launchChromium(executable, userDataDir) {
  rmSync(userDataDir, { recursive: true, force: true });
  mkdirSync(userDataDir, { recursive: true });
  const args = [
    '--headless=new',
    '--no-sandbox',
    '--disable-gpu',
    '--no-first-run',
    '--no-default-browser-check',
    '--mute-audio',
    '--autoplay-policy=no-user-gesture-required',
    '--disable-background-networking',
    '--disable-component-update',
    '--disable-features=Translate,MediaRouter,OptimizationHints',
    '--remote-debugging-port=0',
    `--user-data-dir=${userDataDir}`,
    'about:blank',
  ];
  const child = spawn(executable, args, { stdio: ['ignore', 'ignore', 'pipe'] });
  let stderr = '';
  child.stderr.on('data', (chunk) => { stderr += chunk; });
  const portFile = path.join(userDataDir, 'DevToolsActivePort');
  for (let attempt = 0; attempt < 200 && !existsSync(portFile); attempt += 1) await sleep(100);
  if (!existsSync(portFile)) {
    child.kill('SIGKILL');
    throw new Error(`Chromium did not start: ${stderr.slice(-2000)}`);
  }
  const [port, browserPath] = readFileSync(portFile, 'utf8').trim().split('\n');
  const browser = new Cdp(`ws://127.0.0.1:${port}${browserPath}`);
  await browser.open();
  browser.process = child;
  return browser;
}

export class Cdp {
  constructor(url) {
    this.url = url;
    this.nextId = 1;
    this.pending = new Map();
    this.listeners = [];
  }

  open() {
    return new Promise((resolve, reject) => {
      this.socket = new WebSocket(this.url);
      this.socket.addEventListener('open', () => resolve());
      this.socket.addEventListener('error', (event) => reject(new Error(`CDP socket: ${event.message || 'error'}`)));
      this.socket.addEventListener('message', (event) => {
        const message = JSON.parse(event.data);
        if (message.id && this.pending.has(message.id)) {
          const { resolve: done, reject: fail, method } = this.pending.get(message.id);
          this.pending.delete(message.id);
          if (message.error) fail(new Error(`${method}: ${message.error.message}`));
          else done(message.result);
          return;
        }
        for (const listener of this.listeners) listener(message);
      });
    });
  }

  send(method, params = {}, sessionId = undefined) {
    const id = this.nextId++;
    const message = { id, method, params };
    if (sessionId) message.sessionId = sessionId;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject, method });
      this.socket.send(JSON.stringify(message));
    });
  }

  on(listener) {
    this.listeners.push(listener);
  }

  async newPage({ browserContextId } = {}) {
    const { targetId } = await this.send('Target.createTarget', { url: 'about:blank', ...(browserContextId ? { browserContextId } : {}) });
    const { sessionId } = await this.send('Target.attachToTarget', { targetId, flatten: true });
    const page = new Page(this, sessionId, targetId);
    await page.init();
    return page;
  }

  async close() {
    try {
      await this.send('Browser.close');
    } catch { /* already gone */ }
    this.socket.close();
    if (this.process) {
      const exited = new Promise((resolve) => this.process.once('exit', resolve));
      setTimeout(() => this.process.kill('SIGKILL'), 5000).unref();
      await exited;
    }
  }
}

export class Page {
  constructor(cdp, sessionId, targetId) {
    this.cdp = cdp;
    this.sessionId = sessionId;
    this.targetId = targetId;
    this.exceptions = [];
    this.dialogs = [];
    this.console = [];
  }

  send(method, params = {}) {
    return this.cdp.send(method, params, this.sessionId);
  }

  async init() {
    this.cdp.on((message) => {
      if (message.sessionId !== this.sessionId) return;
      if (message.method === 'Runtime.exceptionThrown') {
        const details = message.params.exceptionDetails;
        this.exceptions.push(`${details.text} ${details.exception ? details.exception.description : ''}`);
      } else if (message.method === 'Page.javascriptDialogOpening') {
        this.dialogs.push(message.params.message);
        this.send('Page.handleJavaScriptDialog', { accept: false }).catch(() => {});
      } else if (message.method === 'Runtime.consoleAPICalled') {
        this.console.push(`${message.params.type}: ${message.params.args.map((a) => a.value ?? a.description).join(' ')}`);
      }
    });
    await this.send('Page.enable');
    await this.send('Runtime.enable');
  }

  async viewport(width, height, { mobile = true, scale = 2 } = {}) {
    await this.send('Emulation.setDeviceMetricsOverride', {
      width, height, deviceScaleFactor: scale, mobile,
      screenOrientation: width > height ? { type: 'landscapePrimary', angle: 90 } : { type: 'portraitPrimary', angle: 0 },
    });
    await this.send('Emulation.setTouchEmulationEnabled', { enabled: mobile, maxTouchPoints: mobile ? 5 : 0 });
  }

  async goto(url) {
    const loaded = this.waitForEvent('Page.loadEventFired', 30000);
    await this.send('Page.navigate', { url });
    await loaded;
  }

  async reload() {
    const loaded = this.waitForEvent('Page.loadEventFired', 30000);
    await this.send('Page.reload', { ignoreCache: false });
    await loaded;
  }

  waitForEvent(method, timeout) {
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error(`timed out waiting for ${method}`)), timeout);
      const listener = (message) => {
        if (message.sessionId === this.sessionId && message.method === method) {
          clearTimeout(timer);
          this.cdp.listeners = this.cdp.listeners.filter((l) => l !== listener);
          resolve(message.params);
        }
      };
      this.cdp.on(listener);
    });
  }

  async eval(expression) {
    const result = await this.send('Runtime.evaluate', {
      expression: `(async () => (${expression}))()`,
      awaitPromise: true,
      returnByValue: true,
      userGesture: true,
    });
    if (result.exceptionDetails) {
      throw new Error(`evaluate failed: ${result.exceptionDetails.exception ? result.exceptionDetails.exception.description : result.exceptionDetails.text}\n  in: ${expression.slice(0, 300)}`);
    }
    return result.result.value;
  }

  async waitFor(expression, { timeout = 15000, interval = 100, message = '' } = {}) {
    const deadline = Date.now() + timeout;
    let last;
    while (Date.now() < deadline) {
      try {
        last = await this.eval(expression);
        if (last) return last;
      } catch (error) {
        last = error.message;
      }
      await sleep(interval);
    }
    throw new Error(`timed out (${timeout} ms) waiting for ${message || expression}; last: ${JSON.stringify(last)}`);
  }

  async center(selector) {
    const box = await this.waitFor(`(() => {
      const el = document.querySelector(${JSON.stringify(selector)});
      if (!el) return null;
      el.scrollIntoView({ block: 'center', inline: 'center' });
      const r = el.getBoundingClientRect();
      return r.width > 0 && r.height > 0 ? { x: r.left + r.width / 2, y: r.top + r.height / 2 } : null;
    })()`, { message: `element ${selector}` });
    return box;
  }

  // A real tap: touch start and end at the element's centre, which the
  // browser turns into pointer events and a click as it would on a phone.
  async tap(selector) {
    const { x, y } = await this.center(selector);
    await this.send('Input.dispatchTouchEvent', { type: 'touchStart', touchPoints: [{ x, y }] });
    await this.send('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: [] });
    await sleep(60);
  }

  async tapAt(x, y) {
    await this.send('Input.dispatchTouchEvent', { type: 'touchStart', touchPoints: [{ x, y }] });
    await this.send('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: [] });
    await sleep(60);
  }

  async click(selector) {
    const { x, y } = await this.center(selector);
    await this.send('Input.dispatchMouseEvent', { type: 'mouseMoved', x, y });
    await this.send('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button: 'left', clickCount: 1 });
    await this.send('Input.dispatchMouseEvent', { type: 'mouseReleased', x, y, button: 'left', clickCount: 1 });
    await sleep(60);
  }

  async type(selector, text) {
    await this.eval(`(() => { const el = document.querySelector(${JSON.stringify(selector)}); el.focus(); el.select && el.select(); return true; })()`);
    await this.send('Input.insertText', { text });
  }

  async key(key, { holdMs = 0 } = {}) {
    const codes = {
      Escape: 27, Enter: 13, ArrowLeft: 37, ArrowRight: 39, ArrowUp: 38, ArrowDown: 40, ' ': 32, Backspace: 8,
    };
    const base = { key, code: key === ' ' ? 'Space' : key, windowsVirtualKeyCode: codes[key] || 0 };
    await this.send('Input.dispatchKeyEvent', { type: 'keyDown', ...base });
    if (holdMs > 0) {
      const until = Date.now() + holdMs;
      while (Date.now() < until) {
        await sleep(50);
        await this.send('Input.dispatchKeyEvent', { type: 'keyDown', autoRepeat: true, ...base });
      }
    }
    await this.send('Input.dispatchKeyEvent', { type: 'keyUp', ...base });
    await sleep(60);
  }

  async screenshot(file) {
    mkdirSync(path.dirname(file), { recursive: true });
    const { data } = await this.send('Page.captureScreenshot', { format: 'png' });
    writeFileSync(file, Buffer.from(data, 'base64'));
    return file;
  }
}
