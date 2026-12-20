#!/usr/bin/env node
'use strict';
const fs=require('fs');
function rd(f){const lines=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});}
const dir='measurements/preamp610a/rate441';
const ref=rd(dir+'/near_reference.csv'),own=rd(dir+'/near_own.csv');
for(const f of [18000,19000,19500,19800,20000,20200]){
 const a=ref.filter(x=>x.frequency===f),b=own.filter(x=>x.frequency===f);
 console.log(f,'ref',a.map(x=>x.gain_db.toFixed(3)).join(','),'own',b.map(x=>x.gain_db.toFixed(3)).join(','),'d',a.map((x,i)=>(b[i].gain_db-x.gain_db).toFixed(3)).join(','));
}
