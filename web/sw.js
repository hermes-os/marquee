// Marquee's service worker: the app shell for offline launch, artwork
// cache-first (it rarely changes and is the bulk of what a phone downloads),
// and the last full catalog snapshot per server and profile as a fallback
// when the app's own offline copy is gone and the server cannot be reached.
// Streams, progress and everything else go straight to the network.

const VERSION = 'v3';
const SHELL_CACHE = `marquee-shell-${VERSION}`;
const ARTWORK_CACHE = 'marquee-art-v1';
const CATALOG_CACHE = 'marquee-catalog-v1';
const SHELL = [
  './',
  'index.html',
  'manifest.webmanifest',
  'css/app.css',
  'js/app.js',
  'js/api.js',
  'js/fmp4.js',
  'js/library.js',
  'js/player.js',
  'js/store.js',
  'js/story.js',
  'js/ui.js',
  'icons/favicon-16.png',
  'icons/favicon-32.png',
  'icons/icon-192.png',
  'icons/icon-512.png',
  'icons/maskable-512.png',
  'icons/apple-touch-icon.png',
  'icons/play-mark.svg',
];
const NAVIGATION_TIMEOUT_MS = 4000;

self.addEventListener('install', (event) => {
  event.waitUntil(caches.open(SHELL_CACHE)
    .then((cache) => cache.addAll(SHELL.map((path) => new Request(path, { cache: 'no-cache' }))))
    .then(() => self.skipWaiting()));
});

self.addEventListener('activate', (event) => {
  event.waitUntil(caches.keys()
    .then((keys) => Promise.all(keys
      .filter((key) => key.startsWith('marquee-shell-') && key !== SHELL_CACHE)
      .map((key) => caches.delete(key))))
    .then(() => self.clients.claim()));
});

function withTimeout(promise, ms) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('timeout')), ms);
    promise.then((value) => { clearTimeout(timer); resolve(value); }, (error) => { clearTimeout(timer); reject(error); });
  });
}

async function navigation(request) {
  try {
    const response = await withTimeout(fetch(request), NAVIGATION_TIMEOUT_MS);
    if (response.ok) {
      const cache = await caches.open(SHELL_CACHE);
      cache.put('index.html', response.clone());
    }
    return response;
  } catch {
    const cached = await caches.match('index.html', { cacheName: SHELL_CACHE });
    return cached || Response.error();
  }
}

async function shellAsset(request) {
  const cache = await caches.open(SHELL_CACHE);
  const cached = await cache.match(request, { ignoreSearch: true });
  const refresh = fetch(request).then((response) => {
    if (response.ok) cache.put(request, response.clone());
    return response;
  }).catch(() => null);
  if (cached) return cached;
  const fresh = await refresh;
  return fresh || Response.error();
}

async function artwork(request) {
  const cache = await caches.open(ARTWORK_CACHE);
  const cached = await cache.match(request.url);
  if (cached) return cached;
  const response = await fetch(request);
  if (response.ok) {
    try {
      await cache.put(request.url, response.clone());
    } catch {
      // Out of room: the image still shows, it just is not kept.
    }
  }
  return response;
}

async function catalogSnapshot(request) {
  // Keyed by profile in the query: the Cache API ignores a fragment.
  const key = `${request.url}?marquee-profile=${encodeURIComponent(request.headers.get('X-Marquee-Profile') || '')}`;
  const cache = await caches.open(CATALOG_CACHE);
  try {
    const response = await fetch(request);
    if (response.ok) {
      try {
        await cache.put(key, response.clone());
      } catch { /* out of room */ }
    }
    return response;
  } catch (error) {
    const cached = await cache.match(key);
    if (cached) return cached;
    throw error;
  }
}

self.addEventListener('fetch', (event) => {
  const { request } = event;
  if (request.method !== 'GET') return;
  const url = new URL(request.url);
  if (url.pathname.includes('/api/v1/artwork/')) {
    event.respondWith(artwork(request));
    return;
  }
  if (url.pathname.endsWith('/api/v1/catalog') && !url.searchParams.has('cursor')) {
    event.respondWith(catalogSnapshot(request));
    return;
  }
  if (url.origin !== self.location.origin || url.pathname.includes('/api/')) return;
  if (request.mode === 'navigate') {
    event.respondWith(navigation(request));
    return;
  }
  event.respondWith(shellAsset(request));
});
