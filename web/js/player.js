// The touch-first player: −10 s / +30 s, a scrub bar, subtitle and audio
// track pickers, Next Episode and Still Watching, lock-screen controls
// through the Media Session API, and the interactive overlay for branching
// films. Direct play of the file when the browser can; when it cannot, the
// server's converted stream: a fragmented MP4 through Media Source
// Extensions (fmp4.js) where the browser has them, HLS where it does not.

import { ApiError } from './api.js';
import { Fmp4Stream, fmp4Supported } from './fmp4.js';
import { formatClock, nextEpisode, parseCues, progressEntry } from './library.js';
import { BranchingFilm, StoryEngine } from './story.js';
import { append, clear, h, icon } from './ui.js';

const RECORD_INTERVAL_MS = 10 * 1000;
const HUD_HIDE_MS = 3500;
const HOLD_TO_SCRUB_MS = 500;
const NEXT_CARD_LEAD_S = 30;
const AUTOPLAY_COUNTDOWN_S = 10;
const STILL_WATCHING_AFTER = 3;
const STORY_CEILING = 0.85;
// An open HLS player that is paused tells the server it is still there, so
// its session outlives the server's idle limit.
const HLS_KEEPALIVE_MS = 10 * 1000;
// A converted stream that breaks is started again where it stood, this
// often a minute at most.
const RECOVERIES_PER_MINUTE = 3;
// Advances (next episodes) started without the viewer touching anything,
// across player sessions; any input resets it.
let unattendedAdvances = 0;

// A stream kind kept in localStorage (`marquee.debug.stream`) overrides the
// choice, for tests and for trying one by hand.
function forcedStreamMode() {
  try {
    return localStorage.getItem('marquee.debug.stream') || '';
  } catch {
    return '';
  }
}

function mimeFor(container) {
  return {
    mp4: 'video/mp4', m4v: 'video/mp4', mov: 'video/quicktime', webm: 'video/webm',
  }[container] || '';
}

export function openPlayer(ctx) {
  let title = ctx.title;
  let fromStart = ctx.fromStart;
  const video = h('video', { class: 'player-video', playsinline: true, 'webkit-playsinline': true, preload: 'auto' });
  video.playsInline = true;
  const subtitleLayer = h('div', { class: 'player-subtitles', 'aria-live': 'off' });
  const status = h('div', { class: 'player-status', role: 'status' });
  const titleText = h('div', { class: 'player-title' });
  const clock = h('span', { class: 'player-clock' });
  const total = h('span', { class: 'player-clock' });
  const scrubFill = h('div', { class: 'scrub-fill' });
  const scrubBuffered = h('div', { class: 'scrub-buffered' });
  const scrubThumb = h('div', { class: 'scrub-thumb' });
  const scrub = h('div', {
    class: 'scrub', role: 'slider', tabindex: '0', 'aria-label': 'Position', 'aria-valuemin': '0',
  }, h('div', { class: 'scrub-track' }, scrubBuffered, scrubFill), scrubThumb);
  const playButton = h('button', { type: 'button', class: 'hud-button hud-play', 'aria-label': 'Play' }, icon('play'));
  const backButton = h('button', { type: 'button', class: 'hud-button', 'aria-label': 'Back' }, icon('back'));
  const rewindButton = h('button', { type: 'button', class: 'hud-button', 'aria-label': 'Back 10 seconds' }, icon('replay10'));
  const forwardButton = h('button', { type: 'button', class: 'hud-button', 'aria-label': 'Forward 30 seconds' }, icon('forward30'));
  const tracksButton = h('button', { type: 'button', class: 'hud-button', 'aria-label': 'Subtitles and audio' }, icon('cc'));
  const nextButton = h('button', { type: 'button', class: 'hud-button', 'aria-label': 'Next episode', hidden: true }, icon('next'));
  const fullscreenButton = h('button', { type: 'button', class: 'hud-button', 'aria-label': 'Full screen' }, icon('fullscreen'));
  const menu = h('div', { class: 'track-menu', hidden: true, role: 'dialog', 'aria-label': 'Subtitles and audio' });
  const card = h('div', { class: 'next-card', hidden: true, role: 'dialog' });
  const storyLayer = h('div', { class: 'story-overlay', hidden: true });
  const hud = h('div', { class: 'hud' },
    h('div', { class: 'hud-top' }, backButton, titleText),
    h('div', { class: 'hud-center' }, rewindButton, playButton, forwardButton),
    h('div', { class: 'hud-bottom' },
      h('div', { class: 'hud-timeline' }, clock, scrub, total),
      h('div', { class: 'hud-actions' }, tracksButton, nextButton, fullscreenButton)));
  const tapLayer = h('div', { class: 'tap-layer' });
  // Subtitles sit above the HUD's shading so it never dims them; they take
  // no taps, so the controls under them still work.
  const root = h('div', { class: 'player', role: 'region', 'aria-label': 'Player' },
    video, tapLayer, hud, subtitleLayer, storyLayer, menu, card, status);
  document.body.append(root);

  // ------------------------------------------------------------ session

  let mode = 'direct'; // 'direct', 'fmp4' or 'hls'
  let ticket = null;
  let info = {};
  let offset = 0; // seconds into the file where the current HLS stream starts
  let audioIndex = 0;
  let hlsSession = '';
  let fmp4 = null;
  let keepalive = 0;
  let recoveries = [];
  let cues = [];
  let subtitleChoice = -1;
  let subtitleList = [];
  let closed = false;
  let lastRecord = 0;
  let hudTimer = 0;
  let scrubbing = null; // preview position while dragging or holding
  let story = null; // { film, engine, lastSegment }
  let countdown = null;
  let rafId = 0;
  let loadToken = 0;
  const artworkUrl = { value: '' };

  const duration = () => {
    const known = Number(info.duration_ms) > 0 ? info.duration_ms / 1000
      : title.duration_ms > 0 && mode !== 'direct' ? title.duration_ms / 1000 : 0;
    if (known > 0) return known;
    return Number.isFinite(video.duration) ? offset + video.duration : 0;
  };
  const position = () => offset + (video.currentTime || 0);

  function setStatus(text) {
    status.textContent = text || '';
    status.hidden = !text;
  }

  function streamUrl(path) {
    return ctx.client.absolute(path);
  }

  function convertedUrl(kind, start) {
    const query = new URLSearchParams({ ticket: ticket.ticket, audio: String(audioIndex) });
    if (start > 0.5) query.set('start', start.toFixed(3));
    const path = kind === 'fmp4' ? 'fmp4' : 'hls/master.m3u8';
    return streamUrl(`/api/v1/stream/${encodeURIComponent(title.id)}/${path}?${query}`);
  }

  // How a file the browser cannot play reaches it, or '' when it cannot.
  function convertedMode() {
    const forced = forcedStreamMode();
    if (info.fmp4 && fmp4Supported() && forced !== 'hls') return 'fmp4';
    if (info.hls) return 'hls';
    return '';
  }

  async function prepare(startAt) {
    const token = ++loadToken;
    setStatus('Loading…');
    titleText.textContent = title.kind === 'episode'
      ? `${title.show_title} · S${title.season} E${title.episode} · ${title.episode_title || ''}`
      : title.title;
    nextButton.hidden = !nextEpisode(ctx.snapshot(), ctx.level, title);
    try {
      ticket = await ctx.client.ticket(title.id);
    } catch (error) {
      if (token !== loadToken) return;
      setStatus(error instanceof ApiError && error.unreachable
        ? 'The server can’t be reached, so this can’t play right now. Your place is saved.'
        : error.message);
      return;
    }
    try {
      info = await ctx.client.streamInfo(title.id);
    } catch {
      info = { direct_play: title.direct_play, audio: [], subtitles: [] };
    }
    if (token !== loadToken || closed) return;
    if (title.story) await prepareStory();
    if (token !== loadToken || closed) return;
    const mime = mimeFor(title.container);
    const direct = (info.direct_play !== undefined ? info.direct_play : title.direct_play) && (!mime || video.canPlayType(mime) !== '');
    mode = (!direct && convertedMode()) || 'direct';
    let start = startAt;
    if (story) start = story.engine.current.startMs / 1000;
    load(start);
    loadSubtitleList();
    updateMediaSession();
  }

  function load(start) {
    cancelCountdown();
    stopStream();
    if (mode === 'direct') {
      offset = 0;
      video.src = streamUrl(ticket.stream_url);
      const seekOnce = () => {
        video.removeEventListener('loadedmetadata', seekOnce);
        if (start > 0) video.currentTime = start;
      };
      video.addEventListener('loadedmetadata', seekOnce);
      video.play().catch(() => showHud());
      return;
    }
    if (mode === 'fmp4') {
      offset = 0;
      const stream = new Fmp4Stream(video, {
        urlFor: (at) => convertedUrl('fmp4', at),
        durationS: duration(),
        onFatal: (message) => {
          if (fmp4 !== stream || closed) return;
          setStatus(message);
          showHud();
        },
      });
      fmp4 = stream;
      setStatus('Preparing stream…');
      stream.attach(Math.max(0, start));
      video.play().catch(() => showHud());
      return;
    }
    offset = Math.max(0, start);
    const url = convertedUrl('hls', offset);
    const token = ++loadToken;
    setStatus('Preparing stream…');
    // The playlist is read here first: it waits for the server's encoder,
    // names the session (so leaving can stop it at once), and turns a server
    // error into words. The <video> then joins the same session.
    fetch(url, { cache: 'no-store', credentials: 'omit' }).then(async (response) => {
      if (token !== loadToken || closed) return;
      const text = await response.text();
      if (!response.ok) {
        let message = 'The server could not prepare this stream.';
        try { message = JSON.parse(text).message || message; } catch { /* not JSON */ }
        setStatus(message);
        showHud();
        return;
      }
      const match = /^([0-9a-f]+)\/index\.m3u8/m.exec(text);
      hlsSession = match ? match[1] : '';
      const session = hlsSession;
      keepalive = setInterval(() => {
        if (closed || session !== hlsSession || !video.paused) return;
        fetch(streamUrl(`/api/v1/stream/${encodeURIComponent(title.id)}/hls/${session}/index.m3u8?ticket=${encodeURIComponent(ticket.ticket)}`),
          { cache: 'no-store', credentials: 'omit' }).catch(() => {});
      }, HLS_KEEPALIVE_MS);
      video.src = url;
      video.play().catch(() => showHud());
    }).catch(() => {
      if (token !== loadToken || closed) return;
      setStatus('The server can’t be reached, so this can’t play right now. Your place is saved.');
      showHud();
    });
  }

  function switchToConverted(start) {
    const converted = convertedMode();
    if (!converted) {
      setStatus('This file can’t play in this browser, and the server can’t convert it (no ffmpeg).');
      return;
    }
    mode = converted;
    load(start);
  }

  function seekTo(target) {
    const end = duration();
    const clamped = Math.max(0, end > 0 ? Math.min(target, end - 0.5) : target);
    if (mode !== 'hls') {
      // The file and the fragmented MP4 share the film's own timeline; the
      // latter starts a new stream by itself when a seek leaves its buffer.
      video.currentTime = clamped;
      return;
    }
    const seekable = video.seekable.length > 0 ? video.seekable.end(video.seekable.length - 1) : 0;
    if (clamped >= offset && clamped - offset <= seekable) {
      video.currentTime = clamped - offset;
    } else {
      // Not encoded yet: the server starts a new stream there.
      load(clamped);
    }
  }

  // ------------------------------------------------------------ progress

  function record(force = false) {
    if (closed && !force) return;
    const now = Date.now();
    if (!force && now - lastRecord < RECORD_INTERVAL_MS) return;
    lastRecord = now;
    let entry;
    if (story) {
      const film = story.film;
      const elapsed = story.engine.elapsedMs(position() * 1000);
      const nominal = film.nominalDurationMs || duration() * 1000;
      entry = story.engine.finished
        ? progressEntry(title.id, nominal, nominal)
        : progressEntry(title.id, Math.min(elapsed, nominal * STORY_CEILING), nominal);
      ctx.kv.set(ctx.storyKey(title.id), story.engine.bookmark());
    } else {
      entry = progressEntry(title.id, position() * 1000, duration() * 1000);
    }
    if (entry) ctx.record(entry);
  }

  // ------------------------------------------------------------ story

  async function prepareStory() {
    story = null;
    try {
      const map = await ctx.client.story(title.id);
      const film = new BranchingFilm(map);
      const fileSeconds = Number(info.duration_ms) / 1000;
      // Only the all-segments master is a story; a single-path cut of the
      // same film plays as an ordinary film.
      if (fileSeconds > 0 && !film.matchesDuration(fileSeconds)) return;
      const engine = new StoryEngine(film);
      const bookmark = await ctx.kv.get(ctx.storyKey(title.id));
      if (!fromStart && bookmark && typeof bookmark === 'object') engine.start(bookmark);
      story = { film, engine, lastSegment: engine.current.id };
      root.classList.add('story-mode');
    } catch {
      story = null;
    }
  }

  function storyTick() {
    rafId = 0;
    if (!story || closed) return;
    const { engine } = story;
    const ms = position() * 1000;
    let step = engine.advance(ms);
    const stop = engine.stopMs();
    if (!step.exit && step.seekToMs === null && stop !== null && ms >= stop - 40) {
      // Web video cannot halt frame-exactly as libmpv's `end` does; jumping a
      // frame early keeps the next scene in the file from showing.
      step = engine.finishSegment();
    }
    if (step.exit) {
      record(true);
      close();
      return;
    }
    if (step.seekToMs !== null) seekTo(step.seekToMs / 1000);
    if (engine.current.id !== story.lastSegment) {
      story.lastSegment = engine.current.id;
      ctx.kv.set(ctx.storyKey(title.id), engine.bookmark());
    }
    renderStory();
    if (!video.paused) rafId = requestAnimationFrame(storyTick);
  }

  function renderStory() {
    const { engine } = story;
    const moment = engine.choicePoint();
    const shown = engine.choiceShown();
    storyLayer.hidden = !shown;
    // The choice owns the bottom of the picture while it is up; the HUD
    // would otherwise sit over it and take the taps.
    root.classList.toggle('story-choosing', shown);
    if (!shown) {
      clear(storyLayer);
      delete storyLayer.dataset.moment;
      return;
    }
    const momentKey = `${engine.current.id}:${moment.startMs}`;
    const span = Math.max(1, moment.hideMs - moment.displayMs);
    const left = Math.max(0, Math.min(1, (moment.hideMs - engine.lastMs) / span));
    if (storyLayer.dataset.moment !== momentKey) {
      clear(storyLayer);
      storyLayer.dataset.moment = momentKey;
      const timer = h('div', { class: 'story-timer' }, h('div', { class: 'story-timer-fill' }));
      const children = [moment.question ? h('p', { class: 'story-question', text: moment.question }) : null];
      if (moment.kind === 'code') {
        const display = h('output', { class: 'story-code', text: '' });
        const keys = h('div', { class: 'story-keypad' }, [1, 2, 3, 4, 5, 6, 7, 8, 9, 0].map((digit) => h('button', {
          type: 'button', class: 'story-key', text: String(digit),
          on: { click: () => {
            display.textContent += String(digit);
            if (display.textContent.length >= moment.code.length) handleStep(engine.enterCode(display.textContent));
          } },
        })));
        children.push(display, keys);
      } else {
        children.push(h('div', { class: 'story-choices' }, moment.choices.map((choice, index) => h('button', {
          type: 'button', class: 'story-choice', dataset: { index }, text: choice.label,
          on: { click: () => handleStep(engine.choose(index)) },
        }))));
      }
      children.push(timer);
      append(storyLayer, children);
    }
    storyLayer.querySelectorAll('.story-choice').forEach((element) => {
      element.classList.toggle('selected', Number(element.dataset.index) === engine.selectedChoice());
    });
    const fill = storyLayer.querySelector('.story-timer-fill');
    if (fill) fill.style.transform = `scaleX(${left})`;
  }

  function handleStep(step) {
    noteInteraction();
    if (!step) return;
    if (step.exit) {
      record(true);
      close();
      return;
    }
    if (step.seekToMs !== null) seekTo(step.seekToMs / 1000);
    renderStory();
  }

  // ------------------------------------------------------------ tracks

  async function loadSubtitleList() {
    subtitleList = [];
    try {
      const response = await ctx.client.subtitles(title.id);
      subtitleList = (response && response.subtitles) || [];
    } catch {
      subtitleList = [];
    }
  }

  async function chooseSubtitle(index) {
    subtitleChoice = index;
    cues = [];
    renderCues();
    if (index < 0) return;
    try {
      cues = parseCues(await ctx.client.subtitleText(title.id, subtitleList[index].index));
    } catch {
      setStatus('Those subtitles could not be loaded.');
      setTimeout(() => setStatus(''), 3000);
    }
  }

  function chooseAudio(index) {
    if (index === audioIndex && mode !== 'direct') return;
    audioIndex = index;
    const at = position();
    // Browsers cannot switch the audio track of a file; the server's stream
    // carries the chosen one.
    switchToConverted(at);
  }

  function renderCues() {
    const at = position();
    const active = cues.filter((cue) => at >= cue.start && at <= cue.end);
    const text = active.map((cue) => cue.text).join('\n');
    if (subtitleLayer.dataset.text === text) return;
    subtitleLayer.dataset.text = text;
    clear(subtitleLayer);
    for (const line of text.split('\n').filter(Boolean)) append(subtitleLayer, h('span', { class: 'cue', text: line }));
  }

  function openMenu() {
    clear(menu);
    const subtitleItems = [{ label: 'Off', index: -1 }, ...subtitleList.map((s, i) => ({ label: s.label || `Subtitles ${i + 1}`, index: i }))];
    append(menu, h('div', { class: 'menu-head' }, h('span', { class: 'menu-title', text: 'Subtitles' }),
      h('button', { type: 'button', class: 'hud-button', 'aria-label': 'Close', on: { click: closeMenu } }, icon('close'))),
    h('div', { class: 'menu-list' }, subtitleItems.map((item) => h('button', {
      type: 'button', class: `menu-item${subtitleChoice === item.index ? ' selected' : ''}`, text: item.label,
      on: { click: () => { chooseSubtitle(item.index); closeMenu(); } },
    }))));
    const audio = info.audio || [];
    if (audio.length > 1) {
      append(menu, h('div', { class: 'menu-head' }, h('span', { class: 'menu-title', text: 'Audio' })),
        h('div', { class: 'menu-list' }, audio.map((track) => h('button', {
          type: 'button', class: `menu-item${audioIndex === track.index ? ' selected' : ''}`,
          text: [track.title || track.language || `Track ${track.index + 1}`, track.channels ? `${track.channels} ch` : '', track.codec || ''].filter(Boolean).join(' · '),
          on: { click: () => { chooseAudio(track.index); closeMenu(); } },
        }))));
    }
    menu.hidden = false;
    clearTimeout(hudTimer);
  }

  function closeMenu() {
    menu.hidden = true;
    scheduleHide();
  }

  // ------------------------------------------------------------ next episode

  function nextTitle() {
    return nextEpisode(ctx.snapshot(), ctx.level, title);
  }

  function showNextCard(autoplay) {
    const next = nextTitle();
    if (!next || story) return;
    clear(card);
    if (autoplay && unattendedAdvances >= STILL_WATCHING_AFTER) {
      append(card, h('p', { class: 'next-label', text: 'Are you still watching?' }),
        h('div', { class: 'button-row' },
          h('button', { type: 'button', class: 'btn btn-primary', text: 'Continue', on: { click: () => { unattendedAdvances = 0; playNext(next, false); } } }),
          h('button', { type: 'button', class: 'btn', text: 'Back', on: { click: () => close() } })));
      card.hidden = false;
      card.dataset.kind = 'still-watching';
      return;
    }
    const counter = h('span', { class: 'next-count' });
    append(card, h('p', { class: 'next-label', text: 'Next Episode' }),
      h('p', { class: 'next-title', text: `S${next.season} E${next.episode} · ${next.episode_title || ''}` }),
      autoplay ? counter : null,
      h('div', { class: 'button-row' },
        h('button', { type: 'button', class: 'btn btn-primary', on: { click: () => playNext(next, false) } }, icon('play'), h('span', { text: 'Play Now' })),
        h('button', { type: 'button', class: 'btn', text: 'Hide', on: { click: () => { card.hidden = true; cancelCountdown(); } } })));
    card.hidden = false;
    card.dataset.kind = 'next';
    if (autoplay) {
      let left = AUTOPLAY_COUNTDOWN_S;
      counter.textContent = `Playing in ${left}`;
      cancelCountdown();
      countdown = setInterval(() => {
        left -= 1;
        counter.textContent = `Playing in ${left}`;
        if (left <= 0) {
          cancelCountdown();
          unattendedAdvances += 1;
          playNext(next, true);
        }
      }, 1000);
    }
  }

  function cancelCountdown() {
    if (countdown) clearInterval(countdown);
    countdown = null;
  }

  function playNext(next, unattended) {
    if (!unattended) unattendedAdvances = 0;
    record(true);
    stopStream();
    card.hidden = true;
    title = next;
    fromStart = false;
    story = null;
    root.classList.remove('story-mode');
    subtitleChoice = -1;
    cues = [];
    renderCues();
    audioIndex = 0;
    ctx.onNavigate(next);
    const entry = ctx.progress()[next.id];
    prepare(entry && !entry.watched ? entry.position_ms / 1000 : 0);
  }

  // ------------------------------------------------------------ HUD

  function showHud() {
    root.classList.add('hud-visible');
    scheduleHide();
  }

  function hideHud() {
    root.classList.remove('hud-visible');
  }

  function scheduleHide() {
    clearTimeout(hudTimer);
    if (!video.paused && menu.hidden && !scrubbing) hudTimer = setTimeout(hideHud, HUD_HIDE_MS);
  }

  function noteInteraction() {
    unattendedAdvances = 0;
  }

  function togglePlay() {
    noteInteraction();
    if (video.paused) video.play().catch(() => {});
    else video.pause();
  }

  function skip(seconds) {
    if (story) return;
    noteInteraction();
    seekTo(position() + seconds);
    showHud();
  }

  function updateTimeline() {
    const end = duration();
    const at = scrubbing !== null ? scrubbing : position();
    clock.textContent = formatClock(at);
    total.textContent = end > 0 ? formatClock(end) : '--:--';
    const fraction = end > 0 ? Math.max(0, Math.min(1, at / end)) : 0;
    scrubFill.style.transform = `scaleX(${fraction})`;
    scrubThumb.style.left = `${fraction * 100}%`;
    scrub.setAttribute('aria-valuenow', String(Math.round(at)));
    scrub.setAttribute('aria-valuemax', String(Math.round(end)));
    scrub.setAttribute('aria-valuetext', formatClock(at));
    if (video.buffered.length > 0 && end > 0) {
      const buffered = offset + video.buffered.end(video.buffered.length - 1);
      scrubBuffered.style.transform = `scaleX(${Math.max(0, Math.min(1, buffered / end))})`;
    }
    playButton.replaceChildren(icon(video.paused ? 'play' : 'pause'));
    playButton.setAttribute('aria-label', video.paused ? 'Play' : 'Pause');
  }

  function scrubAt(clientX) {
    const rect = scrub.getBoundingClientRect();
    const fraction = Math.max(0, Math.min(1, (clientX - rect.left) / Math.max(1, rect.width)));
    return fraction * duration();
  }

  scrub.addEventListener('pointerdown', (event) => {
    if (story || duration() <= 0) return;
    noteInteraction();
    scrub.setPointerCapture(event.pointerId);
    scrubbing = scrubAt(event.clientX);
    root.classList.add('scrubbing');
    updateTimeline();
    clearTimeout(hudTimer);
  });
  scrub.addEventListener('pointermove', (event) => {
    if (scrubbing === null) return;
    scrubbing = scrubAt(event.clientX);
    updateTimeline();
  });
  const endScrub = () => {
    if (scrubbing === null) return;
    const target = scrubbing;
    scrubbing = null;
    root.classList.remove('scrubbing');
    seekTo(target);
    updateTimeline();
    scheduleHide();
  };
  scrub.addEventListener('pointerup', endScrub);
  scrub.addEventListener('pointercancel', endScrub);

  // Taps: one shows or hides the HUD; two on the left or right third skip.
  let lastTap = 0;
  tapLayer.addEventListener('pointerup', (event) => {
    const now = Date.now();
    const third = root.clientWidth / 3;
    if (now - lastTap < 300 && !story) {
      if (event.clientX < third) skip(-10);
      else if (event.clientX > third * 2) skip(30);
      lastTap = 0;
      return;
    }
    lastTap = now;
    if (!menu.hidden) {
      closeMenu();
      return;
    }
    if (root.classList.contains('hud-visible')) hideHud();
    else showHud();
  });

  backButton.addEventListener('click', () => close());
  playButton.addEventListener('click', () => { togglePlay(); showHud(); });
  rewindButton.addEventListener('click', () => skip(-10));
  forwardButton.addEventListener('click', () => skip(30));
  tracksButton.addEventListener('click', () => { noteInteraction(); openMenu(); });
  nextButton.addEventListener('click', () => {
    const next = nextTitle();
    if (next) playNext(next, false);
  });
  fullscreenButton.addEventListener('click', () => {
    if (document.fullscreenElement) document.exitFullscreen().catch(() => {});
    else if (root.requestFullscreen) root.requestFullscreen().catch(() => {});
    else if (video.webkitEnterFullscreen) video.webkitEnterFullscreen();
  });

  // ------------------------------------------------------------ keys / back

  // Back closes the track menu first, then the HUD, then leaves.
  function back() {
    if (!menu.hidden) {
      closeMenu();
      return false;
    }
    if (root.classList.contains('hud-visible') && !video.paused) {
      hideHud();
      return false;
    }
    close();
    return true;
  }

  let holdKey = null;
  function onKeyDown(event) {
    if (closed) return;
    noteInteraction();
    if (event.key === 'Escape' || event.key === 'Backspace' || event.key === 'BrowserBack' || event.key === 'GoBack') {
      event.preventDefault();
      back();
      return;
    }
    if (!menu.hidden) return;
    if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
      event.preventDefault();
      if (story) return;
      const direction = event.key === 'ArrowLeft' ? -1 : 1;
      if (!holdKey) {
        holdKey = { key: event.key, start: Date.now(), direction, scrubbed: false };
        return;
      }
      // Held past half a second: scrub, faster the longer it is held.
      if (Date.now() - holdKey.start > HOLD_TO_SCRUB_MS) {
        const held = (Date.now() - holdKey.start) / 1000;
        const stepSeconds = Math.min(120, 5 * 2 ** Math.floor(held));
        scrubbing = Math.max(0, Math.min(duration(), (scrubbing !== null ? scrubbing : position()) + direction * stepSeconds));
        holdKey.scrubbed = true;
        showHud();
        updateTimeline();
      }
      return;
    }
    if (event.key === ' ' || event.key === 'Enter' || event.key === 'k' || event.key === 'MediaPlayPause') {
      if (event.target instanceof HTMLButtonElement && event.key !== ' ') return;
      event.preventDefault();
      togglePlay();
      showHud();
    }
  }
  function onKeyUp(event) {
    if (!holdKey || event.key !== holdKey.key) return;
    const { scrubbed, direction } = holdKey;
    holdKey = null;
    if (scrubbed) {
      endScrub();
    } else {
      skip(direction < 0 ? -10 : 30);
    }
  }
  document.addEventListener('keydown', onKeyDown);
  document.addEventListener('keyup', onKeyUp);

  // The browser's own Back (Android back gesture, the back button) arrives
  // as a history step; the player keeps its address while it has something
  // to close first.
  const playHash = location.hash;
  function onPopState() {
    if (closed) return;
    if (!menu.hidden || (root.classList.contains('hud-visible') && !video.paused)) {
      history.pushState(history.state, '', playHash);
      back();
      return;
    }
    close({ fromHistory: true });
  }
  window.addEventListener('popstate', onPopState);

  // ------------------------------------------------------------ media session

  function updateMediaSession() {
    if (!('mediaSession' in navigator)) return;
    const meta = {
      title: title.kind === 'episode' ? title.episode_title || title.title : title.title,
      artist: title.kind === 'episode' ? `${title.show_title} · S${title.season} E${title.episode}` : String(title.year || ''),
      album: 'Marquee',
      artwork: [],
    };
    try {
      navigator.mediaSession.metadata = new MediaMetadata(meta);
    } catch { /* unsupported */ }
    ctx.artwork(title, 'poster').then((url) => {
      if (!url || closed) return;
      artworkUrl.value = url;
      try {
        navigator.mediaSession.metadata = new MediaMetadata({ ...meta, artwork: [{ src: url, sizes: '512x768' }] });
      } catch { /* unsupported */ }
    });
    const handlers = {
      play: () => video.play(),
      pause: () => video.pause(),
      stop: () => close(),
      seekbackward: story ? null : () => skip(-10),
      seekforward: story ? null : () => skip(30),
      seekto: story ? null : (details) => seekTo(details.seekTime),
      nexttrack: nextTitle() ? () => { const next = nextTitle(); if (next) playNext(next, false); } : null,
    };
    for (const [action, handler] of Object.entries(handlers)) {
      try {
        navigator.mediaSession.setActionHandler(action, handler);
      } catch { /* this browser lacks the action */ }
    }
  }

  function updatePositionState() {
    if (!('mediaSession' in navigator) || !navigator.mediaSession.setPositionState) return;
    const end = duration();
    if (!(end > 0)) return;
    try {
      navigator.mediaSession.setPositionState({ duration: end, position: Math.min(end, position()), playbackRate: video.playbackRate || 1 });
    } catch { /* inconsistent values while seeking */ }
  }

  // ------------------------------------------------------------ video events

  video.addEventListener('playing', () => {
    setStatus('');
    scheduleHide();
    if (story && !rafId) rafId = requestAnimationFrame(storyTick);
    if ('mediaSession' in navigator) navigator.mediaSession.playbackState = 'playing';
  });
  video.addEventListener('pause', () => {
    record(true);
    showHud();
    if ('mediaSession' in navigator) navigator.mediaSession.playbackState = 'paused';
  });
  video.addEventListener('waiting', () => setStatus('Loading…'));
  video.addEventListener('canplay', () => setStatus(''));
  video.addEventListener('timeupdate', () => {
    updateTimeline();
    renderCues();
    record();
    updatePositionState();
    const end = duration();
    if (!story && end > 0 && card.hidden && !countdown && end - position() <= NEXT_CARD_LEAD_S && nextTitle()) {
      showNextCard(false);
    }
  });
  video.addEventListener('ended', () => {
    // An HLS stream that started part-way ends where the file ends too.
    record(true);
    if (story) {
      storyTick();
      return;
    }
    if (nextTitle()) showNextCard(true);
    else close();
  });
  video.addEventListener('error', () => {
    if (closed || (!video.getAttribute('src') && !video.srcObject)) return;
    if (mode === 'direct' && convertedMode()) {
      // The browser could not play the file after all: the server converts it.
      switchToConverted(position());
      return;
    }
    const now = Date.now();
    recoveries = recoveries.filter((at) => now - at < 60 * 1000);
    if (mode !== 'direct' && recoveries.length < RECOVERIES_PER_MINUTE) {
      // A converted stream broke (the server dropped an HLS session, or the
      // connection went): it starts again where it stood.
      recoveries.push(now);
      const at = position();
      load(at);
      return;
    }
    setStatus('This title can’t be played on this device.');
    showHud();
  });

  // ------------------------------------------------------------ close

  function stopStream() {
    clearInterval(keepalive);
    keepalive = 0;
    if (fmp4) {
      // Hanging up ends the server's encoder.
      fmp4.close();
      fmp4 = null;
    }
    // The server stops an HLS encoder on its own once its segments stop
    // being asked for; this says so at once.
    if (ticket && hlsSession) ctx.client.stopHls(title.id, hlsSession, ticket.ticket);
    hlsSession = '';
  }

  function close({ fromHistory = false } = {}) {
    if (closed) return;
    record(true);
    closed = true;
    cancelCountdown();
    cancelAnimationFrame(rafId);
    clearTimeout(hudTimer);
    video.pause();
    stopStream();
    video.removeAttribute('src');
    video.load();
    document.removeEventListener('keydown', onKeyDown);
    document.removeEventListener('keyup', onKeyUp);
    window.removeEventListener('popstate', onPopState);
    if ('mediaSession' in navigator) {
      for (const action of ['play', 'pause', 'stop', 'seekbackward', 'seekforward', 'seekto', 'nexttrack']) {
        try { navigator.mediaSession.setActionHandler(action, null); } catch { /* ignore */ }
      }
      navigator.mediaSession.metadata = null;
    }
    if (document.fullscreenElement) document.exitFullscreen().catch(() => {});
    root.remove();
    ctx.onClose({ fromHistory });
  }

  showHud();
  const entry = ctx.progress()[title.id];
  prepare(!fromStart && entry && !entry.watched ? entry.position_ms / 1000 : 0);

  return {
    close,
    element: root,
    video,
    debug: () => ({
      mode, offset, position: position(), duration: duration(), story: story ? story.engine.current.id : null,
      subtitleChoice, audioIndex, hlsSession, recoveries: recoveries.length, stream: fmp4 ? fmp4.debug() : null,
    }),
    chooseSubtitle: (index) => chooseSubtitle(index),
    chooseAudio: (index) => chooseAudio(index),
    story: () => story,
  };
}
