#!/usr/bin/env node
'use strict';
const fs=require('fs'),path=require('path');
const dir='measurements/preamp610a';
const lines=fs.readFileSync(path.join(dir,'saturation_measurements.csv'),'utf8').trim().split(/\r?\n/),h=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});
function raw(i){const ls=fs.readFileSync(path.join(dir,`saturation_raw_${i}.csv`),'utf8').trim().split(/\r?\n/);return ls.slice(1).map(l=>{const v=l.split(',');return {x:+v[1],y:+v[2]};});}
for(const [i,r] of rows.entries()){
 if(![50,100,1000].includes(r.frequency)||r.input_gain!==0||![.75,.875].includes(r.level)||![.25,.5].includes(r.amplitude))continue;
 const w=raw(i),period=Math.round(r.sample_rate/r.frequency),start=w.length-period*8;
 // Downsample by phase bins and compare rising/falling output at the same measured input.
 const bins=180,up=Array.from({length:bins},()=>[]),down=Array.from({length:bins},()=>[]);
 for(let n=start;n<w.length;n++){
  const k=n-start,phase=(k%period)/period;
  // Sinusoidal source starts at zero; derivative sign follows cosine before latency alignment.
  const idx=Math.min(bins-1,Math.floor(phase*bins));
  (phase<.5?up:down)[idx].push(w[n].y);
 }
 const U=up.map(a=>a.reduce((s,x)=>s+x,0)/Math.max(1,a.length));
 const D=down.map(a=>a.reduce((s,x)=>s+x,0)/Math.max(1,a.length));
 let area=0,norm=0,maxGap=0;
 for(let b=0;b<bins;b++){
  // Reverse falling phase so equal sine phase positions are compared approximately.
  const j=(bins-1-b)%bins;
  const gap=U[b]-D[j];area+=gap*gap;norm+=U[b]*U[b]+D[j]*D[j];maxGap=Math.max(maxGap,Math.abs(gap));
 }
 console.log(`i${i} f${r.frequency} L${r.level} A${r.amplitude} latency${r.latency} loopRMS=${Math.sqrt(area/Math.max(1,norm)).toFixed(4)} maxGap=${maxGap.toFixed(4)} fund=${r.fundamental.toFixed(4)} thd=${(100*r.thd).toFixed(1)}`);
}
