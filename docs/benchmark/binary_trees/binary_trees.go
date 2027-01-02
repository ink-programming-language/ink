// binary_trees — Dynamic per-node heap allocation & recursive tree traversal (CLBG)
// Usage: binary_trees [MAX_DEPTH=15] [SAMPLES=7] [WARMUP=2]

package main

import (
	"fmt"
	"os"
	"strconv"
	"time"
)

type node struct {
	left, right *node
}

func makeTree(depth uint32) *node {
	if depth == 0 {
		return &node{}
	}
	return &node{left: makeTree(depth - 1), right: makeTree(depth - 1)}
}

func checkTree(n *node) int64 {
	if n.left == nil {
		return 1
	}
	return 1 + checkTree(n.left) + checkTree(n.right)
}

func runOnce(reqDepth uint32) int64 {
	const minDepth uint32 = 4
	maxDepth := reqDepth
	if maxDepth < minDepth+2 {
		maxDepth = minDepth + 2
	}
	stretchDepth := maxDepth + 1

	total := checkTree(makeTree(stretchDepth))
	longLivedTree := makeTree(maxDepth)

	for depth := minDepth; depth <= maxDepth; depth += 2 {
		iterations := uint64(1) << (maxDepth - depth + minDepth)
		var check int64
		for i := uint64(0); i < iterations; i++ {
			check += checkTree(makeTree(depth))
		}
		total += check
	}

	total += checkTree(longLivedTree)
	return total
}

func main() {
	maxDepth := uint32(15)
	samples := 7
	warmup := 2
	if len(os.Args) > 1 {
		if v, err := strconv.ParseUint(os.Args[1], 10, 32); err == nil {
			maxDepth = uint32(v)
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

	var checksum int64
	for w := 0; w < warmup; w++ {
		checksum = runOnce(maxDepth)
	}

	times := make([]int64, samples)
	for s := 0; s < samples; s++ {
		t0 := time.Now()
		checksum = runOnce(maxDepth)
		times[s] = time.Since(t0).Nanoseconds()
	}

	fmt.Printf("{\"benchmark\":\"binary_trees\",\"n\":%d,\"checksum\":%d,\"samples_ns\":[", maxDepth, checksum)
	for s := 0; s < samples; s++ {
		if s > 0 {
			fmt.Print(",")
		}
		fmt.Printf("%d", times[s])
	}
	fmt.Println("]}")
}
