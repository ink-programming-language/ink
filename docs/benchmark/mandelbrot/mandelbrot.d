// mandelbrot — Mandelbrot set PBM escape-time computation + FNV-1a 64-bit checksum (CLBG)
// Usage: mandelbrot [N=2000] [SAMPLES=7] [WARMUP=2]

import core.stdc.stdio : printf;
import core.time : MonoTime;
import std.conv : to;

ulong runOnce(size_t n) {
    const rowBytes = (n + 7) / 8;
    const totalBytes = rowBytes * n;
    auto buf = new ubyte[](totalBytes);
    const double invN = 2.0 / cast(double) n;

    foreach (y; 0 .. n) {
        const double ci = invN * cast(double) y - 1.0;
        ubyte byteAcc = 0;
        uint bitNum = 0;
        size_t outIdx = y * rowBytes;
        foreach (x; 0 .. n) {
            const double cr = invN * cast(double) x - 1.5;
            double zr = 0.0, zi = 0.0, tr = 0.0, ti = 0.0;
            foreach (_; 0 .. 50) {
                zi = 2.0 * zr * zi + ci;
                zr = tr - ti + cr;
                tr = zr * zr;
                ti = zi * zi;
                if (tr + ti > 4.0) {
                    break;
                }
            }
            byteAcc <<= 1;
            if (tr + ti <= 4.0) {
                byteAcc |= 1;
            }
            bitNum++;
            if (bitNum == 8) {
                buf[outIdx++] = byteAcc;
                byteAcc = 0;
                bitNum = 0;
            }
        }
        if (bitNum != 0) {
            byteAcc <<= (8 - bitNum);
            buf[outIdx] = byteAcc;
        }
    }

    ulong hash = 14695981039346656037UL;
    foreach (b; buf) {
        hash = (hash ^ cast(ulong) b) * 1099511628211UL;
    }
    return hash;
}

int main(string[] args) {
    size_t n = args.length > 1 ? to!size_t(args[1]) : 2000;
    size_t samples = args.length > 2 ? to!size_t(args[2]) : 7;
    size_t warmup = args.length > 3 ? to!size_t(args[3]) : 2;

    ulong checksum = 0;
    foreach (_; 0 .. warmup) {
        checksum = runOnce(n);
    }

    auto times = new ulong[](samples);
    foreach (s; 0 .. samples) {
        const t0 = MonoTime.currTime;
        checksum = runOnce(n);
        times[s] = cast(ulong)(MonoTime.currTime - t0).total!"nsecs";
    }

    printf("{\"benchmark\":\"mandelbrot\",\"n\":%llu,\"checksum\":%llu,\"samples_ns\":[", cast(ulong) n, checksum);
    foreach (s; 0 .. samples) {
        if (s > 0) { printf(","); }
        printf("%llu", times[s]);
    }
    printf("]}\n");
    return 0;
}
