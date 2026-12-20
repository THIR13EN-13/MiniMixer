#!/usr/bin/env node
'use strict';
const fs=require('fs');
const path=require('path');
const dir='measurements/preamp610a';
const calibration=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function points(name,color=false){const block=calibration.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...block.matchAll(color?/\{\s*([\d.]+),\s*(-?[\d.]+),\s*(-?[\d.]+)\s*\}/g:/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>color?{x:+m[1],b2:+m[2],b3:+m[3]}:{x:+m[1],y:+m[2]});}
function interp(t,x,key='y'){x=Math.max(t[0].x,Math.min(t[t.length-1].x,x));for(let i=0;i<t.length-1;i++)if(x<=t[i+1].x){const u=(x-t[i].x)/(t[i+1].x-t[i].x);return t[i][key]+(t[i+1][key]-t[i][key])*u;}return t[t.length-1][key];}
const levelLo=points('levelLo'),levelHi=points('levelHi');
const colorLo=points('colorLo',true),colorHi=points('colorHi',true);
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/);const h=lines[0].split(',');return lines.slice(1).map(line=>{const v=line.split(',');const r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(path.join(dir,'saturation_measurements.csv'));
const own=read(path.join(dir,'own6/saturation_measurements.csv'));
const cases=[];
for(const r of ref){
  if(![50,100,1000].includes(r.frequency)||![.1,.25,.5].includes(r.amplitude))continue;
  if(![.625,.75,.875,1].some(l=>Math.abs(l-r.level)<1e-6))continue;
  const o=own.find(x=>x.frequency===r.frequency&&x.input_gain===r.input_gain&&x.level===r.level&&x.amplitude===r.amplitude);
  if(!o)continue;
  const hi=r.input_gain>.75;
  const g=Math.pow(10,interp(hi?levelHi:levelLo,r.level)/20);
  const c=interp(hi?colorHi:colorLo,r.level,'b2');
  const d=interp(hi?colorHi:colorLo,r.level,'b3');
  cases.push({r,o,g,b2:c,b3:d});
}
const rate=48000,pi=Math.PI;
function clip(z){if(z>.611384)return .611384+.092292*Math.tanh((z-.611384)/.092292);if(z<-.462561)return -.462561-.740875*Math.tanh((-z-.462561)/.740875);return z;}
function runCase(c,p){
  const cycles=4,samples=Math.round(rate/c.r.frequency*cycles),warm=samples;
  const tables=[];
  for(let h=1;h<=6;h++){const s=new Float64Array(samples),co=new Float64Array(samples);for(let i=0;i<samples;i++){const a=2*pi*h*cycles*i/samples;s[i]=Math.sin(a);co[i]=Math.cos(a);}tables.push({s,co});}
  const result=[];
  for(let mode=0;mode<2;mode++){
    let phase=0,flux=0;const re=new Float64Array(7),im=new Float64Array(7);
    const phaseStep=2*pi*c.r.frequency/rate;
    for(let n=0;n<warm+samples;n++){
      const z=c.r.amplitude*c.g*Math.sin(phase);phase+=phaseStep;if(phase>=2*pi)phase-=2*pi;
      const u=clip(z);let y=u-c.b2*u*u-c.b3*u*u*u;
      if(mode===1){flux=p.a*flux+(1-p.a)*y;const f=Math.max(0,Math.abs(flux)-p.threshold);y*=1-p.k*Math.pow(f,p.power);}
      if(n>=warm){const i=n-warm;for(let h=1;h<=6;h++){re[h]+=y*tables[h-1].s[i];im[h]+=y*tables[h-1].co[i];}}
    }
    result.push(Array.from({length:7},(_,h)=>h?2/samples*Math.hypot(re[h],im[h]):0));
  }
  return result;
}
function score(p,detail=false){
  let error=0,count=0;const rows=[];
  for(const c of cases){
    const [s,d]=runCase(c,p);
    const dg=20*Math.log10(d[1]/s[1]);
    const target=c.r.gain_db-c.o.gain_db;
    let local=2*(dg-target)**2;const dh=[];
    for(let h=2;h<=5;h++){
      const ref=20*Math.log10(Math.max(1e-10,c.r['h'+h]/c.r.fundamental));
      if(ref<-72)continue;
      const change=20*Math.log10((d[h]/d[1])/(s[h]/s[1]));
      const predicted=c.o.gain_db*0+change; // only harmonic delta is used
      const ownRel=20*Math.log10(c.o['h'+h]/c.o.fundamental)+change;
      const e=ownRel-ref;local+=(h<=3?1:.45)*e*e;if(h<=3)dh.push(+e.toFixed(1));
    }
    error+=local;count++;
    if(detail&&c.r.amplitude>=.25)rows.push({f:c.r.frequency,ig:c.r.input_gain,l:c.r.level,a:c.r.amplitude,need:+target.toFixed(2),model:+dg.toFixed(2),d2:dh[0],d3:dh[1]});
  }
  return {score:error/count,rows};
}
const initial={fc:45,k:1.0,power:2,threshold:.03,a:Math.exp(-2*pi*45/rate)};
let best={...initial},bestScore=score(best).score;
let seed=135792468;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
for(let iter=0;iter<450;iter++){
  const p={...best};const key=['fc','k','power','threshold'][Math.floor(rand()*4)];
  const bounds={fc:[8,180],k:[0,12],power:[1,4],threshold:[0,.35]};
  const span={fc:iter<200?35:10,k:iter<200?2:.6,power:.35,threshold:.06}[key];
  p[key]=Math.max(bounds[key][0],Math.min(bounds[key][1],p[key]+(rand()*2-1)*span));
  p.a=Math.exp(-2*pi*p.fc/rate);
  const s=score(p).score;
  if(s<bestScore){best=p;bestScore=s;if(iter%25===0)console.log('iter',iter,bestScore.toFixed(3),best);}
}
console.log('BEST',bestScore,best);const result=score(best,true);console.table(result.rows.filter(r=>r.f===50&&r.ig===0));
fs.writeFileSync(path.join(dir,'flux_fit.json'),JSON.stringify({score:bestScore,parameters:best},null,2));
