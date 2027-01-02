// nbody — 5-body solar system orbital simulation (CLBG scalar FP64 benchmark)
// Usage: nbody [STEPS=2000000] [SAMPLES=7] [WARMUP=2]

import core.stdc.stdio : printf;
import core.time : MonoTime;
import std.conv : to;
import std.math : sqrt;

enum double PI = 3.141592653589793;
enum double SOLAR_MASS = 4.0 * PI * PI;
enum double DAYS_PER_YEAR = 365.24;

struct Body {
    double x, y, z;
    double vx, vy, vz;
    double mass;
}

Body[5] initBodies() {
    Body[5] b = [
        Body(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, SOLAR_MASS),
        Body(
            4.84143144246472090e+00, -1.16032004402742839e+00, -1.03622044471123109e-01,
            1.66007664274403694e-03 * DAYS_PER_YEAR, 7.69901118419740425e-03 * DAYS_PER_YEAR, -6.90460016972063023e-05 * DAYS_PER_YEAR,
            9.54791938424326609e-04 * SOLAR_MASS
        ),
        Body(
            8.34336671824457987e+00, 4.12479856412430479e+00, -4.03523417114321381e-01,
            -2.76742510726862411e-03 * DAYS_PER_YEAR, 4.99852801234917238e-03 * DAYS_PER_YEAR, 2.30417297573763929e-05 * DAYS_PER_YEAR,
            2.85885980666130812e-04 * SOLAR_MASS
        ),
        Body(
            1.28943695621391310e+01, -1.51111514016986312e+01, -2.23307578892655734e-01,
            2.96460137564761618e-03 * DAYS_PER_YEAR, 2.37847173959480950e-03 * DAYS_PER_YEAR, -2.96589568540237556e-05 * DAYS_PER_YEAR,
            4.36624404335156298e-05 * SOLAR_MASS
        ),
        Body(
            1.53796971148509165e+01, -2.59193146099879641e+01, 1.79258772950371181e-01,
            2.68067772490389322e-03 * DAYS_PER_YEAR, 1.62824170038242295e-03 * DAYS_PER_YEAR, -9.51592254519715870e-05 * DAYS_PER_YEAR,
            5.15138902046611451e-05 * SOLAR_MASS
        ),
    ];
    return b;
}

void offsetMomentum(ref Body[5] bodies) {
    double px = 0.0, py = 0.0, pz = 0.0;
    foreach (i; 0 .. 5) {
        px += bodies[i].vx * bodies[i].mass;
        py += bodies[i].vy * bodies[i].mass;
        pz += bodies[i].vz * bodies[i].mass;
    }
    bodies[0].vx = -px / SOLAR_MASS;
    bodies[0].vy = -py / SOLAR_MASS;
    bodies[0].vz = -pz / SOLAR_MASS;
}

double energy(ref const Body[5] bodies) {
    double e = 0.0;
    foreach (i; 0 .. 5) {
        const bi = bodies[i];
        e += 0.5 * bi.mass * (bi.vx * bi.vx + bi.vy * bi.vy + bi.vz * bi.vz);
        foreach (j; i + 1 .. 5) {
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

void advance(ref Body[5] bodies, double dt) {
    foreach (i; 0 .. 5) {
        const ix = bodies[i].x;
        const iy = bodies[i].y;
        const iz = bodies[i].z;
        const imass = bodies[i].mass;
        double ivx = bodies[i].vx;
        double ivy = bodies[i].vy;
        double ivz = bodies[i].vz;
        foreach (j; i + 1 .. 5) {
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
    foreach (i; 0 .. 5) {
        bodies[i].x += dt * bodies[i].vx;
        bodies[i].y += dt * bodies[i].vy;
        bodies[i].z += dt * bodies[i].vz;
    }
}

void runOnce(ulong steps, out double e0, out double e1) {
    auto bodies = initBodies();
    offsetMomentum(bodies);
    e0 = energy(bodies);
    for (ulong step = 0; step < steps; step++) {
        advance(bodies, 0.01);
    }
    e1 = energy(bodies);
}

int main(string[] args) {
    ulong steps = args.length > 1 ? to!ulong(args[1]) : 2_000_000UL;
    size_t samples = args.length > 2 ? to!size_t(args[2]) : 7;
    size_t warmup = args.length > 3 ? to!size_t(args[3]) : 2;

    double e0 = 0.0, e1 = 0.0;
    foreach (_; 0 .. warmup) {
        runOnce(steps, e0, e1);
    }

    auto times = new ulong[](samples);
    foreach (s; 0 .. samples) {
        const t0 = MonoTime.currTime;
        runOnce(steps, e0, e1);
        times[s] = cast(ulong)(MonoTime.currTime - t0).total!"nsecs";
    }

    printf("{\"benchmark\":\"nbody\",\"n\":%llu,\"e0\":%.12f,\"e1\":%.12f,\"samples_ns\":[", steps, e0, e1);
    foreach (s; 0 .. samples) {
        if (s > 0) { printf(","); }
        printf("%llu", times[s]);
    }
    printf("]}\n");
    return 0;
}
