/* sieve — Sieve of Eratosthenes byte-array prime sieve (cache & memory bandwidth benchmark)
 * Usage: sieve [N=50000000] [SAMPLES=7] [WARMUP=2]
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

static void run_once(size_t n, uint64_t* out_count, uint64_t* out_sum) {
    if (n < 2) {
        *out_count = 0;
        *out_sum = 0;
        return;
    }
    uint8_t* comp = (uint8_t*)calloc(n + 1, sizeof(uint8_t));
    comp[0] = 1;
    comp[1] = 1;

    for (size_t i = 2; i * i <= n; i++) {
        if (comp[i] == 0) {
            for (size_t j = i * i; j <= n; j += i) {
                comp[j] = 1;
            }
        }
    }

    uint64_t count = 0;
    uint64_t sum = 0;
    for (size_t k = 2; k <= n; k++) {
        if (comp[k] == 0) {
            count++;
            sum += (uint64_t)k;
        }
    }
    free(comp);
    *out_count = count;
    *out_sum = sum;
}

int main(int argc, char** argv) {
    size_t n = argc > 1 ? (size_t)strtoull(argv[1], NULL, 10) : 50000000;
    size_t samples = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 7;
    size_t warmup = argc > 3 ? (size_t)strtoull(argv[3], NULL, 10) : 2;

    uint64_t count = 0, checksum = 0;
    for (size_t w = 0; w < warmup; w++) {
        run_once(n, &count, &checksum);
    }

    uint64_t* times = (uint64_t*)malloc(samples * sizeof(uint64_t));
    for (size_t s = 0; s < samples; s++) {
        uint64_t t0 = now_ns();
        run_once(n, &count, &checksum);
        uint64_t t1 = now_ns();
        times[s] = t1 - t0;
    }

    printf("{\"benchmark\":\"sieve\",\"n\":%zu,\"count\":%llu,\"checksum\":%llu,\"samples_ns\":[", n, (unsigned long long)count, (unsigned long long)checksum);
    for (size_t s = 0; s < samples; s++) {
        if (s > 0) { printf(","); }
        printf("%llu", (unsigned long long)times[s]);
    }
    printf("]}\n");
    free(times);
    return 0;
}
