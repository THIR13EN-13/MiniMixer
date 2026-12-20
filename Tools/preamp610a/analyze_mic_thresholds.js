#!/usr/bin/env node
'use strict';
const fs=require('fs');
const cal=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function table(name){const b=cal.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...b.matchAll(/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>({x:+m[1],y:+m[2]}));}
const lt=table('levelLo');
function gain(x){for(let i=0;i<lt.length-1;i++)if(x<=lt[i+1].x){const u=(x-lt[i].x)/(lt[i+1].x-lt[i].x);return lt[i].y+u*(lt[i+1].y-lt[i].y);}return lt.at(-1).y;}
const lines=fs.readFileSync('measurements/preamp610a/mic/mic_level_reference.csv','utf8').trim().split(/\r?\n/),h=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});
for(const f of [50,1000]){
 console.log('F',f);
 for(const L of [...new Set(rows.map(r=>r.level))].sort((a,b)=>a-b)){
  const rr=rows.filter(r=>r.frequency===f&&r.level===L).sort((a,b)=>a.amplitude-b.amplitude);
  const onset=rr.find(r=>r.thd>.03);
  const a=onset?.amplitude;
  console.log('L',L,'dB',gain(L).toFixed(2),'A_thd3%',a,'z',a? (a*Math.pow(10,gain(L)/20)).toFixed(3):'-');
 }
}
