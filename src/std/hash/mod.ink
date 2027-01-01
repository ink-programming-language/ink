// std.hash — Keyed SipHash-1-3, standard deterministic FNV-1a hasher, and generic Hashable dispatch.

from std.core import Hasher, Hashable, Result;
from std.core.util import splitMix64Mix;
from std.atomic import Atomic, MemoryOrder;

#[abi("C"), linkImport("__ink_rand_os_bytes")]
private func rtRandOsBytes(buf: *u8, len: usize) -> bool;

#[abi("C"), linkImport("__ink_time_monotonic_ns")]
private func rtTimeMonotonicNs() -> u64;

private const processSeedState: Atomic[u64] = Atomic[u64](0);
private const hashFallbackCounter: Atomic[u64] = Atomic[u64](1);

public func defaultSeed() -> u64 {
    const existing = processSeedState.load(MemoryOrder.Acquire);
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
        candidate = splitMix64Mix(rtTimeMonotonicNs() ^ 0x9E3779B97F4A7C15);
    }
    if (candidate == 0) {
        candidate = 0x243F6A8885A308D3;
    }
    var expected: u64 = 0;
    if (processSeedState.compareExchange(expected, candidate, MemoryOrder.AcqRel, MemoryOrder.Acquire)) {
        return candidate;
    }
    return expected;
}

public func mixHash64(v: u64) -> u64 {
    return splitMix64Mix(v);
}

public func combineHash(seed: u64, value: u64) -> u64 {
    return mixHash64(seed ^ (value.wrappingAdd(0x9E3779B97F4A7C15).wrappingAdd(seed << 6).wrappingAdd(seed >> 2)));
}

public func randomHashKeys() -> tuple[u64, u64] {
    var raw: array[u8, 16] = [0; 16];
    const dst: mut_slice[u8] = raw;
    if (rtRandOsBytes(dst.asMutPtr(), 16)) {
        var k0: u64 = 0;
        var k1: u64 = 0;
        for (var i: usize = 0; i < 8; i += 1) {
            k0 |= cast[u64](raw[i]) << cast[u32](i * 8);
            k1 |= cast[u64](raw[8 + i]) << cast[u32](i * 8);
        }
        return (k0, k1);
    }
    const seq = hashFallbackCounter.fetchAdd(1, MemoryOrder.Relaxed);
    const base = defaultSeed() ^ seq.wrappingMul(0x9E3779B97F4A7C15);
    const k0 = mixHash64(base ^ 0x243F6A8885A308D3);
    const k1 = mixHash64(k0 ^ 0xA0761D6478BD642F);
    return (k0, k1);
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
            h = (h ^ cast[u64](bytes.getUnchecked(i))).wrappingMul(0x100000001B3);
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
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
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
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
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
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                okT = retInfo.elemType.value();
                hasOk = true;
            }
        } elif (m.name == "asErrPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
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
    if (isOptionalType(T)) {
        return isHashableTypeImpl(optionalElemType(T));
    }
    if (isResultType(T)) {
        return isHashableTypeImpl(resultOkType(T)) && isHashableTypeImpl(resultErrType(T));
    }
    const ifaces = info.allInterfaces;
    for (var i: usize = 0; i < ifaces.len(); i += 1) {
        if (ifaces[i] == Hashable) {
            return true;
        }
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

template[T: type]
public func hashInto(value: &const T, hasher: &Hasher) -> void {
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
        comptime if (info.elementType.hasValue() && info.elementType.value() == u8) ${
            const bytes: slice[u8] = value;
            hasher.write(bytes);
        } else ${
            const n = value.len();
            hasher.writeU64(cast[u64](n));
            for (var i: usize = 0; i < n; i += 1) {
                hashInto(value.getUnchecked(i), hasher);
            }
        }
    } elif (kind == TypeKind.Tuple) ${
        hasher.writeU64(cast[u64](info.tupleElems.len()));
        comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
            hashInto(value[i], hasher);
        }
    } elif (isOptionalType(T)) ${
        if (value.hasValue()) {
            hasher.writeU64(1);
            hashInto(value.value(), hasher);
        } else {
            hasher.writeU64(0);
        }
    } elif (isResultType(T)) ${
        if (value.isOk()) {
            hasher.writeU64(1);
            hashInto(value.value(), hasher);
        } elif (value.isErr()) {
            hasher.writeU64(2);
            hashInto(value.error(), hasher);
        } else {
            hasher.writeU64(0);
        }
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
public func hashValueWithKeys(value: &const T, k0: u64, k1: u64) -> u64 {
    var hasher = SipHasher.withKeys(k0, k1);
    hashInto[T](value, hasher);
    return hasher.finish();
}

template[T: type]
public func hashValueKeyed(value: &const T) -> u64 {
    const s = defaultSeed();
    var hasher = SipHasher.withKeys(s, mixHash64(s ^ 0xA0761D6478BD642F));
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
