#!/usr/bin/env node
'use strict';
const {read,simulate,params}=require('./mic_static_fit_fast.js');
const ref=read('measurements/preamp610a/mic/mic_reference.csv').filter(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.output===.125&&r.frequency===1000);
function base(){const p=params(.25,.089178,.032072,-.077117,.134695,.125);Object.assign(p,{ipKp:.016718,ipRp:.002082,ipKn:-.028577,ipRn:.01645,ipB2:-.013518,ipB3:.937449});return p;}
function score(p,rows,detail=false){let e=0,n=0;for(const r of rows){const a=simulate(r,p);for(let h=1;h<=6;h++){const t=h===1?r.fundamental:r['h'+h];if(h>1&&t/r.fundamental<.005)continue;const w=h===1?2:h===2?1.4:h===3?1.1:.25;const d=20*Math.log10(Math.max(a[h],1e-10)/Math.max(t,1e-10));e+=w*Math.min(100,d*d);n+=w;}if(detail)console.log('A',r.amplitude,'G',(20*Math.log10(a[1]/r.fundamental)).toFixed(2),'H2',(20*Math.log10(a[2]/r.h2)).toFixed(1),'H3',(20*Math.log10(a[3]/r.h3)).toFixed(1));}return e/n;}
const rows=ref.filter(r=>[.02,.04,.08,.16,.32].includes(r.amplitude));
let best=null;
for(const start of [.018,.022,.026,.030,.034])for(const comp of [0,1,2,3,4,6,8,12]){const p=base();p.ipCompStart=start;p.ipComp=comp;const s=score(p,rows);if(!best||s<best.s)best={s,start,comp,p};}
console.log('BEST',best.s,'start',best.start,'comp',best.comp);score(best.p,rows,true);
require('fs').writeFileSync('measurements/preamp610a/mic/mic_compression_scan.json',JSON.stringify({score:best.s,start:best.start,comp:best.comp},null,2));
