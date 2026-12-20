#!/usr/bin/env node
'use strict';
const fs=require('fs');
// Numerical harmonic coefficients for a one-pole flux q driven by sine.
const N=16384;
function qharmonics(f,fp,A,g){const w=2*Math.PI*f,wp=2*Math.PI*fp,wi=2*Math.PI*50,d=w*w+wp*wp;const qc=wp*wi*A*g/d,qd=-w*wi*A*g/d;const out=[];for(let p=1;p<=3;p++){const re=[0,0,0,0,0],im=[0,0,0,0,0];for(let i=0;i<N;i++){const th=2*Math.PI*i/N,q=qc*Math.sin(th)+qd*Math.cos(th),y=q===0?0:Math.sign(q)*Math.pow(Math.abs(q),p);for(let h=1;h<=4;h++){const a=h*th;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}}out[p]=Array.from({length:5},(_,h)=>h?[2/N*re[h],2/N*im[h]]:[0,0]);}return out;}
for(const f of [50,100,1000]){const q=qharmonics(f,15,.25,3.981);console.log('F',f,'q fundamental',q[1][1].map(x=>x.toFixed(4)));for(const p of [2,3])for(let h=1;h<=4;h++)console.log('p',p,'h',h,q[p][h].map(x=>x.toExponential(3)).join(','));}
