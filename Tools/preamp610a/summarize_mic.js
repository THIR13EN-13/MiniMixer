#!/usr/bin/env node
'use strict';
const fs=require('fs');
const file=process.argv[2]||'measurements/preamp610a/mic/mic_reference.csv';
const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});
function find(pad,ig,f,a){return rows.filter(r=>r.input_pad===pad&&r.input_gain===ig&&r.frequency===f).reduce((b,r)=>!b||Math.abs(r.amplitude-a)<Math.abs(b.amplitude-a)?r:b,null);}
for(const pad of [0,1])for(const ig of [0,1]){
 console.log(`PAD ${pad} IG ${ig}`);
 for(const f of [50,1000]){
  process.stdout.write(` F${f}\n`);
  for(const a of [.001,.003,.01,.02,.04,.08,.16,.32]){
   const r=find(pad,ig,f,a);if(!r){console.log(' missing',a);continue;}
   const db=h=>20*Math.log10(Math.max(1e-12,r['h'+h]/r.fundamental));
   console.log(` A${r.amplitude.toFixed(4)} G ${r.gain_db.toFixed(2)} THD ${(100*r.thd).toFixed(2)} H2 ${db(2).toFixed(1)} H3 ${db(3).toFixed(1)}`);
  }
 }
}
