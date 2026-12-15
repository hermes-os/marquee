// The fragmented-MP4 player's pure pieces: reading the MSE codecs string
// from the start of the server's stream, and deciding which stream to read.

import assert from 'node:assert/strict';
import test from 'node:test';
import { Boxes, codecsOf, feeds, holds, plan, writtenTo } from '../../../web/js/fmp4.js';

function box(type, ...children) {
  const body = children.reduce((all, part) => [...all, ...part], []);
  const size = 8 + body.length;
  return [(size >>> 24) & 255, (size >>> 16) & 255, (size >>> 8) & 255, size & 255, ...[...type].map((c) => c.charCodeAt(0)), ...body];
}

// ftyp, then a moov whose video track holds an avcC (High, level 3.1) and
// whose audio track is mp4a.
const ftyp = box('ftyp', [...'isom'].map((c) => c.charCodeAt(0)), [0, 0, 2, 0]);
const avcC = box('avcC', [1, 0x64, 0x00, 0x1f, 0xff, 0xe1]);
const video = box('trak', box('mdia', box('minf', box('stbl', box('stsd', [0, 0, 0, 0, 0, 0, 0, 1], box('avc1', new Array(78).fill(0), avcC))))));
const audio = box('trak', box('mdia', box('minf', box('stbl', box('stsd', [0, 0, 0, 0, 0, 0, 0, 1], box('mp4a', new Array(28).fill(0)))))));
const moov = box('moov', video, audio);
const moof = box('moof', [0, 0, 0, 0]);

test('the codecs come from the avcC and the audio entry', () => {
  assert.equal(codecsOf(Uint8Array.from([...ftyp, ...moov, ...moof])), 'avc1.64001f,mp4a.40.2');
});

test('a stream without sound names only its video', () => {
  assert.equal(codecsOf(Uint8Array.from([...ftyp, ...box('moov', video)])), 'avc1.64001f');
});

test('nothing is decided until the whole moov is there', () => {
  const whole = [...ftyp, ...moov];
  assert.equal(codecsOf(Uint8Array.from(whole.slice(0, whole.length - 1))), null);
  assert.equal(codecsOf(Uint8Array.from(ftyp)), null);
  assert.equal(codecsOf(new Uint8Array(0)), null);
});

test('a damaged box size is not followed', () => {
  assert.equal(codecsOf(Uint8Array.from([0, 0, 0, 3, 0x66, 0x74, 0x79, 0x70, ...moov])), null);
});

// ------------------------------------------------------------ pieces

const mdat = box('mdat', new Array(300).fill(7));
// An mdat with a 64-bit size field.
const bigMdat = [0, 0, 0, 1, ...[...'mdat'].map((c) => c.charCodeAt(0)), 0, 0, 0, 0, 0, 0, 0, 20, 1, 2, 3, 4];
const init = [...ftyp, ...moov];
const fragment = [...moof, ...mdat];
const lastFragment = [...moof, ...bigMdat];
const whole = Uint8Array.from([...init, ...fragment, ...lastFragment]);

function cutInto(size) {
  const boxes = new Boxes();
  const pieces = [];
  for (let at = 0; at < whole.length; at += size) pieces.push(...boxes.push(whole.subarray(at, at + size)));
  return { pieces: pieces.map((piece) => [...piece]), pending: boxes.pending };
}

test('the stream is cut into the init segment and whole fragments, however it arrives', () => {
  for (const size of [1, 3, 8, 17, 100, whole.length]) {
    const { pieces, pending } = cutInto(size);
    assert.deepEqual(pieces, [init, fragment, lastFragment], `in chunks of ${size}`);
    assert.equal(pending, 0);
  }
});

test('a fragment still arriving is held back', () => {
  const boxes = new Boxes();
  assert.deepEqual(boxes.push(Uint8Array.from([...init, ...moof, ...mdat.slice(0, 50)])).map((piece) => [...piece]), [init]);
  assert.equal(boxes.pending, moof.length + 50);
  assert.deepEqual(boxes.push(Uint8Array.from(mdat.slice(50))).map((piece) => [...piece]), [fragment]);
});

test('a box too small to be one stops the stream', () => {
  assert.throws(() => new Boxes().push(Uint8Array.from([0, 0, 0, 4, 0x6d, 0x6f, 0x6f, 0x66])), (error) => error.fatal === true);
});

// ------------------------------------------------------------ plan

const stream = (start, reached = start) => ({ start, reached });

test('a stream extending the playhead\'s range is left to read', () => {
  assert.deepEqual(plan([[0, 51.93]], 30, stream(0, 51.93)), {});
  assert.deepEqual(plan([[0, 51.93]], 40, stream(51.93)), {});
});

test('the stream still feeds the range once what lies behind playback is dropped', () => {
  assert.equal(feeds([[70, 130]], 100, stream(0, 130)), true);
  assert.deepEqual(plan([[70, 130]], 100, stream(0, 130)), {});
});

// Review round 3: a minute into a stream its range no longer holds its
// start; the edge it has written to still follows the range's end.
test('the stream\'s edge follows what it wrote, not where it started', () => {
  assert.equal(writtenTo([[0, 51.93]], stream(0)), 51.93);
  assert.equal(writtenTo([[41.79, 125.06]], stream(0, 123)), 125.06);
  assert.equal(writtenTo([[95, 162]], stream(0, 160)), 162);
  // A first fragment beginning just after the point asked for, or after a
  // range that ends there.
  assert.equal(writtenTo([[0, 72.92], [72.95, 80]], stream(72.92)), 80);
  assert.equal(writtenTo([[69.03, 75]], stream(69)), 75);
  // Nothing written yet (the init segment): an older range ending just
  // before the start is not the stream's.
  assert.equal(writtenTo([[0, 68.8]], stream(69)), 69);
});

test('a skip back behind what was dropped is not a hole the stream will fill', () => {
  assert.equal(feeds([[160, 262]], 100, stream(0, 262)), false);
  assert.deepEqual(plan([[160, 262]], 100, stream(0, 262)), { stop: true, open: 100 });
});

test('a stream whose first fragment begins just after the playhead\'s range still feeds it', () => {
  assert.deepEqual(plan([[0, 72.92], [72.95, 80]], 60, stream(72.92, 80)), {});
});

test('a seek into the hole the stream is filling waits for it', () => {
  assert.deepEqual(plan([[0, 51.93]], 69, stream(69)), {});
  assert.deepEqual(plan([[0, 51.93], [69.03, 91]], 92, stream(69, 91)), {});
});

test('a seek past the buffer opens a stream there and drops the old one', () => {
  assert.deepEqual(plan([[0, 51.93]], 69, stream(0, 51.93)), { stop: true, open: 69 });
});

// Review round 2: +30 twice, then -10 twice, back into the older range.
test('back in an older range, the stream feeding a later one stops and the older range is extended', () => {
  const ranges = [[40.08, 57.92], [69.03, 91]];
  assert.equal(feeds(ranges, 54, stream(69, 91)), false);
  assert.deepEqual(plan(ranges, 54, stream(69, 91)), { stop: true, open: 57.92 });
  // With plenty left in the older range, nothing is read until it runs low.
  assert.deepEqual(plan([[0, 72.92], [73.07, 104.2]], 20, stream(77.92, 104.2)), { stop: true });
  assert.deepEqual(plan([[0, 72.92], [73.07, 104.2]], 66.92, stream(77.92, 104.2)), { stop: true, open: 72.92 });
});

test('with nothing being read, the end of the playhead\'s range is refilled in time', () => {
  assert.deepEqual(plan([[0, 72.92]], 40, null), {});
  assert.deepEqual(plan([[0, 72.92]], 60, null), { open: 72.92 });
  assert.deepEqual(plan([], 12, null), { open: 12 });
  assert.deepEqual(plan([[290, 300]], 295, null, 300.02), {});
});

// Review round 2: a seek to 0.1 s before a range's start never played.
test('a playhead just in front of a range moves into it', () => {
  assert.deepEqual(plan([[0, 30], [41.79, 60]], 41.69, stream(45, 60)), { nudge: 41.8 });
  assert.deepEqual(plan([[41.79, 60]], 41.69, null), { nudge: 41.8 });
  assert.deepEqual(plan([[41.79, 60]], 41.0, stream(0, 30)), { stop: true, open: 41.0 });
});

test('a stalled playhead crosses a small hole between ranges', () => {
  assert.deepEqual(plan([[0, 72.92], [73.07, 104.2]], 72.85, stream(72.92, 104.2), Infinity, true), { nudge: 73.08 });
  // Playing normally up to the hole, nothing jumps yet.
  assert.deepEqual(plan([[0, 72.92], [73.07, 104.2]], 72.85, stream(72.92, 104.2), Infinity, false), {});
});

test('a stream waits while a minute is buffered in front of the playhead', () => {
  assert.equal(holds(stream(0, 100), 30), true);
  assert.equal(holds(stream(0, 80), 30), false);
});
