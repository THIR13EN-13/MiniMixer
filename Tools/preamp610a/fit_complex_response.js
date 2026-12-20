#!/usr/bin/env node
'use strict';
const fs=require('fs');
const refFile=process.argv[2]||'measurements/preamp610a/reference_measurements.csv';
const ownFile=process.argv[3]||'measurements/preamp610a/own/dense_measurements.csv';
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/);const h=lines[0].split(',');return lines.slice(1).map(line=>{const v=line.split(',');const r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(refFile),own=read(ownFile);
const points=[];
for(const r of ref.filter(r=>r.group==='frequency'&&r.input_gain===0&&Math.abs(r.level-.380584716797)<1e-6)){
  const o=own.find(x=>x.group==='frequency'&&x.frequency===r.frequency&&x.input_gain===r.input_gain&&Math.abs(x.level-r.level)<1e-6&&Math.abs(x.amplitude-r.amplitude)<1e-9);
  if(!o||r.frequency<2000)continue;
  const magnitude=Math.pow(10,(r.gain_db-o.gain_db)/20);
  const phase=(r.phase_comp_deg-o.phase_comp_deg)*Math.PI/180;
  points.push({f:r.frequency,h:{re:magnitude*Math.cos(phase),im:magnitude*Math.sin(phase)}});
}
function solve(matrix,vector){const n=vector.length;for(let i=0;i<n;i++){let p=i;for(let j=i+1;j<n;j++)if(Math.abs(matrix[j][i])>Math.abs(matrix[p][i]))p=j;[matrix[i],matrix[p]]=[matrix[p],matrix[i]];[vector[i],vector[p]]=[vector[p],vector[i]];const pivot=matrix[i][i];if(Math.abs(pivot)<1e-12)return null;for(let j=i;j<n;j++)matrix[i][j]/=pivot;vector[i]/=pivot;for(let k=0;k<n;k++)if(k!==i){const q=matrix[k][i];for(let j=i;j<n;j++)matrix[k][j]-=q*matrix[i][j];vector[k]-=q*vector[i];}}return vector;}
function fit(mode){
  const count=mode==='first'?2:4;
  const ata=Array.from({length:count},()=>Array(count).fill(0)),atb=Array(count).fill(0);
  for(const p of points){
    const w=2*Math.PI*p.f/48000;
    const z1={re:Math.cos(w),im:-Math.sin(w)},z2={re:Math.cos(2*w),im:-Math.sin(2*w)},H=p.h;
    const negHz1={re:-(H.re*z1.re-H.im*z1.im),im:-(H.re*z1.im+H.im*z1.re)};
    const negHz2={re:-(H.re*z2.re-H.im*z2.im),im:-(H.re*z2.im+H.im*z2.re)};
    const cols=mode==='first'?[z1,negHz1]:[z1,z2,negHz1,negHz2];
    const target={re:H.re-1,im:H.im};
    for(const part of ['re','im']){
      const row=cols.map(c=>c[part]),y=target[part];
      for(let i=0;i<count;i++){atb[i]+=row[i]*y;for(let j=0;j<count;j++)ata[i][j]+=row[i]*row[j];}
    }
  }
  const x=solve(ata,atb);if(!x)return null;
  const b=mode==='first'?[1,x[0],0]:[1,x[0],x[1]];
  const a=mode==='first'?[1,x[1],0]:[1,x[2],x[3]];
  let error=0;
  for(const p of points){const h=response({b,a},p.f);error+=(h.re-p.h.re)**2+(h.im-p.h.im)**2;}
  return {b,a,rmse:Math.sqrt(error/points.length)};
}
function response(filter,f){const w=2*Math.PI*f/48000;const z1={re:Math.cos(w),im:-Math.sin(w)},z2={re:Math.cos(2*w),im:-Math.sin(2*w)};const num={re:filter.b[0]+filter.b[1]*z1.re+filter.b[2]*z2.re,im:filter.b[1]*z1.im+filter.b[2]*z2.im};const den={re:1+filter.a[1]*z1.re+filter.a[2]*z2.re,im:filter.a[1]*z1.im+filter.a[2]*z2.im};const d=den.re*den.re+den.im*den.im;return {re:(num.re*den.re+num.im*den.im)/d,im:(num.im*den.re-num.re*den.im)/d};}
function objective(f){
  if(Math.abs(f.a[2])>=.98||Math.abs(f.a[1])>=1.95)return 1e9;
  let error=0;
  for(const p of points){
    const h=response(f,p.f);
    const targetDb=20*Math.log10(Math.max(1e-9,Math.hypot(p.h.re,p.h.im)));
    const ownDb=20*Math.log10(Math.max(1e-9,Math.hypot(h.re,h.im)));
    const targetPhase=Math.atan2(p.h.im,p.h.re),ownPhase=Math.atan2(h.im,h.re);
    let dp=(ownPhase-targetPhase)*180/Math.PI;
    while(dp>180)dp-=360;while(dp<-180)dp+=360;
    error+=(ownDb-targetDb)**2+0.006*dp*dp;
  }
  return error/points.length;
}
let best={b:[1,0,0],a:[1,0,0]},bestError=objective(best);
let seed=246813579;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
for(let iter=0;iter<18000;iter++){
  const candidate={b:[1,...best.b.slice(1)],a:[1,...best.a.slice(1)]};
  const keys=[1,2,3,4];const mutations=iter<7000?2:1;
  for(let m=0;m<mutations;m++){
    const k=keys[Math.floor(rand()*keys.length)];
    const span=iter<7000?.22:(iter<14000?.06:.015);
    const value=candidate[k<=2?'b':'a'][k<=2?k:k-2];
    candidate[k<=2?'b':'a'][k<=2?k:k-2]=value+(rand()*2-1)*span;
  }
  const error=objective(candidate);
  if(error<bestError){best=candidate;bestError=error;}
}
console.log('direct fit',bestError,best);
for(const p of points){const h=response(best,p.f);console.log(`${p.f} target=${(20*Math.log10(Math.hypot(p.h.re,p.h.im))).toFixed(3)}/${(Math.atan2(p.h.im,p.h.re)*180/Math.PI).toFixed(2)} fit=${(20*Math.log10(Math.hypot(h.re,h.im))).toFixed(3)}/${(Math.atan2(h.im,h.re)*180/Math.PI).toFixed(2)}`);}
