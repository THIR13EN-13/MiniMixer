#!/usr/bin/env node
'use strict';
const fs=require('fs');
const path=require('path');
const dir='measurements/preamp610a';
const calibration=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function points(name,color=false){const block=calibration.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...block.matchAll(color?/\{\s*([\d.]+),\s*(-?[\d.]+),\s*(-?[\d.]+)\s*\}/g:/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>color?{x:+m[1],b2:+m[2],b3:+m[3]}:{x:+m[1],y:+m[2]});}
function interp(t,x,key='y'){x=Math.max(t[0].x,Math.min(t[t.length-1].x,x));for(let i=0;i<t.length-1;i++)if(x<=t[i+1].x){const u=(x-t[i].x)/(t[i+1].x-t[i].x);return t[i][key]+(t[i+1][key]-t[i][key])*u;}return t[t.length-1][key];}
const levelLo=points('levelLo'),levelHi=points('levelHi'),outTable=points('outputGain');
const colorLo=points('colorLo',true),colorHi=points('colorHi',true);
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/);const h=lines[0].split(',');return lines.slice(1).map(line=>{const v=line.split(',');const r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const outGain=Math.pow(10,interp(outTable,.125)/20);
const rows=read(path.join(dir,'saturation_measurements.csv')).filter(r=>r.frequency===1000);
const cases=rows.filter(r=>[.625,.75,.875,1].some(l=>Math.abs(l-r.level)<1e-6)).map(r=>{
  const hi=r.input_gain>.75;
  const g=Math.pow(10,interp(hi?levelHi:levelLo,r.level)/20);
  const colors=hi?colorHi:colorLo;
  return {...r,g,z:r.amplitude*g,b2:interp(colors,r.level,'b2'),b3:interp(colors,r.level,'b3'),targetFund:r.fundamental/outGain};
});
const N=512,angles=Array.from({length:N},(_,i)=>2*Math.PI*i/N);
const basis=[];for(let h=1;h<=6;h++)basis.push(angles.map(a=>({s:Math.sin(h*a),c:Math.cos(h*a)})));
function clip(z,p){
  if(z>p.kp)return p.kp+p.rp*Math.tanh((z-p.kp)/p.rp);
  if(z<-p.kn)return -p.kn-p.rn*Math.tanh((-z-p.kn)/p.rn);
  return z;
}
function curve(r,z,p){const u=clip(z,p);return u-r.b2*u*u-r.b3*u*u*u;}
function spectrum(r,p){
  const re=new Float64Array(7),im=new Float64Array(7);
  for(let i=0;i<N;i++){
    const y=curve(r,r.z*Math.sin(angles[i]),p);
    for(let h=1;h<=6;h++){re[h]+=y*basis[h-1][i].s;im[h]+=y*basis[h-1][i].c;}
  }
  return Array.from({length:7},(_,h)=>h?2/N*Math.hypot(re[h],im[h]):0);
}
function score(p,detail=false){
  let error=0,count=0;const details=[];
  for(const r of cases){
    const a=spectrum(r,p);
    const dg=20*Math.log10(a[1]/r.targetFund);
    let local=2.5*dg*dg;const ds=[];
    for(let h=2;h<=6;h++){
      const ref=20*Math.log10(Math.max(1e-12,r['h'+h]/r.fundamental));
      if(ref<-72)continue;
      const own=20*Math.log10(Math.max(1e-12,a[h]/a[1]));
      const weight=h<=3?1:(h<=5?.55:.25);
      local+=weight*(own-ref)**2;
      if(h<=3)ds.push(+(own-ref).toFixed(1));
    }
    error+=local;count++;
    if(detail)details.push({ig:r.input_gain,l:r.level,a:r.amplitude,z:+r.z.toFixed(3),dg:+dg.toFixed(2),d2:ds[0],d3:ds[1]});
  }
  return {score:error/count,details};
}
const initial={kp:.60,kn:.65,rp:.35,rn:.45};
let best={...initial},bestScore=score(best).score;
let seed=987654321;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={kp:[.25,1.5],kn:[.25,1.8],rp:[.05,1.2],rn:[.05,1.2]};
for(let iter=0;iter<1600;iter++){
  const p={...best};const keys=Object.keys(bounds);const mutations=iter<700?2:1;
  for(let m=0;m<mutations;m++){
    const key=keys[Math.floor(rand()*keys.length)];const [lo,hi]=bounds[key];
    const span=(hi-lo)*(iter<700?.18:.04);
    p[key]=Math.max(lo,Math.min(hi,p[key]+(rand()*2-1)*span));
  }
  const s=score(p).score;
  if(s<bestScore){best=p;bestScore=s;if(iter%100===0)console.log('iter',iter,'score',bestScore.toFixed(3));}
}
console.log('BEST',bestScore,best);
const result=score(best,true);console.table(result.details.filter(r=>r.a!==.01&&r.a!==.03125));
fs.writeFileSync(path.join(dir,'bounded_saturation_fit.json'),JSON.stringify({score:bestScore,parameters:best},null,2));
