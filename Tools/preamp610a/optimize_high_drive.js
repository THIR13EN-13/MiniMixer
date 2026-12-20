#!/usr/bin/env node
'use strict';
// Fast local parameter search for the high-drive output stage. Uses only measured UAD data.
const fs=require('fs');
const path=require('path');
const dir='measurements/preamp610a';
const calibration=fs.readFileSync('Source/Plugin/Preamp610A/Native/Preamp610ACalibration.h','utf8');
function table(name){const block=calibration.match(new RegExp(name+'\\[\\] = \\{([\\s\\S]*?)\\};'))[1];return [...block.matchAll(/\{\s*([\d.]+),\s*(-?[\d.]+)\s*\}/g)].map(m=>({x:+m[1],y:+m[2]}));}
const levelLo=table('levelLo'),levelHi=table('levelHi'),outTable=table('outputGain');
function interp(t,x){x=Math.max(t[0].x,Math.min(t[t.length-1].x,x));for(let i=0;i<t.length-1;i++)if(x<=t[i+1].x){const u=(x-t[i].x)/(t[i+1].x-t[i].x);return t[i].y+(t[i+1].y-t[i].y)*u;}return t[t.length-1].y;}
const outBase=interp(outTable,.5);
function read(file){const lines=fs.readFileSync(file,'utf8').trim().split(/\r?\n/);const h=lines[0].split(',');return lines.slice(1).map(line=>{const v=line.split(',');const r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const rows=read(path.join(dir,'saturation_measurements.csv')).filter(r=>r.frequency===1000);
const cases=rows.filter(r=>[.625,.75,.875,1].some(l=>Math.abs(l-r.level)<1e-6));
const pi=Math.PI;

function simulate(r,p){
  const g=Math.pow(10,interp(r.input_gain>.75?levelHi:levelLo,r.level)/20);
  const a2=r.input_gain>.75?.012:.0075;
  const a3=r.input_gain>.75?.011:.0055;
  const N=4800,warm=6000,total=N+warm;
  const phaseStep=2*pi*1000/48000;
  let phase=0,env=0,bias=0;
  const sine=new Float64Array(N),cosine=new Float64Array(N);
  for(let i=0;i<N;i++){const a=2*pi*1000*i/48000;sine[i]=Math.sin(a);cosine[i]=Math.cos(a);}
  const hs=11;
  const re=new Float64Array(hs),im=new Float64Array(hs);
  let sum=0;
  for(let n=0;n<total;n++){
    const x=r.amplitude*Math.sin(phase);phase+=phaseStep;if(phase>2*pi)phase-=2*pi;
    const w=x-a2*x*x-a3*x*x*x;
    let v=g*w;
    const abs=Math.abs(v);
    env=abs+0.99896*(env-abs);
    const hd=Math.max(0,Math.min(1,(env-p.envThreshold)/(p.envRange||.55)));
    const target=p.bias*hd*hd;
    bias+=p.biasAttack*(target-bias);
    v+=bias;
    const kp=p.kp0-p.kpDrive*hd;
    const kn=p.kn0-p.knDrive*hd;
    let y;
    if(v>kp)y=kp+p.range*Math.tanh((v-kp)/p.range);
    else if(v<-kn)y=-kn-p.range*Math.tanh((-v-kn)/p.range);
    else y=v;
    if(n>=warm){const i=n-warm;sum+=y*y;for(let h=1;h<hs;h++){const a=2*pi*1000*h*i/48000;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}}
  }
  const scale=2/N;
  const amp=h=>scale*Math.hypot(re[h],im[h]);
  return {fund:amp(1),h2:amp(2),h3:amp(3),h4:amp(4),h5:amp(5),rms:Math.sqrt(sum/N)};
}

function score(p,detail=false){
  let error=0,count=0;
  const details=[];
  for(const r of cases){
    const y=simulate(r,p);
    const refGain=r.gain_db-interp(outTable,r.output)+outBase;
    const gain=20*Math.log10(y.fund/r.amplitude);
    const dg=gain-refGain;
    let local=2.0*dg*dg;
    for(let h=2;h<=5;h++){
      const ref=20*Math.log10(Math.max(1e-10,r['h'+h]/r.fundamental));
      const own=20*Math.log10(Math.max(1e-10,y['h'+h]/y.fund));
      if(ref>-70){const w=h<=3?1.0:.5;local+=w*(own-ref)**2;}
    }
    error+=local;count++;
    if(detail&&r.amplitude>=.25)details.push({ig:r.input_gain,l:r.level,a:r.amplitude,dg:+dg.toFixed(2),
      d2:+(20*Math.log10(y.h2/y.fund)-20*Math.log10(r.h2/r.fundamental)).toFixed(1),
      d3:+(20*Math.log10(y.h3/y.fund)-20*Math.log10(r.h3/r.fundamental)).toFixed(1)});
  }
  return {score:error/count,details};
}

const initial={kp0:.74,kpDrive:.27,kn0:.78,knDrive:.08,range:.5,bias:.24,biasAttack:.12,envThreshold:.28,envRange:.55};
let best={...initial},bestScore=score(best).score;
console.log('initial',bestScore,score(best,true).details);
let seed=123456789;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={kp0:[.45,.9],kpDrive:[0,.5],kn0:[.45,1.1],knDrive:[0,.4],range:[.15,.8],bias:[0,.5],biasAttack:[.03,.3],envThreshold:[.1,.7],envRange:[.3,.9]};
for(let iter=0;iter<700;iter++){
  const p={...best};
  const keys=Object.keys(bounds);
  const mutations=iter<400?2:1;
  for(let m=0;m<mutations;m++){
    const key=keys[Math.floor(rand()*keys.length)];
    const [lo,hi]=bounds[key];
    const span=(hi-lo)*(iter<400?.18:.06);
    p[key]=Math.max(lo,Math.min(hi,p[key]+(rand()*2-1)*span));
  }
  const s=score(p).score;
  if(s<bestScore){best=p;bestScore=s;if(iter%25===0)console.log('iter',iter,'score',bestScore.toFixed(3),best);}
}
console.log('BEST',bestScore,best);
const result=score(best,true);console.log(result.details);
fs.writeFileSync('measurements/preamp610a/high_drive_fit.json',JSON.stringify({score:bestScore,parameters:best},null,2));
