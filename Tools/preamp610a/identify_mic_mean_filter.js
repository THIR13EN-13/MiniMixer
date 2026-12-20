#!/usr/bin/env node
'use strict';
// Identify a second-order low-frequency coupling path from the measured own
// cycle-mean source to the UAD cycle-mean response. Equation-error ARX is used
// for initialization, followed by output-error coordinate refinement.
const fs = require('fs');
const uadFile = process.argv[2] || 'measurements/preamp610a/memory/uad_step_long.csv';
const ownFile = process.argv[3] || 'measurements/preamp610a/memory/own_step_long.csv';
const uadLatency = Number(process.argv[4] || 86);
const ownLatency = Number(process.argv[5] || 0);
const period = 48;
const segmentSamples = 470 * 256;

function read(file) {
  return fs.readFileSync(file, 'utf8').trim().split(/\r?\n/).slice(1)
    .map(l => l.split(',').map(Number));
}
const uad = read(uadFile), own = read(ownFile);
const cycles = [];
for (let n = 0; n + period + uadLatency < uad.length && n + period + ownLatency < own.length; n += period) {
  const seg = uad[n][1];
  let same = true, um = 0, om = 0;
  for (let j = 0; j < period; ++j) {
    if (uad[n + j][1] !== seg) same = false;
    um += uad[n + j + uadLatency][3] / period;
    om += own[n + j + ownLatency][3] / period;
  }
  const within = n % segmentSamples;
  const t = within / 48000;
  cycles.push({ n, seg, same, u: om, m: um, weight: same && t < 0.22 ? 4 : (same ? 0.25 : 0) });
}

function solve(a, b) {
  const n = b.length;
  const m = a.map((row, i) => [...row, b[i]]);
  for (let col = 0; col < n; ++col) {
    let pivot = col;
    for (let r = col + 1; r < n; ++r)
      if (Math.abs(m[r][col]) > Math.abs(m[pivot][col])) pivot = r;
    [m[col], m[pivot]] = [m[pivot], m[col]];
    if (Math.abs(m[col][col]) < 1e-18) return null;
    const d = m[col][col];
    for (let c = col; c <= n; ++c) m[col][c] /= d;
    for (let r = 0; r < n; ++r) {
      if (r === col) continue;
      const f = m[r][col];
      for (let c = col; c <= n; ++c) m[r][c] -= f * m[col][c];
    }
  }
  return m.map(row => row[n]);
}

function arx() {
  const dim = 5;
  const normal = Array.from({ length: dim }, () => Array(dim).fill(0));
  const rhs = Array(dim).fill(0);
  for (let i = 2; i < cycles.length; ++i) {
    const r = cycles[i];
    if (!r.weight || !cycles[i - 1].same || !cycles[i - 2].same) continue;
    const v = [cycles[i - 1].m, cycles[i - 2].m, r.u, cycles[i - 1].u, cycles[i - 2].u];
    const w = r.weight;
    for (let a = 0; a < dim; ++a) {
      rhs[a] += w * v[a] * r.m;
      for (let b = 0; b < dim; ++b) normal[a][b] += w * v[a] * v[b];
    }
  }
  return solve(normal, rhs);
}

function simulate(c) {
  const [a1, a2, b0, b1, b2] = c;
  const y = Array(cycles.length).fill(0);
  for (let i = 2; i < cycles.length; ++i) {
    y[i] = a1 * y[i - 1] + a2 * y[i - 2]
      + b0 * cycles[i].u + b1 * cycles[i - 1].u + b2 * cycles[i - 2].u;
  }
  return y;
}

function score(y, detail = false) {
  let sse = 0, weight = 0;
  const bySeg = new Map();
  for (let i = 0; i < cycles.length; ++i) {
    const r = cycles[i];
    if (!r.weight) continue;
    const d = y[i] - r.m;
    sse += r.weight * d * d; weight += r.weight;
    if (!bySeg.has(r.seg)) bySeg.set(r.seg, { sse: 0, n: 0 });
    const s = bySeg.get(r.seg); s.sse += d * d; ++s.n;
  }
  if (detail) {
    for (const [seg, s] of [...bySeg].sort((a, b) => a[0] - b[0]))
      if (seg >= 3) console.log(` seg${seg} rms=${Math.sqrt(s.sse / s.n).toFixed(7)}`);
  }
  return Math.sqrt(sse / weight);
}

let c = arx();
console.log('ARX', c.map(v => v.toFixed(7)).join(' '), 'score', score(c));
if (c) {
  // Coordinate refinement of output error; small deterministic search around ARX.
  let y = simulate(c), best = score(y);
  const steps = [0.01, 0.01, 0.0005, 0.0005, 0.0005];
  for (let pass = 0; pass < 5; ++pass) {
    for (let k = 0; k < 5; ++k) {
      for (const sign of [-1, 1]) {
        const trial = [...c]; trial[k] += sign * steps[k] / (pass + 1);
        const yy = simulate(trial), s = score(yy);
        if (s < best) { c = trial; y = yy; best = s; }
      }
    }
  }
  console.log('REFINED', c.map(v => v.toFixed(7)).join(' '), 'score', best);
  const poles = [];
  const disc = c[0] * c[0] + 4 * c[1];
  if (disc >= 0) poles.push((c[0] + Math.sqrt(disc)) / 2, (c[0] - Math.sqrt(disc)) / 2);
  else console.log('complex poles radius', Math.sqrt(-c[1]), 'angle', Math.atan2(Math.sqrt(-disc), c[0]));
  if (poles.length) console.log('poles', poles.map(p => p.toFixed(5)).join(' '));
  score(y, true);
}
