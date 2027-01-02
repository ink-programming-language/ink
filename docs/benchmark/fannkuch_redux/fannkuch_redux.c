/* fannkuch_redux — Permutation flipping benchmark (CLBG integer / indexing benchmark)
 * Usage: fannkuch_redux [N=10] [SAMPLES=7] [WARMUP=2]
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

static void run_once(size_t n, int64_t* out_checksum, int64_t* out_max_flips) {
    size_t* perm = (size_t*)malloc(n * sizeof(size_t));
    size_t* perm1 = (size_t*)malloc(n * sizeof(size_t));
    size_t* count = (size_t*)malloc(n * sizeof(size_t));
    for (size_t i = 0; i < n; i++) {
        perm1[i] = i;
        perm[i] = 0;
        count[i] = 0;
    }

    int64_t max_flips = 0;
    int64_t checksum = 0;
    uint64_t perm_count = 0;
    size_t r = n;

    for (;;) {
        while (r != 1) {
            count[r - 1] = r;
            r--;
        }
        for (size_t i = 0; i < n; i++) {
            perm[i] = perm1[i];
        }
        int64_t flips = 0;
        size_t k = perm[0];
        while (k != 0) {
            size_t lo = 0, hi = k;
            while (lo < hi) {
                size_t tmp = perm[lo];
                perm[lo] = perm[hi];
                perm[hi] = tmp;
                lo++;
                hi--;
            }
            flips++;
            k = perm[0];
        }
        if (flips > max_flips) {
            max_flips = flips;
        }
        if ((perm_count & 1ULL) == 0) {
            checksum += flips;
        } else {
            checksum -= flips;
        }
        perm_count++;

        int done = 0;
        for (;;) {
            if (r == n) {
                done = 1;
                break;
            }
            size_t p0 = perm1[0];
            size_t i = 0;
            while (i < r) {
                perm1[i] = perm1[i + 1];
                i++;
            }
            perm1[r] = p0;
            count[r]--;
            if (count[r] > 0) {
                break;
            }
            r++;
        }
        if (done) {
            break;
        }
    }

    free(perm);
    free(perm1);
    free(count);
    *out_checksum = checksum;
    *out_max_flips = max_flips;
}

int main(int argc, char** argv) {
    size_t n = argc > 1 ? (size_t)strtoull(argv[1], NULL, 10) : 10;
    size_t samples = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 7;
    size_t warmup = argc > 3 ? (size_t)strtoull(argv[3], NULL, 10) : 2;

    int64_t checksum = 0, max_flips = 0;
    for (size_t w = 0; w < warmup; w++) {
        run_once(n, &checksum, &max_flips);
    }

    uint64_t* times = (uint64_t*)malloc(samples * sizeof(uint64_t));
    for (size_t s = 0; s < samples; s++) {
        uint64_t t0 = now_ns();
        run_once(n, &checksum, &max_flips);
        uint64_t t1 = now_ns();
        times[s] = t1 - t0;
    }

    printf("{\"benchmark\":\"fannkuch_redux\",\"n\":%zu,\"checksum\":%lld,\"max_flips\":%lld,\"samples_ns\":[", n, (long long)checksum, (long long)max_flips);
    for (size_t s = 0; s < samples; s++) {
        if (s > 0) { printf(","); }
        printf("%llu", (unsigned long long)times[s]);
    }
    printf("]}\n");
    free(times);
    return 0;
}
