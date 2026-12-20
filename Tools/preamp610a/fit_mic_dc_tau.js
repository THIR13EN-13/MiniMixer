#!/usr/bin/env node
'use strict';
// Align the latency-compensated step stream by input sample and fit cycle means.
// Block boundaries are not necessarily cycle boundaries; only complete 48-sample
// cycles wholly inside a segment are used.
const fs = require('fs');
const file = process.argv[2];
const latency = Number(process.argv[3] || 0);
const requestedSegments = process.argv.slice(4).map(Number);
const rows = fs.readFileSync(file, 'utf8').trim().split(/\r?\n/).slice(1)
  .map(line => line.split(',').map(Number));
const sr = 48000;
const period = 48;
const segments = new Map();
for (let n = 0; n < rows.length - latency; ++n) {
  const seg = rows[n][1];
  if (!segments.has(seg)) segments.set(seg, { start: n, end: n });
  const entry = segments.get(seg);
  entry.start = Math.min(entry.start, n);
  entry.end = n;
}

function cycleMeans(seg) {
  const info = segments.get(seg);
  if (!info) return [];
  const first = info.start + ((period - (info.start % period)) % period);
  const result = [];
  for (let n = first; n + period - 1 <= info.end; n += period) {
    let mean = 0;
    for (let j = 0; j < period; ++j) mean += rows[n + j + latency][3];
    result.push({ t: (n - info.start) / sr, mean: mean / period });
  }
  return result;
}

function solve3(a, b) {
  const m = a.map((row, i) => [...row, b[i]]);
  for (let col = 0; col < 3; ++col) {
    let pivot = col;
    for (let r = col + 1; r < 3; ++r)
      if (Math.abs(m[r][col]) > Math.abs(m[pivot][col])) pivot = r;
    [m[col], m[pivot]] = [m[pivot], m[col]];
    if (Math.abs(m[col][col]) < 1e-20) return null;
    const div = m[col][col];
    for (let c = col; c <= 3; ++c) m[col][c] /= div;
    for (let r = 0; r < 3; ++r) {
      if (r === col) continue;
      const f = m[r][col];
      for (let c = col; c <= 3; ++c) m[r][c] -= f * m[col][c];
    }
  }
  return [m[0][3], m[1][3], m[2][3]];
}

function leastSquares(data, basis) {
  const normal = Array.from({ length: 3 }, () => [0, 0, 0]);
  const rhs = [0, 0, 0];
  for (const r of data) {
    const v = basis(r.t);
    for (let i = 0; i < 3; ++i) {
      rhs[i] += v[i] * r.mean;
      for (let j = 0; j < 3; ++j) normal[i][j] += v[i] * v[j];
    }
  }
  const c = solve3(normal, rhs);
  if (!c) return null;
  let sse = 0;
  for (const r of data) {
    const v = basis(r.t);
    const error = r.mean - c.reduce((s, a, i) => s + a * v[i], 0);
    sse += error * error;
  }
  return { c, rms: Math.sqrt(sse / data.length) };
}

function fitTwoExponentials(data) {
  let best = null;
  const taus = [];
  for (let i = 0; i < 42; ++i) taus.push(0.0007 * Math.pow(280, i / 41));
  for (const tau1 of taus) {
    for (const tau2 of taus) {
      if (tau2 <= tau1 * 1.08) continue;
      const fit = leastSquares(data, t => [1, Math.exp(-t / tau1), Math.exp(-t / tau2)]);
      if (!fit || (best && fit.rms >= best.rms)) continue;
      best = { ...fit, tau1, tau2 };
    }
  }
  return best;
}

function fitDampedSinusoid(data) {
  let best = null;
  for (let i = 0; i < 36; ++i) {
    const alpha = 8 + i * 5;
    for (let j = 0; j < 36; ++j) {
      const frequency = 4 + j * 2.5;
      const w = 2 * Math.PI * frequency;
      const fit = leastSquares(data, t => [
        1,
        Math.exp(-alpha * t) * Math.cos(w * t),
        Math.exp(-alpha * t) * Math.sin(w * t)
      ]);
      if (!fit || (best && fit.rms >= best.rms)) continue;
      best = { ...fit, alpha, frequency };
    }
  }
  return best;
}

const only = requestedSegments.length ? requestedSegments : [...segments.keys()].sort();
for (const seg of only) {
  const all = cycleMeans(seg);
  if (all.length < 20) continue;
  const data = all.filter(r => r.t >= 0 && r.t <= 0.22);
  const baseline = all.slice(-200).reduce((s, r) => s + r.mean, 0) / 200;
  const initial = all.slice(0, 6).map(r => `${(r.mean * 1000).toFixed(3)}`).join(',');
  const crossings = [];
  for (let i = 1; i < all.length && all[i].t < 0.16; ++i) {
    if (all[i - 1].mean === 0 || all[i - 1].mean * all[i].mean < 0)
      crossings.push((all[i].t * 1000).toFixed(1));
  }
  const exp = fitTwoExponentials(data);
  const sinus = fitDampedSinusoid(data);
  console.log(`SEG ${seg} cycles=${all.length} baseline=${baseline.toExponential(3)} initialMeanMa=${initial} zeroCrossMs=${crossings.join(',') || 'none'}`);
  if (exp)
    console.log(`  exp2 rms=${(exp.rms * 1000).toFixed(4)}mA C/A/B=${exp.c.map(v => (v * 1000).toFixed(3)).join('/')} tau=${(exp.tau1 * 1000).toFixed(2)}/${(exp.tau2 * 1000).toFixed(2)}ms`);
  if (sinus)
    console.log(`  damped rms=${(sinus.rms * 1000).toFixed(4)}mA C/A/B=${sinus.c.map(v => (v * 1000).toFixed(3)).join('/')} alpha=${sinus.alpha.toFixed(1)} f=${sinus.frequency.toFixed(1)}Hz`);
}
