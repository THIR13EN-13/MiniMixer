#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const lines=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const a=read('measurements/preamp610a/saturation_measurements.csv'),b=read('measurements/preamp610a/repeat_check/uad_low_repeat.csv');
const rows=[];
for(const r of a.filter(r=>r.frequency===50&&r.input_gain===0)){
 const o=b.find(o=>o.frequency===50&&o.input_gain===0&&o.level===r.level&&o.amplitude===r.amplitude);if(!o)continue;
 for(let h=4;h<=10;h++){
  const x=20*Math.log10(Math.max(1e-12,r['h'+h]/r.fundamental)),y=20*Math.log10(Math.max(1e-12,o['h'+h]/o.fundamental));
  if(x>-55&&y>-55)rows.push({h,delta:Math.abs(x-y),level:r.level,a:r.amplitude,x,y});
 }
}
for(let h=4;h<=10;h++){const rr=rows.filter(r=>r.h===h);console.log('H'+h,'n',rr.length,'repeatMax',rr.length?Math.max(...rr.map(r=>r.delta)).toFixed(2):'-','cases',rr.map(r=>`L${r.level}A${r.a}:${r.x.toFixed(0)}`).join(' '));}
