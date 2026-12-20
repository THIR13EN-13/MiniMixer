#!/usr/bin/env node
'use strict';
// Fit a memoryless asymmetric transfer curve to measured 1 kHz harmonics and compression.
const fs=require('fs');
const path=require('path');
const dir='measurements/preamp610a';
const calibration=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function table(name){const block=calibration.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...block.matchAll(/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>({x:+m[1],y:+m[2]}));}
const levelLo=table('levelLo'),levelHi=table('levelHi'),outTable=table('outputGain');
function interp(t,x){x=Math.max(t[0].x,Math.min(t[t.length-1].x,x));for(let i=0;i<t.length-1;i++)if(x<=t[i+1].x){const u=(x-t[i].x)/(t[i+1].x-t[i].x);return t[i].y+(t[i+1].y-t[i].y)*u;}return t[t.length-1].y;}
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/);const h=lines[0].split(',');return lines.slice(1).map(line=>{const v=line.split(',');const r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const outGain=Math.pow(10,interp(outTable,.125)/20);
const rows=read(path.join(dir,'saturation_measurements.csv')).filter(r=>r.frequency===1000);
const cases=rows.filter(r=>[.625,.75,.875,1].some(l=>Math.abs(l-r.level)<1e-6)).map(r=>{
  const g=Math.pow(10,interp(r.input_gain>.75?levelHi:levelLo,r.level)/20);
  return {...r,g,z:r.amplitude*g,targetFund:r.fundamental/outGain};
});
const N=512;
const angles=Array.from({length:N},(_,i)=>2*Math.PI*i/N);
const basis=[];
for(let h=1;h<=6;h++)basis.push(angles.map(a=>({s:Math.sin(h*a),c:Math.cos(h*a)})));

function curve(z,p){
  let y=z-p.a2*z*z-p.a3*z*z*z;
  if(y>p.kp)y=p.kp+p.rp*Math.tanh((y-p.kp)/p.rp);
  else if(y<-p.kn)y=-p.kn-p.rn*Math.tanh((-y-p.kn)/p.rn);
  return y;
}
const cache=new Map();
function spectrum(r,p){
  const key=r.z.toFixed(9);
  // Parameters change during search, so caching only applies inside one score call.
  let re=new Float64Array(7),im=new Float64Array(7);
  for(let i=0;i<N;i++){
    const z=r.z*Math.sin(angles[i]);
    const y=curve(z,p);
    for(let h=1;h<=6;h++){re[h]+=y*basis[h-1][i].s;im[h]+=y*basis[h-1][i].c;}
  }
  const amp=h=>2/N*Math.hypot(re[h],im[h]);
  return [0,1,2,3,4,5,6].map(amp);
}
function score(p,detail=false){
  let error=0,count=0;const details=[];
  for(const r of cases){
    const a=spectrum(r,p);
    const dg=20*Math.log10(a[1]/r.targetFund);
    let local=2.5*dg*dg;
    const ds=[];
    for(let h=2;h<=6;h++){
      const ref=20*Math.log10(Math.max(1e-12,r['h'+h]/r.fundamental));
      if(ref<-72)continue;
      const own=20*Math.log10(Math.max(1e-12,a[h]/a[1]));
      const weight=h<=3?1:(h<=5?.55:.25);
      local+=weight*(own-ref)**2;
      if(h<=3)ds.push(+(own-ref).toFixed(1));
    }
    error+=local;count++;
    if(detail&&r.amplitude>=.25)details.push({ig:r.input_gain,l:r.level,a:r.amplitude,z:+r.z.toFixed(3),dg:+dg.toFixed(2),d2:ds[0],d3:ds[1]});
  }
  return {score:error/count,details};
}
const initial={a2:.011,a3:.0095,kp:.72,kn:.78,rp:.5,rn:.5};
let best={...initial},bestScore=score(best).score;
let seed=987654321;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={a2:[-.01,.04],a3:[-.01,.04],kp:[.35,1.5],kn:[.35,1.8],rp:[.08,1.2],rn:[.08,1.2]};
for(let iter=0;iter<2200;iter++){
  const p={...best};const keys=Object.keys(bounds);
  const mutations=iter<900?2:1;
  for(let m=0;m<mutations;m++){
    const key=keys[Math.floor(rand()*keys.length)];const [lo,hi]=bounds[key];
    const span=(hi-lo)*(iter<900?.16:.035);
    p[key]=Math.max(lo,Math.min(hi,p[key]+(rand()*2-1)*span));
  }
  const s=score(p).score;
  if(s<bestScore){best=p;bestScore=s;if(iter%100===0)console.log('iter',iter,'score',bestScore.toFixed(3));}
}
console.log('BEST',bestScore,best);
const result=score(best,true);console.table(result.details);
fs.writeFileSync(path.join(dir,'static_saturation_fit.json'),JSON.stringify({score:bestScore,parameters:best},null,2));
