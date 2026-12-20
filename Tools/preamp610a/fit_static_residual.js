#!/usr/bin/env node
'use strict';
const fs=require('fs');
const cal=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function table(name){const b=cal.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...b.matchAll(/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>({x:+m[1],y:+m[2]}));}
const lt=table('levelLo'),ot=table('outputGain');
function interp(t,x){x=Math.max(t[0].x,Math.min(t.at(-1).x,x));for(let i=0;i<t.length-1;i++)if(x<=t[i+1].x){const u=(x-t[i].x)/(t[i+1].x-t[i].x);return t[i].y+(t[i+1].y-t[i].y)*u;}return t.at(-1).y;}
function read(f){const ls=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/saturation_measurements.csv'),own=read('measurements/preamp610a/final_v4/saturation_own.csv');
const N=2048,powers=[2,3,4,5,6,7,8,9],cut=2.2;
const cache=new Map();
function bases(A,g,f){const key=`${A}|${g}|${f}`;if(cache.has(key))return cache.get(key);const out=powers.map(()=>Array.from({length:11},()=>[0,0]));for(let i=0;i<N;i++){const th=2*Math.PI*i/N,z=A*g*Math.sin(th),gate=Math.exp(-((z/cut)*(z/cut)));for(let j=0;j<powers.length;j++){const y=z**powers[j]*gate;for(let h=1;h<=10;h++){const a=h*th;out[j][h][0]+=2/N*y*Math.sin(a);out[j][h][1]+=2/N*y*Math.cos(a);}}}cache.set(key,out);return out;}
function solve(A,b,lambda){const n=A[0].length,M=Array.from({length:n},()=>Array(n+1).fill(0));for(let i=0;i<A.length;i++)for(let j=0;j<n;j++){for(let k=0;k<n;k++)M[j][k]+=A[i][j]*A[i][k];M[j][n]+=A[i][j]*b[i];}for(let j=0;j<n;j++)M[j][j]+=lambda;for(let k=0;k<n;k++){let p=k;for(let i=k+1;i<n;i++)if(Math.abs(M[i][k])>Math.abs(M[p][k]))p=i;[M[k],M[p]]=[M[p],M[k]];const d=M[k][k];if(Math.abs(d)<1e-20)continue;for(let j=k;j<=n;j++)M[k][j]/=d;for(let i=0;i<n;i++)if(i!==k){const q=M[i][k];for(let j=k;j<=n;j++)M[i][j]-=q*M[k][j];}}return M.map(r=>r[n]);}
function fit(level,holdout,regularization){
 const X=[],Y=[],meta=[];
 for(const r of ref.filter(r=>r.frequency<=1000&&r.input_gain===0&&Math.abs(r.level-level)<1e-7&&r.amplitude>=.1)){
  if(holdout!=null&&Math.abs(r.amplitude-holdout)<1e-8)continue;
  const o=own.find(o=>o.frequency===r.frequency&&o.input_gain===0&&Math.abs(o.level-level)<1e-7&&o.amplitude===r.amplitude);if(!o)continue;
  const g=Math.pow(10,interp(lt,level)/20),og=Math.pow(10,interp(ot,r.output)/20),B=bases(r.amplitude,g,r.frequency);
  for(let h=2;h<=8;h++){if(h*r.frequency>6000)continue;const rp=r['h'+h],op=o['h'+h],pr=r['h'+h+'_phase']*Math.PI/180,po=o['h'+h+'_phase']*Math.PI/180;const target=[rp*Math.cos(pr)-op*Math.cos(po),rp*Math.sin(pr)-op*Math.sin(po)];const rel=rp/r.fundamental;const weight=Math.min(1,Math.max(.05,(20*Math.log10(Math.max(rel,1e-6))+65)/35));
   for(const coord of [0,1]){X.push(B.map(b=>b[h][coord]*og*weight));Y.push(target[coord]*weight);meta.push({r,h,coord});}
  }
 }
 const scale=Array.from({length:powers.length},(_,j)=>Math.sqrt(X.reduce((s,row)=>s+row[j]**2,0)/X.length));
 const XS=X.map(row=>row.map((v,j)=>v/Math.max(1e-10,scale[j])));const raw=solve(XS,Y,regularization);const coef=raw.map((v,j)=>v/Math.max(1e-10,scale[j]));
 let base=0,error=0;for(let i=0;i<Y.length;i++){const pred=X[i].reduce((s,v,j)=>s+v*coef[j],0);base+=Y[i]**2;error+=(Y[i]-pred)**2;}
 return {level,holdout,base:Math.sqrt(base/Y.length),rms:Math.sqrt(error/Y.length),coef};
}
for(const level of [.625,.75,.875,1]){const s=fit(level,null,1e-3);console.log('L',level,'base',s.base.toFixed(5),'fit',s.rms.toFixed(5),'ratio',(s.rms/s.base).toFixed(3),'coef',s.coef.map(x=>x.toFixed(4)).join(','));}
for(const level of [.75,.875,1]){const s=fit(level,.25,1e-3);console.log('HOLDOUT L',level,'train',s.rms.toFixed(5),'coef',s.coef.map(x=>x.toFixed(4)).join(','));}
