// nbody — 5-body solar system orbital simulation (CLBG scalar FP64 benchmark)
// Usage: nbody [STEPS=2000000] [SAMPLES=7] [WARMUP=2]

from std.io import print, printlnFmt;
from std.time import Instant;
from std.math import sqrt;
from std.fmt import format, parseU64;

comptime const PI: f64 = 3.141592653589793;
comptime const SOLAR_MASS: f64 = 4.0 * PI * PI;
comptime const DAYS_PER_YEAR: f64 = 365.24;

struct Body {
    public var x: f64;
    public var y: f64;
    public var z: f64;
    public var vx: f64;
    public var vy: f64;
    public var vz: f64;
    public var mass: f64;
}

func initBodies() -> array[Body, 5] {
    return [
        Body(x = 0.0, y = 0.0, z = 0.0, vx = 0.0, vy = 0.0, vz = 0.0, mass = SOLAR_MASS),
        Body(
            x = 4.84143144246472090e+00,
            y = -1.16032004402742839e+00,
            z = -1.03622044471123109e-01,
            vx = 1.66007664274403694e-03 * DAYS_PER_YEAR,
            vy = 7.69901118419740425e-03 * DAYS_PER_YEAR,
            vz = -6.90460016972063023e-05 * DAYS_PER_YEAR,
            mass = 9.54791938424326609e-04 * SOLAR_MASS
        ),
        Body(
            x = 8.34336671824457987e+00,
            y = 4.12479856412430479e+00,
            z = -4.03523417114321381e-01,
            vx = -2.76742510726862411e-03 * DAYS_PER_YEAR,
            vy = 4.99852801234917238e-03 * DAYS_PER_YEAR,
            vz = 2.30417297573763929e-05 * DAYS_PER_YEAR,
            mass = 2.85885980666130812e-04 * SOLAR_MASS
        ),
        Body(
            x = 1.28943695621391310e+01,
            y = -1.51111514016986312e+01,
            z = -2.23307578892655734e-01,
            vx = 2.96460137564761618e-03 * DAYS_PER_YEAR,
            vy = 2.37847173959480950e-03 * DAYS_PER_YEAR,
            vz = -2.96589568540237556e-05 * DAYS_PER_YEAR,
            mass = 4.36624404335156298e-05 * SOLAR_MASS
        ),
        Body(
            x = 1.53796971148509165e+01,
            y = -2.59193146099879641e+01,
            z = 1.79258772950371181e-01,
            vx = 2.68067772490389322e-03 * DAYS_PER_YEAR,
            vy = 1.62824170038242295e-03 * DAYS_PER_YEAR,
            vz = -9.51592254519715870e-05 * DAYS_PER_YEAR,
            mass = 5.15138902046611451e-05 * SOLAR_MASS
        )
    ];
}

func offsetMomentum(bodies: mut_slice[Body]) -> void {
    var px: f64 = 0.0;
    var py: f64 = 0.0;
    var pz: f64 = 0.0;
    for (var i: usize = 0; i < 5; i += 1) {
        px += bodies[i].vx * bodies[i].mass;
        py += bodies[i].vy * bodies[i].mass;
        pz += bodies[i].vz * bodies[i].mass;
    }
    bodies[0].vx = -px / SOLAR_MASS;
    bodies[0].vy = -py / SOLAR_MASS;
    bodies[0].vz = -pz / SOLAR_MASS;
}

func energy(bodies: slice[Body]) -> f64 {
    var e: f64 = 0.0;
    for (var i: usize = 0; i < 5; i += 1) {
        const bi = bodies[i];
        e += 0.5 * bi.mass * (bi.vx * bi.vx + bi.vy * bi.vy + bi.vz * bi.vz);
        for (var j: usize = i + 1; j < 5; j += 1) {
            const bj = bodies[j];
            const dx = bi.x - bj.x;
            const dy = bi.y - bj.y;
            const dz = bi.z - bj.z;
            const distance = sqrt(dx * dx + dy * dy + dz * dz);
            e -= (bi.mass * bj.mass) / distance;
        }
    }
    return e;
}

func advance(bodies: mut_slice[Body], dt: f64) -> void {
    for (var i: usize = 0; i < 5; i += 1) {
        const ix = bodies[i].x;
        const iy = bodies[i].y;
        const iz = bodies[i].z;
        const imass = bodies[i].mass;
        var ivx = bodies[i].vx;
        var ivy = bodies[i].vy;
        var ivz = bodies[i].vz;
        for (var j: usize = i + 1; j < 5; j += 1) {
            const dx = ix - bodies[j].x;
            const dy = iy - bodies[j].y;
            const dz = iz - bodies[j].z;
            const d2 = dx * dx + dy * dy + dz * dz;
            const mag = dt / (d2 * sqrt(d2));
            const jmass = bodies[j].mass;
            ivx -= dx * jmass * mag;
            ivy -= dy * jmass * mag;
            ivz -= dz * jmass * mag;
            bodies[j].vx += dx * imass * mag;
            bodies[j].vy += dy * imass * mag;
            bodies[j].vz += dz * imass * mag;
        }
        bodies[i].vx = ivx;
        bodies[i].vy = ivy;
        bodies[i].vz = ivz;
    }
    for (var i: usize = 0; i < 5; i += 1) {
        bodies[i].x += dt * bodies[i].vx;
        bodies[i].y += dt * bodies[i].vy;
        bodies[i].z += dt * bodies[i].vz;
    }
}

func runOnce(steps: u64) -> tuple[f64, f64] {
    var bodies = initBodies();
    const m: mut_slice[Body] = bodies;
    offsetMomentum(m);
    const v0: slice[Body] = bodies;
    const e0 = energy(v0);
    for (var step: u64 = 0; step < steps; step += 1) {
        advance(m, 0.01);
    }
    const v1: slice[Body] = bodies;
    const e1 = energy(v1);
    return (e0, e1);
}

func main(args: slice[string]) -> i32 {
    var steps: u64 = 2000000;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len() > 0) {
        const p = parseU64(args[0]);
        if (p.isOk()) { steps = p.value(); }
    }
    if (args.len() > 1) {
        const p = parseU64(args[1]);
        if (p.isOk()) { samples = cast[usize](p.value()); }
    }
    if (args.len() > 2) {
        const p = parseU64(args[2]);
        if (p.isOk()) { warmup = cast[usize](p.value()); }
    }

    var e0: f64 = 0.0;
    var e1: f64 = 0.0;
    for (var w: usize = 0; w < warmup; w += 1) {
        const res = runOnce(steps);
        e0 = res[0];
        e1 = res[1];
    }

    const times = allocBuffer[u64](samples);
    for (var s: usize = 0; s < samples; s += 1) {
        const t0 = Instant.now();
        const res = runOnce(steps);
        const dtNs = t0.elapsed().asNanos();
        times[s] = dtNs;
        e0 = res[0];
        e1 = res[1];
    }

    print("{\"benchmark\":\"nbody\",\"n\":");
    print(steps.toString());
    print(",\"e0\":");
    print(format("{:.12f}", e0));
    print(",\"e1\":");
    print(format("{:.12f}", e1));
    print(",\"samples_ns\":[");
    for (var s: usize = 0; s < samples; s += 1) {
        if (s > 0) { print(","); }
        print(times[s].toString());
    }
    printlnFmt("]}");
    freeBuffer[u64](times);
    return 0;
}
