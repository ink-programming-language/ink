// spectral_norm — Spectral norm of an infinite matrix (CLBG FP64 dense loop benchmark)
// Usage: spectral_norm [N=2000] [SAMPLES=7] [WARMUP=2]

from std.io import print, printlnFmt;
from std.time import Instant;
from std.math import sqrt;
from std.fmt import format, parseU64;

#[inline("always")]
func evalA(i: usize, j: usize) -> f64 {
    const sum = i + j;
    const denom = (sum * (sum + 1)) / 2 + i + 1;
    return 1.0 / cast[f64](denom);
}

func evalATimesU(n: usize, u: slice[f64], au: mut_slice[f64]) -> void {
    for (var i: usize = 0; i < n; i += 1) {
        var acc: f64 = 0.0;
        for (var j: usize = 0; j < n; j += 1) {
            acc += evalA(i, j) * u[j];
        }
        au[i] = acc;
    }
}

func evalAtTimesU(n: usize, u: slice[f64], atu: mut_slice[f64]) -> void {
    for (var i: usize = 0; i < n; i += 1) {
        var acc: f64 = 0.0;
        for (var j: usize = 0; j < n; j += 1) {
            acc += evalA(j, i) * u[j];
        }
        atu[i] = acc;
    }
}

func evalAtATimesU(n: usize, u: slice[f64], atau: mut_slice[f64], tmp: mut_slice[f64]) -> void {
    evalATimesU(n, u, tmp);
    const tmpView: slice[f64] = tmp;
    evalAtTimesU(n, tmpView, atau);
}

func runOnce(n: usize) -> f64 {
    const u = allocBuffer[f64](n);
    const v = allocBuffer[f64](n);
    const tmp = allocBuffer[f64](n);
    for (var i: usize = 0; i < n; i += 1) {
        u[i] = 1.0;
        v[i] = 0.0;
        tmp[i] = 0.0;
    }
    const uView: slice[f64] = u;
    const vView: slice[f64] = v;
    for (var iter: usize = 0; iter < 10; iter += 1) {
        evalAtATimesU(n, uView, v, tmp);
        evalAtATimesU(n, vView, u, tmp);
    }
    var vBv: f64 = 0.0;
    var vv: f64 = 0.0;
    for (var i: usize = 0; i < n; i += 1) {
        vBv += u[i] * v[i];
        vv += v[i] * v[i];
    }
    freeBuffer[f64](u);
    freeBuffer[f64](v);
    freeBuffer[f64](tmp);
    return sqrt(vBv / vv);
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

    var value: f64 = 0.0;
    for (var w: usize = 0; w < warmup; w += 1) {
        value = runOnce(n);
    }

    const times = allocBuffer[u64](samples);
    for (var s: usize = 0; s < samples; s += 1) {
        const t0 = Instant.now();
        value = runOnce(n);
        times[s] = t0.elapsed().asNanos();
    }

    print("{\"benchmark\":\"spectral_norm\",\"n\":");
    print(n.toString());
    print(",\"value\":");
    print(format("{:.12f}", value));
    print(",\"samples_ns\":[");
    for (var s: usize = 0; s < samples; s += 1) {
        if (s > 0) { print(","); }
        print(times[s].toString());
    }
    printlnFmt("]}");
    freeBuffer[u64](times);
    return 0;
}
