#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const ls=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const cal=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function points(name){const block=cal.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...block.matchAll(/\{\s*([\d.]+),\s*([-\d.]+)\s*\}/g)].map(m=>[+m[1],+m[2]]);}
const levels=points('levelLo'),outputs=points('outputGain');
const colorBlock=cal.match(/colorLo\[\] = \{([\s\S]*?)\};/)[1];
const colors=[...colorBlock.matchAll(/\{\s*([\d.]+),\s*([-\d.]+),\s*([-\d.]+)\s*\}/g)].map(m=>[+m[1],+m[2],+m[3]]);
function interp(pp,x){if(x<=pp[0][0])return pp[0][1];for(let i=1;i<pp.length;i++)if(x<=pp[i][0]){const a=pp[i-1],b=pp[i];return a[1]+(b[1]-a[1])*(x-a[0])/(b[0]-a[0]);}return pp.at(-1)[1];}
const mic=Math.pow(10,15/20);
const N=512,table=Array.from({length:N},(_,i)=>Math.sin(2*Math.PI*i/N));
function transfer(x,p){
 let u=x;
 if(x>p.ipKp)u=p.ipKp+p.ipRp*Math.tanh((x-p.ipKp)/p.ipRp);
 else if(x<p.ipKn)u=p.ipKn-p.ipRn*Math.tanh((-x+p.ipKn)/p.ipRn);
 const ad=Math.abs(u),knee=Math.max(0,ad-p.ipCompStart);
 x=u-(p.ipB2+(u>0?p.ipB2Pos*knee:0))*u*u-p.ipB3*u*u*u-Math.sign(u)*p.ipComp*knee*knee;
 let z=x*mic*p.levelGain;
 if(z>.611384)z=.611384+.092292*Math.tanh((z-.611384)/.092292);
 else if(z<-.462561)z=-.462561-.740875*Math.tanh((-z-.462561)/.740875);
 let y=z-p.b2*z*z-p.b3*z*z*z;
 if(y>p.kp)y=p.kp+p.rp*Math.tanh((y-p.kp)/p.rp);
 else if(y<p.kn)y=p.kn-p.rn*Math.tanh((-y+p.kn)/p.rn);
 return y*p.outputGain;
}
function simulate(r,p){
 const re=Array(9).fill(0),im=Array(9).fill(0);
 for(let i=0;i<N;i++){const y=transfer(r.amplitude*table[i],p);for(let h=1;h<=8;h++){const j=(h*i)%N;re[h]+=y*table[j];im[h]+=y*table[(j+N/4)%N];}}
 return Array.from({length:9},(_,h)=>h?2/N*Math.hypot(re[h],im[h]):0);
}
function params(L,kp=.09,rp=.075,kn=-.075,rn=.09,output=.18){const c=colors.reduce((best,row)=>Math.abs(row[0]-L)<Math.abs(best[0]-L)?row:best,colors[0]);return {levelGain:Math.pow(10,interp(levels,L)/20),b2:c[1],b3:c[2],kp,rp,kn,rn,outputGain:Math.pow(10,interp(outputs,output)/20),ipKp:.013,ipRp:.004,ipKn:-.008,ipRn:.032068,ipB2:.174601,ipB3:1.1,ipCompStart:1,ipComp:0,ipB2Pos:0};}
if(require.main===module){
 const own=read(process.argv[2]||'measurements/preamp610a/own36/mic_level_own.csv');
 for(const L of [.25,.68,.75,.81,.875])for(const a of [.008,.013,.02,.04]){
  const o=own.find(o=>o.frequency===1000&&o.level===L&&o.amplitude===a);if(!o)continue;
  const r={amplitude:a},s=simulate(r,params(L));
  console.log(`L${L} A${a} dGmodel-own${(20*Math.log10(s[1]/o.fundamental)).toFixed(2)} dH2${(20*Math.log10(s[2]/o.h2)).toFixed(1)} dH3${(20*Math.log10(s[3]/o.h3)).toFixed(1)}`);
 }
}
module.exports={read,simulate,params,transfer};
