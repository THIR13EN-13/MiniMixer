#!/usr/bin/env node
'use strict';
const fs=require('fs');
const file='measurements/preamp610a/extra_reference_v2.csv';
const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/),header=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};header.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;}).filter(r=>r.group==='eq_frequency');
const base=rows.filter(r=>r.low_eq===.5&&Math.abs(r.hi_eq-1/3)<1e-6);
const rate=48000,pi=Math.PI;
function rbq(type,f,q,g){const A=Math.pow(10,g/40),w=2*pi*f/rate,cw=Math.cos(w),sw=Math.sin(w);let b0,b1,b2,a0,a1,a2;if(type==='peak'){const al=sw/(2*q);b0=1+al*A;b1=-2*cw;b2=1-al*A;a0=1+al/A;a1=-2*cw;a2=1-al/A;}else{const beta=2*Math.sqrt(A)*sw/q;b0=A*((A+1)+(A-1)*cw+beta);b1=-2*A*((A-1)+(A+1)*cw);b2=A*((A+1)+(A-1)*cw-beta);a0=(A+1)-(A-1)*cw+beta;a1=2*((A-1)-(A+1)*cw);a2=(A+1)-(A-1)*cw-beta;}return {b:[b0/a0,b1/a0,b2/a0],a:[1,a1/a0,a2/a0]};}
function response(c,f){const w=2*pi*f/rate,z1={re:Math.cos(w),im:-Math.sin(w)},z2={re:Math.cos(2*w),im:-Math.sin(2*w)};const n={re:c.b[0]+c.b[1]*z1.re+c.b[2]*z2.re,im:c.b[1]*z1.im+c.b[2]*z2.im},d={re:1+c.a[1]*z1.re+c.a[2]*z2.re,im:c.a[1]*z1.im+c.a[2]*z2.im},den=d.re*d.re+d.im*d.im;return {re:(n.re*d.re+n.im*d.im)/den,im:(n.im*d.re-n.re*d.im)/den};}
const output={};
for(const [name,hi] of [['highThree',2/3],['highPlus',1]]){
 const selected=rows.filter(r=>r.low_eq===.5&&Math.abs(r.hi_eq-hi)<1e-6);
 const points=selected.map(r=>({f:r.frequency,db:r.gain_db-base.find(x=>x.frequency===r.frequency).gain_db}));
 function evaluate(p,detail=false){const a=rbq('highshelf',p.sf,p.sq,p.sg),b=rbq('peak',p.pf,p.pq,p.pg);let err=0;const residuals=[];for(const x of points){const ha=response(a,x.f),hb=response(b,x.f),hr={re:ha.re*hb.re-ha.im*hb.im,im:ha.re*hb.im+ha.im*hb.re};const db=20*Math.log10(Math.hypot(hr.re,hr.im));const e=db-x.db;err+=e*e;residuals.push({f:x.f,e:+e.toFixed(3)});}if(detail)console.log(residuals.map(x=>`${x.f}:${x.e}`).join(' '));return err/points.length;}
 let best={sf:name==='highThree'?3734:2067,sq:name==='highThree'?1.21:1.32,sg:name==='highThree'?4.06:5.55,pf:9000,pq:1,pg:0},score=evaluate(best);
 let seed=987654321;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
 const bounds={sf:[1000,8000],sq:[.25,3],sg:[0,9],pf:[4000,18000],pq:[.2,5],pg:[-5,5]};
 for(let iter=0;iter<35000;iter++){const p={...best};const keys=Object.keys(bounds),key=keys[Math.floor(rand()*keys.length)];const span={sf:iter<12000?700:150,sq:iter<12000?.4:.08,sg:iter<12000?.6:.12,pf:iter<12000?1800:400,pq:iter<12000?.7:.15,pg:iter<12000?.8:.15}[key];p[key]+=(rand()*2-1)*span;let valid=true;for(const k of keys)if(p[k]<bounds[k][0]||p[k]>bounds[k][1])valid=false;if(!valid)continue;const s=evaluate(p);if(s<score){best=p;score=s;}}
 console.log(name,'rmse',Math.sqrt(score).toFixed(4),best);evaluate(best,true);output[name]={...best,rmse:Math.sqrt(score)};
}
fs.writeFileSync('measurements/preamp610a/eq_dual_fit.json',JSON.stringify(output,null,2));
