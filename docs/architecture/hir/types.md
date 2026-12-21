# `ink::hir` 规范类型、布局与分派表

- **源码路径**：`src/include/ink/hir/types.h`、`src/include/ink/hir/layout.h`、`src/lib/hir/`
- **关联规范**：[`type-builtin-scalar`](../../semantic/02-types-and-conversions.md#type-builtin-scalar)、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[`ffi-aot-vm-boundary`](../../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)、[`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)

---

### arch-hir-types

**规范类型表、目标布局与分派表（`TypeTable` 与 `LayoutTable`）** `[DONE]`

`TypeTable` 在编译会话内对所有规范类型做驻留去重（Interning），分配 32 位 `TypeId`。每次驻留或完成名义类型成员定型时，同步写入类型级固有传染标志（`IsComptimeOnly`、`IsUnmanaged`、`IsNonMovable`、`HasTrivialDrop`、`IsFfiSafe`、`HasInteriorMutability`、`IsOpaqueFfi`、`IsPlainUnion`）：
- **模块可见性敏感谓词不进入全局 `TypeFlags`**：类型是否可拷贝构造/可拷贝赋值受调用点所在模块对 `__copy__`/`__assign__` 及私有字段的可见性影响，其单一事实来源位于 [`ProtocolQueryCache`](../sema/query.md#arch-sema-query)，不在全局 `TypeFlags` 缓存 `IsNonCopyable`。
- **三层标志求解职责**：`IsOpaqueFfi` 在驻留无体外部 `struct`/`union` 时写入；`IsComptimeOnly`、`IsUnmanaged`、`IsNonMovable`、`HasTrivialDrop`、`HasInteriorMutability`、`IsPlainUnion` 在名义类型成员定型后由 [`TypeResolver::computeNominalTypeFlags`](../sema/types.md#arch-sema-type-resolve) 对**名义类型与复合类型联合依赖图**求不动点（先分层求解 `IsComptimeOnly`，再经直接基类边与字段边求解其余标志，避免经 `*B`/`slice[B]` 互相引用的名义类型 `A <-> B` 残留陈旧标志），并通过 `updateNominalFlags` 触发 `TypeTable::propagateFlagsFrom` 沿反向依赖邻接表以 BFS 向外更新所有已驻留复合类型（`*T`、`&T`、`slice[T]`、`array[T, N]`、`tuple[...]`、`func`、`Closure`）；`IsFfiSafe` 具有非单调边语义（如 `*Opaque` 合法、`array[T, 0]` 永不合法、C ABI 函数排除裸数组与 `IsNonMovable`），**严禁由 `propagateFlagsFrom` 传播**，专由 [`FfiValidator`](../sema/types.md#arch-sema-layout-ffi) 的 Tarjan SCC 共归纳计算并写回。

`LayoutTable` 将**逻辑名义类型元数据（`NominalTypeInfo`）**与**目标 ABI 字节布局（`TypeLayout`）**解耦存储：
- `NominalTypeInfo` 对**全部**具体名义类型（包含 [`IsComptimeOnly`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 结构体、类、接口、枚举与联合体）均在 Phase 2 填充，持有基类链接、`DirectParentInterfaces`（对 `interface` 存直接父接口，对 `struct`/`class`/`enum`/`union` 存直接实现接口，满足 [`reflect-interfaces`](../../semantic/10-reflection.md#reflect-interfaces) 区分 `directInterfaces` 与 `allInterfaces`）、枚举底层 `EnumTagType` 与按具体实例定型后的变体判别值表 `EnumVariants`（供泛型/非泛型枚举的 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)、`switch`、`cast` 与反射共享）、**按根基类到最派生层展平**的逻辑字段表 `Fields`（辅以 `DirectFieldStartIndex` 标记本层字段起点），以及带单态化上下文与用户/合成区分标记的生命周期方法链（`ResolvedMethodRef`）。
- Phase 2 为全部具体 `class` 填充 `VTableLayout`，供[编译期求值](../sema/comptime.md#arch-sema-comptime)和[代码生成](../codegen/emit.md#arch-codegen-globals)按槽索引访问[类虚方法](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)。`IsComptimeOnly` 类保留继承的逻辑槽位，不发射运行期虚表。`TypeLayout` 与 `InterfaceTableLayout` 仅对允许运行期表示的类型按 [`TargetContext`](../sema/session.md#arch-sema-target) 算出并持久化，供后端和求值器共用字段偏移、有效对齐与分派槽序。
- **实例签名**。在[泛型推导](../sema/generics.md#arch-sema-generics-deduce)确定传递模式并展开参数包后，按 [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward) 将每项的物理类型驻留为 `SemFuncSig::Params[i].Type`。`MutRef` 和 `ConstRef` 分别调用 `internReference(P, false)`、`internReference(P, true)`，`OwnedRvalue` 直接使用 `P`。形参槽、清理、[跨包签名](../inkmeta/schema.md#arch-inkmeta-interface)与 ABI 分类共用这一结果。推导和反射保留声明的逻辑形参及其修饰，`MonomorphKey::ForwardModes` 仍区分实例身份。
- **目标 ABI 查询**。`TypeTable::target()` 借出构造时绑定的只读目标，`LayoutTable` 和 [`AbiLowering`](../codegen/abi.md#arch-codegen-abi) 从同一张表取目标。[`HirBuilder`](builder.md#arch-hir-builder) 与后端调用 `usesIndirectSretReturn(Types.target(), Types, Layouts, Sig)`。有运行期 ABI 的签名按 `IsNonMovable` 返回或目标要求间接返回来决定 `sret`；无目标布局的纯编译期结果不查询物理布局，解释器直接使用逻辑结果槽。
- **装饰参数字节数**。`computeWin32ParamStackBytes` 为 [`FfiSymbolConflictChecker`](../sema/emission.md#arch-sema-emission)、[`SymbolMangler`](../sema/types.md#arch-sema-mangler) 和后端计算 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 所需的 `@N` / `@@N`。

```cpp
namespace ink::hir
{
    struct TypeId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const TypeId& Other) const noexcept = default;
    };

    struct DefId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t ModuleIndex = InvalidIndex;
            std::uint32_t LocalDefIndex = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return ModuleIndex != InvalidIndex && LocalDefIndex != InvalidIndex;
            }

            constexpr bool operator==(const DefId& Other) const noexcept = default;
    };

    struct ConstValId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const ConstValId& Other) const noexcept = default;
    };

    enum class SemTypeKind : std::uint8_t
    {
        Void,
        Bool,
        Char,
        Int,
        UInt,
        ISize,
        USize,
        Float32,
        Float64,
        ComptimeInt,
        ComptimeFloat,
        UntypedNullptr,
        String,
        MetaType,
        CodeFragment,
        Pointer,
        Reference,
        Slice,
        Array,
        Tuple,
        Function,
        Nominal,
        NominalInstance,
        Closure,
        Error,
    };

    enum class AbiKind : std::uint8_t
    {
        Ink,
        C,
        CDecl,
        StdCall,
        FastCall,
        VectorCall,
    };

    enum class ForwardMode : std::uint8_t
    {
        MutRef = 0,
        ConstRef = 1,
        OwnedRvalue = 2,
    };

    struct GenericArg
    {
            bool IsPack = false;
            bool IsValue = false;
            TypeId TypeArg;
            TypeId ValueType;
            ConstValId ValueArg;
            std::span<const GenericArg> PackElements;

            bool operator==(const GenericArg& Other) const noexcept;
            std::size_t hash() const noexcept;
    };

    // 经 TemplateInstantiator::internMonomorphKey 驻留后，CanonicalArgs（含嵌套 PackElements）
    // 与 ForwardModes 的底层切片均深拷贝存放于 HirArena，保证在整个 SemaSession 生命周期内稳定。
    // ParentInstance 指向外层泛型容器/函数/extend 实例键，支持多层嵌套泛型（如 Outer[T].Inner[U]、
    // Pick[Is...].select[Ts...]）与 TypeKey v1 逐层 L(A)/L(M) 编码。
    struct MonomorphKey
    {
            const MonomorphKey* ParentInstance = nullptr;
            DefId TemplateDef;
            std::span<const GenericArg> CanonicalArgs;
            std::span<const ForwardMode> ForwardModes;

            bool operator==(const MonomorphKey& Other) const noexcept;
            std::size_t hash() const noexcept;
    };

    struct MonomorphKeyHash
    {
            std::size_t operator()(const MonomorphKey& Key) const noexcept
            {
                return Key.hash();
            }
    };

    struct ResolvedMethodRef
    {
            DefId MethodDef;
            const MonomorphKey* InstanceKey = nullptr;

            constexpr bool valid() const noexcept
            {
                return MethodDef.valid();
            }

            constexpr bool operator==(const ResolvedMethodRef& Other) const noexcept = default;
    };

    struct SemFuncParam
    {
            // 展开后的物理形参类型。
            TypeId Type;
    };

    struct SemFuncSig
    {
            // #[noreturn] 属于函数声明与 HirFuncBody 属性，不参与规范 FuncType 驻留键（见 flow-noreturn、ffi-abi）。
            // ReceiverType 仅对具体实例方法有效（表达 self 类型，如 T、&T、&const T 或 *T）；自由函数、静态方法与独立 FuncType 保持无效 TypeId。
            // Params 始终仅包含非接收者形参，与 HirCallExpr::ParamToEvalOrderMap 的 0 基索引一致。
            AbiKind Abi = AbiKind::Ink;
            frontend::ast::FuncTypeSpelling Spelling = frontend::ast::FuncTypeSpelling::Func;
            bool IsCVariadic = false;
            TypeId ReceiverType;
            std::span<const SemFuncParam> Params;
            TypeId ReturnType;
    };

    enum class TypeFlags : std::uint16_t
    {
        None = 0,
        IsComptimeOnly = 1U << 0,
        IsUnmanaged = 1U << 1,
        IsNonMovable = 1U << 2,
        HasTrivialDrop = 1U << 3,
        IsFfiSafe = 1U << 4,
        HasInteriorMutability = 1U << 5,
        IsOpaqueFfi = 1U << 6,
        IsPlainUnion = 1U << 7,
    };

    struct FieldMeta
    {
            DefId FieldDef;
            TypeId OwnerType;
            core::Name Name = core::NAME_None;
            TypeId FieldType;
            std::uint64_t ExplicitAlign = 0;
            bool IsConst = false;
            bool IsRef = false;
            bool IsMutableAttr = false;
    };

    struct SemType
    {
            SemTypeKind Kind = SemTypeKind::Error;
            TypeFlags Flags = TypeFlags::None;
            std::uint16_t BitWidth = 0;
            bool IsConstQual = false; // Pointer/Reference: true 表示 const；Slice: true 表示只读 slice[T]，false 表示 mut_slice[T]（与 internSlice 的 IsMut 参数相反）
            bool IsComptimeLambda = false; // 仅 SemTypeKind::Closure 有效，标志传播时原样保留
            frontend::ast::CodeSlotKind CodeKind = frontend::ast::CodeSlotKind::Expr;
            TypeId ElementType;
            std::uint64_t ArrayCount = 0;
            std::span<const TypeId> TupleElements;
            const SemFuncSig* FuncSig = nullptr;
            DefId NominalDef; // Nominal/NominalInstance/Closure，以及引导期经 bindBuiltinStringDef / bindBuiltinSliceDefs 绑定的 String/Slice
            const MonomorphKey* InstanceKey = nullptr;
            std::span<const FieldMeta> ClosureCaptures;
    };

    struct EnumVariantMeta
    {
            DefId VariantDef;
            core::Name Name = core::NAME_None;
            bool IsSigned = false;
            std::uint64_t DiscriminantBits = 0; // 按 EnumTagType 宽度保存的补码/无符号位模式
    };

    struct NominalTypeInfo
    {
            TypeId Type;
            TypeId DirectBaseType;
            std::span<const TypeId> DirectParentInterfaces; // interface 存直接父接口；struct/class/enum/union 存按声明序排列的直接实现接口
            TypeId EnumTagType;
            std::span<const EnumVariantMeta> EnumVariants; // 具体 enum（含泛型枚举实例）按展开顺序排列的已定型变体判别值
            std::span<const FieldMeta> Fields; // 类按根基类到最派生层展平；struct/union 为本层字段
            std::uint32_t DirectFieldStartIndex = 0; // 本层直接声明字段在 Fields 中的起始下标
            std::span<const ResolvedMethodRef> CompleteInitHookChain;
            ResolvedMethodRef CopyCtor;
            ResolvedMethodRef CopyAssign;
            ResolvedMethodRef LayerDeinit;
            ResolvedMethodRef DropInPlace; // 指向本类型完整析构入口（!HasTrivialDrop、class 或实现接口的值类型有效）
            bool HasUserCopyCtor = false;
            bool HasUserCopyAssign = false;
            bool HasUserDeinit = false;
            bool HasSynthesizedCopyCtor = false;
            bool HasSynthesizedCopyAssign = false;
    };

    struct FieldLayout
    {
            DefId FieldDef;
            TypeId OwnerType;
            core::Name Name = core::NAME_None;
            TypeId FieldType;
            std::uint64_t ByteOffset = 0;
            std::uint64_t ByteSize = 0;
            std::uint64_t EffectiveAlign = 1;
            bool IsConst = false;
            bool IsRef = false;
            bool IsMutableAttr = false;
    };

    struct TypeLayout
    {
            TypeId Type;
            std::uint64_t ByteSize = 0;
            std::uint64_t ByteAlign = 1;
            bool IsPacked = false;
            bool IsReprC = false;
            TypeId EnumStorageType;
            std::span<const FieldLayout> Fields;
    };

    struct VTableLayout
    {
            TypeId ClassType;
            std::span<const ResolvedMethodRef> VirtualIntroDecls; // 与 MethodSlots 同下标，记录每槽首次引入的虚方法声明及泛型实例键（供跨包继承默认实参查表）
            std::span<const ResolvedMethodRef> MethodSlots; // 每槽的有效声明及泛型实例键
            std::span<const TypeId> ImplementedInterfaces;
    };

    struct InterfaceMethodSlotEntry
    {
            ResolvedMethodRef ImplMethod;
            bool IsClassVirtualSlot = false;
            std::uint32_t ClassVirtualSlotIndex = 0;
            bool IsAdoptedDefault = false;
            TypeId DefaultOriginInterface;
    };

    struct InterfaceTableLayout
    {
            TypeId ImplType;
            TypeId InterfaceType;
            std::span<const TypeId> DirectParentInterfaces;
            std::span<const InterfaceMethodSlotEntry> MethodImplSlots;
    };

    class TypeTable final
    {
        public:
            TypeTable(class HirArena& Arena, const target::TargetContext& Target);
            const target::TargetContext& target() const noexcept;

            TypeId builtinError() const noexcept;
            TypeId builtinVoid() const noexcept;
            TypeId builtinBool() const noexcept;
            TypeId builtinChar() const noexcept;
            TypeId builtinString() const noexcept;
            TypeId builtinMetaType() const noexcept;
            TypeId builtinComptimeInt() const noexcept;
            TypeId builtinComptimeFloat() const noexcept;
            TypeId builtinUntypedNullptr() const noexcept;
            TypeId builtinCodeFragment(frontend::ast::CodeSlotKind Kind) const noexcept;
            TypeId builtinInt(std::uint16_t Bits, bool IsSigned) const noexcept;
            TypeId builtinSizeInt(bool IsSigned) const noexcept;
            TypeId builtinFloat(std::uint16_t Bits) const noexcept;

            TypeId internPointer(TypeId Pointee, bool IsConst);
            TypeId internReference(TypeId Referent, bool IsConst);
            TypeId internSlice(TypeId Element, bool IsMut);
            TypeId internArray(TypeId Element, std::uint64_t Count);
            TypeId internTuple(std::span<const TypeId> Elements);
            TypeId internFunc(const SemFuncSig& Sig);
            TypeId internNominal(DefId Decl, TypeFlags InitialFlags);
            // 驻留键为 (NominalDef, &InstanceOrEnclosingKey)，可同时区分泛型名义类型实例与同一泛型函数内的多个非模板局部名义类型。
            TypeId internNominalInstance(DefId NominalDef, const MonomorphKey& InstanceOrEnclosingKey, TypeFlags InitialFlags);
            TypeId internClosure(DefId ClosureDef, const MonomorphKey* EnclosingInstance, std::span<const FieldMeta> Captures, const SemFuncSig& CallSig, bool IsComptimeLambda);

            // 引导期分别绑定 std.builtin 的 string 与泛型模板 slice / mut_slice 声明身份（internSlice 自动写入对应 NominalDef）。
            void bindBuiltinStringDef(DefId StringDecl) noexcept;
            void bindBuiltinSliceDefs(DefId SliceDecl, DefId MutSliceDecl) noexcept;
            void updateNominalFlags(TypeId NominalType, TypeFlags Flags) noexcept;
            void setFfiSafeFlag(TypeId Type, bool IsFfiSafe) noexcept; // 仅由 FfiValidator 写回，不触发 propagateFlagsFrom
            const SemType& get(TypeId Id) const noexcept;
            void cacheTypeKey(TypeId Id, std::vector<std::uint8_t> KeyBytes, std::uint64_t Hash64);
            std::span<const std::uint8_t> findCachedTypeKey(TypeId Id) const noexcept;
            std::uint64_t findCachedTypeKeyHash64(TypeId Id) const noexcept;

        private:
            // 仅传播结构单调标志（不含 IsFfiSafe）。
            void propagateFlagsFrom(TypeId RootType) noexcept;

            class HirArena& Arena;
            const target::TargetContext& Target;
            DefId BuiltinSliceDef;
            DefId BuiltinMutSliceDef;
            std::deque<SemType> Types;
            std::unordered_map<std::uint32_t, std::vector<TypeId>> DependentCompoundTypes;
            std::deque<std::vector<std::uint8_t>> CachedTypeKeys;
            std::deque<std::uint64_t> CachedTypeKeyHashes;
    };

    class LayoutTable final
    {
        public:
            explicit LayoutTable(const TypeTable& Types);

            void storeNominalInfo(TypeId Type, NominalTypeInfo Info);
            void storeLayout(TypeId Type, TypeLayout Layout);
            void storeClassVTable(TypeId ClassType, VTableLayout VTable);
            void storeInterfaceTable(TypeId ImplType, TypeId InterfaceType, InterfaceTableLayout ITable);

            const NominalTypeInfo* findNominalInfo(TypeId Type) const noexcept;
            const TypeLayout* findLayout(TypeId Type) const noexcept;
            const VTableLayout* findClassVTable(TypeId ClassType) const noexcept;
            const InterfaceTableLayout* findInterfaceTable(TypeId ImplType, TypeId InterfaceType) const noexcept;
            void invalidateType(TypeId Type) noexcept; // 供 QueryEngine::invalidateSubgraph 清除指定类型的布局、元数据、虚表与接口表缓存

        private:
            const target::TargetContext& Target;
            const TypeTable& Types;
            std::unordered_map<std::uint32_t, NominalTypeInfo> NominalInfos;
            std::unordered_map<std::uint32_t, TypeLayout> Layouts;
            std::unordered_map<std::uint32_t, VTableLayout> ClassVTables;
            std::unordered_map<std::uint64_t, InterfaceTableLayout> InterfaceTables;
    };

    bool usesIndirectSretReturn(const target::TargetContext& Target, const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept;

    std::uint32_t computeWin32ParamStackBytes(const target::TargetContext& Target, const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept;
} // namespace ink::hir
```
