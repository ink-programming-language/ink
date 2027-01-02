// fannkuch_redux — Permutation flipping benchmark (CLBG integer / indexing benchmark)
// Usage: fannkuch_redux [N=10] [SAMPLES=7] [WARMUP=2]

import core.stdc.stdio : printf;
import core.time : MonoTime;
import std.conv : to;

void runOnce(size_t n, out long checksum, out long maxFlips) {
    auto perm = new size_t[](n);
    auto perm1 = new size_t[](n);
    auto count = new size_t[](n);
    foreach (i; 0 .. n) {
        perm1[i] = i;
    }

    maxFlips = 0;
    checksum = 0;
    ulong permCount = 0;
    size_t r = n;

    for (;;) {
        while (r != 1) {
            count[r - 1] = r;
            r--;
        }
        perm[] = perm1[];
        long flips = 0;
        size_t k = perm[0];
        while (k != 0) {
            size_t lo = 0, hi = k;
            while (lo < hi) {
                const tmp = perm[lo];
                perm[lo] = perm[hi];
                perm[hi] = tmp;
                lo++;
                hi--;
            }
            flips++;
            k = perm[0];
        }
        if (flips > maxFlips) {
            maxFlips = flips;
        }
        if ((permCount & 1UL) == 0) {
            checksum += flips;
        } else {
            checksum -= flips;
        }
        permCount++;

        for (;;) {
            if (r == n) {
                return;
            }
            const p0 = perm1[0];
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
    }
}

int main(string[] args) {
    size_t n = args.length > 1 ? to!size_t(args[1]) : 10;
    size_t samples = args.length > 2 ? to!size_t(args[2]) : 7;
    size_t warmup = args.length > 3 ? to!size_t(args[3]) : 2;

    long checksum = 0, maxFlips = 0;
    foreach (_; 0 .. warmup) {
        runOnce(n, checksum, maxFlips);
    }

    auto times = new ulong[](samples);
    foreach (s; 0 .. samples) {
        const t0 = MonoTime.currTime;
        runOnce(n, checksum, maxFlips);
        times[s] = cast(ulong)(MonoTime.currTime - t0).total!"nsecs";
    }

    printf("{\"benchmark\":\"fannkuch_redux\",\"n\":%llu,\"checksum\":%lld,\"max_flips\":%lld,\"samples_ns\":[", cast(ulong) n, checksum, maxFlips);
    foreach (s; 0 .. samples) {
        if (s > 0) { printf(","); }
        printf("%llu", times[s]);
    }
    printf("]}\n");
    return 0;
}
