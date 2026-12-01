// Benchmark: append n integers to an array, then sum them. Same algorithm as
// `arrays.oskl`; `append` doubles the capacity, as the C reference does by hand.
package main

import "fmt"

func main() {
	const n = 200000
	xs := make([]int64, 0, 16)
	for i := int64(0); i < n; i++ {
		xs = append(xs, i)
	}
	var sum int64
	for _, x := range xs {
		sum += x
	}
	fmt.Println("arrays", sum, len(xs))
}
