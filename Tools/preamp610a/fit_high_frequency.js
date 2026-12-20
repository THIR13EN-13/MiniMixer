#!/usr/bin/env node
'use strict';
// Fit a small linear high-frequency correction to measured UAD/implementation responses.
const fs = require('fs');
const file = process.argv[2] || 'measurements/preamp610a/measurements.csv';
const ownFile = process.argv[3] || 'measurements/preamp610a/own/dense_measurements.csv';
function read(file) {
  const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/);
  const h=lines[0].split(',');
  return lines.slice(1).map(line=>{const v=line.split(',');const r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});
}
const ref=read(file).filter(r=>r.group==='frequency'&&r.input_gain===0&&Math.abs(r.level-.380584716797)<1e-6);
const own=read(ownFile).filter(r=>r.group==='frequency'&&r.input_gain===0&&Math.abs(r.level-.380584716797)<1e-6);
const points=ref.map(r=>{
  const o=own.find(x=>x.frequency===r.frequency && x.input_gain===r.input_gain
    && Math.abs(x.level-r.level)<1e-6 && Math.abs(x.amplitude-r.amplitude)<1e-9);
  if (!o) return null;
  return {f:r.frequency,residual:o.gain_db-r.gain_db,refPhase:r.phase_comp_deg,ownPhase:o.phase_comp_deg};
}).filter(p=>p && p.f>=2000 && Number.isFinite(p.residual));
console.log('matched points', points.length, points.slice(0, 3));
const fsRate=48000;
const pi=Math.PI;
function biquad(f,q,type) {
  const w=2*pi*f/fsRate, cw=Math.cos(w), sw=Math.sin(w), alpha=sw/(2*q);
  let b0,b1,b2,a0,a1,a2;
  if(type==='peak'){const A=1;b0=1+alpha;b1=-2*cw;b2=1-alpha;a0=1+alpha;a1=-2*cw;a2=1-alpha;}
  else {b0=(1-cw)/2;b1=1-cw;b2=b0;a0=1+alpha;a1=-2*cw;a2=1-alpha;}
  return {b:[b0/a0,b1/a0,b2/a0],a:[1,a1/a0,a2/a0]};
}
function response(filter,f) {
  const w=2*pi*f/fsRate;
  const z1={re:Math.cos(w),im:-Math.sin(w)}, z2={re:Math.cos(2*w),im:-Math.sin(2*w)};
  const num={re:filter.b[0]+filter.b[1]*z1.re+filter.b[2]*z2.re,im:filter.b[1]*z1.im+filter.b[2]*z2.im};
  const den={re:1+filter.a[1]*z1.re+filter.a[2]*z2.re,im:filter.a[1]*z1.im+filter.a[2]*z2.im};
  const d=den.re*den.re+den.im*den.im;
  return {re:(num.re*den.re+num.im*den.im)/d,im:(num.im*den.re-num.re*den.im)/d};
}
function magDb(filter,f){const h=response(filter,f);return 10*Math.log10(Math.max(1e-20,h.re*h.re+h.im*h.im));}
function phase(filter,f){const h=response(filter,f);return Math.atan2(h.im,h.re)*180/pi;}
let best={error:1e99};
for(let f=7000;f<=22000;f+=250) {
  for(let q=.4;q<=2.0;q+=.1) {
    for(let gain=-3;gain<=3;gain+=.25) {
      // Peaking coefficient approximated by interpolating numerator around unit response.
      const base=biquad(f,q,'peak');
      const filter={b:base.b.map((v,i)=>i===0?v:v),a:base.a};
      const g=Math.pow(10,gain/40);
      // RBJ peaking biquad, recomputed with gain A.
      const A=Math.pow(10,gain/40),w=2*pi*f/fsRate,cw=Math.cos(w),sw=Math.sin(w),alpha=sw/(2*q);
      const b0=1+alpha*A,b1=-2*cw,b2=1-alpha*A,a0=1+alpha/A,a1=-2*cw,a2=1-alpha/A;
      filter.b=[b0/a0,b1/a0,b2/a0];filter.a=[1,a1/a0,a2/a0];
      let error=0;
      for(const p of points){const predicted=magDb(filter,p.f);error+=(predicted-p.residual)**2;}
      if(error<best.error)best={error,f,q,gain,filter};
    }
  }
}
console.log('best magnitude correction', {f:best.f,q:best.q,gain:best.gain,rmse:Math.sqrt(best.error/points.length)});
for(const p of points) console.log(`${p.f} residual=${p.residual.toFixed(3)} corrected=${(p.residual+magDb(best.filter,p.f)).toFixed(3)} phaseContribution=${phase(best.filter,p.f).toFixed(2)}`);
console.log('coefficients',best.filter);
