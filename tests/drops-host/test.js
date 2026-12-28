/*
 * tools/video-drops/drops.js summarise() on made-up playbacks: a perfect
 * one, dropped frames, a stall, 30 frames a second on 60 and 144 Hz.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
'use strict';
const assert = require('assert');
const { summarise, percentile } = require('../../tools/video-drops/drops.js');

/* seconds of film at fps on a screen of hz; skip(i): frame i is not shown;
 * hold(i): ms the screen stands still before frame i */
function film(seconds, fps, hz, skip, hold) {
  const f = [], refresh = 1000 / hz;
  let late = 0;
  for (let i = 0; i < seconds * fps; i++) {
    late += hold ? hold(i) : 0;
    if (skip && skip(i)) continue;
    f.push({ e: 5000 + Math.ceil((i * 1000 / fps + late) / refresh - 1e-6) * refresh, m: i / fps, d: 0.004 + (i % 200 === 199 ? 0.030 : 0) });
  }
  return f;
}

let r = summarise(film(60, 60, 60), 60, 1000 / 60, 2000, { total: 3480, dropped: 0 });
assert.deepStrictEqual(r.gaps_in_refreshes, { 1: 3479 });
assert(r.pass && r.missing === 0 && r.stalls === 0 && r.frames === 3480 && r.due === 3480 && r.speed === 1);
assert(r.decode_ms.p50 === 4 && r.decode_ms.p99 === 4 && r.decode_ms.max === 34);

r = summarise(film(60, 30, 60), 30, 1000 / 60, 2000, { total: 1740, dropped: 1 });
assert.deepStrictEqual(r.gaps_in_refreshes, { 2: 1739 });
assert(r.pass && r.per_1000 === 0.57);

/* one of a hundred is not shown */
r = summarise(film(60, 60, 60, i => i % 100 === 50), 60, 1000 / 60, 2000, { total: 3480, dropped: 35 });
assert(!r.pass && r.missing === 35 && r.per_1000 === 10.06 && r.stalls === 0 && r.gaps_in_refreshes[2] === 35);

/* the picture stands still for 400 ms once: 25 refreshes, no frame lost */
r = summarise(film(60, 60, 60, null, i => i === 1800 ? 400 : 0), 60, 1000 / 60, 2000, { total: 3480, dropped: 0 });
assert(!r.pass && r.stalls === 1 && r.missing === 0 && r.gaps_in_refreshes[25] === 1 && r.worst_stalls[0].ms === 417);
assert(Math.abs(r.worst_stalls[0].at - 1799 / 60) < 0.01);

/* a slow start is not counted */
r = summarise(film(60, 60, 60, null, i => i === 30 ? 500 : 0), 60, 1000 / 60, 2000, { total: 3480, dropped: 0 });
assert(r.pass && r.stalls === 0);

/* 60 on 144 Hz: two or three refreshes for each, all shown */
r = summarise(film(20, 60, 144), 60, 1000 / 144, 2000, { total: 1080, dropped: 0 });
assert(r.pass && Object.keys(r.gaps_in_refreshes).every(k => k === '2' || k === '3') && r.missing === 0);

/* nothing played */
r = summarise([], 60, 1000 / 60, 2000, { total: 0, dropped: 0 });
assert(!r.pass && r.frames === 0 && r.per_1000 === null);
/* the film at half speed is no pass though nothing is dropped */
r = summarise(film(60, 60, 60).map(x => ({ e: x.e * 2, m: x.m, d: x.d })), 60, 1000 / 60, 2000, { total: 3000, dropped: 0 });
assert(!r.pass && r.speed === 0.5);
assert(percentile([], 0.5) === null && percentile([1, 2, 3, 4], 0.5) === 2 && percentile([1, 2, 3, 4], 0.99) === 4);
console.log('drops: summarise() checked');
