#!/usr/bin/env node
'use strict';
const fs=require('fs');
const rate=Number(process.argv[2]||48000);
const refFile=process.argv[3]||'measurements/preamp610a/hf_reference_48.csv';
const tag=String(rate);
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(refFile);
const rows=ref.filter(r=>r.input_gain===0&&Math.abs(r.level-.380584716797)<1e-7);
const base=rows.find(r=>r.frequency===1000);
const points=rows.filter(r=>r.frequency>=1000&&r.frequency<=20000).map(r=>({f:r.frequency,db:r.gain_db-base.gain_db,phase:r.phase_comp_deg-base.phase_comp_deg}));
const pi=Math.PI;
function lowpass(fc){const k=Math.tan(pi*fc/rate),a=(1-k)/(1+k),b=(1-a)/2;return {b:[b,b,0],a:[1,-a,0]};}
function peak(fc,q,gainDb){const A=Math.pow(10,gainDb/40),w=2*pi*fc/rate,cw=Math.cos(w),sw=Math.sin(w),alpha=sw/(2*q);const b0=1+alpha*A,b1=-2*cw,b2=1-alpha*A,a0=1+alpha/A,a1=-2*cw,a2=1-alpha/A;return {b:[b0/a0,b1/a0,b2/a0],a:[1,a1/a0,a2/a0]};}
function response(filt,f){const w=2*pi*f/rate,z1={re:Math.cos(w),im:-Math.sin(w)},z2={re:Math.cos(2*w),im:-Math.sin(2*w)};const n={re:filt.b[0]+filt.b[1]*z1.re+filt.b[2]*z2.re,im:filt.b[1]*z1.im+filt.b[2]*z2.im};const d={re:1+filt.a[1]*z1.re+filt.a[2]*z2.re,im:filt.a[1]*z1.im+filt.a[2]*z2.im};const den=d.re*d.re+d.im*d.im;return {re:(n.re*d.re+n.im*d.im)/den,im:(n.im*d.re-n.re*d.im)/den};}
function evaluate(p,detail=false){const lp=lowpass(p.fc),pk=peak(p.pf,p.q,p.gain);let err=0;const out=[];for(const x of points){const a=response(lp,x.f),b=response(pk,x.f),h={re:a.re*b.re-a.im*b.im,im:a.re*b.im+a.im*b.re};const db=20*Math.log10(Math.max(1e-9,Math.hypot(h.re,h.im)));let ph=Math.atan2(h.im,h.re)*180/pi,dp=ph-x.phase;while(dp>180)dp-=360;while(dp<-180)dp+=360;const e=db-x.db;err+=e*e+.002*dp*dp;out.push({f:x.f,target:+x.db.toFixed(3),fit:+db.toFixed(3),err:+e.toFixed(3),dp:+dp.toFixed(1)});}if(detail)console.table(out);return {score:err/points.length,lp,pk};}
const maxFc=Math.min(rate*.44,45000),minFc=Math.min(14000,maxFc*.7);
let best={fc:Math.min(21000,maxFc*.9),pf:Math.min(16732,rate*.35),q:.78,gain:-1.58},bestScore=evaluate(best).score;
let seed=112233445+rate;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
for(let iter=0;iter<18000;iter++){const p={...best};const key=['fc','pf','q','gain'][Math.floor(rand()*4)];const bounds={fc:[minFc,maxFc],pf:[4000,Math.min(28000,rate*.44)],q:[.25,3],gain:[-5,2]};const span={fc:iter<7000?4000:800,pf:iter<7000?2500:500,q:iter<7000?.5:.12,gain:iter<7000?.8:.2}[key];p[key]=Math.max(bounds[key][0],Math.min(bounds[key][1],p[key]+(rand()*2-1)*span));const s=evaluate(p).score;if(s<bestScore){best=p;bestScore=s;}}
console.log('RATE',rate,'BEST',bestScore,best);const result=evaluate(best,true);console.log('coeff',{lowpass:result.lp,peak:result.pk});
fs.writeFileSync(`measurements/preamp610a/hf_fit_${tag}.json`,JSON.stringify({rate,score:bestScore,parameters:best,lowpass:result.lp,peak:result.pk},null,2));
