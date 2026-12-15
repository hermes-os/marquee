// Branching films (Black Mirror: Bandersnatch) played from one all-segments
// file. A line-for-line port of the desktop's src/story/BranchingFilm.cpp and
// StoryEngine.cpp: the same map format (scripts/bandersnatch-map.py), the
// same precondition evaluation with JavaScript truthiness, the same rules for
// moments, choices, groups and stops. Nothing here touches the <video>; the
// player feeds positions in and carries out the seeks it gets back.

const DURATION_TOLERANCE_MS = 3000;

export function foldTitle(title) {
  return String(title || '').toLowerCase().replace(/[^\p{L}\p{N}]/gu, '');
}

function truthy(value) {
  if (value === undefined || value === null) return false;
  if (typeof value === 'number') return value !== 0 && !Number.isNaN(value);
  if (typeof value === 'string') return value.length > 0;
  return Boolean(value);
}

function looselyEqual(left, right) {
  // JavaScript's == for the values a precondition compares.
  // eslint-disable-next-line eqeqeq
  return left == right;
}

function evaluate(expression, state) {
  if (!Array.isArray(expression)) {
    if (typeof expression === 'boolean' || typeof expression === 'string') return expression;
    return true;
  }
  const op = expression[0];
  if (op === 'persistentState') return state[expression[1]];
  if (op === 'not') return !truthy(evaluate(expression[1], state));
  if (op === 'and' || op === 'or') {
    const isAnd = op === 'and';
    let last = isAnd;
    for (let index = 1; index < expression.length; index += 1) {
      last = evaluate(expression[index], state);
      if (truthy(last) !== isAnd) return last;
    }
    return last;
  }
  if (op === 'eql' && expression.length === 3) {
    return looselyEqual(evaluate(expression[1], state), evaluate(expression[2], state));
  }
  return true;
}

export class BranchingFilm {
  constructor(map) {
    if (!map || typeof map !== 'object' || !map.segments || !map.initialSegment) {
      throw new Error('not a story map');
    }
    this.title = map.title || '';
    this.match = map.match || {};
    this.fileDurationMs = Number(this.match.durationMs) || 0;
    this.nominalDurationMs = Number(map.nominalDurationMs) || 0;
    this.initialSegment = map.initialSegment;
    this.initialState = { ...(map.initialState || {}) };
    this.preconditions = map.preconditions || {};
    this.groups = map.segmentGroups || {};
    this.segments = {};
    for (const [id, raw] of Object.entries(map.segments)) {
      const segment = {
        id,
        startMs: Number(raw.start),
        endMs: raw.end === undefined ? null : Number(raw.end),
        defaultNext: raw.defaultNext || '',
        credits: Boolean(raw.credits),
        storyEnd: Boolean(raw.storyEnd),
        moments: (raw.moments || []).map((moment) => ({
          kind: moment.kind,
          startMs: Number(moment.start),
          endMs: Number(moment.end),
          displayMs: moment.display === undefined ? Number(moment.start) : Number(moment.display),
          hideMs: moment.hide === undefined ? Number(moment.end) : Number(moment.hide),
          defaultIndex: Number(moment.default || 0),
          immediate: Boolean(moment.immediate),
          question: moment.question || '',
          code: moment.code || '',
          precondition: moment.precondition,
          impression: moment.impression && typeof moment.impression === 'object' ? moment.impression : {},
          choices: (moment.choices || []).map((choice) => ({
            id: choice.id || '',
            label: choice.label || '',
            segmentId: choice.segment || '',
            groupId: choice.group || '',
            impression: choice.impression && typeof choice.impression === 'object' ? choice.impression : {},
            credits: Boolean(choice.credits),
          })),
        })),
      };
      this.segments[id] = segment;
    }
    this.order = Object.keys(this.segments).sort((a, b) => this.segments[a].startMs - this.segments[b].startMs);
    if (!this.segments[this.initialSegment]) throw new Error('the map has no initial segment');
  }

  matchesTitle(title, year) {
    const keys = (this.match.titles || []).map(foldTitle);
    return Number(year) === Number(this.match.year) && keys.includes(foldTitle(title));
  }

  matchesDuration(seconds) {
    if (!(seconds > 0) || !Number.isFinite(seconds)) return false;
    return Math.abs(Math.round(seconds * 1000) - this.fileDurationMs) <= DURATION_TOLERANCE_MS;
  }

  segment(id) {
    return this.segments[id] || null;
  }

  segmentAt(ms) {
    let found = null;
    for (const id of this.order) {
      if (this.segments[id].startMs <= ms) found = this.segments[id];
      else break;
    }
    return found;
  }

  holds(expression, state) {
    if (expression === undefined || expression === null) return true;
    return truthy(evaluate(expression, state));
  }

  namedPreconditionHolds(id, state) {
    return !(id in this.preconditions) || this.holds(this.preconditions[id], state);
  }

  hasGroup(id) {
    return Object.prototype.hasOwnProperty.call(this.groups, id);
  }

  resolveGroup(groupId, state) {
    const entries = this.groups[groupId];
    if (!entries) return '';
    for (const entry of entries) {
      if (typeof entry === 'string') {
        if (this.namedPreconditionHolds(entry, state)) return entry;
        continue;
      }
      if (entry.precondition && !this.namedPreconditionHolds(entry.precondition, state)) continue;
      if (entry.segmentGroup) return this.resolveGroup(entry.segmentGroup, state);
      return entry.segment || '';
    }
    return '';
  }
}

export class StoryEngine {
  constructor(film) {
    this.film = film;
    this.start();
  }

  start(bookmark = null) {
    this.history = [];
    this.finished = false;
    this.state = { ...this.film.initialState };
    this.entryElapsedMs = 0;
    let first = this.film.segment(this.film.initialSegment);
    if (bookmark) {
      Object.assign(this.state, bookmark.state || {});
      if (!bookmark.finished) {
        const saved = this.film.segment(bookmark.segment);
        if (saved) {
          first = saved;
          this.entryElapsedMs = Math.max(0, Number(bookmark.elapsedMs) || 0);
        }
      }
    }
    this.enter(first);
  }

  enter(segment) {
    this.current = segment;
    this.entryState = { ...this.state };
    this.live = segment.moments.map(() => false);
    this.pending = { moment: -1, choice: -1, taken: false };
    this.lastMs = segment.startMs;
    this.history.push(segment.id);
    if (segment.credits) this.finished = true;
  }

  resolveNext(state) {
    let next = '';
    if (this.pending.moment >= 0) {
      const choice = this.current.moments[this.pending.moment].choices[this.pending.choice];
      if (choice.segmentId) next = choice.segmentId;
      else if (choice.groupId) next = this.film.resolveGroup(choice.groupId, state);
      Object.assign(state, choice.impression);
    }
    if (!next && this.film.hasGroup(this.current.id)) next = this.film.resolveGroup(this.current.id, state);
    if (!next) next = this.current.defaultNext;
    return next;
  }

  plannedNext() {
    return this.resolveNext({ ...this.state });
  }

  stopMs() {
    if (this.current.endMs === null) return null;
    const next = this.film.segment(this.plannedNext());
    if (next && next.startMs === this.current.endMs) return null;
    return this.current.endMs;
  }

  leave(atMs, halted = false) {
    const state = { ...this.state };
    const nextId = this.resolveNext(state);
    this.state = state;
    const next = this.film.segment(nextId);
    if (!next) return { seekToMs: null, exit: true };
    this.entryElapsedMs += Math.max(0, atMs - this.current.startMs);
    const continues = !halted && this.current.endMs !== null && atMs >= this.current.endMs
      && next.startMs === this.current.endMs;
    this.enter(next);
    return { seekToMs: continues ? null : next.startMs, exit: false };
  }

  advance(ms) {
    const step = { seekToMs: null, exit: false };
    if (ms < this.current.startMs) return step;
    while (this.current.endMs !== null && ms >= this.current.endMs) {
      const left = this.leave(this.current.endMs);
      if (left.exit || left.seekToMs !== null) return left;
    }
    this.lastMs = ms;
    this.updateMoments(ms, step);
    return step;
  }

  finishSegment() {
    if (this.current.endMs === null) return { seekToMs: null, exit: false };
    return this.leave(this.current.endMs, true);
  }

  updateMoments(ms, step) {
    this.current.moments.forEach((moment, index) => {
      const live = ms >= moment.startMs && ms < moment.endMs && this.film.holds(moment.precondition, this.state);
      if (live === this.live[index]) return;
      this.live[index] = live;
      if (!live) {
        if (this.pending.moment === index) this.pending = { moment: -1, choice: -1, taken: false };
        return;
      }
      Object.assign(this.state, moment.impression);
      if (moment.kind === 'choice' || moment.kind === 'code') {
        this.pending = { moment: index, choice: moment.defaultIndex, taken: false };
      } else if (moment.kind === 'exit') {
        step.exit = true;
      }
    });
  }

  choicePoint() {
    return this.pending.moment >= 0 ? this.current.moments[this.pending.moment] : null;
  }

  choiceShown() {
    const moment = this.choicePoint();
    return Boolean(moment) && !this.pending.taken && this.lastMs >= moment.displayMs && this.lastMs < moment.hideMs;
  }

  selectedChoice() {
    return this.pending.choice;
  }

  choose(index) {
    const moment = this.choicePoint();
    if (!moment || !this.choiceShown() || index < 0 || index >= moment.choices.length) return null;
    this.pending.choice = index;
    this.pending.taken = true;
    if (moment.immediate) return this.leave(this.lastMs);
    return { seekToMs: null, exit: false };
  }

  enterCode(digits) {
    const moment = this.choicePoint();
    if (!moment || moment.kind !== 'code') return null;
    return this.choose(digits === moment.code ? 0 : 1);
  }

  elapsedMs(ms) {
    let into = Math.max(0, ms - this.current.startMs);
    if (this.current.endMs !== null) into = Math.min(into, this.current.endMs - this.current.startMs);
    return this.entryElapsedMs + into;
  }

  bookmark() {
    if (this.finished) {
      return { segment: this.film.initialSegment, state: { ...this.state }, elapsedMs: 0, finished: true };
    }
    return { segment: this.current.id, state: { ...this.entryState }, elapsedMs: this.entryElapsedMs };
  }
}
