#!/usr/bin/env node
'use strict';
// Estimate memoryless and first-derivative terms from measured harmonic complex ratios.
const fs=require('fs');
function read(f){const lines=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/saturation_measurements.csv');
const own=read('measurements/preamp610a/own15/saturation_measurements.csv');
function cpx(mag,deg){const a=deg*Math.PI/180;return {re:mag*Math.cos(a),im:mag*Math.sin(a)};}
function sub(a,b){return {re:a.re-b.re,im:a.im-b.im};}
function mul(a,b){return {re:a.re*b.re-a.im*b.im,im:a.re*b.im+a.im*b.re};}
function div(a,b){const d=b.re*b.re+b.im*b.im;return {re:(a.re*b.re+a.im*b.im)/d,im:(a.im*b.re-a.re*b.im)/d};}
function mag(a){return Math.hypot(a.re,a.im);}
for(const f of [50,100,1000]){
 const r=ref.find(r=>r.frequency===f&&r.input_gain===0&&Math.abs(r.level-.75)<1e-6&&r.amplitude===.25);
 const o=own.find(o=>o.frequency===f&&o.input_gain===0&&Math.abs(o.level-.75)<1e-6&&o.amplitude===.25);
 console.log('F',f);
 for(const h of [2,3,4,5]){
  const R=cpx(r['h'+h]/r.fundamental,r['h'+h+'_phase']),O=cpx(o['h'+h]/o.fundamental,o['h'+h+'_phase']);
  const D=sub(R,O);
  // A derivative memory term j*h*omega*x changes phase by +90 degrees relative
  // to the corresponding polynomial contribution. Show its normalized complex ratio.
  console.log(' h',h,'target',mag(R).toFixed(4),'own',mag(O).toFixed(4),'delta',D.re.toFixed(4),D.im.toFixed(4),'deltaMagDb',(20*Math.log10(mag(R)/mag(O))).toFixed(1),'deltaPhase',(Math.atan2(D.im,D.re)*180/Math.PI).toFixed(0));
 }
}
