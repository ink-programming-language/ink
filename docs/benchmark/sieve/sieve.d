// sieve — Sieve of Eratosthenes byte-array prime sieve (cache & memory bandwidth benchmark)
// Usage: sieve [N=50000000] [SAMPLES=7] [WARMUP=2]

import core.stdc.stdio : printf;
import core.time : MonoTime;
import std.conv : to;

void runOnce(size_t n, out ulong count, out ulong sum) {
    if (n < 2) {
        count = 0;
        sum = 0;
        return;
    }
    auto comp = new ubyte[](n + 1);
    comp[0] = 1;
    comp[1] = 1;

    for (size_t i = 2; i * i <= n; i++) {
        if (comp[i] == 0) {
            for (size_t j = i * i; j <= n; j += i) {
                comp[j] = 1;
            }
        }
    }

    count = 0;
    sum = 0;
    foreach (k; 2 .. n + 1) {
        if (comp[k] == 0) {
            count++;
            sum += cast(ulong) k;
        }
    }
}

int main(string[] args) {
    size_t n = args.length > 1 ? to!size_t(args[1]) : 50_000_000;
    size_t samples = args.length > 2 ? to!size_t(args[2]) : 7;
    size_t warmup = args.length > 3 ? to!size_t(args[3]) : 2;

    ulong count = 0, checksum = 0;
    foreach (_; 0 .. warmup) {
        runOnce(n, count, checksum);
    }

    auto times = new ulong[](samples);
    foreach (s; 0 .. samples) {
        const t0 = MonoTime.currTime;
        runOnce(n, count, checksum);
        times[s] = cast(ulong)(MonoTime.currTime - t0).total!"nsecs";
    }

    printf("{\"benchmark\":\"sieve\",\"n\":%llu,\"count\":%llu,\"checksum\":%llu,\"samples_ns\":[", cast(ulong) n, count, checksum);
    foreach (s; 0 .. samples) {
        if (s > 0) { printf(","); }
        printf("%llu", times[s]);
    }
    printf("]}\n");
    return 0;
}
