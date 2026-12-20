#!/usr/bin/env node
'use strict';
const fs=require('fs');
const calibration=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function table(name){const block=calibration.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...block.matchAll(/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>({x:+m[1],y:+m[2]}));}
const lo=table('levelLo'),hi=table('levelHi');
function gain(t,x){x=Math.max(t[0].x,Math.min(t.at(-1).x,x));for(let i=0;i<t.length-1;i++)if(x<=t[i+1].x){const u=(x-t[i].x)/(t[i+1].x-t[i].x);return t[i].y+(t[i+1].y-t[i].y)*u;}return t.at(-1).y;}
function read(f){const lines=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/saturation_measurements.csv'),own=read('measurements/preamp610a/own15/saturation_measurements.csv');
const rows=[];
for(const r of ref.filter(r=>r.frequency===50)){
 const o=own.find(o=>o.frequency===50&&o.input_gain===r.input_gain&&o.level===r.level&&o.amplitude===r.amplitude);
 const g=gain(r.input_gain>.75?hi:lo,r.level);
 rows.push({z:r.amplitude*Math.pow(10,g/20),ig:r.input_gain,l:r.level,a:r.amplitude,dg:o.gain_db-r.gain_db,dt:100*(o.thd-r.thd)});
}
rows.sort((a,b)=>a.z-b.z);
for(const r of rows)if(r.a>=.1)console.log(`z=${r.z.toFixed(3)} ig=${r.ig} L=${r.level} A=${r.a} dG=${r.dg.toFixed(2)} dTHD=${r.dt.toFixed(1)}`);
