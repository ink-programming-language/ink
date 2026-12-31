// std.rand — Rng interface, Xoshiro256**, Pcg64, OS CSPRNG (OsRng), unbiased ranges, floats, and shuffling.

from std.core import Result;
from std.io import IoError, IoErrorKind;

#[abi("C"), linkImport("__ink_rand_os_bytes")]
private func rtRandOsBytes(buf: *u8, len: usize) -> bool;

#[abi("C"), linkImport("__ink_rand_seed_u64")]
private func rtRandSeedU64() -> u64;

// ============================================================================
// Rng interface
// ============================================================================

public interface Rng {
    func nextU64(&self) -> u64;
    func fillBytes(&self, dst: mut_slice[u8]) -> void;
}

private func splitMix64Next(state: &u64) -> u64 {
    state = state.wrappingAdd(0x9E3779B97F4A7C15);
    var z = state;
    z = (z ^ (z >> 30)).wrappingMul(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)).wrappingMul(0x94D049BB133111EB);
    return z ^ (z >> 31);
}

private func defaultFillBytes(rng: &Rng, dst: mut_slice[u8]) -> void {
    const n = dst.len();
    var i: usize = 0;
    while (i + 8 <= n) {
        var v = rng.nextU64();
        for (var k: usize = 0; k < 8; k += 1) {
            dst[i + k] = cast[u8](v & 0xFF);
            v = v >> 8;
        }
        i += 8;
    }
    if (i < n) {
        var v = rng.nextU64();
        while (i < n) {
            dst[i] = cast[u8](v & 0xFF);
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
        self.s = [
            splitMix64Next(sm),
            splitMix64Next(sm),
            splitMix64Next(sm),
            splitMix64Next(sm),
        ];
    }

    public static func fromSeed(seed: u64) -> Self {
        return Self(seed);
    }

    public static func fromEntropy() -> Self {
        var raw: array[u8, 32] = [0; 32];
        const dst: mut_slice[u8] = raw;
        if (rtRandOsBytes(dst.asMutPtr(), 32)) {
            var out = Self(0);
            for (var i: usize = 0; i < 4; i += 1) {
                var w: u64 = 0;
                for (var k: usize = 0; k < 8; k += 1) {
                    w = w | (cast[u64](raw[i * 8 + k]) << cast[u32](k * 8));
                }
                out.s[i] = w;
            }
            if ((out.s[0] | out.s[1] | out.s[2] | out.s[3]) != 0) {
                return out;
            }
        }
        return Self(rtRandSeedU64());
    }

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
// Pcg64 — Permuted Congruential Generator (64-bit output via two PCG32 steps)
// ============================================================================

public struct Pcg64 : Rng {
    private var state: u64;
    private var inc: u64;

    public func __construct__(&self, seed: u64, stream: u64 = 1) -> void {
        const inc = (stream << 1) | 1;
        var s: u64 = 0;
        s = s.wrappingMul(6364136223846793005).wrappingAdd(inc);
        s = s.wrappingAdd(seed);
        s = s.wrappingMul(6364136223846793005).wrappingAdd(inc);
        self.state = s;
        self.inc = inc;
    }

    public static func fromSeed(seed: u64, stream: u64 = 1) -> Self {
        return Self(seed, stream);
    }

    public static func fromEntropy() -> Self {
        return Self(rtRandSeedU64(), rtRandSeedU64());
    }

    private func nextU32Internal(&self) -> u32 {
        const old = self.state;
        self.state = old.wrappingMul(6364136223846793005).wrappingAdd(self.inc);
        const xorshifted = cast[u32](((old >> 18) ^ old) >> 27);
        const rot = cast[u32](old >> 59);
        return xorshifted.rotateRight(rot);
    }

    public func nextU64(&self) -> u64 {
        const hi = cast[u64](self.nextU32Internal());
        const lo = cast[u64](self.nextU32Internal());
        return (hi << 32) | lo;
    }

    public func fillBytes(&self, dst: mut_slice[u8]) -> void {
        defaultFillBytes(self, dst);
    }
}

// ============================================================================
// OsRng — Cryptographically secure OS entropy source
// ============================================================================

public struct OsRng : Rng {
    public func __construct__(&self) -> void {}

    public func tryFillBytes(&const self, dst: mut_slice[u8]) -> Result[tuple[], IoError] {
        if (dst.len() == 0) {
            return Result[tuple[], IoError].ok(());
        }
        if (!rtRandOsBytes(dst.asMutPtr(), dst.len())) {
            return Result[tuple[], IoError].err(IoError(IoErrorKind.Other, "OS cryptographic RNG failed"));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func fillBytes(&self, dst: mut_slice[u8]) -> void {
        if (dst.len() > 0 && !rtRandOsBytes(dst.asMutPtr(), dst.len())) {
            var fallback = Xoshiro256.fromSeed(rtRandSeedU64());
            fallback.fillBytes(dst);
        }
    }

    public func nextU64(&self) -> u64 {
        var buf: array[u8, 8] = [0; 8];
        const dst: mut_slice[u8] = buf;
        self.fillBytes(dst);
        var out: u64 = 0;
        for (var i: usize = 0; i < 8; i += 1) {
            out = out | (cast[u64](buf[i]) << cast[u32](i * 8));
        }
        return out;
    }
}

public func fillOsBytes(dst: mut_slice[u8]) -> Result[tuple[], IoError] {
    const os = OsRng();
    return os.tryFillBytes(dst);
}

// ============================================================================
// Distribution & slice helpers on any Rng
// ============================================================================

public func nextU32(rng: &Rng) -> u32 {
    return cast[u32](rng.nextU64() >> 32);
}

public func nextBool(rng: &Rng) -> bool {
    return (rng.nextU64() & 1) != 0;
}

// Uniform f64 in [0.0, 1.0) using top 53 bits of precision.
public func nextF64(rng: &Rng) -> f64 {
    const bits = rng.nextU64() >> 11;
    return cast[f64](bits) * (1.0 / 9007199254740992.0);
}

// Uniform f32 in [0.0, 1.0) using top 24 bits of precision.
public func nextF32(rng: &Rng) -> f32 {
    const bits = cast[u32](rng.nextU64() >> 40);
    return cast[f32](bits) * (1.0 / 16777216.0);
}

// Unbiased uniform integer in [low, high) using Lemire/rejection sampling.
public func rangeU64(rng: &Rng, low: u64, high: u64) -> u64 {
    if (high <= low) {
        return low;
    }
    const span = high - low;
    if ((span & (span - 1)) == 0) {
        return low + (rng.nextU64() & (span - 1));
    }
    const threshold = (0 - span) % span;
    while (true) {
        const r = rng.nextU64();
        if (r >= threshold) {
            return low + (r % span);
        }
    }
}

public func rangeI64(rng: &Rng, low: i64, high: i64) -> i64 {
    if (high <= low) {
        return low;
    }
    const span = cast[u64](high) - cast[u64](low);
    const offset = rangeU64(rng, 0, span);
    return cast[i64](cast[u64](low) + offset);
}

public func rangeUsize(rng: &Rng, low: usize, high: usize) -> usize {
    return cast[usize](rangeU64(rng, cast[u64](low), cast[u64](high)));
}

public func rangeF64(rng: &Rng, low: f64, high: f64) -> f64 {
    return low + (high - low) * nextF64(rng);
}

// Fisher-Yates unbiased in-place shuffle.
template[T: type] where (isMovable(T))
public func shuffle(rng: &Rng, s: mut_slice[T]) -> void {
    var i = s.len();
    while (i > 1) {
        i -= 1;
        const j = rangeUsize(rng, 0, i + 1);
        if (i != j) {
            swap(s.getUnchecked(i), s.getUnchecked(j));
        }
    }
}

template[T: type]
public func choose(rng: &Rng, s: slice[T]) -> *const T {
    if (s.len() == 0) {
        return nullptr;
    }
    const idx = rangeUsize(rng, 0, s.len());
    return &s.getUnchecked(idx);
}
