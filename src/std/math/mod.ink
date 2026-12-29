// std.math — IEEE-754 exact floating-point remainder fmod (docs/std/numeric.md).

extend f32 {
    public func fmod(&const self, divisor: f32) -> f32 {
        const ux = self.toBits();
        const uy = divisor.toBits();
        const sign = ux & 0x80000000;
        const ax = ux & 0x7FFFFFFF;
        const ay = uy & 0x7FFFFFFF;

        // NaN, x == inf, or y == 0 -> NaN.
        if (ay == 0 || ax >= 0x7F800000 || ay > 0x7F800000) {
            return f32.NAN;
        }
        // |x| < |y| (including x finite and y == inf) -> x unchanged.
        if (ax < ay) {
            return self;
        }
        // |x| == |y| -> +-0.0 with sign of x.
        if (ax == ay) {
            return f32.fromBits(sign);
        }

        // Extract normalized significands and exponents.
        var ex: i32 = cast[i32](ax >> 23);
        var mx: u32 = ax & 0x007FFFFF;
        if (ex == 0) {
            ex = 1;
            while ((mx & 0x00800000) == 0) {
                mx = mx << 1;
                ex -= 1;
            }
        } else {
            mx = mx | 0x00800000;
        }

        var ey: i32 = cast[i32](ay >> 23);
        var my: u32 = ay & 0x007FFFFF;
        if (ey == 0) {
            ey = 1;
            while ((my & 0x00800000) == 0) {
                my = my << 1;
                ey -= 1;
            }
        } else {
            my = my | 0x00800000;
        }

        // Exact binary long-division remainder.
        var n = ex - ey;
        while (n > 0) {
            if (mx >= my) {
                mx -= my;
                if (mx == 0) {
                    return f32.fromBits(sign);
                }
            }
            mx = mx << 1;
            n -= 1;
        }
        if (mx >= my) {
            mx -= my;
            if (mx == 0) {
                return f32.fromBits(sign);
            }
        }

        // Re-normalize remainder into IEEE-754 binary32.
        var re = ey;
        while ((mx & 0x00800000) == 0) {
            mx = mx << 1;
            re -= 1;
        }
        if (re > 0) {
            const outBits = sign | (cast[u32](re) << 23) | (mx & 0x007FFFFF);
            return f32.fromBits(outBits);
        }
        const shift = cast[u32](1 - re);
        const subBits = sign | (mx >> shift);
        return f32.fromBits(subBits);
    }
}

extend f64 {
    public func fmod(&const self, divisor: f64) -> f64 {
        const ux = self.toBits();
        const uy = divisor.toBits();
        const sign = ux & 0x8000000000000000;
        const ax = ux & 0x7FFFFFFFFFFFFFFF;
        const ay = uy & 0x7FFFFFFFFFFFFFFF;

        // NaN, x == inf, or y == 0 -> NaN.
        if (ay == 0 || ax >= 0x7FF0000000000000 || ay > 0x7FF0000000000000) {
            return f64.NAN;
        }
        // |x| < |y| (including x finite and y == inf) -> x unchanged.
        if (ax < ay) {
            return self;
        }
        // |x| == |y| -> +-0.0 with sign of x.
        if (ax == ay) {
            return f64.fromBits(sign);
        }

        var ex: i32 = cast[i32](ax >> 52);
        var mx: u64 = ax & 0x000FFFFFFFFFFFFF;
        if (ex == 0) {
            ex = 1;
            while ((mx & 0x0010000000000000) == 0) {
                mx = mx << 1;
                ex -= 1;
            }
        } else {
            mx = mx | 0x0010000000000000;
        }

        var ey: i32 = cast[i32](ay >> 52);
        var my: u64 = ay & 0x000FFFFFFFFFFFFF;
        if (ey == 0) {
            ey = 1;
            while ((my & 0x0010000000000000) == 0) {
                my = my << 1;
                ey -= 1;
            }
        } else {
            my = my | 0x0010000000000000;
        }

        var n = ex - ey;
        while (n > 0) {
            if (mx >= my) {
                mx -= my;
                if (mx == 0) {
                    return f64.fromBits(sign);
                }
            }
            mx = mx << 1;
            n -= 1;
        }
        if (mx >= my) {
            mx -= my;
            if (mx == 0) {
                return f64.fromBits(sign);
            }
        }

        var re = ey;
        while ((mx & 0x0010000000000000) == 0) {
            mx = mx << 1;
            re -= 1;
        }
        if (re > 0) {
            const outBits = sign | (cast[u64](re) << 52) | (mx & 0x000FFFFFFFFFFFFF);
            return f64.fromBits(outBits);
        }
        const shift = cast[u64](1 - re);
        const subBits = sign | (mx >> shift);
        return f64.fromBits(subBits);
    }
}
