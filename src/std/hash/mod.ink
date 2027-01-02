// std.hash — Keyed SipHash-1-3 & SipHash-2-4, FNV-1a, FastHasher, BuildHasher/RandomState, SHA-256, and generic Hashable dispatch.

from std.core import Hasher, Hashable, Result, fromUtf8Unchecked, isComptime;
from std.core.util import hexDigit, splitMix64Mix;
from std.atomic import Atomic, MemoryOrder;

#[abi("C"), linkImport("__ink_rand_os_bytes")]
private func rtRandOsBytes(buf: *u8, len: usize) -> bool;

#[abi("C"), linkImport("__ink_time_monotonic_ns")]
private func rtTimeMonotonicNs() -> u64;

private const processSeedState0: Atomic[u64] = Atomic[u64](0);
private const processSeedState1: Atomic[u64] = Atomic[u64](0);
private const hashFallbackCounter: Atomic[u64] = Atomic[u64](1);

private func initProcessKeyHalf(slot: &const Atomic[u64], salt: u64) -> u64 {
    const existing = slot.load(MemoryOrder.Acquire);
    if (existing != 0) {
        return existing;
    }
    var raw: array[u8, 8] = [0; 8];
    const dst: mut_slice[u8] = raw;
    var candidate: u64 = 0;
    if (rtRandOsBytes(dst.asMutPtr(), 8)) {
        for (var i: usize = 0; i < 8; i += 1) {
            candidate |= cast[u64](raw[i]) << cast[u32](i * 8);
        }
    } else {
        const seq = hashFallbackCounter.fetchAdd(1, MemoryOrder.Relaxed);
        candidate = splitMix64Mix(rtTimeMonotonicNs() ^ salt ^ seq.wrappingMul(0x9E3779B97F4A7C15));
    }
    if (candidate == 0) {
        candidate = salt;
    }
    const (ok, observed) = slot.compareExchangeObserved(0, candidate, MemoryOrder.AcqRel, MemoryOrder.Acquire);
    return if (ok) candidate else observed;
}

public func defaultSeed() -> u64 {
    if (isComptime()) {
        return 0x243F6A8885A308D3;
    }
    return initProcessKeyHalf(processSeedState0, 0x243F6A8885A308D3);
}

public func processHashKeys() -> tuple[u64, u64] {
    if (isComptime()) {
        return (0x243F6A8885A308D3, 0xA0761D6478BD642F);
    }
    const k0 = initProcessKeyHalf(processSeedState0, 0x243F6A8885A308D3);
    const k1 = initProcessKeyHalf(processSeedState1, 0xA0761D6478BD642F);
    return (k0, k1);
}

public func mixHash64(v: u64) -> u64 {
    return splitMix64Mix(v);
}

public func combineHash(seed: u64, value: u64) -> u64 {
    return mixHash64(seed ^ (value.wrappingAdd(0x9E3779B97F4A7C15).wrappingAdd(seed << 6).wrappingAdd(seed >> 2)));
}

public func randomHashKeys() -> tuple[u64, u64] {
    if (isComptime()) {
        return (0x736F6D6570736575, 0x646F72616E646F6D);
    }
    var raw: array[u8, 16] = [0; 16];
    const dst: mut_slice[u8] = raw;
    if (rtRandOsBytes(dst.asMutPtr(), 16)) {
        const view: slice[u8] = raw;
        return (loadLeU64(view, 0), loadLeU64(view, 8));
    }
    const seq = hashFallbackCounter.fetchAdd(1, MemoryOrder.Relaxed);
    const p0 = initProcessKeyHalf(processSeedState0, 0x243F6A8885A308D3);
    const p1 = initProcessKeyHalf(processSeedState1, 0xA0761D6478BD642F);
    var h0 = SipHasher.withKeys(p0, p1);
    h0.writeU64(seq);
    h0.writeU64(0x243F6A8885A308D3);
    const k0 = h0.finish();
    var h1 = SipHasher.withKeys(p1, p0);
    h1.writeU64(seq);
    h1.writeU64(0xA0761D6478BD642F);
    const k1 = h1.finish();
    return (k0, k1);
}

#[inline("always")]
private func loadLeU64(bytes: slice[u8], offset: usize) -> u64 {
    return cast[u64](bytes[offset])
        | (cast[u64](bytes[offset + 1]) << 8)
        | (cast[u64](bytes[offset + 2]) << 16)
        | (cast[u64](bytes[offset + 3]) << 24)
        | (cast[u64](bytes[offset + 4]) << 32)
        | (cast[u64](bytes[offset + 5]) << 40)
        | (cast[u64](bytes[offset + 6]) << 48)
        | (cast[u64](bytes[offset + 7]) << 56);
}

// Fast keyed 64-bit non-cryptographic streaming hash function (associative across chunk splits, length-mixed).
public struct FastHasher : Hasher {
    private var state: u64;
    private var k1: u64;
    private var tail: u64;
    private var tailLen: usize;
    private var totalLen: u64;

    public func __construct__(&self) -> void {
        self.state = 0x517CC1B727220A95 ^ 0x0706050403020100;
        self.k1 = 0x0F0E0D0C0B0A0908;
        self.tail = 0;
        self.tailLen = 0;
        self.totalLen = 0;
    }

    public static func withKeys(k0: u64, k1: u64) -> Self {
        var h = Self();
        h.state = k0 ^ 0x517CC1B727220A95;
        h.k1 = k1;
        return h;
    }

    public static func random() -> Self {
        const (k0, k1) = randomHashKeys();
        return Self.withKeys(k0, k1);
    }

    #[inline("always")]
    private func absorbWord(&self, word: u64) -> void {
        self.state = (self.state.rotateLeft(5) ^ word).wrappingMul(0x517CC1B727220A95);
    }

    #[inline("always")]
    public func writeU64(&self, value: u64) -> void {
        if (self.tailLen == 0) {
            self.totalLen = self.totalLen.wrappingAdd(8);
            self.absorbWord(value);
            return;
        }
        const shift: u32 = cast[u32](self.tailLen * 8);
        const lowPart = self.tail | (value << shift);
        self.absorbWord(lowPart);
        self.tail = value >> (64 - shift);
        self.totalLen = self.totalLen.wrappingAdd(8);
    }

    #[inline("always")]
    public func write(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        self.totalLen = self.totalLen.wrappingAdd(cast[u64](n));
        var i: usize = 0;
        if (self.tailLen > 0) {
            while (i < n && self.tailLen < 8) {
                self.tail |= cast[u64](bytes[i]) << cast[u32](self.tailLen * 8);
                self.tailLen += 1;
                i += 1;
            }
            if (self.tailLen == 8) {
                self.absorbWord(self.tail);
                self.tail = 0;
                self.tailLen = 0;
            }
        }
        while (i + 8 <= n) {
            self.absorbWord(loadLeU64(bytes, i));
            i += 8;
        }
        while (i < n) {
            self.tail |= cast[u64](bytes[i]) << cast[u32](self.tailLen * 8);
            self.tailLen += 1;
            i += 1;
        }
    }

    #[inline("always")]
    public func finish(&const self) -> u64 {
        var h = self.state;
        if (self.tailLen > 0) {
            h = (h.rotateLeft(5) ^ self.tail).wrappingMul(0x517CC1B727220A95);
        }
        h = (h.rotateLeft(5) ^ self.totalLen).wrappingMul(0x517CC1B727220A95);
        var x = h ^ self.k1;
        x = (x ^ (x >> 30)).wrappingMul(0xBF58476D1CE4E5B9);
        x = (x ^ (x >> 27)).wrappingMul(0x94D049BB133111EB);
        return x ^ (x >> 31);
    }
}

// Standard deterministic 64-bit FNV-1a hasher.
public struct FnvHasher : Hasher {
    private var state: u64;

    public func __construct__(&self, seed: u64 = 0xCBF29CE484222325) -> void {
        self.state = seed;
    }

    public func write(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        var h = self.state;
        for (var i: usize = 0; i < n; i += 1) {
            h = (h ^ cast[u64](bytes[i])).wrappingMul(0x100000001B3);
        }
        self.state = h;
    }

    public func writeU64(&self, value: u64) -> void {
        var x = value;
        var h = self.state;
        for (var i: usize = 0; i < 8; i += 1) {
            h = (h ^ (x & 0xFF)).wrappingMul(0x100000001B3);
            x = x >> 8;
        }
        self.state = h;
    }

    public func finish(&const self) -> u64 {
        return self.state;
    }
}

// SipHash-1-3 keyed DoS-resistant hash function.
public struct SipHasher : Hasher {
    private var v0: u64;
    private var v1: u64;
    private var v2: u64;
    private var v3: u64;
    private var tail: u64;
    private var tailLen: usize;
    private var totalLen: usize;

    public func __construct__(&self) -> void {
        const k0: u64 = 0x0706050403020100;
        const k1: u64 = 0x0F0E0D0C0B0A0908;
        self.v0 = 0x736F6D6570736575 ^ k0;
        self.v1 = 0x646F72616E646F6D ^ k1;
        self.v2 = 0x6C7967656E657261 ^ k0;
        self.v3 = 0x7465646279746573 ^ k1;
        self.tail = 0;
        self.tailLen = 0;
        self.totalLen = 0;
    }

    public static func random() -> Self {
        const (k0, k1) = randomHashKeys();
        return Self.withKeys(k0, k1);
    }

    public static func withKeys(k0: u64, k1: u64) -> Self {
        var h = Self();
        h.v0 = 0x736F6D6570736575 ^ k0;
        h.v1 = 0x646F72616E646F6D ^ k1;
        h.v2 = 0x6C7967656E657261 ^ k0;
        h.v3 = 0x7465646279746573 ^ k1;
        h.tail = 0;
        h.tailLen = 0;
        h.totalLen = 0;
        return h;
    }

    #[inline("always")]
    private func sipRound(&self) -> void {
        self.v0 = self.v0.wrappingAdd(self.v1);
        self.v1 = self.v1.rotateLeft(13);
        self.v1 ^= self.v0;
        self.v0 = self.v0.rotateLeft(32);
        self.v2 = self.v2.wrappingAdd(self.v3);
        self.v3 = self.v3.rotateLeft(16);
        self.v3 ^= self.v2;
        self.v0 = self.v0.wrappingAdd(self.v3);
        self.v3 = self.v3.rotateLeft(21);
        self.v3 ^= self.v0;
        self.v2 = self.v2.wrappingAdd(self.v1);
        self.v1 = self.v1.rotateLeft(17);
        self.v1 ^= self.v2;
        self.v2 = self.v2.rotateLeft(32);
    }

    #[inline("always")]
    private func compress(&self, m: u64) -> void {
        self.v3 ^= m;
        self.sipRound();
        self.v0 ^= m;
    }

    public func write(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        self.totalLen += n;
        var i: usize = 0;
        if (self.tailLen > 0) {
            while (i < n && self.tailLen < 8) {
                self.tail |= cast[u64](bytes[i]) << cast[u32](self.tailLen * 8);
                self.tailLen += 1;
                i += 1;
            }
            if (self.tailLen == 8) {
                self.compress(self.tail);
                self.tail = 0;
                self.tailLen = 0;
            }
        }
        while (i + 8 <= n) {
            self.compress(loadLeU64(bytes, i));
            i += 8;
        }
        while (i < n) {
            self.tail |= cast[u64](bytes[i]) << cast[u32](self.tailLen * 8);
            self.tailLen += 1;
            i += 1;
        }
    }

    #[inline("always")]
    public func writeU64(&self, value: u64) -> void {
        if (self.tailLen == 0) {
            self.totalLen += 8;
            self.compress(value);
            return;
        }
        const shift: u32 = cast[u32](self.tailLen * 8);
        const lowPart = self.tail | (value << shift);
        self.compress(lowPart);
        self.tail = value >> (64 - shift);
        self.totalLen += 8;
    }

    public func finish(&const self) -> u64 {
        var copy = self;
        const b: u64 = (cast[u64](copy.totalLen & 0xFF) << 56) | copy.tail;
        copy.v3 ^= b;
        copy.sipRound();
        copy.v0 ^= b;
        copy.v2 ^= 0xFF;
        copy.sipRound();
        copy.sipRound();
        copy.sipRound();
        return copy.v0 ^ copy.v1 ^ copy.v2 ^ copy.v3;
    }
}

// SipHash-2-4 full-strength keyed PRF / DoS-resistant hash function.
public struct SipHasher24 : Hasher {
    private var v0: u64;
    private var v1: u64;
    private var v2: u64;
    private var v3: u64;
    private var tail: u64;
    private var tailLen: usize;
    private var totalLen: usize;

    public func __construct__(&self) -> void {
        const k0: u64 = 0x0706050403020100;
        const k1: u64 = 0x0F0E0D0C0B0A0908;
        self.v0 = 0x736F6D6570736575 ^ k0;
        self.v1 = 0x646F72616E646F6D ^ k1;
        self.v2 = 0x6C7967656E657261 ^ k0;
        self.v3 = 0x7465646279746573 ^ k1;
        self.tail = 0;
        self.tailLen = 0;
        self.totalLen = 0;
    }

    public static func random() -> Self {
        const (k0, k1) = randomHashKeys();
        return Self.withKeys(k0, k1);
    }

    public static func withKeys(k0: u64, k1: u64) -> Self {
        var h = Self();
        h.v0 = 0x736F6D6570736575 ^ k0;
        h.v1 = 0x646F72616E646F6D ^ k1;
        h.v2 = 0x6C7967656E657261 ^ k0;
        h.v3 = 0x7465646279746573 ^ k1;
        h.tail = 0;
        h.tailLen = 0;
        h.totalLen = 0;
        return h;
    }

    #[inline("always")]
    private func sipRound(&self) -> void {
        self.v0 = self.v0.wrappingAdd(self.v1);
        self.v1 = self.v1.rotateLeft(13);
        self.v1 ^= self.v0;
        self.v0 = self.v0.rotateLeft(32);
        self.v2 = self.v2.wrappingAdd(self.v3);
        self.v3 = self.v3.rotateLeft(16);
        self.v3 ^= self.v2;
        self.v0 = self.v0.wrappingAdd(self.v3);
        self.v3 = self.v3.rotateLeft(21);
        self.v3 ^= self.v0;
        self.v2 = self.v2.wrappingAdd(self.v1);
        self.v1 = self.v1.rotateLeft(17);
        self.v1 ^= self.v2;
        self.v2 = self.v2.rotateLeft(32);
    }

    #[inline("always")]
    private func compress(&self, m: u64) -> void {
        self.v3 ^= m;
        self.sipRound();
        self.sipRound();
        self.v0 ^= m;
    }

    public func write(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        self.totalLen += n;
        var i: usize = 0;
        if (self.tailLen > 0) {
            while (i < n && self.tailLen < 8) {
                self.tail |= cast[u64](bytes[i]) << cast[u32](self.tailLen * 8);
                self.tailLen += 1;
                i += 1;
            }
            if (self.tailLen == 8) {
                self.compress(self.tail);
                self.tail = 0;
                self.tailLen = 0;
            }
        }
        while (i + 8 <= n) {
            self.compress(loadLeU64(bytes, i));
            i += 8;
        }
        while (i < n) {
            self.tail |= cast[u64](bytes[i]) << cast[u32](self.tailLen * 8);
            self.tailLen += 1;
            i += 1;
        }
    }

    #[inline("always")]
    public func writeU64(&self, value: u64) -> void {
        if (self.tailLen == 0) {
            self.totalLen += 8;
            self.compress(value);
            return;
        }
        const shift: u32 = cast[u32](self.tailLen * 8);
        const lowPart = self.tail | (value << shift);
        self.compress(lowPart);
        self.tail = value >> (64 - shift);
        self.totalLen += 8;
    }

    public func finish(&const self) -> u64 {
        var copy = self;
        const b: u64 = (cast[u64](copy.totalLen & 0xFF) << 56) | copy.tail;
        copy.v3 ^= b;
        copy.sipRound();
        copy.sipRound();
        copy.v0 ^= b;
        copy.v2 ^= 0xFF;
        copy.sipRound();
        copy.sipRound();
        copy.sipRound();
        copy.sipRound();
        return copy.v0 ^ copy.v1 ^ copy.v2 ^ copy.v3;
    }
}

// ============================================================================
// RandomState & BuildHasherDefault
// ============================================================================

// Per-instance randomized SipHash-1-3 hasher builder (128-bit OS entropy keys).
public struct RandomState {
    private var k0: u64;
    private var k1: u64;

    public func __construct__(&self) -> void {
        const (a, b) = randomHashKeys();
        self.k0 = a;
        self.k1 = b;
    }

    public static func withKeys(k0: u64, k1: u64) -> Self {
        var out = Self();
        out.k0 = k0;
        out.k1 = k1;
        return out;
    }

    public func buildHasher(&const self) -> SipHasher {
        return SipHasher.withKeys(self.k0, self.k1);
    }

    public func keys(&const self) -> tuple[u64, u64] {
        return (self.k0, self.k1);
    }

    template[T: type]
    public func hashOne(&const self, value: &const T) -> u64 {
        var h = self.buildHasher();
        hashIntoWith[T, SipHasher](value, h);
        return h.finish();
    }
}

// Deterministic zero-state builder for any default-constructible Hasher type H.
template[H: type]
public struct BuildHasherDefault {
    public func __construct__(&self) -> void {}

    public func buildHasher(&const self) -> H {
        return H();
    }

    template[T: type]
    public func hashOne(&const self, value: &const T) -> u64 {
        var h = H();
        hashIntoWith[T, H](value, h);
        return h.finish();
    }
}

// ============================================================================
// SHA-256 (FIPS 180-4 cryptographic hash, comptime & runtime portable)
// ============================================================================

private comptime const Sha256K: array[u32, 64] = [
    0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1, 0x923F82A4, 0xAB1C5ED5,
    0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3, 0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174,
    0xE49B69C1, 0xEFBE4786, 0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA,
    0x983E5152, 0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147, 0x06CA6351, 0x14292967,
    0x27B70A85, 0x2E1B2138, 0x4D2C6DFC, 0x53380D13, 0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85,
    0xA2BFE8A1, 0xA81A664B, 0xC24B8B70, 0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070,
    0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5, 0x391C0CB3, 0x4ED8AA4A, 0x5B9CCA4F, 0x682E6FF3,
    0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208, 0x90BEFFFA, 0xA4506CEB, 0xBEF9A3F7, 0xC67178F2,
];

public struct Sha256 {
    private var state: array[u32, 8];
    private var buf: array[u8, 64];
    private var bufLen: usize;
    private var totalBytes: u64;

    public func __construct__(&self) -> void {
        self.state = [
            0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
            0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
        ];
        self.buf = [0; 64];
        self.bufLen = 0;
        self.totalBytes = 0;
    }

    private func compressBlock(&self, block: slice[u8]) -> void {
        var w: array[u32, 64] = [0; 64];
        for (var i: usize = 0; i < 16; i += 1) {
            const o = i * 4;
            w[i] = (cast[u32](block.getUnchecked(o)) << 24)
                | (cast[u32](block.getUnchecked(o + 1)) << 16)
                | (cast[u32](block.getUnchecked(o + 2)) << 8)
                | cast[u32](block.getUnchecked(o + 3));
        }
        for (var i: usize = 16; i < 64; i += 1) {
            const s0 = w[i - 15].rotateRight(7) ^ w[i - 15].rotateRight(18) ^ (w[i - 15] >> 3);
            const s1 = w[i - 2].rotateRight(17) ^ w[i - 2].rotateRight(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16].wrappingAdd(s0).wrappingAdd(w[i - 7]).wrappingAdd(s1);
        }
        var a = self.state[0];
        var b = self.state[1];
        var c = self.state[2];
        var d = self.state[3];
        var e = self.state[4];
        var f = self.state[5];
        var g = self.state[6];
        var h = self.state[7];
        for (var i: usize = 0; i < 64; i += 1) {
            const s1 = e.rotateRight(6) ^ e.rotateRight(11) ^ e.rotateRight(25);
            const ch = (e & f) ^ ((~e) & g);
            const temp1 = h.wrappingAdd(s1).wrappingAdd(ch).wrappingAdd(Sha256K[i]).wrappingAdd(w[i]);
            const s0 = a.rotateRight(2) ^ a.rotateRight(13) ^ a.rotateRight(22);
            const maj = (a & b) ^ (a & c) ^ (b & c);
            const temp2 = s0.wrappingAdd(maj);
            h = g;
            g = f;
            f = e;
            e = d.wrappingAdd(temp1);
            d = c;
            c = b;
            b = a;
            a = temp1.wrappingAdd(temp2);
        }
        self.state[0] = self.state[0].wrappingAdd(a);
        self.state[1] = self.state[1].wrappingAdd(b);
        self.state[2] = self.state[2].wrappingAdd(c);
        self.state[3] = self.state[3].wrappingAdd(d);
        self.state[4] = self.state[4].wrappingAdd(e);
        self.state[5] = self.state[5].wrappingAdd(f);
        self.state[6] = self.state[6].wrappingAdd(g);
        self.state[7] = self.state[7].wrappingAdd(h);
    }

    public func update(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        self.totalBytes = self.totalBytes.wrappingAdd(cast[u64](n));
        var i: usize = 0;
        if (self.bufLen > 0) {
            while (i < n && self.bufLen < 64) {
                self.buf[self.bufLen] = bytes.getUnchecked(i);
                self.bufLen += 1;
                i += 1;
            }
            if (self.bufLen == 64) {
                const view: slice[u8] = self.buf;
                self.compressBlock(view);
                self.bufLen = 0;
            }
        }
        while (i + 64 <= n) {
            self.compressBlock(bytes[i..(i + 64)]);
            i += 64;
        }
        while (i < n) {
            self.buf[self.bufLen] = bytes.getUnchecked(i);
            self.bufLen += 1;
            i += 1;
        }
    }

    public func updateStr(&self, s: &const string) -> void {
        self.update(s.bytes());
    }

    public func finalize(&const self) -> array[u8, 32] {
        var copy = self;
        const bitLen = copy.totalBytes.wrappingMul(8);
        var pad: array[u8, 1] = [0x80];
        const padSlice: slice[u8] = pad;
        copy.update(padSlice);
        while (copy.bufLen != 56) {
            copy.buf[copy.bufLen] = 0;
            copy.bufLen += 1;
            if (copy.bufLen == 64) {
                const view: slice[u8] = copy.buf;
                copy.compressBlock(view);
                copy.bufLen = 0;
            }
        }
        for (var i: usize = 0; i < 8; i += 1) {
            copy.buf[56 + i] = cast[u8]((bitLen >> cast[u32](56 - i * 8)) & 0xFF);
        }
        const finalView: slice[u8] = copy.buf;
        copy.compressBlock(finalView);
        var digest: array[u8, 32] = [0; 32];
        for (var i: usize = 0; i < 8; i += 1) {
            const word = copy.state[i];
            digest[i * 4] = cast[u8]((word >> 24) & 0xFF);
            digest[i * 4 + 1] = cast[u8]((word >> 16) & 0xFF);
            digest[i * 4 + 2] = cast[u8]((word >> 8) & 0xFF);
            digest[i * 4 + 3] = cast[u8](word & 0xFF);
        }
        return digest;
    }

    public func finalizeHex(&const self) -> string {
        const digest = self.finalize();
        var hexBuf: array[u8, 64] = [0; 64];
        for (var i: usize = 0; i < 32; i += 1) {
            const b = digest[i];
            hexBuf[i * 2] = hexDigit(b >> 4, false);
            hexBuf[i * 2 + 1] = hexDigit(b & 0x0F, false);
        }
        const view: slice[u8] = hexBuf;
        return fromUtf8Unchecked(view);
    }

    public static func digest(bytes: slice[u8]) -> array[u8, 32] {
        var h = Self();
        h.update(bytes);
        return h.finalize();
    }

    public static func digestHex(bytes: slice[u8]) -> string {
        var h = Self();
        h.update(bytes);
        return h.finalizeHex();
    }
}

public func sha256(bytes: slice[u8]) -> array[u8, 32] {
    var h = Sha256();
    h.update(bytes);
    return h.finalize();
}

public func sha256Hex(bytes: slice[u8]) -> string {
    var h = Sha256();
    h.update(bytes);
    return h.finalizeHex();
}

private comptime func isHashStorableType(T: type) -> bool {
    const info = typeInfo(T);
    const kind = info.kind;
    if (info.isComptimeOnly || kind == TypeKind.Void || kind == TypeKind.Opaque || kind == TypeKind.Interface || kind == TypeKind.Ref || kind == TypeKind.ConstRef || kind == TypeKind.MetaType || kind == TypeKind.Code) {
        return false;
    }
    return true;
}

private comptime func isOptionalType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isHashStorableType(retInfo.elemType.value())) {
                if (T == optional[retInfo.elemType.value()]) {
                    return true;
                }
            }
        }
    }
    return false;
}

private comptime func optionalElemType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isHashStorableType(retInfo.elemType.value())) {
                if (T == optional[retInfo.elemType.value()]) {
                    return retInfo.elemType.value();
                }
            }
        }
    }
    return void;
}

private comptime func isResultType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    var hasOk = false;
    var hasErr = false;
    var okT: type = void;
    var errT: type = void;
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isHashStorableType(retInfo.elemType.value())) {
                okT = retInfo.elemType.value();
                hasOk = true;
            }
        } elif (m.name == "asErrPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isHashStorableType(retInfo.elemType.value())) {
                errT = retInfo.elemType.value();
                hasErr = true;
            }
        }
    }
    return hasOk && hasErr && T == Result[okT, errT];
}

private comptime func resultOkType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                return retInfo.elemType.value();
            }
        }
    }
    return void;
}

private comptime func resultErrType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asErrPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                return retInfo.elemType.value();
            }
        }
    }
    return void;
}

private comptime func isHashableTypeImpl(T: type) -> bool {
    const info = typeInfo(T);
    const kind = info.kind;
    if (kind == TypeKind.Int || kind == TypeKind.UInt || kind == TypeKind.Float || kind == TypeKind.Bool || kind == TypeKind.Char || kind == TypeKind.String || kind == TypeKind.Enum || kind == TypeKind.Ptr || kind == TypeKind.ConstPtr) {
        return true;
    }
    if (kind == TypeKind.Array || kind == TypeKind.Slice || kind == TypeKind.MutSlice) {
        return isHashableTypeImpl(info.elemType.value());
    }
    if (kind == TypeKind.Tuple) {
        const n = info.tupleElems.len();
        for (var i: usize = 0; i < n; i += 1) {
            if (!isHashableTypeImpl(info.tupleElems[i])) {
                return false;
            }
        }
        return true;
    }
    const ifaces = info.allInterfaces;
    for (var i: usize = 0; i < ifaces.len(); i += 1) {
        if (ifaces[i] == Hashable) {
            return true;
        }
    }
    if (isOptionalType(T)) {
        return isHashableTypeImpl(optionalElemType(T));
    }
    if (isResultType(T)) {
        return isHashableTypeImpl(resultOkType(T)) && isHashableTypeImpl(resultErrType(T));
    }
    return false;
}

template[T: type]
public comptime func isBuiltinHashable() -> bool {
    comptime const info = typeInfo(T);
    comptime const kind = info.kind;
    if (kind == TypeKind.Int || kind == TypeKind.UInt || kind == TypeKind.Float || kind == TypeKind.Bool || kind == TypeKind.Char || kind == TypeKind.String || kind == TypeKind.Enum || kind == TypeKind.Ptr || kind == TypeKind.ConstPtr) {
        return true;
    }
    if (kind == TypeKind.Array || kind == TypeKind.Slice || kind == TypeKind.MutSlice || kind == TypeKind.Tuple || isOptionalType(T) || isResultType(T)) {
        return isHashableTypeImpl(T);
    }
    return false;
}

template[T: type]
public comptime func isHashable() -> bool {
    return isHashableTypeImpl(T);
}

// Generic static-dispatch hashing (zero vtable overhead for concrete Hasher types).
template[T: type, H: type]
#[inline("always")]
public func hashIntoWith(value: &const T, hasher: &H) -> void {
    comptime const info = typeInfo(T);
    comptime const kind = info.kind;
    comptime if (T == f32) ${
        if (value != value) {
            hasher.writeU64(0x7FC00000);
        } elif (value == 0.0) {
            hasher.writeU64(0);
        } else {
            hasher.writeU64(cast[u64](value.toBits()));
        }
    } elif (T == f64) ${
        if (value != value) {
            hasher.writeU64(0x7FF8000000000000);
        } elif (value == 0.0) {
            hasher.writeU64(0);
        } else {
            hasher.writeU64(value.toBits());
        }
    } elif (kind == TypeKind.String) ${
        const bytes = value.bytes();
        hasher.writeU64(cast[u64](bytes.len()));
        hasher.write(bytes);
    } elif (kind == TypeKind.Bool) ${
        hasher.writeU64(if (value) cast[u64](1) else cast[u64](0));
    } elif (kind == TypeKind.Char) ${
        hasher.writeU64(cast[u64](cast[u32](value)));
    } elif (kind == TypeKind.Int) ${
        hasher.writeU64(cast[u64](cast[i64](value)));
    } elif (kind == TypeKind.UInt) ${
        hasher.writeU64(cast[u64](value));
    } elif (kind == TypeKind.Enum) ${
        comptime if (info.tagStorageType.hasValue() && typeInfo(info.tagStorageType.value()).kind == TypeKind.UInt) ${
            hasher.writeU64(cast[u64](value));
        } else ${
            hasher.writeU64(cast[u64](cast[i64](value)));
        }
    } elif (kind == TypeKind.Ptr || kind == TypeKind.ConstPtr) ${
        hasher.writeU64(cast[u64](ptrAddr(value)));
    } elif (kind == TypeKind.Array || kind == TypeKind.Slice || kind == TypeKind.MutSlice) ${
        comptime if (info.elemType.hasValue() && info.elemType.value() == u8) ${
            const bytes: slice[u8] = value;
            hasher.writeU64(cast[u64](bytes.len()));
            hasher.write(bytes);
        } else ${
            const n = value.len();
            hasher.writeU64(cast[u64](n));
            for (var i: usize = 0; i < n; i += 1) {
                hashIntoWith[$(info.elemType.value()), H](value.getUnchecked(i), hasher);
            }
        }
    } elif (kind == TypeKind.Tuple) ${
        hasher.writeU64(cast[u64](info.tupleElems.len()));
        comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
            hashIntoWith[$(info.tupleElems[i]), H](value[i], hasher);
        }
    } elif (T is Hashable) ${
        value.hash(hasher);
    } elif (isOptionalType(T)) ${
        if (value.hasValue()) {
            hasher.writeU64(1);
            hashIntoWith[$(optionalElemType(T)), H](value.value(), hasher);
        } else {
            hasher.writeU64(0);
        }
    } elif (isResultType(T)) ${
        if (value.isOk()) {
            hasher.writeU64(1);
            hashIntoWith[$(resultOkType(T)), H](value.value(), hasher);
        } elif (value.isErr()) {
            hasher.writeU64(2);
            hashIntoWith[$(resultErrType(T)), H](value.error(), hasher);
        } else {
            hasher.writeU64(0);
        }
    } else ${
        compileError("type is not hashable; implement std.core.Hashable");
    }
}

template[T: type]
public func hashInto(value: &const T, hasher: &Hasher) -> void {
    hashIntoWith[T, Hasher](value, hasher);
}

template[T: type]
public func hashValue(value: &const T) -> u64 {
    var hasher = SipHasher();
    hashIntoWith[T, SipHasher](value, hasher);
    return hasher.finish();
}

template[T: type]
public func hashValueWithKeys(value: &const T, k0: u64, k1: u64) -> u64 {
    var hasher = SipHasher.withKeys(k0, k1);
    hashIntoWith[T, SipHasher](value, hasher);
    return hasher.finish();
}

template[T: type]
#[inline("always")]
public func hashValueFastWithKeys(value: &const T, k0: u64, k1: u64) -> u64 {
    var hasher = FastHasher.withKeys(k0, k1);
    hashIntoWith[T, FastHasher](value, hasher);
    return hasher.finish();
}

template[T: type]
public func hashValueKeyed(value: &const T) -> u64 {
    const (k0, k1) = processHashKeys();
    var hasher = SipHasher.withKeys(k0, k1);
    hashIntoWith[T, SipHasher](value, hasher);
    return hasher.finish();
}

template[T: type]
public func hashValueDeterministic(value: &const T, seed: u64 = 0xCBF29CE484222325) -> u64 {
    var hasher = FnvHasher(seed);
    hashIntoWith[T, FnvHasher](value, hasher);
    return hasher.finish();
}

public func hashBytes(bytes: slice[u8]) -> u64 {
    var hasher = SipHasher();
    hasher.write(bytes);
    return hasher.finish();
}
