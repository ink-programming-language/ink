// matmul — Dense FP64 matrix multiplication C = A * B with i-k-j loop order (HPC/GEMM kernel)
// Usage: matmul [N=768] [SAMPLES=7] [WARMUP=2]

import core.stdc.stdio : printf;
import core.time : MonoTime;
import std.conv : to;

void initMatrices(size_t n, double[] a, double[] b) {
    foreach (i; 0 .. n) {
        const row = i * n;
        foreach (j; 0 .. n) {
            const long va = cast(long)((i * 131 + j * 17) & 1023) - 512;
            const long vb = cast(long)((i * 29 + j * 97) & 1023) - 512;
            a[row + j] = cast(double) va / 512.0;
            b[row + j] = cast(double) vb / 512.0;
        }
    }
}

double runKernel(size_t n, const double[] a, const double[] b, double[] c) {
    c[] = 0.0;
    foreach (i; 0 .. n) {
        const rowA = i * n;
        auto cRow = c[rowA .. rowA + n];
        foreach (k; 0 .. n) {
            const double aik = a[rowA + k];
            const bRow = b[k * n .. k * n + n];
            foreach (j; 0 .. n) {
                cRow[j] += aik * bRow[j];
            }
        }
    }
    double acc = 0.0;
    foreach (i; 0 .. n) {
        acc += c[i * n + ((i * 7) % n)];
    }
    acc += c[(n / 2) * n + (n / 2)];
    return acc;
}

int main(string[] args) {
    size_t n = args.length > 1 ? to!size_t(args[1]) : 768;
    size_t samples = args.length > 2 ? to!size_t(args[2]) : 7;
    size_t warmup = args.length > 3 ? to!size_t(args[3]) : 2;

    const total = n * n;
    auto a = new double[](total);
    auto b = new double[](total);
    auto c = new double[](total);
    initMatrices(n, a, b);

    double value = 0.0;
    foreach (_; 0 .. warmup) {
        value = runKernel(n, a, b, c);
    }

    auto times = new ulong[](samples);
    foreach (s; 0 .. samples) {
        const t0 = MonoTime.currTime;
        value = runKernel(n, a, b, c);
        times[s] = cast(ulong)(MonoTime.currTime - t0).total!"nsecs";
    }

    printf("{\"benchmark\":\"matmul\",\"n\":%llu,\"value\":%.12f,\"samples_ns\":[", cast(ulong) n, value);
    foreach (s; 0 .. samples) {
        if (s > 0) { printf(","); }
        printf("%llu", times[s]);
    }
    printf("]}\n");
    return 0;
}
