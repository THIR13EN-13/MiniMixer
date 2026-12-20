#!/usr/bin/env node
'use strict';
const fs=require('fs');
const lines=fs.readFileSync('measurements/preamp610a/saturation_measurements.csv','utf8').trim().split(/\r?\n/),h=lines[0].split(',');
const ref=lines.slice(1).map(l=>{const v=l.split(','),r={};h.forEach((k,i)=>r[k]=Number(v[i]));return r;});
const target=ref.find(r=>r.frequency===50&&r.input_gain===0&&Math.abs(r.level-.75)<1e-6&&r.amplitude===.25);
const rate=48000,N=8192,A=.25,g=Math.pow(10,11.967044/20),b2=.01795591,b3=.03281345;
const angles=Array.from({length:N},(_,i)=>2*Math.PI*i/N);
function run(rp,rn,kp=.611384,kn=-.462561){const re=[0,0,0,0,0,0,0,0,0],im=re.slice();for(let i=0;i<N;i++){const z=A*g*Math.sin(angles[i]);let u=z;if(z>kp)u=kp+rp*Math.tanh((z-kp)/rp);else if(z<kn)u=kn-rn*Math.tanh((-z+kn)/rn);const y=u-b2*u*u-b3*u*u*u;for(let h=1;h<=8;h++){const a=h*angles[i];re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}}return Array.from({length:9},(_,h)=>h?2/N*Math.hypot(re[h],im[h]):0);}
for(const rp of [.09,.14,.20,.28,.36])for(const rn of [.5,.74,.95,1.15]){const a=run(rp,rn);let e=0;for(let h=2;h<=7;h++){const t=20*Math.log10(target['h'+h]/target.fundamental),o=20*Math.log10(a[h]/a[1]);if(h<=3)e+=(o-t)**2;else e+=.3*(o-t)**2;}console.log('rp',rp,'rn',rn,'score',e.toFixed(1),'H2',(20*Math.log10(a[2]/a[1])).toFixed(1),'H3',(20*Math.log10(a[3]/a[1])).toFixed(1),'H4',(20*Math.log10(a[4]/a[1])).toFixed(1),'H5',(20*Math.log10(a[5]/a[1])).toFixed(1),'H6',(20*Math.log10(a[6]/a[1])).toFixed(1));}
console.log('target H2 -20.6 H3 -17.2 H4 -42.8 H5 -37.4 H6 -34.6 H7 -34.9');
