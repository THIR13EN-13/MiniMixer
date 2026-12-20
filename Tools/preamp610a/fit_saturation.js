#!/usr/bin/env node
'use strict';
// Time-domain polynomial identification from locally captured UAD black-box waveforms.
const fs = require('fs');
const path = require('path');

const directory = process.argv[2] || 'measurements/preamp610a';
const degree = Number(process.argv[3] || 7);
const rows = fs.readFileSync(path.join(directory, 'saturation_measurements.csv'), 'utf8')
  .trim().split(/\r?\n/);
const header = rows[0].split(',');
const cases = rows.slice(1).map((line, index) => {
  const values = line.split(',');
  const row = { index };
  header.forEach((name, i) => row[name] = Number(values[i]));
  return row;
});

function readRaw(index) {
  const file = path.join(directory, `saturation_raw_${index}.csv`);
  const lines = fs.readFileSync(file, 'utf8').trim().split(/\r?\n/).slice(1);
  const x = new Float64Array(lines.length);
  const y = new Float64Array(lines.length);
  lines.forEach((line, i) => {
    const parts = line.split(',');
    x[i] = Number(parts[1]);
    y[i] = Number(parts[2]);
  });
  return { x, y };
}

function solve(A, b) {
  const n = b.length;
  for (let col = 0; col < n; ++col) {
    let pivot = col;
    for (let r = col + 1; r < n; ++r)
      if (Math.abs(A[r][col]) > Math.abs(A[pivot][col])) pivot = r;
    [A[col], A[pivot]] = [A[pivot], A[col]];
    [b[col], b[pivot]] = [b[pivot], b[col]];
    if (Math.abs(A[col][col]) < 1e-18) throw new Error(`singular column ${col}`);
    for (let r = col + 1; r < n; ++r) {
      const factor = A[r][col] / A[col][col];
      for (let c = col; c < n; ++c) A[r][c] -= factor * A[col][c];
      b[r] -= factor * b[col];
    }
  }
  const result = new Array(n).fill(0);
  for (let r = n - 1; r >= 0; --r) {
    let value = b[r];
    for (let c = r + 1; c < n; ++c) value -= A[r][c] * result[c];
    result[r] = value / A[r][r];
  }
  return result;
}

function fitPolynomial(samples, g, outGain, latency = 86.126) {
  const n = degree + 1;
  const A = Array.from({ length: n }, () => new Array(n).fill(0));
  const b = new Array(n).fill(0);
  const powers = new Array(n).fill(0);
  const start = 12000;
  const stride = 2;
  let count = 0;
  for (let i = Math.ceil(start + latency); i < samples.x.length; i += stride) {
    const index = i - latency;
    if (index < 0 || index + 1 >= samples.x.length) continue;
    const low = Math.floor(index);
    const fraction = index - low;
    const delayedInput = samples.x[low] * (1 - fraction) + samples.x[low + 1] * fraction;
    const z = delayedInput * g;
    const target = samples.y[i] / outGain;
    powers[0] = 1;
    for (let p = 1; p <= degree; ++p) powers[p] = powers[p - 1] * z;
    for (let r = 0; r < n; ++r) {
      for (let c = r; c < n; ++c) A[r][c] += powers[r] * powers[c];
      b[r] += powers[r] * target;
    }
    ++count;
  }
  for (let r = 0; r < n; ++r) for (let c = 0; c < r; ++c) A[r][c] = A[c][r];
  // Column equilibration improves the normal equations for high powers.
  const scale = A.map((row, i) => 1 / Math.sqrt(Math.max(1e-30, row[i])));
  const As = Array.from({ length: n }, (_, r) => Array.from({ length: n }, (_, c) => A[r][c] * scale[r] * scale[c]));
  const bs = b.map((v, i) => v * scale[i]);
  const scaled = solve(As, bs);
  const coefficients = scaled.map((v, i) => v * scale[i]);

  let error = 0, energy = 0, maxError = 0;
  for (let i = Math.ceil(start + latency); i < samples.x.length; i += stride) {
    const index = i - latency;
    if (index < 0 || index + 1 >= samples.x.length) continue;
    const low = Math.floor(index);
    const fraction = index - low;
    const z = (samples.x[low] * (1 - fraction) + samples.x[low + 1] * fraction) * g;
    const target = samples.y[i] / outGain;
    let estimate = 0;
    for (let p = degree; p >= 0; --p) estimate = estimate * z + coefficients[p];
    const e = target - estimate;
    error += e * e;
    energy += target * target;
    maxError = Math.max(maxError, Math.abs(e));
  }
  return { coefficients, relativeRms: Math.sqrt(error / energy), maxError, count };
}

const levelGains = new Map();
for (const line of fs.readFileSync(path.join(directory, 'dense_measurements.csv'), 'utf8').trim().split(/\r?\n/).slice(1)) {
  const v = line.split(',');
  const row = {};
  header.forEach((name, i) => row[name] = Number(v[i]));
  if (row.group === 'dense' && row.amplitude === 0.001 && row.output === 0.5)
    levelGains.set(`${row.input_gain}|${row.level}`, row.gain_db);
}
const outputRows = fs.readFileSync(path.join(directory, 'extra_measurements.csv'), 'utf8').trim().split(/\r?\n/).slice(1)
  .map(line => { const v = line.split(','); const row = {}; header.forEach((name,i) => row[name]=Number(v[i])); return row; });
// Relative output table from the earlier calibration, directly parsed from generated header.
const calibration = fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h', 'utf8');
const outputBlock = calibration.match(/outputGain\[\] = \{([\s\S]*?)\};/)[1];
const outputPoints = [...outputBlock.matchAll(/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m => ({ p: Number(m[1]), db: Number(m[2]) }));
function outputDb(position) {
  for (let i=0;i<outputPoints.length-1;++i) {
    const a=outputPoints[i], b=outputPoints[i+1];
    if (position>=a.p && position<=b.p) return a.db+(b.db-a.db)*(position-a.p)/(b.p-a.p);
  }
  return outputPoints[outputPoints.length-1].db;
}

const filter = process.argv[4] || '0|0.75|1000';
const [igFilter, levelFilter, frequencyFilter] = filter.split('|').map(Number);

if (filter.endsWith('|collapse')) {
  const selected = cases.filter(r => r.input_gain === igFilter && Math.abs(r.level-levelFilter)<1e-6 && r.frequency===frequencyFilter);
  const targets = [-0.8, -0.5, -0.25, 0, 0.25, 0.5, 0.8];
  for (const row of selected) {
    const gainDb = levelGains.get(`${row.input_gain}|${row.level}`) ?? row.gain_db + 9.172766;
    const g = Math.pow(10, gainDb / 20);
    const outGain = Math.pow(10, outputDb(row.output) / 20);
    const s = readRaw(row.index);
    const bins = targets.map(() => ({ up: [], down: [] }));
    let previousZ = null;
    for (let i=12100; i<s.x.length-1; ++i) {
      const idx=i-row.latency-0.126, lo=Math.floor(idx), f=idx-lo;
      const x=(s.x[lo]*(1-f)+s.x[lo+1]*f)*g;
      const y=s.y[i]/outGain;
      if (previousZ !== null) {
        targets.forEach((target,j) => {
          if ((previousZ <= target && x > target) || (previousZ >= target && x < target)) {
            const t=(target-previousZ)/(x-previousZ);
            const previousY=s.y[i-1]/outGain;
            bins[j][x>previousZ?'up':'down'].push(previousY+(y-previousY)*t);
          }
        });
      }
      previousZ=x;
    }
    console.log(`A=${row.amplitude}`);
    targets.forEach((target,j) => {
      for (const branch of ['up','down']) {
        const a=bins[j][branch];
        if (a.length) console.log(`  z=${target} ${branch} y=${(a.reduce((u,v)=>u+v,0)/a.length).toFixed(5)} n=${a.length}`);
      }
    });
  }
  process.exit(0);
}

function fitJoint(selected) {
  const n = degree + 1;
  const A = Array.from({ length: n }, () => new Array(n).fill(0));
  const b = new Array(n).fill(0);
  const datasets = selected.map(row => {
    const gainDb = levelGains.get(`${row.input_gain}|${row.level}`) ?? row.gain_db + 9.172766;
    return { row, samples: readRaw(row.index), g: Math.pow(10, gainDb / 20),
      outGain: Math.pow(10, outputDb(row.output) / 20), latency: row.latency + 0.126 };
  });
  for (const d of datasets) {
    const powers = new Array(n).fill(0);
    for (let i=Math.ceil(12000+d.latency); i<d.samples.x.length; i+=2) {
      const index=i-d.latency;
      if (index<0 || index+1>=d.samples.x.length) continue;
      const lo=Math.floor(index), f=index-lo;
      const z=(d.samples.x[lo]*(1-f)+d.samples.x[lo+1]*f)*d.g;
      const target=d.samples.y[i]/d.outGain;
      powers[0]=1;
      for (let p=1;p<=degree;++p) powers[p]=powers[p-1]*z;
      for (let r=0;r<n;++r) {
        for (let c=r;c<n;++c) A[r][c]+=powers[r]*powers[c];
        b[r]+=powers[r]*target;
      }
    }
  }
  for (let r=0;r<n;++r) for (let c=0;c<r;++c) A[r][c]=A[c][r];
  const scale=A.map((row,i)=>1/Math.sqrt(Math.max(1e-30,row[i])));
  const As=Array.from({length:n},(_,r)=>Array.from({length:n},(_,c)=>A[r][c]*scale[r]*scale[c]));
  const bs=b.map((v,i)=>v*scale[i]);
  const coefficients=solve(As,bs).map((v,i)=>v*scale[i]);
  for (const d of datasets) {
    let error=0,energy=0,maxError=0;
    const {samples,g,outGain,latency}=d;
    for (let i=Math.ceil(12000+latency);i<samples.x.length;i+=2) {
      const index=i-latency;
      if (index<0||index+1>=samples.x.length) continue;
      const lo=Math.floor(index),f=index-lo;
      const z=(samples.x[lo]*(1-f)+samples.x[lo+1]*f)*g;
      const target=samples.y[i]/outGain;
      let estimate=0;
      for (let p=degree;p>=0;--p) estimate=estimate*z+coefficients[p];
      const e=target-estimate;
      error+=e*e; energy+=target*target; maxError=Math.max(maxError,Math.abs(e));
    }
    console.log(`A=${d.row.amplitude} relRms=${(100*Math.sqrt(error/energy)).toFixed(3)}% maxErr=${maxError.toFixed(4)}`);
  }
  console.log('  c=' + coefficients.map((v,i)=>`c${i}:${v.toFixed(8)}`).join(' '));
}

const selectedCases = cases.filter(r => r.input_gain === igFilter && Math.abs(r.level-levelFilter)<1e-6 && r.frequency===frequencyFilter);
if (process.argv[5] === 'joint') {
  fitJoint(selectedCases.filter(r => r.amplitude >= 0.03125 && r.amplitude <= 0.25));
  process.exit(0);
}

for (const row of selectedCases) {
  const gainDb = levelGains.get(`${row.input_gain}|${row.level}`) ?? row.gain_db + 9.172766;
  const g = Math.pow(10, gainDb / 20);
  const outGain = Math.pow(10, outputDb(row.output) / 20);
  const fit = fitPolynomial(readRaw(row.index), g, outGain, row.latency + 0.126);
  console.log(`A=${row.amplitude} thd=${(100*row.thd).toFixed(3)} relRms=${(100*fit.relativeRms).toFixed(3)}% maxErr=${fit.maxError.toFixed(4)}`);
  console.log('  c=' + fit.coefficients.map((v,i) => `c${i}:${v.toFixed(7)}`).join(' '));
}
