#!/usr/bin/env node
'use strict';
const fs=require('fs');const file=process.argv[2],lat=Number(process.argv[3]||0),seg=Number(process.argv[4]||4);
const rows=fs.readFileSync(file,'utf8').trim().split(/\r?\n/).slice(1).map(l=>l.split(',').map(Number));
const first=rows.findIndex(r=>r[1]===seg);
const start=Math.max(0,first+lat);
const cycles=new Map();
for(let n=first;n<Math.min(rows.length-lat,first+4800);n++){const r=rows[n],y=rows[n+lat][3],c=Math.floor((n-first)/48);if(!cycles.has(c))cycles.set(c,[]);cycles.get(c).push(y);}
const values=[];for(const [c,a] of cycles)if(a.length===48)values.push([c,a.reduce((s,y)=>s+y,0)/48]);
console.log(values.filter(([c])=>c%2===0).map(([c,m])=>`${(c) }:${m.toFixed(5)}`).join(' '));
