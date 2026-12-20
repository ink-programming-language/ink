# 编译期求值器与元编程实现

### arch-sema-comptime

**`ComptimeEvaluator` 资源配置、指针出处模型与跨期物化** `[DONE]`

`ComptimeEvaluator` 直接在单层定型的 [`hir::HirFuncBody`](hir.md#arch-hir-containers) 与 [`hir::HirExpr`](hir.md#arch-hir-exprs) 上解释求值，不经过有损的底层机器字节码。这使普通函数、泛型实例、`comptime func` 与 `@decorator` 共用同一套解释引擎，在精确执行路径上拦截编译期禁止操作与内存违约。

下表给出[编译期资源](../semantic/08-comptime-and-metaprog.md#ct-limits-io)和[模板递归实例化](../semantic/07-generics.md#gen-packs-and-value-params)的上限配置。各项均计划加入 [`config.def`](../../src/include/ink/core/config/config.def)，当前构建尚未提供。

| 计划配置项 | 对应计数器 |
| --- | --- |
| `ComptimeMaxSteps` | 解释器执行步数 |
| `ComptimeMaxCallDepth` | 解释器调用深度 |
| `ComptimeMaxHeapBytes` | 存活堆分配的目标 ABI 字节数 |
| `ComptimeMaxHeapSlots` | 存活堆分配的纯编译期逻辑槽数 |
| `TemplateMaxInstantiationDepth` | 模板递归实例化深度 |

物化资格、静态子偏移和求值结束时的检查见 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize)。`ValueMaterializer` 按目标落位类别（`ReadonlyShared` 或 `OwnedTargetSlot`）校验类型准入与实际值，在解释器执行统一 [`drop-order`](../semantic/04-calls-and-lifecycle.md#drop-order) 清理和堆泄漏检查前提取与 `ComptimeAllocTable` 脱钩的静态常量快照 `ConstValId`，无需为顶层结果槽豁免编译期析构。解释器围绕以下核心数据结构运行：

- **分配账本（`ComptimeAllocTable`）**。为每个 `ComptimeLocal` 和 `ComptimeHeap` 分配块记录 `{ElemType, Cap, InitBitmap, GenerationTable, ActiveUnionFields, IsFreed, IsReadonly}`。`InitBitmap` 跟踪各槽位及构造期子字段的初始化状态，求值帧 `ComptimeFrame` 另存[局部绑定的清理状态](../semantic/04-calls-and-lifecycle.md#drop-order)与 `DropFlag` 布尔值。堆分配按元素是否为 [`IsComptimeOnly`](../semantic/08-comptime-and-metaprog.md#ct-only-types) 分别选用 `LiveHeapSlots` 或 `LiveHeapBytes` 计数器，在 `new` / `allocBuffer` 与 `delete` / `freeBuffer` 时校验上限并增减容量，不调用用户的 [`#[globalAllocator]`](../semantic/03-memory-and-ownership.md#mem-new-delete)。构造期间的字段状态与 `InitBitmap` 的更新见 [`arch-sema-construction`](semantic.md#arch-sema-construction)。
- **带出处的指针（`ConstPtrVal`）**。保存 `{OriginKind, TargetId, Position, BorrowChain, IsReadonly}`。
  - `OriginKind` 在常数时间内区分账本分配（`ComptimeLocal` / `ComptimeHeap`）、`Null`、[`StaticGlobal(G)`](semantic.md#arch-sema-session)、`FunctionSym(DefId, InstanceKey)`、编译期只读物化副本和静态只读字节序列。
  - `Position` 对有目标布局的存储使用 `ByteOffset`，元素步幅取自[目标对象尺寸](../semantic/09-layout-and-ffi.md#layout-struct-default)。对纯编译期存储使用 [`ct-slot-addressing`](../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) 中的子对象路径 `SubobjectPath` 和槽下标 `SlotIndex`。访问纯编译期槽内嵌的有布局子对象时，同时保留路径、槽下标与子对象内部的 `InnerByteOffset`。
  - **借用有效性**。`BorrowChain` 为子对象借用保留沿途各级对象的寿命代数 `Generation`（含联合体活跃字段切换代数），配合槽位身份和 `InitBitmap` 检查 [`escape-lifetime`](../semantic/03-memory-and-ownership.md#escape-lifetime) 与 [`union` 活跃字段](../semantic/03-memory-and-ownership.md#mem-union-pod)。每次解引用、原地构造或通过切片访问元素前校验整条代数链，避免槽位显式析构重建或地址复用后继续接受旧借用。寿命代数不参与地址判等，也不写入物化后的运行期指针。
- **符号与反射句柄**。函数入口、静态全局变量和只读字节序列在解释器中直接以类型化符号句柄表示，严禁把编译器宿主内存地址解释为 Ink 指针。运行期反射句柄单独表示为 `RuntimeTypeInfoVal(TypeId)`。段选择与重定位见 [`arch-sema-hir-hooks`](semantic.md#arch-sema-hir-hooks)。
- **内置类型的字段访问**。解释器按[切片](../std/builtin.md#切片)和[字符串](../std/string.md#字节视图)的声明向方法体提供字段值。切片的 `data` 保留 `ConstPtrVal` 的来源与起点，`count` 为当前视图长度。字符串的 `data` 指向解释器账本可读的 UTF-8 字节序列，`taggedLen` 按[目标位宽和存储种类](../semantic/09-layout-and-ffi.md#layout-pointer-abi)编码。物化仍按[各类型专用规则](../semantic/08-comptime-and-metaprog.md#ct-materialize)生成符号和重定位。
- **双槽函数值的解释器表示**。按 [`closure-fn-value`](../semantic/04-calls-and-lifecycle.md#closure-fn-value) 的内联与堆存储划分，内联保存的载荷直接存于 `ComptimeValue`（`ClosureEnvPtr` 为 `Null`），走堆分配的捕获闭包分配在 `ComptimeHeap`（计入 `LiveHeapBytes`）并由 `ClosureEnvPtr` 引用。
- **增量缓存与外部文件依赖**。`.inkmeta` 为跨包求值保存所需的静态初值、符号身份及依赖信息。复用初值前校验其声明类型、初始化器、执行过的函数体和实际读取的初值等传递依赖；若缓存函数求值结果，命中时仍须按当前上下文检查并登记该调用实际读取的静态初值。对实际执行的 [`readFile` 和 `readFileBytes`](../semantic/08-comptime-and-metaprog.md#ct-limits-io)，在所属模块的外部文件依赖表中登记原始路径、解析基准、路径解析结果和读取结果（含返回无值的调用及成功解析时的规范路径）。发生越界访问或有副作用的 I/O 时，该模块默认不能直接复用纯编译缓存。复用前按原基准重新解析路径，复查沙箱、读取权限和文件内容；文件创建、删除、内容或权限变化、符号链接改指均使对应依赖失效，须重新求值。

```cpp
namespace ink::sema
{
    enum class PtrOriginKind : std::uint8_t
    {
        Null,
        ComptimeLocal,
        ComptimeHeap,
        StaticGlobal,
        FunctionSym,
        ComptimeReadonlyCopy,
        StaticReadonlyBytes,
    };

    struct BorrowGenerationHop
    {
            std::uint32_t AllocId = 0;
            std::uint32_t SubobjectOrdinal = 0;
            std::uint64_t ExpectedGeneration = 0;
    };

    struct PtrPosition
    {
            bool UsesLogicalSlot = false;
            std::uint64_t ByteOffset = 0;
            std::uint64_t SlotIndex = 0;
            std::span<const std::uint32_t> SubobjectPath;
            std::uint64_t InnerByteOffset = 0;
    };

    struct ConstPtrVal
    {
            PtrOriginKind Origin = PtrOriginKind::Null;
            std::uint32_t AllocOrBlobId = 0;
            hir::DefId TargetSymbolDef;
            const hir::MonomorphKey* TargetInstance = nullptr;
            PtrPosition Position;
            std::span<const BorrowGenerationHop> BorrowChain;
            bool IsReadonly = true;
    };

    enum class ComptimeValueKind : std::uint8_t
    {
        Uninitialized,
        Void,
        Bool,
        Char,
        Integer,
        Float64,
        String,
        MetaType,
        CodeFragment,
        RuntimeTypeInfoVal,
        Pointer,
        SliceView,
        FuncValue,
        Aggregate,
        Union,
    };

    struct ComptimeValue
    {
            ComptimeValueKind Kind = ComptimeValueKind::Uninitialized;
            hir::TypeId Type;
            core::IntegerBits IntBits;
            double FloatBits = 0.0;
            std::uint32_t StringOrFragmentId = 0;
            hir::TypeId MetaTypePayload;
            ConstPtrVal PtrPayload;
            std::uint64_t SliceLen = 0;
            ConstPtrVal ClosureEnvPtr;
            hir::TypeId DynamicClassType;
            std::uint32_t ActiveUnionFieldIndex = 0xFFFF'FFFFU;
            std::vector<ComptimeValue> Elements;
    };

    struct ComptimeAllocBlock
    {
            std::uint32_t AllocId = 0;
            PtrOriginKind Origin = PtrOriginKind::ComptimeLocal;
            hir::TypeId ElementType;
            std::uint64_t Capacity = 0;
            bool IsLogicalSlotStorage = false;
            bool IsReadonly = false;
            bool IsFreed = false;
            std::vector<bool> InitBitmap;
            std::vector<std::uint64_t> SlotGenerations;
            std::vector<ComptimeValue> Slots;
            core::SourceRange AllocSpan;
    };

    class ComptimeAllocTable final
    {
        public:
            ComptimeAllocTable(std::uint64_t MaxHeapBytes, std::uint64_t MaxHeapSlots);

            std::uint32_t allocateLocalSlot(hir::TypeId Type, bool IsReadonly, core::SourceRange Span);
            std::expected<std::uint32_t, core::Diagnostic> allocateHeapBlock(hir::TypeId ElemType, std::uint64_t Count, std::uint64_t ElemByteSize, bool IsComptimeOnlyElem, core::SourceRange Span);
            std::optional<core::Diagnostic> freeHeapBlock(std::uint32_t AllocId, bool IsArrayBuffer, core::SourceRange Span);

            std::expected<const ComptimeValue*, core::Diagnostic> readAt(const ConstPtrVal& Ptr, hir::TypeId ExpectedType, core::SourceRange Span) const;
            std::optional<core::Diagnostic> writeAt(const ConstPtrVal& Ptr, ComptimeValue Value, bool RequireUninitialized, core::SourceRange Span);
            std::optional<core::Diagnostic> markSlotDeinited(const ConstPtrVal& Ptr, core::SourceRange Span);

            std::optional<core::Diagnostic> verifyNoUnfreedHeapBlocks(std::uint32_t EvaluationMark) const;

        private:
            std::uint64_t MaxHeapBytes = 0;
            std::uint64_t MaxHeapSlots = 0;
            std::uint64_t LiveHeapBytes = 0;
            std::uint64_t LiveHeapSlots = 0;
            std::vector<ComptimeAllocBlock> Blocks;
    };

    struct ExternalFileDepEntry
    {
            ModuleId BaseModule;
            std::string RawPath;
            std::string BaseDirectory;
            std::string ResolvedCanonicalPath;
            bool ReadSucceeded = false;
            std::uint64_t ContentSize = 0;
            std::array<std::uint8_t, 32> ContentSha256{};
    };

    struct ComptimeFrame
    {
            const hir::HirFuncBody* Function = nullptr;
            std::vector<std::uint32_t> LocalSlotAllocIds;
            std::vector<bool> DropFlags;
            std::vector<bool> ActivatedDefers;
            ConstPtrVal SretDestination;
            bool IsCompleteSretTarget = true;
            core::SourceRange CallSiteSpan;
    };

    class ConstValPool final
    {
        public:
            ConstValPool() = default;

            hir::ConstValId intern(ComptimeValue Value);
            const ComptimeValue& get(hir::ConstValId Id) const noexcept;

        private:
            std::vector<ComptimeValue> Values;
    };

    enum class MaterializeTargetKind : std::uint8_t
    {
        ReadonlyShared,
        OwnedTargetSlot,
    };

    class ValueMaterializer final
    {
        public:
            ValueMaterializer(SemaSession& Session, ConstValPool& Pool);

            std::expected<hir::ConstValId, core::Diagnostic> materializeToRuntimeConst(const ComptimeValue& Value, hir::TypeId StaticType, MaterializeTargetKind TargetKind, const ComptimeAllocTable& Ledger, core::SourceRange Span);

        private:
            SemaSession& Session;
            ConstValPool& Pool;
    };

    class ComptimeEvaluator final
    {
        public:
            ComptimeEvaluator(SemaSession& Session, ConstValPool& Pool);

            std::expected<ComptimeValue, core::Diagnostic> evaluateExpr(const hir::HirExpr* Expr, bool AllowReadRuntimeImmutableGlobals);
            std::expected<ComptimeValue, core::Diagnostic> invokeFunction(const hir::HirFuncBody* Body, std::span<const ComptimeValue> Args, core::SourceRange CallSpan);
            std::expected<hir::ConstValId, core::Diagnostic> evaluateAndMaterialize(const hir::HirExpr* Expr, hir::TypeId ExpectedType, MaterializeTargetKind TargetKind, bool IsGlobalStaticInit, core::SourceRange Span);
            bool executeExpansionComptimeBlock(const hir::HirBlockStmt* Block, core::SourceRange Span);

            std::span<const ExternalFileDepEntry> recordedFileDependencies(ModuleId Module) const noexcept;

        private:
            std::optional<core::Diagnostic> stepAndCheckBudget(core::SourceRange Span);
            std::optional<core::Diagnostic> executeStmt(ComptimeFrame& Frame, const hir::HirStmt* Stmt);
            std::optional<core::Diagnostic> unwindScopes(ComptimeFrame& Frame, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope);

            SemaSession& Session;
            ConstValPool& Pool;
            ValueMaterializer Materializer;
            std::uint64_t ExecutedSteps = 0;
            std::uint32_t MaxCallDepth = 0;
            std::vector<ComptimeFrame> CallStack;
            std::unordered_map<std::uint32_t, std::vector<ExternalFileDepEntry>> FileDepsByModule;
    };
} // namespace ink::sema
```

---

### arch-sema-quote-hygiene

**`quote` 的卫生标记与插值** `[DONE]`

- **标记表**。`SemaSession` 维护紧凑的只增表 `HygieneTable`。每个标识符与声明节点用 32 位 `HygieneId` 索引表项，无需复制符号表快照或改名。
  - `HygieneEntry` 保存 `{OriginModule, Marks, IsCallSite}`。`Marks` 记录 `ScopeMark` 链和展开标记，每次 `quote` 或 `@decorator` 展开分配唯一的 `ExpansionMark`。
  - 普通源码按词法层级记录 `ScopeMark`。对模板自有节点追加本次的 `ExpansionMark`。`NameResolver::lookupUnqualified` 在局部查找时从满足 `Binding.Marks ⊆ Ref.Marks` 的声明中选取标记集最具体者。
  - `IsCallSite` 为假表示 `DefinitionSite`，为真表示 `CallSite`，后者仍保留生成它的展开标记。标记归属、名称查找与可见性见 [`meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)。
- **插值**。`ComptimeEvaluator` 用 `SubstitutionOwner` 与 `SubstitutionIndex` 在当前 [`ParsedCodeSlot::SubstitutionOwner`](../../src/include/ink/frontend/parser/parser.h) 内定位[本层插值](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)。嵌入子 `Code[Kind]` 时保留原 `HygieneId`，嵌入 `type` 与可物化常量值时直接挂接已解析语义节点。
  - 现有 [`ast::SpliceExpr`](../../src/include/ink/frontend/ast/ast_expr.h) 已保存这两个字段。
  - [主文法](../Ink-grammar-Rules.bnf)中的 `DynamicIdent` 是产生式名。计划中的前端节点 `DynamicIdent` 也需提供这两个字段，当前 AST 尚无同名节点。

```cpp
namespace ink::sema
{
    struct HygieneId
    {
            std::uint32_t Index = 0;
    };

    struct HygieneMark
    {
            bool IsExpansionMark = false;
            std::uint32_t MarkValue = 0;
    };

    struct HygieneEntry
    {
            ModuleId OriginModule;
            bool IsCallSite = false;
            std::span<const HygieneMark> Marks;
    };

    struct CodeSubstitutionSlot
    {
            std::uint32_t Index = 0;
            hir::ConstValId CapturedPayload;
    };

    struct CodeFragmentRecord
    {
            frontend::ast::CodeSlotKind Kind = frontend::ast::CodeSlotKind::Expr;
            HygieneId BaseHygiene;
            core::SourceId OriginSource;
            core::SourceRange OriginSpan;
            std::span<const frontend::ast::QuoteToken> Tokens;
            std::span<const CodeSubstitutionSlot> Substitutions;
    };

    class HygieneTable final
    {
        public:
            HygieneTable() = default;

            std::uint32_t allocateScopeMark() noexcept;
            std::uint32_t allocateExpansionMark() noexcept;

            HygieneId intern(ModuleId OriginModule, std::span<const HygieneMark> Marks, bool IsCallSite);
            HygieneId appendExpansionMark(HygieneId Base, std::uint32_t ExpansionMark, bool ForceCallSite);

            const HygieneEntry& get(HygieneId Id) const noexcept;
            bool isSubsetCompatible(HygieneId DeclHygiene, HygieneId RefHygiene) const noexcept;
            std::size_t specificityScore(HygieneId DeclHygiene) const noexcept;

        private:
            std::uint32_t NextScopeMark = 1;
            std::uint32_t NextExpansionMark = 1;
            std::vector<HygieneMark> MarkArena;
            std::vector<HygieneEntry> Entries;
    };
} // namespace ink::sema
