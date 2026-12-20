#!/usr/bin/env node
'use strict';
const fs=require('fs');
const path=require('path');
const referenceFile=process.argv[2]||'measurements/preamp610a/saturation_measurements.csv';
const ownFiles=process.argv.slice(3);
const frequency=Number(process.env.FREQ||1000);
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/);const h=lines[0].split(',');return lines.slice(1).map(line=>{const v=line.split(',');const r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(referenceFile);
for(const file of ownFiles){
  const own=read(file);
  const rows=[];
  for(const r of ref){
    if(r.frequency!==frequency)continue;
    const o=own.find(x=>x.frequency===r.frequency&&x.input_gain===r.input_gain&&x.level===r.level&&x.amplitude===r.amplitude&&x.output===r.output);
    if(!o)continue;
    let harmonicError=0,count=0;
    for(let h=2;h<=6;++h){
      const a=20*Math.log10(Math.max(1e-12,r['h'+h]/r.fundamental));
      const b=20*Math.log10(Math.max(1e-12,o['h'+h]/o.fundamental));
      if(a>-70){harmonicError+=Math.abs(a-b);++count;}
    }
    rows.push({ig:r.input_gain,level:r.level,a:r.amplitude,dg:o.gain_db-r.gain_db,
      dt:100*(o.thd-r.thd),h:count?harmonicError/count:0,
      h2:20*Math.log10(Math.max(1e-12,o.h2/o.fundamental))-20*Math.log10(Math.max(1e-12,r.h2/r.fundamental)),
      h3:20*Math.log10(Math.max(1e-12,o.h3/o.fundamental))-20*Math.log10(Math.max(1e-12,r.h3/r.fundamental))});
  }
  const high=rows.filter(r=>r.a>=.25);
  const low=rows.filter(r=>r.a<=.1);
  const mae=a=>a.length?a.reduce((s,r)=>s+Math.abs(r.dg),0)/a.length:NaN;
  const hmae=a=>a.length?a.reduce((s,r)=>s+r.h,0)/a.length:NaN;
  console.log(`\n${file}`);
  console.log(`all gainMAE=${mae(rows).toFixed(3)} highGainMAE=${mae(high).toFixed(3)} lowGainMAE=${mae(low).toFixed(3)} highHarmonicMAE=${hmae(high).toFixed(2)}dB lowHarmonicMAE=${hmae(low).toFixed(2)}dB`);
  for(const r of high) console.log(`  ig=${r.ig} L=${r.level} A=${r.a} dG=${r.dg.toFixed(2)} dTHD=${r.dt.toFixed(2)} dH2=${r.h2.toFixed(1)} dH3=${r.h3.toFixed(1)}`);
}
