template[T: type]
public struct slice {
    private var data: *const T;
    private var count: usize;

    #[inline]
    public func len(&const self) -> usize {
        return self.count;
    }

    public func asPtr(self) -> *const T {
        if (self.count == 0) {
            return nullptr;
        }
        return self.data;
    }
}

template[T: type]
public struct mut_slice {
    private var data: *T;
    private var count: usize;

    #[inline]
    public func len(&const self) -> usize {
        return self.count;
    }

    public func asPtr(self) -> *const T {
        if (self.count == 0) {
            return nullptr;
        }
        return self.data;
    }

    public func asMutPtr(self) -> *T {
        if (self.count == 0) {
            return nullptr;
        }
        return self.data;
    }
}

public struct string {
    private var data: *const u8;
    private var taggedLen: usize;

    #[inline]
    public func len(&const self) -> usize {
        comptime const ptrBits: usize = typeInfo(usize).size.value() * 8;
        comptime const inlineTag: usize = cast[usize](1) << cast[u32](ptrBits - 2);
        comptime const lengthMask: usize = inlineTag - 1;
        comptime const inlineLenShift: u32 = cast[u32](ptrBits - 8);
        if ((self.taggedLen & inlineTag) != 0) {
            return (self.taggedLen >> inlineLenShift) & 0x3F;
        }
        return self.taggedLen & lengthMask;
    }

    #[inline]
    public func bytes(&const self) -> slice[u8] {
        comptime const ptrBits: usize = typeInfo(usize).size.value() * 8;
        comptime const inlineTag: usize = cast[usize](1) << cast[u32](ptrBits - 2);
        comptime const lengthMask: usize = inlineTag - 1;
        comptime const inlineLenShift: u32 = cast[u32](ptrBits - 8);
        if ((self.taggedLen & inlineTag) != 0) {
            const count = (self.taggedLen >> inlineLenShift) & 0x3F;
            if (count == 0) {
                return slice[u8].fromRawParts(nullptr, 0);
            }
            return slice[u8].fromRawParts(ptrCast[*const u8](std.builtin.addrOf(self)), count);
        }
        const count = self.taggedLen & lengthMask;
        if (count == 0) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        return slice[u8].fromRawParts(self.data, count);
    }
}

template[T: type]
private union OptionalStorage {
    var empty: u8 = 0;
    var item: T;
}

template[T: type]
public struct optional {
    private var storage: OptionalStorage[T];
    private var engaged: bool;

    public func __construct__(&self) -> void {
        self.storage = OptionalStorage[T]();
        self.engaged = false;
    }

    comptime if (isMovable(T)) ${
        #[inline]
        public func __construct__(&self, item: T) -> void {
            self.storage = OptionalStorage[T](item = move(item));
            self.engaged = true;
        }

        #[allow(manual_move)]
        #[inline]
        public func take(&self) -> T {
            _ = checkCast[*T](self.asMutPtr());
            comptime if (isUnmanaged(OptionalStorage[T])) ${
                const result = self.storage.item;
                self.engaged = false;
                return result;
            } else ${
                // Move the owned union so even a non-final class is taken as a complete field.
                const slot = std.builtin.addrOf(self.storage);
                const result = move(*slot).item;
                _ = new[slot] OptionalStorage[T]();
                self.engaged = false;
                return move(result);
            }
        }
    } else ${
        comptime if (isCopyConstructible(T)) ${
            public func __construct__(&self, item: &const T) -> void {
                self.storage = OptionalStorage[T](item = item);
                self.engaged = true;
            }
        }
    }

    #[inline]
    public func hasValue(&const self) -> bool {
        return self.engaged;
    }

    #[inline]
    public func isSome(&const self) -> bool {
        return self.engaged;
    }

    #[inline]
    public func isNone(&const self) -> bool {
        return !self.engaged;
    }

    #[inline]
    public func isEmpty(&const self) -> bool {
        return !self.engaged;
    }

    #[inline]
    public func asPtr(&const self) -> *const T {
        if (self.engaged) {
            return std.builtin.addrOf(self.storage.item);
        }
        return nullptr;
    }

    #[inline]
    public func asMutPtr(&self) -> *T {
        if (self.engaged) {
            return std.builtin.addrOf(self.storage.item);
        }
        return nullptr;
    }

    #[inline]
    public func value(&const self) -> &const T {
        return *checkCast[*const T](self.asPtr());
    }

    #[inline]
    public func valueMut(&self) -> &T {
        return *checkCast[*T](self.asMutPtr());
    }

    comptime if (isMovable(T)) ${
        public func valueOr(self, fallback: T) -> T {
            var owned = move(self);
            if (owned.engaged) {
                return owned.take();
            }
            return move(fallback);
        }

        public func or(self, fallback: optional[T]) -> optional[T] {
            if (self.engaged) {
                return move(self);
            }
            return move(fallback);
        }

        public func replace(&self, value: T) -> optional[T] {
            if (self.engaged) {
                var old = self.take();
                _ = new[std.builtin.addrOf(self.storage.item)] T(move(value));
                self.engaged = true;
                return optional[T](move(old));
            }
            _ = new[std.builtin.addrOf(self.storage.item)] T(move(value));
            self.engaged = true;
            return optional[T]();
        }

        public func getOrInsert(&self, value: T) -> &T {
            if (!self.engaged) {
                _ = new[std.builtin.addrOf(self.storage.item)] T(move(value));
                self.engaged = true;
            }
            return self.storage.item;
        }
    }

    comptime if (isCopyConstructible(T)) ${
        public func copiedOr(&const self, fallback: &const T) -> T {
            if (self.engaged) {
                return self.storage.item;
            }
            return fallback;
        }
    }

    comptime if (hasEq(T)) ${
        public func contains(&const self, target: &const T) -> bool {
            return self.engaged && self.storage.item == target;
        }

        public func __eq__(&const self, other: &const Self) -> bool {
            if (self.engaged != other.engaged) {
                return false;
            }
            if (!self.engaged) {
                return true;
            }
            return self.storage.item == other.storage.item;
        }
    }

    #[inline]
    public func reset(&self) -> void {
        if (self.engaged) {
            comptime if (!isUnmanaged(T)) ${
                self.storage.item.__deinit__();
                _ = new[&self.storage.empty] u8(0);
            }
            self.engaged = false;
        }
    }

    template[Args: type...]
    public func emplace(&self, forward args: Args...) -> &T {
        self.reset();
        _ = new[std.builtin.addrOf(self.storage.item)] T(forward(args)...);
        self.engaged = true;
        return self.storage.item;
    }

    comptime if (isMovable(T)) ${
        #[inline]
        public func insert(&self, value: T) -> &T {
            self.reset();
            _ = new[std.builtin.addrOf(self.storage.item)] T(move(value));
            self.engaged = true;
            return self.storage.item;
        }
    }

    comptime if (!(isUnmanaged(OptionalStorage[T]) && isCopyAssignable(T) && isMoveAssignable(T))) ${
        comptime if (isCopyConstructible(T)) ${
            public func __copy__(&const self) -> Self {
                if (self.engaged) {
                    return Self(self.storage.item);
                }
                return Self();
            }
        }

        comptime if (isCopyConstructible(T) && isCopyAssignable(T)) ${
            public func __assign__(&self, other: &const Self) -> void {
                if (std.builtin.addrOf(self) == std.builtin.addrOf(other)) {
                    return;
                }
                if (!other.hasValue()) {
                    self.reset();
                } else {
                    if (self.hasValue()) {
                        self.storage.item = other.storage.item;
                    } else {
                        _ = new[std.builtin.addrOf(self.storage.item)] T(other.storage.item);
                        self.engaged = true;
                    }
                }
            }
        }

        comptime if (isMovable(T) && isMoveAssignable(T)) ${
            public func __move_assign__(&self, other: &Self) -> void {
                if (std.builtin.addrOf(self) == std.builtin.addrOf(other)) {
                    return;
                }
                if (!other.hasValue()) {
                    self.reset();
                } else {
                    if (self.hasValue()) {
                        self.storage.item = other.take();
                    } else {
                        _ = new[std.builtin.addrOf(self.storage.item)] T(other.take());
                        self.engaged = true;
                    }
                }
            }
        }

        public func __deinit__(&self) -> void {
            self.reset();
        }
    }
}

public enum CodeKind {
    case Expr, Stmt, Decl, TypeMember, InterfaceMember, Param, TemplateParam, Type, Base;
}

public enum AttrRetention {
    case Comptime, Runtime;
}

public enum MetaTarget {
    case Struct, Class, Union, Enum, Interface, TypeAlias, Extend, Attribute, Decorator;
    case TopLevelVar, TopLevelFunc, Field, MemberFunc, InterfaceFunc, LocalFunc, EnumCase;
    case MemberType, MemberTypeAlias, LocalType, LocalTypeAlias;
    case Import, FuncType, Lambda, FuncBody;
    case TopLevelDecl, TypeMember, InterfaceMember, AnyFunc, LocalDecl;
}

public enum DecoratorRole {
    case Member, Augment, TopLevel, Wrap;
}

public enum DeclScope {
    case TopLevel, Member, Local;
}

public enum TypeKind {
    case Int, UInt, Float, Bool, Char, String;
    case Struct, Class, Union, Enum, Interface;
    case Array, Slice, MutSlice, Tuple;
    case Ptr, ConstPtr, Ref, ConstRef;
    case Func, Closure, Opaque, Void;
    case MetaType, Code;
}

public struct DiscriminantValue {
    public const isSigned: bool;
    public const signedVal: i64;
    public const unsignedVal: u64;
}

public struct AttrInfo {
    public const name: string;
    public const attrType: optional[type];
    public const retention: AttrRetention;
    public const isEvaluated: bool;
    public const rawArgs: slice[string];

    template[T: type]
    public comptime func asRecord(&const self) -> *const T {}
}

public struct TemplateParamInfo {
    public const name: string;
    public const isTypeParam: bool;
    public const valueType: optional[type];
    public const isPack: bool;
    public const hasDefault: bool;
}

public struct ParamInfo {
    public const name: string;
    public const paramType: optional[type];
    public const isPack: bool;
    public const isForward: bool;
    public const hasDefault: bool;
}

public struct FieldInfo {
    public const name: string;
    public const fieldType: type;
    public const ownerType: type;
    public const offset: optional[usize];
    public const isPublic: bool;
    public const isConst: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isMutable: bool;
    public const hasDefault: bool;
    public const attrs: slice[AttrInfo];
}

public struct MethodInfo {
    public const sourceInterface: optional[type];
    public const name: string;
    public const selfParam: optional[ParamInfo];
    public const params: slice[ParamInfo];
    public const retType: optional[type];
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isAbstract: bool;
    public const hasBody: bool;
    public const isVirtual: bool;
    public const isOverride: bool;
    public const isFinal: bool;
    public const isNoreturn: bool;
    public const abi: optional[string];
    public const templateParams: slice[TemplateParamInfo];
    public const attrs: slice[AttrInfo];
}

public struct VariantInfo {
    public const name: string;
    public const discriminant: DiscriminantValue;
    public const attrs: slice[AttrInfo];
}

public struct TypeInfo {
    public const selfType: type;
    public const kind: TypeKind;
    public const name: string;
    public const size: optional[usize];
    public const align: optional[usize];
    public const isComptimeOnly: bool;
    public const isUnmanaged: bool;
    public const isMovable: bool;
    public const isFinal: bool;
    public const isPacked: bool;
    public const hasInteriorMut: bool;
    public const baseType: optional[type];
    public const elemType: optional[type];
    public const arrayLen: optional[usize];
    public const directInterfaces: slice[type];
    public const allInterfaces: slice[type];
    public const fields: slice[FieldInfo];
    public const staticFields: slice[FieldInfo];
    public const methods: slice[MethodInfo];
    public const tupleElems: slice[type];
    public const tagType: optional[type];
    public const tagStorageType: optional[type];
    public const variants: slice[VariantInfo];
    public const funcParams: slice[type];
    public const funcRet: optional[type];
    public const funcAbi: optional[string];
    public const isFuncPtr: bool;
    public const isCVariadic: bool;
    public const codeKind: optional[CodeKind];
    public const attrs: slice[AttrInfo];
}

public struct FuncInfo {
    public const name: string;
    public const selfParam: optional[ParamInfo];
    public const params: slice[ParamInfo];
    public const retType: type;
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isAbstract: bool;
    public const isVirtual: bool;
    public const isOverride: bool;
    public const isFinal: bool;
    public const isNoreturn: bool;
    public const hasBody: bool;
    public const abi: optional[string];
    public const isCVariadic: bool;
    public const templateParams: slice[TemplateParamInfo];
    public const attrs: slice[AttrInfo];
}

public struct ParamDeclInfo {
    public const name: string;
    public const isAnonymous: bool;
    public const typeCode: Code[CodeKind.Type];
    public const resolvedType: optional[type];
    public const defaultExpr: optional[Code[CodeKind.Expr]];
    public const isPack: bool;
    public const isForward: bool;
}

public struct FieldDeclInfo {
    public const name: string;
    public const typeCode: Code[CodeKind.Type];
    public const resolvedType: optional[type];
    public const defaultExpr: optional[Code[CodeKind.Expr]];
    public const isPublic: bool;
    public const isConst: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isMutable: bool;
    public const ownerTypeName: optional[string];
    public const ownerType: optional[type];
    public const attrs: slice[AttrInfo];
}

public struct VariantDeclInfo {
    public const name: string;
    public const discriminantExpr: optional[Code[CodeKind.Expr]];
    public const attrs: slice[AttrInfo];
}

public struct FuncDeclInfo {
    public const kind: MetaTarget;
    public const scope: DeclScope;
    public const name: string;
    public const selfParam: optional[ParamDeclInfo];
    public const params: slice[ParamDeclInfo];
    public const paramsCode: Code[CodeKind.Param];
    public const retTypeCode: Code[CodeKind.Type];
    public const resolvedRetType: optional[type];
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isAbstract: bool;
    public const isVirtual: bool;
    public const isOverride: bool;
    public const isFinal: bool;
    public const isNoreturn: bool;
    public const hasBody: bool;
    public const abi: optional[string];
    public const isCVariadic: bool;
    public const ownerTypeName: optional[string];
    public const ownerType: optional[type];
    public const templateParams: slice[TemplateParamInfo];
    public const whereClause: slice[Code[CodeKind.Expr]];
    public const attrs: slice[AttrInfo];
}

public struct VarDeclInfo {
    public const name: string;
    public const typeCode: Code[CodeKind.Type];
    public const resolvedType: optional[type];
    public const initExpr: optional[Code[CodeKind.Expr]];
    public const isPublic: bool;
    public const isConst: bool;
    public const isComptime: bool;
    public const attrs: slice[AttrInfo];
}

public struct TypeDeclInfo {
    public const kind: MetaTarget;
    public const scope: DeclScope;
    public const name: string;
    public const isPublic: bool;
    public const isGeneric: bool;
    public const isFinal: bool;
    public const isPacked: bool;
    public const hasBody: bool;
    public const templateParams: slice[TemplateParamInfo];
    public const whereClause: slice[Code[CodeKind.Expr]];
    public const targetTypeCode: optional[Code[CodeKind.Type]];
    public const bases: slice[Code[CodeKind.Base]];
    public const fields: slice[FieldDeclInfo];
    public const methods: slice[FuncDeclInfo];
    public const variants: slice[VariantDeclInfo];
    public const attrs: slice[AttrInfo];
    public const resolvedType: optional[type];
}

public struct WrapFuncInfo {
    public const funcDecl: FuncDeclInfo;
    public const original: Code[CodeKind.Expr];
    public const argExprs: slice[Code[CodeKind.Expr]];
    public const originalCall: Code[CodeKind.Expr];
}

public struct DeclInfo {
    public const kind: MetaTarget;
    public const scope: DeclScope;
    public const name: string;
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isConst: bool;
    public const attrs: slice[AttrInfo];
    public const templateParams: slice[TemplateParamInfo];
    public const typeDecl: optional[TypeDeclInfo];
    public const funcDecl: optional[FuncDeclInfo];
    public const fieldDecl: optional[FieldDeclInfo];
    public const varDecl: optional[VarDeclInfo];
    public const targetType: optional[type];
    public const typeInfo: optional[TypeInfo];
    public const funcInfo: optional[FuncInfo];
    public const fieldInfo: optional[FieldInfo];
    public const varType: optional[type];
}

public struct TypeAugment {
    public var bases: Code[CodeKind.Base] = quote[CodeKind.Base] {};
    public var members: Code[CodeKind.TypeMember] = quote[CodeKind.TypeMember] {};
    public var topLevel: Code[CodeKind.Decl] = quote[CodeKind.Decl] {};
}

public struct InterfaceAugment {
    public var bases: Code[CodeKind.Base] = quote[CodeKind.Base] {};
    public var members: Code[CodeKind.InterfaceMember] = quote[CodeKind.InterfaceMember] {};
    public var topLevel: Code[CodeKind.Decl] = quote[CodeKind.Decl] {};
}

public struct FuncWrap {
    public var body: Code[CodeKind.Stmt];
    public var topLevel: Code[CodeKind.Decl] = quote[CodeKind.Decl] {};
}

public struct RuntimeTypeInfo {
    public func name(&const self) -> string {}
    public func kind(&const self) -> TypeKind {}
    public func size(&const self) -> usize {}
    public func align(&const self) -> usize {}
    public func baseType(&const self) -> optional[RuntimeTypeInfo] {}
    public func directInterfaces(&const self) -> slice[RuntimeTypeInfo] {}
    public func allInterfaces(&const self) -> slice[RuntimeTypeInfo] {}
    public func fields(&const self) -> slice[RuntimeFieldInfo] {}
    public func methods(&const self) -> slice[RuntimeMethodInfo] {}
    public func tagStorageIsSigned(&const self) -> optional[bool] {}
    public func variants(&const self) -> slice[RuntimeVariantInfo] {}
    public func tags(&const self) -> slice[RuntimeTagInfo] {}

    public func findField(&const self, name: &const string) -> optional[RuntimeFieldInfo] {}
    public func findMethod(&const self, name: &const string) -> optional[RuntimeMethodInfo] {}
    template[I: type]
    public func findMethod(&const self, name: &const string) -> optional[RuntimeMethodInfo] {}
    template[T: type]
    public func findTag(&const self) -> *const T {}
}

public struct RuntimeFieldInfo {
    public func name(&const self) -> string {}
    public func offset(&const self) -> usize {}
    public func size(&const self) -> usize {}
    public func align(&const self) -> usize {}
    public func fieldType(&const self) -> optional[RuntimeTypeInfo] {}
    public func isPublic(&const self) -> bool {}
    public func isConst(&const self) -> bool {}
    public func isMutable(&const self) -> bool {}
    public func isPacked(&const self) -> bool {}
    public func isRef(&const self) -> bool {}
    public func tags(&const self) -> slice[RuntimeTagInfo] {}

    template[T: type]
    public func findTag(&const self) -> *const T {}

    template[T: type]
    public func getPtr(&const self, obj: *const u8) -> *const T {}
    template[T: type]
    public func getMutPtr(&const self, obj: *u8) -> *T {}

    public func rawPtrConst(&const self, obj: *const u8) -> *const u8 {}
    public func rawPtrMut(&const self, obj: *u8) -> *u8 {}
}

public struct RuntimeMethodInfo {
    public func sourceInterface(&const self) -> optional[RuntimeTypeInfo] {}
    public func name(&const self) -> string {}
    public func isPublic(&const self) -> bool {}
    public func isStatic(&const self) -> bool {}
    public func isVirtual(&const self) -> bool {}
    public func paramCount(&const self) -> usize {}
    public func tags(&const self) -> slice[RuntimeTagInfo] {}

    template[T: type]
    public func findTag(&const self) -> *const T {}
}

public struct RuntimeVariantInfo {
    public func name(&const self) -> string {}
    public func isSigned(&const self) -> bool {}
    public func signedVal(&const self) -> i64 {}
    public func unsignedVal(&const self) -> u64 {}
    public func tags(&const self) -> slice[RuntimeTagInfo] {}

    template[T: type]
    public func findTag(&const self) -> *const T {}
}

public struct RuntimeTagInfo {
    public func name(&const self) -> string {}
    public func tagType(&const self) -> optional[RuntimeTypeInfo] {}
    public func rawData(&const self) -> *const u8 {}

    template[T: type]
    public func asPtr(&const self) -> *const T {}
}
