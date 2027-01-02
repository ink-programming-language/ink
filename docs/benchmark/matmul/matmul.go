// matmul — Dense FP64 matrix multiplication C = A * B with i-k-j loop order (HPC/GEMM kernel)
// Usage: matmul [N=768] [SAMPLES=7] [WARMUP=2]

package main

import (
	"fmt"
	"os"
	"strconv"
	"time"
)

func initMatrices(n int, a, b []float64) {
	for i := 0; i < n; i++ {
		row := i * n
		for j := 0; j < n; j++ {
			va := int64((i*131+j*17)&1023) - 512
			vb := int64((i*29+j*97)&1023) - 512
			a[row+j] = float64(va) / 512.0
			b[row+j] = float64(vb) / 512.0
		}
	}
}

func runKernel(n int, a, b, c []float64) float64 {
	clear(c)
	for i := 0; i < n; i++ {
		rowA := i * n
		cRow := c[rowA : rowA+n]
		for k := 0; k < n; k++ {
			aik := a[rowA+k]
			bRow := b[k*n : k*n+n]
			for j := 0; j < n; j++ {
				cRow[j] += aik * bRow[j]
			}
		}
	}
	acc := 0.0
	for i := 0; i < n; i++ {
		acc += c[i*n+((i*7)%n)]
	}
	acc += c[(n/2)*n+(n/2)]
	return acc
}

func main() {
	n := 768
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

	total := n * n
	a := make([]float64, total)
	b := make([]float64, total)
	c := make([]float64, total)
	initMatrices(n, a, b)

	value := 0.0
	for w := 0; w < warmup; w++ {
		value = runKernel(n, a, b, c)
	}

	times := make([]int64, samples)
	for s := 0; s < samples; s++ {
		t0 := time.Now()
		value = runKernel(n, a, b, c)
		times[s] = time.Since(t0).Nanoseconds()
	}

	fmt.Printf("{\"benchmark\":\"matmul\",\"n\":%d,\"value\":%.12f,\"samples_ns\":[", n, value)
	for s := 0; s < samples; s++ {
		if s > 0 {
			fmt.Print(",")
		}
		fmt.Printf("%d", times[s])
	}
	fmt.Println("]}")
}
