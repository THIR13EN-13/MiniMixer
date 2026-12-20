#!/usr/bin/env node
'use strict';
const fs=require('fs');
const lines=fs.readFileSync('measurements/preamp610a/mic/mic_reference.csv','utf8').trim().split(/\r?\n/),head=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};head.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});
const all=rows.filter(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.frequency===1000&&r.amplitude>=.009);
const scale=Math.pow(10,rows.find(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.frequency===1000&&r.amplitude===.001).gain_db/20);
const N=2048;
function synth(A,p){
 const re=[0,0,0,0,0,0,0,0],im=re.slice();
 for(let i=0;i<N;i++){
  const x=A*Math.sin(2*Math.PI*i/N);let u=x;
  if(x>p.kp)u=p.kp+p.rp*Math.tanh((x-p.kp)/p.rp);
  else if(x<p.kn)u=p.kn-p.rn*Math.tanh((-x+p.kn)/p.rn);
  const u2=u*u,u3=u2*u,u4=u3*u,u5=u4*u;
  const y=u-p.b2*u2-p.b3*u3-p.b4*u4-p.b5*u5;
  for(let h=1;h<=7;h++){const a=h*2*Math.PI*i/N;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}
 }
 return Array.from({length:8},(_,h)=>h?scale*2/N*Math.hypot(re[h],im[h]):0);
}
function score(p,detail=false){
 let e=0;
 for(const t of all){
  const a=synth(t.amplitude,p);
  const weights=[0,2,1.2,1.2,.35,.25,.12,.08];
  for(let h=1;h<=7;h++){
   const target=Math.max(h===1?t.fundamental:t['h'+h],1e-9),v=a[h];
   if(h>1&&target/t.fundamental<1e-4)continue;
   const err=20*Math.log10(Math.max(v,1e-10)/target);
   e+=weights[h]*Math.min(100,err*err);
  }
  if(detail)console.log('A',t.amplitude.toFixed(3),'dG',(20*Math.log10(a[1]/t.fundamental)).toFixed(2),'dH2',(20*Math.log10(a[2]/t.h2)).toFixed(1),'dH3',(20*Math.log10(a[3]/t.h3)).toFixed(1),'dH4',(20*Math.log10(a[4]/t.h4)).toFixed(1));
 }
 e+=.002*(p.b4*p.b4+p.b5*p.b5);
 return Number.isFinite(e)?e:1e12;
}
let seed=246813579;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={kp:[.008,.025],rp:[.003,.04],kn:[-.025,-.006],rn:[.005,.07],b2:[-.1,.45],b3:[.2,2.8],b4:[-4,4],b5:[-8,8]};
let best={kp:.014485,rp:.005,kn:-.008,rn:.032068,b2:.174601,b3:1.1,b4:0,b5:0},bs=score(best);
const iterations=Number(process.argv[2]||24000);
for(let it=0;it<iterations;it++){
 const p={...best},keys=Object.keys(bounds),k=keys[Math.floor(rand()*keys.length)],[lo,hi]=bounds[k];
 const phase=it<iterations*.6?.16:.035;
 p[k]=Math.max(lo,Math.min(hi,p[k]+(rand()*2-1)*(hi-lo)*phase));
 const s=score(p);if(s<bs){best=p;bs=s;}
}
console.log('BEST',bs,JSON.stringify(best));score(best,true);
fs.writeFileSync('measurements/preamp610a/mic/mic_input_fit2.json',JSON.stringify({score:bs,...best},null,2));
