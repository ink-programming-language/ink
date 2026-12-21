# `ink::sema::driver` 语义分析驱动与阶段管线

- **源码路径**：`src/include/ink/sema/driver/sema_driver.h`、`src/lib/sema/driver/sema_driver.cpp`
- **关联规范**：[`basic-module-cycle`](../../semantic/01-basic-concepts.md#basic-module-cycle)、[`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order)、[`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)、[`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase)

---

### arch-sema-driver

**三层混合驱动框架、六阶段栅栏与三次有界 AST 递归** `[DONE]`

Ink 允许同作用域后向引用、同包模块循环导入、编译期分支裁剪与 `@decorator` 动态注入声明，同时要求未被引用的具体函数、声明级 `comptime { ... }` 与未实例化模板在各自规定时机完成静态检查。因此 `SemaDriver` 采用**“外层模块 SCC 阶段栅栏 + 内层 `QueryEngine` 按需记忆化拉取 + 旁路 `MonomorphWorklist` 待单态化队列”**的三层混合驱动架构：

| 驱动层级 | 机制与职责边界 |
| --- | --- |
| **外层：模块 SCC 阶段栅栏（Phase Barrier）** | 由 `ModuleSccBuilder` 对本包模块导入图执行 Tarjan 强连通分量（SCC）算法，按逆拓扑序（被导入方先于导入方；同 SCC 内按规范模块路径字典序）将每个 SCC 依次推过 Phase 1–4 栅栏，全部 SCC 完成后统一执行包级 Phase 5 封口。保证 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 的同作用域展开不动点与声明顺序确定，且不漏检未调用的具体函数与模板定义点 |
| **内层：`QueryEngine` 按需拉取与环检测** | 同一栅栏内遇到跨声明前向依赖（如返回类型中的 `(typeof(fn()))`、`array[i32, N]` 中的 `comptime const N`、装饰器调用 `declShape(B)`、`GlobalDeclType(G)` / `GlobalInitValue(G)`，或在 Phase 1/2/4 需提前解释执行同 SCC 中尚未降级为 HIR 的具体函数体）时，通过 [`QueryEngine`](query.md#arch-sema-query) 按 `QueryKey` 压栈递归拉取目标并缓存结果，重复命中 `InProgress` 键时立即截断报告依赖环 |
| **旁路：阶段分离的单态化工作队列（`MonomorphWorklist`）** | 签名定型、布局计算或函数体检查命中泛型实例时，泛型名义类型同步完成字段展开与元数据/布局计算，将其活跃非模板成员方法与泛型函数调用推入 `FunctionWorklist`（在 Phase 3 排空并在 Phase 4 触发新调用时循环再排空）；将泛型运行期静态字段初值、静态校验装饰器实例（含泛型名义类型、泛型函数/方法及其内部局部类型）与实例化期间产出的请求模块顶层产物推入 `Phase4DeferredWorklist`（严格延后至 Phase 4 按不动点排空），既避免深层模板链耗尽宿主 C++ 调用栈，也杜绝静态校验提前至 Phase 3 |

## AST 的三次有界递归遍历与 HIR 硬切换边界

编译器不对 `ast::TranslationUnit` 做单趟从根到叶的穿透递归，而是按语法树层级将 AST 递归切分为三次有明确停止边界的递归下降遍历（Scoped Recursive-Descent Walks）：

1. **第 1 次 AST 递归（声明壳层 `ast::Decl`）—— 位于 Phase 1**
   - [`DeclExpander::expandModuleScc`](expand.md#arch-sema-expand) 与 `expandContainerOnDemand` 从 `TranslationUnit::Items` 出发，递归遍历模块顶层、`CompositeTypeDecl::Members`、`InterfaceDecl::Members`、`ExtendDecl::Members` 及命中的声明级 `ComptimeDeclIf` / `ComptimeDeclFor`。
   - **停止边界**：遇到 `FuncDecl::Body`（`BlockStmt*`）、`VarBinding::Init` 与普通字段/形参的 `TypeNode*` 立即停止下探；遇到带 `TemplateHeader` 的泛型声明，仅调用 [`TemplatePhase1Checker::checkTemplateDefinition`](generics.md#arch-sema-generics-phase1) 检查非依赖壳与非依赖表达式（跳过 `comptime if / for` 分支体内部）固化 `TemplateSkeleton` 后停止。
   - **局部表达式切入**：仅在求值声明级 `comptime if` 条件、`comptime for` 迭代源、非依赖属性、动态名 `$#(Expr)` 或展开期 `@decorator` 实参时，局部调用 [`TypeChecker::checkExpr`](check.md#arch-sema-typecheck) 产出临时 `HirExpr` 交由 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 求值，再经 [`QuoteSpliceEngine`](expand.md#arch-sema-quote-splice) 将 `Parser::parseCodeSlot` 产出的新 `ast::Decl*` 原位拼入容器继续递归。
2. **第 2 次 AST 递归（签名与类型树 `ast::TypeNode`）—— 位于 Phase 2**
   - [`TypeResolver::resolveTypeNode`](types.md#arch-sema-type-resolve) 对所有非泛型声明头上的形参类型、返回类型、基类/接口列表、`extend` 目标与字段 `TypeNode*` 执行自底向上递归（`PointerType`、`ReferenceType`、`FuncType`、`NamedType`、`ParenType`）。
   - 遇到具体泛型类型实例（如 `a.Box[i32]`）时同步调用 [`TemplateInstantiator::instantiateNominalType`](generics.md#arch-sema-generics-instantiate) 恢复模板 AST 并对其实例成员跑第 1、2 次递归算出字节布局，同时将其活跃非模板成员方法推入 `MonomorphWorklist`；遇到值泛型实参、`array` 长度或 `(typeof(expr))` 时局部调用 `checkExpr` / `ComptimeEvaluator`。
3. **第 3 次 AST 递归（语句与表达式树 `ast::Stmt` + `ast::Expr` 双向递归）—— 位于 Phase 3 与 Phase 4**
   - [`TypeChecker::checkAndLowerFunctionBody`](check.md#arch-sema-typecheck)（Phase 3）与全局变量初始化器检查（Phase 4）通过 `checkStmt` 与双向 `checkExpr(ExprAst, ExpectedType)` 递归遍历函数体与初值 AST：自顶向下传递期望类型，自底向上合成规范 `TypeId`、`PlaceCategory` 与 `IsUnalignedPacked`，原位裁剪未命中的语句级 `ComptimeIfStmt` / `ComptimeForStmt`、平铺 `${ ... }`、执行语句级 `ComptimeBlockStmt`、脱糖运算符/集合/`for-in`/`?.`/`orelse`，先通过 [`HirBuilder::sealBeforeFlow`](../hir/builder.md#arch-hir-builder) 产出可变 `HirFuncBody*` 供 [`FlowAnalyzer`](flow.md#arch-sema-flow) 回填流敏感结果，再经 [`HirBuilder::finalizeAfterFlow`](../hir/builder.md#arch-hir-builder) 冻结为只读 `const HirFuncBody*`，全程不修改原始 AST。
   - **AST 到 HIR 的硬切换边界**：`HirFuncBody` 一旦封口，后续的 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime)、`.inkmeta` 的 [`CheckedHirEvalBody`](../inkmeta/schema.md#arch-inkmeta-bodies) 序列化以及 [`GlobalDataEmitter` / `FunctionEmitter`](../codegen/emit.md#arch-codegen-functions) **全部直接在 `HirStmt` / `HirExpr` 树上工作，不再回访原始 AST**。仅有未实例化泛型模板、依赖默认实参与装饰器语法骨架将原 AST 编码为 [`TemplateAstBody`](../inkmeta/schema.md#arch-inkmeta-bodies) 写入 `.inkmeta`。

## 六道阶段栅栏（Phase 0 – Phase 5）与精确执行序

> [!IMPORTANT]
> 静态校验型装饰器（[`DecoratorRoleKind::StaticValidate`](expand.md#arch-sema-decorators)）与声明级 `comptime { ... }` 必须排在 **Phase 4**（所有具体函数体与全局静态初值均已就绪之后），绝不可提前至 Phase 2 或 Phase 3；否则声明级 `comptime { ... }` 调用同模块普通函数或验证在 Phase 3 首次实例化的泛型类型布局时会丢失可执行函数体，违反 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 第 5 步。

> [!NOTE]
> **同模块与同 SCC 跨阶段重入协议**：当同模块展开期或同包循环导入 SCC 内，模块 `A` 在 **Phase 1** 或 **Phase 2** 的声明级 `comptime if`、`comptime for`、非依赖属性或展开期 `@decorator` 中引用同模块或同 SCC 模块 `B` 尚未完成 Phase 1–3 的声明时，由 `QueryEngine` 按需推动有界前置链（包括 `AttributeDefRegister`、`DecoratorDefRegister`、`NominalInfoBuild`、`ExtendValidate` 与 `SemaDriver::demandLowerConcreteFunction`）：
> - **目标容器展开（精确防假环且不漏展跨模块 SCC）**：若 `FuncDef` 属于模块顶层函数，仅当 `Queries.isActiveOnStack(QueryKey{ExpandDeclScope, OwnerModule})` 为真（目标模块自身正位于当前活跃展开栈上，静态声明已预登记、待展开声明交由 `DependsOnPendingExpansion` 暂挂）时，跳过重入 `ExpandDeclScope(OwnerModule)` 以避免同模块或回环模块误报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100)；若 `OwnerModule` 是同 SCC 内另一尚未完成展开且**不在当前活跃栈上**的模块 `B`（`ExpansionCompleted == false`），仍须按需进入 `ExpandDeclScope(B)` 确保 `B` 顶层声明及属性就绪；若 `FuncDef` 隶属于尚未完成展开的复合类型、接口或 `extend` 容器（`ExpansionCompleted == false`），按需触发对应容器的 `ExpandDeclScope`（如已活跃在栈上则由 `QueryEngine` 准确截断报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100)）。
> - **属性与展开期装饰器先行**：在进入 `DeclSignature(compute)` 之前，**必须先按需完成目标函数自身上的 `QueryKind::BuiltinAttrDecode(compute)`（前签名语法/互斥解码）及全部待执行展开期装饰器（尤其是 `@wrap`）**，避免前向调用在 `@wrap` / `#[linkImport]` / `#[noreturn]` / `#[abi]` 生效前提前降级并永久缓存未包装的 `HirFuncBody`。
> - 随后依次执行 `DeclSignature(compute)` → `LowerFuncBody(compute)` + `FlowAnalyzer` → `ComptimeEvaluator`。该函数体执行或降级期间若进一步调用其他同 SCC 函数、触发泛型实例化或查询某类的层次/虚表/布局，均继续经 `QueryEngine` 与 `TemplateInstantiator` 按需推进；若传递回访同一容器的活跃 `ExpandDeclScope` 或同一函数的 `LowerFuncBody`，`QueryEngine` 立即截断并报告 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100) / [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100)。

| 阶段 | 作用域粒度 | 驱动方法 | 精确执行步骤 | 产出与后置不变量 |
| --- | --- | --- | --- | --- |
| **Phase 0** | 包会话装配与静态导入图 | `runPhase0InitializeSession` | 1. 前置装配由 [`PackageCompiler`](../codegen/driver.md#arch-codegen-driver) 在调用 `compilePackage(PackageModules)` 前完成（挂载依赖包 `.inkmeta` 并注册本包 `ParsedUnit`，`ink::sema` 本身不反向依赖 `inkmeta`）；本步验证 [`std.builtin` 与 `std.core`](session.md#arch-sema-core-items) 的 `WellKnownItems` 绑定完整性<br>2. 复核本包已注册模块的规范路径一一对应与物理别名（[`ModulePathResolver`](resolve.md#arch-sema-module-graph)）<br>3. 扫描静态语法 `import` 构建保守依赖图（对 `from m import x` 保守同时记录对 `m` 与若存在的子模块 `m.x` 的 `ModuleDepKind::ConservativeCandidate` 候选边，确保同包循环导入落入同一 SCC），验证跨包无环并计算 Tarjan SCC 逆拓扑序列 | 保守 `ModuleGraph` + 有序 `ModuleScc[]` |
| **Phase 1** | 单个模块 SCC | `runPhase1ExpandDecls` | 1. 为 SCC 内全部模块创建根作用域（预挂载 `std.builtin`；`Normal` / `BuildingStdConcurrency` 模式同时预挂载 `std.core` 到 `std` 命名空间根）并统一完成**静态顶层名称预登记**（跳过未展开条件/循环/拼接与动态名），使同 SCC 互导入模块立即对彼此可见<br>2. 先对各模块 `ImportDecl` 节点经 `AttributeResolver::evalSyntaxNodeAttributes` 求值 `#[allow]` 属性，再绑定显式 `import`、`from ... import`（四态消歧）与可见 `extend`；随后在 [`ExpansionDeferTrap`](query.md#arch-sema-query) 保护下与 `DeclExpander::expandModuleScc`（**第 1 次 AST 递归**）在 SCC 内交替迭代至不动点：求值非依赖属性、展开参数/模板参数/`where`/基类/条件/循环/拼接/动态名/展开期装饰器，所有针对同 SCC 模块的 `from B import ...` 与 `from B import *` 保持暂挂追踪并在每轮及 SCC 展开与顶层 `#[init]` 前签名属性解码收敛后经 `ImportBinder::rebindDeferredSameSccImports` 终审重同步，经 `ModuleGraph::replaceDependencies` 清除 Phase 0 的 `ConservativeCandidate` 边并定格精确的 `ExplicitImport` 与 `DisambiguationProbe` 边，泛型声明冻结 `TemplateSkeleton`<br>3. 按 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 为每容器分配确定性 `ExpandedOrder` | 展开后声明表 + 模板骨架 + 精确导入图 + 稳定声明序 |
| **Phase 2** | 单个模块 SCC | `runPhase2CheckSignatures` | 1. 经 `QueryEngine(BuiltinAttrDecode)` 完成内建属性前签名解码（`BuiltinAttrDecoder::decodePreSignatureForDecl`），经 `QueryEngine(DeclSignature)` 解析所有非模板函数/方法/构造器签名，经 `QueryEngine(GlobalDeclType)` 解析全部顶层与静态变量声明类型（**第 2 次 AST 递归**，两类查询严格互斥，见 [`query.md`](query.md#arch-sema-query)）<br>2. 检查透明 `using` 环、枚举判别值、类单继承与虚覆写、接口层级/消歧/显式实现与兑现、经 `QueryEngine(ExtendValidate)` 完成 `extend` 目标规范化与登记冲突校验，以及模块级/类型级重载共存校验（[`OverloadCoexistenceChecker`](types.md#arch-sema-nominal-hierarchy)）<br>3. 经 `QueryEngine(NominalInfoBuild)` 对所有具体名义类型填充 `NominalTypeInfo`（含 `IsComptimeOnly` 与 `EnumVariants`），并对全部具体类填充 `VTableLayout`（见 [HIR 类型表](../hir/types.md#arch-hir-types)）；完成全部签名与层级后执行 `BuiltinAttrDecoder::validatePostSignatureContext` 校验依赖签名/层级语义的内建属性上下文（如 `#[init]` 返回 `void`、`#[mutable]` 非引用、`#[final]` 虚方法、`#[abi("C")]` 禁用于变量）；对全部具体名义类型先执行按值布局环检测，再对非 `IsComptimeOnly` 类型计算 `TypeLayout`、`InterfaceTableLayout`、FFI 资格与 `TypeKey`<br>4. 预留 `[OPEN]` 钩子 [`basic-vis-consistency`](../../semantic/01-basic-concepts.md#basic-vis-consistency)<br>5. 过程中实例化的泛型类型将其活跃非模板方法压入 `FunctionWorklist`，静态字段初值、静态校验与请求模块顶层产物压入 `Phase4DeferredWorklist` | 全部非泛型签名、元数据、布局、虚表与接口表封口 |
| **Phase 3** | 单个模块 SCC | `runPhase3LowerBodies` | 1. 遍历 SCC 内所有具体非模板带体函数/方法/构造器/`__init__`/`__deinit__`/`Wrap` 包装体，按 `QueryEngine(LowerFuncBody)` 跑**第 3 次 AST 双向递归**经 `HirBuilder::sealBeforeFlow` 产出 [`MutableHirFuncBody`](../hir/builder.md#arch-hir-builder)<br>2. 立即构造单函数 [`FlowAnalyzer`](flow.md#arch-sema-flow) 回填 `DropFlag`、`AssignmentMode`、`ReturnTransferKind`、构造检查与发散校验，并调用 `HirBuilder::finalizeAfterFlow` 冻结<br>3. 调用 `drainFunctionWorklist` 循环出队实例化泛型函数与活跃泛型成员方法（按任务携带的 `InstantiationDepth` 与 `ParentTrace` 恢复模板深度栈，并按需从依赖 `.inkmeta` 懒解码 `TemplateAstBody`），直至 `FunctionWorklist` 清空（不触发 Phase 4 静态校验） | SCC 内全部具体与已实例化函数 `HirFuncBody` 就绪并完成流校验 |
| **Phase 4** | 单个模块 SCC | `runPhase4EvalAndValidate` | 1. 循环执行不动点直至 `FunctionWorklist` 与 `Phase4DeferredWorklist` 同时清空：<br>&emsp;a. 出队 `RequestorTopLevelOutput` 原始生成 AST 批次，按 Phase 1–3 局部管线分配 `DefId`、展开、定型与降级，登记其顶层全局、静态字段与 `#[init]` 钩子<br>&emsp;b. 收集 SCC 内全部顶层 `comptime const` 与非泛型 `static comptime const`，主动调度 `QueryEngine(ComptimeConstEval)` 确保未被引用的编译期常量亦完成求值校验<br>&emsp;c. 收集 SCC 内全部运行期全局变量、非泛型静态字段及已出队的泛型运行期静态字段，按 `QueryEngine(GlobalInitValue)` 分类定型：满足 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 静态初始化条件者调用 `ComptimeEvaluator::evaluateAndMaterialize` 物化 `ConstValId`（`GlobalInitKind::StaticMaterialized`）；其余运行期初始化器调用 [`TypeChecker::checkAndLowerDynamicGlobalInit`](check.md#arch-sema-typecheck) 与 [`FlowAnalyzer`](flow.md#arch-sema-flow) 降级为 `SynthLifecycleTag::DynamicGlobalInit` 函数体（`GlobalInitKind::DynamicRuntime`，标记 `NeedsInitGuard` / `NeedsExitDestructor` 并记录 `ExpandedOrder`；`#[globalAllocator]` 若非静态初始化则报 [`INK-S0966`](diagnostics.md#编译期求值反射与封口-ink-s0900)），统一写入 `HirModule::addGlobalVar`<br>&emsp;d. 按展开后声明序（含本 SCC 生成的具体单态化类型/函数/方法实例），依次执行静态校验型装饰器（`DecoratorRoleKind::StaticValidate`）与声明级 `ComptimeBlockDecl`，并通过 `Phase4HookKey` 幂等集合 `ExecutedPhase4Hooks`（按钩子种类、目标声明/块指针、实例键与装饰器序号建键，避免同一容器内多个 `ComptimeBlockDecl` 或同一声明上多个校验装饰器键碰撞）保证多轮不动点不重复执行同一钩子<br>&emsp;e. 若初值求值、动态全局降级或校验块触发了新的泛型调用或顶层产物，调用 `drainFunctionWorklist` 后进入下一轮 | 全部编译期常量、`HirGlobalVar` 静态物化/动态初值体就绪 + 全部静态断言与校验装饰器通过 |
| **Phase 5** | 整个包封口 | `runPhase5SealPackage` | 1. 按确定性实例注册顺序为 Phase 3/4 [`ModuleInstantiationRegistry`](expand.md#arch-sema-decorators) 注入的**全部请求模块顶层产物**（含动态初始化全局变量与 `#[init]` 钩子）统一补配连续 `ExpandedOrder`<br>2. `GlobalAllocatorValidator` 扫描本包及 `Session.loadedDependencyModules()` 校验 `#[globalAllocator]` 唯一性、静态初始化资格与签名<br>3. `FfiSymbolConflictChecker` 校验包内所有 `#[linkImport]` / `#[linkExport]` 修饰符号冲突<br>4. `InitHookScheduler` 过滤 `DisambiguationProbe` 边，校验各 `priority` 组内同包依赖图无环，并按 [`basic-init-order`](../../semantic/01-basic-concepts.md#basic-init-order) 产出三阶段启动计划（负优先级 `#[init]` 组 → 模块依赖 SCC 缩点拓扑序与循环 SCC 内规范路径 UTF-8 字典序的运行期动态全局初始化序列 → 非负优先级 `#[init]` 组）<br>5. `ReachabilityCollector` 计算运行时跨模块符号计划 `EmittedSymbolPlan[]` 与跨包 `.inkmeta` `CheckedHirEvalBody` 发布集合<br>6. `RuntimeReflectPlanner` 为所有可达 `#[reflect]` 与多态类型封口 `TypeDesc` / `InterfaceIndexEntry` / RTTI 发射清单，并按 `PackageModules` 规范模块路径字典序将 `HirModulesById` 迁入 `SemaCompileOutput::HirModules` | 确定性 `HirModule[]` + `EmittedSymbolPlan[]` + `RuntimeReflectPlan` |

> [!NOTE]
> Phase 0–5 全部完成后，下游由 [`PackageCompiler`](../codegen/driver.md#arch-codegen-driver) 依次调用 [`BackendEmitter`](../codegen/driver.md#arch-codegen-driver)（驱动 [`GlobalDataEmitter` / `FunctionEmitter`](../codegen/emit.md#arch-codegen-functions)）发射 AOT 目标文件（Step 6A），再调用 [`InkMetaSerializer`](../inkmeta/schema.md#arch-inkmeta-reuse) 原子落盘 `.inkmeta`（Step 6B）。

## 核心类、字段与接口

```cpp
namespace ink::sema
{
    enum class SemaPhase : std::uint8_t
    {
        SessionInit = 0,
        ExpandDecls = 1,
        CheckSignaturesAndLayouts = 2,
        LowerBodiesAndFlow = 3,
        EvalGlobalsAndStaticValidate = 4,
        SealPackage = 5,
        Completed = 6,
    };

    enum class MonomorphTaskKind : std::uint8_t
    {
        FunctionOrMethod,
        NominalStaticFieldInit,
        StaticValidationHook,
        RequestorTopLevelOutput,
    };

    struct PendingMonomorphTask
    {
            MonomorphTaskKind Kind = MonomorphTaskKind::FunctionOrMethod;
            const hir::MonomorphKey* Key = nullptr; // 经 SemaSession::internMonomorphKey 驻留的稳定指针
            hir::DefId SpecificMemberDef;
            ModuleId RequestorModule;
            std::uint32_t TopLevelBatchIndex = 0; // 仅 RequestorTopLevelOutput 有效，索引 ModuleInstantiationRegistry 中的待展开原始 AST 批次
            std::uint32_t InstantiationDepth = 0; // 出队恢复模板递归深度栈，防止借工作队列绕过 TemplateMaxInstantiationDepth
            const struct InstantiationTraceNode* ParentTrace = nullptr;
            core::SourceId TriggerSource;
            core::SourceRange TriggerSpan;
    };

    enum class Phase4HookKind : std::uint8_t
    {
        ComptimeBlockDecl,
        StaticValidateDecorator,
    };

    struct Phase4HookKey
    {
            Phase4HookKind Kind = Phase4HookKind::ComptimeBlockDecl;
            hir::DefId TargetDeclDef;
            const frontend::ast::ComptimeBlockDecl* BlockAst = nullptr;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::uint32_t DecoratorOrdinal = 0;

            bool operator==(const Phase4HookKey& Other) const noexcept = default;
            std::size_t hash() const noexcept;
    };

    struct Phase4HookKeyHash
    {
            std::size_t operator()(const Phase4HookKey& Key) const noexcept
            {
                return Key.hash();
            }
    };

    struct ModuleScc
    {
            std::uint32_t SccIndex = 0;
            std::vector<ModuleId> Modules;
    };

    // SemaServices 唯一定义位于 sema/session/sema_services.h（见 session.md#arch-sema-session）。

    struct SemaCompileOutput
    {
            SemaCompileOutput();
            SemaCompileOutput(SemaCompileOutput&&) noexcept;
            SemaCompileOutput& operator=(SemaCompileOutput&&) noexcept;
            ~SemaCompileOutput(); // 类外定义，释放 Reachability / ReflectPlan 的不完整类型 unique_ptr

            bool Succeeded = false;
            std::vector<std::unique_ptr<hir::HirModule>> HirModules;
            std::unique_ptr<class ReachabilityCollector> Reachability;
            std::unique_ptr<class RuntimeReflectPlan> ReflectPlan;
    };

    class ModuleSccBuilder final
    {
        public:
            explicit ModuleSccBuilder(const class ModuleGraph& Graph);

            // 按 Tarjan 算法返回逆拓扑序（依赖方在后、被依赖方在前）的模块 SCC 列表。
            // 若检测到跨包依赖环，报告 INK-S0110 并返回空表。
            std::expected<std::vector<ModuleScc>, core::Diagnostic> buildTopologicalSccs(std::span<const ModuleId> PackageModules) const;

        private:
            const ModuleGraph& Graph;
    };

    class MonomorphWorklist final
    {
        public:
            MonomorphWorklist() = default;

            bool enqueue(PendingMonomorphTask Task);
            bool empty() const noexcept;
            PendingMonomorphTask popNext();
            std::size_t pendingCount() const noexcept;

        private:
            struct TaskDedupKey
            {
                    MonomorphTaskKind Kind = MonomorphTaskKind::FunctionOrMethod;
                    const hir::MonomorphKey* InstanceKey = nullptr;
                    hir::DefId MemberDef;
                    std::uint32_t TopLevelBatchIndex = 0; // 仅 RequestorTopLevelOutput 有效
                    // 仅 RequestorTopLevelOutput 编入 RequestorModuleIndex；共享 ODR 任务固定置 InvalidIndex 以跨模块去重。
                    std::uint32_t RequestorModuleIndex = ModuleId::InvalidIndex;

                    bool operator==(const TaskDedupKey& Other) const noexcept = default;
                    std::size_t hash() const noexcept;
            };

            struct TaskDedupKeyHash
            {
                    std::size_t operator()(const TaskDedupKey& Key) const noexcept
                    {
                        return Key.hash();
                    }
            };

            std::deque<PendingMonomorphTask> Queue;
            std::unordered_set<TaskDedupKey, TaskDedupKeyHash> Enqueued;
    };

    class SemaDriver final
    {
        public:
            explicit SemaDriver(class SemaSession& Session);
            ~SemaDriver(); // 类外定义，释放 OwnedServices 中全部阶段服务实例

            SemaCompileOutput compilePackage(std::span<const ModuleId> PackageModules);

            // 供 Phase 2/3/4 按需向阶段分离队列登记泛型函数/成员方法、静态字段初值、静态校验（名义类型、函数/方法及其内部局部类型）或请求模块顶层产物任务。
            void enqueueFunctionInstantiation(const hir::MonomorphKey* Key, hir::DefId SpecificMemberDef, ModuleId RequestorModule, std::uint32_t InstantiationDepth, const struct InstantiationTraceNode* ParentTrace, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void enqueueNominalStaticFieldInit(const hir::MonomorphKey* HostKey, hir::DefId StaticFieldDef, ModuleId RequestorModule, std::uint32_t InstantiationDepth, const struct InstantiationTraceNode* ParentTrace, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void enqueueStaticValidationForInstance(hir::DefId TargetDeclDef, const hir::MonomorphKey* InstanceKey, ModuleId RequestorModule, std::uint32_t InstantiationDepth, const struct InstantiationTraceNode* ParentTrace, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void enqueueRequestorTopLevelOutput(const hir::MonomorphKey* HostKey, std::uint32_t TopLevelBatchIndex, ModuleId RequestorModule, std::uint32_t InstantiationDepth, const struct InstantiationTraceNode* ParentTrace, core::SourceId TriggerSource, core::SourceRange TriggerSpan);

            // 供 QueryEngine(LowerFuncBody) 在 Phase 1/2/4 遇到跨声明或同 SCC 跨模块 comptime 调用时，
            // 在判环保护下按需推进目标容器展开、签名定型、传递依赖与具体函数体降级及流分析（按 BodyLookupKey 区分 @wrap 内层与合成生命周期体）。
            const hir::HirFuncBody* demandLowerConcreteFunction(const BodyLookupKey& Key, ModuleId RequestorModule);

            SemaPhase currentPhaseOf(ModuleId Module) const noexcept;
            const SemaServices& services() const noexcept;

        private:
            bool runPhase0InitializeSession(std::span<const ModuleId> PackageModules, std::vector<ModuleScc>& OutSccs);
            bool runPhase1ExpandDecls(const ModuleScc& Scc);
            bool runPhase2CheckSignatures(const ModuleScc& Scc);
            bool runPhase3LowerBodies(const ModuleScc& Scc);
            bool runPhase4EvalAndValidate(const ModuleScc& Scc);
            bool runPhase5SealPackage(std::span<const ModuleId> AllPackageModules, SemaCompileOutput& Output);
            bool drainFunctionWorklist();
            bool drainPhase4DeferredWorklist(const ModuleScc& Scc);
            hir::HirModule& ensureHirModule(ModuleId Module);

            SemaSession& Session;
            std::unique_ptr<struct OwnedPhaseServices> OwnedServices; // 独占拥有全部阶段服务实例（pimpl 避免 driver 头反向依赖子阶段头）
            SemaServices Services;
            MonomorphWorklist FunctionWorklist;
            MonomorphWorklist Phase4DeferredWorklist;
            std::unordered_set<Phase4HookKey, Phase4HookKeyHash> ExecutedPhase4Hooks; // 防止多轮不动点重复执行同一静态校验装饰器或 ComptimeBlockDecl
            std::unordered_map<std::uint32_t, SemaPhase> ModulePhases;
            std::unordered_map<std::uint32_t, std::unique_ptr<hir::HirModule>> HirModulesById;
    };
} // namespace ink::sema
```

## 错误恢复与失败传播规则

1. **阶段内错误容忍与中毒传播**：同一阶段内某一声明报错后，不中止整包扫描，而是将该声明的类型记为 `hir::SemTypeKind::Error` 或将查询状态记为 `QueryStatus::Failed`，继续检查同阶段内其余独立声明以一次汇报多处错误；下游遇到 `Error` 类型或失败查询结果时静默抑制连锁误报。
2. **阶段栅栏截断规则**：
   - Phase 0（自举、路径映射或跨包环）失败时直接返回 `Succeeded = false`，不进入 Phase 1。
   - Phase 1–4 在 SCC 推进中若产生任意 `DiagnosticSeverity::Error`，仍可在当前 SCC 完成可独立进行的 Phase 2/3 检查（以暴露更多类型与流错误），但**禁止进入 Phase 5 符号封口及下游 CodeGen / `.inkmeta` 发射**。
3. **无异常不变量**：所有阶段方法均返回 `bool`（`true` 表示本步未新增错误）或 `std::expected`；任何内部逻辑错误（例如对未注册 `ModuleId` 发起阶段推进）经 [`SemaDiagEmitter::emitIce`](diagnostics.md#arch-sema-diagnostics) 发射 [`INK-S9901`](diagnostics.md#ice-诊断码表) 并直接终止进程。
