// Library rules the web client applies to a cached catalog: merging catalog
// snapshots and deltas, the Kids rule, watch-progress rules, Home's rows,
// Play Something and search. Pure functions over plain data, so they run the
// same offline and under `node --test`.

export const MATURITY = { kids: 0, family: 1, teen: 2, adult: 3 };

// Desktop rules (src/playback/PlayerController.cpp): watched at 90 % or inside
// the last five minutes of a title longer than five minutes; a resume point
// only after two minutes, on a title at least five minutes long.
const CLOSING_CREDITS_MS = 5 * 60 * 1000;
const MINIMUM_RESUME_MS = 120 * 1000;
const MINIMUM_RESUMABLE_MS = 5 * 60 * 1000;
const ROW_LIMIT = 20;

export function watchedToTheEnd(positionMs, durationMs) {
  if (!(durationMs > 0)) return false;
  const nearlyAll = positionMs * 10 >= durationMs * 9;
  const inCredits = durationMs > CLOSING_CREDITS_MS && durationMs - positionMs <= CLOSING_CREDITS_MS;
  return nearlyAll || inCredits;
}

export function isResumePoint(positionMs, durationMs) {
  const shortTitle = durationMs > 0 && durationMs < MINIMUM_RESUMABLE_MS;
  return positionMs >= MINIMUM_RESUME_MS && !shortTitle;
}

// The entry the player records for a position, or null when nothing should
// be recorded (a glance at a title never replaces where the viewer was).
export function progressEntry(id, positionMs, durationMs, now = new Date()) {
  const position = Math.max(0, Math.round(positionMs));
  const duration = Math.max(0, Math.round(durationMs));
  if (watchedToTheEnd(position, duration)) {
    return { id, position_ms: 0, duration_ms: duration, watched: true, updated_at: now.toISOString() };
  }
  if (!isResumePoint(position, duration)) return null;
  return { id, position_ms: position, duration_ms: duration, watched: false, updated_at: now.toISOString() };
}

// Kids sees Kids and Family; Family and Teen see up to their own level; Adult
// sees everything (src/profiles/ContentPolicy.cpp `allows`). The server
// already filters for the profile; this keeps a cached catalog honest too.
export function allows(profileLevel, title) {
  const level = Number.isInteger(profileLevel) ? profileLevel : MATURITY.adult;
  if (level >= MATURITY.adult) return true;
  const ceiling = level <= MATURITY.kids ? MATURITY.family : level;
  const titleLevel = Number.isInteger(title.maturity_level) ? title.maturity_level : MATURITY.adult;
  return titleLevel <= ceiling;
}

export function emptySnapshot() {
  return { cursor: '', titles: {}, shows: {}, savedAt: '' };
}

// A snapshot is data the client wrote, but storage can hand back anything; a
// malformed one is discarded rather than trusted.
export function validSnapshot(value) {
  return Boolean(value) && typeof value === 'object' && typeof value.titles === 'object'
    && value.titles !== null && typeof value.shows === 'object' && value.shows !== null
    && typeof value.cursor === 'string';
}

export function applyCatalog(snapshot, response, now = new Date()) {
  const next = response.full || !validSnapshot(snapshot)
    ? emptySnapshot()
    : { cursor: snapshot.cursor, titles: { ...snapshot.titles }, shows: { ...snapshot.shows } };
  for (const title of response.titles || []) {
    if (title && typeof title.id === 'string') next.titles[title.id] = title;
  }
  for (const show of response.shows || []) {
    if (show && typeof show.id === 'string') next.shows[show.id] = show;
  }
  for (const id of response.removed || []) {
    delete next.titles[id];
    delete next.shows[id];
  }
  next.cursor = String(response.cursor || '');
  next.savedAt = now.toISOString();
  return next;
}

// Last-writer-wins by `updated_at`, the server's rule, so local and server
// copies converge whatever order they meet in.
export function mergeProgress(local, incoming) {
  const merged = { ...local };
  for (const entry of incoming) {
    if (!entry || typeof entry.id !== 'string') continue;
    const current = merged[entry.id];
    if (!current || String(entry.updated_at) > String(current.updated_at)) {
      merged[entry.id] = { ...entry, dirty: Boolean(entry.dirty) };
    }
  }
  return merged;
}

export function dirtyEntries(progress) {
  return Object.values(progress).filter((entry) => entry.dirty)
    .map(({ dirty, ...entry }) => entry);
}

export function markClean(progress, ids, serverEntries = []) {
  const next = { ...progress };
  for (const id of ids) {
    if (next[id]) next[id] = { ...next[id], dirty: false };
  }
  return mergeProgress(next, serverEntries);
}

export function visibleTitles(snapshot, profileLevel) {
  return Object.values(snapshot.titles || {})
    .filter((title) => title.available !== false && allows(profileLevel, title));
}

export function visibleShows(snapshot, profileLevel) {
  const titles = visibleTitles(snapshot, profileLevel);
  const showIds = new Set(titles.filter((t) => t.kind === 'episode').map((t) => t.show_id));
  return Object.values(snapshot.shows || {}).filter((show) => showIds.has(show.id));
}

const bySortTitle = (a, b) => String(a.sort_title || a.title).localeCompare(String(b.sort_title || b.title))
  || String(a.id).localeCompare(String(b.id));

export function movies(snapshot, level) {
  return visibleTitles(snapshot, level).filter((t) => t.kind === 'movie').sort(bySortTitle);
}

export function shows(snapshot, level) {
  return visibleShows(snapshot, level).sort(bySortTitle);
}

export function episodesOf(snapshot, level, showId) {
  return visibleTitles(snapshot, level)
    .filter((t) => t.kind === 'episode' && t.show_id === showId)
    .sort((a, b) => (a.season - b.season) || (a.episode - b.episode) || String(a.id).localeCompare(String(b.id)));
}

export function nextEpisode(snapshot, level, title) {
  if (!title || title.kind !== 'episode') return null;
  const list = episodesOf(snapshot, level, title.show_id);
  const index = list.findIndex((t) => t.id === title.id);
  return index >= 0 && index + 1 < list.length ? list[index + 1] : null;
}

// The episode a show's Play button starts: the one in progress, else the one
// after the last watched, else the first. An entry at zero that is not watched
// (Mark Unwatched, a cleared history) is no progress.
export function upNext(snapshot, level, showId, progress) {
  const list = episodesOf(snapshot, level, showId);
  if (list.length === 0) return null;
  let latest = null;
  for (const episode of list) {
    const entry = progress[episode.id];
    if (!entry || (!entry.watched && !(entry.position_ms > 0))) continue;
    if (!latest || String(entry.updated_at) > String(latest.entry.updated_at)) {
      latest = { episode, entry };
    }
  }
  if (!latest) return list[0];
  if (!latest.entry.watched) return latest.episode;
  const index = list.indexOf(latest.episode);
  return list[index + 1] || list[0];
}

// A seeded shuffle, so a row is stable through a day and changes the next.
export function seededShuffle(items, seed) {
  let state = 0;
  for (const char of String(seed)) state = (Math.imul(state, 31) + char.charCodeAt(0)) >>> 0;
  const next = () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = state;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
  const copy = [...items];
  for (let i = copy.length - 1; i > 0; i -= 1) {
    const j = Math.floor(next() * (i + 1));
    [copy[i], copy[j]] = [copy[j], copy[i]];
  }
  return copy;
}

// Play Something: an unwatched movie, never an episode; null when there is
// none, and the caller then does nothing at all.
export function playSomething(snapshot, level, progress, random = Math.random) {
  const pool = movies(snapshot, level).filter((t) => !(progress[t.id] && progress[t.id].watched));
  if (pool.length === 0) return null;
  return pool[Math.min(pool.length - 1, Math.floor(random() * pool.length))];
}

function decadeOf(year) {
  return year > 0 ? Math.floor(year / 10) * 10 : 0;
}

// Home: the hero, Continue Watching, Recently Watched, then curated rows.
// Each row is { id, title, items: [{ title|show }] }.
export function homeRows(snapshot, level, progress, today = new Date()) {
  const titles = visibleTitles(snapshot, level);
  const byId = Object.fromEntries(titles.map((t) => [t.id, t]));
  const showById = Object.fromEntries(visibleShows(snapshot, level).map((s) => [s.id, s]));
  const day = today.toISOString().slice(0, 10);
  const rows = [];
  const push = (id, title, items) => {
    if (items.length > 0) rows.push({ id, title, items: items.slice(0, ROW_LIMIT) });
  };

  const played = Object.values(progress)
    .filter((entry) => byId[entry.id])
    .sort((a, b) => String(b.updated_at).localeCompare(String(a.updated_at)));
  push('continue', 'Continue Watching',
    played.filter((e) => !e.watched && e.position_ms > 0).map((e) => byId[e.id]));
  const recentlyWatched = [];
  const seenShows = new Set();
  for (const entry of played.filter((e) => e.watched)) {
    const title = byId[entry.id];
    if (title.kind === 'episode') {
      if (seenShows.has(title.show_id) || !showById[title.show_id]) continue;
      seenShows.add(title.show_id);
      recentlyWatched.push(showById[title.show_id]);
    } else {
      recentlyWatched.push(title);
    }
  }
  push('recently-watched', 'Recently Watched', recentlyWatched);

  const movieList = titles.filter((t) => t.kind === 'movie');
  const showList = Object.values(showById);
  const added = (item) => String(item.added_at || '');
  push('recently-added', 'Recently Added',
    [...movieList, ...showList].sort((a, b) => added(b).localeCompare(added(a))));
  const unwatched = movieList.filter((t) => !(progress[t.id] && progress[t.id].watched));
  push('tonight', 'Short Tonight',
    seededShuffle(unwatched.filter((t) => t.duration_ms > 0 && t.duration_ms <= 100 * 60 * 1000), day));
  push('tv', 'TV Shows', [...showList].sort(bySortTitle));

  const genreCounts = new Map();
  for (const movie of movieList) {
    for (const genre of movie.genres || []) genreCounts.set(genre, (genreCounts.get(genre) || 0) + 1);
  }
  const kids = level <= MATURITY.kids;
  const genres = [...genreCounts.entries()]
    .filter(([genre, count]) => count >= 2 && !(kids && /documentar/i.test(genre)))
    .sort((a, b) => b[1] - a[1] || a[0].localeCompare(b[0]))
    .slice(0, 6);
  for (const [genre] of genres) {
    push(`genre-${genre}`, genre,
      seededShuffle(movieList.filter((m) => (m.genres || []).includes(genre)), `${day}-${genre}`));
  }
  const decades = [...new Set(movieList.map((m) => decadeOf(m.year)).filter(Boolean))].sort((a, b) => b - a);
  for (const decade of decades) {
    const inDecade = movieList.filter((m) => decadeOf(m.year) === decade);
    if (inDecade.length >= 2) push(`decade-${decade}`, `The ${decade}s`, seededShuffle(inDecade, `${day}-${decade}`));
  }
  push('all-movies', 'All Movies', [...movieList].sort(bySortTitle));
  return rows;
}

// The hero: titles with a backdrop, those in progress first, then a daily
// pick of the rest.
export function heroItems(snapshot, level, progress, today = new Date()) {
  const titles = visibleTitles(snapshot, level).filter((t) => t.kind === 'movie' && t.artwork && t.artwork.fanart);
  const shows = visibleShows(snapshot, level).filter((s) => s.artwork && s.artwork.fanart);
  const pool = seededShuffle([...titles, ...shows], today.toISOString().slice(0, 10));
  const inProgress = pool.filter((t) => progress[t.id] && !progress[t.id].watched && progress[t.id].position_ms > 0);
  const rest = pool.filter((t) => !inProgress.includes(t));
  return [...inProgress, ...rest].slice(0, 5);
}

function normalize(text) {
  return String(text || '').toLowerCase().normalize('NFKD').replace(/[\u0300-\u036f]/g, '');
}

// Search over what the viewer may see: titles, shows, episode titles,
// genres, people. Shows rank by name; an episode matches only by its own
// title so a show's name does not list every episode.
export function search(snapshot, level, query) {
  const words = normalize(query).split(/\s+/).filter(Boolean);
  if (words.length === 0) return [];
  const matches = (fields) => {
    const text = normalize(fields.filter(Boolean).join(' '));
    return words.every((word) => text.includes(word));
  };
  const people = (item) => [item.director, ...((item.cast || []).map((c) => c.name))];
  const results = [];
  for (const title of visibleTitles(snapshot, level)) {
    if (title.kind === 'movie' && matches([title.title, String(title.year || ''), ...(title.genres || []), ...people(title)])) {
      results.push({ item: title, rank: normalize(title.title).startsWith(words[0]) ? 0 : 1 });
    } else if (title.kind === 'episode' && matches([title.episode_title])) {
      results.push({ item: title, rank: 2 });
    }
  }
  for (const show of visibleShows(snapshot, level)) {
    if (matches([show.title, ...(show.genres || []), ...people(show)])) {
      results.push({ item: show, rank: normalize(show.title).startsWith(words[0]) ? 0 : 1 });
    }
  }
  return results.sort((a, b) => a.rank - b.rank || bySortTitle(a.item, b.item)).map((r) => r.item);
}

export function formatRuntime(ms) {
  if (!(ms > 0)) return '';
  const minutes = Math.floor(ms / 60000);
  return minutes >= 60 ? `${Math.floor(minutes / 60)}h ${minutes % 60}m` : `${minutes}m`;
}

export function formatClock(seconds) {
  const total = Math.max(0, Math.floor(Number(seconds) || 0));
  const h = Math.floor(total / 3600);
  const m = Math.floor((total % 3600) / 60);
  const s = total % 60;
  const two = (n) => String(n).padStart(2, '0');
  return h > 0 ? `${h}:${two(m)}:${two(s)}` : `${m}:${two(s)}`;
}

// A WebVTT (or SRT) file's cues as { start, end, text } in seconds, with tags
// stripped: the player draws cues as plain text.
export function parseCues(text) {
  const cues = [];
  const blocks = String(text || '').replace(/\r\n?/g, '\n').split(/\n{2,}/);
  const time = (value) => {
    const parts = value.trim().replace(',', '.').split(':').map(Number);
    if (parts.some((p) => Number.isNaN(p))) return NaN;
    return parts.reduce((total, part) => total * 60 + part, 0);
  };
  for (const block of blocks) {
    const lines = block.split('\n');
    const timing = lines.findIndex((line) => line.includes('-->'));
    if (timing < 0) continue;
    const [from, rest] = lines[timing].split('-->');
    const start = time(from);
    const end = time(String(rest).trim().split(/\s+/)[0]);
    if (Number.isNaN(start) || Number.isNaN(end)) continue;
    const body = lines.slice(timing + 1).join('\n').replace(/<[^>]*>/g, '').trim();
    if (body) cues.push({ start, end, text: body });
  }
  return cues;
}
