#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(line=>{const v=line.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(process.argv[2]||'measurements/preamp610a/saturation_measurements.csv');
const own=read(process.argv[3]||'measurements/preamp610a/own15/saturation_measurements.csv');
for(const f of [50,100,1000]){
 console.log('F',f);
 for(const a of [.1,.25,.5]){
  const parts=[];
  for(const x of ref.filter(x=>x.frequency===f&&x.input_gain===0&&[.75,.875].some(l=>Math.abs(x.level-l)<1e-6)&&x.amplitude===a)){
   const y=own.find(y=>y.frequency===f&&y.input_gain===x.input_gain&&y.level===x.level&&y.amplitude===a&&y.output===x.output);
   if(!y)continue;
   const rel=(r,h)=>20*Math.log10(Math.max(1e-12,r['h'+h]/r.fundamental));
   parts.push(`L${x.level} dG${(y.gain_db-x.gain_db).toFixed(2)} dT${(100*(y.thd-x.thd)).toFixed(1)} dH2${(rel(y,2)-rel(x,2)).toFixed(1)} dH3${(rel(y,3)-rel(x,3)).toFixed(1)} dH5${(rel(y,5)-rel(x,5)).toFixed(1)}`);
  }
  console.log(' A',a,parts.join(' | '));
 }
}
