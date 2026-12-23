// The web client's library rules: catalog merging, the Kids rule, progress
// rules and sync, Home's rows, Play Something, search and cue parsing.

import assert from 'node:assert/strict';
import test from 'node:test';
import {
  MATURITY, allows, applyCatalog, dirtyEntries, emptySnapshot, episodesOf, heroItems, homeRows,
  isResumePoint, markClean, mergeProgress, movies, nextEpisode, parseCues, playSomething, progressEntry,
  search, upNext, validSnapshot, watchedToTheEnd, formatClock, formatRuntime,
} from '../../../web/js/library.js';

const movie = (id, extra = {}) => ({
  id, kind: 'movie', title: id, sort_title: id, year: 2000, duration_ms: 90 * 60000, maturity_level: 3,
  genres: [], available: true, artwork: { poster: true, fanart: true }, added_at: '2026-01-01T00:00:00.000Z', ...extra,
});
const episode = (id, season, number, extra = {}) => ({
  id, kind: 'episode', title: 'Show', show_id: 's-1', show_title: 'Show', season, episode: number,
  episode_title: `Ep ${number}`, maturity_level: 3, available: true, artwork: {}, ...extra,
});

function snapshotOf(titles, shows = []) {
  return applyCatalog(emptySnapshot(), { full: true, cursor: 'e.1', titles, shows, removed: [] });
}

test('watch rules match the desktop player', () => {
  const hour = 60 * 60 * 1000;
  assert.ok(watchedToTheEnd(0.9 * hour, hour));
  assert.ok(watchedToTheEnd(hour - 4 * 60000, hour));
  assert.ok(!watchedToTheEnd(30 * 60000, hour));
  assert.ok(!watchedToTheEnd(100, 0));
  assert.ok(isResumePoint(121000, hour));
  assert.ok(!isResumePoint(60000, hour));
  assert.ok(!isResumePoint(200000, 4 * 60000));
  assert.equal(progressEntry('m', 60000, hour), null);
  assert.deepEqual(
    { ...progressEntry('m', 0.95 * hour, hour, new Date('2026-01-01T00:00:00Z')) },
    { id: 'm', position_ms: 0, duration_ms: hour, watched: true, updated_at: '2026-01-01T00:00:00.000Z' },
  );
  assert.equal(progressEntry('m', 30 * 60000, hour).position_ms, 30 * 60000);
});

test('Kids sees Kids and Family; every other level up to its own', () => {
  const kidsTitle = movie('k', { maturity_level: MATURITY.kids });
  const family = movie('f', { maturity_level: MATURITY.family });
  const teen = movie('t', { maturity_level: MATURITY.teen });
  const adult = movie('a', { maturity_level: MATURITY.adult });
  const unknown = movie('u', { maturity_level: undefined });
  assert.deepEqual([kidsTitle, family, teen, adult, unknown].filter((t) => allows(MATURITY.kids, t)).map((t) => t.id), ['k', 'f']);
  assert.deepEqual([kidsTitle, family, teen, adult].filter((t) => allows(MATURITY.teen, t)).map((t) => t.id), ['k', 'f', 't']);
  assert.ok(allows(MATURITY.adult, unknown));
  // Unclassified is Adult, so it never reaches Kids.
  assert.ok(!allows(MATURITY.kids, unknown));
});

test('a catalog delta adds, replaces and removes; a full snapshot starts over', () => {
  const first = snapshotOf([movie('a'), movie('b')]);
  const delta = applyCatalog(first, { full: false, cursor: 'e.2', titles: [movie('b', { title: 'B2' }), movie('c')], removed: ['a'] });
  assert.deepEqual(Object.keys(delta.titles).sort(), ['b', 'c']);
  assert.equal(delta.titles.b.title, 'B2');
  assert.equal(delta.cursor, 'e.2');
  // The earlier snapshot is not changed under its holder.
  assert.ok(first.titles.a);
  const full = applyCatalog(delta, { full: true, cursor: 'f.1', titles: [movie('z')] });
  assert.deepEqual(Object.keys(full.titles), ['z']);
  assert.ok(validSnapshot(full));
  assert.ok(!validSnapshot({ titles: [] }));
  assert.ok(!validSnapshot(null));
  // A damaged stored snapshot is not merged into.
  const repaired = applyCatalog({ titles: 'garbage' }, { full: false, cursor: 'e.3', titles: [movie('q')] });
  assert.deepEqual(Object.keys(repaired.titles), ['q']);
});

test('progress merges by updated_at and keeps unsent entries until the server takes them', () => {
  const local = mergeProgress({}, [{ id: 'a', position_ms: 5, updated_at: '2026-01-02T00:00:00.000Z', dirty: true }]);
  const merged = mergeProgress(local, [
    { id: 'a', position_ms: 1, updated_at: '2026-01-01T00:00:00.000Z' },
    { id: 'b', position_ms: 2, updated_at: '2026-01-01T00:00:00.000Z' },
  ]);
  assert.equal(merged.a.position_ms, 5);
  assert.equal(merged.a.dirty, true);
  assert.equal(merged.b.position_ms, 2);
  assert.deepEqual(dirtyEntries(merged).map((e) => e.id), ['a']);
  assert.ok(!('dirty' in dirtyEntries(merged)[0]));
  const clean = markClean(merged, ['a'], [{ id: 'a', position_ms: 7, updated_at: '2026-01-03T00:00:00.000Z' }]);
  assert.equal(clean.a.position_ms, 7);
  assert.equal(dirtyEntries(clean).length, 0);
  // Order does not matter: the same entries meet in either order.
  const x = mergeProgress(mergeProgress({}, [{ id: 'a', updated_at: '1' }]), [{ id: 'a', updated_at: '2' }]);
  const y = mergeProgress(mergeProgress({}, [{ id: 'a', updated_at: '2' }]), [{ id: 'a', updated_at: '1' }]);
  assert.deepEqual(x, y);
});

test('Play Something picks only unwatched movies and nothing when there is none', () => {
  const snapshot = snapshotOf([movie('m1'), movie('m2'), episode('e1', 1, 1)]);
  const progress = { m1: { id: 'm1', watched: true, updated_at: '1' } };
  for (let i = 0; i < 20; i += 1) {
    assert.equal(playSomething(snapshot, MATURITY.adult, progress, () => i / 20).id, 'm2');
  }
  assert.equal(playSomething(snapshot, MATURITY.adult, { ...progress, m2: { id: 'm2', watched: true } }), null);
  assert.equal(playSomething(snapshotOf([episode('e1', 1, 1)]), MATURITY.adult, {}), null);
  assert.equal(playSomething(snapshotOf([movie('adult')]), MATURITY.kids, {}), null);
});

test('Home rows: Continue Watching and Recently Watched by recency, never a hidden title', () => {
  const snapshot = snapshotOf([
    movie('m1'), movie('m2', { genres: ['Documentary'] }), movie('m3', { genres: ['Documentary'] }),
    movie('kid', { maturity_level: 0, genres: ['Kids'] }), movie('kid2', { maturity_level: 1, genres: ['Kids'] }),
    episode('e1', 1, 1), episode('e2', 1, 2),
  ], [{ id: 's-1', kind: 'show', title: 'Show', sort_title: 'show', artwork: {} }]);
  const progress = {
    m1: { id: 'm1', position_ms: 600000, watched: false, updated_at: '2026-01-01T00:00:00.000Z' },
    m2: { id: 'm2', position_ms: 700000, watched: false, updated_at: '2026-01-03T00:00:00.000Z' },
    e1: { id: 'e1', position_ms: 0, watched: true, updated_at: '2026-01-02T00:00:00.000Z' },
  };
  const rows = homeRows(snapshot, MATURITY.adult, progress);
  const byId = Object.fromEntries(rows.map((r) => [r.id, r.items.map((i) => i.id)]));
  assert.deepEqual(byId.continue, ['m2', 'm1']);
  assert.deepEqual(byId['recently-watched'], ['s-1']);
  assert.ok(byId['genre-Documentary']);

  const kidsRows = homeRows(snapshot, MATURITY.kids, progress);
  const everything = kidsRows.flatMap((r) => r.items.map((i) => i.id));
  assert.ok(everything.length > 0);
  for (const id of everything) assert.ok(['kid', 'kid2'].includes(id), `${id} reached a Kids row`);
  assert.ok(!kidsRows.some((r) => /documentar/i.test(r.title)));
  for (const item of heroItems(snapshot, MATURITY.kids, progress)) assert.ok(['kid', 'kid2'].includes(item.id));
});

test('episodes, next episode and up next stay inside what the profile may see', () => {
  const snapshot = snapshotOf([episode('e1', 1, 1), episode('e3', 1, 3), episode('e2', 1, 2), episode('e4', 2, 1)]);
  assert.deepEqual(episodesOf(snapshot, 3, 's-1').map((e) => e.id), ['e1', 'e2', 'e3', 'e4']);
  assert.equal(nextEpisode(snapshot, 3, snapshot.titles.e3).id, 'e4');
  assert.equal(nextEpisode(snapshot, 3, snapshot.titles.e4), null);
  assert.equal(nextEpisode(snapshot, 0, snapshot.titles.e1), null);
  assert.equal(upNext(snapshot, 3, 's-1', {}).id, 'e1');
  assert.equal(upNext(snapshot, 3, 's-1', { e2: { id: 'e2', watched: true, updated_at: '2' } }).id, 'e3');
  assert.equal(upNext(snapshot, 3, 's-1', { e2: { id: 'e2', watched: false, position_ms: 5, updated_at: '2' } }).id, 'e2');
  // An entry at zero is no progress: a cleared history starts the show over,
  // and an episode marked unwatched is the one after the last watched.
  assert.equal(upNext(snapshot, 3, 's-1', { e2: { id: 'e2', watched: false, position_ms: 0, updated_at: '2' } }).id, 'e1');
  assert.equal(upNext(snapshot, 3, 's-1', {
    e1: { id: 'e1', watched: true, position_ms: 0, updated_at: '1' },
    e3: { id: 'e3', watched: false, position_ms: 0, updated_at: '3' },
  }).id, 'e2');
});

test('search finds titles, shows and people the profile may see', () => {
  const snapshot = snapshotOf([
    movie('alien', { title: 'Alien', sort_title: 'alien', cast: [{ name: 'Sigourney Weaver' }], director: 'Ridley Scott' }),
    movie('cartoon', { title: 'Cartoon Café', sort_title: 'cartoon cafe', maturity_level: 0 }),
    episode('e1', 1, 1, { episode_title: 'The Alien Visitor' }),
  ], [{ id: 's-1', kind: 'show', title: 'Show', sort_title: 'show', genres: ['Comedy'] }]);
  assert.deepEqual(search(snapshot, 3, 'alien').map((r) => r.id), ['alien', 'e1']);
  assert.deepEqual(search(snapshot, 3, 'weaver').map((r) => r.id), ['alien']);
  assert.deepEqual(search(snapshot, 3, 'cafe').map((r) => r.id), ['cartoon']);
  assert.deepEqual(search(snapshot, 3, 'comedy').map((r) => r.id), ['s-1']);
  assert.deepEqual(search(snapshot, 0, 'alien'), []);
  assert.deepEqual(search(snapshot, 3, '   '), []);
  assert.deepEqual(movies(snapshot, 0).map((m) => m.id), ['cartoon']);
});

test('cues parse from WebVTT and SRT and lose their markup', () => {
  const cues = parseCues('WEBVTT\n\n1\n00:00:01.000 --> 00:00:02.500 align:start\nHello <b>there</b>\n\n00:01:00,000 --> 00:01:02,000\n<script>x</script>Two\nlines\n');
  assert.deepEqual(cues, [
    { start: 1, end: 2.5, text: 'Hello there' },
    { start: 60, end: 62, text: 'xTwo\nlines' },
  ]);
  assert.deepEqual(parseCues(''), []);
});

test('times format as the HUD and cards show them', () => {
  assert.equal(formatClock(0), '0:00');
  assert.equal(formatClock(75), '1:15');
  assert.equal(formatClock(3725), '1:02:05');
  assert.equal(formatRuntime(112 * 60000), '1h 52m');
  assert.equal(formatRuntime(47 * 60000), '47m');
  assert.equal(formatRuntime(0), '');
});
