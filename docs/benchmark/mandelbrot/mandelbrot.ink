// mandelbrot — Mandelbrot set PBM escape-time computation + FNV-1a 64-bit checksum (CLBG)
// Usage: mandelbrot [N=2000] [SAMPLES=7] [WARMUP=2]

from std.io import print, printlnFmt;
from std.time import Instant;
from std.fmt import parseU64;

func runOnce(n: usize) -> u64 {
    const rowBytes = (n + 7) / 8;
    const totalBytes = rowBytes * n;
    const buf = allocBuffer[u8](totalBytes);
    const invN = 2.0 / cast[f64](n);

    for (var y: usize = 0; y < n; y += 1) {
        const ci = invN * cast[f64](y) - 1.0;
        var byteAcc: u8 = 0;
        var bitNum: u32 = 0;
        var outIdx: usize = y * rowBytes;
        for (var x: usize = 0; x < n; x += 1) {
            const cr = invN * cast[f64](x) - 1.5;
            var zr: f64 = 0.0;
            var zi: f64 = 0.0;
            var tr: f64 = 0.0;
            var ti: f64 = 0.0;
            for (var iter: i32 = 0; iter < 50; iter += 1) {
                zi = 2.0 * zr * zi + ci;
                zr = tr - ti + cr;
                tr = zr * zr;
                ti = zi * zi;
                if (tr + ti > 4.0) {
                    break;
                }
            }
            byteAcc = byteAcc << 1;
            if (tr + ti <= 4.0) {
                byteAcc = byteAcc | 1;
            }
            bitNum += 1;
            if (bitNum == 8) {
                buf[outIdx] = byteAcc;
                outIdx += 1;
                byteAcc = 0;
                bitNum = 0;
            }
        }
        if (bitNum != 0) {
            byteAcc = byteAcc << (8 - bitNum);
            buf[outIdx] = byteAcc;
        }
    }

    var hash: u64 = 14695981039346656037;
    for (var i: usize = 0; i < totalBytes; i += 1) {
        hash = (hash ^ cast[u64](buf[i])) * 1099511628211;
    }
    freeBuffer[u8](buf);
    return hash;
}

func main(args: slice[string]) -> i32 {
    var n: usize = 2000;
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

    var checksum: u64 = 0;
    for (var w: usize = 0; w < warmup; w += 1) {
        checksum = runOnce(n);
    }

    const times = allocBuffer[u64](samples);
    for (var s: usize = 0; s < samples; s += 1) {
        const t0 = Instant.now();
        checksum = runOnce(n);
        times[s] = t0.elapsed().asNanos();
    }

    print("{\"benchmark\":\"mandelbrot\",\"n\":");
    print(n.toString());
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
