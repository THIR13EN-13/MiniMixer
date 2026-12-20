#!/usr/bin/env node
'use strict';
const fs=require('fs');
const file=process.argv[2]||'measurements/preamp610a/mic/mic_level_reference.csv';
const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});
for(const f of [50,1000]){
 console.log('FREQ',f,'rows',rows.filter(r=>r.frequency===f).length);
 for(const level of [...new Set(rows.map(r=>r.level))].sort((a,b)=>a-b)){
  const rr=rows.filter(r=>r.frequency===f&&r.level===level).sort((a,b)=>a.amplitude-b.amplitude);
  console.log('L'+level.toFixed(3),rr.map(r=>`${r.amplitude}:G${r.gain_db.toFixed(1)}/T${(100*r.thd).toFixed(1)}`).join(' '));
 }
}
