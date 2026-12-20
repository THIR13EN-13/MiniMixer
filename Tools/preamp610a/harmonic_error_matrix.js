#!/usr/bin/env node
'use strict';
const fs=require('fs');
function read(f){const ls=fs.readFileSync(f,'utf8').trim().split(/\r?\n/),h=ls[0].split(',');return ls.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=k==='group'?v[i]:Number(v[i]));return r;});}
const r=read('measurements/preamp610a/saturation_measurements.csv'),o=read('measurements/preamp610a/final_v4/saturation_own.csv');
for(const f of [37,50,100,233,997,1000,2711,6317]){
 const pairs=r.filter(x=>x.frequency===f&&x.input_gain===0).map(x=>[x,o.find(y=>y.frequency===f&&y.input_gain===0&&y.level===x.level&&y.amplitude===x.amplitude&&x.output===y.output)]).filter(([x,y])=>y);
 if(!pairs.length)continue;
 const bins={};
 for(const [x,y] of pairs){const key=`L${x.level}/A${x.amplitude}`;let th=0,n=0;for(let h=2;h<=8;h++){const re=x['h'+h]/x.fundamental,oe=y['h'+h]/y.fundamental;if(re>.005){th+=Math.abs(20*Math.log10(oe/re));n++;}}bins[key]={dg:+(y.gain_db-x.gain_db).toFixed(2),dthd:+(100*(y.thd-x.thd)).toFixed(1),h:n?+(th/n).toFixed(1):null};}
 const worst=Object.entries(bins).filter(([k,v])=>v.dthd<-2||Math.abs(v.dg)>.4).slice(0,12);
 console.log('F',f,'n',pairs.length,'worst',JSON.stringify(worst));
}
