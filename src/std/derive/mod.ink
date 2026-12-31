// std.derive — Comptime metaprogramming derive decorators (@deriveEq, @deriveHash, @deriveDebug, @deriveClone, @deriveDefault).

from std.core import Debug, Hashable, Hasher, MaybeUninit, TextSink;
from std.hash import hashInto;
from std.fmt import FormatSpec, formatValue;

// Public re-exports used inside hygienic quote fragments across packages.
public using DeriveHashable = Hashable;
public using DeriveHasher = Hasher;
public using DeriveDebug = Debug;
public using DeriveTextSink = TextSink;

template[T: type]
public using DeriveMaybeUninit = MaybeUninit[T];

// ============================================================================
// Runtime & comptime helper primitives used by derived methods
// ============================================================================

template[T: type]
public func deriveHashInto(value: &const T, hasher: &Hasher) -> void {
    hashInto(value, hasher);
}

template[T: type]
public func deriveDebugField(out: &TextSink, value: &const T) -> void {
    comptime const kind = typeInfo(T).kind;
    comptime if (kind == TypeKind.Array || kind == TypeKind.Slice || kind == TypeKind.MutSlice) {
        out.writeStr("[");
        const n = value.len();
        for (var i: usize = 0; i < n; i += 1) {
            if (i > 0) {
                out.writeStr(", ");
            }
            deriveDebugField(out, value[i]);
        }
        out.writeStr("]");
    } else {
        var spec = FormatSpec();
        spec.kind = 63; // '?'
        formatValue(out, value, spec);
    }
}

template[T: type]
public func deriveCloneField(value: &const T) -> T {
    comptime if (isCopyConstructible(T)) {
        return value;
    } else {
        return value.clone();
    }
}

template[T: type]
public func deriveCloneInto(dst: *T, value: &const T) -> void {
    _ = new[dst] T(deriveCloneField(value));
}

public comptime func hasStaticDefault(T: type) -> bool {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "defaultValue" && m.isStatic && !m.isGeneric && m.params.len() == 0) {
            return true;
        }
    }
    return false;
}

template[T: type]
public func deriveDefaultValue() -> T {
    comptime const info = typeInfo(T);
    comptime if (info.kind == TypeKind.Bool) {
        return false;
    } elif (info.kind == TypeKind.Int || info.kind == TypeKind.UInt) {
        return cast[T](0);
    } elif (info.kind == TypeKind.Float) {
        return cast[T](0.0);
    } elif (info.kind == TypeKind.Char) {
        return char.fromU32(0).value();
    } elif (info.kind == TypeKind.String) {
        return "";
    } elif (info.kind == TypeKind.Ptr || info.kind == TypeKind.ConstPtr) {
        return nullptr;
    } elif (info.kind == TypeKind.Slice || info.kind == TypeKind.MutSlice) {
        return T.fromRawParts(nullptr, 0);
    } elif (info.kind == TypeKind.Array) {
        comptime const Elem = info.elemType.value();
        comptime const Len = info.arrayLen.value();
        var arr = MaybeUninit[T].uninit();
        const dst: &T = arr.assumeInitMut();
        for (var i: usize = 0; i < Len; i += 1) {
            _ = new[std.builtin.addrOf(dst[i])] Elem(deriveDefaultValue[Elem]());
        }
        return move(arr).assumeInit();
    } elif (hasStaticDefault(T)) {
        return T.defaultValue();
    } else {
        return T();
    }
}

template[T: type]
public func deriveDefaultInto(dst: *T) -> void {
    _ = new[dst] T(deriveDefaultValue[T]());
}

// ============================================================================
// @deriveEq — Structural equality (__eq__) across all instance fields
// ============================================================================

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Member]
deriveEq(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public func __eq__(&const self, other: &const Self) -> bool {
            comptime for (f in typeInfo(Self).fields) {
                if (!(self.$$#(f) == other.$$#(f))) {
                    return false;
                }
            }
            return true;
        }
    };
}

// ============================================================================
// @deriveHash — Implements std.core.Hashable using std.hash.hashInto
// ============================================================================

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Augment]
deriveHash(_: TypeDeclInfo) -> TypeAugment {
    return TypeAugment(
        bases = quote[CodeKind.Base] { std.core.Hashable },
        members = quote[CodeKind.TypeMember] {
            public func hash(&const self, hasher: &std.core.Hasher) -> void {
                comptime for (f in typeInfo(Self).fields) {
                    deriveHashInto(self.$$#(f), hasher);
                }
            }
        }
    );
}

// ============================================================================
// @deriveDebug — Implements std.core.Debug ("TypeName { field: value, ... }")
// ============================================================================

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Augment]
deriveDebug(_: TypeDeclInfo) -> TypeAugment {
    return TypeAugment(
        bases = quote[CodeKind.Base] { std.core.Debug },
        members = quote[CodeKind.TypeMember] {
            public func debugTo(&const self, out: &std.core.TextSink) -> void {
                out.writeStr(comptime(typeInfo(Self).name));
                comptime if (typeInfo(Self).fields.len() == 0) {
                    out.writeStr(" {}");
                } else {
                    out.writeStr(" { ");
                    var needComma = false;
                    comptime for (f in typeInfo(Self).fields) {
                        if (needComma) {
                            out.writeStr(", ");
                        }
                        out.writeStr(comptime(f.name));
                        out.writeStr(": ");
                        deriveDebugField(out, self.$$#(f));
                        needComma = true;
                    }
                    out.writeStr(" }");
                }
            }
        }
    );
}

// ============================================================================
// @deriveClone — Deep/field-wise clone(&const self) -> Self
// ============================================================================

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveClone(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public func clone(&const self) -> Self {
            comptime if (isCopyConstructible(Self)) {
                return self;
            } else {
                var slot = DeriveMaybeUninit[Self].uninit();
                const dst: &Self = slot.assumeInitMut();
                comptime for (f in typeInfo(Self).fields) {
                    deriveCloneInto(std.builtin.addrOf(dst.$$#(f)), self.$$#(f));
                }
                return move(slot).assumeInit();
            }
        }
    };
}

// ============================================================================
// @deriveDefault — Field-wise static func defaultValue() -> Self
// ============================================================================

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveDefault(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public static func defaultValue() -> Self {
            var slot = DeriveMaybeUninit[Self].uninit();
            const dst: &Self = slot.assumeInitMut();
            comptime for (f in typeInfo(Self).fields) {
                deriveDefaultInto(std.builtin.addrOf(dst.$$#(f)));
            }
            return move(slot).assumeInit();
        }
    };
}
