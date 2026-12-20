#!/usr/bin/env node
'use strict';
// Compare candidate bounded curvature additions at the 50 Hz knee.
const fs=require('fs');
const N=8192;
function read(f){const ls=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/saturation_measurements.csv');
const targets=ref.filter(r=>r.frequency===50&&r.input_gain===0&&[.625,.75,.875,1].includes(r.level)&&[.1,.25,.5].includes(r.amplitude));
const levelGain={.625:2.213945,.75:11.967044,.875:18.707376,1:20.993};
function synth(r,p){
 const g=Math.pow(10,levelGain[r.level]/20),A=r.amplitude,b2=.009,b3=.009;
 const re=Array(11).fill(0),im=Array(11).fill(0);
 for(let i=0;i<N;i++){
  const th=2*Math.PI*i/N;let z=A*g*Math.sin(th);const az=Math.abs(z);
  const gate=Math.exp(-(((az-p.center)/p.width)**2))*Math.min(1,Math.max(0,(az-.25)/.25));
  z+=p.drive*gate*z;
  let u=z;if(z>.611384)u=.611384+.092292*Math.tanh((z-.611384)/.092292);else if(z<-.462561)u=-.462561-.740875*Math.tanh((-z-.462561)/.740875);
  let y=u-b2*u*u-b3*u*u*u;
  y+=p.k4*gate*Math.tanh(4*u)*Math.abs(u)**3;
  for(let h=1;h<=10;h++){const a=h*th;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}
 }
 const a=h=>2/N*Math.hypot(re[h],im[h]);return Array.from({length:11},(_,h)=>h?a(h):0);
}
function score(p){let e=0,n=0;for(const r of targets){const a=synth(r,p);for(let h=4;h<=10;h++){const t=r['h'+h]/r.fundamental,v=a[h]/a[1];if(t<.005)continue;const d=20*Math.log10(Math.max(v,1e-8)/t);e+=Math.min(100,d*d);n++;}}return e/n;}
const candidates=[
 {center:1,width:.7,drive:0,k4:0},
 {center:1,width:.7,drive:.12,k4:0},
 {center:.8,width:.55,drive:0,k4:.006},
 {center:1,width:.7,drive:.08,k4:.004},
 {center:1.4,width:.8,drive:.06,k4:.004},
];
for(const p of candidates)console.log(JSON.stringify(p),'score',score(p).toFixed(2));
