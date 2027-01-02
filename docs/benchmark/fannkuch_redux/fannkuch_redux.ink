// fannkuch_redux — Permutation flipping benchmark (CLBG integer / indexing benchmark)
// Usage: fannkuch_redux [N=10] [SAMPLES=7] [WARMUP=2]

from std.io import print, printlnFmt;
from std.time import Instant;
from std.fmt import parseU64;

func runOnce(n: usize) -> tuple[i64, i64] {
    const perm = allocBuffer[usize](n);
    const perm1 = allocBuffer[usize](n);
    const count = allocBuffer[usize](n);
    for (var i: usize = 0; i < n; i += 1) {
        perm1[i] = i;
        perm[i] = 0;
        count[i] = 0;
    }

    var maxFlips: i64 = 0;
    var checksum: i64 = 0;
    var permCount: u64 = 0;
    var r: usize = n;

    while (true) {
        while (r != 1) {
            count[r - 1] = r;
            r -= 1;
        }
        for (var i: usize = 0; i < n; i += 1) {
            perm[i] = perm1[i];
        }
        var flips: i64 = 0;
        var k: usize = perm[0];
        while (k != 0) {
            var lo: usize = 0;
            var hi: usize = k;
            while (lo < hi) {
                const tmp = perm[lo];
                perm[lo] = perm[hi];
                perm[hi] = tmp;
                lo += 1;
                hi -= 1;
            }
            flips += 1;
            k = perm[0];
        }
        if (flips > maxFlips) {
            maxFlips = flips;
        }
        if ((permCount & 1) == 0) {
            checksum += flips;
        } else {
            checksum -= flips;
        }
        permCount += 1;

        var done = false;
        while (true) {
            if (r == n) {
                done = true;
                break;
            }
            const p0 = perm1[0];
            var i: usize = 0;
            while (i < r) {
                perm1[i] = perm1[i + 1];
                i += 1;
            }
            perm1[r] = p0;
            count[r] -= 1;
            if (count[r] > 0) {
                break;
            }
            r += 1;
        }
        if (done) {
            break;
        }
    }

    freeBuffer[usize](perm);
    freeBuffer[usize](perm1);
    freeBuffer[usize](count);
    return (checksum, maxFlips);
}

func main(args: slice[string]) -> i32 {
    var n: usize = 10;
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

    var checksum: i64 = 0;
    var maxFlips: i64 = 0;
    for (var w: usize = 0; w < warmup; w += 1) {
        const res = runOnce(n);
        checksum = res[0];
        maxFlips = res[1];
    }

    const times = allocBuffer[u64](samples);
    for (var s: usize = 0; s < samples; s += 1) {
        const t0 = Instant.now();
        const res = runOnce(n);
        times[s] = t0.elapsed().asNanos();
        checksum = res[0];
        maxFlips = res[1];
    }

    print("{\"benchmark\":\"fannkuch_redux\",\"n\":");
    print(n.toString());
    print(",\"checksum\":");
    print(checksum.toString());
    print(",\"max_flips\":");
    print(maxFlips.toString());
    print(",\"samples_ns\":[");
    for (var s: usize = 0; s < samples; s += 1) {
        if (s > 0) { print(","); }
        print(times[s].toString());
    }
    printlnFmt("]}");
    freeBuffer[u64](times);
    return 0;
}
