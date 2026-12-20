#!/usr/bin/env node
'use strict';
const fs=require('fs'),path=require('path');
function read(f){const ls=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});}
const csv=process.argv[2],index=Number(process.argv[3]),binsN=Number(process.argv[4]||24);
const r=read(csv)[index],file=path.join(path.dirname(csv),`${path.basename(csv)}_raw_${index}.csv`);
const rows=fs.readFileSync(file,'utf8').trim().split(/\r?\n/).slice(1).map(l=>l.split(',').map(Number));
const xy=[];for(let n=0;n<rows.length-r.latency;n++)xy.push([rows[n][1],rows[n+r.latency][2]]);
const bins=Array.from({length:binsN},()=>({s:0,n:0,min:1e9,max:-1e9}));
for(const [x,y] of xy){const b=Math.max(0,Math.min(binsN-1,Math.floor((x/r.amplitude+1)*.5*binsN)));bins[b].s+=y;bins[b].n++;bins[b].min=Math.min(bins[b].min,y);bins[b].max=Math.max(bins[b].max,y);}
console.log(`i${index} f${r.frequency} L${r.level} A${r.amplitude} gain${r.gain_db.toFixed(2)} thd${(100*r.thd).toFixed(1)}`);
bins.forEach((b,i)=>{if(b.n)console.log(((i+.5)/binsN*2-1).toFixed(3),(b.s/b.n).toFixed(5),b.min.toFixed(5),b.max.toFixed(5),b.n);});
