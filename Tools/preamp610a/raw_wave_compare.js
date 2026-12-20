#!/usr/bin/env node
'use strict';
const fs=require('fs'),path=require('path');
function read(f){const ls=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(process.argv[2]),own=process.argv[3]?read(process.argv[3]):null;
const dir=path.dirname(process.argv[2]),base=path.basename(process.argv[2],'.csv');
const wanted=process.argv[4]||'1000';
for(const [i,r] of ref.entries()){
 if(r.frequency!==Number(wanted)||![.68,.75,.81].includes(r.level)||![.008,.013,.02,.04].includes(r.amplitude))continue;
 const file=path.join(dir,`${path.basename(process.argv[2])}_raw_${i}.csv`);const rows=fs.readFileSync(file,'utf8').trim().split(/\r?\n/).slice(1).map(l=>l.split(',').map(Number));
 const latency=r.latency,N=rows.length-latency;
 const xy=[];for(let n=0;n<N;n++)xy.push([rows[n][1],rows[n+latency][2]]);
 const pos=xy.filter(x=>x[0]>0).sort((a,b)=>b[1]-a[1]).slice(0,10).reduce((s,x)=>s+x[1],0)/10;
 const neg=xy.filter(x=>x[0]<0).sort((a,b)=>a[1]-b[1]).slice(0,10).reduce((s,x)=>s+x[1],0)/10;
 let text=`i${i} L${r.level} A${r.amplitude} +${pos.toFixed(5)} -${(-neg).toFixed(5)}`;
 if(own){const o=own.find(o=>o.level===r.level&&o.amplitude===r.amplitude&&o.frequency===r.frequency);const oi=own.indexOf(o);const of=path.join(dir,`${path.basename(process.argv[3])}_raw_${oi}.csv`);const orows=fs.readFileSync(of,'utf8').trim().split(/\r?\n/).slice(1).map(l=>l.split(',').map(Number));const ol=o.latency,oxy=[];for(let n=0;n<orows.length-ol;n++)oxy.push([orows[n][1],orows[n+ol][2]]);const op=oxy.filter(x=>x[0]>0).sort((a,b)=>b[1]-a[1]).slice(0,10).reduce((s,x)=>s+x[1],0)/10;const on=oxy.filter(x=>x[0]<0).sort((a,b)=>a[1]-b[1]).slice(0,10).reduce((s,x)=>s+x[1],0)/10;text+=` own+${op.toFixed(5)} own-${(-on).toFixed(5)} dG${(o.gain_db-r.gain_db).toFixed(2)} dT${(100*(o.thd-r.thd)).toFixed(1)}`;}
 console.log(text);
}
