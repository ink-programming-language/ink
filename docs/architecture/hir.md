# `ink::hir` 单层高层语义中间表示

### arch-hir

**单层定型与展开语义表示** `[DONE]`

Ink 的语法控制流完全结构化，无 `goto`、无 `switch` 分支贯穿、无异常栈展开，也不需要基于基本块控制流图的借用生命周期区域求解器。因此编译器不设独立的 CFG 级 MIR，仅在 [`AST`](../../src/include/ink/frontend/parser/parser.h) 与后端 LLVM IR 之间保留**单层定型与展开后的高层语义中间表示（`ink::hir`）**。

同一份 `HirFuncBody` 同时服务四个下游阶段：

1. **流敏感语义校验（`FlowAnalyzer`）**：在结构化语法树上执行前向数据流遍历，完成[构造器字段确定性初始化](../semantic/04-calls-and-lifecycle.md#init-definite)、[局部绑定移动状态](../semantic/03-memory-and-ownership.md#mem-raii-move)、条件清理标志 `DropFlag` 分配、[赋值写入模式选择](../semantic/03-memory-and-ownership.md#mem-raii-assign)与[`defer` 移动冲突检查](../semantic/04-calls-and-lifecycle.md#drop-order)。
2. **编译期解释执行（[`ComptimeEvaluator`](comptime.md#arch-sema-comptime)）**：直接在 `HirFuncBody` 上解释求值，完整保留静态类型、`union` 活跃字段、指针出处、槽位初始化位图与符号重定位，无需经过有损的底层机器字节码。
3. **跨包元数据持久化（[`EvalBody`](inkmeta.md#arch-inkmeta-bodies)）**：将可跨包求值的具体函数与方法序列化写入 `.inkmeta` 的 `Bodies` 分区，导入方仅在发生跨包 `comptime` 调用时按需反序列化回 `HirFuncBody`。
4. **LLVM IR 代码生成（[`LLVMCodeGen`](codegen.md#arch-codegen)）**：对非 [`IsComptimeOnly`](../semantic/08-comptime-and-metaprog.md#ct-only-types) 的具体函数直接降低为当前目标后端（`TargetBackend.AOT` 或 `TargetBackend.InkVM`）的 `llvm::Function`。

**进入 `ink::hir` 前已消除的语法结构**

| 源语法结构 | 进入 HIR 时的状态 | 规范依据 |
| --- | --- | --- |
| `comptime if`、`comptime for`、`SpliceDecl`、`SpliceStmt`、`$#(name)` | 已按具体实参求值并原位平铺展开，未命中分支不进入 HIR | [`gen-two-phase`](../semantic/07-generics.md#gen-two-phase)、[`ct-for`](../semantic/08-comptime-and-metaprog.md#ct-for) |
| 语句级 `comptime { ... }` 与局部 `comptime var` / `comptime const` | 语句块已在展开期执行完毕；运行期或后续调用读取到的值冻结为 `ConstValId` 快照节点，不重复执行展开块 | [`ct-eval-forms`](../semantic/08-comptime-and-metaprog.md#ct-eval-forms)、[`ct-var-scope`](../semantic/08-comptime-and-metaprog.md#ct-var-scope) |
| `@decorator`（含 `Wrap`） | 结构装饰器产物已注入宿主声明列表；`Wrap` 已拆分为外层包装函数与匿名私有原实现函数 | [`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order)、[`meta-decorator-slots`](../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) |
| 命名实参、默认参数表达式、重载与泛型推导 | 已按形参声明槽位对齐，保留[左到右求值顺序](../semantic/01-basic-concepts.md#basic-exec-order)，绑定到唯一具体 `DefId` 或单态化实例 | [`call-arg-syntax`](../semantic/04-calls-and-lifecycle.md#call-arg-syntax)、[`call-overload-viable`](../semantic/04-calls-and-lifecycle.md#call-overload-viable) |
| `for-in`、`0..n`、协议集合字面量、`?.`、`orelse`、运算符重载 | 已通过 [`WellKnownItems`](semantic.md#arch-sema-core-items) 与协议方法脱糖为显式临时槽、方法调用与结构化条件或循环 | [`iter-for-in`](../semantic/05-expressions-and-flow.md#iter-for-in)、[`op-optional-chain`](../semantic/05-expressions-and-flow.md#op-optional-chain) |
| 透明类型别名 `using` | 所有 HIR 节点仅持有展开透明别名后的规范 `TypeId` | [`type-alias-using`](../semantic/02-types-and-conversions.md#type-alias-using) |

[规范类型与布局](#arch-hir-types) · [模块、函数体与局部槽](#arch-hir-containers) · [结构化语句与清理链](#arch-hir-stmts) · [定型表达式与构造计划](#arch-hir-exprs) · [HIR 构造器](#arch-hir-builder)

---

#### arch-hir-types

**规范类型表、目标布局与分派表（`TypeTable` 与 `LayoutTable`）**

`TypeTable` 在编译会话内对所有规范类型做驻留去重（Interning），分配 32 位 `TypeId`。每次驻留时同步计算 [`IsComptimeOnly`](../semantic/08-comptime-and-metaprog.md#ct-only-types)、[`IsUnmanaged`](../semantic/03-memory-and-ownership.md#mem-unmanaged-def)、[`IsNonMovable`](../semantic/03-memory-and-ownership.md#mem-raii-move) 与非平凡析构标记。`LayoutTable` 按 [`TargetContext`](../../src/include/ink/target/target_context.h) 按需计算非 `IsComptimeOnly` 具体类型的字节布局、类虚表与静态接口表，保证 AOT、InkVM 与 `ComptimeEvaluator` 共享完全一致的偏移和槽序（见 [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)）。

```cpp
namespace ink::hir
{
    struct TypeId
    {
            std::uint32_t Index = InvalidIndex;
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }
    };

    struct DefId
    {
            std::uint32_t ModuleIndex = 0;
            std::uint32_t LocalDefIndex = 0;
    };

    struct ConstValId
    {
            std::uint32_t Index = 0xFFFF'FFFFU;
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
    };

    struct MonomorphKey
    {
            DefId TemplateDef;
            std::span<const GenericArg> CanonicalArgs;
            std::span<const ForwardMode> ForwardModes;
    };

    struct SemFuncParam
    {
            TypeId Type;
            frontend::ast::ParamModifierKind PassMode = frontend::ast::ParamModifierKind::None;
    };

    struct SemFuncSig
    {
            AbiKind Abi = AbiKind::Ink;
            frontend::ast::FuncTypeSpelling Spelling = frontend::ast::FuncTypeSpelling::Func;
            bool IsCVariadic = false;
            bool IsNoReturn = false;
            std::span<const SemFuncParam> Params;
            TypeId ReturnType;
    };

    enum class TypeFlags : std::uint16_t
    {
        None = 0,
        IsComptimeOnly = 1U << 0,
        IsUnmanaged = 1U << 1,
        IsNonMovable = 1U << 2,
        IsNonCopyable = 1U << 3,
        HasTrivialDrop = 1U << 4,
        IsFfiSafe = 1U << 5,
        HasInteriorMutability = 1U << 6,
        IsOpaqueFfi = 1U << 7,
    };

    struct SemType
    {
            SemTypeKind Kind = SemTypeKind::Error;
            TypeFlags Flags = TypeFlags::None;
            std::uint16_t BitWidth = 0;
            bool IsConstQual = false;
            frontend::ast::CodeSlotKind CodeKind = frontend::ast::CodeSlotKind::Expr;
            TypeId ElementType;
            std::uint64_t ArrayCount = 0;
            std::span<const TypeId> TupleElements;
            const SemFuncSig* FuncSig = nullptr;
            DefId NominalDef;
            const MonomorphKey* InstanceKey = nullptr;
    };

    struct FieldLayout
    {
            DefId FieldDef;
            core::Name Name = core::NAME_None;
            TypeId FieldType;
            std::uint64_t ByteOffset = 0;
            bool IsMutableAttr = false;
            bool IsBitwiseReadonly = false;
    };

    struct TypeLayout
    {
            TypeId Type;
            std::uint64_t ByteSize = 0;
            std::uint64_t ByteAlign = 1;
            bool IsPacked = false;
            bool IsReprC = false;
            TypeId EnumStorageType;
            TypeId DirectBaseType;
            std::span<const FieldLayout> Fields;
            std::span<const DefId> CompleteInitHookChain;
            DefId CopyCtorDef;
            DefId CopyAssignDef;
            DefId LayerDeinitDef;
    };

    struct VTableLayout
    {
            TypeId ClassType;
            std::span<const DefId> MethodSlots;
            std::span<const TypeId> ImplementedInterfaces;
    };

    struct InterfaceTableLayout
    {
            TypeId ImplType;
            TypeId InterfaceType;
            std::span<const TypeId> DirectParentInterfaces;
            std::span<const DefId> MethodImplSlots;
    };

    class TypeTable final
    {
        public:
            explicit TypeTable(const target::TargetContext& Target);

            TypeId builtinVoid() const noexcept;
            TypeId builtinBool() const noexcept;
            TypeId builtinChar() const noexcept;
            TypeId builtinString() const noexcept;
            TypeId builtinMetaType() const noexcept;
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
            TypeId internNominalInstance(const MonomorphKey& Key, TypeFlags InitialFlags);
            TypeId internClosure(DefId ClosureDef, const MonomorphKey* EnclosingInstance, std::span<const FieldLayout> Captures, const SemFuncSig& CallSig);

            const SemType& get(TypeId Id) const noexcept;
            std::span<const std::uint8_t> getOrBuildTypeKey(TypeId Id);

        private:
            const target::TargetContext& Target;
            std::vector<SemType> Types;
            std::vector<std::vector<std::uint8_t>> CachedTypeKeys;
    };

    class LayoutTable final
    {
        public:
            LayoutTable(const target::TargetContext& Target, const TypeTable& Types);

            std::expected<const TypeLayout*, core::Diagnostic> computeOrGetLayout(TypeId Type);
            const VTableLayout* getOrBuildClassVTable(TypeId ClassType);
            const InterfaceTableLayout* getOrBuildInterfaceTable(TypeId ImplType, TypeId InterfaceType);

        private:
            const target::TargetContext& Target;
            const TypeTable& Types;
            std::unordered_map<std::uint32_t, TypeLayout> Layouts;
            std::unordered_map<std::uint32_t, VTableLayout> ClassVTables;
            std::unordered_map<std::uint64_t, InterfaceTableLayout> InterfaceTables;
    };
} // namespace ink::hir
```

---

#### arch-hir-containers

**包、模块、函数体与局部槽位（`HirArena`、`HirModule`、`HirFuncBody`）**

`HirArena` 采用分块连续线性分配器（Bump-Pointer Arena）持有所有 `HirStmt`、`HirExpr` 和节点数组切片，所有节点平凡析构，随包编译会话一次性释放。

每个已完成检查的具体函数（普通函数、具体方法、单态化函数实例、Lambda 调用入口、`#[init]` 钩子及合成生命周期方法）对应一个 `HirFuncBody`。函数体内所有形参、局部变量、脱糖产生的语句级临时对象以及按引用返回链的隐式槽统一登记在 `LocalSlots` 表中；需要运行期条件清理的局部拥有绑定在 `DropFlags` 表中分配独立的布尔标志槽（见 [`arch-sema-hir-hooks`](semantic.md#arch-sema-hir-hooks)）。

```cpp
namespace ink::hir
{
    struct LocalSlotId
    {
            std::uint32_t Index = 0xFFFF'FFFFU;
    };

    struct DropFlagId
    {
            std::uint32_t Index = 0xFFFF'FFFFU;

            constexpr bool valid() const noexcept
            {
                return Index != 0xFFFF'FFFFU;
            }
    };

    struct CleanupScopeId
    {
            std::uint32_t Index = 0xFFFF'FFFFU;

            constexpr bool valid() const noexcept
            {
                return Index != 0xFFFF'FFFFU;
            }
    };

    enum class LocalSlotKind : std::uint8_t
    {
        Param,
        ReceiverSelf,
        SretTarget,
        CompleteTargetFlag,
        LocalVar,
        StmtTemporary,
        ScopeTemporary,
    };

    struct HirLocalSlot
    {
            LocalSlotId Id;
            LocalSlotKind Kind = LocalSlotKind::LocalVar;
            core::Name Name = core::NAME_None;
            TypeId Type;
            std::uint64_t ExplicitAlign = 0;
            bool IsMutable = false;
            bool IsReferenceBinding = false;
            DropFlagId DropFlag;
            core::SourceRange Span;
    };

    enum class CleanupActionKind : std::uint8_t
    {
        DropSlotUnconditional,
        DropSlotIfFlagged,
        DeferStmtBlock,
        RollbackClassVptrToBase,
    };

    struct HirCleanupAction
    {
            CleanupActionKind Kind = CleanupActionKind::DropSlotUnconditional;
            LocalSlotId TargetSlot;
            DropFlagId ConditionFlag;
            const class HirBlockStmt* DeferBody = nullptr;
            TypeId RollbackBaseClass;
            core::SourceRange Span;
    };

    struct HirCleanupScope
    {
            CleanupScopeId Id;
            CleanupScopeId Parent;
            bool IsLoopBodyScope = false;
            bool IsDeferBoundary = false;
            std::span<const HirCleanupAction> Actions;
    };

    struct HirFuncBody
    {
            DefId OwnerDef;
            const MonomorphKey* InstanceKey = nullptr;
            SemFuncSig Signature;
            bool IsComptimeOnly = false;
            bool UsesSretSlot = false;
            bool PassesCompleteObjectFlag = false;
            bool ReturnsPendingInitHookFlag = false;
            std::span<const HirLocalSlot> LocalSlots;
            std::uint32_t DropFlagCount = 0;
            std::span<const HirCleanupScope> CleanupScopes;
            const class HirBlockStmt* RootBlock = nullptr;
            core::SourceRange Span;
    };

    struct HirGlobalVar
    {
            DefId GlobalDef;
            const MonomorphKey* HostInstanceKey = nullptr;
            TypeId Type;
            std::uint64_t ExplicitAlign = 0;
            bool IsConst = false;
            bool HasInteriorMutability = false;
            bool IsLinkImport = false;
            bool IsLinkExport = false;
            AbiKind LinkAbi = AbiKind::Ink;
            core::Name ExternalSymbolName = core::NAME_None;
            ConstValId MaterializedInit;
    };

    struct HirInitHookEntry
    {
            DefId HookFuncDef;
            std::int32_t Priority = 0;
            std::uint32_t ExpandedOrder = 0;
    };

    class HirModule final
    {
        public:
            explicit HirModule(std::uint32_t ModuleId, std::string CanonicalPath);

            std::uint32_t moduleId() const noexcept;
            std::string_view canonicalPath() const noexcept;

            void addConcreteFunction(const HirFuncBody* Body);
            void addGlobalVar(const HirGlobalVar& Global);
            void addInitHook(const HirInitHookEntry& Hook);
            void addEmittedNominalType(TypeId ConcreteType);

            std::span<const HirFuncBody* const> functions() const noexcept;
            std::span<const HirGlobalVar> globals() const noexcept;
            std::span<const HirInitHookEntry> initHooks() const noexcept;
            std::span<const TypeId> nominalTypes() const noexcept;

        private:
            std::uint32_t ModuleIndex = 0;
            std::string CanonicalModulePath;
            std::vector<const HirFuncBody*> Functions;
            std::vector<HirGlobalVar> Globals;
            std::vector<HirInitHookEntry> InitHooks;
            std::vector<TypeId> NominalTypes;
    };
} // namespace ink::hir
```

---

#### arch-hir-stmts

**结构化语句与词法清理链（`HirStmt`）**

`HirStmt` 只保留运行时与编译期求值共用的最小结构化语句集：

| `HirStmtKind` | 语义与关键字段 |
| --- | --- |
| `Block` | 关联 `CleanupScopeId` 与按序排列的 `std::span<const HirStmt* const>`。正常到达块尾时按 `HirCleanupScope::Actions` 逆序执行清理动作 |
| `SlotInit` | 用右值表达式就地初始化 `LocalSlotId`；若该槽关联 `DropFlagId`，初始化完成后将其置为 `true` |
| `Assign` | 持有左值目标 `Lhs`、右值 `Rhs` 及 `FlowAnalyzer` 决定的 `AssignmentMode` |
| `Expr` | 求值独立表达式，在语句末尾按 [`escape-lifetime`](../semantic/03-memory-and-ownership.md#escape-lifetime) 逆序清理本语句挂载的 `StmtTemporary` 槽 |
| `SetDropFlag` | 显式置位或清零 `DropFlagId`；仅在绑定首次初始化、重建赋值完成或 `move(x)` 移出绑定时生成，显式 `__deinit__`、`ptrTake` 与 `new[&x]` 不生成该语句 |
| `If` | 条件表达式 `Cond`、`ThenBlock` 与可选 `ElseBlock` |
| `Switch` | 判别值 `Scrutinee`、标记是否为 `string` 内容匹配、各分支常量值列表及独立 `HirBlockStmt*` 分支体、可选 `DefaultBlock` |
| `While` / `DoWhile` | 循环外围 `OuterScope`、循环条件 `Cond` 与循环体 `BodyBlock`（自建 `IsLoopBodyScope = true` 的内层清理作用域） |
| `ForClassic` | 外围 `InitScope`、可选 `Cond`、循环体 `BodyBlock`（含当轮清理作用域）与独立 `StepBlock`。`BodyBlock` 内的 `continue` 先清理 `BodyBlock` 作用域再进入 `StepBlock` |
| `Return` | 记录当前点 `FromScope`、可选返回值表达式 `Value`，以及 `IsDirectSretConstruct` 标记（区分直接在 `sret` 返回槽就地构造与搬移已执行过 `__init__` 的局部对象） |
| `Break` / `Continue` | 记录当前点 `FromScope` 与目标循环或 `switch` 的 `TargetScope`。执行器与代码生成器均沿父链从 `FromScope` 逆序执行清理直至 `TargetScope`（不含 `TargetScope` 自身） |
| `DeferReg` | 标记某条 `HirCleanupAction`（`DeferStmtBlock`）在当前语句位置正式激活；在此点之前的提前退出不执行该 `defer` |
| `Unreachable` | 置于发散调用或静态不可达路径末尾，对应 `ComptimeEvaluator` 内部断言与 LLVM `unreachable` |

```cpp
namespace ink::hir
{
    enum class HirStmtKind : std::uint8_t
    {
        Block,
        SlotInit,
        Assign,
        Expr,
        SetDropFlag,
        If,
        Switch,
        While,
        DoWhile,
        ForClassic,
        Return,
        Break,
        Continue,
        DeferReg,
        Unreachable,
    };

    enum class AssignmentMode : std::uint8_t
    {
        FirstOrRebuildInit,
        CustomCopyAssign,
        DropThenMoveReplace,
        ConditionalDropThenMoveReplace,
        TrivialBitwiseStore,
        UnalignedPackedScalarOp,
    };

    class HirStmt
    {
        public:
            constexpr HirStmtKind kind() const noexcept
            {
                return Kind;
            }

            constexpr core::SourceRange span() const noexcept
            {
                return Span;
            }

        protected:
            constexpr HirStmt(HirStmtKind Kind, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Span(Span)
            {
            }

        private:
            HirStmtKind Kind;
            core::SourceRange Span;
    };

    class HirBlockStmt final : public HirStmt
    {
        public:
            CleanupScopeId Scope;
            std::span<const HirStmt* const> Statements;
    };

    class HirAssignStmt final : public HirStmt
    {
        public:
            AssignmentMode Mode = AssignmentMode::TrivialBitwiseStore;
            const class HirExpr* Target = nullptr;
            const class HirExpr* Value = nullptr;
            DefId CopyAssignMethod;
            DropFlagId TargetDropFlag;
            frontend::ast::AssignOpKind PackedScalarCompoundOp = frontend::ast::AssignOpKind::Assign;
    };

    class HirReturnStmt final : public HirStmt
    {
        public:
            CleanupScopeId FromScope;
            const class HirExpr* Value = nullptr;
            bool IsDirectSretConstruct = false;
    };

    class HirJumpStmt final : public HirStmt
    {
        public:
            CleanupScopeId FromScope;
            CleanupScopeId TargetScope;
            std::uint32_t TargetLoopId = 0;
    };
} // namespace ink::hir
```

---

#### arch-hir-exprs

**定型表达式、地点分类与两阶段构造计划（`HirExpr`）**

每个 `HirExpr` 节点头部统一携带四个语义不变量：规范类型 `Type`（`TypeId`）、[地点分类](../semantic/03-memory-and-ownership.md#place-category) `Category`（`MutablePlace` / `ConstPlace` / `Rvalue`）、[打包结构体未对齐传播标记](../semantic/09-layout-and-ffi.md#layout-packed) `IsUnalignedPacked` 以及 `Span`。

**两阶段构造计划（`ConstructPlan`）**

按 [`arch-sema-construction`](semantic.md#arch-sema-construction)，所有聚合构造、合成拷贝、自定义 `__copy__` 和 `new` / `new[ptr]` 均以显式目标槽为写入目的地，并用 `ConstructTargetKind` 区分**完整对象**与**基类子对象**：

- `TargetKind == CompleteObject` 时：先在目标槽完成 `__construct__` 或逐字段/逐分量初始化；若类型为 `class`，立刻写入目标类型的静态虚表指针；最后按基类到派生类的顺序逐一调用 `TypeLayout::CompleteInitHookChain` 中的 `__init__` 钩子。
- `TargetKind == BaseSubobject` 时（即 `super(...)` 调用或基类子对象拷贝）：仅向基类前缀区间写入字段，不提前把 `vptr` 锁死在派生类或执行独立完成链，将最终 `vptr` 安装和待执行的 `__init__` 钩子统一交由外层完整对象的 `ConstructPlan` 收尾。若基类自定义 `__copy__` 内部存在直接构造与搬移已就绪局部值两条返回分支，通过 `HirFuncBody::ReturnsPendingInitHookFlag` 返回布尔状态决定外层是否补调基类 `__init__`。

```cpp
namespace ink::hir
{
    enum class PlaceCategory : std::uint8_t
    {
        MutablePlace,
        ConstPlace,
        Rvalue,
    };

    enum class HirExprKind : std::uint8_t
    {
        ConstVal,
        SlotRef,
        GlobalRef,
        FuncRef,
        FieldAccess,
        TupleElement,
        ArrayOrSliceIndex,
        SliceRange,
        Deref,
        AddressOf,
        MoveSlot,
        UnaryArith,
        BinaryArith,
        ShortCircuitLogical,
        Cast,
        Call,
        Construct,
        HeapNew,
        PlacementNew,
        HeapDelete,
        PtrTake,
        MakeClosure,
        Conditional,
        StmtExpr,
    };

    enum class HirCastKind : std::uint8_t
    {
        IntExtendOrTrunc,
        FloatExtendOrTrunc,
        IntToFloat,
        FloatToInt,
        PtrBitCast,
        ConstQualCast,
        ClassPtrOrRefUpcast,
        ClassValueSliceCopy,
        MakeInterfaceFatPtr,
        ParentInterfaceUpcast,
        DynamicTypeTestIs,
        DynamicCastPtr,
        FuncPtrToFuncValue,
        EraseClosureToFuncValue,
        ArrayToSliceView,
    };

    enum class HirCallDispatchKind : std::uint8_t
    {
        DirectStatic,
        ClassVirtualSlot,
        InterfaceVirtualSlot,
        IndirectTwoSlotFunc,
        IndirectSingleSlotFuncPtr,
        CompilerIntrinsic,
    };

    enum class ConstructTargetKind : std::uint8_t
    {
        CompleteObject,
        BaseSubobject,
    };

    enum class ConstructInitKind : std::uint8_t
    {
        UserConstructorCall,
        AggregateFieldList,
        ActiveUnionField,
        SynthesizedMemberwiseCopy,
        UserCopyCtorCall,
        ArrayElementsOrRepeat,
    };

    struct ConstructPlan
    {
            ConstructTargetKind TargetKind = ConstructTargetKind::CompleteObject;
            ConstructInitKind InitKind = ConstructInitKind::AggregateFieldList;
            TypeId ConstructedType;
            DefId SelectedCtorOrCopyDef;
            std::uint32_t ActiveUnionFieldIndex = 0;
            bool InstallTargetVptr = false;
            std::span<const DefId> InitHooksToRun;
    };

    class HirExpr
    {
        public:
            constexpr HirExprKind kind() const noexcept
            {
                return Kind;
            }

            constexpr TypeId type() const noexcept
            {
                return ExprType;
            }

            constexpr PlaceCategory category() const noexcept
            {
                return Category;
            }

            constexpr bool isUnalignedPacked() const noexcept
            {
                return IsUnalignedPacked;
            }

            constexpr core::SourceRange span() const noexcept
            {
                return Span;
            }

        protected:
            constexpr HirExpr(HirExprKind Kind, TypeId ExprType, PlaceCategory Category, bool IsUnalignedPacked, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Category(Category),
                  IsUnalignedPacked(IsUnalignedPacked),
                  ExprType(ExprType),
                  Span(Span)
            {
            }

        private:
            HirExprKind Kind;
            PlaceCategory Category;
            bool IsUnalignedPacked;
            TypeId ExprType;
            core::SourceRange Span;
    };

    class HirCallExpr final : public HirExpr
    {
        public:
            HirCallDispatchKind Dispatch = HirCallDispatchKind::DirectStatic;
            DefId DirectCallee;
            const MonomorphKey* CalleeInstance = nullptr;
            std::uint32_t VirtualSlotIndex = 0;
            TypeId TargetInterfaceType;
            const HirExpr* IndirectCalleeOrReceiver = nullptr;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;
            LocalSlotId SretDestSlot;
            ConstructTargetKind SretTargetKind = ConstructTargetKind::CompleteObject;
    };

    class HirConstructExpr final : public HirExpr
    {
        public:
            ConstructPlan Plan;
            LocalSlotId DestinationSlot;
            const HirExpr* PlacementAddress = nullptr;
            std::span<const HirExpr* const> FieldOrCtorArgs;
    };
} // namespace ink::hir
```

> [!NOTE]
> `HirCallExpr` 同时保留求值顺序列表 `OrderedEvalArgs` 与形参槽映射表 `ParamToEvalOrderMap`：命名实参在源码中写成 `f(b = expr1(), a = expr2())` 时，`expr1()` 先求值并存入临时槽，`expr2()` 后求值，最终按声明顺序 `(a, b)` 传入被调函数，在 `ComptimeEvaluator` 与 `LLVMCodeGen` 中严格保持 [`basic-exec-order`](../semantic/01-basic-concepts.md#basic-exec-order)。

---

#### arch-hir-builder

**HIR 构造器（`HirBuilder`）**

`HirBuilder` 封装 `HirArena` 节点分配、局部槽与清理作用域栈维护，同时供前端语义脱糖（`TypeChecker`）与元数据反序列化（[`InkMetaLoader`](inkmeta.md#arch-inkmeta-bodies)）复用，确保从源码构建的 `HirFuncBody` 与从 `.inkmeta` 恢复的 `HirFuncBody` 具有完全相同的内存结构。

```cpp
namespace ink::hir
{
    class HirArena final
    {
        public:
            HirArena() = default;
            ~HirArena();

            HirArena(const HirArena&) = delete;
            HirArena& operator=(const HirArena&) = delete;

            void* allocateBytes(std::size_t Size, std::size_t Align);

            template <typename NodeType, typename... ArgTypes>
            NodeType* create(ArgTypes&&... Args);

            template <typename ElemType>
            std::span<const ElemType> copySlice(std::span<const ElemType> Elements);

        private:
            struct Chunk
            {
                    std::unique_ptr<std::byte[]> Memory;
                    std::size_t Capacity = 0;
                    std::size_t Used = 0;
            };

            std::vector<Chunk> Chunks;
    };

    class HirBuilder final
    {
        public:
            HirBuilder(HirArena& Arena, TypeTable& Types, LayoutTable& Layouts);

            void beginFunction(DefId OwnerDef, const MonomorphKey* InstanceKey, const SemFuncSig& Signature, bool IsComptimeOnly, core::SourceRange Span);
            LocalSlotId allocateSlot(LocalSlotKind Kind, core::Name Name, TypeId Type, bool IsMutable, bool IsRef, std::uint64_t ExplicitAlign, core::SourceRange Span);
            DropFlagId allocateDropFlagForSlot(LocalSlotId Slot);

            CleanupScopeId pushCleanupScope(CleanupScopeId Parent, bool IsLoopBody, bool IsDeferBoundary);
            void registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action);

            const HirExpr* buildConstVal(ConstValId Value, TypeId Type, core::SourceRange Span);
            const HirExpr* buildSlotRef(LocalSlotId Slot, TypeId Type, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildFieldAccess(const HirExpr* Base, std::uint32_t FieldIndex, TypeId FieldType, PlaceCategory Category, bool PropagatePackedUnaligned, core::SourceRange Span);
            const HirExpr* buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId TargetType, core::SourceRange Span);
            const HirExpr* buildCall(const HirCallExpr& Descriptor);
            const HirExpr* buildConstruct(const ConstructPlan& Plan, LocalSlotId DestSlot, const HirExpr* PlacementAddr, std::span<const HirExpr* const> Args, core::SourceRange Span);

            const HirBlockStmt* buildBlock(CleanupScopeId Scope, std::span<const HirStmt* const> Statements, core::SourceRange Span);
            const HirStmt* buildSlotInit(LocalSlotId Slot, const HirExpr* InitValue, core::SourceRange Span);
            const HirStmt* buildAssign(AssignmentMode Mode, const HirExpr* Target, const HirExpr* Value, DefId CopyAssignDef, DropFlagId Flag, core::SourceRange Span);
            const HirStmt* buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceRange Span);
            const HirStmt* buildIf(const HirExpr* Cond, const HirBlockStmt* ThenBlock, const HirBlockStmt* ElseBlock, core::SourceRange Span);
            const HirStmt* buildForClassic(CleanupScopeId InitScope, const HirExpr* Cond, const HirBlockStmt* BodyBlock, const HirBlockStmt* StepBlock, std::uint32_t LoopId, core::SourceRange Span);
            const HirStmt* buildReturn(CleanupScopeId FromScope, const HirExpr* Value, bool IsDirectSretConstruct, core::SourceRange Span);
            const HirStmt* buildBreakOrContinue(bool IsContinue, CleanupScopeId FromScope, CleanupScopeId TargetScope, std::uint32_t TargetLoopId, core::SourceRange Span);

            const HirFuncBody* finishFunction(const HirBlockStmt* RootBlock);

        private:
            HirArena& Arena;
            TypeTable& Types;
            LayoutTable& Layouts;
            std::vector<HirLocalSlot> PendingSlots;
            std::uint32_t PendingDropFlags = 0;
            std::vector<std::vector<HirCleanupAction>> PendingScopeActions;
            std::vector<HirCleanupScope> PendingScopes;
    };
} // namespace ink::hir
