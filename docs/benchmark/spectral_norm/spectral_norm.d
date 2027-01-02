// spectral_norm — Spectral norm of an infinite matrix (CLBG FP64 dense loop benchmark)
// Usage: spectral_norm [N=2000] [SAMPLES=7] [WARMUP=2]

import core.stdc.stdio : printf;
import core.time : MonoTime;
import std.conv : to;
import std.math : sqrt;

pragma(inline, true)
double evalA(size_t i, size_t j) {
    const sum = i + j;
    const denom = (sum * (sum + 1)) / 2 + i + 1;
    return 1.0 / cast(double) denom;
}

void evalATimesU(const double[] u, double[] au) {
    const n = u.length;
    foreach (i; 0 .. n) {
        double acc = 0.0;
        foreach (j; 0 .. n) {
            acc += evalA(i, j) * u[j];
        }
        au[i] = acc;
    }
}

void evalAtTimesU(const double[] u, double[] atu) {
    const n = u.length;
    foreach (i; 0 .. n) {
        double acc = 0.0;
        foreach (j; 0 .. n) {
            acc += evalA(j, i) * u[j];
        }
        atu[i] = acc;
    }
}

void evalAtATimesU(const double[] u, double[] atau, double[] tmp) {
    evalATimesU(u, tmp);
    evalAtTimesU(tmp, atau);
}

double runOnce(size_t n) {
    auto u = new double[](n);
    auto v = new double[](n);
    auto tmp = new double[](n);
    u[] = 1.0;
    v[] = 0.0;
    tmp[] = 0.0;
    foreach (_; 0 .. 10) {
        evalAtATimesU(u, v, tmp);
        evalAtATimesU(v, u, tmp);
    }
    double vBv = 0.0;
    double vv = 0.0;
    foreach (i; 0 .. n) {
        vBv += u[i] * v[i];
        vv += v[i] * v[i];
    }
    return sqrt(vBv / vv);
}

int main(string[] args) {
    size_t n = args.length > 1 ? to!size_t(args[1]) : 2000;
    size_t samples = args.length > 2 ? to!size_t(args[2]) : 7;
    size_t warmup = args.length > 3 ? to!size_t(args[3]) : 2;

    double value = 0.0;
    foreach (_; 0 .. warmup) {
        value = runOnce(n);
    }

    auto times = new ulong[](samples);
    foreach (s; 0 .. samples) {
        const t0 = MonoTime.currTime;
        value = runOnce(n);
        times[s] = cast(ulong)(MonoTime.currTime - t0).total!"nsecs";
    }

    printf("{\"benchmark\":\"spectral_norm\",\"n\":%llu,\"value\":%.12f,\"samples_ns\":[", cast(ulong) n, value);
    foreach (s; 0 .. samples) {
        if (s > 0) { printf(","); }
        printf("%llu", times[s]);
    }
    printf("]}\n");
    return 0;
}
