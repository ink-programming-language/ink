// fannkuch_redux — Permutation flipping benchmark (CLBG integer / indexing benchmark)
// Usage: fannkuch_redux [N=10] [SAMPLES=7] [WARMUP=2]

package main

import (
	"fmt"
	"os"
	"strconv"
	"time"
)

func runOnce(n int) (int64, int64) {
	perm := make([]int, n)
	perm1 := make([]int, n)
	count := make([]int, n)
	for i := 0; i < n; i++ {
		perm1[i] = i
	}

	var maxFlips int64
	var checksum int64
	var permCount uint64
	r := n

	for {
		for r != 1 {
			count[r-1] = r
			r--
		}
		copy(perm, perm1)
		var flips int64
		k := perm[0]
		for k != 0 {
			lo, hi := 0, k
			for lo < hi {
				perm[lo], perm[hi] = perm[hi], perm[lo]
				lo++
				hi--
			}
			flips++
			k = perm[0]
		}
		if flips > maxFlips {
			maxFlips = flips
		}
		if (permCount & 1) == 0 {
			checksum += flips
		} else {
			checksum -= flips
		}
		permCount++

		for {
			if r == n {
				return checksum, maxFlips
			}
			p0 := perm1[0]
			for i := 0; i < r; i++ {
				perm1[i] = perm1[i+1]
			}
			perm1[r] = p0
			count[r]--
			if count[r] > 0 {
				break
			}
			r++
		}
	}
}

func main() {
	n := 10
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

	var checksum, maxFlips int64
	for w := 0; w < warmup; w++ {
		checksum, maxFlips = runOnce(n)
	}

	times := make([]int64, samples)
	for s := 0; s < samples; s++ {
		t0 := time.Now()
		checksum, maxFlips = runOnce(n)
		times[s] = time.Since(t0).Nanoseconds()
	}

	fmt.Printf("{\"benchmark\":\"fannkuch_redux\",\"n\":%d,\"checksum\":%d,\"max_flips\":%d,\"samples_ns\":[", n, checksum, maxFlips)
	for s := 0; s < samples; s++ {
		if s > 0 {
			fmt.Print(",")
		}
		fmt.Printf("%d", times[s])
	}
	fmt.Println("]}")
}
