// The JavaScript story engine against the shipped Bandersnatch map: the same
// paths tests/story/tst_story_engine.cpp pins for the desktop engine, so the
// phone and the TV agree on where every choice leads.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import { BranchingFilm, StoryEngine } from '../../../web/js/story.js';

const map = JSON.parse(readFileSync(new URL('../../../resources/interactive/bandersnatch.json', import.meta.url)));
const film = new BranchingFilm(map);

const DEFAULTS_PREFIX = '1A 1E 1H 8A 1HA 1Qtt 2B 1R 3B SS13 3Ax 3C 3J 3R 3U 3X 8B SS15 3Xxa 3Vfs 3Y SS17 3Vx 3Z 3AH 4C2';
const DEFAULTS_AFTER_4C2 = '7A 7B 7C 7D 7L SS51 R4 3M 3N 8L SS20 3Nx 3Q 3S ZHw6 3AC2 5A 5H 5V 5QA 5UA 5AD 5AF 8Q SS52 Z7c '
  + '5VA 5Mp 8K S37A R2 3AD3 8J 8JA SS57 R6 3AF1 6A';
const words = (text) => text.split(' ').filter(Boolean);

// The desktop test's `play`: answer only the listed choice points, let every
// other one time out on its default.
function play(picks, from = null, maxSegments = 300) {
  const engine = new StoryEngine(film);
  engine.start(from);
  let position = engine.current.startMs;
  let finished = 'running';
  const answered = new Set();
  const remaining = [...picks];
  for (let guard = 0; guard < 100000; guard += 1) {
    const segment = engine.current;
    const choice = engine.choicePoint();
    if (choice && engine.choiceShown()) {
      const key = `${segment.id}/${segment.moments.indexOf(choice)}`;
      const visit = `${key}#${engine.history.length}`;
      if (!answered.has(visit)) {
        answered.add(visit);
        const index = remaining.findIndex(([k]) => k === key);
        if (index >= 0) {
          const [, pick] = remaining.splice(index, 1)[0];
          const step = choice.kind === 'code' ? engine.enterCode(pick === 0 ? choice.code : '11111') : engine.choose(pick);
          if (step && step.seekToMs !== null) {
            position = step.seekToMs;
            engine.advance(position);
          }
        }
        continue;
      }
    }
    if (engine.history.length > maxSegments) { finished = 'maxSegments'; break; }
    if (position >= film.fileDurationMs) { finished = 'endOfFile'; break; }
    let next = segment.endMs === null ? film.fileDurationMs : segment.endMs;
    for (const moment of segment.moments) {
      for (const edge of [moment.startMs, moment.endMs, moment.displayMs]) {
        if (edge > position && edge < next) next = edge;
      }
    }
    position = next;
    let step = engine.advance(position);
    if (!step.exit && step.seekToMs !== null) {
      position = step.seekToMs;
      step = engine.advance(position);
    }
    if (step.exit) { finished = 'exitToPostPlay'; break; }
  }
  return { sequence: engine.history, finished, state: engine.state };
}

function runToChoicePoint(engine) {
  for (const moment of engine.current.moments) {
    if (moment.kind === 'choice' || moment.kind === 'code') {
      engine.advance(moment.displayMs);
      return engine.choicePoint();
    }
  }
  return null;
}

test('the shipped map tiles the master file', () => {
  assert.equal(film.order.length, 250);
  assert.equal(film.initialSegment, '1A');
  assert.equal(film.fileDurationMs, 18734240);
  assert.equal(film.segmentAt(0).id, '1A');
  assert.equal(film.segmentAt(153519).id, '1A');
  assert.equal(film.segmentAt(153520).id, '1E');
  assert.equal(film.segmentAt(18734000).id, 'IDNT');
  assert.deepEqual(film.segment('1A').moments[0].choices.map((c) => c.label), ['SUGAR PUFFS', 'FROSTIES']);
});

test('the film is known by title, year and length', () => {
  assert.ok(film.matchesTitle('Black Mirror: Bandersnatch', 2018));
  assert.ok(film.matchesTitle('Bandersnatch', 2018));
  assert.ok(!film.matchesTitle('Black Mirror Bandersnatch', 2019));
  assert.ok(!film.matchesTitle('Bandersnatch Returns', 2018));
  assert.ok(film.matchesDuration(18734.24));
  assert.ok(film.matchesDuration(18733));
  assert.ok(!film.matchesDuration(93 * 60));
  assert.ok(!film.matchesDuration(0));
  assert.ok(!film.matchesDuration(Infinity));
});

test('preconditions evaluate as the reference player does', () => {
  const state = { a: true, b: false, s: 't' };
  assert.ok(film.holds(undefined, state));
  assert.ok(film.holds(['persistentState', 'a'], state));
  assert.ok(!film.holds(['persistentState', 'b'], state));
  assert.ok(film.holds(['persistentState', 's'], state));
  assert.ok(film.holds(['not', ['persistentState', 'b']], state));
  assert.ok(!film.holds(['and', ['persistentState', 'a'], ['persistentState', 'b']], state));
  assert.ok(film.holds(['or', ['persistentState', 'b'], ['persistentState', 'a']], state));
  assert.ok(film.holds(['eql', ['persistentState', 's'], 't'], state));
  assert.ok(film.holds(['eql', ['persistentState', 'b'], false], state));
  assert.ok(!film.holds(['persistentState', 'missing'], state));
});

test('the all-defaults path from 1A reaches the credits', () => {
  const played = play([]);
  assert.deepEqual(played.sequence, words(`${DEFAULTS_PREFIX} ${DEFAULTS_AFTER_4C2} 6D 8D 0Cr4`));
  assert.equal(played.sequence.length, 67);
  assert.equal(played.finished, 'exitToPostPlay');
});

test('the Netflix path fights and ends in the credits', () => {
  const played = play([['4C2/0', 0], ['7D/1', 1]]);
  assert.deepEqual(played.sequence, words(`${DEFAULTS_PREFIX} 7A 7B 7C 7D 7H 7K SS51 R4 3M 3N 8L SS20 3Nx 3Q 3S ZHw6 3AC2 5A 5H 5V `
    + '5QA 5UA 5AD 5AF 8Q SS52 Z7c 5VA 5Mp 8K S37A R2 3AD3 8J 8JA SS57 R6 3AF1 6A 6D 8D 0Cr4'));
  assert.equal(played.finished, 'exitToPostPlay');
});

test('the phone code reaches the toy ending and the end of the file', () => {
  const played = play([['6A/1', 0]]);
  assert.deepEqual(played.sequence, words(`${DEFAULTS_PREFIX} ${DEFAULTS_AFTER_4C2} 6C 8D 0cr3 IDNT`));
  assert.equal(played.finished, 'endOfFile');
});

test("an ending's exit to credits jumps at once", () => {
  const played = play([['SS51/1', 1]]);
  assert.deepEqual(played.sequence, words(`${DEFAULTS_PREFIX} 7A 7B 7C 7D 7L SS51 0cr2`));
  assert.equal(played.finished, 'exitToPostPlay');
});

test('a continuing choice needs no stop and a jump stops at the segment end', () => {
  const engine = new StoryEngine(film);
  assert.ok(runToChoicePoint(engine));
  assert.ok(engine.choiceShown());
  assert.equal(engine.selectedChoice(), 0);
  assert.equal(engine.plannedNext(), '1E');
  assert.equal(engine.stopMs(), null);
  assert.ok(engine.choose(1));
  assert.ok(!engine.choiceShown());
  assert.equal(engine.plannedNext(), '1D');
  assert.equal(engine.stopMs(), 153520);
  const step = engine.finishSegment();
  assert.equal(step.seekToMs, 5442480);
  assert.equal(engine.current.id, '1D');
  assert.equal(engine.elapsedMs(5442480), 153520);
});

test('the default is taken when the zone ends without a pick', () => {
  const engine = new StoryEngine(film);
  runToChoicePoint(engine);
  engine.advance(149520);
  assert.ok(!engine.choiceShown());
  assert.equal(engine.choose(1), null);
  const step = engine.advance(153520);
  assert.equal(step.seekToMs, null);
  assert.equal(engine.current.id, '1E');
});

test('a bookmark resumes the segment with its state, and the credits reset it', () => {
  const engine = new StoryEngine(film);
  runToChoicePoint(engine);
  engine.choose(1);
  engine.finishSegment();
  const bookmark = engine.bookmark();
  assert.equal(bookmark.segment, '1D');
  assert.equal(bookmark.elapsedMs, 153520);
  const resumed = new StoryEngine(film);
  resumed.start(JSON.parse(JSON.stringify(bookmark)));
  assert.equal(resumed.current.id, '1D');
  assert.deepEqual(resumed.state, bookmark.state);

  const played = play([['SS51/1', 1]]);
  assert.equal(played.sequence.at(-1), '0cr2');
  const finished = new StoryEngine(film);
  finished.start({ segment: '0cr2', state: played.state, elapsedMs: 9, finished: true });
  assert.equal(finished.current.id, '1A');
});

test('the keypad takes the code or fails', () => {
  const engine = new StoryEngine(film);
  engine.start({ segment: '6A', state: film.initialState, elapsedMs: 0 });
  const moments = engine.current.moments.filter((m) => m.kind === 'code');
  assert.equal(moments.length, 1);
  assert.equal(moments[0].code, '20541');
  engine.advance(moments[0].displayMs);
  assert.ok(engine.enterCode('11111'));
  assert.equal(engine.plannedNext(), '6D');
  const right = new StoryEngine(film);
  right.start({ segment: '6A', state: film.initialState, elapsedMs: 0 });
  right.advance(moments[0].displayMs);
  right.enterCode('20541');
  assert.equal(right.plannedNext(), '6C');
});

test('a map that is not one is refused', () => {
  assert.throws(() => new BranchingFilm({}));
  assert.throws(() => new BranchingFilm(null));
});
