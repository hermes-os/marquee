// The fragmented-MP4 reader (`Fmp4Stream`) end to end, in simulated time:
// a fake <video>, a fake MediaSource whose buffer keeps time ranges, and a
// fake server that sends a film in two-second fragments with a keyframe
// every ten seconds and reads no further than the client pulls. Playback is
// stepped a quarter second at a time, so minutes of film take milliseconds,
// and every step can check what was read ahead.

import assert from 'node:assert/strict';
import test from 'node:test';
import { Fmp4Stream } from '../../../web/js/fmp4.js';

const FRAGMENT_S = 2;
const KEYFRAME_S = 10;
const STEP_S = 0.25;
// AHEAD_S plus the fragment appended at the limit, plus a step.
const MAX_BUFFERED_AHEAD_S = 60 + FRAGMENT_S + STEP_S;
// The server may also have one fragment queued and one in the reader's hand.
const MAX_SENT_AHEAD_S = MAX_BUFFERED_AHEAD_S + 2 * FRAGMENT_S;

function box(type, ...children) {
  const body = children.reduce((all, part) => [...all, ...part], []);
  const size = 8 + body.length;
  return [(size >>> 24) & 255, (size >>> 16) & 255, (size >>> 8) & 255, size & 255, ...[...type].map((c) => c.charCodeAt(0)), ...body];
}

const avcC = box('avcC', [1, 0x64, 0x00, 0x1f, 0xff, 0xe1]);
const INIT = Uint8Array.from([
  ...box('ftyp', [...'isom'].map((c) => c.charCodeAt(0)), [0, 0, 2, 0]),
  ...box('moov', box('trak', box('mdia', box('minf', box('stbl', box('stsd', [0, 0, 0, 0, 0, 0, 0, 1], box('avc1', new Array(78).fill(0), avcC))))))),
]);

// A fragment whose mdat carries the span it covers, for the fake buffer.
function fragment(start, end) {
  const times = new Uint8Array(16);
  new DataView(times.buffer).setFloat64(0, start);
  new DataView(times.buffer).setFloat64(8, end);
  return Uint8Array.from([...box('moof', [0, 0, 0, 0]), ...box('mdat', [...times])]);
}

function spanOf(bytes) {
  const view = new DataView(bytes.buffer, bytes.byteOffset + bytes.length - 16, 16);
  return [view.getFloat64(0), view.getFloat64(8)];
}

function timeRanges(ranges) {
  return { length: ranges.length, start: (i) => ranges[i][0], end: (i) => ranges[i][1] };
}

function addRange(ranges, [start, end]) {
  const all = [...ranges, [start, end]].sort((a, b) => a[0] - b[0]);
  const merged = [];
  for (const range of all) {
    const last = merged.at(-1);
    if (last && range[0] <= last[1] + 0.001) last[1] = Math.max(last[1], range[1]);
    else merged.push([...range]);
  }
  return merged;
}

// As MSE does, a removal also takes what depends on the removed frames, up
// to the next keyframe.
function removeRange(ranges, start, end) {
  const inside = ranges.find(([s, e]) => end > s && end < e);
  const until = inside ? Math.min(inside[1], Math.ceil(end / KEYFRAME_S) * KEYFRAME_S) : end;
  const kept = [];
  for (const [s, e] of ranges) {
    if (e <= start || s >= until) kept.push([s, e]);
    else {
      if (s < start) kept.push([s, start]);
      if (e > until) kept.push([until, e]);
    }
  }
  return kept;
}

class FakeSourceBuffer extends EventTarget {
  constructor() {
    super();
    this.ranges = [];
    this.updating = false;
  }

  get buffered() { return timeRanges(this.ranges); }

  done() {
    this.updating = true;
    queueMicrotask(() => {
      this.updating = false;
      this.dispatchEvent(new Event('updateend'));
    });
  }

  appendBuffer(bytes) {
    if (this.updating) throw new Error('InvalidStateError');
    if (bytes.length > 16 && String.fromCharCode(...bytes.subarray(4, 8)) === 'ftyp') {
      this.done();
      return;
    }
    this.ranges = addRange(this.ranges, spanOf(bytes));
    this.done();
  }

  remove(start, end) {
    this.ranges = removeRange(this.ranges, start, end);
    this.done();
  }

  abort() {}
}

class FakeMediaSource extends EventTarget {
  constructor() {
    super();
    this.readyState = 'open';
    this.duration = NaN;
    this.buffer = null;
  }

  addSourceBuffer() {
    this.buffer = new FakeSourceBuffer();
    return this.buffer;
  }

  endOfStream() { this.readyState = 'ended'; }
}

class FakeVideo extends EventTarget {
  constructor() {
    super();
    this.time = 0;
    this.paused = false;
    this.error = null;
    this.source = null;
    this.waited = false;
  }

  set srcObject(source) {
    this.source = source;
    if (source) queueMicrotask(() => source.dispatchEvent(new Event('sourceopen')));
  }

  get srcObject() { return this.source; }

  get ranges() { return this.source && this.source.buffer ? this.source.buffer.ranges : []; }

  get buffered() { return timeRanges(this.ranges); }

  get currentTime() { return this.time; }

  set currentTime(value) {
    this.time = value;
    this.dispatchEvent(new Event('seeking'));
  }

  get readyState() {
    const range = this.ranges.find(([start, end]) => this.time >= start && this.time <= end);
    if (!range) return 1;
    return range[1] - this.time >= STEP_S ? 4 : 2;
  }

  // One step of playback: on, or a stall that fires `waiting` once.
  step() {
    if (this.paused) return;
    if (this.readyState === 4) {
      this.time += STEP_S;
      this.waited = false;
    } else if (!this.waited) {
      this.waited = true;
      this.dispatchEvent(new Event('waiting'));
    }
  }
}

// The film as the server sends it: from the keyframe at or before the
// point asked for, a fragment per pull.
function fakeServer(durationS) {
  const server = { sent: 0, opens: [] };
  server.fetch = async (url, { signal }) => {
    const start = Number(new URL(url).searchParams.get('start'));
    server.opens.push(start);
    let at = Math.floor(start / KEYFRAME_S) * KEYFRAME_S;
    let initSent = false;
    const body = new ReadableStream({
      start(controller) {
        signal.addEventListener('abort', () => { try { controller.error(new DOMException('aborted', 'AbortError')); } catch { /* closed */ } });
      },
      pull(controller) {
        if (signal.aborted) return;
        if (!initSent) {
          initSent = true;
          controller.enqueue(INIT);
          return;
        }
        if (at >= durationS) {
          controller.close();
          return;
        }
        const end = Math.min(durationS, at + FRAGMENT_S);
        controller.enqueue(fragment(at, end));
        server.sent = end;
        at = end;
      },
    }, { highWaterMark: 1 });
    return new Response(body);
  };
  return server;
}

async function flush() {
  for (let round = 0; round < 3; round += 1) await new Promise((resolve) => { setImmediate(resolve); });
}

function setUp(t, durationS) {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval', 'Date'] });
  const server = fakeServer(durationS);
  const saved = { fetch: globalThis.fetch, managed: globalThis.ManagedMediaSource };
  globalThis.fetch = server.fetch;
  globalThis.ManagedMediaSource = FakeMediaSource;
  const video = new FakeVideo();
  const reader = new Fmp4Stream(video, { urlFor: (s) => `http://server.example/fmp4?start=${s}`, durationS, onFatal: (m) => { throw new Error(m); } });
  t.after(() => {
    reader.close();
    globalThis.fetch = saved.fetch;
    globalThis.ManagedMediaSource = saved.managed;
  });

  const lastEnd = () => Math.max(0, ...video.ranges.map(([, end]) => end));
  // Plays `seconds` of wall time, checking the read-ahead limit every step:
  // the buffer grows, and the server sends more, only while what is there
  // lies within it. (A skip back leaves more than that buffered ahead.)
  const play = async (seconds) => {
    for (let elapsed = 0; elapsed < seconds; elapsed += STEP_S) {
      const end = lastEnd();
      const { sent } = server;
      video.step();
      t.mock.timers.tick(STEP_S * 1000);
      // eslint-disable-next-line no-await-in-loop
      await flush();
      if (lastEnd() > end && end > video.time) {
        assert.ok(lastEnd() - video.time <= MAX_BUFFERED_AHEAD_S, `buffered ${(lastEnd() - video.time).toFixed(2)} s ahead of ${video.time} s: ${JSON.stringify(video.ranges)}`);
      }
      if (server.sent > sent && sent > video.time) {
        assert.ok(server.sent - video.time <= MAX_SENT_AHEAD_S, `the server sent ${(server.sent - video.time).toFixed(2)} s ahead of ${video.time} s`);
      }
    }
  };
  const seek = async (time) => {
    video.currentTime = time;
    await flush();
  };
  return { server, video, reader, play, seek };
}

// Review round 3, reproduction A: a minute in, dropping what lies behind
// playback took the start of the stream's range away and the stream lost
// track of how far it had read; it then read the rest of the film at once.
test('one stream keeps to its read-ahead limit well past its first minute', async (t) => {
  const { server, video, reader, play, seek } = setUp(t, 600);
  reader.attach(0);
  await flush();
  await play(200);
  assert.ok(video.time > 195, `playback ran on (${video.time})`);
  assert.equal(server.opens.length, 1, 'one stream all along');
  assert.ok(video.ranges[0][0] > 100, `what lies behind playback was dropped: ${JSON.stringify(video.ranges)}`);
  // Paused, the server is held where it stands.
  video.paused = true;
  const sent = server.sent;
  await play(60);
  assert.equal(server.sent, sent, 'nothing more is read while paused');
  video.paused = false;
  // Back 10 seconds stays inside what is kept behind playback.
  await seek(video.time - 10);
  const back = video.time;
  await play(5);
  assert.ok(video.time > back + 4, `playing after -10 s (${back} -> ${video.time})`);
  assert.equal(server.opens.length, 1, '-10 s needs no new stream');
  // A skip back behind what is kept opens a stream there and plays on: the
  // stream reading ahead does not fill what was dropped behind its edge.
  const behind = video.ranges[0][0] - 60;
  await seek(behind);
  await play(5);
  assert.ok(video.time > behind + 4, `playing after the skip back to ${behind} (${video.time}, ${JSON.stringify(video.ranges)})`);
  assert.deepEqual(server.opens, [0, behind]);
});

// Review round 3, reproduction B, step for step. On the old reader the
// first stream had read to the end of the file by 100 s and its stale edge
// (about 125 s) was taken for the end of the film; the browser, its buffer
// full, had dropped everything behind the playhead. A range ending after
// that edge was then never refilled and playback stopped for good.
test('after -10 s, a skip forward and a skip back, playback crosses the older range\'s end', async (t) => {
  const { server, video, reader, play, seek } = setUp(t, 600);
  reader.attach(0);
  await flush();
  await play(100);
  // What the reviewer's browser evicted when its buffer filled.
  video.source.buffer.ranges = video.ranges.map(([start, end]) => [Math.max(start, video.time), end]).filter(([start, end]) => end > start);
  const minus10 = video.time - 10;
  await seek(minus10); // Back 10 seconds: a stream opens there
  await play(3);
  await seek(171);
  await play(3);
  const older = video.ranges.filter(([, end]) => end < 171).pop();
  assert.ok(older, `the range the -10 s stream wrote: ${JSON.stringify(video.ranges)}`);
  await seek(150.34);
  await play(25);
  assert.ok(video.time > 150.34 + 23 && video.time > older[1] + 10, `playback crossed the older range's end at ${older[1]} (now ${video.time}, ${JSON.stringify(video.ranges)}, opens at ${server.opens})`);
  assert.deepEqual(server.opens, [0, minus10, 171, older[1]], 'a stream for each skip out of the buffer, and one to refill the older range');
});

// The end of the film is where the file ends, not where the stream's edge
// was last seen: a stream that read to the end is not taken for having
// stopped short of it, and a range ending earlier is still refilled.
test('a stream that reads to the end of the file marks the real end of the film', async (t) => {
  const { server, video, reader, play, seek } = setUp(t, 240);
  reader.attach(0);
  await flush();
  await play(190);
  assert.equal(server.sent, 240);
  assert.equal(reader.reading(), null, 'the first stream is done');
  assert.ok(Math.abs(reader.endAt - 240) < 0.01, `the end of the film is where the file ends (${reader.endAt})`);
  // Back before what is buffered, then on through to the end.
  await seek(video.ranges[0][0] - 40);
  await play(200);
  assert.ok(video.time > 239, `played to the end (${video.time}, ${JSON.stringify(video.ranges)})`);
  assert.equal(server.opens.length, 2);
});
