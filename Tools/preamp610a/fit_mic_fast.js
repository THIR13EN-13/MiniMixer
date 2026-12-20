#!/usr/bin/env node
'use strict';
const {read,simulate,params}=require('./mic_static_fit_fast.js');
const ref=read('measurements/preamp610a/mic/mic_level_reference.csv').filter(r=>r.frequency===1000);
const train=ref.filter(r=>[.75,.81].includes(r.level)&&[.005,.008,.01,.013,.016,.02,.03].includes(r.amplitude));
const valid=ref.filter(r=>[.68,.875].includes(r.level)||r.amplitude===.04);
function score(rows,p,detail=false){let e=0,n=0;for(const r of rows){const a=simulate(r,params(r.level,p.kp,p.rp,p.kn,p.rn));for(let h=1;h<=5;h++){const t=h===1?r.fundamental:r['h'+h];if(h>1&&t/r.fundamental<.004)continue;const w=h===1?2:h===2?1.2:h===3?1:.25;const d=20*Math.log10(Math.max(a[h],1e-10)/Math.max(t,1e-10));e+=w*Math.min(100,d*d);n+=w;}if(detail)console.log(`L${r.level} A${r.amplitude} G${(20*Math.log10(a[1]/r.fundamental)).toFixed(2)} H2${(20*Math.log10(a[2]/r.h2)).toFixed(1)} H3${(20*Math.log10(a[3]/r.h3)).toFixed(1)}`);}return e/n;}
let seed=13579;function rnd(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={kp:[.05,.14],rp:[.025,.16],kn:[-.14,-.04],rn:[.03,.18]};
let best={kp:.09,rp:.075,kn:-.075,rn:.09},bs=score(train,best);
const iters=Number(process.argv[2]||12000);
for(let it=0;it<iters;it++){const p={...best};const keys=Object.keys(bounds),k=keys[Math.floor(rnd()*4)],[lo,hi]=bounds[k],range=(it<iters*.6?.20:.04)*(hi-lo);p[k]=Math.max(lo,Math.min(hi,p[k]+(rnd()*2-1)*range));const s=score(train,p);if(s<bs){best=p;bs=s;}}
console.log('BEST',bs,JSON.stringify(best),'valid',score(valid,best));
score(train.filter(r=>[.008,.013,.02,.03].includes(r.amplitude)),best,true);
require('fs').writeFileSync('measurements/preamp610a/mic/mic_fast_fit.json',JSON.stringify({train:bs,valid:score(valid,best),...best},null,2));
