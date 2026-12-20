#!/usr/bin/env node
'use strict';
// Test whether a one-pole flux state driving a bounded odd saturation can
// explain the 50 Hz knee harmonics better than the memoryless model.
const fs=require('fs');
const rate=48000,f=50,N=24000,warm=12000;
const levelDb=11.967044,g=Math.pow(10,levelDb/20),A=.25;
const target={fund:.26302,h2:.0936,h3:.1383,h4:.0073,h5:.0135};
function run(p){
 let flux=0,phase=0;const re=[0,0,0,0,0,0],im=[0,0,0,0,0,0];
 const step=2*Math.PI*f/rate;
 for(let n=0;n<N+warm;n++){
  const x=A*g*Math.sin(phase);phase+=step;if(phase>2*Math.PI)phase-=2*Math.PI;
  flux=p.a*flux+(1-p.a)*x;
  const m=flux-p.bias;
  const saturated=Math.tanh(m/p.knee);
  const y=x+p.amount*(m-saturated*p.knee);
  if(n>=warm){const i=n-warm;for(let h=1;h<=5;h++){const a=h*step*i;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}}
 }
 const amp=h=>2/N*Math.hypot(re[h],im[h]);
 return {a:[0,1,2,3,4,5].map(amp)};
}
function score(p){const s=run(p);let e=0;const weights=[0,4,1,1,.2,.2];for(let h=1;h<=5;h++){const rel=h===1?s.a[1]/target.fund:s.a[h]/s.a[1],t=h===1?1:target['h'+h];e+=weights[h]*(rel-t)**2/(h===1?.01:(t*t));}return e;}
let best={a:Math.exp(-2*Math.PI*5/rate),knee:.5,amount:.1,bias:0},bs=score(best);
let seed=13579;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
for(let it=0;it<1200;it++){const p={...best},keys=['a','knee','amount','bias'],k=keys[Math.floor(rand()*4)];if(k==='a')p.a=Math.max(.9,Math.min(.99999,p.a+(rand()*2-1)*.002));else if(k==='knee')p.knee=Math.max(.05,Math.min(2,p.knee+(rand()*2-1)*.15));else if(k==='amount')p.amount=Math.max(-1,Math.min(1,p.amount+(rand()*2-1)*.1));else p.bias=Math.max(-.5,Math.min(.5,p.bias+(rand()*2-1)*.05));const s=score(p);if(s<bs){best=p;bs=s;}}
console.log('best',bs,best);const s=run(best);console.log(s.a.map((x,h)=>[h,x,h?x/s.a[1]:0]));
