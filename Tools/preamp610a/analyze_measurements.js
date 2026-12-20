#!/usr/bin/env node
// Dependency-free CSV analysis for Preamp610A reference and implementation measurements.
'use strict';

const fs = require('fs');
const path = require('path');

function parseCsvLine(line) {
  const fields = [];
  let value = '';
  let quoted = false;
  for (let i = 0; i < line.length; ++i) {
    const c = line[i];
    if (quoted) {
      if (c === '"' && line[i + 1] === '"') { value += '"'; ++i; }
      else if (c === '"') quoted = false;
      else value += c;
    } else if (c === '"') quoted = true;
    else if (c === ',') { fields.push(value); value = ''; }
    else value += c;
  }
  fields.push(value);
  return fields;
}

function readCsv(file) {
  if (!fs.existsSync(file)) return [];
  const lines = fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, '').split(/\r?\n/).filter(Boolean);
  if (lines.length < 2) return [];
  const header = parseCsvLine(lines[0]);
  return lines.slice(1).map(line => {
    const values = parseCsvLine(line);
    const row = {};
    header.forEach((name, i) => { row[name] = values[i] ?? ''; });
    return row;
  });
}

function loadDirectory(directory) {
  const rows = [];
  for (const name of ['measurements.csv', 'reference_measurements.csv', 'dense_measurements.csv',
    'extra_measurements.csv', 'own_measurements.csv', 'saturation_measurements.csv',
    'hf_reference_48.csv', 'hf_own_48.csv', 'interpolation_reference.csv']) {
    for (const row of readCsv(path.join(directory, name))) {
      for (const key of Object.keys(row)) {
        if (!['group'].includes(key) && row[key] !== '') row[key] = Number(row[key]);
      }
      row.source = name;
      rows.push(row);
    }
  }
  return rows;
}

function db(value) { return 20 * Math.log10(Math.max(1e-12, Number(value) || 0)); }
function fixed(value, digits = 3) { return Number.isFinite(value) ? value.toFixed(digits) : 'n/a'; }
function nearest(rows, predicate) { return rows.filter(predicate); }

function summary(rows) {
  console.log(`rows=${rows.length}`);
  const groups = new Map();
  for (const row of rows) groups.set(row.group, (groups.get(row.group) || 0) + 1);
  console.log('groups:', [...groups.entries()].map(([k, v]) => `${k}=${v}`).join(' '));

  console.log('\nLevel gain at amplitude=0.001, Output=0.5:');
  for (const inputGain of [0, 1]) {
    console.log(`Input Gain normalized ${inputGain}`);
    const selected = rows.filter(r => r.group === 'dense' && r.input_gain === inputGain
      && r.amplitude === 0.001 && Math.abs(r.output - 0.5) < 1e-6)
      .sort((a, b) => a.level - b.level);
    for (const r of selected)
      console.log(`  L=${r.level.toFixed(5)} gain=${fixed(r.gain_db)} h2rel=${fixed(db(r.h2 / r.fundamental), 1)} h3rel=${fixed(db(r.h3 / r.fundamental), 1)}`);
  }

  console.log('\nOutput at Level=default, Input=LO, amplitude=0.01:');
  for (const r of rows.filter(r => r.group === 'output_dense' && Math.abs(r.level - 0.380584716797) < 1e-6)
    .sort((a, b) => a.output - b.output)) {
    console.log(`  O=${r.output.toFixed(5)} gain=${fixed(r.gain_db)} peak=${fixed(r.peak, 6)} phase=${fixed(r.phase_comp_deg, 2)}`);
  }

  console.log('\nEQ frequency gain:');
  for (const r of rows.filter(r => r.group === 'eq_frequency' && r.frequency === 1000)
    .sort((a, b) => a.low_eq - b.low_eq || a.hi_eq - b.hi_eq))
    console.log(`  LF=${r.low_eq.toFixed(3)} HF=${r.hi_eq.toFixed(3)} f=${r.frequency} gain=${fixed(r.gain_db)}`);
}

function calibration(rows) {
  for (const inputGain of [0, 1]) {
    const selected = rows.filter(r => r.group === 'dense' && r.input_gain === inputGain
      && r.amplitude === 0.001 && r.valid === 1).sort((a, b) => a.level - b.level);
    const unique = [];
    for (const r of selected) if (!unique.length || Math.abs(r.level - unique[unique.length - 1].level) > 1e-7) unique.push(r);
    console.log(`\n// inputGain=${inputGain}; ${unique.length} points`);
    console.log('static constexpr LevelPoint levelPoints' + (inputGain === 0 ? 'Lo' : 'Hi') + '[] = {');
    for (const r of unique) console.log(`    { ${r.level.toFixed(9)}, ${r.gain_db.toFixed(6)} },`);
    console.log('};');
  }
  console.log('\n// Output relative to normalized 0.5; dry/bypass region is reported separately.');
  const selected = rows.filter(r => r.group === 'output_dense'
    && Math.abs(r.level - 0.380584716797) < 1e-6 && r.valid === 1).sort((a, b) => a.output - b.output);
  const base = selected.find(r => Math.abs(r.output - 0.5) < 1e-7);
  if (base) {
    console.log('static constexpr OutputPoint outputPoints[] = {');
    for (const r of selected) console.log(`    { ${r.output.toFixed(9)}, ${(r.gain_db - base.gain_db).toFixed(6)} }, // total ${r.gain_db.toFixed(4)} dB`);
    console.log('};');
  }
}

function caseKey(r) {
  return [r.group, r.input_select, r.input_gain, r.polarity, r.low_eq, r.hi_eq,
    r.level, r.output, r.pad ?? 0, r.power ?? 1, r.bypass ?? 0, r.amplitude, r.frequency]
    .map(x => Number(x).toFixed(8)).join('|');
}

function compare(referenceDir, ownDir) {
  const ref = loadDirectory(referenceDir);
  const own = loadDirectory(ownDir);
  const ownMap = new Map(own.map(r => [caseKey(r), r]));
  const pairs = [];
  for (const r of ref) {
    const o = ownMap.get(caseKey(r));
    if (o) pairs.push([r, o]);
  }
  console.log(`matched_pairs=${pairs.length}`);
  if (!pairs.length) return;
  const gainErrors = [];
  const harmonicErrors = [];
  const byGroup = new Map();
  for (const [r, o] of pairs) {
    const gainError = o.gain_db - r.gain_db;
    gainErrors.push(Math.abs(gainError));
    let harmonicCount = 0;
    for (let h = 2; h <= 6; ++h) {
      const refLevel = db(r['h' + h] / r.fundamental);
      const ownLevel = db(o['h' + h] / o.fundamental);
      if (refLevel > -80) {
        harmonicErrors.push(Math.abs(ownLevel - refLevel));
        ++harmonicCount;
      }
    }
    if (!byGroup.has(r.group)) byGroup.set(r.group, { count: 0, gain: [], harmonic: [] });
    const g = byGroup.get(r.group);
    ++g.count; g.gain.push(Math.abs(gainError));
    if (harmonicCount) g.harmonic.push(...Array.from({ length: harmonicCount }, () => 0));
    console.log(`${r.group} f=${r.frequency} in=${r.input_gain} L=${r.level.toFixed(4)} A=${r.amplitude} `
      + `dGain=${fixed(gainError, 3)} refTHD=${fixed(100 * r.thd, 4)} ownTHD=${fixed(100 * o.thd, 4)}`);
  }
  const percentile = (values, p) => {
    if (!values.length) return NaN;
    const sorted = [...values].sort((a, b) => a - b);
    return sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * p))];
  };
  console.log(`gain_abs median=${fixed(percentile(gainErrors, .5))} p95=${fixed(percentile(gainErrors, .95))} max=${fixed(Math.max(...gainErrors))}`);
  if (harmonicErrors.length)
    console.log(`harmonic_abs median=${fixed(percentile(harmonicErrors, .5), 2)} p95=${fixed(percentile(harmonicErrors, .95), 2)} max=${fixed(Math.max(...harmonicErrors), 2)} count=${harmonicErrors.length}`);
}

function calibrationHeader(rows, outputFile) {
  const lines = [];
  lines.push('#pragma once');
  lines.push('// Generated by Tools/preamp610a/analyze_measurements.js from local UAD black-box measurements.');
  lines.push('// Do not edit by hand. Values describe behavior only; no vendor code is contained.');
  lines.push('');
  lines.push('#include <cstddef>');
  lines.push('');
  lines.push('namespace minimixer { namespace preamp610a {');
  lines.push('');
  lines.push('struct LevelPoint { double position; double gainDb; };');
  for (const inputGain of [0, 1]) {
    const selected = rows.filter(r => (r.group === 'dense' || r.group === 'core')
      && r.input_gain === inputGain && Math.abs(r.amplitude - 0.001) < 1e-9
      && Math.abs(r.output - 0.5) < 1e-9 && r.valid === 1);
    const byLevel = new Map();
    for (const r of selected) {
      const key = r.level.toFixed(6);
      if (!byLevel.has(key)) byLevel.set(key, []);
      byLevel.get(key).push(r.gain_db);
    }
    const points = [...byLevel.entries()].map(([level, values]) => ({
      level: Number(level),
      gain: values.reduce((a,b) => a+b, 0) / values.length
    })).sort((a,b) => a.level - b.level);
    const name = inputGain === 0 ? 'levelLo' : 'levelHi';
    lines.push(`inline constexpr LevelPoint ${name}[] = {`);
    for (const r of points) lines.push(`    { ${r.level.toFixed(9)}, ${r.gain.toFixed(6)} },`);
    lines.push('};');
    lines.push('');
  }
  lines.push('struct OutputPoint { double position; double gainDb; };');
  const outputRows = rows.filter(r => (r.group === 'output' || r.group === 'output_dense')
    && Math.abs(r.level - 0.380584716797) < 1e-6 && r.valid === 1
    && r.output > 0.04001 && r.frequency === 1000);
  const byPosition = new Map();
  const fineRows = outputRows.filter(r => r.source === 'interpolation_reference.csv');
  const preferredRows = fineRows.length >= 20 ? fineRows : outputRows;
  for (const r of preferredRows) {
    if (!byPosition.has(r.output)) byPosition.set(r.output, []);
    byPosition.get(r.output).push(r);
  }
  const baseRows = byPosition.get(0.5) || [];
  const baseGain = baseRows.reduce((sum, r) => sum + r.gain_db, 0) / Math.max(1, baseRows.length);
  lines.push('inline constexpr OutputPoint outputGain[] = {');
  for (const position of [...byPosition.keys()].sort((a, b) => a - b)) {
    const group = byPosition.get(position);
    const total = group.reduce((sum, r) => sum + r.gain_db, 0) / group.length;
    lines.push(`    { ${position.toFixed(9)}, ${(total - baseGain).toFixed(6)} },`);
  }
  lines.push('};');
  lines.push('inline constexpr double outputDryThreshold = 0.04;');
  lines.push('');
  lines.push('struct ColorPoint { double position; double b2; double b3; };');
  for (const inputGain of [0, 1]) {
    const levels = [...new Set(rows.filter(r => r.group === 'core' && r.input_gain === inputGain)
      .map(r => Number(r.level.toFixed(6))))].sort((a, b) => a - b);
    const points = [];
    for (const level of levels) {
      const candidates = rows.filter(r => r.group === 'core' && r.input_gain === inputGain
        && Math.abs(Number(r.level.toFixed(6)) - level) < 1e-6 && r.valid === 1
        && r.peak < 0.65 && r.thd < 0.03 && r.fundamental > 1e-5);
      let b2 = null, b3 = null;
      const byOutput = [...candidates].sort((a, b) => b.fundamental - a.fundamental);
      const reliable2 = byOutput.find(r => 20 * Math.log10(Math.max(1e-12, r.h2 / r.fundamental)) > -85);
      if (reliable2) {
        const y = reliable2.fundamental;
        b2 = 2 * reliable2.h2 / (y * y);
      }
      const reliable3 = byOutput.find(r => 20 * Math.log10(Math.max(1e-12, r.h3 / r.fundamental)) > -90);
      if (reliable3) {
        const y = reliable3.fundamental;
        b3 = 4 * reliable3.h3 / (y * y * y);
      }
      points.push({ level, b2, b3 });
    }
    for (let i = 0; i < points.length; ++i) {
      if (points[i].b2 === null || points[i].b3 === null) {
        const nearest = [...points].filter(p => p.b2 !== null)
          .sort((a, b) => Math.abs(a.level - points[i].level) - Math.abs(b.level - points[i].level))[0];
        points[i].b2 = nearest ? nearest.b2 : 0.012;
        const nearest3 = [...points].filter(p => p.b3 !== null)
          .sort((a, b) => Math.abs(a.level - points[i].level) - Math.abs(b.level - points[i].level))[0];
        points[i].b3 = nearest3 ? nearest3.b3 : 0.015;
      }
    }
    const name = inputGain === 0 ? 'colorLo' : 'colorHi';
    lines.push(`inline constexpr ColorPoint ${name}[] = {`);
    for (const p of points) lines.push(`    { ${p.level.toFixed(6)}, ${p.b2.toFixed(8)}, ${p.b3.toFixed(8)} },`);
    lines.push('};');
    lines.push('');
  }
  const eqFits = fitEq(rows, false);
  lines.push('struct EqPoint { double frequency; double gainDb; };');
  lines.push('inline constexpr EqPoint eqLowPoints[3] = {');
  lines.push(`    { ${(eqFits.lowMinus?.fc || 320).toFixed(3)}, ${(eqFits.lowMinus?.g || -5.484).toFixed(4)} },`);
  lines.push('    { 180.0, 0.0 },');
  lines.push(`    { ${(eqFits.lowPlus?.fc || 132).toFixed(3)}, ${(eqFits.lowPlus?.g || 6.246).toFixed(4)} },`);
  lines.push('};');
  lines.push('inline constexpr EqPoint eqHighPoints[4] = {');
  lines.push(`    { ${(eqFits.highMinus?.fc || 4471.5).toFixed(3)}, ${(eqFits.highMinus?.g || -7).toFixed(4)} },`);
  lines.push('    { 4500.0, 0.0 },');
  lines.push(`    { ${(eqFits.highThree?.fc || 4894.5).toFixed(3)}, ${(eqFits.highThree?.g || 4.26).toFixed(4)} },`);
  lines.push(`    { ${(eqFits.highPlus?.fc || 2844).toFixed(3)}, ${(eqFits.highPlus?.g || 5.924).toFixed(4)} },`);
  lines.push('};');
  lines.push('');
  lines.push('} } // namespace minimixer::preamp610a');
  lines.push('');
  fs.mkdirSync(path.dirname(outputFile), { recursive: true });
  fs.writeFileSync(outputFile, lines.join('\n'));
  console.log(`wrote ${outputFile} (${lines.length} lines)`);
}

function eqData(rows) {
  const base = new Map(rows.filter(r => r.group === 'frequency' && r.input_gain === 0
    && Math.abs(r.level - 0.380584716797) < 1e-6)
    .map(r => [r.frequency, r.gain_db]));
  const result = new Map();
  for (const r of rows.filter(r => r.group === 'eq_frequency')) {
    const key = `${r.low_eq.toFixed(3)}|${r.hi_eq.toFixed(3)}`;
    if (!result.has(key)) result.set(key, []);
    result.get(key).push({ f: r.frequency, db: r.gain_db - base.get(r.frequency) });
  }
  return result;
}

function fitEq(rows, verbose = true) {
  const data = eqData(rows);
  const fitted = {};
  const fs = 48000;
  const complex = (re, im = 0) => ({ re, im });
  const mul = (a,b) => complex(a.re*b.re-a.im*b.im, a.re*b.im+a.im*b.re);
  const div = (a,b) => { const d=b.re*b.re+b.im*b.im; return complex((a.re*b.re+a.im*b.im)/d,(a.im*b.re-a.re*b.im)/d); };
  function lowPass(f, fc) {
    const k = Math.tan(Math.PI*fc/fs), a=(1-k)/(1+k), w=2*Math.PI*f/fs;
    const z=complex(Math.cos(w),-Math.sin(w));
    return div(mul(complex((1-a)/2), {re:1+z.re,im:z.im}),
      {re:1-a*z.re,im:-a*z.im});
  }
  function responseDb(f, fc, gainDb, low) {
    const lp=lowPass(f,fc), g=Math.pow(10,gainDb/20);
    const band=low?lp:complex(1-lp.re,-lp.im);
    const h=complex(1+(g-1)*band.re,(g-1)*band.im);
    return 10*Math.log10(Math.max(1e-20,h.re*h.re+h.im*h.im));
  }
  const definitions = [
    ['lowMinus','0.000|0.333',true,60,500,-9,-2],
    ['lowPlus','1.000|0.333',true,60,500,2,9],
    ['highMinus','0.500|0.000',false,800,12000,-10,-3],
    ['highThree','0.500|0.667',false,800,12000,0.5,5],
    ['highPlus','0.500|1.000',false,800,12000,3,9],
  ];
  for (const [name,key,low,fMin,fMax,gMin,gMax] of definitions) {
    const points=data.get(key);
    if (!points) { console.log(`${name}: missing`); continue; }
    let best={error:Infinity};
    for (let fc=fMin;fc<=fMax;fc+=10)
      for (let g=gMin;g<=gMax;g+=.05) {
        let error=0;
        for (const p of points) { const e=responseDb(p.f,fc,g,low)-p.db; error+=e*e; }
        if (error<best.error) best={error,fc,g};
      }
    for (let fc=best.fc-10;fc<=best.fc+10;fc+=.5)
      for (let g=best.g-.05;g<=best.g+.05;g+=.002) {
        let error=0,max=0;
        for (const p of points) { const e=responseDb(p.f,fc,g,low)-p.db; error+=e*e; max=Math.max(max,Math.abs(e)); }
        if (error<best.error) best={error,fc,g,max};
      }
    fitted[name] = best;
    if (verbose) {
      console.log(`${name}: fc=${best.fc.toFixed(1)} gain=${best.g.toFixed(3)} rmse=${Math.sqrt(best.error/points.length).toFixed(3)} max=${best.max.toFixed(3)}`);
      console.log('  residual:',points.map(p=>`${p.f}:${(responseDb(p.f,best.fc,best.g,low)-p.db).toFixed(2)}`).join(' '));
    }
  }
  return fitted;
}

const [command = 'summary', ...args] = process.argv.slice(2);
if (command === 'summary') summary(loadDirectory(args[0] || 'measurements/preamp610a'));
else if (command === 'calibration') calibration(loadDirectory(args[0] || 'measurements/preamp610a'));
else if (command === 'header') calibrationHeader(loadDirectory(args[0] || 'measurements/preamp610a'),
  args[1] || 'Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h');
else if (command === 'eq') fitEq(loadDirectory(args[0] || 'measurements/preamp610a'));
else if (command === 'compare') compare(args[0] || 'measurements/preamp610a', args[1] || 'measurements/preamp610a/own');
else {
  console.error('usage: analyze_measurements.js summary|calibration [dir] | compare <reference-dir> <own-dir>');
  process.exit(1);
}
