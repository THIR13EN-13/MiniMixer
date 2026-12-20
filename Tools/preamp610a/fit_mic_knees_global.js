#!/usr/bin/env node
'use strict';
const {read,simulate,params}=require('./mic_static_fit_fast.js');
const ref=read('measurements/preamp610a/mic/mic_reference.csv').filter(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.output===.125&&r.frequency===1000);
const train=ref.filter(r=>[.02,.04,.08,.32].includes(r.amplitude)),valid=ref.filter(r=>[.16].includes(r.amplitude));
function make(p){const q=params(.25,.089178,.032072,-.077117,.134695,.125);return Object.assign(q,{ipKp:p.kp,ipRp:p.rp,ipKn:p.kn,ipRn:p.rn,ipB2:.12,ipB3:1.15});}
function score(rows,p,detail=false){let e=0,n=0;for(const r of rows){const a=simulate(r,make(p));for(let h=1;h<=7;h++){const t=h===1?r.fundamental:r['h'+h];if(h>1&&t/r.fundamental<.004)continue;const w=h===1?6:h===2?1.4:h===3?1.2:h===4?.5:.15;const d=20*Math.log10(Math.max(a[h],1e-10)/Math.max(t,1e-10));e+=w*Math.min(100,d*d);n+=w;}if(detail)console.log('A',r.amplitude,'G',(20*Math.log10(a[1]/r.fundamental)).toFixed(2),'H2',(20*Math.log10(a[2]/r.h2)).toFixed(1),'H3',(20*Math.log10(a[3]/r.h3)).toFixed(1),'H4',(20*Math.log10(a[4]/r.h4)).toFixed(1));}return e/n;}
let seed=97531;function rnd(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={kp:[.010,.024],rp:[.0008,.012],kn:[-.030,-.006],rn:[.003,.030]};
let best={kp:.016718,rp:.002082,kn:-.016,rn:.009},bs=score(train,best);
const iters=Number(process.argv[2]||30000);
for(let it=0;it<iters;it++){const p={...best};const keys=Object.keys(bounds),k=keys[Math.floor(rnd()*4)],[lo,hi]=bounds[k],phase=it<iters*.65?.22:.05;p[k]=Math.max(lo,Math.min(hi,p[k]+(rnd()*2-1)*(hi-lo)*phase));const s=score(train,p);if(s<bs){best=p;bs=s;}}
console.log('BEST',bs,JSON.stringify(best),'valid',score(valid,best));score(train,best,true);score(valid,best,true);
require('fs').writeFileSync('measurements/preamp610a/mic/mic_knees_global.json',JSON.stringify({train:bs,valid:score(valid,best),...best},null,2));
