#!/usr/bin/env node
'use strict';
// Local sensitivity search around the measured 50 Hz knee. This uses a
// harmonic-balance-like direct sine synthesis with a memoryless curve and a
// linear derivative path. It is intentionally bounded to avoid runaway models.
const fs=require('fs');
const rate=48000,f=50,N=4096;
const angles=Array.from({length:N},(_,i)=>2*Math.PI*i/N);
const sin=angles.map(Math.sin);
const base={b2:.01795591,b3:.03281345,kp:.611384,rp:.092292,kn:-.462561,rn:.740875};
function clip(z,p){if(z>p.kp)return p.kp+p.rp*Math.tanh((z-p.kp)/p.rp);if(z<p.kn)return p.kn-p.rn*Math.tanh((-z+p.kn)/p.rn);return z;}
function synthesize(A,g,p){
 let re=[0,0,0,0,0,0],im=[0,0,0,0,0,0];
 for(let i=0;i<N;i++){
  const z=A*g*sin[i];
  const u=clip(z,p);
  let y=u-p.b2*u*u-p.b3*u*u*u;
  y+=p.derivative*A*g*Math.cos(angles[i]);
  for(let h=1;h<=5;h++){const a=h*angles[i];re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}
 }
 const amp=h=>2/N*Math.hypot(re[h],im[h]);
 return {a:Array.from({length:6},(_,h)=>h?amp(h):0),re,im};
}
// Targets are relative complex harmonic vectors with phase convention from CSV.
const target={h2:{db:-20.6,phase:97},h3:{db:-17.2,phase:-6},h4:{db:-42.8,phase:-104},h5:{db:-37.4,phase:157}};
const inputA=.25,levelDb=11.967044,g=Math.pow(10,levelDb/20);
function score(p,detail=false){
 const s=synthesize(inputA,g,p),fund=s.a[1];let e=0;
 for(let h=2;h<=5;h++){
  const mag=20*Math.log10(s.a[h]/fund),ph=Math.atan2(s.im[h],s.re[h])*180/Math.PI;
  const t=target['h'+h];let dp=ph-t.phase;while(dp>180)dp-=360;while(dp<-180)dp+=360;
  const w=h<=3?1:.25;e+=w*((mag-t.db)**2+.02*dp*dp);
  if(detail)console.log('h'+h,'db',mag.toFixed(2),'target',t.db,'phase',ph.toFixed(1),'target',t.phase);
 }
 e+=2*(20*Math.log10(fund/inputA)-.441)**2;
 return e;
}
let best={...base,derivative:0},bestScore=score(best);
let seed=24681357;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={kp:[.45,.75],rp:[.06,.25],kn:[-.65,-.30],rn:[.4,1.0],b2:[.005,.04],b3:[.01,.07],derivative:[-.08,.08]};
for(let iter=0;iter<6000;iter++){
 const p={...best},keys=Object.keys(bounds),k=keys[Math.floor(rand()*keys.length)];const [lo,hi]=bounds[k];
 const span=(hi-lo)*(iter<2500?.12:.03);p[k]=Math.max(lo,Math.min(hi,p[k]+(rand()*2-1)*span));
 const s=score(p);if(s<bestScore){best=p;bestScore=s;}
}
console.log('score',bestScore,best);score(best,true);
