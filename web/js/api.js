// The /api/v1 client: one function per route of the shared contract
// (docs/MEDIA_API_V1.md). Every request has a deadline, so a dead LAN,
// Tailscale or tunnel address fails fast instead of hanging the interface,
// and every failure says whether the server was unreachable or answered no.

export class ApiError extends Error {
  constructor(message, { status = 0, code = '', unreachable = false, retryAfter = 0 } = {}) {
    super(message);
    this.name = 'ApiError';
    this.status = status;
    this.code = code;
    this.unreachable = unreachable;
    this.retryAfter = retryAfter;
  }
}

const DEFAULT_TIMEOUT_MS = 8000;

// "media.local:8420", "198.51.100.7", "https://tunnel.example.com/" -> an origin.
export function normalizeServerUrl(input) {
  let text = String(input || '').trim();
  if (!text) throw new ApiError('Enter the server address.');
  if (!/^[a-z][a-z0-9+.-]*:\/\//i.test(text)) text = `http://${text}`;
  let url;
  try {
    url = new URL(text);
  } catch {
    throw new ApiError('That is not a server address.');
  }
  if (url.protocol !== 'http:' && url.protocol !== 'https:') throw new ApiError('Use an http or https address.');
  if (url.username || url.password) throw new ApiError('Leave the user name and password out of the address.');
  const path = url.pathname.replace(/\/+$/, '');
  return `${url.protocol}//${url.host}${path}`;
}

export function deviceName(navigatorLike = globalThis.navigator) {
  const ua = String((navigatorLike && navigatorLike.userAgent) || '');
  if (/iPad/.test(ua) || (/Macintosh/.test(ua) && navigatorLike.maxTouchPoints > 1)) return 'iPad';
  if (/iPhone/.test(ua)) return 'iPhone';
  if (/Android/.test(ua)) return /Mobile/.test(ua) ? 'Android phone' : 'Android tablet';
  if (/CrOS/.test(ua)) return 'Chromebook';
  return 'Web browser';
}

async function call(baseUrl, path, { method = 'GET', token = '', profileId = '', body, timeout = DEFAULT_TIMEOUT_MS, raw = false, fetchImpl = globalThis.fetch } = {}) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeout);
  const headers = {};
  if (token) headers.Authorization = `Bearer ${token}`;
  if (profileId) headers['X-Marquee-Profile'] = profileId;
  if (body !== undefined) headers['Content-Type'] = 'application/json';
  let response;
  try {
    response = await fetchImpl(`${baseUrl}${path}`, {
      method,
      headers,
      body: body === undefined ? undefined : JSON.stringify(body),
      signal: controller.signal,
      cache: 'no-store',
      credentials: 'omit',
      referrerPolicy: 'no-referrer',
    });
  } catch (error) {
    clearTimeout(timer);
    throw new ApiError(error && error.name === 'AbortError' ? 'The server did not answer in time.' : 'The server could not be reached.', { unreachable: true });
  }
  clearTimeout(timer);
  if (raw && response.ok) return response;
  let payload = null;
  try {
    payload = await response.json();
  } catch {
    payload = null;
  }
  if (!response.ok) {
    throw new ApiError((payload && payload.message) || `The server answered ${response.status}.`, {
      status: response.status,
      code: (payload && payload.error) || '',
      retryAfter: Number(response.headers.get('Retry-After')) || 0,
    });
  }
  return payload;
}

export class ApiClient {
  // `server` is { url, token }; `profileId` narrows what the server shows.
  constructor(server, { profileId = '', fetchImpl = globalThis.fetch } = {}) {
    this.server = server;
    this.profileId = profileId;
    this.fetchImpl = fetchImpl;
  }

  request(path, options = {}) {
    return call(this.server.url, path, { token: this.server.token, profileId: this.profileId, fetchImpl: this.fetchImpl, ...options });
  }

  static health(url, fetchImpl = globalThis.fetch) {
    return call(url, '/api/v1/health', { timeout: 6000, fetchImpl });
  }

  static pairStart(url, { deviceName: name, scope, token = '' }, fetchImpl = globalThis.fetch) {
    return call(url, '/api/v1/pair/start', { method: 'POST', token, body: { device_name: name, scope }, fetchImpl });
  }

  static pairClaim(url, { code, pairingId, deviceName: name }, fetchImpl = globalThis.fetch) {
    return call(url, '/api/v1/pair/claim', { method: 'POST', body: { code, pairing_id: pairingId, device_name: name }, fetchImpl });
  }

  capabilities() { return this.request('/api/v1/capabilities'); }
  profiles() { return this.request('/api/v1/profiles', { profileId: '' }); }
  catalog(cursor = '') {
    const query = cursor ? `?cursor=${encodeURIComponent(cursor)}` : '';
    return this.request(`/api/v1/catalog${query}`, { timeout: 20000 });
  }
  watchState(profileId) {
    return this.request(`/api/v1/profiles/${encodeURIComponent(profileId)}/watch-state`);
  }
  putWatchState(profileId, entries) {
    return this.request(`/api/v1/profiles/${encodeURIComponent(profileId)}/watch-state`, { method: 'PUT', body: { entries } });
  }
  ticket(id) { return this.request(`/api/v1/stream/${encodeURIComponent(id)}/ticket`, { method: 'POST' }); }
  streamInfo(id) { return this.request(`/api/v1/stream/${encodeURIComponent(id)}/info`, { timeout: 25000 }); }
  stopHls(id, session, ticket) {
    return call(this.server.url, `/api/v1/stream/${encodeURIComponent(id)}/hls/${encodeURIComponent(session)}?ticket=${encodeURIComponent(ticket)}`,
      { method: 'DELETE', fetchImpl: this.fetchImpl, timeout: 3000 }).catch(() => null);
  }
  subtitles(id) { return this.request(`/api/v1/subtitles/${encodeURIComponent(id)}`); }
  async subtitleText(id, index) {
    const response = await this.request(`/api/v1/subtitles/${encodeURIComponent(id)}/${index}.vtt`, { raw: true, timeout: 20000 });
    return response.text();
  }
  story(id) { return this.request(`/api/v1/story/${encodeURIComponent(id)}`, { timeout: 15000 }); }
  async artwork(id, kind) {
    const response = await this.request(`/api/v1/artwork/${encodeURIComponent(id)}/${kind}`, { raw: true, timeout: 15000 });
    return response.blob();
  }
  pairAnother(scope) {
    return call(this.server.url, '/api/v1/pair/start', { method: 'POST', token: this.server.token, body: { device_name: 'New device', scope }, fetchImpl: this.fetchImpl });
  }
  unpairSelf() { return this.request('/api/v1/devices/self', { method: 'DELETE' }); }

  cloudSearch(query) { return this.request(`/api/v1/cloud/search?q=${encodeURIComponent(query)}`, { timeout: 20000 }); }
  cloudRequest(body) { return this.request('/api/v1/cloud/requests', { method: 'POST', body }); }
  cloudJobs() { return this.request('/api/v1/cloud/jobs'); }
  cloudCancel(jobId) { return this.request(`/api/v1/cloud/jobs/${encodeURIComponent(jobId)}`, { method: 'DELETE' }); }

  absolute(path) {
    return `${this.server.url}${path}`;
  }
}
