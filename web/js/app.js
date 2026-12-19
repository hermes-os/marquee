// Marquee for phones and tablets: a zero-framework web app that pairs with a
// Marquee media server or Tape Machine over /api/v1, keeps an offline copy of
// the catalog, and plays through the touch player in player.js.

import { ApiClient, ApiError, deviceName, normalizeServerUrl } from './api.js';
import {
  MATURITY, allows, applyCatalog, dirtyEntries, emptySnapshot, episodesOf, formatRuntime, heroItems,
  homeRows, markClean, mergeProgress, movies, playSomething, search, shows, upNext, validSnapshot,
} from './library.js';
import { KeyValueStore, loadPrefs, onStorageNotice, savePrefs } from './store.js';
import { append, button, clear, h, icon, limiter } from './ui.js';
import { openPlayer } from './player.js';

const ID_PATTERN = /^[A-Za-z0-9_-]{1,128}$/;
const REFRESH_MS = 60 * 1000;

const state = {
  prefs: loadPrefs(),
  kv: new KeyValueStore(),
  server: null,
  client: null,
  capabilities: null,
  profiles: [],
  profile: null,
  snapshot: emptySnapshot(),
  progress: {},
  reachable: true,
  loading: false,
  pairing: null,
  notices: [],
  player: null,
};

const main = document.getElementById('main');
const tabs = document.getElementById('tabs');
const topbar = document.getElementById('topbar');
const banner = document.getElementById('banner');

// ---------------------------------------------------------------- notices

function addNotice(message) {
  if (state.notices.includes(message)) return;
  state.notices.push(message);
  renderBanner();
}

onStorageNotice(addNotice);

function renderBanner() {
  clear(banner);
  const messages = [...state.notices];
  if (state.server && !state.reachable) {
    messages.unshift(`Can't reach ${state.server.name || 'your server'}. You're browsing your saved library; progress is kept and sent when it's back.`);
  }
  banner.hidden = messages.length === 0;
  for (const message of messages) {
    append(banner, h('div', { class: 'notice', role: 'status' },
      h('span', { text: message }),
      state.server && !state.reachable && message === messages[0]
        ? button('Retry', { className: 'btn btn-small', onClick: () => refresh() })
        : button('', { className: 'btn btn-icon btn-small', iconName: 'close', title: 'Dismiss', onClick: () => {
          state.notices = state.notices.filter((m) => m !== message);
          renderBanner();
        } })));
  }
}

// ---------------------------------------------------------------- state

function profileLevel() {
  if (!state.profile) return MATURITY.kids;
  const level = Number(state.profile.maturity_level);
  const scoped = state.server && state.server.scope === 'kids' ? MATURITY.kids : MATURITY.adult;
  return Math.min(Number.isInteger(level) ? level : MATURITY.kids, scoped);
}

function isKids() {
  return profileLevel() <= MATURITY.kids;
}

function key(kind) {
  const profile = state.profile ? state.profile.id : '-';
  return `server:${state.server.id}:${kind}:${profile}`;
}

function persistPrefs() {
  savePrefs(state.prefs);
}

async function activateServer(serverId) {
  const server = state.prefs.servers.find((s) => s.id === serverId) || state.prefs.servers[0] || null;
  state.server = server;
  state.client = null;
  state.capabilities = null;
  state.profiles = [];
  state.profile = null;
  state.snapshot = emptySnapshot();
  state.progress = {};
  state.reachable = true;
  if (!server) return;
  state.prefs.activeServerId = server.id;
  persistPrefs();
  const meta = await state.kv.get(`server:${server.id}:meta`);
  if (meta && typeof meta === 'object') {
    state.capabilities = meta.capabilities || null;
    state.profiles = Array.isArray(meta.profiles) ? meta.profiles : [];
  }
  const profileId = state.prefs.profileByServer[server.id];
  state.profile = state.profiles.find((p) => p.id === profileId) || null;
  state.client = new ApiClient(server, { profileId: state.profile ? state.profile.id : '' });
  await loadProfileData();
}

async function loadProfileData() {
  state.snapshot = emptySnapshot();
  state.progress = {};
  if (!state.server || !state.profile) return;
  const snapshot = await state.kv.get(key('catalog'));
  if (validSnapshot(snapshot)) state.snapshot = snapshot;
  else if (snapshot !== undefined) await state.kv.delete(key('catalog'));
  const progress = await state.kv.get(key('progress'));
  if (progress && typeof progress === 'object' && !Array.isArray(progress)) state.progress = progress;
}

async function chooseProfile(profile) {
  state.profile = profile;
  state.prefs.profileByServer[state.server.id] = profile.id;
  persistPrefs();
  state.client = new ApiClient(state.server, { profileId: profile.id });
  await loadProfileData();
  document.body.classList.toggle('kids', isKids());
  location.hash = '#/home';
  refresh();
}

// ---------------------------------------------------------------- sync

let refreshing = null;
let retryTimer = 0;

function refresh() {
  if (!state.server) return Promise.resolve();
  if (!refreshing) {
    refreshing = doRefresh().finally(() => {
      refreshing = null;
    });
  }
  return refreshing;
}

async function doRefresh() {
  const client = state.client;
  const server = state.server;
  try {
    const [capabilities, profileList] = await Promise.all([client.capabilities(), client.profiles()]);
    if (state.server !== server) return;
    state.capabilities = capabilities;
    state.profiles = (profileList && profileList.profiles) || [];
    if (capabilities.name && server.name !== capabilities.name) {
      server.name = capabilities.name;
      persistPrefs();
    }
    await state.kv.set(`server:${server.id}:meta`, { capabilities, profiles: state.profiles, savedAt: new Date().toISOString() });
    if (state.profile) {
      const current = state.profiles.find((p) => p.id === state.profile.id);
      if (!current) {
        // The profile was removed on the server; its cached copy stays until
        // the viewer picks again.
        state.profile = null;
      } else {
        state.profile = current;
      }
    }
    setReachable(true);
    if (!state.profile) {
      render();
      return;
    }
    const profileAtStart = state.profile.id;
    const response = await client.catalog(state.snapshot.cursor);
    if (state.server !== server || !state.profile || state.profile.id !== profileAtStart) return;
    state.snapshot = applyCatalog(state.snapshot, response);
    await state.kv.set(key('catalog'), state.snapshot);
    await syncProgress();
    render();
  } catch (error) {
    if (state.server !== server) return;
    if (error instanceof ApiError && error.unreachable) {
      setReachable(false);
    } else if (error instanceof ApiError && error.status === 401) {
      addNotice(`${server.name || 'The server'} no longer knows this device. Pair it again in Settings.`);
    } else if (error instanceof ApiError && error.code === 'library_loading') {
      clearTimeout(retryTimer);
      retryTimer = setTimeout(refresh, Math.max(2, error.retryAfter) * 1000);
    } else if (error instanceof ApiError && error.code === 'profile_not_found') {
      state.profile = null;
      render();
    }
  }
}

async function syncProgress() {
  if (!state.profile || !state.client) return;
  const profileId = state.profile.id;
  const pending = dirtyEntries(state.progress);
  if (pending.length > 0) {
    const result = await state.client.putWatchState(profileId, pending);
    const settled = [...(result.applied || []), ...((result.ignored || []).map((i) => i.id))];
    state.progress = markClean(state.progress, settled, result.entries || []);
  }
  const remote = await state.client.watchState(profileId);
  state.progress = mergeProgress(state.progress, (remote && remote.entries) || []);
  await state.kv.set(key('progress'), state.progress);
}

function setReachable(reachable) {
  if (state.reachable === reachable) return;
  state.reachable = reachable;
  renderBanner();
}

// The player records here; the entry is kept locally first, so a dead
// network never loses it, and sent on the next sync.
async function recordProgress(entry) {
  if (!entry || !state.profile) return;
  state.progress = mergeProgress(state.progress, [{ ...entry, dirty: true }]);
  await state.kv.set(key('progress'), state.progress);
  if (state.reachable) {
    syncProgress().catch((error) => {
      if (error instanceof ApiError && error.unreachable) setReachable(false);
    });
  }
}

// ---------------------------------------------------------------- artwork

const artQueue = limiter(6);
const artUrls = new Map();
let artObserver = null;

function loadArtwork(id, kind) {
  const cacheKey = `${state.server.id}|${id}|${kind}`;
  if (!artUrls.has(cacheKey)) {
    const client = state.client;
    artUrls.set(cacheKey, artQueue(() => client.artwork(id, kind))
      .then((blob) => URL.createObjectURL(blob))
      .catch(() => {
        artUrls.delete(cacheKey);
        return '';
      }));
  }
  return artUrls.get(cacheKey);
}

function artwork(item, kind, className) {
  const frame = h('div', { class: `art ${className}`, dataset: { id: item.id, kind } },
    h('span', { class: 'art-fallback', text: item.title || '' }));
  const hasArt = item.artwork && item.artwork[kind];
  if (!hasArt) return frame;
  if (!artObserver) {
    artObserver = new IntersectionObserver((entries) => {
      for (const entry of entries) {
        if (!entry.isIntersecting) continue;
        artObserver.unobserve(entry.target);
        const target = entry.target;
        loadArtwork(target.dataset.id, target.dataset.kind).then((url) => {
          if (!url) return;
          const img = h('img', { alt: '', src: url, decoding: 'async' });
          img.addEventListener('load', () => target.classList.add('loaded'));
          target.prepend(img);
        });
      }
    }, { rootMargin: '300px' });
  }
  artObserver.observe(frame);
  return frame;
}

// ---------------------------------------------------------------- shell

function setTitle(text) {
  document.title = text ? `${text} · Marquee` : 'Marquee';
}

function renderTopbar() {
  clear(topbar);
  append(topbar,
    h('a', { class: 'wordmark', href: '#/home', 'aria-label': 'Marquee home' }, h('span', { text: 'Marquee' })),
    state.profile
      ? h('a', { class: 'profile-chip', href: '#/profiles', 'aria-label': `Profile: ${state.profile.name}. Switch profile` },
        h('span', { class: `avatar avatar-${safeColor(state.profile.avatar_color)}`, text: initial(state.profile.name) }),
        h('span', { class: 'profile-name', text: state.profile.name }))
      : null);
}

function cloudAllowed() {
  return Boolean(state.capabilities && state.capabilities.cloud_library === true && state.server
    && state.server.scope !== 'kids' && state.profile && !isKids());
}

function renderTabs(active) {
  clear(tabs);
  const show = Boolean(state.server && state.profile);
  tabs.hidden = !show;
  document.body.classList.toggle('has-tabs', show);
  if (!show) return;
  const items = [
    ['home', 'Home', 'home'],
    ['movies', 'Movies', 'film'],
    ['shows', 'TV Shows', 'tv'],
    ['search', 'Search', 'search'],
  ];
  if (cloudAllowed()) items.push(['cloud', 'Cloud', 'cloud']);
  items.push(['settings', 'Settings', 'gear']);
  for (const [route, label, iconName] of items) {
    append(tabs, h('a', { class: `tab${active === route ? ' active' : ''}`, href: `#/${route}`, 'aria-current': active === route ? 'page' : undefined },
      icon(iconName), h('span', { text: label })));
  }
}

function initial(name) {
  return String(name || '?').trim().charAt(0).toUpperCase() || '?';
}

function safeColor(color) {
  return /^[a-z]+$/.test(String(color || '')) ? color : 'purple';
}

// ---------------------------------------------------------------- router

function parseRoute() {
  const hash = location.hash.replace(/^#\/?/, '');
  const [path, query = ''] = hash.split('?');
  const parts = path.split('/').filter(Boolean);
  return { name: parts[0] || '', arg: parts[1] || '', params: new URLSearchParams(query) };
}

function render() {
  if (state.player) return;
  const route = parseRoute();
  document.body.classList.toggle('kids', Boolean(state.profile) && isKids());
  if (!state.server && route.name !== 'connect' && route.name !== 'pair') {
    location.replace('#/connect');
    return;
  }
  if (state.server && !state.profile && !['profiles', 'connect', 'pair', 'settings'].includes(route.name)) {
    location.replace('#/profiles');
    return;
  }
  if (state.server && state.profile && route.name === '') {
    location.replace('#/home');
    return;
  }
  renderTopbar();
  renderBanner();
  const views = {
    connect: viewConnect,
    pair: viewPair,
    profiles: viewProfiles,
    home: viewHome,
    movies: viewMovies,
    shows: viewShows,
    show: viewShow,
    title: viewTitle,
    search: viewSearch,
    cloud: viewCloud,
    settings: viewSettings,
    play: viewPlay,
  };
  const view = views[route.name] || viewNotFound;
  renderTabs(route.name === 'show' ? 'shows' : route.name === 'title' ? '' : route.name);
  const scrollKey = location.hash;
  const content = view(route);
  if (content) {
    clear(main);
    append(main, content);
    main.dataset.route = route.name;
    const saved = scrollPositions.get(scrollKey);
    window.scrollTo(0, saved || 0);
  }
}

const scrollPositions = new Map();
window.addEventListener('scroll', () => {
  scrollPositions.set(location.hash, window.scrollY);
}, { passive: true });

window.addEventListener('hashchange', render);

// ---------------------------------------------------------------- views

function section(title, ...children) {
  return h('section', { class: 'section' }, title ? h('h2', { class: 'section-title', text: title }) : null, ...children);
}

function cardFor(item, { wide = false } = {}) {
  const isShow = item.kind === 'show';
  const href = isShow ? `#/show/${item.id}` : item.kind === 'episode' ? `#/title/${item.id}` : `#/title/${item.id}`;
  const entry = state.progress[item.id];
  const subtitle = item.kind === 'episode'
    ? `${item.show_title} · S${item.season} E${item.episode}`
    : isShow ? `${(item.seasons || []).length} season${(item.seasons || []).length === 1 ? '' : 's'}` : [item.year || '', formatRuntime(item.duration_ms)].filter(Boolean).join(' · ');
  const progress = entry && !entry.watched && entry.position_ms > 0 && entry.duration_ms > 0
    ? h('div', { class: 'progress' }, h('div', { class: 'progress-fill', style: { width: `${Math.min(100, (100 * entry.position_ms) / entry.duration_ms)}%` } }))
    : null;
  const kind = wide ? (item.artwork && item.artwork.thumb ? 'thumb' : 'fanart') : 'poster';
  return h('a', { class: `card${wide ? ' card-wide' : ''}`, href, dataset: { id: item.id } },
    h('div', { class: 'card-art' }, artwork(item, kind, wide ? 'art-wide' : 'art-poster'), progress,
      entry && entry.watched ? h('span', { class: 'badge-watched', 'aria-label': 'Watched' }, icon('check')) : null),
    h('span', { class: 'card-title', text: item.kind === 'episode' ? item.episode_title || item.title : item.title }),
    h('span', { class: 'card-meta', text: subtitle }));
}

function row(rowData) {
  const wide = rowData.id === 'continue';
  return h('section', { class: 'row', dataset: { row: rowData.id } },
    h('h2', { class: 'row-title' }, h('span', { text: rowData.title }), h('span', { class: 'row-count', text: String(rowData.items.length) })),
    h('div', { class: 'row-scroller' }, rowData.items.map((item) => cardFor(item, { wide }))));
}

function emptyLibraryMessage() {
  if (!state.reachable) return 'Your saved library is empty and the server cannot be reached right now.';
  if (!state.snapshot.cursor) return 'Loading your library…';
  return isKids() ? 'Nothing here for Kids yet.' : 'Your library is empty. Add Movies or TV Shows folders on the server.';
}

function viewHome() {
  setTitle('Home');
  const level = profileLevel();
  const rows = homeRows(state.snapshot, level, state.progress);
  const hero = heroItems(state.snapshot, level, state.progress);
  const content = h('div', { class: 'home' });
  if (hero.length > 0) {
    append(content, h('section', { class: 'hero', 'aria-label': 'Featured' },
      h('div', { class: 'hero-scroller' }, hero.map((item) => h('a', {
        class: 'hero-slide', href: item.kind === 'show' ? `#/show/${item.id}` : `#/title/${item.id}`,
      }, artwork(item, 'fanart', 'art-hero'), h('div', { class: 'hero-caption' },
        h('span', { class: 'hero-title', text: item.title }),
        h('span', { class: 'hero-meta', text: [item.year || '', (item.genres || []).slice(0, 2).join(', ')].filter(Boolean).join(' · ') })))))));
  }
  const canPlaySomething = Boolean(playSomething(state.snapshot, level, state.progress, () => 0));
  append(content, h('div', { class: 'home-actions' },
    h('button', {
      type: 'button',
      class: 'btn btn-primary play-something',
      'aria-disabled': canPlaySomething ? 'false' : 'true',
      on: {
        click: () => {
          // Movie-only and silent when nothing can play.
          const pick = playSomething(state.snapshot, profileLevel(), state.progress);
          if (pick) location.hash = `#/play/${pick.id}`;
        },
      },
    }, icon('shuffle'), h('span', { text: 'Play Something' }))));
  if (rows.length === 0) {
    append(content, h('p', { class: 'empty', text: emptyLibraryMessage() }));
  }
  for (const rowData of rows) append(content, row(rowData));
  return content;
}

function viewMovies(route) {
  setTitle('Movies');
  const level = profileLevel();
  const list = movies(state.snapshot, level);
  const genres = [...new Set(list.flatMap((m) => m.genres || []))].sort();
  const active = route.params.get('genre') || '';
  const filtered = active ? list.filter((m) => (m.genres || []).includes(active)) : list;
  return h('div', { class: 'page' },
    h('h1', { class: 'page-title', text: 'Movies' }),
    genres.length > 0 ? h('div', { class: 'chips', role: 'list' },
      h('a', { class: `chip${active ? '' : ' active'}`, href: '#/movies', role: 'listitem', text: 'All' }),
      genres.map((genre) => h('a', { class: `chip${genre === active ? ' active' : ''}`, role: 'listitem', href: `#/movies?genre=${encodeURIComponent(genre)}`, text: genre }))) : null,
    filtered.length === 0 ? h('p', { class: 'empty', text: emptyLibraryMessage() }) : null,
    h('div', { class: 'grid' }, filtered.map((item) => cardFor(item))));
}

function viewShows() {
  setTitle('TV Shows');
  const list = shows(state.snapshot, profileLevel());
  return h('div', { class: 'page' },
    h('h1', { class: 'page-title', text: 'TV Shows' }),
    list.length === 0 ? h('p', { class: 'empty', text: emptyLibraryMessage() }) : null,
    h('div', { class: 'grid' }, list.map((item) => cardFor(item))));
}

function detailsHeader(item, { meta, actions }) {
  return h('header', { class: 'details-header' },
    artwork(item, 'fanart', 'art-backdrop'),
    h('div', { class: 'details-head' },
      artwork(item, 'poster', 'art-poster details-poster'),
      h('div', { class: 'details-text' },
        h('h1', { class: 'details-title', text: item.title }),
        h('p', { class: 'details-meta', text: meta }),
        h('div', { class: 'details-actions' }, actions))));
}

function playButtons(title) {
  const entry = state.progress[title.id];
  const resuming = entry && !entry.watched && entry.position_ms > 0;
  return [
    h('a', { class: 'btn btn-primary', href: `#/play/${title.id}` }, icon('play'),
      h('span', { text: resuming ? `Resume ${formatRuntime(entry.position_ms) || ''}`.trim() : 'Play' })),
    resuming ? h('a', { class: 'btn', href: `#/play/${title.id}?from=start` }, icon('restart'), h('span', { text: 'Start Over' })) : null,
    button(entry && entry.watched ? 'Mark Unwatched' : 'Mark Watched', {
      iconName: 'check',
      onClick: () => {
        const watched = !(entry && entry.watched);
        recordProgress({ id: title.id, position_ms: 0, duration_ms: title.duration_ms || (entry && entry.duration_ms) || 0, watched, updated_at: new Date().toISOString() })
          .then(render);
      },
    }),
  ];
}

function viewTitle(route) {
  const title = ID_PATTERN.test(route.arg) ? state.snapshot.titles[route.arg] : null;
  // A title the profile may not see is "not found", exactly like a missing one.
  if (!title || !allows(profileLevel(), title)) return viewNotFound();
  setTitle(title.kind === 'episode' ? `${title.show_title} ${title.season}x${title.episode}` : title.title);
  const meta = title.kind === 'episode'
    ? [`Season ${title.season}, Episode ${title.episode}`, title.air_date || '', formatRuntime(title.duration_ms)]
    : [title.year || '', formatRuntime(title.duration_ms), title.certification || '', (title.genres || []).join(', ')];
  const people = (title.cast || []).map((c) => c.name).slice(0, 6).join(', ');
  return h('div', { class: 'page details' },
    detailsHeader(title.kind === 'episode' ? { ...title, title: title.episode_title || title.title } : title, {
      meta: meta.filter(Boolean).join(' · '),
      actions: playButtons(title),
    }),
    title.kind === 'episode' ? h('a', { class: 'link', href: `#/show/${title.show_id}`, text: `More of ${title.show_title}` }) : null,
    title.story ? h('p', { class: 'story-note', text: 'Interactive film: you choose what happens. Your path is kept for this profile.' }) : null,
    title.episode_overview || title.overview ? h('p', { class: 'overview', text: title.episode_overview || title.overview }) : null,
    title.director ? h('p', { class: 'credits' }, h('strong', { text: 'Director ' }), h('span', { text: title.director })) : null,
    people ? h('p', { class: 'credits' }, h('strong', { text: 'Cast ' }), h('span', { text: people })) : null);
}

function viewShow(route) {
  const show = ID_PATTERN.test(route.arg) ? state.snapshot.shows[route.arg] : null;
  const level = profileLevel();
  const episodes = show ? episodesOf(state.snapshot, level, show.id) : [];
  if (!show || episodes.length === 0) return viewNotFound();
  setTitle(show.title);
  const seasons = [...new Set(episodes.map((e) => e.season))];
  const season = Number(route.params.get('season')) || seasons[0];
  const next = upNext(state.snapshot, level, show.id, state.progress);
  const nextEntry = next && state.progress[next.id];
  return h('div', { class: 'page details' },
    detailsHeader(show, {
      meta: [show.year || '', `${seasons.length} season${seasons.length === 1 ? '' : 's'}`, (show.genres || []).slice(0, 3).join(', ')].filter(Boolean).join(' · '),
      actions: next ? [h('a', { class: 'btn btn-primary', href: `#/play/${next.id}` }, icon('play'),
        h('span', { text: nextEntry && !nextEntry.watched && nextEntry.position_ms > 0 ? `Resume S${next.season} E${next.episode}` : `Play S${next.season} E${next.episode}` }))] : [],
    }),
    show.overview ? h('p', { class: 'overview', text: show.overview }) : null,
    seasons.length > 1 ? h('div', { class: 'chips' }, seasons.map((n) => h('a', {
      class: `chip${n === season ? ' active' : ''}`, href: `#/show/${show.id}?season=${n}`, text: `Season ${n}`,
    }))) : null,
    h('ol', { class: 'episodes' }, episodes.filter((e) => e.season === season).map((episode) => {
      const entry = state.progress[episode.id];
      return h('li', { class: 'episode' },
        h('a', { class: 'episode-link', href: `#/title/${episode.id}` },
          h('div', { class: 'card-art' }, artwork(episode, episode.artwork && episode.artwork.thumb ? 'thumb' : 'fanart', 'art-wide'),
            entry && !entry.watched && entry.position_ms > 0 && entry.duration_ms > 0
              ? h('div', { class: 'progress' }, h('div', { class: 'progress-fill', style: { width: `${Math.min(100, (100 * entry.position_ms) / entry.duration_ms)}%` } }))
              : null),
          h('div', { class: 'episode-text' },
            h('span', { class: 'episode-title', text: `${episode.episode}. ${episode.episode_title || ''}` }),
            h('span', { class: 'card-meta', text: [formatRuntime(episode.duration_ms), entry && entry.watched ? 'Watched' : ''].filter(Boolean).join(' · ') }))),
        h('a', { class: 'btn btn-icon', href: `#/play/${episode.id}`, 'aria-label': `Play episode ${episode.episode}` }, icon('play')));
    })));
}

let searchTimer = 0;
function viewSearch(route) {
  setTitle('Search');
  const query = route.params.get('q') || '';
  const results = h('div', { class: 'grid' });
  const status = h('p', { class: 'empty' });
  const fill = (text) => {
    clear(results);
    const found = search(state.snapshot, profileLevel(), text);
    status.textContent = text && found.length === 0 ? 'No matches.' : '';
    append(results, found.slice(0, 120).map((item) => cardFor(item)));
  };
  const input = h('input', {
    type: 'search', class: 'search-input', placeholder: 'Titles, shows, genres, people', value: query,
    'aria-label': 'Search the library', autocomplete: 'off', enterkeyhint: 'search',
    on: {
      input: (event) => {
        clearTimeout(searchTimer);
        const text = event.target.value;
        searchTimer = setTimeout(() => {
          history.replaceState(null, '', `#/search?q=${encodeURIComponent(text)}`);
          fill(text);
        }, 150);
      },
    },
  });
  fill(query);
  setTimeout(() => { if (!query) input.focus(); }, 0);
  return h('div', { class: 'page' }, h('h1', { class: 'page-title', text: 'Search' }), input, status, results);
}

function viewNotFound() {
  setTitle('Not found');
  return h('div', { class: 'page' }, h('h1', { class: 'page-title', text: 'Not here' }),
    h('p', { class: 'empty', text: 'This title is not in your library.' }),
    h('a', { class: 'btn', href: '#/home', text: 'Go Home' }));
}

function viewProfiles() {
  setTitle('Who is watching?');
  if (!state.server) return viewNotFound();
  const list = state.profiles.filter((p) => state.server.scope !== 'kids' || Number(p.maturity_level) <= MATURITY.kids);
  if (list.length === 0 && state.reachable) refresh();
  return h('div', { class: 'page profiles-page' },
    h('h1', { class: 'page-title center', text: 'Who is watching?' }),
    list.length === 0 ? h('p', { class: 'empty center', text: state.reachable ? 'Loading profiles…' : 'The server cannot be reached and no profiles are saved yet.' }) : null,
    h('div', { class: 'profile-grid' }, list.map((profile) => h('button', {
      type: 'button', class: 'profile-button', on: { click: () => chooseProfile(profile) },
    }, h('span', { class: `avatar avatar-large avatar-${safeColor(profile.avatar_color)}`, text: initial(profile.name) }),
    h('span', { class: 'profile-label', text: profile.name }),
    Number(profile.maturity_level) <= MATURITY.kids ? h('span', { class: 'kids-tag', text: 'Kids' }) : null))));
}

function viewConnect() {
  setTitle('Connect');
  const sameOrigin = /^https?:$/.test(location.protocol) ? location.origin : '';
  const error = h('p', { class: 'form-error', role: 'alert' });
  const url = h('input', {
    type: 'url', class: 'text-input', name: 'server', inputmode: 'url', autocomplete: 'url',
    placeholder: 'http://media.local:8420', value: sameOrigin, 'aria-label': 'Server address', required: true,
  });
  const kids = h('input', { type: 'checkbox', class: 'checkbox', id: 'kids-device' });
  const submit = h('button', { type: 'submit', class: 'btn btn-primary btn-block', text: 'Connect' });
  const form = h('form', {
    class: 'form',
    on: {
      submit: async (event) => {
        event.preventDefault();
        error.textContent = '';
        submit.disabled = true;
        try {
          const base = normalizeServerUrl(url.value);
          await ApiClient.health(base);
          const scope = kids.checked ? 'kids' : 'full';
          const started = await ApiClient.pairStart(base, { deviceName: deviceName(), scope });
          state.pairing = { url: base, pairingId: started.pairing_id, scope, approval: started.approval };
          location.hash = '#/pair';
        } catch (failure) {
          error.textContent = failure instanceof ApiError && failure.unreachable
            ? 'No Marquee server answered at that address. Check the address, your Wi-Fi, Tailscale or tunnel.'
            : failure.message;
        } finally {
          submit.disabled = false;
        }
      },
    },
  }, h('label', { class: 'label', text: 'Server address' }), url,
  h('p', { class: 'hint', text: 'A Marquee server or Tape Machine on your network, a Tailscale address, or an https tunnel.' }),
  h('label', { class: 'check-row', for: 'kids-device' }, kids, h('span', { text: 'This is a Kids device (Kids profiles only, no cloud)' })),
  error, submit);
  return h('div', { class: 'page narrow' },
    h('div', { class: 'brand' }, h('img', { src: 'icons/play-mark.svg', alt: '', class: 'brand-icon' }), h('span', { class: 'wordmark-large', text: 'Marquee' })),
    h('h1', { class: 'page-title', text: 'Connect to your library' }), form,
    state.prefs.servers.length > 0 ? h('a', { class: 'link', href: '#/settings', text: 'Back to saved servers' }) : null);
}

function viewPair() {
  setTitle('Pair');
  if (!state.pairing) {
    location.replace('#/connect');
    return null;
  }
  const pairing = state.pairing;
  const error = h('p', { class: 'form-error', role: 'alert' });
  const code = h('input', {
    type: 'text', class: 'text-input code-input', inputmode: 'numeric', autocomplete: 'one-time-code',
    pattern: '[0-9]{6}', maxlength: '6', placeholder: '000000', 'aria-label': 'Six-digit pairing code', required: true,
  });
  const submit = h('button', { type: 'submit', class: 'btn btn-primary btn-block', text: 'Pair' });
  const form = h('form', {
    class: 'form',
    on: {
      submit: async (event) => {
        event.preventDefault();
        error.textContent = '';
        const digits = code.value.replace(/\D/g, '');
        if (digits.length !== 6) {
          error.textContent = 'The code has six digits.';
          return;
        }
        submit.disabled = true;
        try {
          const claimed = await ApiClient.pairClaim(pairing.url, { code: digits, pairingId: pairing.pairingId, deviceName: deviceName() });
          const id = `srv-${Date.now().toString(36)}${Math.random().toString(36).slice(2, 6)}`;
          const existing = state.prefs.servers.find((s) => s.url === pairing.url);
          const server = { id: existing ? existing.id : id, url: pairing.url, name: existing ? existing.name : new URL(pairing.url).host, token: claimed.token, scope: claimed.scope, deviceId: claimed.device_id };
          state.prefs.servers = [...state.prefs.servers.filter((s) => s.id !== server.id), server];
          persistPrefs();
          state.pairing = null;
          await activateServer(server.id);
          location.hash = '#/profiles';
          refresh();
        } catch (failure) {
          error.textContent = failure.status === 401 ? 'That code is not right. Check it and try again.'
            : failure.status === 410 ? 'That code has expired. Start again.'
              : failure.status === 429 ? `Too many tries. Wait ${Math.ceil((failure.retryAfter || 60) / 60)} minutes.`
                : failure.message;
        } finally {
          submit.disabled = false;
        }
      },
    },
  }, h('label', { class: 'label', text: 'Pairing code' }), code, error, submit);
  setTimeout(() => code.focus(), 0);
  return h('div', { class: 'page narrow' },
    h('h1', { class: 'page-title', text: 'Enter the code' }),
    h('p', { class: 'hint', text: pairing.approval === 'server-console'
      ? 'A six-digit code is showing on the server (its console or log). It is valid for five minutes. A device already paired can also show one under Settings → Pair another device.'
      : 'Enter the six-digit code shown on your other device.' }),
    form, h('a', { class: 'link', href: '#/connect', text: 'Use a different server' }));
}

function viewSettings() {
  setTitle('Settings');
  const page = h('div', { class: 'page' }, h('h1', { class: 'page-title', text: 'Settings' }));
  const serverList = h('ul', { class: 'list' }, state.prefs.servers.map((server) => h('li', { class: 'list-row' },
    h('div', { class: 'list-text' },
      h('span', { class: 'list-title', text: server.name || server.url }),
      h('span', { class: 'list-meta', text: `${server.url}${server.scope === 'kids' ? ' · Kids device' : ''}` })),
    state.server && server.id === state.server.id
      ? h('span', { class: 'tag', text: state.reachable ? 'Connected' : 'Unreachable' })
      : button('Switch', { className: 'btn btn-small', onClick: async () => {
        await activateServer(server.id);
        location.hash = state.profile ? '#/home' : '#/profiles';
        refresh();
        render();
      } }),
    button('', { className: 'btn btn-icon btn-small', iconName: 'close', title: `Forget ${server.name || server.url}`, onClick: async () => {
      state.prefs.servers = state.prefs.servers.filter((s) => s.id !== server.id);
      delete state.prefs.profileByServer[server.id];
      persistPrefs();
      for (const k of await state.kv.keys()) if (k.startsWith(`server:${server.id}:`)) await state.kv.delete(k);
      if (state.server && state.server.id === server.id) await activateServer(state.prefs.servers[0] ? state.prefs.servers[0].id : '');
      render();
    } }))));
  append(page, section('Servers', serverList, h('a', { class: 'btn', href: '#/connect' }, icon('add'), h('span', { text: 'Add a server' }))));

  if (state.server) {
    const codeBox = h('div', { class: 'pair-code', 'aria-live': 'polite' });
    append(page, section('Pair another device',
      h('p', { class: 'hint', text: 'Show a six-digit code here, then enter it on the new phone, tablet or TV.' }),
      h('div', { class: 'button-row' },
        state.server.scope !== 'kids' ? button('Full access code', { onClick: () => showCode('full') }) : null,
        button('Kids device code', { onClick: () => showCode('kids') })),
      codeBox));
    const showCode = async (scope) => {
      clear(codeBox);
      try {
        const started = await state.client.pairAnother(scope);
        append(codeBox, h('span', { class: 'code', text: started.code }),
          h('span', { class: 'hint', text: `${scope === 'kids' ? 'Kids' : 'Full'} access · valid 5 minutes` }));
      } catch (failure) {
        append(codeBox, h('span', { class: 'form-error', text: failure.message }));
      }
    };
    append(page, section('This device',
      h('p', { class: 'hint', text: state.profile ? `Watching as ${state.profile.name}.` : 'No profile chosen.' }),
      h('div', { class: 'button-row' },
        h('a', { class: 'btn', href: '#/profiles', text: 'Switch profile' }),
        button('Refresh library', { onClick: () => refresh().then(render) }),
        button('Clear offline copy', { onClick: async () => {
          for (const k of await state.kv.keys()) if (k.startsWith(`server:${state.server.id}:catalog`)) await state.kv.delete(k);
          if (globalThis.caches) await caches.delete('marquee-art-v1');
          artUrls.clear();
          state.snapshot = emptySnapshot();
          await refresh();
          render();
        } }),
        button('Unpair this device', { onClick: async () => {
          if (!confirm('Unpair this device from the server?')) return;
          try {
            await state.client.unpairSelf();
          } catch { /* forget it locally either way */ }
          state.prefs.servers = state.prefs.servers.filter((s) => s.id !== state.server.id);
          persistPrefs();
          await activateServer(state.prefs.servers[0] ? state.prefs.servers[0].id : '');
          render();
        } }))));
  }
  append(page, section('About', h('p', { class: 'hint', text: `Marquee web ${document.documentElement.dataset.version || ''}${state.capabilities ? ` · server ${state.capabilities.server || state.capabilities.kind || ''} ${state.capabilities.version || ''}` : ''}` })));
  return page;
}

let jobsTimer = 0;
function viewCloud(route) {
  setTitle('Cloud Library');
  if (!cloudAllowed()) {
    location.replace('#/home');
    return null;
  }
  const query = route.params.get('q') || '';
  const results = h('ul', { class: 'list' });
  const jobs = h('ul', { class: 'list', 'aria-live': 'polite' });
  const status = h('p', { class: 'hint' });
  const runSearch = async (text) => {
    clear(results);
    if (!text) return;
    status.textContent = 'Searching…';
    try {
      const found = await state.client.cloudSearch(text);
      const items = (found && (found.results || found.items)) || [];
      status.textContent = items.length === 0 ? 'No matches.' : '';
      for (const item of items) {
        const label = [item.year || '', item.kind || item.type || ''].filter(Boolean).join(' · ');
        append(results, h('li', { class: 'list-row' },
          h('div', { class: 'list-text' }, h('span', { class: 'list-title', text: item.title || item.name || 'Untitled' }), h('span', { class: 'list-meta', text: label }),
            item.overview ? h('span', { class: 'list-meta clamp', text: item.overview }) : null),
          item.in_library ? h('span', { class: 'tag', text: 'In library' }) : button('Get', { className: 'btn btn-small btn-primary', onClick: async (event) => {
            event.currentTarget.disabled = true;
            try {
              await state.client.cloudRequest({ id: item.id, kind: item.kind || item.type || 'movie', title: item.title || item.name, year: item.year });
              pollJobs();
            } catch (failure) {
              status.textContent = failure.message;
            }
          } })));
      }
    } catch (failure) {
      status.textContent = failure.message;
    }
  };
  const pollJobs = async () => {
    clearTimeout(jobsTimer);
    if (parseRoute().name !== 'cloud') return;
    try {
      const response = await state.client.cloudJobs();
      const list = (response && (response.jobs || response.items)) || [];
      clear(jobs);
      if (list.length === 0) append(jobs, h('li', { class: 'hint', text: 'Nothing in the queue.' }));
      for (const job of list) {
        const raw = Number(job.progress);
        const percent = Number.isFinite(raw) ? Math.round(raw <= 1 ? raw * 100 : raw) : null;
        append(jobs, h('li', { class: 'list-row' },
          h('div', { class: 'list-text' }, h('span', { class: 'list-title', text: job.title || job.name || job.id }),
            h('span', { class: 'list-meta', text: [job.status || job.state || '', percent !== null ? `${percent}%` : ''].filter(Boolean).join(' · ') }),
            percent !== null ? h('div', { class: 'progress progress-inline' }, h('div', { class: 'progress-fill', style: { width: `${Math.min(100, percent)}%` } })) : null),
          ['done', 'completed', 'failed', 'cancelled', 'canceled'].includes(String(job.status || job.state).toLowerCase()) ? null
            : button('', { className: 'btn btn-icon btn-small', iconName: 'close', title: `Cancel ${job.title || ''}`, onClick: async () => {
              try { await state.client.cloudCancel(job.id); } catch { /* shown on next poll */ }
              pollJobs();
            } })));
      }
    } catch (failure) {
      clear(jobs);
      append(jobs, h('li', { class: 'hint', text: failure.message }));
    }
    jobsTimer = setTimeout(pollJobs, 3000);
  };
  const input = h('input', { type: 'search', class: 'search-input', placeholder: 'Find a movie or show to add', value: query, 'aria-label': 'Search the cloud library', enterkeyhint: 'search' });
  const form = h('form', { class: 'search-form', on: { submit: (event) => {
    event.preventDefault();
    history.replaceState(null, '', `#/cloud?q=${encodeURIComponent(input.value)}`);
    runSearch(input.value.trim());
  } } }, input, h('button', { type: 'submit', class: 'btn btn-primary', text: 'Search' }));
  runSearch(query);
  pollJobs();
  return h('div', { class: 'page' }, h('h1', { class: 'page-title', text: 'Cloud Library' }), form, status, results,
    section('Queue', jobs));
}

function viewPlay(route) {
  const title = ID_PATTERN.test(route.arg) ? state.snapshot.titles[route.arg] : null;
  if (!title || !allows(profileLevel(), title)) return viewNotFound();
  startPlayer(title, route.params.get('from') === 'start');
  return null;
}

function startPlayer(title, fromStart) {
  if (state.player) return;
  const returnTo = history.state && history.state.returnTo;
  state.player = openPlayer({
    title,
    fromStart,
    client: state.client,
    profile: state.profile,
    level: profileLevel(),
    snapshot: () => state.snapshot,
    progress: () => state.progress,
    record: recordProgress,
    kv: state.kv,
    storyKey: (id) => `${key('story')}:${id}`,
    online: () => state.reachable,
    artwork: (item, kind) => (item.artwork && item.artwork[kind] ? loadArtwork(item.id, kind) : Promise.resolve('')),
    onClose: () => {
      state.player = null;
      document.body.classList.remove('playing');
      if (parseRoute().name === 'play') {
        if (returnTo !== undefined || history.length > 1) history.back();
        else location.replace('#/home');
      }
      setTimeout(render, 0);
    },
    onNavigate: (next) => {
      // The player moved to another title (next episode): the address follows.
      history.replaceState(history.state, '', `#/play/${next.id}`);
    },
  });
  document.body.classList.add('playing');
}

// ---------------------------------------------------------------- boot

async function boot() {
  document.documentElement.dataset.version = '1';
  if ('serviceWorker' in navigator && /^https?:$/.test(location.protocol)) {
    navigator.serviceWorker.register('sw.js', { scope: './' }).catch(() => {});
  }
  await activateServer(state.prefs.activeServerId);
  render();
  if (state.server) refresh();
  setInterval(() => {
    if (document.visibilityState === 'visible' && !state.player) refresh();
  }, REFRESH_MS);
  window.addEventListener('online', () => refresh());
  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState === 'visible') refresh();
  });
}

window.marquee = { state, refresh, render };
boot();
