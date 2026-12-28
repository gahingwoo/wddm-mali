/*
 * drops.js - play one clip in a page and measure it (drops.html, run by
 * drops.ps1). summarise() alone is plain arithmetic, tested by
 * tests/drops-host.
 *
 * What is counted, each on its own because they do not mean the same:
 *
 *   dropped   the browser's own count (getVideoPlaybackQuality), what
 *             chrome://media-internals and YouTube show. Chromium counts a
 *             frame that is more than about half a frame time late
 *             (video_renderer_algorithm.cc).
 *   missing   frames of the film that were never put on the screen, from
 *             the media times of those that were (requestVideoFrameCallback)
 *   stalls    times in which the picture stood still for three frames and
 *             at least 100 ms
 *   decode    processingDuration: from the packet handed to the decoder to
 *             the picture being ready
 *   page      the longest time the page's own thread did not get a turn
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
'use strict';

function percentile(sorted, p) {
  if (!sorted.length) return null;
  return sorted[Math.min(sorted.length - 1, Math.max(0, Math.ceil(sorted.length * p) - 1))];
}

function round(x, digits) {
  return x === null || !isFinite(x) ? null : Number(x.toFixed(digits));
}

/*
 * frames: [{ e: time on the screen, ms; m: media time, s; d: processing
 * duration, s, or undefined }] in order; fps: the clip's; refresh: ms
 * between two pictures of the screen; settle: leave out the first ms;
 * quality: { total, dropped } over the same time (after settle).
 */
function summarise(frames, fps, refresh, settle, quality) {
  const start = frames.length ? frames[0].e + settle : 0;
  const f = frames.filter(x => x.e >= start);
  const gaps = {}, stalls = [];
  let missing = 0, back = 0;

  for (let i = 1; i < f.length; i++) {
    const ms = f[i].e - f[i - 1].e, steps = Math.round((f[i].m - f[i - 1].m) * fps);
    const k = Math.round(ms / refresh);

    gaps[k] = (gaps[k] || 0) + 1;
    if (steps > 1) missing += steps - 1;
    if (steps < 1) back++;
    if (ms >= Math.max(100, 3000 / fps + refresh / 2)) stalls.push({ at: round(f[i - 1].m, 2), ms: round(ms, 0) });
  }
  const d = f.map(x => x.d).filter(x => typeof x === 'number').map(x => x * 1000).sort((a, b) => a - b);
  const wall = f.length > 1 ? (f[f.length - 1].e - f[0].e) / 1000 : 0;
  const film = f.length > 1 ? f[f.length - 1].m - f[0].m : 0;
  const due = Math.round(film * fps) + (f.length ? 1 : 0);
  const share = quality.total > 0 ? quality.dropped / quality.total : null;

  return {
    seconds: round(wall, 1), frames: f.length, due: due,
    total: quality.total, dropped: quality.dropped,
    per_1000: share === null ? null : round(share * 1000, 2),
    missing: missing, repeated_or_back: back,
    stalls: stalls.length, stall_ms: round(stalls.reduce((a, s) => a + s.ms, 0), 0),
    longest_ms: round(f.reduce((a, x, i) => i ? Math.max(a, x.e - f[i - 1].e) : 0, 0), 0),
    worst_stalls: stalls.slice().sort((a, b) => b.ms - a.ms).slice(0, 10),
    gaps_in_refreshes: gaps, refresh_ms: round(refresh, 2),
    decode_ms: { p50: round(percentile(d, 0.5), 2), p99: round(percentile(d, 0.99), 2), max: round(d.length ? d[d.length - 1] : null, 2) },
    speed: wall ? round(film / wall, 4) : null,
    pass: share !== null && share <= 0.001 && stalls.length === 0 && film >= wall * 0.99 && f.length > 1
  };
}

/* One clip from its start for so many seconds, in a new <video>, so that the
 * browser makes a new decoder for it. */
async function play(spec) {
  const settle = 2000, frames = [], log = [], events = [], raf = [];
  let running = true, last = 0, longest = 0;

  document.querySelectorAll('video').forEach(v => { v.pause(); v.removeAttribute('src'); v.load(); v.remove(); });
  await new Promise(r => setTimeout(r, 1000));
  const v = document.createElement('video');
  v.id = 'film';
  v.playsInline = true;
  v.volume = 0.2;
  v.muted = false;
  v.src = spec.src;
  document.body.prepend(v);
  const t0 = performance.now();
  const at = () => Math.round(performance.now() - t0);
  for (const e of ['loadeddata', 'playing', 'waiting', 'stalled', 'pause', 'ended', 'error', 'ratechange'])
    v.addEventListener(e, () => events.push({ at: at(), event: e, t: round(v.currentTime, 2) }));
  document.addEventListener('visibilitychange', () => events.push({ at: at(), event: document.visibilityState }));

  const tick = now => {
    if (last) { raf.push(now - last); longest = Math.max(longest, now - last); }
    last = now;
    if (running) requestAnimationFrame(tick);
  };
  requestAnimationFrame(tick);
  const frame = (now, meta) => {
    frames.push({ e: meta.expectedDisplayTime, m: meta.mediaTime, d: meta.processingDuration, p: meta.presentedFrames });
    if (running) v.requestVideoFrameCallback(frame);
  };
  v.requestVideoFrameCallback(frame);

  try { await v.play(); } catch (e) { return { name: spec.name, error: 'play: ' + e }; }
  const q = () => { const x = v.getVideoPlaybackQuality(); return { total: x.totalVideoFrames, dropped: x.droppedVideoFrames }; };
  let first = null, before = q();
  const begin = performance.now();
  while (performance.now() - begin < spec.seconds * 1000 && !v.ended && !v.error) {
    await new Promise(r => setTimeout(r, 1000 - (performance.now() - begin) % 1000));
    const n = q();
    if (!first && performance.now() - begin >= settle) first = n;
    log.push([at(), round(v.currentTime, 3), n.total - before.total, n.dropped - before.dropped, round(longest, 0)]);
    before = n;
    longest = 0;
  }
  const end = q();
  running = false;
  const visible = document.visibilityState, error = v.error ? v.error.code + ' ' + v.error.message : null;
  v.pause();
  raf.sort((a, b) => a - b);
  const refresh = percentile(raf, 0.5) || 1000 / 60;
  first = first || { total: 0, dropped: 0 };
  const s = summarise(frames, spec.fps, refresh, settle, { total: end.total - first.total, dropped: end.dropped - first.dropped });
  s.name = spec.name;
  s.error = error;
  s.size = v.videoWidth + 'x' + v.videoHeight + ' in ' + v.clientWidth + 'x' + v.clientHeight + ' at ' + devicePixelRatio;
  s.page_longest_ms = round(raf.length ? raf[raf.length - 1] : null, 0);
  if (visible !== 'visible') { s.error = (s.error || '') + ' the window was hidden'; s.pass = false; }
  s.events = events;
  s.each_second = log;                  /* [ms, film s, frames, dropped, longest page gap ms] */
  if (spec.raw) s.raw = frames.map(x => [round(x.e, 2), round(x.m, 4), x.d === undefined ? null : round(x.d * 1000, 2), x.p]);
  /* the decoder goes, so that the driver writes its last lines to its log */
  v.removeAttribute('src');
  v.load();
  return s;
}

if (typeof module !== 'undefined') module.exports = { summarise, percentile };
