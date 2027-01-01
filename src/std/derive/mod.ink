// std.derive — Comptime metaprogramming derive decorators (@deriveEq, @deriveHash, @deriveDebug, @deriveClone, @deriveDefault).

from std.core import Hasher, MaybeUninit, TextSink;
from std.hash import hashInto;
from std.fmt import FormatSpec, formatValue;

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
    var spec = FormatSpec();
    spec.kind = 63; // '?'
    formatValue(out, value, spec);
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

template[T: type]
public func deriveCloneIntoAt(rawBase: *u8, offset: usize, value: &const T) -> void {
    const fieldPtr = ptrCast[*T](rawBase.byteOffset(cast[isize](offset)));
    _ = new[fieldPtr] T(deriveCloneField(value));
}

public comptime func hasStaticDefault(T: type) -> bool {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "defaultValue" && m.isPublic && m.isStatic && !m.isGeneric && m.params.len() == 0 && m.retType.hasValue() && m.retType.value() == T) {
            return true;
        }
    }
    return false;
}

template[T: type, Elem: type]
private func deriveDefaultArrayImpl() -> T {
    comptime const Len = typeInfo(T).arrayLen.value();
    var arr = MaybeUninit[T].uninit();
    const base = ptrCast[*Elem](arr.asMutPtr());
    for (var i: usize = 0; i < Len; i += 1) {
        _ = new[base.add(cast[isize](i))] Elem(deriveDefaultValue[Elem]());
    }
    return move(arr).assumeInit();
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
    } elif (info.kind == TypeKind.Enum) {
        comptime if (info.variants.len() > 0) {
            return T.$#(info.variants[0].name);
        } else {
            compileError("deriveDefaultValue cannot construct empty enum");
        }
    } elif (info.kind == TypeKind.Array) {
        return deriveDefaultArrayImpl[T, $(info.elemType.value())]();
    } elif (info.kind == TypeKind.Tuple) {
        comptime if (info.tupleElems.len() == 0) {
            return ();
        } else {
            var tup = MaybeUninit[T].uninit();
            const rawBase = ptrCast[*u8](tup.asMutPtr());
            comptime var offset: usize = 0;
            comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
                comptime const eAlign = typeInfo(info.tupleElems[i]).align.value();
                comptime const eSize = typeInfo(info.tupleElems[i]).size.value();
                comptime const alignedOff = (offset + eAlign - 1) & ~(eAlign - 1);
                deriveDefaultIntoAt[$(info.tupleElems[i])](rawBase, alignedOff);
                offset = alignedOff + eSize;
            }
            return move(tup).assumeInit();
        }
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

template[T: type]
public func deriveDefaultIntoAt(rawBase: *u8, offset: usize) -> void {
    const fieldPtr = ptrCast[*T](rawBase.byteOffset(cast[isize](offset)));
    _ = new[fieldPtr] T(deriveDefaultValue[T]());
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
// @deriveClone — Deep/field-wise clone(&const self) -> Self (safe raw-pointer init)
// ============================================================================

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveClone(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public func clone(&const self) -> Self {
            comptime if (typeInfo(Self).isPacked) {
                compileError("@deriveClone does not support #[packed] structs");
            }
            comptime if (isCopyConstructible(Self)) {
                return self;
            } else {
                var slot = DeriveMaybeUninit[Self].uninit();
                const rawBase = ptrCast[*u8](slot.asMutPtr());
                comptime for (f in typeInfo(Self).fields) {
                    deriveCloneIntoAt(rawBase, comptime(f.offset.value()), self.$$#(f));
                }
                return move(slot).assumeInit();
            }
        }
    };
}

// ============================================================================
// @deriveDefault — Field-wise static func defaultValue() -> Self (safe raw-pointer init)
// ============================================================================

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveDefault(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public static func defaultValue() -> Self {
            comptime if (typeInfo(Self).isPacked) {
                compileError("@deriveDefault does not support #[packed] structs");
            }
            var slot = DeriveMaybeUninit[Self].uninit();
            const rawBase = ptrCast[*u8](slot.asMutPtr());
            comptime for (f in typeInfo(Self).fields) {
                deriveDefaultIntoAt[$$(f.fieldType)](rawBase, comptime(f.offset.value()));
            }
            return move(slot).assumeInit();
        }
    };
}
