#!/usr/bin/env node
'use strict';
// Recover the actual source phase from the recorded input, then measure output
// harmonic phases relative to h times that phase (no assumed block alignment).
const fs=require('fs');
const dir='measurements/preamp610a';
const rows=fs.readFileSync(dir+'/saturation_measurements.csv','utf8').trim().split(/\r?\n/),head=rows[0].split(',');
const rr=rows.slice(1).map(l=>{const v=l.split(','),r={};head.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});
function analyze(i,r){
 const ls=fs.readFileSync(`${dir}/saturation_raw_${i}.csv`,'utf8').trim().split(/\r?\n/).slice(1);
 const w=ls.map(l=>{const v=l.split(',');return [+v[1],+v[2]];});
 const N=w.length,start=Math.floor(N*.25);
 // Fundamental source phasor establishes phase theta = wt+phi.
 let sr=0,sc=0;const f=r.frequency;
 for(let n=start;n<N;n++){const a=2*Math.PI*f*n/48000;sr+=w[n][0]*Math.sin(a);sc+=w[n][0]*Math.cos(a);}
 const phi=Math.atan2(sc,sr);
 const out=[];
 for(let h=1;h<=6;h++){
  let s=0,c=0;
  for(let n=start;n<N;n++){const a=h*(2*Math.PI*f*n/48000+phi);s+=w[n][1]*Math.sin(a);c+=w[n][1]*Math.cos(a);}
  out[h]={mag:2*Math.hypot(s,c)/(N-start),phase:Math.atan2(c,s)*180/Math.PI};
 }
 return out;
}
for(const i of [24,25,26,39,40,41]){const r=rr[i];const a=analyze(i,r);let text=`i${i} f${r.frequency} L${r.level} A${r.amplitude}`;for(let h=1;h<=5;h++){let d=a[h].phase-r['h'+(h===1?'':h)+'_phase'];if(h===1)d=a[1].phase-r.phase_comp_deg;while(d>180)d-=360;while(d<-180)d+=360;text+=` H${h}raw${a[h].phase.toFixed(1)}diffCsv${d.toFixed(1)}`;}console.log(text);}
