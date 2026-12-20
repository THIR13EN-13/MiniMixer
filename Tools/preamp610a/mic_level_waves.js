#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const ls=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const file=process.argv[2]||'measurements/preamp610a/mic/mic_level_reference.csv';
const rows=read(file);
for(const L of [.68,.75,.81,.875])for(const a of [.005,.008,.01,.013,.02,.04]){
 const r=rows.find(r=>r.frequency===1000&&r.level===L&&Math.abs(r.amplitude-a)<1e-9);if(!r)continue;
 const phase=h=>{const s=h===1?r.phase_comp_deg:r['h'+h+'_phase'];return s*Math.PI/180;};
 const s=[];for(let i=0;i<48;i++){const t=i*2*Math.PI/48;let y=r.fundamental*Math.sin(t+phase(1));for(let h=2;h<=10;h++)y+=(r['h'+h]||0)*Math.sin(h*t+phase(h));s.push(y);}
 const pos=Math.max(...s),neg=Math.min(...s);
 console.log(`L${L} A${a} fund ${r.fundamental.toFixed(4)} +${pos.toFixed(4)} -${(-neg).toFixed(4)} THD${(100*r.thd).toFixed(1)}`);
}
