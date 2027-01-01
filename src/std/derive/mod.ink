// std.derive — Comptime metaprogramming derive decorators (@deriveEq, @deriveHash, @deriveDebug, @deriveClone, @deriveDefault).

from std.core import Hasher, MaybeUninit, Result, TextSink, copyNonOverlapping;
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

private comptime func isDeriveStorableType(T: type) -> bool {
    const info = typeInfo(T);
    const kind = info.kind;
    if (info.isComptimeOnly || kind == TypeKind.Void || kind == TypeKind.Opaque || kind == TypeKind.Interface || kind == TypeKind.Ref || kind == TypeKind.ConstRef || kind == TypeKind.MetaType || kind == TypeKind.Code) {
        return false;
    }
    return true;
}

private comptime func isDeriveOptionalType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isDeriveStorableType(retInfo.elemType.value())) {
                if (T == optional[retInfo.elemType.value()]) {
                    return true;
                }
            }
        }
    }
    return false;
}

private comptime func deriveOptionalElemType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isDeriveStorableType(retInfo.elemType.value())) {
                if (T == optional[retInfo.elemType.value()]) {
                    return retInfo.elemType.value();
                }
            }
        }
    }
    return void;
}

private comptime func isDeriveResultType(T: type) -> bool {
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
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isDeriveStorableType(retInfo.elemType.value())) {
                okT = retInfo.elemType.value();
                hasOk = true;
            }
        } elif (m.name == "asErrPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isDeriveStorableType(retInfo.elemType.value())) {
                errT = retInfo.elemType.value();
                hasErr = true;
            }
        }
    }
    return hasOk && hasErr && T == Result[okT, errT];
}

private comptime func deriveResultOkType(T: type) -> type {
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

private comptime func deriveResultErrType(T: type) -> type {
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

private comptime func arrayElemType(T: type) -> type {
    return typeInfo(T).elemType.value();
}

private comptime func tupleElemType(T: type, idx: usize) -> type {
    return typeInfo(T).tupleElems[idx];
}

private comptime func typeSizeOf(E: type) -> usize {
    return typeInfo(E).size.value();
}

private comptime func typeAlignOf(E: type) -> usize {
    return typeInfo(E).align.value();
}

private comptime func tupleElemOffset(T: type, idx: usize) -> usize {
    const elems = typeInfo(T).tupleElems;
    var offset: usize = 0;
    for (var i: usize = 0; i < idx; i += 1) {
        const a = typeAlignOf(elems[i]);
        const s = typeSizeOf(elems[i]);
        const aligned = (offset + a - 1) & ~(a - 1);
        offset = aligned + s;
    }
    const targetAlign = typeAlignOf(elems[idx]);
    return (offset + targetAlign - 1) & ~(targetAlign - 1);
}

template[T: type, Elem: type]
private func deriveCloneArrayImpl(value: &const T) -> T {
    comptime const Len = typeInfo(T).arrayLen.value();
    var arr = MaybeUninit[T].uninit();
    const base = ptrCast[*Elem](arr.asMutPtr());
    for (var i: usize = 0; i < Len; i += 1) {
        _ = new[base.add(cast[isize](i))] Elem(deriveCloneField[Elem](value[i]));
    }
    return move(arr).assumeInit();
}

template[Elem: type]
private func deriveCloneOptionalImpl(value: &const optional[Elem]) -> optional[Elem] {
    if (!value.hasValue()) {
        return optional[Elem]();
    }
    return optional[Elem](deriveCloneField[Elem](value.value()));
}

template[OkT: type, ErrT: type]
private func deriveCloneResultImpl(value: &const Result[OkT, ErrT]) -> Result[OkT, ErrT] {
    if (value.isOk()) {
        return Result[OkT, ErrT].ok(deriveCloneField[OkT](value.value()));
    }
    if (value.isErr()) {
        return Result[OkT, ErrT].err(deriveCloneField[ErrT](value.error()));
    }
    var empty = MaybeUninit[Result[OkT, ErrT]].uninit();
    comptime const sz = typeInfo(Result[OkT, ErrT]).size.value();
    std.core.writeBytes(ptrCast[*u8](empty.asMutPtr()), 0, sz);
    return move(empty).assumeInit();
}

template[T: type]
public func deriveCloneField(value: &const T) -> T {
    comptime if (isCopyConstructible(T)) {
        return value;
    } elif (typeInfo(T).kind == TypeKind.Array) {
        return deriveCloneArrayImpl[T, $(arrayElemType(T))](value);
    } elif (typeInfo(T).kind == TypeKind.Tuple) {
        comptime if (typeInfo(T).tupleElems.len() == 0) {
            return ();
        } else {
            var tup = MaybeUninit[T].uninit();
            const rawBase = ptrCast[*u8](tup.asMutPtr());
            comptime for (var i: usize = 0; i < typeInfo(T).tupleElems.len(); i += 1) {
                deriveCloneIntoAt[$(tupleElemType(T, i))](rawBase, comptime(tupleElemOffset(T, i)), value[i]);
            }
            return move(tup).assumeInit();
        }
    } elif (isDeriveOptionalType(T)) {
        return deriveCloneOptionalImpl[$(deriveOptionalElemType(T))](value);
    } elif (isDeriveResultType(T)) {
        return deriveCloneResultImpl[$(deriveResultOkType(T)), $(deriveResultErrType(T))](value);
    } else {
        return value.clone();
    }
}

template[T: type]
public func deriveCloneInto(dst: *T, value: &const T) -> void {
    _ = new[dst] T(deriveCloneField[T](value));
}

template[T: type]
public func deriveCloneIntoAt(rawBase: *u8, offset: usize, value: &const T) -> void {
    const fieldPtr = ptrCast[*T](rawBase.byteOffset(cast[isize](offset)));
    _ = new[fieldPtr] T(deriveCloneField[T](value));
}

public func deriveCloneRefSlotAt(dstBase: *u8, srcBase: *const u8, offset: usize) -> void {
    comptime const slotSize = typeInfo(*const u8).size.value();
    copyNonOverlapping[u8](dstBase.byteOffset(cast[isize](offset)), srcBase.byteOffset(cast[isize](offset)), slotSize);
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
    comptime if (typeInfo(T).kind == TypeKind.Bool) {
        return false;
    } elif (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt) {
        return cast[T](0);
    } elif (typeInfo(T).kind == TypeKind.Float) {
        return cast[T](0.0);
    } elif (typeInfo(T).kind == TypeKind.Char) {
        return char.fromU32(0).value();
    } elif (typeInfo(T).kind == TypeKind.String) {
        return "";
    } elif (typeInfo(T).kind == TypeKind.Ptr || typeInfo(T).kind == TypeKind.ConstPtr) {
        return nullptr;
    } elif (typeInfo(T).kind == TypeKind.Slice || typeInfo(T).kind == TypeKind.MutSlice) {
        return T.fromRawParts(nullptr, 0);
    } elif (typeInfo(T).kind == TypeKind.Enum) {
        comptime if (typeInfo(T).variants.len() > 0) {
            return T.$#(typeInfo(T).variants[0].name);
        } else {
            compileError("deriveDefaultValue cannot construct empty enum");
        }
    } elif (typeInfo(T).kind == TypeKind.Array) {
        return deriveDefaultArrayImpl[T, $(arrayElemType(T))]();
    } elif (typeInfo(T).kind == TypeKind.Tuple) {
        comptime if (typeInfo(T).tupleElems.len() == 0) {
            return ();
        } else {
            var tup = MaybeUninit[T].uninit();
            const rawBase = ptrCast[*u8](tup.asMutPtr());
            comptime for (var i: usize = 0; i < typeInfo(T).tupleElems.len(); i += 1) {
                deriveDefaultIntoAt[$(tupleElemType(T, i))](rawBase, comptime(tupleElemOffset(T, i)));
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
                const srcBase = ptrCast[*const u8](std.builtin.addrOf(self));
                comptime for (f in typeInfo(Self).fields) {
                    comptime if (typeInfo(f.fieldType).kind == TypeKind.Ref || typeInfo(f.fieldType).kind == TypeKind.ConstRef) {
                        deriveCloneRefSlotAt(rawBase, srcBase, comptime(f.offset.value()));
                    } else {
                        deriveCloneIntoAt[$$(f.fieldType)](rawBase, comptime(f.offset.value()), self.$$#(f));
                    }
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
