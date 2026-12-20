#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const lines=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(process.argv[2]),own=read(process.argv[3]);
const filterSelect=process.argv[4]==null?null:Number(process.argv[4]);
const keys=['input_select','input_pad','input_gain','low_eq','hi_eq','level','output','amplitude','frequency'];
const map=new Map(own.map(r=>[keys.map(k=>r[k]).join('|'),r]));
const pairs=[];
for(const r of ref){if(filterSelect!==null&&r.input_select!==filterSelect)continue;const o=map.get(keys.map(k=>r[k]).join('|'));if(o)pairs.push([r,o]);}
function stats(values){values.sort((a,b)=>a-b);return{n:values.length,mae:+(values.reduce((s,x)=>s+x,0)/values.length).toFixed(3),median:+values[Math.floor(values.length*.5)].toFixed(3),p95:+values[Math.floor(values.length*.95)].toFixed(3),max:+values.at(-1).toFixed(3)};}
const dg=pairs.map(([r,o])=>Math.abs(o.gain_db-r.gain_db)),dt=pairs.map(([r,o])=>Math.abs(100*(o.thd-r.thd)));
console.log('matched',pairs.length,'gain',stats(dg),'thdPP',stats(dt));
for(const select of [...new Set(pairs.map(([r])=>r.input_select))])for(const pad of [0,1])for(const a of [.001,.003,.01,.02,.04,.08,.16,.32]){
 const pp=pairs.filter(([r])=>r.input_select===select&&r.input_pad===pad&&Math.abs(r.amplitude-a)<1e-9&&r.frequency===1000);
 if(!pp.length)continue;
 console.log(`sel${select} pad${pad} A${a} dG ${(pp.reduce((s,[r,o])=>s+o.gain_db-r.gain_db,0)/pp.length).toFixed(2)} refTHD ${(100*pp.reduce((s,[r])=>s+r.thd,0)/pp.length).toFixed(2)} ownTHD ${(100*pp.reduce((s,[,o])=>s+o.thd,0)/pp.length).toFixed(2)}`);
}
