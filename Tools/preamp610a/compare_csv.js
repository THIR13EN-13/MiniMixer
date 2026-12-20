#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(file){const lines=fs.readFileSync(file,'utf8').trim().replace(/^﻿/,'').split(/\r?\n/).filter(Boolean);const h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const refFile=process.argv[2],ownFile=process.argv[3];
if(!refFile||!ownFile){console.error('usage: compare_csv.js reference.csv own.csv [group]');process.exit(2);}
const group=process.argv[4];
const ref=read(refFile),own=read(ownFile);
const key=r=>[r.group,r.input_select,r.input_pad||0,r.input_gain,r.polarity,r.low_eq,r.hi_eq,r.level,r.output,r.amplitude,r.frequency,r.sample_rate].map(x=>Number(x).toFixed(8)).join('|');
const map=new Map(own.map(r=>[key(r),r]));
const pairs=[];for(const r of ref){if(group&&r.group!==group)continue;const o=map.get(key(r));if(o&&r.valid&&o.valid)pairs.push([r,o]);}
function quant(values,p){if(!values.length)return NaN;const a=[...values].sort((x,y)=>x-y);return a[Math.min(a.length-1,Math.floor(a.length*p))];}
function stats(values){return {n:values.length,median:+quant(values,.5).toFixed(3),p95:+quant(values,.95).toFixed(3),max:+Math.max(...values).toFixed(3),mae:+(values.reduce((a,b)=>a+b,0)/Math.max(1,values.length)).toFixed(3)};}
const gains=[],harmonics=[],thd=[];const byGroup={};const byAmplitude={};const byFrequency={};const byInput={};
for(const [r,o] of pairs){
  const dg=Math.abs(o.gain_db-r.gain_db);gains.push(dg);thd.push(Math.abs(100*o.thd-100*r.thd));
  const g=r.group;byGroup[g]??={count:0,gain:[],harmonic:[]};byGroup[g].count++;byGroup[g].gain.push(dg);
  for(const [bucket,value] of [[byAmplitude,r.amplitude],[byFrequency,r.frequency],[byInput,r.input_gain]]){
    const name=String(value);bucket[name]??=[];bucket[name].push(dg);
  }
  for(let h=2;h<=6;h++){const a=20*Math.log10(Math.max(1e-12,r['h'+h]/r.fundamental));if(a>-75){const b=20*Math.log10(Math.max(1e-12,o['h'+h]/o.fundamental));const e=Math.abs(a-b);harmonics.push(e);byGroup[g].harmonic.push(e);}}
}
const bucketStats=b=>Object.fromEntries(Object.entries(b).map(([k,v])=>[k,stats(v)]));
console.log(JSON.stringify({refFile,ownFile,matched:pairs.length,gain:stats(gains),harmonic:stats(harmonics),thdPercentagePoints:stats(thd),byGroup:Object.fromEntries(Object.entries(byGroup).map(([g,v])=>[g,{count:v.count,gain:stats(v.gain),harmonic:stats(v.harmonic)}])),byAmplitude:bucketStats(byAmplitude),byFrequency:bucketStats(byFrequency),byInput:bucketStats(byInput)},null,2));
