#!/usr/bin/env node
'use strict';
const fs=require('fs');
const dir='measurements/preamp610a/lowfreq';
const csv=fs.readFileSync(dir+'/lowfreq_reference.csv','utf8').trim().split(/\r?\n/);
const h=csv[0].split(',');
const rows=csv.slice(1).map((line,i)=>{const v=line.split(','),r={i};h.forEach((k,j)=>r[k]=Number(v[j]));return r;});
function raw(i){const lines=fs.readFileSync(`${dir}/lowfreq_reference.csv_raw_${i}.csv`,'utf8').trim().split(/\r?\n/);return lines.slice(1).map(l=>l.split(',').slice(1).map(Number));}
for(const index of [14,16,18,17,19]){
 const r=rows[index],w=raw(index),N=w.length;
 console.log(`\nCASE ${index} f=${r.frequency} A=${r.amplitude} gain=${r.gain_db.toFixed(3)} N=${N}`);
 // The measured window is an integer number of cycles. Compare same input
 // voltage on rising and falling halves after removing the reported latency.
 const perCycle=Math.round(48000/r.frequency);
 const cycles=Math.floor(N/perCycle);
 const latency=86;
 const bins=new Map();
 for(let n=latency+1;n<N;n++){
   const x=w[n-latency][0],y=w[n][1];
   const rising=x>w[n-latency-1][0];
   const key=Math.round(x*500);
   if(!bins.has(key))bins.set(key,{up:[],down:[]});
   bins.get(key)[rising?'up':'down'].push(y);
 }
 const diffs=[];
 for(const [x,v] of bins){if(v.up.length&&v.down.length){const up=v.up.reduce((a,b)=>a+b,0)/v.up.length,down=v.down.reduce((a,b)=>a+b,0)/v.down.length;diffs.push({x:x/500,d:up-down});}}
 diffs.sort((a,b)=>Math.abs(b.d)-Math.abs(a.d));
 console.log('largest rising/falling differences',diffs.slice(0,6).map(x=>`x=${x.x.toFixed(3)} d=${x.d.toFixed(4)}`).join(' | '));
 for(const target of [-.2,-.1,0,.1,.2]){
   const near=diffs.filter(x=>Math.abs(x.x-target)<.015).sort((a,b)=>Math.abs(a.x-target)-Math.abs(b.x-target))[0];
   if(near)console.log(`near ${target}:`,near);
 }
 // Average one cycle and print transfer points.
 const cycle=Array.from({length:perCycle},()=>({x:0,y:0,n:0}));
 for(let n=0;n<perCycle*cycles;n++){const p=n%perCycle;cycle[p].x+=w[n][0];cycle[p].y+=w[n][1];cycle[p].n++;}
 for(const p of [0,.125,.25,.375,.5,.625,.75,.875]){const s=cycle[Math.floor(p*perCycle)];console.log(`phase ${p}: x=${(s.x/s.n).toFixed(4)} y=${(s.y/s.n).toFixed(4)}`);}
}
