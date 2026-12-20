#!/usr/bin/env node
'use strict';
// Illustrate asymmetric saturation followed by one/two DC-blocking poles.
const sr=48000,N=sr*1.2;
function run(tau1,tau2,asym){let x1=0,y1=0,x2=0,y2=0;const out=[];for(let n=0;n<N;n++){const t=n/sr;const A=t<.4?0:t<.8?.08:.02;const x=A*Math.sin(2*Math.PI*1000*t);let y=Math.tanh(x/.02)*.025-asym*x*x;
 const c1=Math.exp(-1/(sr*tau1));const d1=y-x1+c1*y1;x1=y;y1=d1;y=d1;
 if(tau2>0){const c2=Math.exp(-1/(sr*tau2));const d2=y-x2+c2*y2;x2=y;y2=d2;y=d2;}
 if(n%48===0){let mean=0;for(let k=0;k<48;k++)mean+=y;out.push([t,y]);}}
 for(const t of [.79,.80,.805,.81,.82,.84,.88,.96,1.1]){const i=out.findIndex(r=>r[0]>=t);if(i>=0)console.log(t.toFixed(3),out[i][1].toFixed(5));}}
console.log('tau .02/.05');run(.02,.05,.8);
console.log('tau .05/.1');run(.05,.1,.8);
