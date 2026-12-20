#!/usr/bin/env node
'use strict';
// Static describing-function fit around the calibrated Mic main path.
const fs=require('fs');
function read(f){const ls=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/mic/mic_level_reference.csv').filter(r=>r.frequency===1000);
const levels=[.625,.68,.75,.81,.875];
const N=4096;
function interpolate(points,L){if(L<=points[0][0])return points[0][1];for(let i=1;i<points.length;i++)if(L<=points[i][0]){const [a,ga]=points[i-1],[b,gb]=points[i];return ga+(gb-ga)*(L-a)/(b-a);}return points.at(-1)[1];}
const gains=[[.25,-13.823233],[.46,-4.215955],[.625,1.876830],[.68,3.8],[.75,11.967044],[.81,15.8],[.875,18.707376]];
const colors=[[.625,.01150802,.01101031],[.68,.0105,.0104],[.75,.00993323,.00988415],[.81,.0091,.0091],[.875,.00850693,.00843287]];
function simulate(r,p){
 const lg=interpolate(gains,r.level),linear=Math.pow(10,15/20)*Math.pow(10,lg/20)*Math.pow(10,-9.172757/20);
 const outScale=Math.pow(10,-9.172757/20);
 const color=colors.find(x=>x[0]===r.level),b2=color[1],b3=color[2];
 const re=Array(9).fill(0),im=Array(9).fill(0);
 for(let i=0;i<N;i++){
  const t=2*Math.PI*i/N;let z=r.amplitude*Math.pow(10,15/20)*Math.pow(10,lg/20)*Math.sin(t);
  if(z>.611384)z=.611384+.092292*Math.tanh((z-.611384)/.092292);
  else if(z<-.462561)z=-.462561-.740875*Math.tanh((-z-.462561)/.740875);
  let y=z-b2*z*z-b3*z*z*z;
  if(y>p.kp)y=p.kp+p.rp*Math.tanh((y-p.kp)/p.rp);
  else if(y<p.kn)y=p.kn-p.rn*Math.tanh((-y+p.kn)/p.rn);
  y*=outScale;
  for(let h=1;h<=8;h++){const a=h*t;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}
 }
 return Array.from({length:9},(_,h)=>h?2/N*Math.hypot(re[h],im[h]):0);
}
function score(p,detail){
 let total=0,n=0;
 for(const r of ref.filter(r=>r.amplitude>=.005&&levels.includes(r.level))){
  const a=simulate(r,p);
  for(let h=1;h<=7;h++){
   const target=h===1?r.fundamental:r['h'+h];
   if(h>1&&target/r.fundamental<.003)continue;
   const w=h===1?2:h===2?1.4:h===3?1.2:.3;
   const d=20*Math.log10(Math.max(a[h],1e-10)/Math.max(target,1e-10));
   total+=w*Math.min(100,d*d);n+=w;
  }
  if(detail&&[.75,.81].includes(r.level)&&[.008,.013,.02,.04].includes(r.amplitude))console.log('L',r.level,'A',r.amplitude,'dG',(20*Math.log10(a[1]/r.fundamental)).toFixed(2),'dH2',(20*Math.log10(a[2]/r.h2)).toFixed(1),'dH3',(20*Math.log10(a[3]/r.h3)).toFixed(1));
 }
 return total/n;
}
let seed=987654321;function rnd(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={kp:[.03,.16],rp:[.015,.16],kn:[-.16,-.03],rn:[.02,.20]};
let best={kp:.09,rp:.075,kn:-.075,rn:.09},bs=score(best);
const iterations=Number(process.argv[2]||16000);
for(let it=0;it<iterations;it++){
 const p={...best};for(const k of [Object.keys(bounds)[Math.floor(rnd()*4)]]){const [lo,hi]=bounds[k],phase=it<iterations*.6?.18:.04;p[k]=Math.max(lo,Math.min(hi,p[k]+(rnd()*2-1)*(hi-lo)*phase));}
 const s=score(p);if(s<bs){best=p;bs=s;}
}
console.log('SCORE',bs,JSON.stringify(best));score(best,true);
fs.writeFileSync('measurements/preamp610a/mic/mic_level_fit.json',JSON.stringify({score:bs,...best},null,2));
