// Builds the synthetic library the web client's end-to-end test serves: short
// generated films with sidecar artwork and subtitles, a Kids folder, a TV
// show, an MKV with two audio tracks that browsers cannot play directly, a
// title whose name is an HTML injection attempt, and a stand-in for the
// Bandersnatch all-segments master (black frames, exactly the master's
// length). Nothing here comes from a real library.

import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, writeFileSync } from 'node:fs';
import path from 'node:path';

const VERSION = 'synthetic-library-v6';

function ffmpeg(args) {
  execFileSync('ffmpeg', ['-hide_banner', '-loglevel', 'error', '-y', ...args], { stdio: 'inherit' });
}

function film(file, seconds, { color = 'testsrc2', audio = 1, container = 'mp4', size = '320x180', rate = 10, gop = 2, bframes = false } = {}) {
  mkdirSync(path.dirname(file), { recursive: true });
  const source = color === 'testsrc2' ? 'testsrc2=' : `color=c=${color}:`;
  const args = ['-f', 'lavfi', '-i', `${source}s=${size}:r=${rate}:d=${seconds}`];
  for (let index = 0; index < audio; index += 1) {
    args.push('-f', 'lavfi', '-i', `sine=frequency=${440 + index * 220}:sample_rate=44100:duration=${seconds}`);
  }
  args.push('-map', '0:v');
  for (let index = 0; index < audio; index += 1) args.push('-map', `${index + 1}:a`);
  args.push('-c:v', 'libx264', '-preset', bframes ? 'veryfast' : 'ultrafast', '-pix_fmt', 'yuv420p', '-g', String(rate * gop));
  if (bframes) args.push('-bf', '3', '-sc_threshold', '0');
  if (audio > 0) {
    // AC-3 in an MKV is what phone browsers cannot play; AAC in an MP4 is
    // what they can.
    args.push('-c:a', container === 'mkv' ? 'ac3' : 'aac', '-b:a', '64k');
    for (let index = 0; index < audio; index += 1) {
      args.push(`-metadata:s:a:${index}`, `language=${index === 0 ? 'eng' : 'spa'}`);
    }
  }
  if (container === 'mp4') args.push('-movflags', '+faststart');
  args.push(file);
  ffmpeg(args);
}

function image(file, color, size) {
  mkdirSync(path.dirname(file), { recursive: true });
  ffmpeg(['-f', 'lavfi', '-i', `color=c=${color}:s=${size}`, '-frames:v', '1', file]);
}

function srt(file, lines) {
  writeFileSync(file, lines.map(([from, to, text], index) => `${index + 1}\n${from} --> ${to}\n${text}\n`).join('\n'));
}

export function makeLibrary(root) {
  const marker = path.join(root, `.${VERSION}`);
  const movies = path.join(root, 'Movies');
  const tv = path.join(root, 'TV');
  if (existsSync(marker)) return { movies, tv };
  mkdirSync(root, { recursive: true });

  const big = path.join(movies, 'Big Test Movie (2001)');
  film(path.join(big, 'Big Test Movie (2001).mp4'), 900);
  image(path.join(big, 'poster.jpg'), 'darkred', '200x300');
  image(path.join(big, 'fanart.jpg'), 'navy', '640x360');
  srt(path.join(big, 'Big Test Movie (2001).en.srt'), [
    ['00:00:00,500', '00:00:30,000', 'Hello from the subtitles'],
    ['00:00:30,000', '00:07:00,000', 'Still subtitled <i>here</i>'],
  ]);

  const second = path.join(movies, 'Another Feature (1987)');
  film(path.join(second, 'Another Feature (1987).mp4'), 330, { color: 'teal' });
  image(path.join(second, 'poster.jpg'), 'teal', '200x300');

  const mkv = path.join(movies, 'Matroska Feature (1999)');
  // Encoded as films are: B-frames and a keyframe only every ten seconds,
  // so a stream that starts part-way begins well before the point asked for.
  film(path.join(mkv, 'Matroska Feature (1999).mkv'), 360, { container: 'mkv', audio: 2, color: 'purple', gop: 10, bframes: true });
  image(path.join(mkv, 'poster.jpg'), 'purple', '200x300');

  const evil = path.join(movies, '<img src=x onerror=alert(1)> (2005)');
  film(path.join(evil, '<img src=x onerror=alert(1)> (2005).mp4'), 20, { color: 'gray' });

  const kids = path.join(movies, 'Kids', 'Cartoon Adventure (2010)');
  film(path.join(kids, 'Cartoon Adventure (2010).mp4'), 330, { color: 'yellow' });
  image(path.join(kids, 'poster.jpg'), 'yellow', '200x300');
  image(path.join(kids, 'fanart.jpg'), 'orange', '640x360');

  const bander = path.join(movies, 'Black Mirror Bandersnatch (2018)');
  // The master's exact length (bandersnatch.json `match.durationMs`), as
  // black frames at one per second with no sound, so it is small.
  film(path.join(bander, 'Black Mirror Bandersnatch (2018).mp4'), 18734.24, { color: 'black', audio: 0, size: '64x36', rate: 1 });

  const season = path.join(tv, 'Test Show', 'Season 1');
  // Five short episodes: enough for three unattended advances and then the
  // Still Watching question.
  const names = ['Pilot', 'Second Wind', 'Third Act', 'Fourth Wall', 'Fifth Gear'];
  const colors = ['green', 'blue', 'maroon', 'olive', 'navy'];
  names.forEach((name, index) => {
    film(path.join(season, `Test Show - S01E0${index + 1} - ${name}.mp4`), 70, { color: colors[index] });
  });
  image(path.join(tv, 'Test Show', 'poster.jpg'), 'green', '200x300');
  image(path.join(tv, 'Test Show', 'fanart.jpg'), 'darkgreen', '640x360');

  writeFileSync(marker, '');
  return { movies, tv };
}
