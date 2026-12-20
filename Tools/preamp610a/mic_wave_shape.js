#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const lines=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const file=process.argv[2]||'measurements/preamp610a/mic/mic_reference.csv';
const rows=read(file);
const base=rows.find(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.frequency===1000&&r.amplitude===.001);
const scale=base.fundamental/base.input_fundamental;
console.log('scale',scale);
for(const a of [.01,.02,.04,.08,.16,.32]){
 const r=rows.find(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.frequency===1000&&Math.abs(r.amplitude-a)<1e-8);
 if(!r)continue;
 const phase=h=>{const stored=h===1?r.phase_comp_deg:r['h'+h+'_phase'];return stored*Math.PI/180;};
 const p1=phase(1),samples=[];
 for(let i=0;i<24;i++){const t=i*2*Math.PI/24;let y=r.fundamental*Math.sin(t+phase(1));for(let h=2;h<=10;h++)y+=(r['h'+h]||0)*Math.sin(h*t+phase(h));samples.push(y/scale);}
 const pos=Math.max(...samples),neg=Math.min(...samples);
 const at=i=>samples[i].toFixed(4);
 console.log(`A${a} fundIn${(r.fundamental/scale).toFixed(4)} +${pos.toFixed(4)} ${at(3)} ${at(4)} ${at(5)} -${(-neg).toFixed(4)} ${at(15)} ${at(16)} ${at(17)}`);
}
