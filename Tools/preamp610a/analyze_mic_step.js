#!/usr/bin/env node
'use strict';
const fs=require('fs');
const file=process.argv[2];
const latency=Number(process.argv[3]||0);
const rows=fs.readFileSync(file,'utf8').trim().split(/\r?\n/).slice(1).map(l=>l.split(',').map(Number));
const sr=48000,period=48;
const aligned=[];
for(let n=0;n<rows.length-latency;n++)aligned.push({n,seg:rows[n+latency][1],x:rows[n][2],y:rows[n+latency][3]});
const cycles=new Map();
for(const r of aligned){const c=Math.floor(r.n/period);if(!cycles.has(c))cycles.set(c,[]);cycles.get(c).push(r);}
const result=[];
for(const [c,a] of cycles){if(a.length<period)continue;const seg=a[0].seg;let re=0,im=0,rms=0,mean=0,pos=0,neg=0;for(const r of a){const w=2*Math.PI*(r.n%period)/period;re+=r.y*Math.sin(w);im+=r.y*Math.cos(w);rms+=r.y*r.y;mean+=r.y;if(r.x>0)pos+=r.y*r.y;else neg+=r.y*r.y;}const fund=2/period*Math.hypot(re,im);result.push({c,seg,fund,rms:Math.sqrt(rms/period),mean:mean/period,asym:10*Math.log10((pos+1e-20)/(neg+1e-20))});}
for(const r of result){if(r.c%4===0||(r.seg===3&&r.c%2===0))console.log(`c${r.c} s${r.seg} fund${r.fund.toFixed(6)} rms${r.rms.toFixed(6)} mean${r.mean.toFixed(6)} asym${r.asym.toFixed(2)}`);}
for(const seg of [...new Set(result.map(r=>r.seg))].sort()){const a=result.filter(r=>r.seg===seg);console.log('SEG',seg,'fund first',a.slice(0,6).map(r=>r.fund.toFixed(5)).join(' '),'last',a.slice(-6).map(r=>r.fund.toFixed(5)).join(' '),'mean first',a.slice(0,6).map(r=>r.mean.toFixed(6)).join(' '),'last',a.slice(-3).map(r=>r.mean.toFixed(6)).join(' '));}
