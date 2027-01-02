// sieve — Sieve of Eratosthenes byte-array prime sieve (cache & memory bandwidth benchmark)
// Usage: sieve [N=50000000] [SAMPLES=7] [WARMUP=2]

from std.io import print, printlnFmt;
from std.time import Instant;
from std.fmt import parseU64;
from std.core import writeBytes;

func runOnce(n: usize) -> tuple[u64, u64] {
    if (n < 2) {
        return (0, 0);
    }
    const len = n + 1;
    const comp = allocBuffer[u8](len);
    writeBytes(comp.asMutPtr(), 0, len);
    comp[0] = 1;
    comp[1] = 1;

    var i: usize = 2;
    while (i * i <= n) {
        if (comp[i] == 0) {
            var j = i * i;
            while (j <= n) {
                comp[j] = 1;
                j += i;
            }
        }
        i += 1;
    }

    var count: u64 = 0;
    var sum: u64 = 0;
    for (var k: usize = 2; k <= n; k += 1) {
        if (comp[k] == 0) {
            count += 1;
            sum += cast[u64](k);
        }
    }
    freeBuffer[u8](comp);
    return (count, sum);
}

func main(args: slice[string]) -> i32 {
    var n: usize = 50000000;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len() > 0) {
        const p = parseU64(args[0]);
        if (p.isOk()) { n = cast[usize](p.value()); }
    }
    if (args.len() > 1) {
        const p = parseU64(args[1]);
        if (p.isOk()) { samples = cast[usize](p.value()); }
    }
    if (args.len() > 2) {
        const p = parseU64(args[2]);
        if (p.isOk()) { warmup = cast[usize](p.value()); }
    }

    var count: u64 = 0;
    var checksum: u64 = 0;
    for (var w: usize = 0; w < warmup; w += 1) {
        const res = runOnce(n);
        count = res[0];
        checksum = res[1];
    }

    const times = allocBuffer[u64](samples);
    for (var s: usize = 0; s < samples; s += 1) {
        const t0 = Instant.now();
        const res = runOnce(n);
        times[s] = t0.elapsed().asNanos();
        count = res[0];
        checksum = res[1];
    }

    print("{\"benchmark\":\"sieve\",\"n\":");
    print(n.toString());
    print(",\"count\":");
    print(count.toString());
    print(",\"checksum\":");
    print(checksum.toString());
    print(",\"samples_ns\":[");
    for (var s: usize = 0; s < samples; s += 1) {
        if (s > 0) { print(","); }
        print(times[s].toString());
    }
    printlnFmt("]}");
    freeBuffer[u64](times);
    return 0;
}
