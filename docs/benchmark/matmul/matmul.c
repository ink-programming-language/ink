/* matmul — Dense FP64 matrix multiplication C = A * B with i-k-j loop order (HPC/GEMM kernel)
 * Usage: matmul [N=768] [SAMPLES=7] [WARMUP=2]
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static void init_matrices(size_t n, double* a, double* b) {
    for (size_t i = 0; i < n; i++) {
        size_t row = i * n;
        for (size_t j = 0; j < n; j++) {
            int64_t va = (int64_t)((i * 131 + j * 17) & 1023) - 512;
            int64_t vb = (int64_t)((i * 29 + j * 97) & 1023) - 512;
            a[row + j] = (double)va / 512.0;
            b[row + j] = (double)vb / 512.0;
        }
    }
}

static double run_kernel(size_t n, const double* restrict a, const double* restrict b, double* restrict c) {
    memset(c, 0, n * n * sizeof(double));
    for (size_t i = 0; i < n; i++) {
        size_t row_a = i * n;
        for (size_t k = 0; k < n; k++) {
            double aik = a[row_a + k];
            size_t row_b = k * n;
            for (size_t j = 0; j < n; j++) {
                c[row_a + j] += aik * b[row_b + j];
            }
        }
    }
    double acc = 0.0;
    for (size_t i = 0; i < n; i++) {
        acc += c[i * n + ((i * 7) % n)];
    }
    acc += c[(n / 2) * n + (n / 2)];
    return acc;
}

int main(int argc, char** argv) {
    size_t n = argc > 1 ? (size_t)strtoull(argv[1], NULL, 10) : 768;
    size_t samples = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 7;
    size_t warmup = argc > 3 ? (size_t)strtoull(argv[3], NULL, 10) : 2;

    size_t total = n * n;
    double* a = (double*)malloc(total * sizeof(double));
    double* b = (double*)malloc(total * sizeof(double));
    double* c = (double*)malloc(total * sizeof(double));
    init_matrices(n, a, b);

    double value = 0.0;
    for (size_t w = 0; w < warmup; w++) {
        value = run_kernel(n, a, b, c);
    }

    uint64_t* times = (uint64_t*)malloc(samples * sizeof(uint64_t));
    for (size_t s = 0; s < samples; s++) {
        uint64_t t0 = now_ns();
        value = run_kernel(n, a, b, c);
        uint64_t t1 = now_ns();
        times[s] = t1 - t0;
    }

    printf("{\"benchmark\":\"matmul\",\"n\":%zu,\"value\":%.12f,\"samples_ns\":[", n, value);
    for (size_t s = 0; s < samples; s++) {
        if (s > 0) { printf(","); }
        printf("%llu", (unsigned long long)times[s]);
    }
    printf("]}\n");

    free(a);
    free(b);
    free(c);
    free(times);
    return 0;
}
