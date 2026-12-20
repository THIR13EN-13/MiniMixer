#!/usr/bin/env node
'use strict';
const fs=require('fs');
const file=process.argv[2]||'measurements/preamp610a/extra_reference_v2.csv';
const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/),header=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};header.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;}).filter(r=>r.group==='eq_frequency');
const base=rows.filter(r=>r.low_eq===.5&&Math.abs(r.hi_eq-1/3)<1e-6);
const rate=48000,pi=Math.PI;
function response(c,f){const w=2*pi*f/rate,z1={re:Math.cos(w),im:-Math.sin(w)},z2={re:Math.cos(2*w),im:-Math.sin(2*w)};const n={re:c.b[0]+c.b[1]*z1.re+c.b[2]*z2.re,im:c.b[1]*z1.im+c.b[2]*z2.im};const d={re:1+c.a[1]*z1.re+c.a[2]*z2.re,im:c.a[1]*z1.im+c.a[2]*z2.im};const den=d.re*d.re+d.im*d.im;return {re:(n.re*d.re+n.im*d.im)/den,im:(n.im*d.re-n.re*d.im)/den};}
function coeff(type,f,q,gainDb){
  const A=Math.pow(10,gainDb/40),w=2*pi*f/rate,cw=Math.cos(w),sw=Math.sin(w);
  if(type==='peak'){
    const alpha=sw/(2*q),b0=1+alpha*A,b1=-2*cw,b2=1-alpha*A,a0=1+alpha/A,a1=-2*cw,a2=1-alpha/A;
    return {b:[b0/a0,b1/a0,b2/a0],a:[1,a1/a0,a2/a0]};
  }
  if(type==='lowshelf'||type==='highshelf'){
    const beta=2*Math.sqrt(A)*sw/q;
    let b0,b1,b2,a0,a1,a2;
    if(type==='lowshelf'){
      b0=A*((A+1)-(A-1)*cw+beta);b1=2*A*((A-1)-(A+1)*cw);b2=A*((A+1)-(A-1)*cw-beta);
      a0=(A+1)+(A-1)*cw+beta;a1=-2*((A-1)+(A+1)*cw);a2=(A+1)+(A-1)*cw-beta;
    }else{
      b0=A*((A+1)+(A-1)*cw+beta);b1=-2*A*((A-1)+(A+1)*cw);b2=A*((A+1)+(A-1)*cw-beta);
      a0=(A+1)-(A-1)*cw+beta;a1=2*((A-1)-(A+1)*cw);a2=(A+1)-(A-1)*cw-beta;
    }
    return {b:[b0/a0,b1/a0,b2/a0],a:[1,a1/a0,a2/a0]};
  }
  throw new Error(type);
}
const definitions=[
  ['lowMinus',0,1/3,[20,500],[-9,1]],
  ['lowPlus',1,1/3,[20,500],[0,9]],
  ['highMinus',.5,0,[500,16000],[-12,0]],
  ['highThree',.5,2/3,[500,16000],[0,8]],
  ['highPlus',.5,1,[500,16000],[0,10]],
];
const output={};
for(const [name,lo,hi,fRange,gRange] of definitions){
  const selected=rows.filter(r=>Math.abs(r.low_eq-lo)<1e-6&&Math.abs(r.hi_eq-hi)<1e-6);
  const points=selected.map(r=>{const b=base.find(x=>x.frequency===r.frequency);return {f:r.frequency,db:r.gain_db-b.gain_db};});
  let best=null;
  for(const type of ['peak',name.startsWith('low')?'lowshelf':'highshelf']){
    let seed=1234567;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
    let local={f:Math.sqrt(fRange[0]*fRange[1]),q:.8,g:(gRange[0]+gRange[1])/2},localScore=1e99;
    const evaluate=(p)=>{if(p.f<fRange[0]||p.f>fRange[1]||p.q<.15||p.q>5||p.g<gRange[0]||p.g>gRange[1])return 1e99;const c=coeff(type,p.f,p.q,p.g);let e=0;for(const x of points){const h=response(c,x.f),db=20*Math.log10(Math.max(1e-12,Math.hypot(h.re,h.im)));e+=(db-x.db)**2;}return e/points.length;};
    localScore=evaluate(local);
    for(let iter=0;iter<14000;iter++){
      const p={...local},key=['f','q','g'][Math.floor(rand()*3)],span={f:iter<5000?fRange[1]*.18:fRange[1]*.03,q:iter<5000?.7:.15,g:iter<5000?.8:.15}[key];
      p[key]+=(rand()*2-1)*span;const score=evaluate(p);if(score<localScore){local=p;localScore=score;}
    }
    if(!best||localScore<best.score)best={type,...local,score:localScore};
  }
  const c=coeff(best.type,best.f,best.q,best.g);
  const residuals=points.map(x=>{const h=response(c,x.f);return {f:x.f,e:+(20*Math.log10(Math.hypot(h.re,h.im))-x.db).toFixed(3)};});
  const max=Math.max(...residuals.map(x=>Math.abs(x.e)));
  console.log(name,best,'rmse',Math.sqrt(best.score).toFixed(4),'max',max.toFixed(3));
  console.log(residuals.map(x=>`${x.f}:${x.e}`).join(' '));
  output[name]={...best,max,coefficients:c};
}
fs.writeFileSync('measurements/preamp610a/eq_biquad_fit.json',JSON.stringify(output,null,2));
