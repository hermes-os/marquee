// Local storage that can fail: damaged preferences, a database that will not
// open, a full quota. The client must recover and say so, never throw.

import assert from 'node:assert/strict';
import test from 'node:test';
import { ApiClient, ApiError, deviceName, normalizeServerUrl } from '../../../web/js/api.js';
import { KeyValueStore, isQuotaError, loadPrefs, onStorageNotice, savePrefs } from '../../../web/js/store.js';

class MemoryStorage {
  constructor(entries = {}, { quotaAfter = Infinity } = {}) {
    this.map = new Map(Object.entries(entries));
    this.quotaAfter = quotaAfter;
  }
  getItem(key) { return this.map.has(key) ? this.map.get(key) : null; }
  setItem(key, value) {
    if (String(value).length > this.quotaAfter) {
      const error = new Error('full');
      error.name = 'QuotaExceededError';
      throw error;
    }
    this.map.set(key, String(value));
  }
  removeItem(key) { this.map.delete(key); }
}

const brokenIndexedDB = {
  open() { throw new Error('IndexedDB is broken'); },
  deleteDatabase() {
    const request = {};
    setTimeout(() => request.onsuccess && request.onsuccess(), 0);
    return request;
  },
};

test('damaged preferences reset to the defaults and say so', () => {
  const notices = [];
  const stop = onStorageNotice((message) => notices.push(message));
  for (const raw of ['{not json', '[]', '{"servers": "nope"}', 'null']) {
    const storage = new MemoryStorage({ 'marquee.v1.prefs': raw });
    const prefs = loadPrefs(storage);
    assert.deepEqual(prefs.servers, []);
    assert.equal(storage.getItem('marquee.v1.prefs'), null);
  }
  stop();
  assert.equal(notices.length, 4);
});

test('preferences keep only servers that look like servers', () => {
  const storage = new MemoryStorage({
    'marquee.v1.prefs': JSON.stringify({
      servers: [
        { id: 'a', url: 'http://media.local:8420', token: 't' },
        { id: 'b', url: 'javascript:alert(1)', token: 't' },
        { id: 'c', url: 'https://tunnel.example.com' },
      ],
      activeServerId: 'gone',
    }),
  });
  const prefs = loadPrefs(storage);
  assert.deepEqual(prefs.servers.map((s) => s.id), ['a']);
  assert.equal(prefs.activeServerId, 'a');
});

test('a full quota on preferences is reported, not thrown', () => {
  const notices = [];
  const stop = onStorageNotice((message) => notices.push(message));
  assert.equal(savePrefs({ servers: [] }, new MemoryStorage({}, { quotaAfter: 2 })), false);
  stop();
  assert.match(notices[0], /out of storage/);
});

test('without IndexedDB the store falls back to localStorage, then memory', async () => {
  const notices = [];
  const stop = onStorageNotice((message) => notices.push(message));
  const local = new MemoryStorage();
  const store = new KeyValueStore({ indexedDB: brokenIndexedDB, localStorage: local, caches: null });
  assert.equal(await store.set('catalog', { titles: {} }), true);
  assert.deepEqual(await store.get('catalog'), { titles: {} });
  assert.ok(local.getItem('marquee.v1.kv.catalog'));

  const full = new KeyValueStore({ indexedDB: null, localStorage: new MemoryStorage({}, { quotaAfter: 5 }), caches: null });
  assert.equal(await full.set('catalog', { big: 'x'.repeat(100) }), false);
  // Still there for this session.
  assert.deepEqual(await full.get('catalog'), { big: 'x'.repeat(100) });
  stop();
  assert.ok(notices.some((m) => /Storage is full/.test(m)));
});

test('a corrupt stored value reads as missing and is removed', async () => {
  const local = new MemoryStorage({ 'marquee.v1.kv.catalog': '{broken' });
  const store = new KeyValueStore({ indexedDB: null, localStorage: local, caches: null });
  assert.equal(await store.get('catalog'), undefined);
  assert.equal(local.getItem('marquee.v1.kv.catalog'), null);
});

test('quota errors are recognised in their browser spellings', () => {
  assert.ok(isQuotaError({ name: 'QuotaExceededError' }));
  assert.ok(isQuotaError({ name: 'NS_ERROR_DOM_QUOTA_REACHED' }));
  assert.ok(isQuotaError({ code: 22 }));
  assert.ok(!isQuotaError(new Error('other')));
});

test('server addresses normalise for LAN, Tailscale and tunnels', () => {
  assert.equal(normalizeServerUrl('media.local:8420'), 'http://media.local:8420');
  assert.equal(normalizeServerUrl(' 198.51.100.7:8420/ '), 'http://198.51.100.7:8420');
  assert.equal(normalizeServerUrl('https://tunnel.example.com/marquee/'), 'https://tunnel.example.com/marquee');
  assert.throws(() => normalizeServerUrl(''), ApiError);
  assert.throws(() => normalizeServerUrl('ftp://x'), ApiError);
  assert.throws(() => normalizeServerUrl('javascript:alert(1)'), ApiError);
  assert.throws(() => normalizeServerUrl('http://user:pass@host'), ApiError);
});

test('device names come from the platform', () => {
  assert.equal(deviceName({ userAgent: 'Mozilla/5.0 (iPhone; CPU iPhone OS 18_0 like Mac OS X)' }), 'iPhone');
  assert.equal(deviceName({ userAgent: 'Mozilla/5.0 (Linux; Android 15; Pixel) Mobile' }), 'Android phone');
  assert.equal(deviceName({ userAgent: 'Mozilla/5.0 (Macintosh)', maxTouchPoints: 5 }), 'iPad');
});

test('a dead server fails fast as unreachable, and answers become errors with codes', async () => {
  const hanging = (url, { signal }) => new Promise((resolve, reject) => {
    signal.addEventListener('abort', () => reject(Object.assign(new Error('aborted'), { name: 'AbortError' })));
  });
  const started = Date.now();
  const client = new ApiClient({ url: 'http://192.0.2.1:8420', token: 't' }, { fetchImpl: hanging });
  await assert.rejects(client.request('/api/v1/health', { timeout: 200 }), (error) => error.unreachable === true);
  assert.ok(Date.now() - started < 2000);

  const refusing = async () => new Response(JSON.stringify({ error: 'library_loading', message: 'Wait' }), {
    status: 503, headers: { 'Retry-After': '2' },
  });
  const loading = new ApiClient({ url: 'http://x', token: 't' }, { fetchImpl: refusing });
  await assert.rejects(loading.catalog(), (error) => error.code === 'library_loading' && error.retryAfter === 2 && !error.unreachable);

  let seen = null;
  const recording = async (url, init) => {
    seen = { url, init };
    return new Response('{}', { status: 200 });
  };
  await new ApiClient({ url: 'http://x', token: 'secret' }, { profileId: 'p1', fetchImpl: recording }).catalog('e.5');
  assert.equal(seen.url, 'http://x/api/v1/catalog?cursor=e.5');
  assert.equal(seen.init.headers.Authorization, 'Bearer secret');
  assert.equal(seen.init.headers['X-Marquee-Profile'], 'p1');
  assert.equal(seen.init.credentials, 'omit');
});
