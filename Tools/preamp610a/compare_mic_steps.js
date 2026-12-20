#!/usr/bin/env node
'use strict';
// Compare latency-aligned cycle fundamentals and means for --mic-step files.
const fs = require('fs');
const refFile = process.argv[2];
const ownFile = process.argv[3];
const refLatency = Number(process.argv[4] || 86);
const ownLatency = Number(process.argv[5] || 0);
const period = 48;
const block = 256;
const segmentSamples = 470 * block;

function cycles(file, latency) {
  const rows = fs.readFileSync(file, 'utf8').trim().split(/\r?\n/).slice(1)
    .map(l => l.split(',').map(Number));
  const result = new Map();
  for (let seg = 1; seg < 8; ++seg) {
    const start = seg * segmentSamples;
    const end = (seg + 1) * segmentSamples;
    const first = start + ((period - (start % period)) % period);
    const values = [];
    for (let n = first; n + period <= end && n + latency + period <= rows.length; n += period) {
      let sine = 0, cosine = 0, mean = 0;
      for (let j = 0; j < period; ++j) {
        const y = rows[n + j + latency][3];
        const w = 2 * Math.PI * j / period;
        sine += y * Math.sin(w);
        cosine += y * Math.cos(w);
        mean += y;
      }
      values.push({ t: (n - start) / 48000, fundamental: 2 * Math.hypot(sine, cosine) / period,
                    mean: mean / period });
    }
    result.set(seg, values);
  }
  return result;
}

const ref = cycles(refFile, refLatency);
const own = cycles(ownFile, ownLatency);
let totalFund = 0, totalMean = 0, count = 0;
for (const seg of [3, 4, 5, 6, 7]) {
  const a = ref.get(seg), b = own.get(seg);
  const points = [];
  let fundSse = 0, meanSse = 0, n = 0;
  for (const r of a) {
    if (r.t > 0.20) continue;
    const o = b.find(v => Math.abs(v.t - r.t) < 0.00055);
    if (!o) continue;
    const df = o.fundamental - r.fundamental;
    const dm = o.mean - r.mean;
    fundSse += df * df; meanSse += dm * dm; ++n; ++count;
    totalFund += df * df; totalMean += dm * dm;
  }
  const r0 = a[0], rMin = a.reduce((best, r) => r.t < 0.12 && r.fundamental < best.fundamental ? r : best, a[0]);
  const o0 = b[0], oMin = b.reduce((best, r) => r.t < 0.12 && r.fundamental < best.fundamental ? r : best, b[0]);
  console.log(`SEG${seg} fundRMS=${Math.sqrt(fundSse / n).toFixed(6)} meanRMS=${Math.sqrt(meanSse / n).toFixed(6)} `
    + `refFirst/min ${r0.fundamental.toFixed(5)}/${rMin.fundamental.toFixed(5)}@${(rMin.t * 1000).toFixed(1)}ms `
    + `own ${o0.fundamental.toFixed(5)}/${oMin.fundamental.toFixed(5)}@${(oMin.t * 1000).toFixed(1)}ms`);
  const sampleTimes = [0, 0.004, 0.008, 0.016, 0.032, 0.064, 0.128];
  for (const t of sampleTimes) {
    const r = a.reduce((best, v) => Math.abs(v.t - t) < Math.abs(best.t - t) ? v : best, a[0]);
    const o = b.reduce((best, v) => Math.abs(v.t - t) < Math.abs(best.t - t) ? v : best, b[0]);
    points.push(`${(t * 1000).toFixed(0)}ms ${r.fundamental.toFixed(5)}→${o.fundamental.toFixed(5)}`);
  }
  console.log('  ' + points.join(' | '));
}
console.log(`ALL fundRMS=${Math.sqrt(totalFund / count).toFixed(6)} meanRMS=${Math.sqrt(totalMean / count).toFixed(6)}`);
