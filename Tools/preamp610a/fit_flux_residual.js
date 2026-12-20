#!/usr/bin/env node
'use strict';
// Fit residual complex harmonics with memoryless and leaky-integrator flux bases.
const fs=require('fs');
const cal=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function table(name){const b=cal.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...b.matchAll(/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>({x:+m[1],y:+m[2]}));}
const lt=table('levelLo'),ht=table('levelHi'),ot=table('outputGain');
function interp(t,x){x=Math.max(t[0].x,Math.min(t.at(-1).x,x));for(let i=0;i<t.length-1;i++)if(x<=t[i+1].x){const u=(x-t[i].x)/(t[i+1].x-t[i].x);return t[i].y+(t[i+1].y-t[i].y)*u;}return t.at(-1).y;}
function read(f){const ls=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read('measurements/preamp610a/saturation_measurements.csv');
const own=read('measurements/preamp610a/final_v4/saturation_own.csv');
const N=4096;
function basisPhasors(A,g,f,p,fp,mode){
 const w=2*Math.PI*f,wp=2*Math.PI*fp;
 const den=w*w+wp*wp;
 const qc=wp*A*g/den,qd=-w*A*g/den;
 if(!Number.isFinite(qc+qd))throw new Error(`bad q f=${f} fp=${fp} A=${A} g=${g}`);
 const out=[];
 for(let h=2;h<=8;h++){
  let s=0,c=0;
  for(let i=0;i<N;i++){
   const th=2*Math.PI*i/N,z=A*g*Math.sin(th);
   const q=qc*Math.sin(th)+qd*Math.cos(th);
   const v=(mode==='q'?q:z);
   const y=Math.pow(v,p);
   const a=h*th;s+=y*Math.sin(a);c+=y*Math.cos(a);
  }
  out[h]=[2/N*s,2/N*c];
 }
 return out;
}
function solve(A,b,lambda){const n=A[0].length;const M=Array.from({length:n},()=>Array(n+1).fill(0));for(let i=0;i<A.length;i++)for(let j=0;j<n;j++){for(let k=0;k<n;k++)M[j][k]+=A[i][j]*A[i][k];M[j][n]+=A[i][j]*b[i];}for(let j=0;j<n;j++)M[j][j]+=lambda;for(let k=0;k<n;k++){let p=k;for(let i=k+1;i<n;i++)if(Math.abs(M[i][k])>Math.abs(M[p][k]))p=i;[M[k],M[p]]=[M[p],M[k]];if(Math.abs(M[k][k])<1e-14)continue;const d=M[k][k];for(let j=k;j<=n;j++)M[k][j]/=d;for(let i=0;i<n;i++)if(i!==k){const q=M[i][k];for(let j=k;j<=n;j++)M[i][j]-=q*M[k][j];}}return M.map(r=>r[n]);}
function run(level,fp,useZ,holdout){
 const rows=[];
 for(const r of ref.filter(r=>r.frequency<=1000&&r.input_gain===0&&Math.abs(r.level-level)<1e-7&&r.amplitude>=.1)){
  const o=own.find(o=>o.frequency===r.frequency&&o.input_gain===0&&Math.abs(o.level-level)<1e-7&&o.amplitude===r.amplitude);if(!o)continue;
  if(holdout!=null&&Math.abs(r.amplitude-holdout)<1e-8)continue;
  const g=Math.pow(10,interp(lt,level)/20),og=Math.pow(10,interp(ot,.125)/20);
  for(let h=2;h<=8;h++){
   if(h*r.frequency>7000)continue;
   const rp=r['h'+h],op=o['h'+h],pr=r['h'+h+'_phase']*Math.PI/180,po=o['h'+h+'_phase']*Math.PI/180;
   const target=[rp*Math.cos(pr)-op*Math.cos(po),rp*Math.sin(pr)-op*Math.sin(po)];
   const rel=rp/Math.max(1e-9,r.fundamental);
   const weight=Math.min(1,Math.max(.03,(20*Math.log10(rel)+65)/35));
   rows.push({r,h,target,weight,g,og});
  }
 }
 const powers=useZ?[2,3,4,5,6,7,8]:[2,3,4,5,6,7,8];
 const X=[],Y=[];
 for(const row of rows){const {r,h,g,og}=row;const qb=powers.map(p=>basisPhasors(r.amplitude,g,r.frequency,p,fp,'q')[h]);const zb=useZ?powers.map(p=>basisPhasors(r.amplitude,g,r.frequency,p,fp,'z')[h]):[];const b=[...qb,...zb];for(const coord of [0,1]){X.push(b.map(v=>v[coord]*og*row.weight));Y.push(row.target[coord]*row.weight);}}
 for(let i=0;i<X.length;i++)for(let j=0;j<X[i].length;j++)if(!Number.isFinite(X[i][j])){const rr=rows[Math.floor(i/2)];console.error('details',{value:X[i][j],g:rr.g,og:rr.og,level,fp,h:rr.h,a:rr.r.amplitude,target:rr.target,weight:rr.weight});throw new Error(`bad X i=${i} j=${j}`);}
 const scale=Array.from({length:X[0].length},(_,j)=>Math.sqrt(X.reduce((s,r)=>s+r[j]*r[j],0)/X.length));
 const XS=X.map(row=>row.map((v,j)=>v/Math.max(1e-12,scale[j])));
 const raw=solve(XS,Y,1e-4);
 const coef=raw.map((v,j)=>v/Math.max(1e-12,scale[j]));
 let base=0,fit=0;for(let i=0;i<Y.length;i++){const pred=X[i].reduce((s,v,j)=>s+v*coef[j],0);fit+=(Y[i]-pred)**2;base+=Y[i]**2;}
 if(!Number.isFinite(fit))throw new Error(`nonfinite fit rows=${rows.length} X=${X.length} scale=${scale}`);
 return {level,fp,useZ,rows:rows.length,base:Math.sqrt(base/Y.length),rms:Math.sqrt(fit/Y.length),coef};
}
for(const level of [.625,.75,.875,1])for(const fp of [3,8,15,30,60]){const s=run(level,fp,false,null);console.log('L',level,'fp',fp,'base',s.base.toFixed(5),'fit',s.rms.toFixed(5),'ratio',(s.rms/s.base).toFixed(3),'coef',s.coef.map(x=>x.toFixed(3)).join(','));}
console.log('HOLDOUT L.875 A.25');
for(const fp of [8,15,30]){const s=run(.875,fp,false,.25);console.log(fp,s.base,s.rms,s.coef);}
