// matmul — Dense FP64 matrix multiplication C = A * B with i-k-j loop order (HPC/GEMM kernel)
// Usage: matmul [N=768] [SAMPLES=7] [WARMUP=2]

from std.io import print, printlnFmt;
from std.time import Instant;
from std.fmt import format, parseU64;

func initMatrices(n: usize, a: mut_slice[f64], b: mut_slice[f64]) -> void {
    for (var i: usize = 0; i < n; i += 1) {
        const row = i * n;
        for (var j: usize = 0; j < n; j += 1) {
            const va = cast[i64]((i * 131 + j * 17) & 1023) - 512;
            const vb = cast[i64]((i * 29 + j * 97) & 1023) - 512;
            a[row + j] = cast[f64](va) / 512.0;
            b[row + j] = cast[f64](vb) / 512.0;
        }
    }
}

func runKernel(n: usize, a: slice[f64], b: slice[f64], c: mut_slice[f64]) -> f64 {
    const total = n * n;
    for (var idx: usize = 0; idx < total; idx += 1) {
        c[idx] = 0.0;
    }
    for (var i: usize = 0; i < n; i += 1) {
        const rowA = i * n;
        const cRow = c[rowA..(rowA + n)];
        for (var k: usize = 0; k < n; k += 1) {
            const aik = a[rowA + k];
            const rowB = k * n;
            const bRow = b[rowB..(rowB + n)];
            for (var j: usize = 0; j < n; j += 1) {
                cRow[j] += aik * bRow[j];
            }
        }
    }
    var acc: f64 = 0.0;
    for (var i: usize = 0; i < n; i += 1) {
        acc += c[i * n + ((i * 7) % n)];
    }
    acc += c[(n / 2) * n + (n / 2)];
    return acc;
}

func main(args: slice[string]) -> i32 {
    var n: usize = 768;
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

    const total = n * n;
    const a = allocBuffer[f64](total);
    const b = allocBuffer[f64](total);
    const c = allocBuffer[f64](total);
    initMatrices(n, a, b);
    const aView: slice[f64] = a;
    const bView: slice[f64] = b;

    var value: f64 = 0.0;
    for (var w: usize = 0; w < warmup; w += 1) {
        value = runKernel(n, aView, bView, c);
    }

    const times = allocBuffer[u64](samples);
    for (var s: usize = 0; s < samples; s += 1) {
        const t0 = Instant.now();
        value = runKernel(n, aView, bView, c);
        times[s] = t0.elapsed().asNanos();
    }

    print("{\"benchmark\":\"matmul\",\"n\":");
    print(n.toString());
    print(",\"value\":");
    print(format("{:.12f}", value));
    print(",\"samples_ns\":[");
    for (var s: usize = 0; s < samples; s += 1) {
        if (s > 0) { print(","); }
        print(times[s].toString());
    }
    printlnFmt("]}");

    freeBuffer[f64](a);
    freeBuffer[f64](b);
    freeBuffer[f64](c);
    freeBuffer[u64](times);
    return 0;
}
