// The fragmented-MP4 player's one pure piece: reading the MSE codecs string
// from the start of the server's stream.

import assert from 'node:assert/strict';
import test from 'node:test';
import { codecsOf } from '../../../web/js/fmp4.js';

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
