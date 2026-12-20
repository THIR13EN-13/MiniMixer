#!/usr/bin/env node
'use strict';
const fs=require('fs');
const ref=fs.readFileSync('measurements/preamp610a/saturation_measurements.csv','utf8').trim().split(/\r?\n/);
const h=ref[0].split(',');const rows=ref.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});
const ownLines=fs.readFileSync('measurements/preamp610a/own9/saturation_measurements.csv','utf8').trim().split(/\r?\n/);
const ownRows=ownLines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});
const cases=[];
for(const r of rows){if(![50,100,1000].includes(r.frequency)||![.25,.5].includes(r.amplitude))continue;if(![.75,.875,1].some(l=>Math.abs(l-r.level)<1e-6))continue;const o=ownRows.find(o=>o.frequency===r.frequency&&o.input_gain===r.input_gain&&o.level===r.level&&o.amplitude===r.amplitude);if(o)cases.push({r,o});}
// Compare measured changes relative to current model, using a memoryless
// low-frequency boost of odd-order saturation approximated by harmonic deltas.
// This initial search targets the required additional H3/H5 and compression.
let best={score:1e99};
for(const f of [30,50,80,120,180,250])for(const threshold of [.1,.2,.35,.5])for(const amount of [0,.05,.1,.2,.35,.5]){
 let score=0;
 for(const {r,o} of cases){
  const weight=r.frequency===50?1:r.frequency===100?.6:.02;
  const needGain=r.gain_db-o.gain_db;
  const needH3=20*Math.log10(r.h3/r.fundamental)-20*Math.log10(o.h3/o.fundamental);
  const needH5=20*Math.log10(r.h5/r.fundamental)-20*Math.log10(o.h5/o.fundamental);
  const fFactor=Math.max(0,1-Math.log(r.frequency/f)/Math.log(10));
  const aFactor=Math.max(0,(r.amplitude-threshold)/.4);
  const predicted=weight*fFactor*aFactor*amount;
  score+=((needGain+predicted*4)**2+(needH3-predicted*30)**2*.3+(needH5-predicted*45)**2*.1)*weight;
 }
 if(score<best.score)best={score,f,threshold,amount};
}
console.log(best);
console.log('needs by case');
for(const {r,o} of cases.filter(x=>x.r.input_gain===0&&Math.abs(x.r.level-.75)<1e-6))console.log(r.frequency,r.amplitude,'dG',(r.gain_db-o.gain_db).toFixed(2),'dH3',(20*Math.log10(r.h3/r.fundamental)-20*Math.log10(o.h3/o.fundamental)).toFixed(1),'dH5',(20*Math.log10(r.h5/r.fundamental)-20*Math.log10(o.h5/o.fundamental)).toFixed(1));
