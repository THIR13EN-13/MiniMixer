#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const lines=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/mic/mic_level_reference.csv');
const own=read(process.argv[2]||'measurements/preamp610a/own31/mic_level_own.csv');
for(const f of [50,1000]){
 console.log('FREQ',f);
 for(const L of [.25,.46,.625,.68,.75,.81,.875]){
  const pp=ref.filter(r=>r.frequency===f&&r.level===L).map(r=>[r,own.find(o=>o.frequency===f&&o.level===L&&o.amplitude===r.amplitude)]).filter(([r,o])=>o);
  const high=pp.filter(([r])=>r.amplitude>=.013);
  const mae=a=>a.reduce((s,[r,o])=>s+Math.abs(o.gain_db-r.gain_db),0)/Math.max(1,a.length);
  const thd=a=>a.reduce((s,[r,o])=>s+Math.abs(100*(o.thd-r.thd)),0)/Math.max(1,a.length);
  console.log(`L${L} allG${mae(pp).toFixed(2)} highG${mae(high).toFixed(2)} highT${thd(high).toFixed(1)}`);
  if(f===1000&&[.68,.75,.81].includes(L))for(const [r,o] of pp)console.log(` A${r.amplitude} dG${(o.gain_db-r.gain_db).toFixed(2)} dT${(100*(o.thd-r.thd)).toFixed(1)} refT${(100*r.thd).toFixed(1)} ownT${(100*o.thd).toFixed(1)}`);
 }
}
