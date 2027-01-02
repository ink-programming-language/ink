// nbody — 5-body solar system orbital simulation (CLBG scalar FP64 benchmark)
// Usage: nbody [STEPS=2000000] [SAMPLES=7] [WARMUP=2]

package main

import (
	"fmt"
	"math"
	"os"
	"strconv"
	"time"
)

const (
	pi          = 3.141592653589793
	solarMass   = 4.0 * pi * pi
	daysPerYear = 365.24
)

type body struct {
	x, y, z    float64
	vx, vy, vz float64
	mass       float64
}

func initBodies() [5]body {
	return [5]body{
		{0.0, 0.0, 0.0, 0.0, 0.0, 0.0, solarMass},
		{
			4.84143144246472090e+00, -1.16032004402742839e+00, -1.03622044471123109e-01,
			1.66007664274403694e-03 * daysPerYear, 7.69901118419740425e-03 * daysPerYear, -6.90460016972063023e-05 * daysPerYear,
			9.54791938424326609e-04 * solarMass,
		},
		{
			8.34336671824457987e+00, 4.12479856412430479e+00, -4.03523417114321381e-01,
			-2.76742510726862411e-03 * daysPerYear, 4.99852801234917238e-03 * daysPerYear, 2.30417297573763929e-05 * daysPerYear,
			2.85885980666130812e-04 * solarMass,
		},
		{
			1.28943695621391310e+01, -1.51111514016986312e+01, -2.23307578892655734e-01,
			2.96460137564761618e-03 * daysPerYear, 2.37847173959480950e-03 * daysPerYear, -2.96589568540237556e-05 * daysPerYear,
			4.36624404335156298e-05 * solarMass,
		},
		{
			1.53796971148509165e+01, -2.59193146099879641e+01, 1.79258772950371181e-01,
			2.68067772490389322e-03 * daysPerYear, 1.62824170038242295e-03 * daysPerYear, -9.51592254519715870e-05 * daysPerYear,
			5.15138902046611451e-05 * solarMass,
		},
	}
}

func offsetMomentum(bodies *[5]body) {
	var px, py, pz float64
	for i := 0; i < 5; i++ {
		px += bodies[i].vx * bodies[i].mass
		py += bodies[i].vy * bodies[i].mass
		pz += bodies[i].vz * bodies[i].mass
	}
	bodies[0].vx = -px / solarMass
	bodies[0].vy = -py / solarMass
	bodies[0].vz = -pz / solarMass
}

func energy(bodies *[5]body) float64 {
	e := 0.0
	for i := 0; i < 5; i++ {
		bi := &bodies[i]
		e += 0.5 * bi.mass * (bi.vx*bi.vx + bi.vy*bi.vy + bi.vz*bi.vz)
		for j := i + 1; j < 5; j++ {
			bj := &bodies[j]
			dx := bi.x - bj.x
			dy := bi.y - bj.y
			dz := bi.z - bj.z
			distance := math.Sqrt(dx*dx + dy*dy + dz*dz)
			e -= (bi.mass * bj.mass) / distance
		}
	}
	return e
}

func advance(bodies *[5]body, dt float64) {
	for i := 0; i < 5; i++ {
		ix := bodies[i].x
		iy := bodies[i].y
		iz := bodies[i].z
		imass := bodies[i].mass
		ivx := bodies[i].vx
		ivy := bodies[i].vy
		ivz := bodies[i].vz
		for j := i + 1; j < 5; j++ {
			dx := ix - bodies[j].x
			dy := iy - bodies[j].y
			dz := iz - bodies[j].z
			d2 := dx*dx + dy*dy + dz*dz
			mag := dt / (d2 * math.Sqrt(d2))
			jmass := bodies[j].mass
			ivx -= dx * jmass * mag
			ivy -= dy * jmass * mag
			ivz -= dz * jmass * mag
			bodies[j].vx += dx * imass * mag
			bodies[j].vy += dy * imass * mag
			bodies[j].vz += dz * imass * mag
		}
		bodies[i].vx = ivx
		bodies[i].vy = ivy
		bodies[i].vz = ivz
	}
	for i := 0; i < 5; i++ {
		bodies[i].x += dt * bodies[i].vx
		bodies[i].y += dt * bodies[i].vy
		bodies[i].z += dt * bodies[i].vz
	}
}

func runOnce(steps uint64) (float64, float64) {
	bodies := initBodies()
	offsetMomentum(&bodies)
	e0 := energy(&bodies)
	for step := uint64(0); step < steps; step++ {
		advance(&bodies, 0.01)
	}
	e1 := energy(&bodies)
	return e0, e1
}

func main() {
	steps := uint64(2000000)
	samples := 7
	warmup := 2
	if len(os.Args) > 1 {
		if v, err := strconv.ParseUint(os.Args[1], 10, 64); err == nil {
			steps = v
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

	var e0, e1 float64
	for w := 0; w < warmup; w++ {
		e0, e1 = runOnce(steps)
	}

	times := make([]int64, samples)
	for s := 0; s < samples; s++ {
		t0 := time.Now()
		e0, e1 = runOnce(steps)
		times[s] = time.Since(t0).Nanoseconds()
	}

	fmt.Printf("{\"benchmark\":\"nbody\",\"n\":%d,\"e0\":%.12f,\"e1\":%.12f,\"samples_ns\":[", steps, e0, e1)
	for s := 0; s < samples; s++ {
		if s > 0 {
			fmt.Print(",")
		}
		fmt.Printf("%d", times[s])
	}
	fmt.Println("]}")
}
