// std.rand — Rng interface, Xoshiro256**, true 128-bit Pcg64, fail-closed OS CSPRNG (OsRng), unbiased ranges, floats, and shuffling.

from std.core import Error, Result;
from std.core.util import splitMix64Mix;
from std.atomic import Atomic, MemoryOrder;
from std.debug import panic;

#[abi("C"), linkImport("__ink_rand_os_bytes")]
private func rtRandOsBytes(buf: *u8, len: usize) -> bool;

#[abi("C"), linkImport("__ink_time_monotonic_ns")]
private func rtTimeMonotonicNs() -> u64;

public struct RandError : Error {
    private var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string {
        return self.msg;
    }

    public func code(&const self) -> i32 {
        return 1;
    }
}

private const entropyFallbackCounter: Atomic[u64] = Atomic[u64](1);

private func fallbackEntropyU64() -> u64 {
    const seq = entropyFallbackCounter.fetchAdd(1, MemoryOrder.Relaxed);
    return splitMix64Mix(rtTimeMonotonicNs() ^ seq.wrappingMul(0x9E3779B97F4A7C15));
}

private func leBytesToU64(bytes: slice[u8], offset: usize) -> u64 {
    var w: u64 = 0;
    for (var k: usize = 0; k < 8; k += 1) {
        w = w | (cast[u64](bytes.getUnchecked(offset + k)) << cast[u32](k * 8));
    }
    return w;
}

#[inline("always")]
private func mulU64Wide(a: u64, b: u64) -> tuple[u64, u64] {
    const aLo = a & 0xFFFFFFFF;
    const aHi = a >> 32;
    const bLo = b & 0xFFFFFFFF;
    const bHi = b >> 32;
    const p0 = aLo * bLo;
    const p1 = aLo * bHi;
    const p2 = aHi * bLo;
    const p3 = aHi * bHi;
    const mid = (p0 >> 32) + (p1 & 0xFFFFFFFF) + (p2 & 0xFFFFFFFF);
    const lo = (p0 & 0xFFFFFFFF) | (mid << 32);
    const hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    return (hi, lo);
}

#[inline("always")]
private func addU128(aHi: u64, aLo: u64, bHi: u64, bLo: u64) -> tuple[u64, u64] {
    const lo = aLo.wrappingAdd(bLo);
    const carry: u64 = if (lo < aLo) 1 else 0;
    const hi = aHi.wrappingAdd(bHi).wrappingAdd(carry);
    return (hi, lo);
}

#[inline("always")]
private func mulU128(aHi: u64, aLo: u64, bHi: u64, bLo: u64) -> tuple[u64, u64] {
    const (pHi, pLo) = mulU64Wide(aLo, bLo);
    const hi = pHi.wrappingAdd(aHi.wrappingMul(bLo)).wrappingAdd(aLo.wrappingMul(bHi));
    return (hi, pLo);
}

// ============================================================================
// Rng interface
// ============================================================================

public interface Rng {
    func nextU64(&self) -> u64;
    func fillBytes(&self, dst: mut_slice[u8]) -> void;
}

template[R: type]
private func defaultFillBytes(rng: &R, dst: mut_slice[u8]) -> void {
    const n = dst.len();
    var i: usize = 0;
    while (i + 8 <= n) {
        var v = rng.nextU64();
        dst.getUnchecked(i) = cast[u8](v & 0xFF);
        dst.getUnchecked(i + 1) = cast[u8]((v >> 8) & 0xFF);
        dst.getUnchecked(i + 2) = cast[u8]((v >> 16) & 0xFF);
        dst.getUnchecked(i + 3) = cast[u8]((v >> 24) & 0xFF);
        dst.getUnchecked(i + 4) = cast[u8]((v >> 32) & 0xFF);
        dst.getUnchecked(i + 5) = cast[u8]((v >> 40) & 0xFF);
        dst.getUnchecked(i + 6) = cast[u8]((v >> 48) & 0xFF);
        dst.getUnchecked(i + 7) = cast[u8]((v >> 56) & 0xFF);
        i += 8;
    }
    if (i < n) {
        var v = rng.nextU64();
        while (i < n) {
            dst.getUnchecked(i) = cast[u8](v & 0xFF);
            v = v >> 8;
            i += 1;
        }
    }
}

// ============================================================================
// Xoshiro256** — Fast, high-quality 256-bit PRNG (non-cryptographic)
// ============================================================================

public struct Xoshiro256 : Rng {
    private var s: array[u64, 4];

    public func __construct__(&self, seed: u64) -> void {
        var sm = seed;
        const s0 = splitMix64Mix(sm);
        sm = sm.wrappingAdd(0x9E3779B97F4A7C15);
        const s1 = splitMix64Mix(sm);
        sm = sm.wrappingAdd(0x9E3779B97F4A7C15);
        const s2 = splitMix64Mix(sm);
        sm = sm.wrappingAdd(0x9E3779B97F4A7C15);
        const s3 = splitMix64Mix(sm);
        self.s = [s0, s1, s2, s3];
    }

    public static func fromSeed(seed: u64) -> Self {
        return Self(seed);
    }

    public static func fromEntropy() -> Self {
        var raw: array[u8, 32] = [0; 32];
        const dst: mut_slice[u8] = raw;
        if (rtRandOsBytes(dst.asMutPtr(), 32)) {
            const view: slice[u8] = raw;
            var out = Self(0);
            for (var i: usize = 0; i < 4; i += 1) {
                out.s[i] = leBytesToU64(view, i * 8);
            }
            if ((out.s[0] | out.s[1] | out.s[2] | out.s[3]) != 0) {
                return out;
            }
        }
        return Self(fallbackEntropyU64());
    }

    #[inline("always")]
    public func nextU64(&self) -> u64 {
        const result = (self.s[1].wrappingMul(5)).rotateLeft(7).wrappingMul(9);
        const t = self.s[1] << 17;
        self.s[2] = self.s[2] ^ self.s[0];
        self.s[3] = self.s[3] ^ self.s[1];
        self.s[1] = self.s[1] ^ self.s[2];
        self.s[0] = self.s[0] ^ self.s[3];
        self.s[2] = self.s[2] ^ t;
        self.s[3] = self.s[3].rotateLeft(45);
        return result;
    }

    public func fillBytes(&self, dst: mut_slice[u8]) -> void {
        defaultFillBytes(self, dst);
    }
}

// ============================================================================
// Pcg64 — True 128-bit state PCG-XSL-RR-128/64 (2^128 period)
// ============================================================================

private comptime const PcgMulHi: u64 = 0x2360ED051FC65DA4;
private comptime const PcgMulLo: u64 = 0x4385DF649FCCF645;

private func pcgInit128(seedHi: u64, seedLo: u64, streamHi: u64, streamLo: u64) -> tuple[u64, u64, u64, u64] {
    const incHi = (streamHi << 1) | (streamLo >> 63);
    const incLo = (streamLo << 1) | 1;
    // Step 1 from state = 0 gives inc.
    const (s1Hi, s1Lo) = addU128(incHi, incLo, seedHi, seedLo);
    // Step 2: state = state * mul + inc.
    const (mHi, mLo) = mulU128(s1Hi, s1Lo, PcgMulHi, PcgMulLo);
    const (s2Hi, s2Lo) = addU128(mHi, mLo, incHi, incLo);
    return (s2Hi, s2Lo, incHi, incLo);
}

public struct Pcg64 : Rng {
    private var stateHi: u64;
    private var stateLo: u64;
    private var incHi: u64;
    private var incLo: u64;

    public func __construct__(&self, seed: u64, stream: u64 = 1) -> void {
        const (sHi, sLo, iHi, iLo) = pcgInit128(0, seed, 0, stream);
        self.stateHi = sHi;
        self.stateLo = sLo;
        self.incHi = iHi;
        self.incLo = iLo;
    }

    private func __construct__(&self, seedHi: u64, seedLo: u64, streamHi: u64, streamLo: u64) -> void {
        const (sHi, sLo, iHi, iLo) = pcgInit128(seedHi, seedLo, streamHi, streamLo);
        self.stateHi = sHi;
        self.stateLo = sLo;
        self.incHi = iHi;
        self.incLo = iLo;
    }

    public static func fromSeed(seed: u64, stream: u64 = 1) -> Self {
        return Self(seed, stream);
    }

    public static func fromSeed128(seedHi: u64, seedLo: u64, streamHi: u64 = 0, streamLo: u64 = 1) -> Self {
        return Self(seedHi, seedLo, streamHi, streamLo);
    }

    public static func fromEntropy() -> Self {
        var raw: array[u8, 32] = [0; 32];
        const dst: mut_slice[u8] = raw;
        if (rtRandOsBytes(dst.asMutPtr(), 32)) {
            const view: slice[u8] = raw;
            return Self.fromSeed128(leBytesToU64(view, 0), leBytesToU64(view, 8), leBytesToU64(view, 16), leBytesToU64(view, 24));
        }
        return Self.fromSeed128(fallbackEntropyU64(), fallbackEntropyU64(), fallbackEntropyU64(), fallbackEntropyU64());
    }

    private func step(&self) -> void {
        const (mHi, mLo) = mulU128(self.stateHi, self.stateLo, PcgMulHi, PcgMulLo);
        const (nHi, nLo) = addU128(mHi, mLo, self.incHi, self.incLo);
        self.stateHi = nHi;
        self.stateLo = nLo;
    }

    #[inline("always")]
    public func nextU64(&self) -> u64 {
        self.step();
        const xored = self.stateHi ^ self.stateLo;
        const rot = cast[u32](self.stateHi >> 58);
        return xored.rotateRight(rot);
    }

    public func fillBytes(&self, dst: mut_slice[u8]) -> void {
        defaultFillBytes(self, dst);
    }
}

// ============================================================================
// OsRng — Fail-closed cryptographically secure OS entropy source
// ============================================================================

public struct OsRng : Rng {
    public func __construct__(&self) -> void {}

    public func tryFillBytes(&const self, dst: mut_slice[u8]) -> Result[tuple[], RandError] {
        if (dst.len() == 0) {
            return Result[tuple[], RandError].ok(());
        }
        if (!rtRandOsBytes(dst.asMutPtr(), dst.len())) {
            return Result[tuple[], RandError].err(RandError("OS cryptographic RNG failed"));
        }
        return Result[tuple[], RandError].ok(());
    }

    // Fail-closed: panics on OS CSPRNG failure rather than silently falling back to a non-cryptographic PRNG.
    public func fillBytes(&self, dst: mut_slice[u8]) -> void {
        if (dst.len() > 0 && !rtRandOsBytes(dst.asMutPtr(), dst.len())) {
            panic("OS cryptographic RNG failed");
        }
    }

    #[inline("always")]
    public func nextU64(&self) -> u64 {
        var buf: array[u8, 8] = [0; 8];
        const dst: mut_slice[u8] = buf;
        self.fillBytes(dst);
        const view: slice[u8] = buf;
        return leBytesToU64(view, 0);
    }
}

public func fillOsBytes(dst: mut_slice[u8]) -> Result[tuple[], RandError] {
    const os = OsRng();
    return os.tryFillBytes(dst);
}

// ============================================================================
// Distribution & slice helpers on any Rng (static dispatch via generic R)
// ============================================================================

template[R: type]
#[inline("always")]
public func nextU32(rng: &R) -> u32 {
    return cast[u32](rng.nextU64() >> 32);
}

template[R: type]
#[inline("always")]
public func nextBool(rng: &R) -> bool {
    return (rng.nextU64() >> 63) != 0;
}

// Uniform f64 in [0.0, 1.0) using top 53 bits of precision.
template[R: type]
#[inline("always")]
public func nextF64(rng: &R) -> f64 {
    const bits = rng.nextU64() >> 11;
    return cast[f64](bits) * (1.0 / 9007199254740992.0);
}

// Uniform f32 in [0.0, 1.0) using top 24 bits of precision.
template[R: type]
#[inline("always")]
public func nextF32(rng: &R) -> f32 {
    const bits = cast[u32](rng.nextU64() >> 40);
    return cast[f32](bits) * (1.0 / 16777216.0);
}

// Unbiased uniform integer in [low, high) using Lemire's nearly-divisionless algorithm.
template[R: type]
#[inline("always")]
public func rangeU64(rng: &R, low: u64, high: u64) -> u64 {
    if (high <= low) {
        return low;
    }
    const span = high - low;
    if (span == 1) {
        return low;
    }
    if ((span & (span - 1)) == 0) {
        const shift = span.leadingZeros() + 1;
        return low + (rng.nextU64() >> shift);
    }
    const (hi0, lo0) = mulU64Wide(rng.nextU64(), span);
    var m = hi0;
    var l = lo0;
    if (l < span) {
        const threshold = (cast[u64](0).wrappingSub(span)) % span;
        while (l < threshold) {
            const (hi1, lo1) = mulU64Wide(rng.nextU64(), span);
            m = hi1;
            l = lo1;
        }
    }
    return low + m;
}

template[R: type]
#[inline("always")]
public func rangeI64(rng: &R, low: i64, high: i64) -> i64 {
    if (high <= low) {
        return low;
    }
    const span = cast[u64](high).wrappingSub(cast[u64](low));
    const offset = rangeU64[R](rng, 0, span);
    return cast[i64](cast[u64](low).wrappingAdd(offset));
}

template[R: type]
#[inline("always")]
public func rangeUsize(rng: &R, low: usize, high: usize) -> usize {
    return cast[usize](rangeU64[R](rng, cast[u64](low), cast[u64](high)));
}

template[R: type]
public func rangeF64(rng: &R, low: f64, high: f64) -> f64 {
    if (high <= low || !low.isFinite() || !high.isFinite()) {
        return low;
    }
    const diff = high - low;
    const finiteDiff = diff.isFinite();
    const halfSpan = if (finiteDiff) 0.0 else ((high * 0.5) - (low * 0.5));
    while (true) {
        const u = nextF64[R](rng);
        const step = halfSpan * u;
        const val = if (finiteDiff) (low + diff * u) else ((low + step) + step);
        if (val < high) {
            return val;
        }
    }
}

// Fisher-Yates unbiased in-place shuffle.
template[T: type, R: type = Rng] where (isMovable(T))
public func shuffle(rng: &R, s: mut_slice[T]) -> void {
    var i = s.len();
    while (i > 1) {
        i -= 1;
        const j = rangeUsize[R](rng, 0, i + 1);
        if (i != j) {
            swap(s.getUnchecked(i), s.getUnchecked(j));
        }
    }
}

template[T: type, R: type = Rng]
public func choose(rng: &R, s: slice[T]) -> *const T {
    if (s.len() == 0) {
        return nullptr;
    }
    const idx = rangeUsize[R](rng, 0, s.len());
    return &s.getUnchecked(idx);
}
