#!/usr/bin/env node
'use strict';
// Test whether one equivalent input bias can explain both the fundamental and
// mean of each measured step cycle. Uses the calibrated static input curve and
// its measured 1 kHz scale; this is an inference diagnostic, not a model fit.
const fs = require('fs');
const file = process.argv[2] || 'measurements/preamp610a/memory/uad_step_long.csv';
const latency = Number(process.argv[3] || 86);
const rows = fs.readFileSync(file, 'utf8').trim().split(/\r?\n/).slice(1)
  .map(l => l.split(',').map(Number));
const segmentSamples = 470 * 256;
const period = 48;

function inputStage(x) {
  let u = x;
  if (x > 0.013) u = 0.013 + 0.004 * Math.tanh((x - 0.013) / 0.004);
  else if (x < -0.008) u = -0.008 - 0.032068 * Math.tanh((-x + 0.008) / 0.032068);
  return u - 0.174601 * u * u - 1.10 * u * u * u;
}

function cycleFromModel(amplitude, bias) {
  let fundamental = 0, mean = 0;
  for (let j = 0; j < period; ++j) {
    const t = 2 * Math.PI * j / period;
    const y = inputStage(amplitude * Math.sin(t) + bias);
    fundamental += 2 / period * y * Math.sin(t);
    mean += y / period;
  }
  return { fundamental, mean };
}

for (const seg of [3, 4, 5, 6]) {
  const amplitude = [0, 0.02, 0.02, 0.08, 0.02, 0.32, 0.02, 0.08][seg];
  const start = seg * segmentSamples;
  const first = start + ((period - start % period) % period);
  const scale = seg === 3 || seg === 7 ? 1 : 1;
  console.log(`SEG${seg}`);
  for (const cycle of [0, 1, 2, 4, 8, 16, 24, 32, 48, 64, 96]) {
    const n = first + cycle * period;
    if (n + latency + period >= rows.length || n + period > (seg + 1) * segmentSamples) continue;
    let re = 0, im = 0, mean = 0;
    for (let j = 0; j < period; ++j) {
      const y = rows[n + j + latency][3], w = 2 * Math.PI * j / period;
      re += y * Math.sin(w); im += y * Math.cos(w); mean += y / period;
    }
    const fund = 2 * Math.hypot(re, im) / period;
    // Fixed output scaling estimated from the late segment; the input-stage
    // fundamental at A=.02 is about .01965 and measured output about .00788.
    const outScale = 0.00788 / cycleFromModel(0.02, 0).fundamental;
    const targetF = fund / outScale;
    const targetM = mean / outScale;
    let best = null;
    for (let i = 0; i <= 400; ++i) {
      const bias = -0.02 + i * 0.0001;
      const m = cycleFromModel(amplitude, bias);
      const e = (m.fundamental - targetF) ** 2 + 4 * (m.mean - targetM) ** 2;
      if (!best || e < best.e) best = { bias, e, ...m };
    }
    console.log(` c${cycle} t${(cycle).toFixed(0)}ms fund${fund.toFixed(5)} mean${(mean * 1000).toFixed(2)}mA inferredBias${(best.bias * 1000).toFixed(2)} modelF${best.fundamental.toFixed(4)} targetF${targetF.toFixed(4)} modelM${(best.mean * 1000).toFixed(2)} targetM${(targetM * 1000).toFixed(2)}`);
  }
}
