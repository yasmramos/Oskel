// Benchmark: build and use objects with methods. Same algorithm as
// `classes.oskl`.
'use strict';

class Point {
  constructor(x, y) {
    this.x = x;
    this.y = y;
  }

  add(o) {
    return new Point(this.x + o.x, this.y + o.y);
  }

  dot(o) {
    return this.x * o.x + this.y * o.y;
  }

  shift(dx) {
    this.x += dx;
    return this;
  }
}

const n = 200000;
let p = new Point(1, 2);
const q = new Point(3, 5);
let acc = 0;
for (let i = 0; i < n; i++) {
  const r = p.add(q);
  acc += r.dot(p);
  p.shift(1);
}
console.log(`classes ${acc} ${n}`);
