// The web client end to end in headless Chromium against a real
// marquee-server (the binary's built-in copy of web/) and a stand-in Tape
// Machine: pairing, profiles, every route at phone and tablet sizes (no
// sideways scroll, 44 px touch targets, safe areas), direct and HLS playback
// with subtitles, converted playback (fragmented MP4 through MSE: half a
// minute unbroken, a pause past the server's idle limit, seeks, an audio
// switch) and a paused HLS player keeping its session, Next Episode and
// Still Watching, the
// branching film, the Kids gate, the Cloud tab, offline reload, offline
// progress, and recovery from damaged local storage. Screenshots go to
// --shots.
//
// usage: node browser.mjs --server <marquee-server> --chromium <chromium>
//                         --work <scratch dir> --shots <screenshot dir>
//                         [--web-root <web/>, to try edits without a rebuild]

import { execFileSync, spawn } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, rmSync } from 'node:fs';
import path from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import { launchChromium } from './cdp.mjs';
import { startFakeTapeMachine } from './fake-tape-machine.mjs';
import { makeLibrary } from './fixtures.mjs';

const args = Object.fromEntries(process.argv.slice(2).reduce((pairs, value, index, all) => {
  if (value.startsWith('--')) pairs.push([value.slice(2), all[index + 1]]);
  return pairs;
}, []));
for (const required of ['server', 'chromium', 'work', 'shots']) {
  if (!args[required]) {
    console.error(`browser.mjs: --${required} is required`);
    process.exit(1);
  }
}
// Without a browser or ffmpeg the suite cannot run: report a skip (77), which
// ctest shows as skipped rather than passed.
const SKIP = 77;
if (args.chromium.endsWith('-NOTFOUND')) {
  console.log('SKIP: no chromium found');
  process.exit(SKIP);
}
try {
  execFileSync('ffmpeg', ['-version'], { stdio: 'ignore' });
} catch {
  console.log('SKIP: no ffmpeg found');
  process.exit(SKIP);
}

const VIEWPORTS = [
  { name: '320', width: 320, height: 568 },
  { name: '360', width: 360, height: 740 },
  { name: '390', width: 390, height: 844 },
  { name: 'phone-landscape', width: 844, height: 390 },
  { name: 'tablet', width: 820, height: 1180 },
  { name: 'tablet-landscape', width: 1180, height: 820 },
];
const repo = path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');
const story = JSON.parse(readFileSync(path.join(repo, 'resources/interactive/bandersnatch.json'), 'utf8'));

const work = path.resolve(args.work);
const shots = path.resolve(args.shots);
const dataRoot = path.join(work, 'data');
mkdirSync(shots, { recursive: true });
rmSync(dataRoot, { recursive: true, force: true });

let step = 'setup';
const log = (message) => console.log(`[${new Date().toISOString().slice(11, 19)}] ${message}`);
function check(condition, message) {
  if (!condition) throw new Error(`check failed: ${message}`);
}

// ------------------------------------------------------------ the server

class Server {
  constructor(library, port = 0) {
    this.library = library;
    this.port = port;
    this.output = '';
  }

  async start() {
    this.output = '';
    this.process = spawn(args.server, [
      '--data-root', dataRoot, '--library', this.library.movies, '--tv-library', this.library.tv,
      '--listen', '127.0.0.1', '--port', String(this.port), '--rescan-minutes', '0',
      '--hls-idle-seconds', '20', '--name', 'Living Room',
      ...(args['web-root'] ? ['--web-root', args['web-root']] : []),
    ], { stdio: ['ignore', 'pipe', 'pipe'] });
    this.process.stdout.on('data', (chunk) => { this.output += chunk; });
    this.process.stderr.on('data', (chunk) => { this.output += chunk; });
    const deadline = Date.now() + 20000;
    while (Date.now() < deadline) {
      const match = /listening on http:\/\/127\.0\.0\.1:(\d+)/.exec(this.output);
      if (match) {
        this.port = Number(match[1]);
        this.url = `http://127.0.0.1:${this.port}`;
        return this;
      }
      await sleep(100);
    }
    throw new Error(`marquee-server did not start:\n${this.output}`);
  }

  pairingCodes() {
    return [...this.output.matchAll(/Pairing code for .*?: (\d{6})/g)].map((m) => m[1]);
  }

  async stop() {
    const exited = new Promise((resolve) => this.process.once('exit', resolve));
    this.process.kill('SIGTERM');
    const timer = setTimeout(() => this.process.kill('SIGKILL'), 10000);
    const code = await exited;
    clearTimeout(timer);
    return code;
  }

  encoders() {
    // Every encoder (HLS or fragmented MP4) starts with these arguments and
    // reads a file of the synthetic library.
    const library = path.dirname(this.library.movies).replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
    try {
      return execFileSync('pgrep', ['-f', `ffmpeg -nostdin -hide_banner .*file:${library}/`], { encoding: 'utf8' }).trim().split('\n').filter(Boolean);
    } catch {
      return [];
    }
  }
}

async function api(server, token, pathname, init = {}) {
  const response = await fetch(`${server.url}${pathname}`, { ...init, headers: { Authorization: `Bearer ${token}`, ...(init.headers || {}) } });
  return response.json();
}

// ------------------------------------------------------------ page checks

const LAYOUT_PROBE = `(() => {
  const problems = [];
  const width = window.innerWidth;
  const scrollWidth = document.documentElement.scrollWidth;
  if (scrollWidth !== width) problems.push('scrollWidth ' + scrollWidth + ' != innerWidth ' + width);
  const describe = (el) => el.tagName.toLowerCase() + (el.className && typeof el.className === 'string' ? '.' + el.className.trim().split(/\\s+/).join('.') : '') + ' "' + (el.getAttribute('aria-label') || el.textContent || '').trim().slice(0, 30) + '"';
  const controls = document.querySelectorAll('a[href], button, input, select, textarea, [role=button], [role=slider], [tabindex]:not([tabindex="-1"])');
  let counted = 0;
  for (const el of controls) {
    if (el.closest('[hidden]')) continue;
    const style = getComputedStyle(el);
    if (style.display === 'none' || style.visibility === 'hidden') continue;
    let target = el;
    if (el.matches('input[type=checkbox], input[type=radio]') && el.closest('label')) target = el.closest('label');
    const r = target.getBoundingClientRect();
    if (r.width === 0 && r.height === 0) continue;
    if (r.bottom <= 0) continue; // the skip link, parked above the page until focused
    counted += 1;
    if (r.width < 43.5 || r.height < 43.5) problems.push(describe(el) + ' is ' + Math.round(r.width) + 'x' + Math.round(r.height));
  }
  return { problems, counted };
})()`;

async function checkLayout(page, label) {
  const result = await page.eval(LAYOUT_PROBE);
  check(result.counted > 0, `${label}: no controls found`);
  check(result.problems.length === 0, `${label}: ${result.problems.join('; ')}`);
}

async function settle(page) {
  await page.eval('new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)))');
  await sleep(150);
}

async function route(page, hash) {
  await page.eval(`location.hash = ${JSON.stringify(hash)}`);
  await page.waitFor(`location.hash === ${JSON.stringify(hash)} && document.getElementById('main').children.length > 0`);
  await settle(page);
}

const player = (expression) => `window.marquee.state.player && (${expression})`;

// Shows the player's HUD with a tap on an empty part of the picture (the
// centre holds Play/Pause), unless it is already showing.
async function showHud(page) {
  if (await page.eval(`document.querySelector('.player').classList.contains('hud-visible')`)) return;
  const { width, height } = await page.eval(`({ width: innerWidth, height: innerHeight })`);
  await page.tapAt(width / 2, height * 0.3);
  await page.waitFor(`document.querySelector('.player').classList.contains('hud-visible')`);
}

// One sample of the player: position, state, error and the status line.
async function playerSample(page) {
  return page.eval(`(() => {
    const p = window.marquee.state.player;
    if (!p) return null;
    const d = p.debug();
    return { position: d.position, paused: p.video.paused, error: p.video.error ? p.video.error.message : null,
      mode: d.mode, opens: d.stream ? d.stream.opens : 0, session: d.hlsSession, recoveries: d.recoveries,
      buffered: Array.from({ length: p.video.buffered.length }, (_, i) => [p.video.buffered.start(i), p.video.buffered.end(i)]), readyState: p.video.readyState,
      status: document.querySelector('.player-status').textContent };
  })()`);
}

// No more than about a minute is read in front of the playhead: the
// player's AHEAD_S plus one ten-second fragment and some slack.
function checkReadAhead(sample) {
  const end = sample.buffered.length > 0 ? sample.buffered[sample.buffered.length - 1][1] : 0;
  check(end - sample.position < 80, `read ${(end - sample.position).toFixed(1)} s ahead of ${sample.position.toFixed(1)} s (${JSON.stringify(sample.buffered)})`);
}

// ------------------------------------------------------------ the run

async function main() {
  step = 'library';
  log('building the synthetic library');
  const library = makeLibrary(path.join(work, 'library'));
  const server = await new Server(library).start();
  const tape = await startFakeTapeMachine();
  log(`marquee-server on ${server.url}, Tape Machine stand-in on ${tape.url}`);
  const browser = await launchChromium(args.chromium, path.join(work, 'chromium-profile'));
  const page = await browser.newPage();
  let failed = null;
  try {
    await run(page, server, tape, library);
  } catch (error) {
    failed = error;
    try {
      await page.screenshot(path.join(shots, `failure-${step.replace(/\W+/g, '-')}.png`));
    } catch { /* the page may be gone */ }
  }
  if (page.exceptions.length > 0 && !failed) failed = new Error(`uncaught page exceptions: ${page.exceptions.join('\n')}`);
  if (page.dialogs.length > 0 && !failed) failed = new Error(`unexpected dialogs (script injection?): ${page.dialogs.join(', ')}`);
  await browser.close();
  await tape.close();
  if (server.process.exitCode === null && server.process.signalCode === null) await server.stop();
  if (failed) {
    console.error(`FAILED at step "${step}": ${failed.stack || failed}`);
    console.error(`page console (last 20):\n${page.console.slice(-20).join('\n')}`);
    console.error(`server output (last 3000 chars):\n${server.output.slice(-3000)}`);
    process.exit(1);
  }
  log('all browser checks passed');
}

async function run(page, server, tape, library) {
  // ---------------------------------------------------------- pairing
  step = 'connect and pair';
  await page.viewport(390, 844);
  await page.goto(`${server.url}/`);
  // Every clip here, direct or converted, is H.264 with AAC. A Chromium built
  // without the proprietary codecs (Google's snapshots) plays none of them,
  // so say so here rather than as a stalled player later on.
  const codecs = await page.eval(`({
    direct: document.createElement('video').canPlayType('video/mp4; codecs="avc1.640028,mp4a.40.2"'),
    mse: typeof MediaSource !== 'undefined' && MediaSource.isTypeSupported('video/mp4; codecs="avc1.640028,mp4a.40.2"'),
  })`);
  check(codecs.direct !== '' && codecs.mse,
    `${args.chromium} cannot decode H.264 and AAC (${JSON.stringify(codecs)}); `
    + 'use Google Chrome or a Chromium with the proprietary codecs (cmake -DMARQUEE_CHROMIUM=...)');
  await page.waitFor(`document.querySelector('input[name=server]') && document.querySelector('input[name=server]').value === ${JSON.stringify(server.url)}`,
    { message: 'the connect form, prefilled with this server' });
  await page.screenshot(path.join(shots, 'connect.png'));
  await page.tap('button[type=submit]');
  await page.waitFor(`location.hash === '#/pair'`);
  await page.waitFor('true');
  const deadline = Date.now() + 5000;
  while (server.pairingCodes().length === 0 && Date.now() < deadline) await sleep(100);
  const code = server.pairingCodes().at(-1);
  check(code, 'the server printed a pairing code');
  await page.type('.code-input', code === '000000' ? '111111' : '000000');
  await page.tap('button[type=submit]');
  await page.waitFor(`document.querySelector('.form-error') && /not right/.test(document.querySelector('.form-error').textContent)`, { message: 'a wrong code is refused' });
  await page.type('.code-input', code);
  await page.screenshot(path.join(shots, 'pair.png'));
  await page.tap('button[type=submit]');
  await page.waitFor(`document.querySelectorAll('.profile-button').length === 2`, { message: 'the profile picker' });
  const prefs = JSON.parse(await page.eval(`localStorage.getItem('marquee.v1.prefs')`));
  const token = prefs.servers[0].token;
  check(token && token.startsWith('mq_'), 'the device token is kept');
  const profiles = (await api(server, token, '/api/v1/profiles')).profiles;
  const mainProfile = profiles.find((p) => !p.kids);
  const kidsProfile = profiles.find((p) => p.kids);

  step = 'main profile home';
  await page.tap('.profile-button');
  await page.waitFor(`location.hash === '#/home' && document.querySelectorAll('.row').length >= 3`, { message: 'Home rows' });
  await page.waitFor(`navigator.serviceWorker.controller !== null`, { timeout: 20000, message: 'the service worker controls the page' });
  const ids = await page.eval(`(() => {
    const titles = Object.values(window.marquee.state.snapshot.titles);
    const find = (name) => titles.find((t) => t.title === name || t.episode_title === name);
    return {
      big: find('Big Test Movie').id, another: find('Another Feature').id, mkv: find('Matroska Feature').id,
      cartoon: find('Cartoon Adventure').id, bander: find('Black Mirror Bandersnatch').id,
      evil: find('<img src=x onerror=alert(1)>').id,
      episodes: titles.filter((t) => t.kind === 'episode').sort((a, b) => a.episode - b.episode).map((t) => t.id),
      show: Object.keys(window.marquee.state.snapshot.shows)[0],
    };
  })()`);
  check(ids.episodes.length === 5, 'five episodes in the catalog');
  const catalogText = await page.eval(`JSON.stringify(window.marquee.state.snapshot)`);
  check(!catalogText.includes(library.movies) && !catalogText.includes(work), 'no filesystem path reaches the client');

  // ---------------------------------------------------------- XSS
  step = 'title text is never markup';
  await route(page, '#/movies');
  await page.waitFor(`[...document.querySelectorAll('.card-title')].some((el) => el.textContent === '<img src=x onerror=alert(1)>')`, { message: 'the hostile title rendered as text' });
  check(await page.eval(`document.querySelectorAll('img[src="x"], img[onerror]').length === 0`), 'no injected image element');
  await route(page, `#/title/${ids.evil}`);
  check(await page.eval(`document.querySelector('.details-title').textContent === '<img src=x onerror=alert(1)>'`), 'details title as text');
  await route(page, '#/search?q=onerror');
  await page.waitFor(`document.querySelectorAll('.grid .card').length === 1`);
  check(await page.eval(`document.querySelectorAll('img[src="x"], img[onerror]').length === 0`), 'no injected image in search');
  await sleep(300);
  check(page.dialogs.length === 0, 'no alert ran');

  // ---------------------------------------------------------- layout
  step = 'layout at every size';
  const routes = ['#/home', '#/movies', '#/shows', `#/show/${ids.show}`, `#/title/${ids.big}`, `#/title/${ids.episodes[0]}`,
    '#/search?q=feature', '#/settings', '#/profiles'];
  for (const viewport of VIEWPORTS) {
    await page.viewport(viewport.width, viewport.height);
    for (const hash of routes) {
      await route(page, hash);
      if (hash === '#/profiles') await page.waitFor(`document.querySelectorAll('.profile-button').length === 2`);
      await checkLayout(page, `${viewport.name} ${hash}`);
    }
    await route(page, '#/home');
    await sleep(600);
    await page.screenshot(path.join(shots, `home-${viewport.name}.png`));
    log(`layout ok at ${viewport.name} (${viewport.width}x${viewport.height})`);
  }
  await page.viewport(390, 844);
  await route(page, '#/home');

  step = 'safe areas';
  let insetsApplied = false;
  try {
    await page.send('Emulation.setSafeAreaInsetsOverride', { insets: { top: 47, bottom: 34, left: 0, right: 0 } });
    insetsApplied = true;
  } catch { /* an older Chromium has no override */ }
  if (insetsApplied) {
    await settle(page);
    const insets = await page.eval(`({
      top: parseFloat(getComputedStyle(document.getElementById('topbar')).paddingTop),
      bottom: parseFloat(getComputedStyle(document.getElementById('tabs')).paddingBottom),
      tabsBottom: document.getElementById('tabs').getBoundingClientRect().bottom,
      height: innerHeight,
    })`);
    check(insets.top >= 47, `the top bar clears the notch (padding ${insets.top})`);
    check(insets.bottom >= 34, `the tab bar clears the home indicator (padding ${insets.bottom})`);
    await checkLayout(page, 'safe areas');
    await page.screenshot(path.join(shots, 'safe-area-390.png'));
    await page.send('Emulation.setSafeAreaInsetsOverride', { insets: {} });
  } else {
    const css = await page.eval(`fetch('css/app.css').then((r) => r.text())`);
    check(css.includes('safe-area-inset-bottom') && css.includes('safe-area-inset-top'), 'safe-area insets are in the stylesheet');
    log('safe-area override unavailable; checked the stylesheet instead');
  }

  // ---------------------------------------------------------- direct play
  step = 'direct playback';
  await route(page, `#/title/${ids.big}`);
  await page.tap('.details-actions a.btn-primary');
  await page.waitFor(player(`window.marquee.state.player.video.currentTime > 1.5`), { timeout: 30000, message: 'direct play advancing' });
  check(await page.eval(`window.marquee.state.player.debug().mode === 'direct'`), 'an MP4 plays directly');
  check(await page.eval(`navigator.mediaSession.metadata && navigator.mediaSession.metadata.title === 'Big Test Movie'`), 'lock-screen metadata');
  check(await page.eval(`navigator.mediaSession.playbackState === 'playing'`), 'lock-screen state');
  await showHud(page);
  await checkLayout(page, 'player HUD 390');
  const before = await page.eval(`window.marquee.state.player.debug().position`);
  await page.tap('button[aria-label="Forward 30 seconds"]');
  await page.waitFor(player(`window.marquee.state.player.debug().position > ${before + 25}`), { message: '+30 s' });
  const afterForward = await page.eval(`window.marquee.state.player.debug().position`);
  await page.tap('button[aria-label="Back 10 seconds"]');
  await page.waitFor(player(`window.marquee.state.player.debug().position < ${afterForward - 7}`), { message: '-10 s' });
  // Holding Right past half a second scrubs instead of skipping once.
  const beforeHold = await page.eval(`window.marquee.state.player.debug().position`);
  await page.key('ArrowRight', { holdMs: 1600 });
  await page.waitFor(player(`window.marquee.state.player.debug().position > ${beforeHold + 40}`), { message: 'hold-to-scrub moved more than one skip' });
  // Subtitles: the sidecar, as plain text.
  await page.eval(`window.marquee.state.player.video.currentTime = 5`);
  await page.tap('button[aria-label="Subtitles and audio"]');
  await page.waitFor(`!document.querySelector('.track-menu').hidden`);
  await checkLayout(page, 'track menu 390');
  await page.eval(`[...document.querySelectorAll('.track-menu .menu-item')].find((b) => b.textContent === 'English').click()`);
  await page.waitFor(`document.querySelector('.player-subtitles').textContent.includes('Hello from the subtitles')`, { message: 'the first cue' });
  await page.eval(`window.marquee.state.player.video.currentTime = 45`);
  await page.waitFor(`document.querySelector('.player-subtitles').textContent === 'Still subtitled here'`, { message: 'the second cue, tags stripped' });
  await page.screenshot(path.join(shots, 'playback-direct-subtitles.png'));
  // Back: the menu first, then the HUD, then the player.
  await page.tap('button[aria-label="Subtitles and audio"]');
  await page.waitFor(`!document.querySelector('.track-menu').hidden`);
  await page.key('Escape');
  await page.waitFor(`document.querySelector('.track-menu').hidden`);
  check(await page.eval(`Boolean(window.marquee.state.player)`), 'Back closed only the menu');
  await page.eval(`window.marquee.state.player.video.play()`);
  await showHud(page);
  await page.key('Escape');
  await page.waitFor(`!document.querySelector('.player').classList.contains('hud-visible')`);
  check(await page.eval(`Boolean(window.marquee.state.player)`), 'Back hid only the HUD');
  // A resume point, then leave: it is kept and reaches the server.
  await page.eval(`window.marquee.state.player.video.currentTime = 150`);
  await page.waitFor(player(`window.marquee.state.player.debug().position > 150`));
  await page.key('Escape');
  await page.waitFor(`!window.marquee.state.player && !document.querySelector('.player')`, { message: 'the player closed' });
  await page.waitFor(`location.hash === '#/title/${ids.big}'`, { message: 'back on the details page' });
  let synced = null;
  for (let attempt = 0; attempt < 50 && !synced; attempt += 1) {
    const state = await api(server, token, `/api/v1/profiles/${mainProfile.id}/watch-state`);
    synced = state.entries.find((e) => e.id === ids.big && e.position_ms >= 150000 && !e.watched);
    if (!synced) await sleep(200);
  }
  check(synced, 'the resume point reached the server');
  await page.waitFor(`document.querySelector('.details-actions a.btn-primary').textContent.startsWith('Resume')`, { message: 'Resume offered' });

  // ---------------------------------------------------------- converted
  step = 'converted playback';
  await route(page, `#/title/${ids.mkv}`);
  await page.tap('.details-actions a.btn-primary');
  await page.waitFor(player(`window.marquee.state.player.debug().mode === 'fmp4' && window.marquee.state.player.video.currentTime > 1`), { timeout: 45000, message: 'the MKV playing as a fragmented MP4' });
  // Unbroken for more than half a minute: every second further on, no error.
  let last = await playerSample(page);
  const firstPosition = last.position;
  for (let second = 0; second < 35; second += 1) {
    await sleep(1000);
    const now = await playerSample(page);
    check(!now.error, `no media error at ${now.position.toFixed(1)} s (${now.error})`);
    check(now.position > last.position + 0.5 && now.position < last.position + 2, `playback advanced steadily (${last.position.toFixed(2)} -> ${now.position.toFixed(2)})`);
    checkReadAhead(now);
    last = now;
  }
  check(last.position - firstPosition > 30, `more than 30 s played (${firstPosition.toFixed(1)} -> ${last.position.toFixed(1)})`);
  // A pause longer than the server's idle limit (20 s here), then on from
  // the same place.
  await page.eval(`window.marquee.state.player.video.pause()`);
  const pausedAt = (await playerSample(page)).position;
  await sleep(25000);
  const afterPause = await playerSample(page);
  check(Math.abs(afterPause.position - pausedAt) < 0.05 && !afterPause.error, `the pause held its place (${pausedAt} -> ${afterPause.position}, ${afterPause.error})`);
  await page.eval(`window.marquee.state.player.video.play()`);
  await page.waitFor(player(`window.marquee.state.player.debug().position > ${pausedAt + 2}`), { message: 'playback carried on after the pause' });
  const resumed = await playerSample(page);
  check(resumed.position < pausedAt + 5 && !resumed.error, `resumed where it paused (${pausedAt.toFixed(1)} -> ${resumed.position.toFixed(1)})`);
  // The same stream well past its first minute, at four times the speed to
  // keep the run short (review round 3: once what lay behind playback was
  // dropped, the stream lost track of how far it had read and read the rest
  // of the film at once). Read-ahead stays within the limit at every sample.
  await page.eval(`window.marquee.state.player.video.playbackRate = 4`);
  let fast = resumed;
  for (let second = 0; second < 18; second += 1) {
    await sleep(1000);
    const now = await playerSample(page);
    check(!now.error, `no media error at ${now.position.toFixed(1)} s (${now.error})`);
    check(now.position > fast.position + 1.5, `fast playback advanced (${fast.position.toFixed(2)} -> ${now.position.toFixed(2)}, ${JSON.stringify(now.buffered)})`);
    checkReadAhead(now);
    fast = now;
  }
  await page.eval(`window.marquee.state.player.video.playbackRate = 1`);
  check(fast.position > 90, `one stream played past its first minute (${fast.position.toFixed(1)} s)`);
  check(fast.opens === resumed.opens, `still the first stream (${resumed.opens} -> ${fast.opens} opened)`);
  check(fast.buffered[0][0] > 20, `what lies behind playback was dropped (${JSON.stringify(fast.buffered)})`);
  // Back 10 seconds lands in what is kept behind playback: no new stream.
  await showHud(page);
  await page.tap('button[aria-label="Back 10 seconds"]');
  await page.waitFor(player(`window.marquee.state.player.debug().position < ${fast.position - 7}`), { message: '-10 s past the first minute' });
  const minus10 = await playerSample(page);
  await page.waitFor(player(`window.marquee.state.player.debug().position > ${minus10.position + 2}`), { timeout: 10000, message: 'playing after -10 s' });
  const afterMinus10 = await playerSample(page);
  check(afterMinus10.opens === fast.opens, `-10 s needed no new stream (${fast.opens} -> ${afterMinus10.opens})`);
  checkReadAhead(afterMinus10);
  // A skip back behind what is kept opens a stream there and plays on.
  const behind = Math.max(1, Math.floor(afterMinus10.buffered[0][0] - 20));
  await page.eval(`window.marquee.state.player.video.currentTime = ${behind}`);
  await page.waitFor(player(`window.marquee.state.player.debug().position > ${behind + 2}`), { timeout: 15000, message: `playing after the skip back to ${behind} s` });
  const backBehind = await playerSample(page);
  check(backBehind.position < behind + 6 && backBehind.opens === afterMinus10.opens + 1, `the skip back behind the buffer opened one stream and landed (${backBehind.position.toFixed(2)}, ${backBehind.opens} opened)`);
  // Skip forward past what is buffered, then back into the older range:
  // playback runs on across that range's end (review round 2: it waited
  // there for the forward stream to read the rest of the film).
  const current = await playerSample(page);
  const startRange = current.buffered.find(([start, end]) => current.position >= start && current.position <= end);
  check(startRange, `the playhead is in a buffered range (${JSON.stringify(current.buffered)})`);
  const forward = Math.ceil(startRange[1] + 12);
  await page.eval(`window.marquee.state.player.video.currentTime = ${forward}`);
  await page.waitFor(player(`window.marquee.state.player.debug().position > ${forward + 1}`), { timeout: 20000, message: `playing after the skip to ${forward} s` });
  const ahead = await playerSample(page);
  check(ahead.position < forward + 4, `the skip landed at ${forward} s (${ahead.position.toFixed(2)})`);
  const older = ahead.buffered.filter(([, end]) => end < forward - 5).pop();
  const fed = ahead.buffered.find(([start, end]) => ahead.position >= start && ahead.position <= end);
  check(older && fed, `an older range behind the skip (${JSON.stringify(ahead.buffered)})`);
  // A seek to just before the start of a range plays on (review round 2:
  // it hung for good), without a new stream.
  await page.eval(`window.marquee.state.player.video.currentTime = ${fed[0] - 0.1}`);
  await page.waitFor(player(`window.marquee.state.player.debug().position > ${fed[0] + 1}`), { timeout: 10000, message: `playing on from 0.1 s before the range at ${fed[0].toFixed(2)}` });
  check((await playerSample(page)).opens === ahead.opens, 'no new stream for a seek just before a range');
  const backTo = Math.max(older[0] + 0.5, older[1] - 6);
  await page.eval(`window.marquee.state.player.video.currentTime = ${backTo}`);
  await page.waitFor(player(`window.marquee.state.player.debug().position > ${backTo + 0.5}`), { timeout: 10000, message: `playing after the skip back to ${backTo.toFixed(2)}` });
  let crossing = await playerSample(page);
  for (let second = 0; second < 12; second += 1) {
    await sleep(1000);
    const now = await playerSample(page);
    check(!now.error, `no media error at ${now.position.toFixed(1)} s (${now.error})`);
    check(now.position > crossing.position + 0.5, `playback ran on across the older range's end at ${older[1].toFixed(2)} (${crossing.position.toFixed(2)} -> ${now.position.toFixed(2)}, ${JSON.stringify(now.buffered)})`);
    checkReadAhead(now);
    crossing = now;
  }
  check(crossing.position > older[1] + 3, `past the older range's end (${crossing.position.toFixed(2)})`);
  // A seek past what is buffered starts a new stream there, and lands there.
  const opensBefore = crossing.opens;
  await page.eval(`window.marquee.state.player.video.currentTime = 300`);
  await page.waitFor(player(`window.marquee.state.player.debug().position > 300.5`), { timeout: 20000, message: 'playing after the seek to 300 s' });
  const landed = await playerSample(page);
  check(landed.opens > opensBefore, 'the seek opened a new stream');
  check(landed.position < 303 && !landed.error, `the seek landed at 300 s (${landed.position.toFixed(2)})`);
  await showHud(page);
  await page.tap('button[aria-label="Back 10 seconds"]');
  await page.waitFor(player(`window.marquee.state.player.debug().position < 295`), { message: '-10 s' });
  await page.waitFor(player(`!window.marquee.state.player.video.paused && window.marquee.state.player.debug().position > 291.5`), { timeout: 20000, message: 'playing after -10 s' });
  const back = await playerSample(page);
  check(back.position > 290 && back.position < 296 && !back.error, `-10 s landed near 291 s (${back.position.toFixed(2)})`);
  await showHud(page);
  await page.screenshot(path.join(shots, 'playback-converted.png'));
  // The other audio track: the server's stream carries it from here on.
  await page.tap('button[aria-label="Subtitles and audio"]');
  await page.waitFor(`document.querySelectorAll('.track-menu .menu-item').length === 3`, { message: 'Off, plus two audio tracks' });
  const beforeSwitch = (await playerSample(page)).position;
  await page.eval(`[...document.querySelectorAll('.track-menu .menu-item')].find((b) => b.textContent.startsWith('spa')).click()`);
  await page.waitFor(player(`window.marquee.state.player.debug().audioIndex === 1 && !window.marquee.state.player.video.paused && window.marquee.state.player.debug().position > ${beforeSwitch + 0.5}`), { timeout: 45000, message: 'the second audio track playing' });
  check((await playerSample(page)).position < beforeSwitch + 5, 'the audio switch kept the place');
  await showHud(page);
  await page.tap('button[aria-label="Back"]');
  await page.waitFor(`!window.marquee.state.player`);
  for (let attempt = 0; attempt < 50 && server.encoders().length > 0; attempt += 1) await sleep(200);
  check(server.encoders().length === 0, `no encoder left after leaving the player (${server.encoders().join(',')})`);

  // ---------------------------------------------------------- HLS
  // Where the browser has no MSE (older iPhones) the player uses HLS. A
  // paused HLS player keeps its session alive past the idle limit, and a
  // session the server dropped is started again where it stood. Chromium's
  // own HLS treats a growing playlist as live, so only this is checked here.
  step = 'a paused HLS player keeps its stream';
  await page.eval(`localStorage.setItem('marquee.debug.stream', 'hls')`);
  await route(page, `#/title/${ids.mkv}`);
  await page.tap('.details-actions a.btn-primary');
  await page.waitFor(player(`window.marquee.state.player.debug().mode === 'hls' && window.marquee.state.player.video.currentTime > 0.3`), { timeout: 45000, message: 'HLS playing' });
  await page.eval(`window.marquee.state.player.video.pause()`);
  const hls = await playerSample(page);
  await sleep(28000);
  check(existsSync(path.join(dataRoot, 'cache', 'hls', hls.session)), 'the paused player\'s HLS session outlived the idle limit');
  const stillPaused = await playerSample(page);
  check(stillPaused.session === hls.session && !stillPaused.error, `the paused HLS player is intact (${stillPaused.error})`);
  // The server drops the session; playing again starts a new one.
  const dropped = await fetch(`${server.url}/api/v1/stream/${ids.mkv}/hls/${hls.session}`, { method: 'DELETE', headers: { Authorization: `Bearer ${token}` } });
  check(dropped.status === 200, `the session was dropped (${dropped.status})`);
  await page.eval(`window.marquee.state.player.video.play().catch(() => {})`);
  await page.waitFor(player(`window.marquee.state.player.debug().hlsSession !== '' && window.marquee.state.player.debug().hlsSession !== ${JSON.stringify(hls.session)}`), { timeout: 20000, message: 'a new HLS session after the old one was dropped' });
  check((await playerSample(page)).recoveries >= 1, 'the player recovered the stream');
  await page.eval(`localStorage.removeItem('marquee.debug.stream')`);
  await showHud(page);
  await page.tap('button[aria-label="Back"]');
  await page.waitFor(`!window.marquee.state.player`);
  for (let attempt = 0; attempt < 50 && server.encoders().length > 0; attempt += 1) await sleep(200);
  check(server.encoders().length === 0, `no encoder left after leaving the HLS player (${server.encoders().join(',')})`);

  // ---------------------------------------------------------- next episode
  step = 'Next Episode and Still Watching';
  await route(page, `#/show/${ids.show}`);
  await page.tap('.details-actions a.btn-primary');
  await page.waitFor(player(`window.marquee.state.player.video.currentTime > 0.5`), { timeout: 30000 });
  for (let advance = 1; advance <= 3; advance += 1) {
    await page.eval(`(() => { const v = window.marquee.state.player.video; v.currentTime = v.duration - 0.5; return true; })()`);
    await page.waitFor(`!document.querySelector('.next-card').hidden && document.querySelector('.next-card').dataset.kind === 'next'`, { message: `the Next Episode card (${advance})` });
    if (advance === 1) await page.screenshot(path.join(shots, 'next-episode.png'));
    await page.waitFor(`location.hash === '#/play/${ids.episodes[advance]}'`, { timeout: 20000, message: `autoplay into episode ${advance + 1}` });
    // The new episode's own file, not the last frames of the one before.
    await page.waitFor(player(`window.marquee.state.player.video.currentSrc.includes('${ids.episodes[advance]}') && window.marquee.state.player.video.currentTime > 0.3`), { timeout: 20000 });
  }
  await page.eval(`(() => { const v = window.marquee.state.player.video; v.currentTime = v.duration - 0.5; return true; })()`);
  await page.waitFor(`!document.querySelector('.next-card').hidden && document.querySelector('.next-card').dataset.kind === 'still-watching'`, { timeout: 20000, message: 'Are you still watching?' });
  await sleep(11000);
  check(await page.eval(`location.hash === '#/play/${ids.episodes[3]}'`), 'no autoplay past the question');
  await page.screenshot(path.join(shots, 'still-watching.png'));
  await page.eval(`[...document.querySelectorAll('.next-card button')].find((b) => b.textContent === 'Continue').click()`);
  await page.waitFor(`location.hash === '#/play/${ids.episodes[4]}'`);
  await showHud(page);
  await page.tap('button[aria-label="Back"]');
  await page.waitFor(`!window.marquee.state.player`);

  // ---------------------------------------------------------- story
  step = 'branching film';
  const firstChoice = story.segments['1A'].moments.find((m) => m.kind === 'choice');
  await route(page, `#/title/${ids.bander}`);
  check(await page.eval(`Boolean(document.querySelector('.story-note'))`), 'the details page says it is interactive');
  await page.tap('.details-actions a.btn-primary');
  await page.waitFor(player(`window.marquee.state.player.debug().story === '1A' && window.marquee.state.player.video.currentTime > 0.2`), { timeout: 30000, message: 'story mode at 1A' });
  await page.eval(`window.marquee.state.player.video.currentTime = ${(firstChoice.display + 500) / 1000}`);
  await page.waitFor(`!document.querySelector('.story-overlay').hidden && document.querySelectorAll('.story-choice').length === 2`, { timeout: 15000, message: 'the cereal choice' });
  const labels = await page.eval(`[...document.querySelectorAll('.story-choice')].map((b) => b.textContent)`);
  check(labels.join('|') === 'SUGAR PUFFS|FROSTIES', `choice labels ${labels}`);
  await page.screenshot(path.join(shots, 'story-choice.png'));
  await page.tap('.story-choice[data-index="1"]');
  await page.waitFor(`document.querySelector('.story-overlay').hidden`, { message: 'the choice was taken' });
  await page.eval(`window.marquee.state.player.video.currentTime = ${(story.segments['1A'].end - 600) / 1000}`);
  await page.waitFor(player(`window.marquee.state.player.debug().story === '1D' && window.marquee.state.player.debug().position > 5440`), { timeout: 20000, message: 'FROSTIES jumped to 1D' });
  await showHud(page);
  await page.tap('button[aria-label="Back"]');
  await page.waitFor(`!window.marquee.state.player`);
  await route(page, `#/title/${ids.bander}`);
  await page.tap('.details-actions a.btn-primary');
  await page.waitFor(player(`window.marquee.state.player.debug().story === '1D' && window.marquee.state.player.debug().position > 5440`), { timeout: 30000, message: 'the story resumes at 1D for this profile' });
  await showHud(page);
  await page.tap('button[aria-label="Back"]');
  await page.waitFor(`!window.marquee.state.player`);

  // ---------------------------------------------------------- kids
  step = 'the Kids profile';
  await route(page, '#/profiles');
  await page.waitFor(`document.querySelectorAll('.profile-button').length === 2`);
  await page.eval(`[...document.querySelectorAll('.profile-button')].find((b) => b.textContent.includes('Kids')).click()`);
  await page.waitFor(`location.hash === '#/home' && document.body.classList.contains('kids') && window.marquee.state.snapshot.cursor`, { message: 'Kids home' });
  await page.waitFor(`document.querySelectorAll('.row .card').length > 0`);
  const seen = await page.eval(`[...new Set([...document.querySelectorAll('[data-id]')].map((el) => el.dataset.id))]`);
  check(seen.length > 0 && seen.every((id) => id === ids.cartoon), `Kids home shows only Kids titles (${seen})`);
  check(await page.eval(`Object.keys(window.marquee.state.snapshot.titles).join() === ${JSON.stringify(ids.cartoon)}`), 'the Kids offline copy holds only Kids titles');
  check(await page.eval(`![...document.querySelectorAll('.tab')].some((t) => t.textContent === 'Cloud')`), 'no Cloud tab for Kids');
  await page.screenshot(path.join(shots, 'kids-home.png'));
  for (const hash of [`#/title/${ids.big}`, `#/play/${ids.big}`, `#/show/${ids.show}`]) {
    await route(page, hash);
    check(await page.eval(`document.querySelector('.page-title') && document.querySelector('.page-title').textContent === 'Not here' && !window.marquee.state.player`), `${hash} is not reachable from Kids`);
  }
  await route(page, '#/search?q=big');
  await page.waitFor(`document.querySelector('.empty') && document.querySelector('.empty').textContent === 'No matches.'`);
  await route(page, '#/home');
  await page.tap('.play-something');
  await page.waitFor(player(`window.marquee.state.player.video.currentTime > 0.3`), { timeout: 30000, message: 'Play Something played' });
  check(await page.eval(`location.hash === '#/play/${ids.cartoon}'`), 'Play Something chose the only Kids movie');
  await showHud(page);
  await page.tap('button[aria-label="Back"]');
  await page.waitFor(`!window.marquee.state.player`);
  const kidsCatalog = await api(server, token, '/api/v1/catalog', { headers: { 'X-Marquee-Profile': kidsProfile.id } });
  check(kidsCatalog.titles.length === 1 && kidsCatalog.titles[0].id === ids.cartoon, 'the server filters for the Kids profile too');

  // ---------------------------------------------------------- cloud
  step = 'Tape Machine and the Cloud tab';
  await route(page, '#/connect');
  await page.type('input[name=server]', tape.url);
  await page.tap('button[type=submit]');
  await page.waitFor(`location.hash === '#/pair'`);
  await page.type('.code-input', tape.code);
  await page.tap('button[type=submit]');
  await page.waitFor(`document.querySelectorAll('.profile-button').length === 2`);
  await page.eval(`[...document.querySelectorAll('.profile-button')].find((b) => b.textContent.includes('Grown-up')).click()`);
  await page.waitFor(`[...document.querySelectorAll('.tab')].some((t) => t.textContent === 'Cloud')`, { message: 'the Cloud tab' });
  await route(page, '#/cloud');
  await page.type('.search-input', 'found');
  await page.tap('.search-form button[type=submit]');
  await page.waitFor(`[...document.querySelectorAll('.list-title')].some((el) => el.textContent === 'Found Film')`);
  await page.eval(`[...document.querySelectorAll('.list-row')].find((row) => row.textContent.includes('Found Film')).querySelector('button').click()`);
  await page.waitFor(`[...document.querySelectorAll('.list-meta')].some((el) => /downloading · [3-9]0%/.test(el.textContent))`, { timeout: 15000, message: 'the queue shows the job advancing' });
  check(tape.requests.length === 1 && tape.requests[0].title === 'Found Film', 'the request reached Tape Machine');
  for (const viewport of [VIEWPORTS[0], VIEWPORTS[2], VIEWPORTS[4]]) {
    await page.viewport(viewport.width, viewport.height);
    await settle(page);
    await checkLayout(page, `cloud ${viewport.name}`);
  }
  await page.viewport(390, 844);
  await page.screenshot(path.join(shots, 'cloud.png'));
  await page.eval(`document.querySelector('button[aria-label="Cancel Found Film"]').click()`);
  await page.waitFor(`[...document.querySelectorAll('.list-meta')].some((el) => el.textContent.startsWith('cancelled'))`, { message: 'the job cancelled' });
  check(tape.cancelled.includes('job-1'), 'the cancel reached Tape Machine');
  // A Kids profile on the same Tape Machine has no Cloud tab.
  await route(page, '#/profiles');
  await page.eval(`[...document.querySelectorAll('.profile-button')].find((b) => b.textContent.includes('Little')).click()`);
  await page.waitFor(`location.hash === '#/home' && document.body.classList.contains('kids')`);
  check(await page.eval(`![...document.querySelectorAll('.tab')].some((t) => t.textContent === 'Cloud')`), 'no Cloud tab for a Kids profile on Tape Machine');
  await page.eval(`location.hash = '#/cloud'`);
  await page.waitFor(`location.hash === '#/home'`, { message: 'the Cloud route sends Kids home' });
  // Back to the Marquee server, which remembers its profile.
  await route(page, '#/settings');
  await page.eval(`[...document.querySelectorAll('.list-row')].find((row) => row.textContent.includes('Living Room')).querySelector('button').click()`);
  await page.waitFor(`window.marquee.state.server && window.marquee.state.server.url === ${JSON.stringify(server.url)} && location.hash === '#/home'`);
  await page.waitFor(`window.marquee.state.profile && window.marquee.state.profile.id === ${JSON.stringify(kidsProfile.id)}`);
  await route(page, '#/profiles');
  await page.eval(`[...document.querySelectorAll('.profile-button')].find((b) => b.textContent.includes('Main')).click()`);
  await page.waitFor(`location.hash === '#/home' && !document.body.classList.contains('kids') && Object.keys(window.marquee.state.snapshot.titles).length > 5`);

  // ---------------------------------------------------------- offline
  step = 'offline reload';
  check(server.encoders().length === 0, 'no encoder running before the server stops');
  const exitCode = await server.stop();
  check(exitCode === 0, `the server stopped cleanly (${exitCode})`);
  check(server.encoders().length === 0, 'no encoder outlived the server');
  await page.reload();
  await page.waitFor(`document.querySelectorAll('.row').length >= 3`, { timeout: 20000, message: 'the saved library after an offline reload' });
  await page.waitFor(`[...document.querySelectorAll('.notice')].some((n) => n.textContent.includes("Can't reach"))`, { timeout: 20000, message: 'the unreachable notice' });
  await page.screenshot(path.join(shots, 'offline-reload.png'));
  await checkLayout(page, 'offline home 390');
  await route(page, `#/title/${ids.another}`);
  await page.waitFor(`[...document.querySelectorAll('.details-actions button')].some((b) => b.textContent === 'Mark Watched')`);
  await page.eval(`[...document.querySelectorAll('.details-actions button')].find((b) => b.textContent === 'Mark Watched').click()`);
  await page.waitFor(`window.marquee.state.progress[${JSON.stringify(ids.another)}] && window.marquee.state.progress[${JSON.stringify(ids.another)}].dirty === true`, { message: 'kept locally while offline' });
  await page.reload();
  await page.waitFor(`window.marquee.state.progress[${JSON.stringify(ids.another)}] && window.marquee.state.progress[${JSON.stringify(ids.another)}].watched === true`, { timeout: 20000, message: 'offline progress survives a reload' });
  // The unreachable notice moves the page when it appears; tap once the
  // page has settled under it.
  await page.waitFor(`[...document.querySelectorAll('.notice')].some((n) => n.textContent.includes("Can't reach")) && document.querySelector('a[href="#/play/${ids.another}"]')`, { timeout: 20000, message: 'the details page under the unreachable notice' });
  await settle(page);
  await sleep(500);
  await page.tap(`a[href="#/play/${ids.another}"]`);
  await page.waitFor(`document.querySelector('.player-status') && /can’t be reached/.test(document.querySelector('.player-status').textContent)`, { message: 'playing offline explains itself' });
  await page.key('Escape');
  await page.key('Escape');
  await page.waitFor(`!window.marquee.state.player`);

  step = 'progress made offline reaches the server';
  await server.start();
  await page.eval(`window.marquee.refresh()`);
  let delivered = null;
  for (let attempt = 0; attempt < 50 && !delivered; attempt += 1) {
    const state = await api(server, token, `/api/v1/profiles/${mainProfile.id}/watch-state`);
    delivered = state.entries.find((e) => e.id === ids.another && e.watched);
    if (!delivered) await sleep(200);
  }
  check(delivered, 'the offline Mark Watched reached the server');
  await page.waitFor(`![...document.querySelectorAll('.notice')].some((n) => n.textContent.includes("Can't reach"))`, { message: 'the notice goes when the server is back' });

  // ---------------------------------------------------------- damaged storage
  step = 'a damaged offline catalog is refetched';
  const catalogKey = await page.eval(`'server:' + window.marquee.state.server.id + ':catalog:' + window.marquee.state.profile.id`);
  await page.eval(`window.marquee.state.kv.set(${JSON.stringify(catalogKey)}, { titles: 'garbage' })`);
  await route(page, '#/home');
  await page.reload();
  await page.waitFor(`document.querySelectorAll('.row').length >= 3 && Object.keys(window.marquee.state.snapshot.titles).length > 5`, { timeout: 20000, message: 'the catalog came back' });

  step = 'damaged settings reset';
  await page.eval(`localStorage.setItem('marquee.v1.prefs', '{broken')`);
  await page.reload();
  await page.waitFor(`location.hash === '#/connect' && [...document.querySelectorAll('.notice')].some((n) => n.textContent.includes('damaged'))`, { timeout: 20000, message: 'the reset is explained' });
  await page.screenshot(path.join(shots, 'storage-recovered.png'));

  // ---------------------------------------------------------- crash
  // A server killed outright while a client holds a stream open (and does
  // not read it) leaves no ffmpeg behind (review round 2).
  step = 'a crashed server leaves no encoder';
  const held = await fetch(`${server.url}/api/v1/stream/${ids.mkv}/fmp4`, { headers: { Authorization: `Bearer ${token}` } });
  check(held.status === 200, `the stream opened (${held.status})`);
  let encoders = [];
  for (let attempt = 0; attempt < 50 && encoders.length === 0; attempt += 1) {
    encoders = server.encoders();
    if (encoders.length === 0) await sleep(200);
  }
  check(encoders.length === 1, `one encoder for the unread stream (${encoders.join(',')})`);
  const killed = new Promise((resolve) => server.process.once('exit', resolve));
  server.process.kill('SIGKILL');
  await killed;
  for (let attempt = 0; attempt < 50 && server.encoders().length > 0; attempt += 1) await sleep(100);
  check(server.encoders().length === 0, `no encoder outlived the killed server (${server.encoders().join(',')})`);
  held.body.cancel().catch(() => {});
}

main().catch((error) => {
  console.error(error);
  process.exit(1);
});
