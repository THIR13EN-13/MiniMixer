#!/usr/bin/env node
'use strict';
const {read,simulate,params}=require('./mic_static_fit_fast.js');
const ref=read('measurements/preamp610a/mic/mic_reference.csv').filter(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.output===.125&&r.frequency===1000);
const train=ref.filter(r=>[.02,.04,.08].includes(r.amplitude)),valid=ref.filter(r=>[.16,.32].includes(r.amplitude));
function make(kn,rn,b3){const p=params(.25,.089178,.032072,-.077117,.134695,.125);return Object.assign(p,{ipKp:.016718,ipRp:.002082,ipKn:kn,ipRn:rn,ipB2:-.013518,ipB3:b3});}
function score(rows,p,detail=false){let e=0,n=0;for(const r of rows){const a=simulate(r,p);for(let h=1;h<=6;h++){const t=h===1?r.fundamental:r['h'+h];if(h>1&&t/r.fundamental<.004)continue;const w=h===1?2.5:h===2?1.4:h===3?1.2:.25;const d=20*Math.log10(Math.max(a[h],1e-10)/Math.max(t,1e-10));e+=w*Math.min(100,d*d);n+=w;}if(detail)console.log('A',r.amplitude,'G',(20*Math.log10(a[1]/r.fundamental)).toFixed(2),'H2',(20*Math.log10(a[2]/r.h2)).toFixed(1),'H3',(20*Math.log10(a[3]/r.h3)).toFixed(1));}return e/n;}
let best=null;
for(const kn of [-.008,-.012,-.016,-.020,-.024,-.028])for(const rn of [.008,.012,.016,.022,.030])for(const b3 of [.75,.94,1.1,1.3]){const p=make(kn,rn,b3),s=score(train,p);if(!best||s<best.s)best={s,kn,rn,b3,p};}
console.log('BEST',best.s,'kn',best.kn,'rn',best.rn,'b3',best.b3,'valid',score(valid,best.p));score(train,best.p,true);score(valid,best.p,true);
require('fs').writeFileSync('measurements/preamp610a/mic/mic_negative_fit.json',JSON.stringify({score:best.s,kn:best.kn,rn:best.rn,b3:best.b3},null,2));
