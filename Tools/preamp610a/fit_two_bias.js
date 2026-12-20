#!/usr/bin/env node
'use strict';
// Offline identification of a bounded two-state bias feedback around the Mic
// input knee. This models only the input-stage mean trajectory; it is not a
// replacement for full VST3 harmonic validation.
const fs = require('fs');
const refFile = process.argv[2] || 'measurements/preamp610a/memory/uad_step_long.csv';
const latency = Number(process.argv[3] || 86);
const sr = 48000;
const period = 48;
const block = 256;
const blocksPerSegment = 470;
const amplitudes = [0, 0.02, 0.02, 0.08, 0.02, 0.32, 0.02, 0.08];

function referenceMeans() {
  const rows = fs.readFileSync(refFile, 'utf8').trim().split(/\r?\n/).slice(1)
    .map(l => l.split(',').map(Number));
  const result = new Map();
  for (let seg = 3; seg <= 7; ++seg) {
    const start = seg * blocksPerSegment * block;
    const end = (seg + 1) * blocksPerSegment * block;
    const first = start + latency + ((period - ((start + latency) % period)) % period);
    const values = [];
    for (let n = first; n + period <= end; n += period) {
      let mean = 0;
      for (let j = 0; j < period; ++j) mean += rows[n + j][3];
      values.push({ t: (n - start - latency) / sr, mean: mean / period });
    }
    result.set(seg, values);
  }
  return result;
}

function lowPass(state, previous, input, coefficient) {
  const output = 0.5 * (1 - coefficient) * (input + previous) + coefficient * state;
  return { state: output, previous: input, output };
}

function simulate(params) {
  const fastA = Math.exp(-1 / (sr * params.tauFast));
  const slowA = Math.exp(-1 / (sr * params.tauSlow));
  let fast = 0, fastPrev = 0, slow = 0, slowPrev = 0;
  let phase = 0;
  const cycles = Array.from({ length: 8 }, () => []);
  let sum = 0, count = 0, cycleStart = 0;
  const total = blocksPerSegment * 8 * block;
  for (let n = 0; n < total; ++n) {
    const seg = Math.min(7, Math.floor(n / (blocksPerSegment * block)));
    const x = amplitudes[seg] * Math.sin(phase);
    phase += 2 * Math.PI * 1000 / sr;
    if (phase >= 2 * Math.PI) phase -= 2 * Math.PI;
    const f = Math.max(-0.02, Math.min(0.02, -params.kFast * fast
      + params.kSlow * (slow - fast)));
    const drive = x + f;
    let u = drive;
    if (drive > 0.013) u = 0.013 + 0.004 * Math.tanh((drive - 0.013) / 0.004);
    else if (drive < -0.008) u = -0.008 - 0.032068 * Math.tanh((-drive - 0.008) / 0.032068);
    const y = u - 0.174601 * u * u - 1.10 * u * u * u;
    const lpF = lowPass(fast, fastPrev, y, fastA);
    fast = lpF.state; fastPrev = lpF.previous; fast = lpF.output;
    const lpS = lowPass(slow, slowPrev, y, slowA);
    slow = lpS.state; slowPrev = lpS.previous; slow = lpS.output;
    sum += y; ++count;
    if (count === period) {
      cycles[seg].push({ t: (cycleStart - seg * blocksPerSegment * block) / sr, mean: sum / period });
      sum = 0; count = 0; cycleStart = n + 1;
    }
  }
  return cycles;
}

const reference = referenceMeans();
function error(cycles) {
  let sse = 0, n = 0;
  for (const seg of [3, 4, 5, 6, 7]) {
    const ref = reference.get(seg);
    const mod = cycles[seg];
    for (const r of ref) {
      if (r.t < 0 || r.t > 0.16) continue;
      const m = mod.find(v => Math.abs(v.t - r.t) < 0.0006);
      if (!m) continue;
      // The measured output includes fixed level/output scaling. Fit that scale
      // globally below; shape error is normalized per segment.
      const d = r.mean - m.mean;
      sse += d * d; ++n;
    }
  }
  return Math.sqrt(sse / Math.max(1, n));
}

if (require.main === module) {
  const base = { tauFast: 0.008, tauSlow: 0.065, kFast: 8, kSlow: 3 };
  const result = simulate(base);
  console.log('baseline raw input-stage RMS error', error(result).toFixed(7));
  for (const seg of [3, 4, 5, 6, 7]) {
    const a = result[seg].filter(r => r.t >= 0 && r.t < 0.1);
    console.log(seg, a.filter((_, i) => i % 4 === 0)
      .map(v => `${(v.t * 1000).toFixed(0)}:${(v.mean * 1000).toFixed(2)}`).join(' '));
  }
}
module.exports = { simulate, referenceMeans, error };
