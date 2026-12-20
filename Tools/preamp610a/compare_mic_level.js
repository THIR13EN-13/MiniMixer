#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const ls=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});}
const ref=read(process.argv[2]),own=read(process.argv[3]);
const map=new Map(own.map(r=>[`${r.level}|${r.amplitude}|${r.frequency}`,r]));
for(const level of [...new Set(ref.map(r=>r.level))].sort((a,b)=>a-b)){
 const pairs=ref.filter(r=>r.level===level).map(r=>[r,map.get(`${r.level}|${r.amplitude}|${r.frequency}`)]).filter(x=>x[1]);
 const dg=pairs.map(([r,o])=>Math.abs(o.gain_db-r.gain_db)),dt=pairs.map(([r,o])=>Math.abs(100*(o.thd-r.thd)));
 const mae=a=>a.reduce((s,x)=>s+x,0)/Math.max(1,a.length);
 console.log('L',level.toFixed(3),'gainMAE',mae(dg).toFixed(2),'thdMAE',mae(dt).toFixed(2),'maxDG',Math.max(...dg).toFixed(2),'maxDTHD',Math.max(...dt).toFixed(1));
}
