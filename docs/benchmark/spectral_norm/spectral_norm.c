/* spectral_norm — Spectral norm of an infinite matrix (CLBG FP64 dense loop benchmark)
 * Usage: spectral_norm [N=2000] [SAMPLES=7] [WARMUP=2]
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

static inline double eval_a(size_t i, size_t j) {
    size_t sum = i + j;
    size_t denom = (sum * (sum + 1)) / 2 + i + 1;
    return 1.0 / (double)denom;
}

static void eval_a_times_u(size_t n, const double* u, double* au) {
    for (size_t i = 0; i < n; i++) {
        double acc = 0.0;
        for (size_t j = 0; j < n; j++) {
            acc += eval_a(i, j) * u[j];
        }
        au[i] = acc;
    }
}

static void eval_at_times_u(size_t n, const double* u, double* atu) {
    for (size_t i = 0; i < n; i++) {
        double acc = 0.0;
        for (size_t j = 0; j < n; j++) {
            acc += eval_a(j, i) * u[j];
        }
        atu[i] = acc;
    }
}

static void eval_ata_times_u(size_t n, const double* u, double* atau, double* tmp) {
    eval_a_times_u(n, u, tmp);
    eval_at_times_u(n, tmp, atau);
}

static double run_once(size_t n) {
    double* u = (double*)malloc(n * sizeof(double));
    double* v = (double*)malloc(n * sizeof(double));
    double* tmp = (double*)malloc(n * sizeof(double));
    for (size_t i = 0; i < n; i++) {
        u[i] = 1.0;
        v[i] = 0.0;
        tmp[i] = 0.0;
    }
    for (int iter = 0; iter < 10; iter++) {
        eval_ata_times_u(n, u, v, tmp);
        eval_ata_times_u(n, v, u, tmp);
    }
    double vBv = 0.0, vv = 0.0;
    for (size_t i = 0; i < n; i++) {
        vBv += u[i] * v[i];
        vv += v[i] * v[i];
    }
    free(u);
    free(v);
    free(tmp);
    return sqrt(vBv / vv);
}

int main(int argc, char** argv) {
    size_t n = argc > 1 ? (size_t)strtoull(argv[1], NULL, 10) : 2000;
    size_t samples = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 7;
    size_t warmup = argc > 3 ? (size_t)strtoull(argv[3], NULL, 10) : 2;

    double value = 0.0;
    for (size_t w = 0; w < warmup; w++) {
        value = run_once(n);
    }

    uint64_t* times = (uint64_t*)malloc(samples * sizeof(uint64_t));
    for (size_t s = 0; s < samples; s++) {
        uint64_t t0 = now_ns();
        value = run_once(n);
        uint64_t t1 = now_ns();
        times[s] = t1 - t0;
    }

    printf("{\"benchmark\":\"spectral_norm\",\"n\":%zu,\"value\":%.12f,\"samples_ns\":[", n, value);
    for (size_t s = 0; s < samples; s++) {
        if (s > 0) { printf(","); }
        printf("%llu", (unsigned long long)times[s]);
    }
    printf("]}\n");
    free(times);
    return 0;
}
