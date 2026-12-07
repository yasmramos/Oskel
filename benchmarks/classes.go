// Benchmark: build and use objects with methods. Same algorithm as
// `classes.oskl`; the methods are declared on a struct type.
package main

import "fmt"

type Point struct{ x, y int64 }

func (p Point) add(o Point) Point { return Point{p.x + o.x, p.y + o.y} }
func (p Point) dot(o Point) int64 { return p.x*o.x + p.y*o.y }
func (p *Point) shift(dx int64)   { p.x += dx }

func main() {
const n int64 = 200000
p := Point{1, 2}
q := Point{3, 5}
var acc int64
for i := int64(0); i < n; i++ {
r := p.add(q)
acc += r.dot(p)
p.shift(1)
}
fmt.Printf("classes %d %d\n", acc, n)
}
