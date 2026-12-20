#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/hf_reference_48.csv'),own=read('measurements/preamp610a/hf_own_48.csv');
const points=[];
for(const r of ref.filter(r=>r.input_gain===0&&Math.abs(r.level-.380584716797)<1e-6)){
  const base=ref.find(x=>x.frequency===1000&&x.input_gain===0&&Math.abs(x.level-r.level)<1e-6);
  if(r.frequency<1000||r.frequency>22000)continue;
  points.push({f:r.frequency,db:r.gain_db-base.gain_db,phase:r.phase_comp_deg-base.phase_comp_deg});
}
const rate=48000,pi=Math.PI;
function lowpass(fc){const k=Math.tan(pi*fc/rate),a=(1-k)/(1+k),b=(1-a)/2;return {b:[b,b,0],a:[1,-a,0]};}
function peak(fc,q,gainDb){
  const A=Math.pow(10,gainDb/40),w=2*pi*fc/rate,cw=Math.cos(w),sw=Math.sin(w),alpha=sw/(2*q);
  const b0=1+alpha*A,b1=-2*cw,b2=1-alpha*A,a0=1+alpha/A,a1=-2*cw,a2=1-alpha/A;
  return {b:[b0/a0,b1/a0,b2/a0],a:[1,a1/a0,a2/a0]};
}
function multiply(f,g){const b=[0,0,0,0,0],a=[0,0,0,0,0];for(let i=0;i<3;i++)for(let j=0;j<3;j++){b[i+j]+=f.b[i]*g.b[j];a[i+j]+=f.a[i]*g.a[j];}return {b:b.slice(0,3),a:a.slice(0,3)};}
function response(filt,f){const w=2*pi*f/rate,z1={re:Math.cos(w),im:-Math.sin(w)},z2={re:Math.cos(2*w),im:-Math.sin(2*w)};const n={re:filt.b[0]+filt.b[1]*z1.re+filt.b[2]*z2.re,im:filt.b[1]*z1.im+filt.b[2]*z2.im};const d={re:1+filt.a[1]*z1.re+filt.a[2]*z2.re,im:filt.a[1]*z1.im+filt.a[2]*z2.im};const den=d.re*d.re+d.im*d.im;return {re:(n.re*d.re+n.im*d.im)/den,im:(n.im*d.re-n.re*d.im)/den};}
function evaluate(p,detail=false){const lp=lowpass(p.fc),pk=peak(p.pf,p.q,p.gain);let err=0;const rows=[];for(const x of points){const a=response(lp,x.f),b=response(pk,x.f);const h={re:a.re*b.re-a.im*b.im,im:a.re*b.im+a.im*b.re};const db=20*Math.log10(Math.max(1e-9,Math.hypot(h.re,h.im)));let ph=Math.atan2(h.im,h.re)*180/pi;let dp=ph-x.phase;while(dp>180)dp-=360;while(dp<-180)dp+=360;const e=db-x.db;err+=e*e+.003*dp*dp;rows.push({f:x.f,target:+x.db.toFixed(3),fit:+db.toFixed(3),err:+e.toFixed(3),dp:+dp.toFixed(1)});}if(detail)console.table(rows);return {score:err/points.length,lp,pk};}
let best={fc:20000,pf:12000,q:.8,gain:-1},bestScore=evaluate(best).score;
let seed=112233445;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
for(let iter=0;iter<16000;iter++){const p={...best};const key=['fc','pf','q','gain'][Math.floor(rand()*4)];const bounds={fc:[14000,21000],pf:[5000,20000],q:[.25,3],gain:[-4,2]};const span={fc:iter<6000?5000:1000,pf:iter<6000?2500:500,q:iter<6000?.5:.12,gain:iter<6000?.8:.2}[key];p[key]=Math.max(bounds[key][0],Math.min(bounds[key][1],p[key]+(rand()*2-1)*span));const s=evaluate(p).score;if(s<bestScore){best=p;bestScore=s;}}
console.log('BEST',bestScore,best);const result=evaluate(best,true);console.log('coeff',{lowpass:result.lp,peak:result.pk});
fs.writeFileSync('measurements/preamp610a/hf_full_fit.json',JSON.stringify({score:bestScore,parameters:best,lowpass:result.lp,peak:result.pk},null,2));
