// std.math — IEEE-754 exact floating-point remainder fmod (docs/std/numeric.md).

template[F: type, U: type]
private func fmodBits(x: F, divisor: F, mantBits: u32, signMask: U, absMask: U, expMask: U, fracMask: U, implicitBit: U) -> F {

    const ux = x.toBits();
    const uy = divisor.toBits();
    const sign = ux & signMask;
    const ax = ux & absMask;
    const ay = uy & absMask;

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

    // Extract normalized significands and exponents.
    var ex: i32 = cast[i32](ax >> cast[U](mantBits));
    var mx: U = ax & fracMask;
    if (ex == 0) {
        ex = 1;
        while ((mx & implicitBit) == 0) {
            mx = mx << 1;
            ex -= 1;
        }
    } else {
        mx = mx | implicitBit;
    }

    var ey: i32 = cast[i32](ay >> cast[U](mantBits));
    var my: U = ay & fracMask;
    if (ey == 0) {
        ey = 1;
        while ((my & implicitBit) == 0) {
            my = my << 1;
            ey -= 1;
        }
    } else {
        my = my | implicitBit;
    }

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
        const outBits = sign | (cast[U](re) << cast[U](mantBits)) | (mx & fracMask);
        return F.fromBits(outBits);
    }
    const shift = cast[U](1 - re);
    const subBits = sign | (mx >> shift);
    return F.fromBits(subBits);
}

extend f32 {
    public func fmod(&const self, divisor: f32) -> f32 {
        return fmodBits[f32, u32](self, divisor, 23, 0x80000000, 0x7FFFFFFF, 0x7F800000, 0x007FFFFF, 0x00800000);
    }
}

extend f64 {
    public func fmod(&const self, divisor: f64) -> f64 {
        return fmodBits[f64, u64](self, divisor, 52, 0x8000000000000000, 0x7FFFFFFFFFFFFFFF, 0x7FF0000000000000, 0x000FFFFFFFFFFFFF, 0x0010000000000000);
    }
}
