#!/usr/bin/env node
'use strict';
const fs=require('fs');
const lines=fs.readFileSync('measurements/preamp610a/mic/mic_level_reference.csv','utf8').trim().split(/\r?\n/),h=lines[0].split(',');
const rows=lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});
const level=.81,f=1000;
const low=rows.find(r=>r.level===level&&r.frequency===f&&Math.abs(r.amplitude-.003)<1e-8);
const linearGainDb=23.96; // measured at A=0.000889, same Level/Output
const targets=rows.filter(r=>r.level===level&&r.frequency===f&&[.003,.005,.008,.01,.013].some(a=>Math.abs(r.amplitude-a)<1e-8)).map(r=>({a:r.amplitude,fundRatio:r.fundamental/(r.amplitude*Math.pow(10,linearGainDb/20)),h2:r.h2/r.fundamental,h3:r.h3/r.fundamental}));
const levelDb=15.83,micDb=15,g=Math.pow(10,(levelDb+micDb)/20),b2=.01,b3=.015;
const N=4096;
function synth(A,p){const re=[0,0,0,0],im=[0,0,0,0];for(let i=0;i<N;i++){const z=A*g*Math.sin(2*Math.PI*i/N);let u=z;if(z>p.t)u=p.t+p.r*Math.tanh((z-p.t)/p.r);else if(z<-p.t)u=-p.t-p.r*Math.tanh((-z-p.t)/p.r);const y=u-(b2+p.m2)*u*u-b3*u*u*u;for(let h=1;h<=3;h++){const a=h*2*Math.PI*i/N;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}}return [0,1,2,3].map(h=>h?2/N*Math.hypot(re[h],im[h]):0);}
function score(p,detail=false){let e=0;for(const t of targets){const a=synth(t.a,p),fr=a[1]/(t.a*g);const vals=[[20*Math.log10(fr/t.fundRatio),2],[20*Math.log10((a[2]/a[1])/t.h2),1],[20*Math.log10((a[3]/a[1])/t.h3),1]];for(const [v,w] of vals)e+=w*Math.min(100,v*v);if(detail)console.log('A',t.a,'fund',(20*Math.log10(fr/t.fundRatio)).toFixed(2),'H2',vals[1][0].toFixed(1),'H3',vals[2][0].toFixed(1));}return e;}
let seed=24680;function rand(){seed=(1664525*seed+1013904223)>>>0;return seed/4294967296;}
const bounds={t:[.07,.18],r:[.015,.16],m2:[0,1.5]};let best={t:.12,r:.06,m2:.5},bs=score(best);
for(let it=0;it<18000;it++){const p={...best},k=Object.keys(bounds)[Math.floor(rand()*3)],[lo,hi]=bounds[k];p[k]=Math.max(lo,Math.min(hi,p[k]+(rand()*2-1)*(hi-lo)*(it<9000?.2:.04)));const s=score(p);if(s<bs){best=p;bs=s;}}
console.log('best',bs,best);score(best,true);console.log(targets.map(t=>({a:t.a,fundDb:20*Math.log10(t.fundRatio),h2:(20*Math.log10(t.h2)).toFixed(1),h3:(20*Math.log10(t.h3)).toFixed(1)})));
