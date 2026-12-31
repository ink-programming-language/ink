// std.hash — Keyed SipHash-1-3, fast deterministic FNV-1a hasher, and generic Hashable dispatch.

from std.core import Hasher, Hashable;

#[abi("C"), linkImport("__ink_rand_seed_u64")]
private func rtRandSeedU64() -> u64;

public func defaultSeed() -> u64 {
    return rtRandSeedU64();
}

public func mixHash64(v: u64) -> u64 {
    var x: u64 = v + 0x9E3779B97F4A7C15;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EB;
    return x ^ (x >> 31);
}

public func combineHash(seed: u64, value: u64) -> u64 {
    return mixHash64(seed ^ (value + 0x9E3779B97F4A7C15 + (seed << 6) + (seed >> 2)));
}

// Fast deterministic 64-bit FNV-1a hasher.
public struct FnvHasher : Hasher {
    private var state: u64;

    public func __construct__(&self, seed: u64 = 0xCBF29CE484222325) -> void {
        self.state = seed;
    }

    public func write(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        var h = self.state;
        for (var i: usize = 0; i < n; i += 1) {
            h = (h ^ cast[u64](bytes.getUnchecked(i))) * 0x100000001B3;
        }
        self.state = h;
    }

    public func writeU64(&self, value: u64) -> void {
        var x = value;
        var h = self.state;
        for (var i: usize = 0; i < 8; i += 1) {
            h = (h ^ (x & 0xFF)) * 0x100000001B3;
            x = x >> 8;
        }
        self.state = h;
    }

    public func finish(&const self) -> u64 {
        return mixHash64(self.state);
    }
}

private func rotl64(x: u64, b: u32) -> u64 {
    return (x << b) | (x >> (64 - b));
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
        const k0 = rtRandSeedU64();
        const k1 = mixHash64(k0 ^ 0xA0761D6478BD642F);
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

    private func sipRound(&self) -> void {
        self.v0 += self.v1;
        self.v1 = rotl64(self.v1, 13);
        self.v1 ^= self.v0;
        self.v0 = rotl64(self.v0, 32);
        self.v2 += self.v3;
        self.v3 = rotl64(self.v3, 16);
        self.v3 ^= self.v2;
        self.v0 += self.v3;
        self.v3 = rotl64(self.v3, 21);
        self.v3 ^= self.v0;
        self.v2 += self.v1;
        self.v1 = rotl64(self.v1, 17);
        self.v1 ^= self.v2;
        self.v2 = rotl64(self.v2, 32);
    }

    private func compress(&self, m: u64) -> void {
        self.v3 ^= m;
        self.sipRound();
        self.v0 ^= m;
    }

    public func write(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        self.totalLen += n;
        var i: usize = 0;
        while (i < n) {
            self.tail |= cast[u64](bytes.getUnchecked(i)) << cast[u32](self.tailLen * 8);
            self.tailLen += 1;
            i += 1;
            if (self.tailLen == 8) {
                self.compress(self.tail);
                self.tail = 0;
                self.tailLen = 0;
            }
        }
    }

    public func writeU64(&self, value: u64) -> void {
        if (self.tailLen == 0) {
            self.totalLen += 8;
            self.compress(value);
            return;
        }
        var buf: array[u8, 8] = [0; 8];
        var x = value;
        for (var i: usize = 0; i < 8; i += 1) {
            buf[i] = cast[u8](x & 0xFF);
            x = x >> 8;
        }
        const view: slice[u8] = buf;
        self.write(view);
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

template[T: type]
public comptime func isBuiltinHashable() -> bool {
    comptime const kind = typeInfo(T).kind;
    return kind == TypeKind.Int || kind == TypeKind.UInt || kind == TypeKind.Float || kind == TypeKind.Bool || kind == TypeKind.Char || kind == TypeKind.String || kind == TypeKind.Enum;
}

template[T: type]
public comptime func isHashable() -> bool {
    return isBuiltinHashable[T]() || (T is Hashable);
}

template[T: type]
public func hashInto(value: &const T, hasher: &Hasher) -> void {
    comptime const kind = typeInfo(T).kind;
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
        hasher.writeU64(cast[u64](cast[i64](value)));
    } elif (T is Hashable) ${
        value.hash(hasher);
    } else ${
        compileError("type is not hashable; implement std.core.Hashable");
    }
}

template[T: type]
public func hashValue(value: &const T) -> u64 {
    var hasher = SipHasher();
    hashInto[T](value, hasher);
    return hasher.finish();
}

template[T: type]
public func hashValueKeyed(value: &const T) -> u64 {
    var hasher = SipHasher.random();
    hashInto[T](value, hasher);
    return hasher.finish();
}

template[T: type]
public func hashValueDeterministic(value: &const T, seed: u64 = 0xCBF29CE484222325) -> u64 {
    var hasher = FnvHasher(seed);
    hashInto[T](value, hasher);
    return hasher.finish();
}

public func hashBytes(bytes: slice[u8]) -> u64 {
    var hasher = SipHasher();
    hasher.write(bytes);
    return hasher.finish();
}
