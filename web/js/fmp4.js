// Plays the server's fragmented-MP4 stream (`/api/v1/stream/{id}/fmp4`)
// through Media Source Extensions. It is how a file the browser cannot play
// as it is (an MKV, AC-3 audio) plays wherever MSE exists: every Chromium and
// Firefox, and Safari on iPad and, through Managed MSE, on iPhone.
//
// The stream keeps the file's own timestamps, so the element's timeline is
// the film's: `currentTime` is the position and a seek inside what is
// buffered needs nothing from the server. A seek outside it starts a new
// stream there. Reading stops while a minute is buffered ahead, which holds
// the server's encoder through TCP, so a paused player costs nothing. A
// connection that breaks (a tunnel's idle cut, a restarted server) is opened
// again at the end of the buffer once playback needs more.

const AHEAD_S = 60;
const REFILL_BELOW_S = 20;
const KEEP_BEHIND_S = 30;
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

function concat(a, b) {
  const joined = new Uint8Array(a.length + b.length);
  joined.set(a, 0);
  joined.set(b, a.length);
  return joined;
}

const sleep = (ms) => new Promise((resolve) => { setTimeout(resolve, ms); });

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
    this.closed = false;
    this.generation = 0;
    this.controller = null;
    this.active = null; // { start, reached, done } of the stream being read
    this.endAt = Infinity; // where a stream that ran to the end of the file stopped
    this.failures = 0;
    this.retryAt = 0;
    this.opens = 0;
    this.initBytes = new Uint8Array(0);
    this.needsReset = false;
    this.onSeeking = () => this.seeked();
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
      if (this.closed || this.buffer) return;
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
    this.generation += 1;
    if (this.controller) this.controller.abort();
    clearInterval(this.timer);
    this.video.removeEventListener('seeking', this.onSeeking);
    this.video.removeEventListener('waiting', this.onWaiting);
    if (this.video.srcObject === this.mediaSource) this.video.srcObject = null;
    if (this.objectUrl) URL.revokeObjectURL(this.objectUrl);
  }

  debug() {
    return { reading: Boolean(this.active && !this.active.done), opens: this.opens, failures: this.failures, start: this.active ? this.active.start : null };
  }

  // ------------------------------------------------------------ buffered

  rangeAt(time, tolerance = 0.3) {
    const ranges = this.buffer ? this.buffer.buffered : this.video.buffered;
    for (let index = 0; index < ranges.length; index += 1) {
      if (time >= ranges.start(index) - tolerance && time <= ranges.end(index)) {
        return { start: ranges.start(index), end: ranges.end(index) };
      }
    }
    return null;
  }

  ahead() {
    const range = this.rangeAt(this.video.currentTime);
    return range ? range.end - this.video.currentTime : 0;
  }

  // A seek is served by what is buffered, or by the stream being read when
  // it lands where that stream is about to deliver.
  covers(time) {
    if (this.rangeAt(time)) return true;
    const stream = this.active;
    if (!stream || stream.done) return false;
    if (stream.reached <= stream.start + 0.01) return Math.abs(time - stream.start) < 1;
    return time >= stream.reached - 0.5 && time <= stream.reached + 3;
  }

  seeked() {
    if (this.closed) return;
    const time = this.video.currentTime;
    if (!this.covers(time)) this.open(time);
  }

  // Playback needs more and nothing is being read: carry on from the end of
  // the buffer (after a connection broke) or from where playback stands.
  tick() {
    if (this.closed || !this.buffer || (this.active && !this.active.done)) return;
    if (Date.now() < this.retryAt) return;
    const time = this.video.currentTime;
    const range = this.rangeAt(time);
    if (range && range.end >= this.endAt - 0.5) return;
    if (range && range.end - time >= REFILL_BELOW_S) return;
    this.open(range ? range.end : time);
  }

  // ------------------------------------------------------------ reading

  async open(at) {
    if (this.closed) return;
    if (this.controller) this.controller.abort();
    const generation = ++this.generation;
    const controller = new AbortController();
    this.controller = controller;
    const stream = { start: at, reached: at, done: false };
    this.active = stream;
    this.opens += 1;
    this.needsReset = Boolean(this.buffer);
    if (!this.buffer) this.initBytes = new Uint8Array(0);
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
        // eslint-disable-next-line no-await-in-loop
        await this.append(value, stream, current);
        if (!current()) break;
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

  async append(chunk, stream, current) {
    let bytes = chunk;
    if (!this.buffer) {
      this.initBytes = concat(this.initBytes, chunk);
      const codecs = codecsOf(this.initBytes);
      if (codecs === null) {
        if (this.initBytes.length > MAX_INIT_BYTES) throw Object.assign(new Error('The stream is not one this player understands.'), { fatal: true });
        return;
      }
      try {
        this.buffer = this.mediaSource.addSourceBuffer(`video/mp4; codecs="${codecs}"`);
      } catch {
        throw Object.assign(new Error('This browser cannot play the converted stream.'), { fatal: true });
      }
      bytes = this.initBytes;
      this.initBytes = new Uint8Array(0);
    } else if (this.needsReset) {
      // A new stream starts with its own init segment: the parser starts over.
      await this.idle();
      if (!current()) return;
      if (this.mediaSource.readyState === 'open') this.buffer.abort();
      this.needsReset = false;
    }
    while (current() && this.ahead() > AHEAD_S) {
      // eslint-disable-next-line no-await-in-loop
      await sleep(500);
    }
    if (!current()) return;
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

  noteReached(stream) {
    const ranges = this.buffer.buffered;
    for (let index = 0; index < ranges.length; index += 1) {
      if (ranges.start(index) <= stream.start + 1 && ranges.end(index) >= stream.start) {
        stream.reached = Math.max(stream.reached, ranges.end(index));
        // Audio may begin a few hundredths after the point asked for; start
        // inside the data rather than in front of it.
        const time = this.video.currentTime;
        if (ranges.start(index) > time && ranges.start(index) - time < 1 && Math.abs(time - stream.start) < 1) {
          this.video.currentTime = ranges.start(index) + 0.01;
        }
        return;
      }
    }
  }

  // Drops what lies more than `keep` seconds behind playback, once there is
  // at least `slack` seconds of it.
  async trimBehind(keep = KEEP_BEHIND_S, slack = KEEP_BEHIND_S) {
    const ranges = this.buffer.buffered;
    if (ranges.length === 0) return;
    const until = this.video.currentTime - keep;
    if (until - ranges.start(0) < slack) return;
    await this.idle();
    try {
      this.buffer.remove(ranges.start(0), until);
      await this.idle();
    } catch { /* the source closed */ }
  }

  async finish() {
    await this.idle();
    if (this.closed || this.mediaSource.readyState !== 'open') return;
    try { this.mediaSource.endOfStream(); } catch { /* already ended */ }
  }
}
