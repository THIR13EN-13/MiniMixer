#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const ls=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const file=process.argv[2]||'measurements/preamp610a/mic/mic_reference.csv';
const rows=read(file).filter(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.frequency===1000);
const base=rows.find(r=>r.amplitude===.001),S=base.fundamental/base.input_fundamental;
const bins=new Map();
for(const r of rows.filter(r=>r.amplitude>=.009)){
 const ph=h=>{const s=h===1?r.phase_comp_deg:r['h'+h+'_phase'];return s*Math.PI/180;};
 const p1=ph(1);
 for(let i=0;i<720;i++){
  const t=i*2*Math.PI/720,x=r.amplitude*Math.sin(t);let y=r.fundamental*Math.sin(t+ph(1));
  for(let h=2;h<=10;h++)y+=(r['h'+h]||0)*Math.sin(h*t+ph(h));
  y/=S;
  const key=Math.round(Math.abs(x)/.002)*(x>=0?1:-1);
  if(!bins.has(key))bins.set(key,[]);bins.get(key).push(y);
 }
}
for(const key of [...bins.keys()].sort((a,b)=>a-b)){
 const a=bins.get(key);if(a.length<10)continue;const m=a.reduce((s,x)=>s+x,0)/a.length,sd=Math.sqrt(a.reduce((s,x)=>s+(x-m)**2,0)/a.length);
 if(Math.abs(key)>=4)console.log(`x${(key*.002).toFixed(3)} y${m.toFixed(5)} sd${sd.toFixed(5)} n${a.length}`);
}
