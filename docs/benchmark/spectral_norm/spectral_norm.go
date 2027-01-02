// spectral_norm — Spectral norm of an infinite matrix (CLBG FP64 dense loop benchmark)
// Usage: spectral_norm [N=2000] [SAMPLES=7] [WARMUP=2]

package main

import (
	"fmt"
	"math"
	"os"
	"strconv"
	"time"
)

func evalA(i, j int) float64 {
	sum := i + j
	denom := (sum*(sum+1))/2 + i + 1
	return 1.0 / float64(denom)
}

func evalATimesU(u, au []float64) {
	n := len(u)
	for i := 0; i < n; i++ {
		acc := 0.0
		for j := 0; j < n; j++ {
			acc += evalA(i, j) * u[j]
		}
		au[i] = acc
	}
}

func evalAtTimesU(u, atu []float64) {
	n := len(u)
	for i := 0; i < n; i++ {
		acc := 0.0
		for j := 0; j < n; j++ {
			acc += evalA(j, i) * u[j]
		}
		atu[i] = acc
	}
}

func evalAtATimesU(u, atau, tmp []float64) {
	evalATimesU(u, tmp)
	evalAtTimesU(tmp, atau)
}

func runOnce(n int) float64 {
	u := make([]float64, n)
	v := make([]float64, n)
	tmp := make([]float64, n)
	for i := 0; i < n; i++ {
		u[i] = 1.0
	}
	for iter := 0; iter < 10; iter++ {
		evalAtATimesU(u, v, tmp)
		evalAtATimesU(v, u, tmp)
	}
	vBv := 0.0
	vv := 0.0
	for i := 0; i < n; i++ {
		vBv += u[i] * v[i]
		vv += v[i] * v[i]
	}
	return math.Sqrt(vBv / vv)
}

func main() {
	n := 2000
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

	value := 0.0
	for w := 0; w < warmup; w++ {
		value = runOnce(n)
	}

	times := make([]int64, samples)
	for s := 0; s < samples; s++ {
		t0 := time.Now()
		value = runOnce(n)
		times[s] = time.Since(t0).Nanoseconds()
	}

	fmt.Printf("{\"benchmark\":\"spectral_norm\",\"n\":%d,\"value\":%.12f,\"samples_ns\":[", n, value)
	for s := 0; s < samples; s++ {
		if s > 0 {
			fmt.Print(",")
		}
		fmt.Printf("%d", times[s])
	}
	fmt.Println("]}")
}
