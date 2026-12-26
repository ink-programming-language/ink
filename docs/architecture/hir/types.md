# `ink::hir` 规范类型、布局与分派表

- **源码路径**：`src/include/ink/hir/types.h`、`src/include/ink/hir/layout.h`、`src/lib/hir/`
- **关联规范**：[`type-builtin-scalar`](../../semantic/02-types-and-conversions.md#type-builtin-scalar)、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[`layout-struct-default`](../../semantic/09-layout-and-ffi.md#layout-struct-default)、[`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)

---

### arch-hir-types

**规范类型表、目标布局与分派表（`TypeTable` 与 `LayoutTable`）** `[DONE]`

驻留入口将类型种类及其规范组成投影为结构键。名义类型使用声明和已驻留的实例或外层实例身份，闭包保留各自声明身份，复合类型与函数类型按对应的规范组成逐项比较。用 `TypesByStructureHash` 缩小候选范围后仍逐项核对完整键，命中沿用编号，未命中按首次驻留顺序加入类型表。可更新的标志、布局及延迟计算的类型键字节不参与索引。测试强制散列同值、名义类型回填标志及两种转发模式。

`TypeTable` 在编译会话内对所有规范类型做驻留去重（Interning），分配 32 位 `TypeId`。每次驻留或完成名义类型成员定型时，同步写入类型级固有传染标志（`IsComptimeOnly`、`IsUnmanaged`、`IsNonMovable`、`HasTrivialDrop`、`IsFfiSafe`、`HasInteriorMutability`、`IsOpaqueFfi`、`IsPlainUnion`）：
- **模块可见性敏感的能力**。`isCopyConstructible`、`isCopyAssignable`、`isMoveAssignable` 等在[协议查询缓存](../sema/query.md#4-协议能力查询缓存protocolquerycache)区分查询模块，不缓存为全局 `TypeFlags`。调用点核验所选入口的可见性。[合成方法](../sema/types.md#arch-sema-nominal-hierarchy)访问子对象时沿用类型定义模块的权限。
- **三层标志求解职责**：`IsOpaqueFfi` 在驻留无体外部 `struct`/`union` 时写入；`IsComptimeOnly`、`IsUnmanaged`、`IsNonMovable`、`HasTrivialDrop`、`HasInteriorMutability`、`IsPlainUnion` 在名义类型成员定型后由 [`TypeResolver::computeNominalTypeFlags`](../sema/types.md#arch-sema-type-resolve) 对**名义类型与复合类型联合依赖图**求不动点（先分层求解 `IsComptimeOnly`，再经直接基类边与字段边求解其余标志，避免经 `*B`/`slice[B]` 互相引用的名义类型 `A <-> B` 残留陈旧标志），并通过 `updateNominalFlags` 触发 `TypeTable::propagateFlagsFrom` 沿反向依赖邻接表以 BFS 向外更新所有已驻留复合类型（`*T`、`&T`、`slice[T]`、`array[T, N]`、`tuple[...]`、`func`、`Closure`）；`IsFfiSafe` 仅由 [`FfiValidator`](../sema/query.md#3-ffi-安全资格指针环共归纳) 在布局完成后写回，不参与 `propagateFlagsFrom`。

**存储与借用**。`TypeTable` 的驻留入口和 `LayoutTable` 的各 `store` 入口在返回前把嵌套切片逐层复制到同一会话的 [`HirArena`](builder.md#arch-hir-builder)，已由该会话稳定持有的不可变切片和实例键可直接复用。查询栈、临时解码缓冲及其他会话的地址不得保留。替换记录或 `invalidateType` 使受影响项及其切片的旧借用失效，使用方重新查询。验收时销毁输入缓冲后检查方法槽和字段，失效后重算并改用新视图。

`LayoutTable` 将**逻辑名义类型元数据（`NominalTypeInfo`）**与**目标 ABI 字节布局（`TypeLayout`）**解耦存储：
- `NominalTypeInfo` 对**全部**具体名义类型（包含 [`IsComptimeOnly`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 结构体、类、枚举与联合体，以及[运行期接口](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self)）均在 Phase 2 填充，持有基类链接、`DirectParentInterfaces`（对 `interface` 存直接父接口，对 `struct`/`class`/`enum`/`union` 存直接实现接口，满足 [`reflect-interfaces`](../../semantic/10-reflection.md#reflect-interfaces) 区分 `directInterfaces` 与 `allInterfaces`）、枚举底层 `EnumTagType` 与按具体实例定型后的变体判别值表 `EnumVariants`（供泛型/非泛型枚举的 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)、`switch`、`cast` 与反射共享）、**按根基类到最派生层展平**的逻辑字段表 `Fields`（辅以 `DirectFieldStartIndex` 标记本层字段起点），以及带单态化上下文与用户/合成区分标记的生命周期方法链（`ResolvedMethodRef`）。
- Phase 2 为全部具体 `class` 填充 `VTableLayout`，供[编译期求值](../sema/comptime.md#arch-sema-comptime)和[代码生成](../codegen/emit.md#arch-codegen-globals)按槽索引访问[类虚方法](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)。`IsComptimeOnly` 类保留继承的逻辑槽位，不发射运行期虚表。`TypeLayout` 与 `InterfaceTableLayout` 仅对允许运行期表示的类型按 [`TargetContext`](../sema/session.md#arch-sema-target) 算出并持久化，供后端和求值器共用字段偏移、有效对齐与分派槽序。
- `requiresTargetLayout` 在类型定型后按[目标布局适用范围](../sema/types.md#arch-sema-layout-ffi)判断是否需要字节布局。需要时仍须另查 `findLayout` 是否已完成，不能用缓存缺失表示无布局。
- **实例签名**。在[泛型推导](../sema/generics.md#arch-sema-generics-deduce)确定传递模式并展开参数包后，按 [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward) 将每项的物理类型驻留为 `SemFuncSig::Params[i].Type`。`MutRef` 和 `ConstRef` 分别调用 `internReference(P, false)`、`internReference(P, true)`，`OwnedRvalue` 直接使用 `P`。形参槽、清理、[跨包签名](../inkmeta/schema.md#arch-inkmeta-interface)与 ABI 分类共用这一结果。推导和反射保留声明的逻辑形参及其修饰，`MonomorphKey::ForwardModes` 仍区分实例身份。
- **目标 ABI 查询**。`TypeTable::target()` 借出只读目标。符号修饰和 [LLVM 降低](../codegen/abi.md#arch-codegen-abi)用同一目标、具体 `SemFuncSig` 和已完成的布局调用下列查询。查询不创建 LLVM 类型，也不依赖 `ink::codegen`。
- **强制对齐**。布局器另存 `TypeLayout::RequiredAlign`，供[目标分类器](../codegen/abi.md#arch-codegen-abi)区分平台强制对齐和对象布局对齐 `ByteAlign`。在 Windows MSVC x86-32 的聚合布局中，取类型及实例字段显式指定的对齐、按值嵌入记录的强制对齐的最大值，数组沿元素类型递归，不沿指针递归。无额外要求时记 1。普通 `f64` 字段的自然对齐不构成强制要求。

- **协程句柄身份**。`TypeTable::bindTaskTemplate` 和 `bindGeneratorTemplate` 接收[语言项](../sema/session.md#arch-sema-task-items)核验过的声明，`isTaskInstance` 和 `isGeneratorInstance` 按该处的判据查询。布局器按[句柄布局](../../semantic/09-layout-and-ffi.md#layout-task)核验实例，供[参数分类](../codegen/abi.md#arch-codegen-task-abi)和[跨包重建](../inkmeta/schema.md#arch-inkmeta-async)共用。

#### 返回槽与物理返回方式

`usesIndirectSretReturn` 对无运行期布局的纯编译期结果和 `void` 返回 `false`。[编译期解释器](../sema/comptime.md#arch-sema-comptime)直接使用逻辑结果槽。C 系签名按 [`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi) 的边界读取[目标 ABI 分类结果](../codegen/abi.md#目标-abi-分类结果)中的返回传递方式，不因 Ink 侧构造钩子改变目标返回方式。以下判定只用于 Ink ABI。

1. `requiresInPlaceStorage` 按类型确定是否必须保留构造目标的地址。对 `IsNonMovable`、`class`、有用户构造器（`HasUserConstructor`）、有初始化钩子（`CompleteInitHookChain` 非空）或有自定义拷贝（`HasUserCopyCtor`）的类型保留地址。沿基类、按值实例字段（含联合体）、数组元素、元组分量和按值捕获递归，任一子对象需要保留时宿主也保留。指针与引用不追入目标。这覆盖[构造期间取字段地址](../../semantic/04-calls-and-lifecycle.md#init-definite)、[初始化钩子](../../semantic/04-calls-and-lifecycle.md#init-complete)与[自定义拷贝](../../semantic/03-memory-and-ownership.md#mem-struct-copy)。
2. 对聚合结果，`usesIndirectSretReturn` 读取[Ink 聚合物理分类](../codegen/abi.md#ink-聚合物理分类)的返回角色，仅 `IndirectSret` 返回 `true`。该查询不回调完整签名分类。标量直接返回。同一签名的声明、实现、间接调用与跨包调用使用同一判定，不依赖方法体是否可见。优化仅在可证明对[返回链](../../semantic/04-calls-and-lifecycle.md#drop-order)的可观察行为等价且不改变对外签名时才能消去物理槽。

#### 装饰参数字节数

[`TargetContext::decorateExternalSymbol`](../sema/session.md#arch-sema-target) 需要 `@N` 或 `@@N` 时，[符号冲突检查](../sema/emission.md#arch-sema-link-symbols)、[`SymbolMangler`](../sema/types.md#arch-sema-mangler) 和后端均取 `computeWin32ParamStackBytes` 的结果。无此后缀时返回有值的 0。

- 以 `SemFuncSig::Params` 中的声明形参（以及有效实例方法 `SemFuncSig::ReceiverType`）为单位，在 ABI 拆分、强制转换和间接传递之前求和。每项按目标 `TypeLayout::ByteSize` 单独向上圆整到 `Target.pointerByteWidth()` 的整数倍，含寄存器形参。隐藏 `sret` 不参与计数。
- 舍入和累计均用 `std::uint64_t`。先按余数计算需补的字节数，补齐、加入总和前分别检查加数不超过 `UINT64_MAX` 减当前值。任一步溢出或缺失布局、无效类型、不支持的调用约定时返回 `std::unexpected(ParamStackBytesError::...)`，终止本次修饰与分类，不截断、不回绕。源码和已发布清单分别走[目标能力失败路径](../sema/driver.md#arch-sema-target-failure)与[清单核验](../inkmeta/schema.md#arch-inkmeta-link)。
- 按值聚合始终计一次完整对象尺寸，即使实际拆为多项、以 `byval` 传递或只传调用方副本的地址。显式指针只计指针本身。该算法与[目标 Clang 的声明修饰](../../../src/third_party/llvm/clang/lib/AST/Mangle.cpp)一致，不能从 LLVM 形参类型或实占栈空间反推。
- 例如 Win64 `vectorcall` 的两个 `i8` 合计 `@@16`。12 字节结构按值间传时也为 `@@16`，改为显式指针则为 `@@8`。只取函数地址，验证四个各含 1 GiB 字节数组的按值结构形参产生 `big@@4294967296`，物理签名为四个副本指针。另以合成布局分别触发补齐和累计溢出。

```cpp
namespace ink::hir
{
    using TypeId = core::IndexId<struct TypeIdTag>;
    using ConstValId = core::IndexId<struct ConstValIdTag>;

    enum class Qualifier : std::uint8_t
    {
        Mut = 0,
        Const = 1,
    };

    enum class Signedness : std::uint8_t
    {
        Unsigned = 0,
        Signed = 1,
    };

    enum class GeneratorKind : std::uint8_t
    {
        Sync,
        Async,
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

            constexpr std::uint64_t packed() const noexcept
            {
                return (static_cast<std::uint64_t>(ModuleIndex) << 32U) | LocalDefIndex;
            }

            constexpr bool operator==(const DefId& Other) const noexcept = default;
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

    enum class GenericArgKind : std::uint8_t
    {
        Type = 0,
        Value = 1,
        Pack = 2,
    };

    struct GenericValueArg
    {
            TypeId ValueType;
            ConstValId ValueArg;

            constexpr bool operator==(const GenericValueArg& Other) const noexcept = default;
    };

    struct GenericArg
    {
            std::variant<TypeId, GenericValueArg, std::span<const GenericArg>> Payload{TypeId{}};

            static constexpr GenericArg makeType(TypeId Type) noexcept;
            static constexpr GenericArg makeValue(TypeId ValueType, ConstValId ValueArg) noexcept;
            static constexpr GenericArg makePack(std::span<const GenericArg> Elements) noexcept;

            constexpr GenericArgKind kind() const noexcept;
            constexpr bool isType() const noexcept;
            constexpr bool isValue() const noexcept;
            constexpr bool isPack() const noexcept;
            constexpr TypeId typeArg() const noexcept;
            constexpr TypeId valueType() const noexcept;
            constexpr ConstValId valueArg() const noexcept;
            constexpr std::span<const GenericArg> packElements() const noexcept;

            bool operator==(const GenericArg& Other) const noexcept;
            std::size_t hash() const noexcept;
    };

    // 经 TemplateInstantiator::internMonomorphKey 驻留后，CanonicalArgs（含嵌套 PackElements）
    // 与 ForwardModes 的底层切片均深拷贝存放于 HirArena，保证在整个 SemaSession 生命周期内稳定。
    // ParentInstance 指向外层泛型容器/函数/extend 实例键，支持多层嵌套泛型（如 Outer[T].Inner[U]、
    // Pick[Is...].select[Ts...]）与 TypeKey 逐层 L(A)/L(M) 编码。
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
        IsInterface = 1U << 8,
        IsClass = 1U << 9,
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
            ResolvedMethodRef MoveAssign;
            ResolvedMethodRef LayerDeinit;
            ResolvedMethodRef DropInPlace; // 指向本类型完整析构入口（!HasTrivialDrop、class 或实现接口的值类型有效）
            bool HasUserConstructor = false;
            bool HasUserCopyCtor = false;
            bool HasUserCopyAssign = false;
            bool HasUserMoveAssign = false;
            bool HasUserDeinit = false;
            bool HasSynthesizedCopyCtor = false;
            bool HasSynthesizedCopyAssign = false;
            bool HasSynthesizedMoveAssign = false;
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
            std::uint64_t RequiredAlign = 1;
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

    enum class ParamStackBytesError : std::uint8_t
    {
        UnsupportedCallingConvention,
        InvalidType,
        MissingLayout,
        Overflow,
    };

    class TypeTable final
    {
        public:
            TypeTable(HirArena& Arena, const target::TargetContext& Target);
            TypeTable(HirArena&, const target::TargetContext&&) = delete;
            const target::TargetContext& target() const noexcept;

            TypeId lookupBuiltin(std::string_view Name) const noexcept;
            static std::string_view builtinName(const SemType& Type) noexcept;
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
            TypeId builtinInt(std::uint16_t Bits, Signedness Sign) const noexcept;
            TypeId builtinSizeInt(Signedness Sign) const noexcept;
            TypeId builtinFloat(std::uint16_t Bits) const noexcept;

            TypeId internPointer(TypeId Pointee, Qualifier Qual);
            TypeId internReference(TypeId Referent, Qualifier Qual);
            TypeId internSlice(TypeId Element, Qualifier Qual);
            TypeId internArray(TypeId Element, std::uint64_t Count);
            TypeId internTuple(std::span<const TypeId> Elements);
            TypeId internFunc(const SemFuncSig& Sig);
            TypeId internNominal(DefId Decl, TypeFlags InitialFlags);
            std::optional<TypeId> findNominal(DefId Decl, const MonomorphKey* Instance = nullptr) const noexcept;
            void bindTaskTemplate(DefId Decl);
            bool isTaskInstance(TypeId Type) const noexcept;
            void bindGeneratorTemplate(DefId Decl, GeneratorKind Kind);
            bool isGeneratorInstance(TypeId Type, GeneratorKind Kind) const noexcept;
            const MonomorphKey* internMonomorphKey(const MonomorphKey& RawKey);
            const std::unordered_map<MonomorphKey, const MonomorphKey*, MonomorphKeyHash>& allInternedMonomorphKeys() const noexcept;
            // 驻留键为 (NominalDef, &InstanceOrEnclosingKey)，可同时区分泛型名义类型实例与同一泛型函数内的多个非模板局部名义类型。
            TypeId internNominalInstance(DefId NominalDef, const MonomorphKey& InstanceOrEnclosingKey, TypeFlags InitialFlags);
            TypeId internClosure(DefId ClosureDef, const MonomorphKey* EnclosingInstance, std::span<const FieldMeta> Captures, const SemFuncSig& CallSig, bool IsComptimeLambda);

            // 引导期分别绑定 std.builtin 的 string 与泛型模板 slice / mut_slice 声明身份（internSlice 自动写入对应 NominalDef）。
            void bindBuiltinStringDef(DefId StringDecl) noexcept;
            void bindBuiltinSliceDefs(DefId SliceDecl, DefId MutSliceDecl) noexcept;
            void updateNominalFlags(TypeId NominalType, TypeFlags Flags) noexcept;
            void setFfiSafeFlag(TypeId Type, bool IsFfiSafe) noexcept; // 仅由 FfiValidator 写回，不触发 propagateFlagsFrom
            std::uint64_t flagGeneration() const noexcept;
            std::vector<TypeId> collectDependentTypes(TypeId RootType) const;
            const SemType& get(TypeId Id) const noexcept;
            std::uint32_t typeCount() const noexcept;
            bool requiresTargetLayout(TypeId Type) const noexcept;
            // TypeKey 字节与 FNV-1a 哈希缓存按语义会话生命周期保存在 SemaSession 中，并与 QueryEngine 失效图同步清理。

        private:
            // 仅传播结构单调标志（不含 IsFfiSafe、IsInterface、IsClass、IsOpaqueFfi）。
            void propagateFlagsFrom(TypeId RootType) noexcept;

            HirArena& Arena;
            const target::TargetContext& Target;
            DefId BuiltinSliceDef;
            DefId BuiltinMutSliceDef;
            DefId TaskTemplateDef;
            DefId GeneratorTemplateDef;
            DefId AsyncGeneratorTemplateDef;
            std::deque<SemType> Types;
            std::unordered_map<std::size_t, std::vector<TypeId>> TypesByStructureHash;
            std::unordered_map<TypeId, std::vector<TypeId>> DependentCompoundTypes;
            std::unordered_map<MonomorphKey, const MonomorphKey*, MonomorphKeyHash> InternedMonomorphKeys;
            std::uint64_t FlagGeneration = 0U;
    };

    class LayoutTable final
    {
        public:
            LayoutTable(HirArena& Arena, const TypeTable& Types);

            void storeNominalInfo(TypeId Type, NominalTypeInfo Info);
            void storeLayout(TypeId Type, TypeLayout Layout);
            void storeClassVTable(TypeId ClassType, VTableLayout VTable);
            void storeInterfaceTable(TypeId ImplType, TypeId InterfaceType, InterfaceTableLayout ITable);

            const NominalTypeInfo* findNominalInfo(TypeId Type) const noexcept;
            const TypeLayout* findLayout(TypeId Type) const noexcept;
            const VTableLayout* findClassVTable(TypeId ClassType) const noexcept;
            const InterfaceTableLayout* findInterfaceTable(TypeId ImplType, TypeId InterfaceType) const noexcept;
            void invalidateLayout(TypeId Type);
            void invalidateType(TypeId Type) noexcept; // 清除指定类型的布局、元数据、虚表与接口表缓存
            void invalidateTypeAndDependents(TypeId Type); // 沿复合类型及按值名义依赖边级联清除受影响缓存
            std::uint64_t generation() const noexcept; // 包含本表写入/失效代数与 Types.flagGeneration()，供下游 CodeGen 缓存自动感知变化

        private:
            HirArena& Arena;
            const TypeTable& Types;
            std::uint64_t Generation = 0U;
            std::unordered_map<TypeId, NominalTypeInfo> NominalInfos;
            std::unordered_map<TypeId, TypeLayout> Layouts;
            std::unordered_map<TypeId, VTableLayout> ClassVTables;
            std::unordered_map<std::uint64_t, InterfaceTableLayout> InterfaceTables;
            std::unordered_map<TypeId, std::vector<TypeId>> NominalDependencies;
            std::unordered_map<TypeId, std::vector<TypeId>> NominalDependents;
    };

    bool requiresInPlaceStorage(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type) noexcept;

    std::optional<bool> usesIndirectSretReturn(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept;

    std::expected<std::uint64_t, ParamStackBytesError> computeWin32ParamStackBytes(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept;
} // namespace ink::hir
```
