// sieve — Sieve of Eratosthenes byte-array prime sieve (cache & memory bandwidth benchmark)
// Usage: sieve [N=50000000] [SAMPLES=7] [WARMUP=2]

package main

import (
	"fmt"
	"os"
	"strconv"
	"time"
)

func runOnce(n int) (uint64, uint64) {
	if n < 2 {
		return 0, 0
	}
	comp := make([]byte, n+1)
	comp[0] = 1
	comp[1] = 1

	for i := 2; i*i <= n; i++ {
		if comp[i] == 0 {
			for j := i * i; j <= n; j += i {
				comp[j] = 1
			}
		}
	}

	var count, sum uint64
	for k := 2; k <= n; k++ {
		if comp[k] == 0 {
			count++
			sum += uint64(k)
		}
	}
	return count, sum
}

func main() {
	n := 50000000
	samples := 7
	warmup := 2
	if len(os.Args) > 1 {
		if v, err := strconv.Atoi(os.Args[1]); err == nil {
			n = v
		}
	}
	if len(os.Args) > 2 {
		if v, err := strconv.Atoi(os.Args[2]); err == nil {
			samples = v
		}
	}
	if len(os.Args) > 3 {
		if v, err := strconv.Atoi(os.Args[3]); err == nil {
			warmup = v
		}
	}

	var count, checksum uint64
	for w := 0; w < warmup; w++ {
		count, checksum = runOnce(n)
	}

	times := make([]int64, samples)
	for s := 0; s < samples; s++ {
		t0 := time.Now()
		count, checksum = runOnce(n)
		times[s] = time.Since(t0).Nanoseconds()
	}

	fmt.Printf("{\"benchmark\":\"sieve\",\"n\":%d,\"count\":%d,\"checksum\":%d,\"samples_ns\":[", n, count, checksum)
	for s := 0; s < samples; s++ {
		if s > 0 {
			fmt.Print(",")
		}
		fmt.Printf("%d", times[s])
	}
	fmt.Println("]}")
}
