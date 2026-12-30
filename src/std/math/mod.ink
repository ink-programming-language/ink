// std.math — IEEE-754 exact floating-point remainder fmod (docs/std/numeric.md).

template[U: type]
private func normalizeSignificand(absBits: U, mantBits: U, fracMask: U, implicitBit: U) -> tuple[i32, U] {
    var exp: i32 = cast[i32](absBits >> mantBits);
    var mant: U = absBits & fracMask;
    if (exp == 0) {
        exp = 1;
        while ((mant & implicitBit) == 0) {
            mant = mant << 1;
            exp -= 1;
        }
    } else {
        mant = mant | implicitBit;
    }
    return (exp, mant);
}

template[F: type, U: type]
private func fmodBits(x: F, divisor: F) -> F {
    comptime const isF32: bool = F == f32;
    comptime const mantBits: U = (comptime if (isF32) 23 else 52);
    comptime const signMask: U = (comptime if (isF32) 0x80000000 else 0x8000000000000000);
    comptime const absMask: U = ~signMask;
    comptime const expMask: U = (comptime if (isF32) 0x7F800000 else 0x7FF0000000000000);
    comptime const fracMask: U = (comptime if (isF32) 0x007FFFFF else 0x000FFFFFFFFFFFFF);
    comptime const implicitBit: U = fracMask + 1;

    const ux: U = x.toBits();
    const uy: U = divisor.toBits();
    const sign: U = ux & signMask;
    const ax: U = ux & absMask;
    const ay: U = uy & absMask;

    // NaN, x == inf, or y == 0 -> NaN.
    if (ay == 0 || ax >= expMask || ay > expMask) {
        return F.NAN;
    }
    // |x| < |y| (including x finite and y == inf) -> x unchanged.
    if (ax < ay) {
        return x;
    }
    // |x| == |y| -> +-0.0 with sign of x.
    if (ax == ay) {
        return F.fromBits(sign);
    }

    const (ex, mx0) = normalizeSignificand[U](ax, mantBits, fracMask, implicitBit);
    const (ey, my) = normalizeSignificand[U](ay, mantBits, fracMask, implicitBit);
    var mx: U = mx0;

    // Exact binary long-division remainder.
    var n = ex - ey;
    while (n > 0) {
        if (mx >= my) {
            mx -= my;
            if (mx == 0) {
                return F.fromBits(sign);
            }
        }
        mx = mx << 1;
        n -= 1;
    }
    if (mx >= my) {
        mx -= my;
        if (mx == 0) {
            return F.fromBits(sign);
        }
    }

    // Re-normalize remainder into IEEE-754 representation.
    var re = ey;
    while ((mx & implicitBit) == 0) {
        mx = mx << 1;
        re -= 1;
    }
    if (re > 0) {
        return F.fromBits(sign | (cast[U](re) << mantBits) | (mx & fracMask));
    }
    const shift = cast[U](1 - re);
    return F.fromBits(sign | (mx >> shift));
}

extend f32 {
    public func fmod(&const self, divisor: f32) -> f32 {
        return fmodBits[f32, u32](self, divisor);
    }
}

extend f64 {
    public func fmod(&const self, divisor: f64) -> f64 {
        return fmodBits[f64, u64](self, divisor);
    }
}
