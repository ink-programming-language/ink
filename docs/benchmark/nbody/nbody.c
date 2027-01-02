/* nbody — 5-body solar system orbital simulation (CLBG scalar FP64 benchmark)
 * Usage: nbody [STEPS=2000000] [SAMPLES=7] [WARMUP=2]
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static uint64_t now_ns(void) {
    static LARGE_INTEGER freq = {0};
    LARGE_INTEGER counter;
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    QueryPerformanceCounter(&counter);
    return (uint64_t)((counter.QuadPart * 1000000000LL) / freq.QuadPart);
}
#else
#include <time.h>
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
#endif

#define PI 3.141592653589793
#define SOLAR_MASS (4.0 * PI * PI)
#define DAYS_PER_YEAR 365.24

typedef struct Body {
    double x, y, z;
    double vx, vy, vz;
    double mass;
} Body;

static void init_bodies(Body bodies[5]) {
    bodies[0] = (Body){0.0, 0.0, 0.0, 0.0, 0.0, 0.0, SOLAR_MASS};
    bodies[1] = (Body){
        4.84143144246472090e+00, -1.16032004402742839e+00, -1.03622044471123109e-01,
        1.66007664274403694e-03 * DAYS_PER_YEAR, 7.69901118419740425e-03 * DAYS_PER_YEAR, -6.90460016972063023e-05 * DAYS_PER_YEAR,
        9.54791938424326609e-04 * SOLAR_MASS
    };
    bodies[2] = (Body){
        8.34336671824457987e+00, 4.12479856412430479e+00, -4.03523417114321381e-01,
        -2.76742510726862411e-03 * DAYS_PER_YEAR, 4.99852801234917238e-03 * DAYS_PER_YEAR, 2.30417297573763929e-05 * DAYS_PER_YEAR,
        2.85885980666130812e-04 * SOLAR_MASS
    };
    bodies[3] = (Body){
        1.28943695621391310e+01, -1.51111514016986312e+01, -2.23307578892655734e-01,
        2.96460137564761618e-03 * DAYS_PER_YEAR, 2.37847173959480950e-03 * DAYS_PER_YEAR, -2.96589568540237556e-05 * DAYS_PER_YEAR,
        4.36624404335156298e-05 * SOLAR_MASS
    };
    bodies[4] = (Body){
        1.53796971148509165e+01, -2.59193146099879641e+01, 1.79258772950371181e-01,
        2.68067772490389322e-03 * DAYS_PER_YEAR, 1.62824170038242295e-03 * DAYS_PER_YEAR, -9.51592254519715870e-05 * DAYS_PER_YEAR,
        5.15138902046611451e-05 * SOLAR_MASS
    };
}

static void offset_momentum(Body bodies[5]) {
    double px = 0.0, py = 0.0, pz = 0.0;
    for (int i = 0; i < 5; i++) {
        px += bodies[i].vx * bodies[i].mass;
        py += bodies[i].vy * bodies[i].mass;
        pz += bodies[i].vz * bodies[i].mass;
    }
    bodies[0].vx = -px / SOLAR_MASS;
    bodies[0].vy = -py / SOLAR_MASS;
    bodies[0].vz = -pz / SOLAR_MASS;
}

static double energy(const Body bodies[5]) {
    double e = 0.0;
    for (int i = 0; i < 5; i++) {
        const Body* bi = &bodies[i];
        e += 0.5 * bi->mass * (bi->vx * bi->vx + bi->vy * bi->vy + bi->vz * bi->vz);
        for (int j = i + 1; j < 5; j++) {
            const Body* bj = &bodies[j];
            double dx = bi->x - bj->x;
            double dy = bi->y - bj->y;
            double dz = bi->z - bj->z;
            double distance = sqrt(dx * dx + dy * dy + dz * dz);
            e -= (bi->mass * bj->mass) / distance;
        }
    }
    return e;
}

static void advance(Body bodies[5], double dt) {
    for (int i = 0; i < 5; i++) {
        double ix = bodies[i].x;
        double iy = bodies[i].y;
        double iz = bodies[i].z;
        double imass = bodies[i].mass;
        double ivx = bodies[i].vx;
        double ivy = bodies[i].vy;
        double ivz = bodies[i].vz;
        for (int j = i + 1; j < 5; j++) {
            double dx = ix - bodies[j].x;
            double dy = iy - bodies[j].y;
            double dz = iz - bodies[j].z;
            double d2 = dx * dx + dy * dy + dz * dz;
            double mag = dt / (d2 * sqrt(d2));
            double jmass = bodies[j].mass;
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
    for (int i = 0; i < 5; i++) {
        bodies[i].x += dt * bodies[i].vx;
        bodies[i].y += dt * bodies[i].vy;
        bodies[i].z += dt * bodies[i].vz;
    }
}

static void run_once(uint64_t steps, double* out_e0, double* out_e1) {
    Body bodies[5];
    init_bodies(bodies);
    offset_momentum(bodies);
    *out_e0 = energy(bodies);
    for (uint64_t step = 0; step < steps; step++) {
        advance(bodies, 0.01);
    }
    *out_e1 = energy(bodies);
}

int main(int argc, char** argv) {
    uint64_t steps = argc > 1 ? strtoull(argv[1], NULL, 10) : 2000000ULL;
    size_t samples = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 7;
    size_t warmup = argc > 3 ? (size_t)strtoull(argv[3], NULL, 10) : 2;

    double e0 = 0.0, e1 = 0.0;
    for (size_t w = 0; w < warmup; w++) {
        run_once(steps, &e0, &e1);
    }

    uint64_t* times = (uint64_t*)malloc(samples * sizeof(uint64_t));
    for (size_t s = 0; s < samples; s++) {
        uint64_t t0 = now_ns();
        run_once(steps, &e0, &e1);
        uint64_t t1 = now_ns();
        times[s] = t1 - t0;
    }

    printf("{\"benchmark\":\"nbody\",\"n\":%llu,\"e0\":%.12f,\"e1\":%.12f,\"samples_ns\":[", (unsigned long long)steps, e0, e1);
    for (size_t s = 0; s < samples; s++) {
        if (s > 0) { printf(","); }
        printf("%llu", (unsigned long long)times[s]);
    }
    printf("]}\n");
    free(times);
    return 0;
}
