// Local persistence: small preferences in localStorage, catalogs, progress
// and story places in IndexedDB. Every read is validated and every write can
// fail (private browsing, quota, a corrupt database), so each layer falls back
// to the next (IndexedDB, then localStorage, then memory) and reports what
// happened instead of throwing into the interface.

const PREFS_KEY = 'marquee.v1.prefs';
const DB_NAME = 'marquee';
const DB_STORE = 'kv';
const LS_PREFIX = 'marquee.v1.kv.';
export const ARTWORK_CACHE = 'marquee-art-v1';

const listeners = new Set();
// Notices raised before anyone listens (preferences are read at start-up)
// wait for the first listener.
let pending = [];
export function onStorageNotice(listener) {
  listeners.add(listener);
  const waiting = pending;
  pending = [];
  for (const message of waiting) listener(message);
  return () => listeners.delete(listener);
}
function notice(message) {
  if (listeners.size === 0) {
    pending.push(message);
    return;
  }
  for (const listener of listeners) listener(message);
}

export function isQuotaError(error) {
  return Boolean(error) && (error.name === 'QuotaExceededError' || error.code === 22
    || error.name === 'NS_ERROR_DOM_QUOTA_REACHED');
}

function defaultPrefs() {
  return { version: 1, servers: [], activeServerId: '', profileByServer: {} };
}

function validServer(server) {
  return server && typeof server.id === 'string' && typeof server.url === 'string'
    && /^https?:\/\//.test(server.url) && typeof server.token === 'string';
}

// Preferences: the paired servers (with their tokens), the active one, and
// each server's chosen profile. A value that does not parse or does not look
// right is replaced by the defaults, and the viewer is told.
export function loadPrefs(storage = globalThis.localStorage) {
  let raw = null;
  try {
    raw = storage ? storage.getItem(PREFS_KEY) : null;
  } catch {
    return defaultPrefs();
  }
  if (raw === null) return defaultPrefs();
  try {
    const parsed = JSON.parse(raw);
    if (!parsed || typeof parsed !== 'object' || !Array.isArray(parsed.servers)) throw new Error('shape');
    const prefs = defaultPrefs();
    prefs.servers = parsed.servers.filter(validServer);
    prefs.activeServerId = typeof parsed.activeServerId === 'string' ? parsed.activeServerId : '';
    prefs.profileByServer = parsed.profileByServer && typeof parsed.profileByServer === 'object'
      ? parsed.profileByServer : {};
    if (!prefs.servers.some((s) => s.id === prefs.activeServerId)) {
      prefs.activeServerId = prefs.servers[0] ? prefs.servers[0].id : '';
    }
    return prefs;
  } catch {
    try {
      storage.removeItem(PREFS_KEY);
    } catch { /* nothing more to do */ }
    notice('Saved settings were damaged and have been reset. Pair your server again.');
    return defaultPrefs();
  }
}

export function savePrefs(prefs, storage = globalThis.localStorage) {
  try {
    storage.setItem(PREFS_KEY, JSON.stringify(prefs));
    return true;
  } catch (error) {
    notice(isQuotaError(error)
      ? 'This browser is out of storage; settings were not saved.'
      : 'Settings could not be saved in this browser.');
    return false;
  }
}

function openDatabase(indexedDB) {
  return new Promise((resolve, reject) => {
    if (!indexedDB) {
      reject(new Error('no IndexedDB'));
      return;
    }
    let request;
    try {
      request = indexedDB.open(DB_NAME, 1);
    } catch (error) {
      reject(error);
      return;
    }
    request.onupgradeneeded = () => {
      if (!request.result.objectStoreNames.contains(DB_STORE)) request.result.createObjectStore(DB_STORE);
    };
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error || new Error('open failed'));
    request.onblocked = () => reject(new Error('blocked'));
  });
}

function transact(db, mode, run) {
  return new Promise((resolve, reject) => {
    let result;
    let tx;
    try {
      tx = db.transaction(DB_STORE, mode);
      const request = run(tx.objectStore(DB_STORE));
      if (request) request.onsuccess = () => { result = request.result; };
    } catch (error) {
      reject(error);
      return;
    }
    tx.oncomplete = () => resolve(result);
    tx.onerror = () => reject(tx.error || new Error('transaction failed'));
    tx.onabort = () => reject(tx.error || new Error('transaction aborted'));
  });
}

// A key-value store over IndexedDB with fallbacks. `get` resolves undefined
// for a missing or unreadable value; `set` resolves false when nothing could
// keep it (the value then lives in memory for this session only).
export class KeyValueStore {
  constructor({ indexedDB = globalThis.indexedDB, localStorage = globalThis.localStorage, caches = globalThis.caches } = {}) {
    this.indexedDB = indexedDB;
    this.localStorage = localStorage;
    this.caches = caches;
    this.memory = new Map();
    this.dbPromise = null;
  }

  db() {
    if (!this.dbPromise) {
      this.dbPromise = openDatabase(this.indexedDB).catch(async (error) => {
        // A database that cannot be opened is deleted and made again once;
        // what it held is a cache of the server and can be fetched again.
        try {
          await new Promise((resolve) => {
            const del = this.indexedDB.deleteDatabase(DB_NAME);
            del.onsuccess = del.onerror = del.onblocked = () => resolve();
          });
          return await openDatabase(this.indexedDB);
        } catch {
          void error;
          return null;
        }
      });
    }
    return this.dbPromise;
  }

  async get(key) {
    if (this.memory.has(key)) return this.memory.get(key);
    const db = await this.db();
    if (db) {
      try {
        const value = await transact(db, 'readonly', (store) => store.get(key));
        if (value !== undefined) return value;
      } catch { /* fall through to localStorage */ }
    }
    try {
      const raw = this.localStorage ? this.localStorage.getItem(LS_PREFIX + key) : null;
      if (raw !== null && raw !== undefined) return JSON.parse(raw);
    } catch {
      try {
        this.localStorage.removeItem(LS_PREFIX + key);
      } catch { /* ignore */ }
    }
    return undefined;
  }

  async set(key, value) {
    const db = await this.db();
    if (db) {
      try {
        await transact(db, 'readwrite', (store) => store.put(value, key));
        this.memory.delete(key);
        return true;
      } catch (error) {
        if (isQuotaError(error) && await this.freeSpace()) {
          try {
            await transact(db, 'readwrite', (store) => store.put(value, key));
            this.memory.delete(key);
            return true;
          } catch { /* fall through */ }
        }
      }
    }
    try {
      this.localStorage.setItem(LS_PREFIX + key, JSON.stringify(value));
      this.memory.delete(key);
      return true;
    } catch (error) {
      this.memory.set(key, value);
      notice(isQuotaError(error)
        ? 'Storage is full, so the offline copy of your library was not saved.'
        : 'This browser would not save the offline copy of your library.');
      return false;
    }
  }

  async delete(key) {
    this.memory.delete(key);
    const db = await this.db();
    if (db) {
      try {
        await transact(db, 'readwrite', (store) => store.delete(key));
      } catch { /* ignore */ }
    }
    try {
      this.localStorage.removeItem(LS_PREFIX + key);
    } catch { /* ignore */ }
  }

  async keys() {
    const db = await this.db();
    const keys = new Set(this.memory.keys());
    if (db) {
      try {
        for (const key of await transact(db, 'readonly', (store) => store.getAllKeys())) keys.add(String(key));
      } catch { /* ignore */ }
    }
    return [...keys];
  }

  // Artwork is the largest thing kept and the easiest to fetch again, so it
  // goes first when the browser runs out of room.
  async freeSpace() {
    try {
      if (this.caches && await this.caches.delete(ARTWORK_CACHE)) {
        notice('Storage was full; cached artwork was cleared to make room.');
        return true;
      }
    } catch { /* ignore */ }
    return false;
  }
}
