#!/usr/bin/env node
'use strict';
const fs=require('fs');
const lines=fs.readFileSync('measurements/preamp610a/mic/mic_reference.csv','utf8').trim().split(/\r?\n/),h=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});
const rows1k=rows.filter(r=>r.input_pad===0&&r.input_gain===0&&r.frequency===1000);
const scale=Math.pow(10,rows1k[0].gain_db/20); // total output scaling per input at small signal
const targets=rows1k.filter(r=>r.amplitude>=.003).map(r=>({a:r.amplitude,fund:r.fundamental/scale,h2:r.h2/scale,h3:r.h3/scale,h4:r.h4/scale,h5:r.h5/scale}));
const N=2048;
function synth(A,p){
 const re=[0,0,0,0,0,0],im=[0,0,0,0,0,0];
 for(let i=0;i<N;i++){
  const s=Math.sin(2*Math.PI*i/N),x=A*s;let u=x;
  if(x>p.kp)u=p.kp+p.rp*Math.tanh((x-p.kp)/p.rp);
  else if(x<p.kn)u=p.kn-p.rn*Math.tanh((-x+p.kn)/p.rn);
  const y=u-p.b2*u*u-p.b3*u*u*u;
  for(let h=1;h<=5;h++){const a=h*2*Math.PI*i/N;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}
 }
 return [0,1,2,3,4,5].map(h=>h?2/N*Math.hypot(re[h],im[h]):0);
}
function score(p,detail=false){
 let e=0;
 for(const t of targets){
  const a=synth(t.a,p);
  const vals=[['fund',a[1],t.fund,2],['h2',a[2],t.h2,1],['h3',a[3],t.h3,1],['h4',a[4],t.h4,.15],['h5',a[5],t.h5,.15]];
  for(const [name,v,tv,w] of vals){
   const err=20*Math.log10(Math.max(v,1e-8)/Math.max(tv,1e-8));
   e+=w*Math.min(100,err*err);
  }
  if(detail)console.log('A',t.a.toFixed(3),'F',(20*Math.log10(a[1]/t.fund)).toFixed(2),'H2',(20*Math.log10(a[2]/t.h2)).toFixed(1),'H3',(20*Math.log10(a[3]/t.h3)).toFixed(1));
 }
 return e;
}
let seed=987654321;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={kp:[.008,.04],rp:[.005,.08],kn:[-.04,-.008],rn:[.005,.10],b2:[-.25,.25],b3:[-2,2]};
let best={kp:.018,rp:.025,kn:-.018,rn:.035,b2:.08,b3:.3},bs=score(best);
for(let it=0;it<35000;it++){
 const p={...best},keys=Object.keys(bounds),k=keys[Math.floor(rand()*keys.length)],[lo,hi]=bounds[k];
 const phase=it<18000?.18:.04;p[k]=Math.max(lo,Math.min(hi,p[k]+(rand()*2-1)*(hi-lo)*phase));
 const s=score(p);if(s<bs){best=p;bs=s;if(it%5000===0)console.log('iter',it,'score',bs.toFixed(1));}
}
console.log('BEST',bs,best);score(best,true);
fs.writeFileSync('measurements/preamp610a/mic/mic_input_fit.json',JSON.stringify({scale,score:bs,...best},null,2));
