// std.math — Mathematical constants, full IEEE-754 f32/f64 libm functions, exact fmod, and integer math.

// ============================================================================
// Mathematical constants
// ============================================================================

public comptime const PI: f64 = 3.14159265358979323846;
public comptime const TAU: f64 = 6.28318530717958647692;
public comptime const E: f64 = 2.71828182845904523536;
public comptime const FRAC_PI_2: f64 = 1.57079632679489661923;
public comptime const FRAC_PI_4: f64 = 0.78539816339744830962;
public comptime const FRAC_1_PI: f64 = 0.31830988618379067154;
public comptime const FRAC_2_PI: f64 = 0.63661977236758134308;
public comptime const SQRT_2: f64 = 1.41421356237309504880;
public comptime const FRAC_1_SQRT_2: f64 = 0.70710678118654752440;
public comptime const LN_2: f64 = 0.69314718055994530942;
public comptime const LN_10: f64 = 2.30258509299404568402;
public comptime const LOG2_E: f64 = 1.44269504088896340736;
public comptime const LOG10_E: f64 = 0.43429448190325182765;
public comptime const PHI: f64 = 1.61803398874989484820;

public comptime const PI_F32: f32 = 3.1415927;
public comptime const TAU_F32: f32 = 6.2831855;
public comptime const E_F32: f32 = 2.7182817;
public comptime const FRAC_PI_2_F32: f32 = 1.5707964;
public comptime const FRAC_PI_4_F32: f32 = 0.7853982;
public comptime const FRAC_1_PI_F32: f32 = 0.31830987;
public comptime const FRAC_2_PI_F32: f32 = 0.63661975;
public comptime const SQRT_2_F32: f32 = 1.4142135;
public comptime const FRAC_1_SQRT_2_F32: f32 = 0.70710677;
public comptime const LN_2_F32: f32 = 0.6931472;
public comptime const LN_10_F32: f32 = 2.3025851;
public comptime const LOG2_E_F32: f32 = 1.4426950;
public comptime const LOG10_E_F32: f32 = 0.4342945;
public comptime const PHI_F32: f32 = 1.6180340;

// ============================================================================
// Runtime PAL libm imports
// ============================================================================

#[abi("C"), linkImport("__ink_f32_sqrt")] private func rtF32Sqrt(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_cbrt")] private func rtF32Cbrt(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_hypot")] private func rtF32Hypot(x: f32, y: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_pow")] private func rtF32Pow(x: f32, y: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_exp")] private func rtF32Exp(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_exp2")] private func rtF32Exp2(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_expm1")] private func rtF32Expm1(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_ln")] private func rtF32Ln(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_log2")] private func rtF32Log2(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_log10")] private func rtF32Log10(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_log1p")] private func rtF32Log1p(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_sin")] private func rtF32Sin(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_cos")] private func rtF32Cos(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_tan")] private func rtF32Tan(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_asin")] private func rtF32Asin(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_acos")] private func rtF32Acos(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_atan")] private func rtF32Atan(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_atan2")] private func rtF32Atan2(y: f32, x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_sinh")] private func rtF32Sinh(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_cosh")] private func rtF32Cosh(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_tanh")] private func rtF32Tanh(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_asinh")] private func rtF32Asinh(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_acosh")] private func rtF32Acosh(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_atanh")] private func rtF32Atanh(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_floor")] private func rtF32Floor(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_ceil")] private func rtF32Ceil(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_round")] private func rtF32Round(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_round_even")] private func rtF32RoundEven(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_trunc")] private func rtF32Trunc(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_fma")] private func rtF32Fma(a: f32, b: f32, c: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_copysign")] private func rtF32Copysign(mag: f32, sgn: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_nextafter")] private func rtF32Nextafter(x: f32, y: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_remainder")] private func rtF32Remainder(x: f32, y: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_erf")] private func rtF32Erf(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_erfc")] private func rtF32Erfc(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_lgamma")] private func rtF32Lgamma(x: f32) -> f32;
#[abi("C"), linkImport("__ink_f32_tgamma")] private func rtF32Tgamma(x: f32) -> f32;

#[abi("C"), linkImport("__ink_f64_sqrt")] private func rtF64Sqrt(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_cbrt")] private func rtF64Cbrt(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_hypot")] private func rtF64Hypot(x: f64, y: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_pow")] private func rtF64Pow(x: f64, y: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_exp")] private func rtF64Exp(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_exp2")] private func rtF64Exp2(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_expm1")] private func rtF64Expm1(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_ln")] private func rtF64Ln(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_log2")] private func rtF64Log2(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_log10")] private func rtF64Log10(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_log1p")] private func rtF64Log1p(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_sin")] private func rtF64Sin(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_cos")] private func rtF64Cos(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_tan")] private func rtF64Tan(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_asin")] private func rtF64Asin(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_acos")] private func rtF64Acos(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_atan")] private func rtF64Atan(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_atan2")] private func rtF64Atan2(y: f64, x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_sinh")] private func rtF64Sinh(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_cosh")] private func rtF64Cosh(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_tanh")] private func rtF64Tanh(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_asinh")] private func rtF64Asinh(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_acosh")] private func rtF64Acosh(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_atanh")] private func rtF64Atanh(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_floor")] private func rtF64Floor(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_ceil")] private func rtF64Ceil(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_round")] private func rtF64Round(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_round_even")] private func rtF64RoundEven(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_trunc")] private func rtF64Trunc(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_fma")] private func rtF64Fma(a: f64, b: f64, c: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_copysign")] private func rtF64Copysign(mag: f64, sgn: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_nextafter")] private func rtF64Nextafter(x: f64, y: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_remainder")] private func rtF64Remainder(x: f64, y: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_erf")] private func rtF64Erf(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_erfc")] private func rtF64Erfc(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_lgamma")] private func rtF64Lgamma(x: f64) -> f64;
#[abi("C"), linkImport("__ink_f64_tgamma")] private func rtF64Tgamma(x: f64) -> f64;

public enum FpCategory {
    case Nan, Infinite, Zero, Subnormal, Normal;
}

// ============================================================================
// IEEE-754 exact floating-point remainder fmod
// ============================================================================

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

    if (ay == 0 || ax >= expMask || ay > expMask) {
        return F.NAN;
    }
    if (ax < ay) {
        return x;
    }
    if (ax == ay) {
        return F.fromBits(sign);
    }

    const (ex, mx0) = normalizeSignificand[U](ax, mantBits, fracMask, implicitBit);
    const (ey, my) = normalizeSignificand[U](ay, mantBits, fracMask, implicitBit);
    var mx: U = mx0;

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

// ============================================================================
// Unified comptime-generated f32 and f64 extensions
// ============================================================================

comptime for (F in (f32, f64)) ${
    extend F {
        public func fmod(&const self, divisor: F) -> F {
            comptime if (F == f32) ${ return fmodBits[f32, u32](self, divisor); } else ${ return fmodBits[f64, u64](self, divisor); }
        }
        public func sqrt(&const self) -> F { comptime if (F == f32) ${ return rtF32Sqrt(self); } else ${ return rtF64Sqrt(self); } }
        public func cbrt(&const self) -> F { comptime if (F == f32) ${ return rtF32Cbrt(self); } else ${ return rtF64Cbrt(self); } }
        public func hypot(&const self, other: F) -> F { comptime if (F == f32) ${ return rtF32Hypot(self, other); } else ${ return rtF64Hypot(self, other); } }
        public func pow(&const self, exp: F) -> F { comptime if (F == f32) ${ return rtF32Pow(self, exp); } else ${ return rtF64Pow(self, exp); } }
        public func exp(&const self) -> F { comptime if (F == f32) ${ return rtF32Exp(self); } else ${ return rtF64Exp(self); } }
        public func exp2(&const self) -> F { comptime if (F == f32) ${ return rtF32Exp2(self); } else ${ return rtF64Exp2(self); } }
        public func expm1(&const self) -> F { comptime if (F == f32) ${ return rtF32Expm1(self); } else ${ return rtF64Expm1(self); } }
        public func ln(&const self) -> F { comptime if (F == f32) ${ return rtF32Ln(self); } else ${ return rtF64Ln(self); } }
        public func log2(&const self) -> F { comptime if (F == f32) ${ return rtF32Log2(self); } else ${ return rtF64Log2(self); } }
        public func log10(&const self) -> F { comptime if (F == f32) ${ return rtF32Log10(self); } else ${ return rtF64Log10(self); } }
        public func log1p(&const self) -> F { comptime if (F == f32) ${ return rtF32Log1p(self); } else ${ return rtF64Log1p(self); } }
        public func log(&const self, base: F) -> F {
            if (base <= 0.0 || base.isNan() || self.isNan()) {
                comptime if (F == f32) ${ return f32.NAN; } else ${ return f64.NAN; }
            }
            if (base == 1.0) {
                if (self == 1.0) {
                    comptime if (F == f32) ${ return f32.NAN; } else ${ return f64.NAN; }
                }
                if (self > 1.0) {
                    comptime if (F == f32) ${ return f32.INF; } else ${ return f64.INF; }
                }
                if (self > 0.0) {
                    comptime if (F == f32) ${ return f32.NEG_INF; } else ${ return f64.NEG_INF; }
                }
                comptime if (F == f32) ${ return f32.NAN; } else ${ return f64.NAN; }
            }
            if (base == 2.0) {
                return self.log2();
            }
            if (base == 10.0) {
                return self.log10();
            }
            return self.ln() / base.ln();
        }
        public func sin(&const self) -> F { comptime if (F == f32) ${ return rtF32Sin(self); } else ${ return rtF64Sin(self); } }
        public func cos(&const self) -> F { comptime if (F == f32) ${ return rtF32Cos(self); } else ${ return rtF64Cos(self); } }
        public func sinCos(&const self) -> tuple[F, F] { return (self.sin(), self.cos()); }
        public func tan(&const self) -> F { comptime if (F == f32) ${ return rtF32Tan(self); } else ${ return rtF64Tan(self); } }
        public func asin(&const self) -> F { comptime if (F == f32) ${ return rtF32Asin(self); } else ${ return rtF64Asin(self); } }
        public func acos(&const self) -> F { comptime if (F == f32) ${ return rtF32Acos(self); } else ${ return rtF64Acos(self); } }
        public func atan(&const self) -> F { comptime if (F == f32) ${ return rtF32Atan(self); } else ${ return rtF64Atan(self); } }
        public func atan2(&const self, x: F) -> F { comptime if (F == f32) ${ return rtF32Atan2(self, x); } else ${ return rtF64Atan2(self, x); } }
        public func sinh(&const self) -> F { comptime if (F == f32) ${ return rtF32Sinh(self); } else ${ return rtF64Sinh(self); } }
        public func cosh(&const self) -> F { comptime if (F == f32) ${ return rtF32Cosh(self); } else ${ return rtF64Cosh(self); } }
        public func tanh(&const self) -> F { comptime if (F == f32) ${ return rtF32Tanh(self); } else ${ return rtF64Tanh(self); } }
        public func asinh(&const self) -> F { comptime if (F == f32) ${ return rtF32Asinh(self); } else ${ return rtF64Asinh(self); } }
        public func acosh(&const self) -> F { comptime if (F == f32) ${ return rtF32Acosh(self); } else ${ return rtF64Acosh(self); } }
        public func atanh(&const self) -> F { comptime if (F == f32) ${ return rtF32Atanh(self); } else ${ return rtF64Atanh(self); } }
        public func floor(&const self) -> F { comptime if (F == f32) ${ return rtF32Floor(self); } else ${ return rtF64Floor(self); } }
        public func ceil(&const self) -> F { comptime if (F == f32) ${ return rtF32Ceil(self); } else ${ return rtF64Ceil(self); } }
        public func round(&const self) -> F { comptime if (F == f32) ${ return rtF32Round(self); } else ${ return rtF64Round(self); } }
        public func roundEven(&const self) -> F { comptime if (F == f32) ${ return rtF32RoundEven(self); } else ${ return rtF64RoundEven(self); } }
        public func trunc(&const self) -> F { comptime if (F == f32) ${ return rtF32Trunc(self); } else ${ return rtF64Trunc(self); } }
        public func fract(&const self) -> F { return self - self.trunc(); }
        public func mulAdd(&const self, a: F, b: F) -> F { comptime if (F == f32) ${ return rtF32Fma(self, a, b); } else ${ return rtF64Fma(self, a, b); } }
        public func copysign(&const self, sign: F) -> F { comptime if (F == f32) ${ return rtF32Copysign(self, sign); } else ${ return rtF64Copysign(self, sign); } }
        public func nextafter(&const self, toward: F) -> F { comptime if (F == f32) ${ return rtF32Nextafter(self, toward); } else ${ return rtF64Nextafter(self, toward); } }
        public func remainder(&const self, divisor: F) -> F { comptime if (F == f32) ${ return rtF32Remainder(self, divisor); } else ${ return rtF64Remainder(self, divisor); } }
        public func erf(&const self) -> F { comptime if (F == f32) ${ return rtF32Erf(self); } else ${ return rtF64Erf(self); } }
        public func erfc(&const self) -> F { comptime if (F == f32) ${ return rtF32Erfc(self); } else ${ return rtF64Erfc(self); } }
        public func lgamma(&const self) -> F { comptime if (F == f32) ${ return rtF32Lgamma(self); } else ${ return rtF64Lgamma(self); } }
        public func tgamma(&const self) -> F { comptime if (F == f32) ${ return rtF32Tgamma(self); } else ${ return rtF64Tgamma(self); } }
        public func classify(&const self) -> FpCategory {
            if (self.isNan()) { return FpCategory.Nan; }
            if (!self.isFinite()) { return FpCategory.Infinite; }
            if (self == 0.0) { return FpCategory.Zero; }
            if (self.isSubnormal()) { return FpCategory.Subnormal; }
            return FpCategory.Normal;
        }
        public func toRadians(&const self) -> F {
            comptime if (F == f32) ${ return self * (PI_F32 / 180.0); } else ${ return self * (PI / 180.0); }
        }
        public func toDegrees(&const self) -> F {
            comptime if (F == f32) ${ return self * (180.0 / PI_F32); } else ${ return self * (180.0 / PI); }
        }
    }
}

// ============================================================================
// Top-level f64 convenience functions
// ============================================================================

public func sqrt(x: f64) -> f64 { return rtF64Sqrt(x); }
public func cbrt(x: f64) -> f64 { return rtF64Cbrt(x); }
public func hypot(x: f64, y: f64) -> f64 { return rtF64Hypot(x, y); }
public func pow(x: f64, y: f64) -> f64 { return rtF64Pow(x, y); }
public func exp(x: f64) -> f64 { return rtF64Exp(x); }
public func exp2(x: f64) -> f64 { return rtF64Exp2(x); }
public func expm1(x: f64) -> f64 { return rtF64Expm1(x); }
public func ln(x: f64) -> f64 { return rtF64Ln(x); }
public func log(x: f64, base: f64) -> f64 { return x.log(base); }
public func log2(x: f64) -> f64 { return rtF64Log2(x); }
public func log10(x: f64) -> f64 { return rtF64Log10(x); }
public func log1p(x: f64) -> f64 { return rtF64Log1p(x); }
public func abs(x: f64) -> f64 { return x.abs(); }
public func fmod(x: f64, divisor: f64) -> f64 { return fmodBits[f64, u64](x, divisor); }
public func sin(x: f64) -> f64 { return rtF64Sin(x); }
public func cos(x: f64) -> f64 { return rtF64Cos(x); }
public func tan(x: f64) -> f64 { return rtF64Tan(x); }
public func asin(x: f64) -> f64 { return rtF64Asin(x); }
public func acos(x: f64) -> f64 { return rtF64Acos(x); }
public func atan(x: f64) -> f64 { return rtF64Atan(x); }
public func atan2(y: f64, x: f64) -> f64 { return rtF64Atan2(y, x); }
public func sinh(x: f64) -> f64 { return rtF64Sinh(x); }
public func cosh(x: f64) -> f64 { return rtF64Cosh(x); }
public func tanh(x: f64) -> f64 { return rtF64Tanh(x); }
public func asinh(x: f64) -> f64 { return rtF64Asinh(x); }
public func acosh(x: f64) -> f64 { return rtF64Acosh(x); }
public func atanh(x: f64) -> f64 { return rtF64Atanh(x); }
public func floor(x: f64) -> f64 { return rtF64Floor(x); }
public func ceil(x: f64) -> f64 { return rtF64Ceil(x); }
public func round(x: f64) -> f64 { return rtF64Round(x); }
public func roundEven(x: f64) -> f64 { return rtF64RoundEven(x); }
public func trunc(x: f64) -> f64 { return rtF64Trunc(x); }
public func fract(x: f64) -> f64 { return x - rtF64Trunc(x); }
public func fma(a: f64, b: f64, c: f64) -> f64 { return rtF64Fma(a, b, c); }
public func copysign(mag: f64, sgn: f64) -> f64 { return rtF64Copysign(mag, sgn); }
public func nextafter(x: f64, y: f64) -> f64 { return rtF64Nextafter(x, y); }
public func remainder(x: f64, y: f64) -> f64 { return rtF64Remainder(x, y); }
public func erf(x: f64) -> f64 { return rtF64Erf(x); }
public func erfc(x: f64) -> f64 { return rtF64Erfc(x); }
public func lgamma(x: f64) -> f64 { return rtF64Lgamma(x); }
public func tgamma(x: f64) -> f64 { return rtF64Tgamma(x); }
public func sinCos(x: f64) -> tuple[f64, f64] { return (rtF64Sin(x), rtF64Cos(x)); }
public func toRadians(deg: f64) -> f64 { return deg * (PI / 180.0); }
public func toDegrees(rad: f64) -> f64 { return rad * (180.0 / PI); }

public func lerpF32(a: f32, b: f32, t: f32) -> f32 {
    if (a.isNan() || b.isNan() || t.isNan()) {
        return f32.NAN;
    }
    if ((a <= 0.0 && b >= 0.0) || (a >= 0.0 && b <= 0.0)) {
        return t * b + (cast[f32](1.0) - t) * a;
    }
    if (t == 1.0) {
        return b;
    }
    const x = a + t * (b - a);
    return if ((t > 1.0) == (b > a)) (if (b > x) b else x) else (if (b < x) b else x);
}

public func approxEqF32(a: f32, b: f32, epsilon: f32 = 1e-6) -> bool {
    if (a.isNan() || b.isNan() || epsilon.isNan() || epsilon < 0.0) {
        return false;
    }
    if (a == b) {
        return true;
    }
    return (a - b).abs() <= epsilon;
}

public func lerp(a: f64, b: f64, t: f64) -> f64 {
    if (a.isNan() || b.isNan() || t.isNan()) {
        return f64.NAN;
    }
    if ((a <= 0.0 && b >= 0.0) || (a >= 0.0 && b <= 0.0)) {
        return t * b + (1.0 - t) * a;
    }
    if (t == 1.0) {
        return b;
    }
    const x = a + t * (b - a);
    return if ((t > 1.0) == (b > a)) (if (b > x) b else x) else (if (b < x) b else x);
}

public func approxEq(a: f64, b: f64, epsilon: f64 = 1e-9) -> bool {
    if (a.isNan() || b.isNan() || epsilon.isNan() || epsilon < 0.0) {
        return false;
    }
    if (a == b) {
        return true;
    }
    return (a - b).abs() <= epsilon;
}

// ============================================================================
// Integer math utilities
// ============================================================================

public func gcd(a: u64, b: u64) -> u64 {
    var x = a;
    var y = b;
    while (y != 0) {
        const r = x % y;
        x = y;
        y = r;
    }
    return x;
}

// Returns u64 so gcdI64(i64.MIN, 0) accurately represents 2^63 without signed overflow.
public func gcdI64(a: i64, b: i64) -> u64 {
    const ua: u64 = if (a < 0) (0 - cast[u64](a)) else cast[u64](a);
    const ub: u64 = if (b < 0) (0 - cast[u64](b)) else cast[u64](b);
    return gcd(ua, ub);
}

public func lcm(a: u64, b: u64) -> u64 {
    if (a == 0 || b == 0) {
        return 0;
    }
    return (a / gcd(a, b)) * b;
}

public func checkedLcm(a: u64, b: u64) -> optional[u64] {
    if (a == 0 || b == 0) {
        return optional[u64](0);
    }
    return (a / gcd(a, b)).checkedMul(b);
}

public func isqrt(n: u64) -> u64 {
    if (n < 2) {
        return n;
    }
    var x: u64 = cast[u64](1) << ((64 - n.leadingZeros() + 1) / 2);
    while (true) {
        const y = (x + n / x) / 2;
        if (y >= x) {
            return x;
        }
        x = y;
    }
}

public func checkedIlog2(n: u64) -> optional[u32] {
    if (n == 0) {
        return optional[u32]();
    }
    return optional[u32](63 - n.leadingZeros());
}

public func ilog2(n: u64) -> u32 {
    if (n == 0) {
        return 0;
    }
    return 63 - n.leadingZeros();
}

private comptime const Pow10Table: array[u64, 20] = [
    1,
    10,
    100,
    1000,
    10000,
    100000,
    1000000,
    10000000,
    100000000,
    1000000000,
    10000000000,
    100000000000,
    1000000000000,
    10000000000000,
    100000000000000,
    1000000000000000,
    10000000000000000,
    100000000000000000,
    1000000000000000000,
    10000000000000000000,
];

public func checkedIlog10(n: u64) -> optional[u32] {
    if (n == 0) {
        return optional[u32]();
    }
    if (n < 10) {
        return optional[u32](0);
    }
    const t = ((64 - n.leadingZeros()) * 1233) >> 12;
    return optional[u32](if (n >= Pow10Table[cast[usize](t)]) t else (t - 1));
}

public func ilog10(n: u64) -> u32 {
    if (n < 10) {
        return 0;
    }
    const t = ((64 - n.leadingZeros()) * 1233) >> 12;
    return if (n >= Pow10Table[cast[usize](t)]) t else (t - 1);
}

public func checkedPow(base: i64, exp: u32) -> optional[i64] {
    var result: i64 = 1;
    var b = base;
    var e = exp;
    while (e > 0) {
        if ((e & 1) != 0) {
            const next = result.checkedMul(b);
            if (!next.hasValue()) { return optional[i64](); }
            result = next.value();
        }
        e = e >> 1;
        if (e > 0) {
            const sq = b.checkedMul(b);
            if (!sq.hasValue()) { return optional[i64](); }
            b = sq.value();
        }
    }
    return optional[i64](result);
}

public func ipow(base: i64, exp: u32) -> i64 {
    var result: i64 = 1;
    var b = base;
    var e = exp;
    while (e > 0) {
        if ((e & 1) != 0) {
            result = result * b;
        }
        e = e >> 1;
        if (e > 0) {
            b = b * b;
        }
    }
    return result;
}

public func checkedUPow(base: u64, exp: u32) -> optional[u64] {
    var result: u64 = 1;
    var b = base;
    var e = exp;
    while (e > 0) {
        if ((e & 1) != 0) {
            const next = result.checkedMul(b);
            if (!next.hasValue()) { return optional[u64](); }
            result = next.value();
        }
        e = e >> 1;
        if (e > 0) {
            const sq = b.checkedMul(b);
            if (!sq.hasValue()) { return optional[u64](); }
            b = sq.value();
        }
    }
    return optional[u64](result);
}

public func upow(base: u64, exp: u32) -> u64 {
    var result: u64 = 1;
    var b = base;
    var e = exp;
    while (e > 0) {
        if ((e & 1) != 0) {
            result = result * b;
        }
        e = e >> 1;
        if (e > 0) {
            b = b * b;
        }
    }
    return result;
}

public func divEuclid(a: i64, b: i64) -> i64 {
    return a.divEuclid(b);
}

public func remEuclid(a: i64, b: i64) -> i64 {
    return a.remEuclid(b);
}

public func divCeil(a: u64, b: u64) -> u64 {
    if (b == 0) {
        return a / b;
    }
    if (a == 0) {
        return 0;
    }
    return (a - 1) / b + 1;
}
