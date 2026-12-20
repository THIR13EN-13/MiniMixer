#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const ls=fs.readFileSync(f,'utf8').replace(/^﻿/,'').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const ref=read(process.argv[2]).filter(r=>!process.argv[4]||r.frequency===Number(process.argv[4])),own=read(process.argv[3]);
const match=(r,o)=>r.frequency===o.frequency&&r.input_gain===o.input_gain&&r.level===o.level&&r.amplitude===o.amplitude&&r.output===o.output&&(r.input_select||0)===(o.input_select||0)&&(r.input_pad||0)===(o.input_pad||0);
for(const h of [2,3,4,5,6,7,8,9,10]){let n=0,e=0,b=0,w=0;const ds=[];for(const r of ref){const o=own.find(o=>match(r,o));if(!o)continue;const rt=r['h'+h]/r.fundamental,ot=o['h'+h]/o.fundamental;if(rt<.005)continue;const d=20*Math.log10(Math.max(ot,1e-9)/rt);n++;e+=Math.abs(d);b+=d>0?1:0;w+=d<0?1:0;ds.push(d);}if(n)console.log(`H${h} n${n} MAE${(e/n).toFixed(2)} bright+${b} weak-${w} bias${(ds.reduce((a,b)=>a+b,0)/n).toFixed(2)}`);}
