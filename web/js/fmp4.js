// Plays the server's fragmented-MP4 stream (`/api/v1/stream/{id}/fmp4`)
// through Media Source Extensions. It is how a file the browser cannot play
// as it is (an MKV, AC-3 audio) plays wherever MSE exists: every Chromium and
// Firefox, and Safari on iPad and, through Managed MSE, on iPhone.
//
// The stream keeps the file's own timestamps, so the element's timeline is
// the film's: `currentTime` is the position and a seek inside what is
// buffered needs nothing from the server.
//
// One stream is read at a time, and only while it feeds the playhead: it
// extends the buffered range playback is in, or is about to fill the hole a
// seek landed in. Reading pauses while a minute is buffered ahead, which
// holds the server's encoder through TCP, so a paused player costs nothing.
// A stream that no longer feeds the playhead (the viewer skipped back into
// an older range) is dropped, and a new one opens at the end of the
// playhead's range once less than REFILL_BELOW_S is left there. Opening a
// stream drops what is buffered after its start: the stream would write
// over it anyway, and a stream that stops part-way through old data leaves
// a hole up to the old data's next keyframe. A connection that breaks (a
// tunnel's idle cut, a restarted server) is opened again the same way.

const AHEAD_S = 60;
const REFILL_BELOW_S = 20;
const KEEP_BEHIND_S = 30;
// Chromium does not play from just in front of a buffered range: a playhead
// up to this far before one is moved into it.
const NUDGE_S = 0.5;
const MAX_FAILURES = 5;
const TICK_MS = 1000;
const MAX_INIT_BYTES = 4 * 1024 * 1024;

function mediaSourceClass() {
  return globalThis.ManagedMediaSource || globalThis.MediaSource || null;
}

export function fmp4Supported() {
  const MediaSourceClass = mediaSourceClass();
  return Boolean(MediaSourceClass && typeof MediaSourceClass.isTypeSupported === 'function'
    && MediaSourceClass.isTypeSupported('video/mp4; codecs="avc1.640028,mp4a.40.2"'));
}

function fourcc(bytes, offset) {
  return String.fromCharCode(bytes[offset], bytes[offset + 1], bytes[offset + 2], bytes[offset + 3]);
}

function indexOfType(bytes, type) {
  for (let index = 0; index + 4 <= bytes.length; index += 1) {
    if (fourcc(bytes, index) === type) return index;
  }
  return -1;
}

const hex = (value) => value.toString(16).padStart(2, '0');

// The MSE codecs string of a fragmented MP4 whose start is `bytes`: H.264's
// profile, compatibility and level from the avcC box, and AAC-LC, which is
// all the server's encoder writes. Null until the whole moov box is there.
export function codecsOf(bytes) {
  let offset = 0;
  let moov = null;
  while (offset + 8 <= bytes.length) {
    const size = ((bytes[offset] << 24) >>> 0) + (bytes[offset + 1] << 16) + (bytes[offset + 2] << 8) + bytes[offset + 3];
    if (size < 8) return null;
    if (offset + size > bytes.length) return null;
    if (fourcc(bytes, offset + 4) === 'moov') {
      moov = bytes.subarray(offset, offset + size);
      break;
    }
    offset += size;
  }
  if (!moov) return null;
  const codecs = [];
  const avcC = indexOfType(moov, 'avcC');
  if (avcC >= 0 && avcC + 8 <= moov.length) codecs.push(`avc1.${hex(moov[avcC + 5])}${hex(moov[avcC + 6])}${hex(moov[avcC + 7])}`);
  if (indexOfType(moov, 'mp4a') >= 0) codecs.push('mp4a.40.2');
  return codecs.join(',');
}

const sleep = (ms) => new Promise((resolve) => { setTimeout(resolve, ms); });

// Cuts the stream's bytes into the pieces MSE is given one at a time: the
// init segment (everything up to and including moov) and then each
// fragment (up to and including its mdat). Reading is held between
// fragments, so what is buffered ahead does not depend on how the network
// happened to chunk the bytes.
export class Boxes {
  constructor() {
    this.parts = []; // the piece so far
    this.partsLength = 0;
    this.head = new Uint8Array(16); // the next box's header, as it arrives
    this.headLength = 0;
    this.type = '';
    this.remaining = 0; // body bytes of the current box still to come
  }

  get pending() {
    return this.partsLength + this.headLength;
  }

  push(chunk) {
    const pieces = [];
    let offset = 0;
    while (offset < chunk.length) {
      if (this.remaining > 0) {
        const take = Math.min(this.remaining, chunk.length - offset);
        this.keep(chunk.subarray(offset, offset + take));
        offset += take;
        this.remaining -= take;
        if (this.remaining === 0) this.boxDone(pieces);
        continue;
      }
      const want = this.headLength < 8 ? 8 : 16;
      const take = Math.min(want - this.headLength, chunk.length - offset);
      this.head.set(chunk.subarray(offset, offset + take), this.headLength);
      this.headLength += take;
      offset += take;
      if (this.headLength < want) continue;
      const view = new DataView(this.head.buffer);
      let size = view.getUint32(0);
      if (size === 1 && this.headLength < 16) continue; // a 64-bit size follows
      if (size === 1) size = view.getUint32(8) * 2 ** 32 + view.getUint32(12);
      if (size < this.headLength) throw Object.assign(new Error('The stream is not one this player understands.'), { fatal: true });
      this.type = fourcc(this.head, 4);
      this.keep(this.head.slice(0, this.headLength));
      this.remaining = size - this.headLength;
      this.headLength = 0;
      if (this.remaining === 0) this.boxDone(pieces);
    }
    return pieces;
  }

  keep(bytes) {
    this.parts.push(bytes.slice());
    this.partsLength += bytes.length;
  }

  boxDone(pieces) {
    if (this.type !== 'moov' && this.type !== 'mdat') return;
    const piece = new Uint8Array(this.partsLength);
    let at = 0;
    for (const part of this.parts) {
      piece.set(part, at);
      at += part.length;
    }
    pieces.push(piece);
    this.parts = [];
    this.partsLength = 0;
  }
}

// ------------------------------------------------------------ decisions
// Pure, so the unit tests can walk them: `ranges` is the buffered ranges as
// [[start, end], ...] in order, `stream` the one being read ({ start,
// reached }) or null, `endAt` where the file ends once a stream reached it.

export function rangesOf(timeRanges) {
  const ranges = [];
  for (let index = 0; index < timeRanges.length; index += 1) ranges.push([timeRanges.start(index), timeRanges.end(index)]);
  return ranges;
}

export function rangeAt(ranges, time) {
  return ranges.find(([start, end]) => time >= start && time <= end) || null;
}

// Whether the stream being read is what playback needs next: what it has
// written (from its start to its edge, where it has reached) is, or runs on
// from, the range the playhead is in; or the playhead stands at the edge,
// in the hole the stream is about to fill (a seek it was opened for, or
// just past what it delivered). A hole behind the edge is never filled by
// it: what lay there was dropped behind playback or evicted by the browser.
export function feeds(ranges, time, stream) {
  if (!stream) return false;
  const edge = Math.max(stream.reached, stream.start);
  const range = rangeAt(ranges, time);
  if (range) return range[0] <= edge + 0.5 && range[1] >= stream.start - 0.5;
  return time >= edge - 1 && time <= edge + 3;
}

// What to do now: `nudge` moves the playhead over a small hole into the
// range after it (Chromium does not play across one), `stop` drops the
// stream being read, `open` starts a stream there. `stalled` says playback
// is waiting for data.
export function plan(ranges, time, stream, endAt = Infinity, stalled = false) {
  const range = rangeAt(ranges, time);
  const from = range ? range[1] : time;
  if (!range || (stalled && range[1] - time < 0.3)) {
    const next = ranges.find(([start]) => start > time && start - from <= NUDGE_S);
    if (next) return { nudge: next[0] + 0.01 };
  }
  if (feeds(ranges, time, stream)) return {};
  const decision = stream ? { stop: true } : {};
  if (range && (range[1] >= endAt - 0.5 || range[1] - time >= REFILL_BELOW_S)) return decision;
  decision.open = from;
  return decision;
}

// How far the stream has written, given the buffered ranges after it
// appended a fragment: the end of the range holding the edge it had
// reached before (its start, at first), or of a range beginning just after
// that edge (audio may begin a few hundredths after the point asked for).
// Everything after a stream's start is its own (opening one drops what lay
// there), so the latest such range is where it wrote. The edge, not the
// start, is followed: what lies behind playback is dropped as it plays, so a
// minute in the range no longer holds the stream's start.
export function writtenTo(ranges, stream) {
  const edge = Math.max(stream.reached, stream.start);
  const own = ranges.filter(([start, end]) => start <= edge + 1 && end >= edge - 0.5).pop();
  return own ? Math.max(edge, own[1]) : edge;
}

// Whether a stream that feeds the playhead should wait before reading on.
export function holds(stream, time) {
  return stream.reached - time > AHEAD_S;
}

export class Fmp4Stream {
  // `urlFor(seconds)` is the stream's URL from that point. `onFatal(message)`
  // says it cannot go on.
  constructor(video, { urlFor, durationS = 0, onFatal = () => {} }) {
    this.video = video;
    this.urlFor = urlFor;
    this.durationS = durationS;
    this.onFatal = onFatal;
    this.mediaSource = null;
    this.buffer = null;
    this.objectUrl = '';
    this.started = false;
    this.closed = false;
    this.generation = 0;
    this.controller = null;
    this.active = null; // { start, reached, done } of the stream being read
    this.endAt = Infinity; // where a stream that ran to the end of the file stopped
    this.failures = 0;
    this.retryAt = 0;
    this.opens = 0;
    this.needsReset = false;
    this.onSeeking = () => this.tick(true);
    this.onWaiting = () => this.tick();
    this.timer = 0;
  }

  attach(start) {
    const MediaSourceClass = mediaSourceClass();
    this.mediaSource = new MediaSourceClass();
    const managed = globalThis.ManagedMediaSource && this.mediaSource instanceof globalThis.ManagedMediaSource;
    if (managed) {
      // Managed MSE plays only with AirPlay off or an alternative source.
      this.video.disableRemotePlayback = true;
      this.video.srcObject = this.mediaSource;
    } else {
      this.objectUrl = URL.createObjectURL(this.mediaSource);
      this.video.src = this.objectUrl;
    }
    this.mediaSource.addEventListener('sourceopen', () => {
      if (this.closed || this.started) return;
      this.started = true;
      if (this.durationS > 0) {
        try { this.mediaSource.duration = this.durationS; } catch { /* set once data says */ }
      }
      if (start > 0) this.video.currentTime = start;
      this.open(start);
    }, { once: true });
    this.video.addEventListener('seeking', this.onSeeking);
    this.video.addEventListener('waiting', this.onWaiting);
    this.timer = setInterval(() => this.tick(), TICK_MS);
  }

  close() {
    this.closed = true;
    this.stop();
    clearInterval(this.timer);
    this.video.removeEventListener('seeking', this.onSeeking);
    this.video.removeEventListener('waiting', this.onWaiting);
    if (this.video.srcObject === this.mediaSource) this.video.srcObject = null;
    if (this.objectUrl) URL.revokeObjectURL(this.objectUrl);
  }

  debug() {
    return {
      reading: Boolean(this.reading()), opens: this.opens, failures: this.failures,
      start: this.active ? this.active.start : null, reached: this.active ? this.active.reached : null,
      buffered: this.ranges(),
    };
  }

  ranges() {
    return rangesOf(this.buffer ? this.buffer.buffered : this.video.buffered);
  }

  stalled() {
    return !this.video.paused && this.video.readyState < 3; // HAVE_FUTURE_DATA
  }

  reading() {
    return this.active && !this.active.done ? this.active : null;
  }

  // Looks at where playback stands and acts on `plan`. A seek acts at once;
  // the timer and `waiting` wait out a broken connection's back-off.
  tick(seeking = false) {
    if (this.closed || !this.started) return;
    if (!seeking && Date.now() < this.retryAt) return;
    const time = this.video.currentTime;
    const decision = plan(this.ranges(), time, this.reading(), this.endAt, this.stalled());
    if (decision.nudge !== undefined) {
      this.video.currentTime = decision.nudge;
      return;
    }
    if (decision.open !== undefined) {
      this.open(decision.open);
    } else if (decision.stop) {
      this.stop();
    }
  }

  // ------------------------------------------------------------ reading

  stop() {
    this.generation += 1;
    if (this.controller) this.controller.abort();
    this.controller = null;
    if (this.active) this.active.done = true;
  }

  async open(at) {
    if (this.closed) return;
    this.stop();
    const generation = this.generation;
    const controller = new AbortController();
    this.controller = controller;
    const stream = { start: at, reached: at, done: false };
    this.active = stream;
    this.opens += 1;
    this.needsReset = Boolean(this.buffer);
    const boxes = new Boxes();
    const current = () => generation === this.generation && !this.closed;
    let response;
    try {
      response = await fetch(this.urlFor(at), { signal: controller.signal, cache: 'no-store', credentials: 'omit', referrerPolicy: 'no-referrer' });
    } catch {
      if (current()) this.failed(stream);
      return;
    }
    if (!current()) return;
    if (!response.ok) {
      let message = 'The server could not prepare this stream.';
      try { message = (await response.json()).message || message; } catch { /* not JSON */ }
      if (current()) this.fatal(message);
      return;
    }
    const reader = response.body.getReader();
    try {
      for (;;) {
        // eslint-disable-next-line no-await-in-loop
        const { value, done } = await reader.read();
        if (!current()) break;
        if (done) {
          stream.done = true;
          this.endAt = stream.reached;
          this.finish();
          return;
        }
        for (const piece of boxes.push(value)) {
          // eslint-disable-next-line no-await-in-loop
          await this.append(piece, stream, current);
          if (!current()) break;
        }
        if (!current()) break;
        if (!this.buffer && boxes.pending > MAX_INIT_BYTES) throw Object.assign(new Error('The stream is not one this player understands.'), { fatal: true });
      }
    } catch (error) {
      if (!current()) return;
      if (error && error.fatal) {
        this.fatal(error.message);
        return;
      }
      if (this.video.error) return; // the player handles a decode error
      this.failed(stream);
      return;
    }
    reader.cancel().catch(() => {});
  }

  failed(stream) {
    stream.done = true;
    this.failures += 1;
    if (this.failures > MAX_FAILURES) {
      this.fatal('The connection to the server keeps breaking.');
      return;
    }
    this.retryAt = Date.now() + 1000 * this.failures;
  }

  fatal(message) {
    if (this.closed) return;
    this.close();
    this.onFatal(message);
  }

  async idle() {
    while (this.buffer && this.buffer.updating) {
      // eslint-disable-next-line no-await-in-loop
      await new Promise((resolve) => { this.buffer.addEventListener('updateend', resolve, { once: true }); });
    }
  }

  // Appends one piece from `Boxes`: the init segment or one fragment.
  async append(bytes, stream, current) {
    if (!this.buffer) {
      const codecs = codecsOf(bytes);
      if (!codecs) throw Object.assign(new Error('The stream is not one this player understands.'), { fatal: true });
      try {
        this.buffer = this.mediaSource.addSourceBuffer(`video/mp4; codecs="${codecs}"`);
      } catch {
        throw Object.assign(new Error('This browser cannot play the converted stream.'), { fatal: true });
      }
    } else if (this.needsReset) {
      // A new stream starts with its own init segment: the parser starts
      // over, and what lies after the stream's start goes.
      await this.idle();
      if (!current()) return;
      if (this.mediaSource.readyState === 'open') this.buffer.abort();
      this.needsReset = false;
      await this.removeAfter(stream.start);
      if (!current()) return;
    }
    // Read on only while this stream feeds the playhead, and no more than
    // AHEAD_S in front of it.
    for (;;) {
      if (!current()) return;
      const time = this.video.currentTime;
      if (!feeds(this.ranges(), time, stream)) {
        this.stop();
        return;
      }
      if (!holds(stream, time)) break;
      // eslint-disable-next-line no-await-in-loop
      await sleep(500);
    }
    await this.trimBehind();
    for (let attempt = 0; ; attempt += 1) {
      if (!current()) return;
      try {
        // eslint-disable-next-line no-await-in-loop
        await this.idle();
        this.buffer.appendBuffer(bytes);
        // eslint-disable-next-line no-await-in-loop
        await this.idle();
        break;
      } catch (error) {
        if (!error || error.name !== 'QuotaExceededError' || attempt >= 30) throw error;
        // Full: drop what is behind and wait for playback to use some.
        // eslint-disable-next-line no-await-in-loop
        await this.trimBehind(5, 1);
        // eslint-disable-next-line no-await-in-loop
        await sleep(1000);
      }
    }
    this.failures = 0;
    this.noteReached(stream);
  }

  // Moves the stream's edge on to what it has written. Where what it wrote
  // begins just after a waiting playhead, playback moves into it.
  noteReached(stream) {
    const ranges = this.ranges();
    stream.reached = writtenTo(ranges, stream);
    const decision = plan(ranges, this.video.currentTime, stream, this.endAt, this.stalled());
    if (decision.nudge !== undefined) this.video.currentTime = decision.nudge;
  }

  async removeAfter(time) {
    const later = this.ranges().find(([start]) => start > time);
    if (!later) return;
    await this.idle();
    try {
      this.buffer.remove(later[0], Infinity);
      await this.idle();
    } catch { /* the source closed */ }
  }

  // Drops what lies more than `keep` seconds behind playback, once there is
  // at least `slack` seconds of it.
  async trimBehind(keep = KEEP_BEHIND_S, slack = KEEP_BEHIND_S) {
    const ranges = this.ranges();
    if (ranges.length === 0) return;
    const until = this.video.currentTime - keep;
    if (until - ranges[0][0] < slack) return;
    await this.idle();
    try {
      this.buffer.remove(ranges[0][0], until);
      await this.idle();
    } catch { /* the source closed */ }
  }

  async finish() {
    await this.idle();
    if (this.closed || this.mediaSource.readyState !== 'open') return;
    try { this.mediaSource.endOfStream(); } catch { /* already ended */ }
  }
}
