// Benchmark: a 20 000 000-iteration integer loop. Same algorithm as
// `arith.oskl`.
package main

import "fmt"

func main() {
	var s int64
	for i := int64(0); i < 20000000; i++ {
		s = s + i*2
	}
	fmt.Println("arith", s)
}
