#!/usr/bin/env node
'use strict';
const fs=require('fs');
const dir='measurements/preamp610a';
const rows=fs.readFileSync(dir+'/saturation_measurements.csv','utf8').trim().split(/\r?\n/).slice(1);
for(const i of [24,25,26,36,37,38,39,40,41]){
 if(!rows[i])continue;const c=rows[i].split(',');const f=+c[9],lat=+c[12];
 const ls=fs.readFileSync(`${dir}/saturation_raw_${i}.csv`,'utf8').trim().split(/\r?\n/).slice(1);
 const w=ls.map(l=>{const v=l.split(',');return [+v[1],+v[2]];});
 const period=Math.round(48000/f),start=w.length-period*10;
 // Fit the output fundamental phase over the final integer periods.
 const N=w.length-start;let sr=0,sc=0;
 for(let n=0;n<N;n++){const a=2*Math.PI*f*n/48000;sr+=w[start+n][0]*Math.sin(a);sc+=w[start+n][0]*Math.cos(a);}
 // Use actual input phase from the same segment, then output fundamental.
 let or=0,oc=0;
 for(let n=0;n<N;n++){const a=2*Math.PI*f*n/48000;or+=w[start+n][1]*Math.sin(a);oc+=w[start+n][1]*Math.cos(a);}
 if(![sr,sc,or,oc].every(Number.isFinite)){console.log('bad sums',i,w.length,start,w[start],sr,sc,or,oc);continue;}
 const ip=Math.atan2(sc,sr),op=Math.atan2(oc,or);
 let d=(op-ip)*180/Math.PI;while(d>180)d-=360;while(d<-180)d+=360;
 const effective=(lat/48000*360*f+d);
 console.log(i,'f',f,'reported',lat,'rawPhase',d.toFixed(2),'phaseComp',(d+360*f*lat/48000).toFixed(2),'effectiveDelaySamples',(effective/(360*f/48000)).toFixed(3));
}
