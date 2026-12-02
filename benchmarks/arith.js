// Benchmark: a 20 000 000-iteration integer loop. Same algorithm as
// `arith.oskl`; the running sum stays below 2^53, so it is exact.
'use strict';

let s = 0;
for (let i = 0; i < 20000000; i++) s = s + i * 2;
console.log(`arith ${s}`);
