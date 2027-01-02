// mandelbrot — Mandelbrot set PBM escape-time computation + FNV-1a 64-bit checksum (CLBG)
// Usage: mandelbrot [N=2000] [SAMPLES=7] [WARMUP=2]

package main

import (
	"fmt"
	"os"
	"strconv"
	"time"
)

func runOnce(n int) uint64 {
	rowBytes := (n + 7) / 8
	totalBytes := rowBytes * n
	buf := make([]byte, totalBytes)
	invN := 2.0 / float64(n)

	for y := 0; y < n; y++ {
		ci := invN*float64(y) - 1.0
		var byteAcc byte
		var bitNum uint32
		outIdx := y * rowBytes
		for x := 0; x < n; x++ {
			cr := invN*float64(x) - 1.5
			zr, zi, tr, ti := 0.0, 0.0, 0.0, 0.0
			for iter := 0; iter < 50; iter++ {
				zi = 2.0*zr*zi + ci
				zr = tr - ti + cr
				tr = zr * zr
				ti = zi * zi
				if tr+ti > 4.0 {
					break
				}
			}
			byteAcc <<= 1
			if tr+ti <= 4.0 {
				byteAcc |= 1
			}
			bitNum++
			if bitNum == 8 {
				buf[outIdx] = byteAcc
				outIdx++
				byteAcc = 0
				bitNum = 0
			}
		}
		if bitNum != 0 {
			byteAcc <<= 8 - bitNum
			buf[outIdx] = byteAcc
		}
	}

	var hash uint64 = 14695981039346656037
	for _, b := range buf {
		hash = (hash ^ uint64(b)) * 1099511628211
	}
	return hash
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

	var checksum uint64
	for w := 0; w < warmup; w++ {
		checksum = runOnce(n)
	}

	times := make([]int64, samples)
	for s := 0; s < samples; s++ {
		t0 := time.Now()
		checksum = runOnce(n)
		times[s] = time.Since(t0).Nanoseconds()
	}

	fmt.Printf("{\"benchmark\":\"mandelbrot\",\"n\":%d,\"checksum\":%d,\"samples_ns\":[", n, checksum)
	for s := 0; s < samples; s++ {
		if s > 0 {
			fmt.Print(",")
		}
		fmt.Printf("%d", times[s])
	}
	fmt.Println("]}")
}
