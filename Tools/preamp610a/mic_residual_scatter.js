#!/usr/bin/env node
'use strict';
const fs=require('fs'),path=require('path');
function read(f){const ls=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});}
const refCsv='measurements/preamp610a/raw_mic_level/uad_level.csv';
const ownCsv=process.argv[2]||'measurements/preamp610a/raw_mic_level/own36_level.csv';
const L=Number(process.argv[3]||.75),f=1000,G=Math.pow(10,-6.883737/20);
const ref=read(refCsv),own=read(ownCsv);
const bins=new Map();
for(const [i,r] of ref.entries()){
 if(r.frequency!==f||r.level!==L||r.amplitude<.008)continue;
 const oi=own.findIndex(o=>o.level===L&&o.amplitude===r.amplitude&&o.frequency===f);if(oi<0)continue;
 const o=own[oi];
 const rf=path.join(path.dirname(refCsv),`${path.basename(refCsv)}_raw_${i}.csv`);
 const of=path.join(path.dirname(ownCsv),`${path.basename(ownCsv)}_raw_${oi}.csv`);
 const rr=fs.readFileSync(rf,'utf8').trim().split(/\r?\n/).slice(1).map(l=>l.split(',').map(Number));
 const oo=fs.readFileSync(of,'utf8').trim().split(/\r?\n/).slice(1).map(l=>l.split(',').map(Number));
 for(let n=0;n<rr.length-r.latency;n++){
  const y=oo[n+o.latency][2]/G,d=rr[n+r.latency][2]/G-y;
  const key=Math.round(y/.005);if(!bins.has(key))bins.set(key,[]);bins.get(key).push(d);
 }
}
for(const k of [...bins.keys()].sort((a,b)=>a-b)){
 const a=bins.get(k);if(a.length<30)continue;const m=a.reduce((s,x)=>s+x,0)/a.length,sd=Math.sqrt(a.reduce((s,x)=>s+(x-m)**2,0)/a.length);
 console.log(`y${(k*.005).toFixed(3)} d${m>=0?'+':''}${m.toFixed(5)} sd${sd.toFixed(5)} n${a.length}`);
}
