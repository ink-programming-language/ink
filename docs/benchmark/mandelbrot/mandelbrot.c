/* mandelbrot — Mandelbrot set PBM escape-time computation + FNV-1a 64-bit checksum (CLBG)
 * Usage: mandelbrot [N=2000] [SAMPLES=7] [WARMUP=2]
 */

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

static uint64_t run_once(size_t n) {
    size_t row_bytes = (n + 7) / 8;
    size_t total_bytes = row_bytes * n;
    uint8_t* buf = (uint8_t*)malloc(total_bytes);
    double inv_n = 2.0 / (double)n;

    for (size_t y = 0; y < n; y++) {
        double ci = inv_n * (double)y - 1.0;
        uint8_t byte_acc = 0;
        uint32_t bit_num = 0;
        size_t out_idx = y * row_bytes;
        for (size_t x = 0; x < n; x++) {
            double cr = inv_n * (double)x - 1.5;
            double zr = 0.0, zi = 0.0, tr = 0.0, ti = 0.0;
            for (int iter = 0; iter < 50; iter++) {
                zi = 2.0 * zr * zi + ci;
                zr = tr - ti + cr;
                tr = zr * zr;
                ti = zi * zi;
                if (tr + ti > 4.0) {
                    break;
                }
            }
            byte_acc = (uint8_t)(byte_acc << 1);
            if (tr + ti <= 4.0) {
                byte_acc |= 1;
            }
            bit_num++;
            if (bit_num == 8) {
                buf[out_idx++] = byte_acc;
                byte_acc = 0;
                bit_num = 0;
            }
        }
        if (bit_num != 0) {
            byte_acc = (uint8_t)(byte_acc << (8 - bit_num));
            buf[out_idx] = byte_acc;
        }
    }

    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < total_bytes; i++) {
        hash = (hash ^ (uint64_t)buf[i]) * 1099511628211ULL;
    }
    free(buf);
    return hash;
}

int main(int argc, char** argv) {
    size_t n = argc > 1 ? (size_t)strtoull(argv[1], NULL, 10) : 2000;
    size_t samples = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 7;
    size_t warmup = argc > 3 ? (size_t)strtoull(argv[3], NULL, 10) : 2;

    uint64_t checksum = 0;
    for (size_t w = 0; w < warmup; w++) {
        checksum = run_once(n);
    }

    uint64_t* times = (uint64_t*)malloc(samples * sizeof(uint64_t));
    for (size_t s = 0; s < samples; s++) {
        uint64_t t0 = now_ns();
        checksum = run_once(n);
        uint64_t t1 = now_ns();
        times[s] = t1 - t0;
    }

    printf("{\"benchmark\":\"mandelbrot\",\"n\":%zu,\"checksum\":%llu,\"samples_ns\":[", n, (unsigned long long)checksum);
    for (size_t s = 0; s < samples; s++) {
        if (s > 0) { printf(","); }
        printf("%llu", (unsigned long long)times[s]);
    }
    printf("]}\n");
    free(times);
    return 0;
}
