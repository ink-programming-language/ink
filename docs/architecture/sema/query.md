# `ink::sema::query` 按需查询引擎、环检测与协议缓存

- **源码路径**：`src/include/ink/sema/query/`（`query_engine.h`、`protocol_query_cache.h`）、`src/lib/sema/query/`
- **关联规范**：[`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order)、[`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init)、[`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol)、[`op-comparison-query`](../../semantic/05-expressions-and-flow.md#op-comparison-query)、[`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)、[`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c)

---

### arch-sema-query

**细粒度查询依赖图、环截断报告与两类特殊环处理** `[DONE]`

`QueryEngine` 是 Sema 内部跨声明、跨模块与跨阶段拉取语义结果的唯一记忆化与判环基础设施。任何可能因前向引用、递归类型、常量初始化、元编程展开或协议查询引发循环依赖的操作，必须经 `QueryGuard` RAII 守卫在 `QueryEngine` 登记执行。

## 查询种类与键定义

| `QueryKind` | 键载荷 | 用途与环判定语义 |
| --- | --- | --- |
| `ExpandDeclScope` | `TargetDef`（模块/类型/接口/扩展）+ 可选 `InstanceKey` | 按需驱动 [`DeclExpander`](expand.md#arch-sema-expand) 完成容器（含泛型实例容器及其自身宿主装饰器与自追加成员）结构展开；成环报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `DeclShapeView` | `TargetDef` + 可选 `InstanceKey` | 响应 `declShape(T)`；反向查询正在展开的宿主（含 `typeInfo(Self)`）立即报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `AttributeDefRegister` | `TargetDef`（`AttributeDecl`） | 按需解析并注册用户自定义属性定义及伴生记录结构体，支撑 Phase 1 前向引用后声明的 `#[MyAttr]`；成环报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `DecoratorDefRegister` | `TargetDef`（`DecoratorDecl`） | 按需解析并注册装饰器角色、目标/作用域掩码与签名详情，支撑 Phase 1 前向引用后声明的 `@myDeco`；成环报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `BuiltinAttrDecode` | `TargetDef` + 可选 `InstanceKey` | 按需对声明求值非依赖/实例级属性并运行 `BuiltinAttrDecoder` 产出 `DeclAttrSummary`（含展开期 `@wrap` 关联），支撑 Phase 1 跨声明前向调用与布局查询；成环报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `TypeAliasExpand` | `TargetDef`（`TypeAliasDecl`）+ 可选 `InstanceKey` | 展开透明 `using` 别名；直接/间接循环别名报 [`INK-S0410`](diagnostics.md#类型布局与-ffi-ink-s0400)（无限增长泛型别名另受 `TemplateMaxInstantiationDepth` 约束，见 [`TypeResolver`](types.md#arch-sema-type-resolve)） |
| `DeclSignature` | `TargetDef` + 可选 `InstanceKey` | 解析函数、方法、字段或属性声明头签名（**全局与静态变量声明类型一律走 `GlobalDeclType`，绝不进入 `DeclSignature`**，避免自指类型绕过双键判环）；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `NominalInfoBuild` | `TargetType`（规范 `hir::TypeId`） | 按需运行 `NominalChecker`、填充 `hir::NominalTypeInfo` 与合成构造/拷贝元数据，支撑 Phase 1 构造或查询同 SCC 类型；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ExtendValidate` | `TargetDef`（`ExtendDecl`） | 按需运行 `ExtendValidator` 规范化 `extend` 目标并写入 `SemaSession::ValidatedExtends`，支撑 Phase 1 `comptime` 前向调用同 SCC 扩展方法；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ClassOrInterfaceHierarchy` | `TargetType`（规范 `hir::TypeId`，与 [`HierarchyBuilder`](types.md#arch-sema-nominal-hierarchy) 缓存键一致） | 检查类单继承链与父接口 DAG 是否有环，计算有效虚方法与接口声明集合；成环报 [`INK-S0501`](diagnostics.md#类继承接口与扩展-ink-s0500) / [`INK-S0530`](diagnostics.md#类继承接口与扩展-ink-s0500) |
| `EnumDiscriminant` | `TargetDef`（`EnumVariant`）+ 可选 `InstanceKey` | 求值枚举显式/递增判别值（含泛型枚举实例），支持前向引用同枚举其他变体；成环报 [`INK-S0421`](diagnostics.md#类型布局与-ffi-ink-s0400) |
| `TypeLayoutCompute` | `TargetType`（规范 `hir::TypeId`） | 计算类型按值递归环（含 `IsComptimeOnly`）及非 `IsComptimeOnly` 类型字节布局与对齐（含零长数组对元素对齐的依赖）；按值无限递归报 [`INK-S0440`](diagnostics.md#类型布局与-ffi-ink-s0400) |
| `FfiSafetyCheck` | `TargetType` | 校验 [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c) FFI 安全资格的顶层记忆化入口与依赖边记录；Tarjan SCC 内部递归**旁路** `QueryEngine::tryBeginQuery` 判环截断，由[指针环 Tarjan SCC 共归纳](#3-ffi-安全资格指针环共归纳)按边种类求解 |
| `GlobalDeclType` | `TargetDef`（全局/静态变量）+ 可选 `InstanceKey` | 仅求值全局/静态变量的显式声明类型（`&G` 取址只发起此查询，允许纯地址互指打破值环）；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `GlobalInitValue` | `TargetDef`（全局/静态变量）+ 可选 `InstanceKey` | 先依赖 `GlobalDeclType`，再按 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 判定该全局变量/静态字段走静态初始化（独立求值帧物化 `ConstValId` 存入 `SemaSession::MaterializedGlobalInits`）还是运行期动态初始化（降级为 `SynthLifecycleTag::DynamicGlobalInit` 的 `HirFuncBody` 存入 `SemaSession::LoweredBodies`）；防御性成环报 [`INK-S0151`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ComptimeConstEval` | `TargetDef`（`comptime const` / `static comptime const`）+ 可选 `InstanceKey` | 求值编译期常量并缓存于 `SemaSession::ComptimeConstVals`；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `CtorDelegationTarget` | `TargetDef`（`__construct__`）+ 可选 `InstanceKey` | 仅提取构造器首条可执行语句的直接委托目标 `InstantiatedDeclKey` 并缓存于 `SemaSession::CtorDelegationTargets`（不触发完整 `LowerFuncBody` 与 `FlowAnalyzer`），供 [`ConstructorFlowChecker::verifyNoDelegationCycle`](flow.md#arch-sema-construction) 独立 DFS 准确报告 [`INK-S0832`](diagnostics.md#所有权构造与流分析-ink-s0800) |
| `LowerFuncBody` | `TargetDef` + 可选 `InstanceKey` | 降级具体函数体至 `HirFuncBody` 并缓存于 `SemaSession::LoweredBodies`；普通运行期自递归/互递归仅查 `DeclSignature` 不入栈，但在展开期经 [`demandLowerConcreteFunction`](driver.md#arch-sema-driver) 形成函数体降级环时由本查询截断并报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ProtocolCapability` | `TargetType` + `QueryingModule` + `TemplateDefModule` + `SubOpCode`（`ProtocolOpKind`） | 缓存 `isCopyConstructible`、`isCopyAssignable`、`hasEq`、`hasLt`、`hasLe`、`hasGt`、`hasGe` 查询结果（与 `ProtocolQueryKey` 键空间一致）；成环报 [`INK-S0153`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ReflectTypeInfo` | `TargetType`（规范 `hir::TypeId`） | 缓存 [`ComptimeReflectBuilder::buildTypeInfo`](reflect.md#arch-sema-reflect-comptime) 产出的完整 `TypeInfo` 编译期值于 `SemaSession::ReflectTypeInfoCache`；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `NegativeNameProbe` | `QueryingModule`（目标模块）+ `ProbedName`（`core::Name`） | 仅记录增量编译负名称探测依赖边（如 `from m import child` 未命中声明或通配符/限定查名未命中时），不入活动查询栈也不报环；供 [`.inkmeta`](../inkmeta/schema.md#arch-inkmeta-reuse) 增量校验器在目标模块新增同名导出时触发失效 |

## 核心算法与不变量

### 1. 压栈、记忆化、SFINAE 缓存隔离与环截断

1. **命中已完成缓存**：`States[Key] == Completed` 或 `Failed` 时直接返回缓存状态；若当前 `ActiveStack` 非空，仍向栈顶调用者记录依赖边 `(ActiveStack.back().Key → Key, TriggerSpan)`，保证增量编译依赖图完整。
2. **命中 `InProgress`（检测到环）**：
   - 在 `ActiveStack` 中找到首个等于 `Key` 的索引 `FirstIndex`，并将 `ActiveStack[FirstIndex .. end]` 全部置为 `PoisonedByCycle = true`。
   - 截取子环 `ActiveStack[FirstIndex .. end] + Key`，按 `Key.Kind` 映射专用环诊断码（见上表）并经 [`SemaDiagEmitter`](diagnostics.md#arch-sema-diagnostics) 发射（环错均为 `HardError`，在 `SfinaeDiagTrap` 下亦立即透传并置 `HasHardError = true`），将环上每一次读取、类型引用或展开触发位置作为 `DiagnosticRelatedKind::CycleEdge` 附加到同一诊断，避免多处重复报错。
   - 不标记为 `Completed`，返回 `QueryEnterResult::CycleDetected`；外层各帧在回退时即使错误恢复分支调用了 `markSucceeded()`，`finishQuery` 检查到 `ActiveFrame::PoisonedByCycle == true` 仍强制将环上节点定格为 `Failed`（严禁发布或缓存任何部分语义结果，同时借 `CacheHitFailed` 阻止同一环在后续访问中重复报错）。
3. **正常进入、SFINAE 失败不投毒与 Phase 1 展开暂挂不投毒不变量**：将 `{Key, TriggerSource, TriggerSpan, HardErrorCountAtEntry = DiagEmitter.hardErrorCount(), PoisonedByCycle = false, DeferredByPendingExpansion = false}` 压入 `ActiveStack`，置 `States[Key] = InProgress`，返回 `QueryEnterResult::Entered`。仅当 `Result == QueryEnterResult::Entered` 时，`QueryGuard` 析构才调用 `finishQuery` 出栈：
   - 当 `Succeeded && !Frame.PoisonedByCycle` 时定格为 `Completed`；
   - 失败时若**处于 `ExpansionDeferTrap` 中（Phase 1 展开不动点）且 `Frame.DeferredByPendingExpansion == true`、未中毒且未新增硬错误**（`!Frame.PoisonedByCycle && DiagEmitter.hardErrorCount() == Frame.HardErrorCountAtEntry`），清除该帧期间登记的 `DependencyGraph` / `ReverseDependencyGraph` 陈旧出边并将状态回退为 `NotStarted`，使本轮因前向引用待展开声明（`LookupOutcomeKind::DependsOnPendingExpansion`）而暂挂的查询在后续不动点轮次得以无损重算，绝不永久定格为 `Failed`；
   - 失败时若**处于 `SfinaeDiagTrap` 中且仅触发被拦截的 `SfinaeEligible` 软错误**（未中毒且未新增硬错误），同样清除陈旧出边并回退为 `NotStarted`，确保后续非 SFINAE 路径重新求值并正常产出完整错误诊断，杜绝 SFINAE 缓存投毒；
   - 其余失败或中毒情况（非暂挂/非 SFINAE 失败、`Frame.PoisonedByCycle == true` 或本次查询帧期间新增硬错误 `DiagEmitter.hardErrorCount() > Frame.HardErrorCountAtEntry`），定格为 `Failed`。
4. **增量失效联动**：`QueryEngine` 持有 `SemaSession&`，`invalidateSubgraph(ChangedRoot)` 沿 `ReverseDependencyGraph` 清除受影响查询键状态及前后向陈旧依赖边的同时，按查询键种类调用 [`SemaSession`](session.md#arch-sema-session) 的全部集中失效接口（`invalidateTypeCaches`、`invalidateDeclDetails`、`invalidateInstantiatedAttrs`、`invalidateValidatedExtend`、`invalidateAttributeOrDecoratorDef`、`invalidateExpandedContainer`、`invalidateLoweredBody`、`invalidateComptimeConstVal`、`invalidateMaterializedGlobalInit`、`invalidateReflectTypeInfo`、`invalidateCtorDelegationTarget`）、`ProtocolQueryCache::invalidateType`，并通过已注册回调通知 [`TemplateInstantiator`](generics.md#arch-sema-generics-instantiate) 清理受影响的泛型实例缓存，杜绝任何孤儿缓存残留。

### 2. 全局变量与静态字段初始化分类及按需协作（[`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init)）

- 对全局变量或运行期静态字段 `G`（由 `DefId` + 所属类型 `MonomorphKey*` 唯一标识，导入别名或派生类访问沿用原键）：
  - 表达式 `&G` / `addrOf(G)` 与 `typeof(G)` 只发起 `GlobalDeclType(G)` 查询，不触发 `GlobalInitValue(G)`，允许带显式声明类型的无类型环静态地址互指（如 `const A: *const Node = &B; const B: *const Node = &A;`）；省略类型注解导致推断环时由 `GlobalDeclType` 截断并报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100)。
  - **禁止跨期读取运行期全局变量**：按 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 与 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)，**一切编译期求值**（含全局静态初始化、`comptime const`、显式 `comptime(...)`）统一禁止读取任何运行期全局变量或非 `comptime` 静态字段（直接读取报 [`INK-S0917`](diagnostics.md#编译期求值反射与封口-ink-s0900)，经静态符号指针解引用报 [`INK-S0905`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S0902`](diagnostics.md#编译期求值反射与封口-ink-s0900)），因此 `GlobalInitValue(A)` **绝不会**重入 `GlobalInitValue(B)`。
  - **静态与运行期动态双轨落盘**：`GlobalInitValue(G)` 先确认 `GlobalDeclType(G)`，再判定初值是否满足 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 的静态初始化条件：
    - 满足静态初始化条件者：在独立求值帧中经 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 与 [`ValueMaterializer`](comptime.md#arch-sema-materialize) 完成求值、物化、临时清理与堆泄漏检查后，发布 `ConstValId` 至 `SemaSession::registerMaterializedGlobalInit`，并置 `HirGlobalVar::InitKind = GlobalInitKind::StaticMaterialized`；
    - 否则（含普通函数调用、构造器、RAII/`class`/`#[nonmovable]`、读取运行期全局变量、堆分配等）：若目标标有 `#[globalAllocator]` 则直接报错（[`INK-S0966`](diagnostics.md#编译期求值反射与封口-ink-s0900)），否则经 [`TypeChecker::checkAndLowerDynamicGlobalInit`](check.md#arch-sema-typecheck) 与 [`FlowAnalyzer`](flow.md#arch-sema-flow) 降级为运行期初始化函数体（`SynthLifecycleTag::DynamicGlobalInit`）并写入 `SemaSession::registerLoweredBody`，置 `HirGlobalVar::InitKind = GlobalInitKind::DynamicRuntime`。

### 3. FFI 安全资格指针环共归纳

按 [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c)，递归结构体/联合体经 `*T` / `*const T` 或非 Ink 裸函数指针形成引用环时合法。[`FfiValidator`](types.md#arch-sema-layout-ffi) 仅在最外层入口记一次 `QueryKind::FfiSafetyCheck` 依赖边与结果缓存，内部直接采用 **Tarjan 强连通分量（SCC）缩点共归纳**（不走 `QueryEngine::tryBeginQuery` 判环），避免从非法类型出发毒害无辜的可达安全类型：
- 仅在确认类型先通过 `TypeLayoutCompute`（无按值布局环）后，沿带种类的依赖边执行 Tarjan SCC 分解并按**边种类精确校验**：
  - **值字段与数组元素边**：目标类型必须满足 `IsFfiSafe == true`（且目标不能为 `IsOpaqueFfi`）；
  - **数据指针边（`*T` / `*const T`）**：目标类型仅允许为 `IsOpaqueFfi == true` 或 `IsFfiSafe == true`（Ink 全语言禁止 `*void` / `*const void`，见 [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 与 [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c)）；
  - **非 Ink C ABI 函数返回边**：目标类型允许为 `void`，或满足 `IsFfiSafe == true && !IsArray && !IsNonMovable`；
  - **非 Ink C ABI 函数参数边**：目标类型必须满足 `IsFfiSafe == true && !IsArray && !IsNonMovable`。
- 按 SCC 逆拓扑序（叶子 SCC 优先）逐个 SCC 独立判定并缓存：一个 SCC 的全部节点记为 `IsFfiSafe = true`，当且仅当：
  1. 该 SCC 内每个类型均满足本地 FFI 规则；
  2. 该 SCC 内每个节点的**全部出边（同时涵盖 SCC 内部边与外部出边）**均满足对应边种类的本地结构谓词（例如内部或外部参数/返回边均须满足 `!IsArray && !IsNonMovable`，内部或外部非指针边均须满足 `!IsOpaqueFfi`，内部或外部参数边均须满足 `!IsVoid`）；
  3. 全部外部出边的目标 SCC 均已判定为 `IsFfiSafe == true`（数据指针边额外放行 `IsOpaqueFfi == true`）。
- 否则仅将该 SCC 标记为 `IsFfiSafe = false`，绝不影响其所指向的合法子 SCC（如 `Bad -> *Good` 绝不污染 `Good`）。

### 4. 协议能力查询缓存（`ProtocolQueryCache`）

[`isCopyConstructible`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol)、[`isCopyAssignable`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol) 与 [`hasEq` / `hasLt` / `hasLe` / `hasGt` / `hasGe`](../../semantic/05-expressions-and-flow.md#op-comparison-query) 复用普通表达式/拷贝检查器（在 `SfinaeDiagTrap` 下执行，仅抑制非硬错误，保留硬错误），绝不通过构造 `TypeInfo` 避免实例化 `optional[type]` 时的递归膨胀。`ProtocolQueryCache` 由 [`SemaSession`](session.md#arch-sema-session) 持有，缓存键由 `(Op, CanonicalType, QueryingModule, TemplateDefModule)` 组成，严格区分查询模块的可见性与模板定义点闭合扩展集合。

## 核心类、字段与接口

```cpp
namespace ink::sema
{
    enum class QueryKind : std::uint8_t
    {
        ExpandDeclScope,
        DeclShapeView,
        AttributeDefRegister,
        DecoratorDefRegister,
        BuiltinAttrDecode,
        TypeAliasExpand,
        DeclSignature,
        NominalInfoBuild,
        ExtendValidate,
        ClassOrInterfaceHierarchy,
        EnumDiscriminant,
        TypeLayoutCompute,
        FfiSafetyCheck,
        GlobalDeclType,
        GlobalInitValue,
        ComptimeConstEval,
        CtorDelegationTarget,
        LowerFuncBody,
        ProtocolCapability,
        ReflectTypeInfo,
        NegativeNameProbe,
    };

    enum class ProtocolOpKind : std::uint8_t
    {
        CopyConstructible = 0,
        CopyAssignable = 1,
        HasEq = 2,
        HasLt = 3,
        HasLe = 4,
        HasGt = 5,
        HasGe = 6,
    };

    struct QueryKey
    {
            QueryKind Kind = QueryKind::DeclSignature;
            hir::DefId TargetDef;
            hir::TypeId TargetType;
            const hir::MonomorphKey* InstanceKey = nullptr;
            ModuleId QueryingModule;
            ModuleId TemplateDefModule;
            core::Name ProbedName = core::NAME_None; // 仅 NegativeNameProbe 有效
            std::uint8_t SubOpCode = 0;

            bool operator==(const QueryKey& Other) const noexcept;
            std::size_t hash() const noexcept;
    };

    struct QueryKeyHash
    {
            std::size_t operator()(const QueryKey& Key) const noexcept
            {
                return Key.hash();
            }
    };

    enum class QueryStatus : std::uint8_t
    {
        NotStarted,
        InProgress,
        Completed,
        Failed,
    };

    enum class QueryEnterResult : std::uint8_t
    {
        Entered,
        CacheHitCompleted,
        CacheHitFailed,
        CycleDetected,
    };

    struct QueryEdge
    {
            QueryKey Callee;
            core::SourceId TriggerSource;
            core::SourceRange TriggerSpan;
    };

    class QueryEngine final
    {
        public:
            QueryEngine(class SemaSession& Session, class SemaDiagEmitter& DiagEmitter);

            QueryEnterResult tryBeginQuery(const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void recordDependency(const QueryKey& Target, core::SourceId UseSource, core::SourceRange UseSpan);
            void recordNegativeNameProbe(ModuleId TargetModule, core::Name Name, core::SourceId UseSource, core::SourceRange UseSpan);
            void finishQuery(const QueryKey& Key, bool Succeeded);

            QueryStatus statusOf(const QueryKey& Key) const noexcept;
            bool isActiveOnStack(const QueryKey& Key) const noexcept;
            bool isInExpansionDeferTrap() const noexcept;
            void markActiveFramesDeferredByPendingExpansion() noexcept;
            std::span<const QueryEdge> dependenciesOf(const QueryKey& Key) const noexcept;
            // 返回无序内部映射；跨构建持久化消费方（如 InkMetaSerializer）落盘前必须按规范键字节序排序。
            const std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash>& allDependencies() const noexcept;
            void setInstantiatorInvalidator(std::function<void(const QueryKey&)> Callback);
            void invalidateSubgraph(const QueryKey& ChangedRoot);

        private:
            friend class ExpansionDeferTrap;

            struct ActiveFrame
            {
                    QueryKey Key;
                    core::SourceId TriggerSource;
                    core::SourceRange TriggerSpan;
                    std::uint64_t HardErrorCountAtEntry = 0;
                    bool PoisonedByCycle = false;
                    bool DeferredByPendingExpansion = false;
            };

            void reportCycleFrom(std::size_t FirstIndex, const QueryKey& RepeatedKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void removeEdgesFrom(const QueryKey& Owner);

            class SemaSession& Session;
            class SemaDiagEmitter& DiagEmitter;
            std::uint32_t ExpansionDeferDepth = 0;
            std::function<void(const QueryKey&)> InstantiatorInvalidator;
            std::vector<ActiveFrame> ActiveStack;
            std::unordered_map<QueryKey, QueryStatus, QueryKeyHash> States;
            std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash> DependencyGraph;
            std::unordered_map<QueryKey, std::vector<QueryKey>, QueryKeyHash> ReverseDependencyGraph;
    };

    // Phase 1 展开不动点 RAII 守卫：激活期间遇到 DependsOnPendingExpansion 时阻止查询缓存定格为 Failed，
    // 析构恢复外层深度，允许后续轮次无损重算前向引用。
    class ExpansionDeferTrap final
    {
        public:
            explicit ExpansionDeferTrap(QueryEngine& Engine) noexcept;
            ~ExpansionDeferTrap() noexcept;

            ExpansionDeferTrap(const ExpansionDeferTrap&) = delete;
            ExpansionDeferTrap& operator=(const ExpansionDeferTrap&) = delete;

        private:
            QueryEngine& Engine;
    };

    // RAII 守卫：仅在 Result == QueryEnterResult::Entered 时析构出栈并调用 finishQuery；
    // 命中缓存或检测到环时析构不改动活动栈。
    class QueryGuard final
    {
        public:
            QueryGuard(QueryEngine& Engine, const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan) noexcept;
            ~QueryGuard() noexcept;

            QueryGuard(const QueryGuard&) = delete;
            QueryGuard& operator=(const QueryGuard&) = delete;

            QueryEnterResult enterResult() const noexcept;
            void markSucceeded() noexcept;

        private:
            QueryEngine& Engine;
            QueryKey Key;
            QueryEnterResult Result = QueryEnterResult::Entered;
            bool Succeeded = false;
    };

    struct ProtocolQueryKey
    {
            ProtocolOpKind Op = ProtocolOpKind::HasEq;
            hir::TypeId CanonicalType;
            ModuleId QueryingModule;
            // 若在模板定义点/实例化点查找，记录模板定义模块以实施定义点闭合扩展查找。
            ModuleId TemplateDefModule;

            bool operator==(const ProtocolQueryKey& Other) const noexcept = default;
            std::size_t hash() const noexcept;
    };

    struct ProtocolQueryKeyHash
    {
            std::size_t operator()(const ProtocolQueryKey& Key) const noexcept
            {
                return Key.hash();
            }
    };

    struct ProtocolQueryResult
    {
            bool Satisfied = false;
            bool EncounteredHardError = false;
    };

    class ProtocolQueryCache final
    {
        public:
            std::optional<ProtocolQueryResult> find(const ProtocolQueryKey& Key) const noexcept;
            void store(const ProtocolQueryKey& Key, ProtocolQueryResult Result);
            void invalidateType(hir::TypeId Type) noexcept;
            void clear() noexcept;

        private:
            std::unordered_map<ProtocolQueryKey, ProtocolQueryResult, ProtocolQueryKeyHash> Entries;
    };
} // namespace ink::sema
```
