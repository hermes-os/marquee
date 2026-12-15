// A stand-in for `tape-machined` on another port: the /api/v1 routes the web
// client uses, with `cloud_library: true`, its own pairing and token, CORS for
// a client served from another origin, and a cloud queue whose jobs advance
// each time they are listed.

import http from 'node:http';

export function startFakeTapeMachine() {
  const state = {
    code: '424242',
    token: 'tm-test-token',
    jobs: [],
    requests: [],
    cancelled: [],
  };
  const catalog = {
    cursor: 'tm.1',
    full: true,
    titles: [{
      id: 'm-c10ud00000000001', kind: 'movie', title: 'Cloud Movie', sort_title: 'cloud movie', year: 1984,
      duration_ms: 95 * 60000, maturity: 'adult', maturity_level: 3, genres: ['Drama'], available: true,
      artwork: { poster: false, fanart: false, thumb: false }, container: 'mp4', direct_play: true,
    }],
    shows: [],
    removed: [],
  };
  const server = http.createServer((request, response) => {
    const url = new URL(request.url, 'http://localhost');
    const send = (status, body) => {
      response.writeHead(status, {
        'Content-Type': 'application/json',
        'Access-Control-Allow-Origin': '*',
        'Access-Control-Allow-Headers': 'Authorization, Content-Type, X-Marquee-Profile',
        'Access-Control-Allow-Methods': 'GET, POST, PUT, DELETE, OPTIONS',
      });
      response.end(body === undefined ? '' : JSON.stringify(body));
    };
    let body = '';
    request.on('data', (chunk) => { body += chunk; });
    request.on('end', () => {
      if (request.method === 'OPTIONS') return send(204);
      const path = url.pathname;
      if (path === '/api/v1/health') return send(200, { status: 'ok', server: 'tape-machine', api: 1 });
      if (path === '/api/v1/pair/start' && request.method === 'POST') {
        return send(200, { pairing_id: 'tm-pairing', expires_in: 300, code_length: 6, approval: 'server-console', scope: 'full' });
      }
      if (path === '/api/v1/pair/claim' && request.method === 'POST') {
        const claim = JSON.parse(body || '{}');
        if (claim.code !== state.code) return send(401, { error: 'wrong_code', message: 'That code is not right.' });
        return send(200, { token: state.token, token_type: 'Bearer', scope: 'full', device_id: 'tm-device' });
      }
      if (request.headers.authorization !== `Bearer ${state.token}`) return send(401, { error: 'unauthorized', message: 'Pair first.' });
      if (path === '/api/v1/capabilities') {
        return send(200, { server: 'tape-machine', kind: 'tape-machine', name: 'Cloud Box', api: 1, version: '1.0.0', hls: false, cloud_library: true, scope: 'full' });
      }
      if (path === '/api/v1/profiles') {
        return send(200, { profiles: [
          { id: 'tm-adult', name: 'Grown-up', avatar_color: 'blue', maturity: 'adult', maturity_level: 3, kids: false },
          { id: 'tm-kid', name: 'Little', avatar_color: 'yellow', maturity: 'kids', maturity_level: 0, kids: true },
        ] });
      }
      if (path === '/api/v1/catalog') return send(200, catalog);
      if (/^\/api\/v1\/profiles\/[^/]+\/watch-state$/.test(path)) {
        return send(200, request.method === 'PUT' ? { applied: [], ignored: [], entries: [] } : { entries: [] });
      }
      if (path === '/api/v1/cloud/search') {
        const q = url.searchParams.get('q') || '';
        return send(200, { results: q ? [{ id: 'tmdb-77', title: 'Found Film', year: 1979, kind: 'movie', overview: `A match for ${q}.` }] : [] });
      }
      if (path === '/api/v1/cloud/requests' && request.method === 'POST') {
        const wanted = JSON.parse(body || '{}');
        state.requests.push(wanted);
        const job = { id: `job-${state.jobs.length + 1}`, title: wanted.title, status: 'downloading', progress: 0.1 };
        state.jobs.push(job);
        return send(202, { job });
      }
      if (path === '/api/v1/cloud/jobs') {
        for (const job of state.jobs) {
          if (job.status === 'downloading') job.progress = Math.min(0.9, job.progress + 0.2);
        }
        return send(200, { jobs: state.jobs });
      }
      const cancel = /^\/api\/v1\/cloud\/jobs\/([^/]+)$/.exec(path);
      if (cancel && request.method === 'DELETE') {
        const job = state.jobs.find((j) => j.id === cancel[1]);
        if (!job) return send(404, { error: 'not_found' });
        job.status = 'cancelled';
        state.cancelled.push(job.id);
        return send(200, { job });
      }
      return send(404, { error: 'not_found', message: 'No such route.' });
    });
  });
  return new Promise((resolve) => {
    server.listen(0, '127.0.0.1', () => {
      state.url = `http://127.0.0.1:${server.address().port}`;
      state.close = () => new Promise((done) => server.close(done));
      resolve(state);
    });
  });
}
