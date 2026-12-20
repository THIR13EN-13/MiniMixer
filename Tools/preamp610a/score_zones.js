#!/usr/bin/env node
'use strict';
const fs=require('fs');
const calibration=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function table(name){const block=calibration.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...block.matchAll(/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>({x:+m[1],y:+m[2]}));}
const lo=table('levelLo'),hi=table('levelHi');
function gain(t,x){x=Math.max(t[0].x,Math.min(t.at(-1).x,x));for(let i=0;i<t.length-1;i++)if(x<=t[i+1].x){const u=(x-t[i].x)/(t[i+1].x-t[i].x);return t[i].y+(t[i+1].y-t[i].y)*u;}return t.at(-1).y;}
function read(f){const lines=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=lines[0].split(',');return lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/saturation_measurements.csv');
for(const ver of process.argv.slice(2)){
 const own=read(`measurements/preamp610a/${ver}/saturation_measurements.csv`);
 const zones={knee:[],high:[],oneK:[]};
 for(const r of ref){
  const o=own.find(o=>o.frequency===r.frequency&&o.input_gain===r.input_gain&&o.level===r.level&&o.amplitude===r.amplitude);
  if(!o)continue;
  const z=r.amplitude*Math.pow(10,gain(r.input_gain>.75?hi:lo,r.level)/20);
  const dg=Math.abs(o.gain_db-r.gain_db),dt=Math.abs(100*(o.thd-r.thd));
  if(r.frequency===50&&z>=.7&&z<=1.4)zones.knee.push({dg,dt});
  if(r.frequency===50&&z>=4)zones.high.push({dg,dt});
  if(r.frequency===1000&&[.25,.5].includes(r.amplitude))zones.oneK.push({dg,dt});
 }
 const summarize=a=>({n:a.length,gainMAE:+(a.reduce((s,x)=>s+x.dg,0)/Math.max(1,a.length)).toFixed(3),thdMAE:+(a.reduce((s,x)=>s+x.dt,0)/Math.max(1,a.length)).toFixed(3)});
 console.log(ver,Object.fromEntries(Object.entries(zones).map(([k,v])=>[k,summarize(v)])));
}
