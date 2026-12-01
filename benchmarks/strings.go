// Benchmark: build n short strings, join them with a comma, split them back and
// sum their lengths. Same algorithm as `strings.oskl`.
package main

import (
	"fmt"
	"strings"
)

func main() {
	const n = 20000
	parts := make([]string, 0, n)
	for i := 0; i < n; i++ {
		parts = append(parts, fmt.Sprintf("item-%d", i))
	}

	text := strings.Join(parts, ",")
	words := strings.Split(text, ",")
	chars := 0
	for _, w := range words {
		chars += len(w)
	}
	fmt.Println("strings", len(text), len(words), chars)
}
