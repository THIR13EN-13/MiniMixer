#!/usr/bin/env node
'use strict';
// Fit symmetric/asymmetric polynomial coefficients around the bounded Mic knee.
const {read}=require('./mic_static_fit_fast.js');
const ref=read('measurements/preamp610a/mic/mic_reference.csv').filter(r=>r.input_select===1&&r.input_pad===0&&r.input_gain===0&&r.level===.25&&r.output===.125&&r.frequency===1000);
const N=1024;
function basis(A){const out=[];for(let term=0;term<5;term++){const re=Array(11).fill(0),im=Array(11).fill(0);for(let i=0;i<N;i++){const x=A*Math.sin(2*Math.PI*i/N);let u=x;if(x>.016718)u=.016718+.002082*Math.tanh((x-.016718)/.002082);else if(x<-.016)u=-.016-.009*Math.tanh((-x-.016)/.009);const y=[u,u*u,u*u*u,u*u*u*u,u*u*u*u*u][term];for(let h=1;h<=10;h++){const a=h*2*Math.PI*i/N;re[h]+=y*Math.sin(a);im[h]+=y*Math.cos(a);}}out.push(Array.from({length:11},(_,h)=>h?2/N*Math.hypot(re[h],im[h]):0));}return out;}
const rows=ref.filter(r=>[.02,.04,.08,.16,.32].includes(r.amplitude));
const weights=[0,2,1.5,1.2,.5,.3,.15];
const A=[],b=[];
for(const r of rows){const B=basis(r.amplitude);for(let h=1;h<=6;h++){const t=h===1?r.fundamental:r['h'+h];if(h>1&&t/r.fundamental<.004)continue;for(const sign of [1,-1]){const row=B.map(q=>sign*q[h]*weights[h]);A.push(row);b.push(t*weights[h]);}}}
const m=5,M=Array.from({length:m},()=>Array(m+1).fill(0));
for(let i=0;i<A.length;i++)for(let j=0;j<m;j++){for(let k=0;k<m;k++)M[j][k]+=A[i][j]*A[i][k];M[j][m]+=A[i][j]*b[i];}
for(let c=0;c<m;c++){let p=c;for(let i=c+1;i<m;i++)if(Math.abs(M[i][c])>Math.abs(M[p][c]))p=i;[M[c],M[p]]=[M[p],M[c]];const d=M[c][c];if(Math.abs(d)<1e-20)continue;for(let k=c;k<=m;k++)M[c][k]/=d;for(let i=0;i<m;i++)if(i!==c){const f=M[i][c];for(let k=c;k<=m;k++)M[i][k]-=f*M[c][k];}}
const coef=M.map(r=>r[m]);console.log('coeff',coef);
for(const r of rows){const B=basis(r.amplitude),pred=Array.from({length:11},(_,h)=>h?coef.reduce((s,c,k)=>s+c*B[k][h],0):0);let s='A'+r.amplitude;for(const h of [1,2,3,4,5]){const t=h===1?r.fundamental:r['h'+h];s+=' H'+h+(20*Math.log10(Math.max(pred[h],1e-10)/t)).toFixed(1);}console.log(s);}
