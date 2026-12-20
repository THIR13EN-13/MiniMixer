#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const lines=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(process.argv[2]||'measurements/preamp610a/saturation_measurements.csv');
const own=read(process.argv[3]||'measurements/preamp610a/own31/saturation_own.csv');
const f=Number(process.argv[4]||50);
for(const ig of [0,1])for(const L of [.625,.75,.875,1])for(const a of [.1,.25,.5]){
 const r=ref.find(x=>x.frequency===f&&x.input_gain===ig&&x.level===L&&x.amplitude===a&&x.output===.125);
 const o=own.find(x=>x.frequency===f&&x.input_gain===ig&&x.level===L&&x.amplitude===a&&x.output===.125);
 if(!r||!o)continue;
 let text=`ig${ig} L${L} A${a} dG${(o.gain_db-r.gain_db).toFixed(2)} dT${(100*(o.thd-r.thd)).toFixed(1)}`;
 for(let h=2;h<=10;h++){
  const rd=20*Math.log10(Math.max(1e-9,r['h'+h]/r.fundamental)),od=20*Math.log10(Math.max(1e-9,o['h'+h]/o.fundamental));
  if(rd>-65||od>-65)text+=` H${h}:${rd.toFixed(0)}/${od.toFixed(0)}`;
 }
 console.log(text);
}
