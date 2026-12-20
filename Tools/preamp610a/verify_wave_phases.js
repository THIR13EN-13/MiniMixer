#!/usr/bin/env node
'use strict';
const fs=require('fs'),path=require('path');
const csv=process.argv[2],rawPrefix=process.argv[3],indices=process.argv.slice(4).map(Number);
const dir=path.dirname(csv),base=path.basename(csv);
const lines=fs.readFileSync(csv,'utf8').trim().split(/\r?\n/),head=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};head.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});
for(const i of indices){const r=rows[i];const file=rawPrefix==='unused'?path.join(dir,`${base}_raw_${i}.csv`):path.join(dir,`${rawPrefix}_${i}.csv`);const ls=fs.readFileSync(file,'utf8').trim().split(/\r?\n/).slice(1);const w=ls.map(l=>{const v=l.split(',');return [+v[1],+v[2]];});
 // Recover source phase directly by fitting input at fundamental over all samples.
 const N=w.length;let ir=0,ic=0;for(let n=0;n<N;n++){const a=2*Math.PI*r.frequency*n/r.sample_rate;ir+=w[n][0]*Math.sin(a);ic+=w[n][0]*Math.cos(a);}const phi=Math.atan2(ic,ir);
 let text=`i${i} f${r.frequency} lat${r.latency} phi${(phi*180/Math.PI).toFixed(1)}`;
 for(let h=1;h<=3;h++){let s=0,c=0;for(let n=0;n<N;n++){const a=h*(2*Math.PI*r.frequency*n/r.sample_rate+phi);s+=w[n][1]*Math.sin(a);c+=w[n][1]*Math.cos(a);}const phase=Math.atan2(c,s)*180/Math.PI;const stored=h===1?r.phase_comp_deg:r['h'+h+'_phase'];const rawStored=stored-360*h*r.frequency*r.latency/r.sample_rate;let d=phase-rawStored;while(d>180)d-=360;while(d<-180)d+=360;text+=` H${h} calc${phase.toFixed(1)} storedRaw${rawStored.toFixed(1)} d${d.toFixed(1)}`;}
 console.log(text);
}
