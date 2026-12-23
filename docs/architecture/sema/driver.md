# `ink::sema::driver` 语义分析驱动与阶段管线

- **源码路径**：`src/include/ink/sema/driver/sema_driver.h`、`src/lib/sema/driver/sema_driver.cpp`
- **关联规范**：[`basic-module-cycle`](../../semantic/01-basic-concepts.md#basic-module-cycle)、[`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order)、[`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)、[`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase)

---

### arch-sema-driver

**三层混合驱动框架、六阶段栅栏与三次有界 AST 递归** `[DONE]`

Ink 允许同作用域后向引用、同包模块循环导入、编译期分支裁剪与 `@decorator` 动态注入声明，同时要求未被引用的非泛型函数（含非泛型宿主的方法）、声明级 `comptime { ... }` 与未实例化模板在各自规定时机完成静态检查。因此 `SemaDriver` 采用**“外层模块 SCC 阶段栅栏 + 内层 `QueryEngine` 按需记忆化拉取 + 旁路 `MonomorphWorklist` 待单态化队列”**的三层混合驱动架构：

| 驱动层级 | 机制与职责边界 |
| --- | --- |
| **外层：模块 SCC 阶段栅栏（Phase Barrier）** | 由 `ModuleSccBuilder` 对本包模块导入图执行 Tarjan 强连通分量（SCC）算法，按逆拓扑序（被导入方先于导入方；同 SCC 内按规范模块路径字典序）将每个 SCC 依次推过 Phase 1–4 栅栏，全部 SCC 完成后统一执行包级 Phase 5 封口。保证 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 的同作用域展开不动点与声明顺序确定，且不漏检非泛型函数与模板定义点 |
| **内层：`QueryEngine` 按需拉取与环检测** | 同一栅栏内遇到跨声明前向依赖（如返回类型中的 `(typeof(fn()))`、`array[i32, N]` 中的 `comptime const N`、装饰器调用 `declShape(B)`、`GlobalDeclType(G)` / `GlobalInitValue(G)`，或在 Phase 1/2/4 需提前解释执行同 SCC 中尚未降级为 HIR 的具体函数体）时，通过 [`QueryEngine`](query.md#arch-sema-query) 按 `QueryKey` 用[查询工作栈](query.md#1-压栈记忆化sfinae-缓存隔离与环截断)拉取目标并缓存结果，重复命中 `InProgress` 键时立即截断报告依赖环 |
| **旁路：阶段分离的单态化工作队列（`MonomorphWorklist`）** | 签名定型、布局计算或函数体检查命中泛型实例时，泛型名义类型同步完成字段展开与元数据/布局计算，按[函数与方法实例化流程](generics.md#arch-sema-generics-instantiate)将需要检查的函数体推入 `FunctionWorklist`（在 Phase 3 排空并在 Phase 4 触发新调用时循环再排空）；将泛型运行期静态字段初值、[静态校验项](expand.md#arch-sema-validation-items)（含泛型名义类型、泛型函数/方法及其内部局部类型）与[实例私有产物](expand.md#arch-sema-decorators)推入 `Phase4DeferredWorklist`（Phase 4 按不动点排空，之前的按需签名查询见[实例产物登记](expand.md#arch-sema-decorators)），既避免深层模板链耗尽宿主 C++ 调用栈，也杜绝静态校验提前至 Phase 3 |

## AST 的三次有界递归遍历与 HIR 硬切换边界

编译器不对 `ast::TranslationUnit` 做单趟从根到叶的穿透递归，而是按语法树层级将 AST 递归切分为三次有明确停止边界的递归下降遍历（Scoped Recursive-Descent Walks）：

1. **第 1 次 AST 递归（声明壳层 `ast::Decl`）—— 位于 Phase 1**
   - [`DeclExpander::expandModuleScc`](expand.md#arch-sema-expand) 与 `expandContainerOnDemand` 从 `TranslationUnit::Items` 的[筛选视图](expand.md#arch-sema-test-selection)出发，递归遍历模块顶层、`CompositeTypeDecl::Members`、`InterfaceDecl::Members`、`ExtendDecl::Members` 及命中的声明级 `ComptimeDeclIf` / `ComptimeDeclFor`。
   - **停止边界**：遇到 `FuncDecl::Body`（`BlockStmt*`）、`VarBinding::Init` 与普通字段/形参的 `TypeNode*` 立即停止下探；遇到带 `TemplateHeader` 的泛型声明，先按[宿主展开流程](expand.md#arch-sema-expand)处理本层挂载，再调用 [`TemplatePhase1Checker::checkTemplateDefinition`](generics.md#arch-sema-generics-phase1) 检查非依赖壳与非依赖表达式（跳过 `comptime if / for` 分支体内部），按[定义点绑定](generics.md#arch-sema-generics-phase1)收束后再固化 `TemplateSkeleton`。
   - **局部表达式切入**：仅在求值声明级 `comptime if` 条件、`comptime for` 迭代源、非依赖属性、动态名 `$#(Expr)` 或展开期 `@decorator` 实参时，局部调用 [`TypeChecker::checkExpr`](check.md#arch-sema-typecheck) 产出临时 `HirExpr` 交由 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 求值，再经 [`QuoteSpliceEngine`](expand.md#arch-sema-quote-splice) 将 `Parser::parseCodeSlot` 产出的新 `ast::Decl*` 原位拼入容器继续递归。
2. **第 2 次 AST 递归（签名与类型树 `ast::TypeNode`）—— 位于 Phase 2**
   - [`TypeResolver::resolveTypeNode`](types.md#arch-sema-type-resolve) 对所有非泛型声明头上的形参类型、返回类型、基类/接口列表、`extend` 目标与字段 `TypeNode*` 执行自底向上递归（`PointerType`、`ReferenceType`、`FuncType`、`NamedType`、`ParenType`）。
   - 遇到具体泛型类型实例（如 `a.Box[i32]`）时同步调用 [`TemplateInstantiator::instantiateNominalType`](generics.md#arch-sema-generics-instantiate) 恢复模板 AST 并对其实例成员跑第 1、2 次递归算出字节布局；遇到值泛型实参、`array` 长度或 `(typeof(expr))` 时局部调用 `checkExpr` / `ComptimeEvaluator`。
3. **第 3 次 AST 递归（语句与表达式树 `ast::Stmt` + `ast::Expr` 双向递归）—— 位于 Phase 3 与 Phase 4**
   - [`TypeChecker::checkAndLowerFunctionBody`](check.md#arch-sema-typecheck)（Phase 3）与全局变量初始化器检查（Phase 4）通过 `checkStmt` 与双向 `checkExpr(ExprAst, ExpectedType)` 递归遍历函数体与初值 AST：自顶向下传递期望类型，自底向上合成规范 `TypeId`、`PlaceCategory` 与 `IsUnalignedPacked`，原位裁剪未命中的语句级 `ComptimeIfStmt` / `ComptimeForStmt`、平铺 `${ ... }`、执行语句级 `ComptimeBlockStmt`、脱糖运算符/集合/`for-in`/`?.`/`orelse`，再按 [HIR 构建器的封口顺序](../hir/builder.md#arch-hir-builder)将可变视图交由 [`FlowAnalyzer`](flow.md#arch-sema-flow) 回填，成功后冻结，全程不修改原始 AST。
   - **AST 到 HIR 的硬切换边界**：`HirFuncBody` 一旦封口，后续的 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime)、`.inkmeta` 的 [`CheckedHirEvalBody`](../inkmeta/schema.md#arch-inkmeta-bodies) 序列化以及 [`GlobalDataEmitter` / `FunctionEmitter`](../codegen/emit.md#arch-codegen-functions) **全部直接在 `HirStmt` / `HirExpr` 树上工作，不再回访原始 AST**。跨包还需按[模板发布范围](emission.md#arch-sema-template-reachability)保留独立的语法与绑定。

## 六道阶段栅栏（Phase 0 – Phase 5）与精确执行序

> [!IMPORTANT]
> 静态校验型装饰器（[`DecoratorRoleKind::StaticValidate`](expand.md#arch-sema-decorators)）与声明级 `comptime { ... }` 必须排在 **Phase 4**（本轮所需的函数体与全局静态初值就绪之后），绝不可提前至 Phase 2 或 Phase 3；否则声明级 `comptime { ... }` 调用同模块普通函数或验证在 Phase 3 首次实例化的泛型类型布局时会丢失可执行函数体，违反 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 第 5 步。

> [!NOTE]
> **同模块与同 SCC 跨阶段重入协议**：当同模块展开期或同包循环导入 SCC 内，模块 `A` 在 **Phase 1** 或 **Phase 2** 的声明级 `comptime if`、`comptime for`、非依赖属性或展开期 `@decorator` 中引用同模块或同 SCC 模块 `B` 尚未完成 Phase 1–3 的声明时，由 `QueryEngine` 按需推动有界前置链（包括 `AttributeDefRegister`、`DecoratorDefRegister`、`NominalInfoBuild`、`ExtendValidate` 与 `SemaDriver::demandLowerConcreteFunction`）：
> - **目标容器展开**。先按目标声明和实例定位直接容器。若容器尚未完成且不在活跃栈上，按需进入它的 `ExpandDeclScope`，包括同 SCC 的其他模块。若容器已在展开，调用已预登记的顶层函数或静态方法可直接推进下列前置查询，前提是该调用不需要完整成员表。保留查找依赖，按[展开等待与复核](expand.md#arch-sema-expansion-recheck)处理未决名称和新增候选。不能把活跃容器标成已完成，也不能用部分骨架回答 `declShape`、`typeInfo` 等要求完整结果的查询。
> - **属性与展开期装饰器先行**：在进入 `DeclSignature(compute)` 之前，**必须先按需完成目标函数自身上的 `QueryKind::BuiltinAttrDecode(compute)`（前签名语法/互斥解码）及全部待执行展开期装饰器（尤其是 `@wrap`）**，避免前向调用在 `@wrap` / `#[linkImport]` / `#[noreturn]` / `#[abi]` 生效前提前降级并永久缓存未包装的 `HirFuncBody`。
> - **函数体与环检测**。依次推进 `DeclSignature`、`LowerFuncBody`（含 `FlowAnalyzer`）和 `ComptimeEvaluator`。传递调用、实例化、层次或布局查询也经各自的[查询键](query.md#查询种类与键定义)推进，确实重入活跃容器展开或函数体降级时由查询引擎报告对应环。回归时，`struct S { comptime if (enabled()) ${ var x: i32; } static comptime func enabled() -> bool { return true; } }` 应生成 `x`。若改为读取 `typeInfo(S).fields` 决定是否生成 `x`，展开时报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100)。

### arch-sema-bootstrap-timing

**语言项的校验时机** `[DONE]`

[语言项绑定](session.md#arch-sema-core-items)负责声明身份、形状和注入内容。[驱动](../toolchain/driver/inkc.md#arch-driver-bootstrap-identity)按会话的 `BootstrapMode` 划分依赖与本包的校验时机。

| 模式 | Phase 0 核验已加载依赖 | 本包待完成的绑定 |
| --- | --- | --- |
| `Normal` | `std.builtin`、`std.core` | 发行构建器指定的[上层标准库语言项](session.md#arch-sema-task-items)及[集合模块私有操作](session.md#arch-sema-core-items) |
| `NoCore` | `std.builtin` | 无，不等待核心包 |
| `BuildingBuiltin` | 无 | 先预登记并为源码声明留槽，再构建 `std.builtin` |
| `BuildingCore` | `std.builtin` | 构建 `std.core` |
| `BuildingStdConcurrency` | `std.builtin`、`std.core` | [并发模块私有原语](session.md#arch-sema-core-items)及[内存序与锁守卫](session.md#arch-sema-task-items) |

构建本包时，Phase 1 复用预留作用域，将源码声明头绑定到对应槽。解析声明间依赖可使用预登记身份。Phase 2 在所需签名、字段与布局就绪后完成对应形状校验，并在方法体检查前完成内建操作绑定。若展开期查询提前需要某项的具体形状或实现，先按需推进它的前置查询和校验，禁止用预留槽代替已验证结果。发布前核对本包必需项完整性。

## 各阶段输入与输出

| 阶段 | 作用域粒度 | 驱动方法 | 精确执行步骤 | 产出与后置不变量 |
| --- | --- | --- | --- | --- |
| **Phase 0** | 包会话装配与静态导入图 | `runPhase0InitializeSession` | 1. 前置装配由[包编译驱动](../codegen/driver.md#arch-codegen-driver)或[只检查入口](../toolchain/workspace/scheduler.md#arch-workspace-check) 在调用 `compilePackage(PackageModules)` 前完成（挂载依赖视图 并注册本包 `ParsedUnit`，`ink::sema` 本身不反向依赖 `inkmeta`）；按[自举模式](#arch-sema-bootstrap-timing)核对依赖<br>2. 复核本包已注册模块的规范路径一一对应与物理别名（[`ModulePathResolver`](resolve.md#arch-sema-module-graph)）<br>3. 从[单测声明筛选](expand.md#arch-sema-test-selection)后的输入扫描静态语法 `import` 构建保守依赖图（对 `from m import x` 保守同时记录对 `m` 与若存在的子模块 `m.x` 的 `ModuleDepKind::ConservativeCandidate` 候选边，确保同包循环导入落入同一 SCC），验证跨包无环并计算 Tarjan SCC 逆拓扑序列 | 保守 `ModuleGraph` + 有序 `ModuleScc[]` |
| **Phase 1** | 单个模块 SCC | `runPhase1ExpandDecls` | 1. 为 SCC 内全部模块建立或复用根作用域（按[自举模式](#arch-sema-bootstrap-timing)挂载已验证的依赖）并统一调用[静态名预登记](expand.md#单个声明容器的确定性展开算法) `preregisterStaticDecls`，使同 SCC 互导入模块立即对彼此可见<br>2. 先对各模块 `ImportDecl` 节点经 `AttributeResolver::evalSyntaxNodeAttributes` 按[语法挂载](expand.md#arch-sema-attr-pipeline)求值导入属性，再绑定显式 `import`、`from ... import`（四态消歧）与可见 `extend`；随后在 [`ExpansionDeferTrap`](query.md#arch-sema-query) 保护下与 `DeclExpander::expandModuleScc`（**第 1 次 AST 递归**）在 SCC 内交替迭代至不动点（遇阻时执行[展开复核](expand.md#arch-sema-expansion-recheck)）：求值非依赖属性、展开参数/模板参数/`where`/基类/条件/循环/拼接/动态名/展开期装饰器，所有针对同 SCC 模块的 `from B import ...` 与 `from B import *` 保持暂挂追踪并在每轮及 SCC 展开与顶层 `#[init]` 前签名属性解码收敛后经 `ImportBinder::rebindDeferredSameSccImports` 终审重同步，经 `ModuleGraph::replaceDependencies` 清除 Phase 0 的 `ConservativeCandidate` 边并定格精确的 `ExplicitImport` 与 `DisambiguationProbe` 边，完成[模板定义点绑定](generics.md#arch-sema-generics-phase1)并冻结 `TemplateSkeleton`<br>3. 登记[容器内声明位置](expand.md#arch-sema-decl-position) | 展开后声明表 + 模板骨架 + 精确导入图 + 稳定声明序 |
| **Phase 2** | 单个模块 SCC | `runPhase2CheckSignatures` | 1. 经 `QueryEngine(BuiltinAttrDecode)` 完成内建属性前签名解码（`BuiltinAttrDecoder::decodePreSignatureForDecl`），经 `QueryEngine(DeclSignature)` 解析所有非模板函数/方法/构造器签名，经 `QueryEngine(GlobalDeclType)` 解析全部顶层与静态变量声明类型（**第 2 次 AST 递归**，两类查询严格互斥，见 [`query.md`](query.md#arch-sema-query)）<br>2. 检查透明 `using` 环、枚举判别值、类单继承与虚覆写、接口层级/消歧/显式实现与兑现、经 `QueryEngine(ExtendValidate)` 完成 `extend` 目标规范化与登记冲突校验，以及模块级/类型级重载共存校验（[`OverloadCoexistenceChecker`](types.md#arch-sema-nominal-hierarchy)）<br>3. 经 `QueryEngine(NominalInfoBuild)` 对所有具体名义类型填充 `NominalTypeInfo`（含 `IsComptimeOnly` 与 `EnumVariants`），并对全部具体类填充 `VTableLayout`（见 [HIR 类型表](../hir/types.md#arch-hir-types)）；完成全部签名与层级后执行 [`BuiltinAttrDecoder::validatePostSignatureContext`](expand.md#arch-sema-attr-pipeline)，后续阶段读取已校验的属性摘要；对全部具体名义类型按[布局与声明检查顺序](types.md#arch-sema-layout-ffi)执行校验并填充适用的 `TypeLayout`，对非 `IsComptimeOnly` 类型完成 `InterfaceTableLayout`、FFI 资格与 `TypeKey` 计算<br>4. 对本轮已定型的声明执行[公开签名校验](resolve.md#公开签名校验)<br>5. 按[实例化流程](generics.md#arch-sema-generics-instantiate)将已确定需要实现的入口压入 `FunctionWorklist`，静态字段初值、静态校验与实例私有产物压入 `Phase4DeferredWorklist` | 全部非泛型签名、元数据、布局、虚表与接口表封口 |
| **Phase 3** | 单个模块 SCC | `runPhase3LowerBodies` | 1. 遍历 SCC 内不属于泛型实例的全部非模板带体函数/方法/构造器/`__init__`/`__deinit__`/`Wrap` 包装体，统一请求 `QueryEngine(LowerFuncBody)`。除[已绑定的反射内建方法](session.md#arch-sema-builtin-methods)外执行**第 3 次 AST 双向递归**。两条路径均经 `HirBuilder::sealBeforeFlow` 产出 [`MutableHirFuncBody`](../hir/builder.md#arch-hir-builder)<br>2. 立即构造单函数 [`FlowAnalyzer`](flow.md#arch-sema-flow) 回填 `DropFlag`、`AssignmentMode`、`ReturnTransferKind`、构造检查与发散校验，并调用 `HirBuilder::finalizeAfterFlow` 冻结<br>3. 调用 `drainFunctionWorklist` 循环出队实例化所需的泛型函数与成员方法（按任务携带的 `InstantiationDepth` 与 `ParentTrace` 恢复模板深度栈，并按需从依赖 `.inkmeta` 懒解码 `TemplateAstBody`），直至 `FunctionWorklist` 清空（不触发 Phase 4 静态校验） | SCC 内本阶段要求检查的全部函数 `HirFuncBody` 就绪并完成流校验 |
| **Phase 4** | 单个模块 SCC | `runPhase4EvalAndValidate` | 1. 循环执行不动点直至 `FunctionWorklist` 与 `Phase4DeferredWorklist` 同时清空：<br>&emsp;a. 出队 `InstanceOutput`，处理[实例私有产物](expand.md#arch-sema-decorators)并收集其全局、静态字段与钩子<br>&emsp;b. 收集 SCC 内全部顶层 `comptime const` 与非泛型 `static comptime const`，主动调度 `QueryEngine(ComptimeConstEval)` 确保未被引用的编译期常量亦完成求值校验<br>&emsp;c. 收集 SCC 内全部运行期全局变量、非泛型静态字段及已出队的泛型运行期静态字段，按[全局初始化分类](query.md#arch-sema-global-init)区分 `ExternImport` 与本地定义，将分类结果按原声明与实例键加入 `PendingGlobals`，同键重入复用结果<br>&emsp;d. 按[静态校验项](expand.md#arch-sema-validation-items)的展开序恢复词法环境并执行，用 `ExecutedPhase4Hooks` 按校验项与具体实例去重。重复排空时跳过已执行项<br>&emsp;e. 按[发射计划](emission.md#arch-sema-emission)核对新增入口及依赖，若任一队列新增任务，调用 `drainFunctionWorklist` 后进入下一轮<br>2. 两队列排空后按[声明位置](expand.md#arch-sema-decl-position)遍历 `PendingGlobals` 的本轮有效项，以 `PublishedGlobals` 核对同一原声明和实例只调用一次 `HirModule::addGlobalVar`。仅验证的项按[名义类型实例化](generics.md#arch-sema-generics-instantiate)过滤。后续 SCC 再次请求已发布项时复用原记录，不重排启动动作<br>3. 生成[单测分派入口与索引](emission.md#单测函数的可达性) | 全部编译期常量、导入登记与本地 `HirGlobalVar` 初值就绪 + 全部静态断言与校验装饰器通过 |
| **Phase 5** | 整个包封口 | `runPhase5SealPackage` | 1. `GlobalAllocatorValidator` 扫描本包及 `Session.loadedDependencyModules()` 校验 `#[globalAllocator]` 唯一性、静态初始化资格与签名<br>2. 调用 [`FfiSymbolConflictChecker`](emission.md#arch-sema-link-symbols) 执行语义阶段的符号检查，保留跨包核验所需的声明<br>3. `InitHookScheduler` 生成各模块的 [`DynamicInitEntries`](../hir/nodes.md#arch-hir-containers)，将[实例启动计划](emission.md#arch-sema-init-order)另存到 `SemaCompileOutput::InstanceStartupPlans`<br>4. `ReachabilityCollector` 完成[程序入口的选择](emission.md#程序入口的选择)，纳入[模板延迟引用](emission.md#arch-sema-template-reachability)，计算运行时跨模块符号计划 `EmittedSymbolPlan[]` 与跨包 `.inkmeta` `CheckedHirEvalBody` 发布集合。此时所需的具体实现均须已就绪，封口不再实例化方法体<br>5. `RuntimeReflectPlanner` 消费[运行期类型收集结果](emission.md#arch-sema-template-reachability)，先通过[名称预检](reflect.md#arch-sema-reflect-comptime)，失败时终止计划并交付语义错误，成功后封口 `TypeDesc` / `InterfaceIndexEntry` / RTTI 发射清单，并按 `PackageModules` 规范模块路径字典序将 `HirModulesById` 迁入 `SemaCompileOutput::HirModules`<br>6. [`SymbolMangler`](types.md#arch-sema-mangler) 生成 `SemaCompileOutput::CompactSymbols` | 确定性 `HirModule[]` + `EmittedSymbolPlan[]` + `RuntimeReflectPlan` |

> [!NOTE]
> Phase 0–5 全部完成后，由 [`PackageCompiler`](../codegen/driver.md#arch-codegen-driver) 驱动 AOT 发射和包发布。

### arch-sema-instantiation-order

**实例化的首次请求顺序与复验** `[DONE]`

[实例化深度](../../semantic/07-generics.md#gen-packs-and-value-params)按本节的顺序确定。实现可并行准备，但须与以下单线程次序得到相同的首次请求、深度及失败位置。

1. 用 Phase 0 保守图的 SCC 顺序。每次从全部前置已完成的 SCC 中选规范模块路径最小者（每个 SCC 取其最小成员路径，按 UTF-8 字节序比较）。每个 SCC 按[阶段表](#arch-sema-driver)中的阶段和子步骤处理，不因精确导入图取代保守图而中途重排。子步骤内按模块路径，再按[逐层声明位置](expand.md#arch-sema-decl-position)处理根。尚未归并序号的展开工作按[容器遍历](expand.md#单个声明容器的确定性展开算法)建立的顺序及各自产物次序处理，每轮同批唤醒的项沿用原工作项顺序。
2. 根内遇到同步依赖立即深入，再回到请求点。按专门规则规定的检查和[求值顺序](../../semantic/01-basic-concepts.md#basic-exec-order)处理有序操作，其余语法子项按书写顺序。无序集合（含同批候选）按定义模块路径、声明位置链、实例的规范实参及成员位置依次比较，类型按[规范类型键](../../semantic/09-layout-and-ffi.md#ffi-type-key)字节序，值按同一编码的类型和值表示。对尚未代入的候选先比较声明来源，不为排序抢先实例化。不得由哈希迭代、会话编号、缓存命中或线程完成顺序决定。
3. 在首次请求的[深度检查](generics.md#arch-sema-generics-instantiate)通过后立即登记实例和来源链，延迟正文入队时保留该次 `InstantiationDepth` 和 `ParentTrace`。同一工作项的重复入队、提前按需执行和验证升为发布均沿用首项。函数队列按首次入队次序取项。Phase 4 每个子步骤开始时划出本轮该类任务，按阶段表规定的声明或校验顺序处理，余下同类任务按首次入队次序，同一步中新到的任务留到下轮。已经按需完成的任务出队时不再执行。合法函数递归只复用已定签名，须实际重入活动查询的依赖仍按[查询环](query.md#1-压栈记忆化sfinae-缓存隔离与环截断)处理。
4. 对每一首次登记，保留根、请求点、父实例、实例与深度，并随其[查询版本](query.md#arch-sema-candidate-results)及[展开尝试](expand.md#arch-sema-expansion-recheck)提交或撤销。[候选间命中](query.md#arch-sema-candidate-results)按命中方的上下文处理。被淘汰的试探不能把私有深度留给后续正式请求。已提交的独立验证任务沿用其登记。重算若改变首项，撤销受影响的后续深度及队列去重记录，按上述顺序重放。
5. [同包整次成功结果](../inkmeta/schema.md#arch-inkmeta-reuse)通过输入、次序规则版本和生效限制的完整复验后可沿用原证明。跨请求的局部命中须能在当前已展开集合上按原次序重放每条实例请求（包括先前命中过的边），核对首项及父链，再接受结果。缺少轨迹、上下文不同或仅有已编译正文时，按定义重新走请求流程，不能把导入方要新展开的实例预标为已完成。依赖包自行检查完毕且消费端无需展开的普通定义不重新计入本包。

回归让 `F[i32]` 的正文首次请求 `G[i32]`，分别用浅层和接近上限的链到达 `F`。交换物理模块输入顺序、缓存冷热、队列预取与实际完成次序，核对首次触发点、诊断和调用链一致。再交换规范根顺序并使深链先同步请求，验证仅当确有超限的新展开时才报错。

### arch-sema-candidate-commit

**候选收尾** `[DONE]`

`finishCandidateEffects` 在本候选各阶段的试探窗口都已退出后调用一次。先调用 `finishCandidateReads` [移交候选读依赖](query.md#arch-sema-query-dependencies)，再调用 `finishCandidateResults` [提交或回滚暂存查询](query.md#arch-sema-candidate-results)。两者使用同一个 `Selected`。取出该候选的延迟任务和[实例产物计划](expand.md#arch-sema-decorators)，按[候选副作用归属](diagnostics.md#arch-sema-candidate-effects)处理。调用前须保持 `CandidateDiagnostics` 地址稳定，处理后从各暂存表删除该键。后续具体请求命中共享结果时，须处理该结果尚未提交的副作用。

[定义体验证任务](generics.md#arch-sema-generics-instantiate)绕过 `CandidateTasks`，在所属展开尝试提交后归入 `Phase4DeferredWorklist`。`ValidationOnly` 任务可以查询和校验静态字段，但不单独进入 `PendingGlobals`。同一去重键再次请求正式发布时，`enqueue` 将待办提升为正式任务。已执行的任务保留验证结果，提升时只补登记正式产物，不重跑校验。验证中按需派生的任务保留同一限制，另有正式来源时才获发布资格。

### arch-sema-load-failure

**懒加载失败的传递** `[DONE]`

1. 发现 [`ModuleLoadError`](session.md#arch-sema-session) 时，能返回该类型的接口原样上交。转入 `bool`、诊断或其他无法携带它的结果前，调用 `SemaSession::recordModuleLoadFailure` 保存原始错误并中止本次请求。不得改写成中间转发包的路径、查找未命中、候选淘汰或展开暂挂。
   - 懒读的 I/O 失败用 `ModuleLoadErrorKind::Io` 保存原生错误、实际路径及含阶段的消息，交付方按[工具诊断](../toolchain/diagnostics.md#arch-toolchain-diagnostics)处理。不能把读失败归为损坏的记录。
2. `compilePackage` 在除[请求取消](query.md#arch-sema-query-cancellation)外的所有退出路径检查 `firstModuleLoadFailure()`。有值时将首错完整复制到 `SemaCompileOutput::LoadFailure`，置 `Succeeded = false`，不发布部分结果。成功或仅有普通语义错误时该字段为空。包驱动按[依赖挂载与回退](../codegen/driver.md#arch-codegen-dependency-fallback)处理，不能从诊断文本反推失败包。
3. 回归覆盖 C 经 B 读取 A 的模板失败。输出须保留 A 的原始路径、错误种类、消息、分区、记录索引和字节偏移。另测 B 自身损坏与普通未定义名称，三者应可区分。

### arch-sema-target-failure

**目标能力错误的交付** `[DONE]`

进入[外部符号封口](emission.md#arch-sema-link-symbols)时，`runPhase5SealPackage` 对已定型并取得布局的具体外链签名先进行[装饰参数字节数](../hir/types.md#装饰参数字节数)预检。字节数不可表示时把位置与原因写入 `Output.TargetFailure`，使 `Succeeded` 为假并停止，不能继续分类、调用修饰器或生成截断的符号。该失败由[包驱动](../codegen/driver.md#arch-codegen-diagnostics)处理。Sema 不依赖后端诊断类型，也不据此淘汰重载候选。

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
        InstanceOutput,
    };

    struct PendingMonomorphTask
    {
            MonomorphTaskKind Kind = MonomorphTaskKind::FunctionOrMethod;
            const hir::MonomorphKey* Key = nullptr; // 经 SemaSession::internMonomorphKey 驻留的稳定指针
            hir::DefId SpecificMemberDef;
            ModuleId RequestorModule;
            const struct StaticValidationItem* ValidationItem = nullptr; // 仅 StaticValidationHook 有效
            bool ValidationOnly = false;
            std::size_t OutputGeneration = 0; // InstanceOutput 对应的计划代次
            std::uint32_t InstantiationDepth = 0; // 出队恢复首次请求的模板展开深度，防止借工作队列绕过 TemplateMaxInstantiationDepth
            const struct InstantiationTraceNode* ParentTrace = nullptr;
            core::SourceId TriggerSource;
            core::SourceRange TriggerSpan;
    };

    struct Phase4HookKey
    {
            const StaticValidationItem* Item = nullptr;
            const hir::MonomorphKey* InstanceKey = nullptr;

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

    struct TargetCapabilityFailure
    {
            core::SourceId Source;
            core::SourceRange Span;
            std::string Description;
    };

    struct SemaCompileOutput
    {
            SemaCompileOutput();
            SemaCompileOutput(SemaCompileOutput&&) noexcept;
            SemaCompileOutput& operator=(SemaCompileOutput&&) noexcept;
            ~SemaCompileOutput(); // 类外定义，释放 Reachability / ReflectPlan 的不完整类型 unique_ptr

            bool Succeeded = false;
            bool Cancelled = false;
            std::optional<ModuleLoadError> LoadFailure;
            std::optional<TargetCapabilityFailure> TargetFailure;
            std::vector<std::unique_ptr<hir::HirModule>> HirModules;
            std::vector<hir::HirInstanceStartupPlan> InstanceStartupPlans;
            std::unique_ptr<class ReachabilityCollector> Reachability;
            std::unique_ptr<class RuntimeReflectPlan> ReflectPlan;
            std::vector<struct CompactSymbol> CompactSymbols;
    };

    class ModuleSccBuilder final
    {
        public:
            explicit ModuleSccBuilder(const class ModuleGraph& Graph);

            // Tarjan 分组后按 arch-sema-instantiation-order 返回逆拓扑序（依赖方在后、被依赖方在前）的模块 SCC 列表。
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
            std::vector<PendingMonomorphTask> takeBatch(MonomorphTaskKind Kind); // Phase 4 取本步骤开始时的同类项，其余保持顺序
            PendingMonomorphTask popNext();
            std::size_t pendingCount() const noexcept;

        private:
            struct TaskDedupKey
            {
                    MonomorphTaskKind Kind = MonomorphTaskKind::FunctionOrMethod;
                    const hir::MonomorphKey* InstanceKey = nullptr;
                    hir::DefId MemberDef;
                    const StaticValidationItem* ValidationItem = nullptr;
                    std::size_t OutputGeneration = 0;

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

            void finishCandidateEffects(struct CandidateDiagnostics& Candidate, bool Selected);

            // 供 Phase 2/3/4 按需向阶段分离队列登记泛型函数/成员方法、静态字段初值、静态校验（名义类型、函数/方法及其内部局部类型）或实例私有产物任务。
            void enqueueFunctionInstantiation(const hir::MonomorphKey* Key, hir::DefId SpecificMemberDef, ModuleId RequestorModule, std::uint32_t InstantiationDepth, const struct InstantiationTraceNode* ParentTrace, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void enqueueNominalStaticFieldInit(const hir::MonomorphKey* HostKey, hir::DefId StaticFieldDef, ModuleId RequestorModule, std::uint32_t InstantiationDepth, const struct InstantiationTraceNode* ParentTrace, core::SourceId TriggerSource, core::SourceRange TriggerSpan, bool ValidationOnly = false);
            void enqueueStaticValidationForInstance(const StaticValidationItem& Item, const hir::MonomorphKey* InstanceKey, ModuleId RequestorModule, std::uint32_t InstantiationDepth, const struct InstantiationTraceNode* ParentTrace, core::SourceId TriggerSource, core::SourceRange TriggerSpan, bool ValidationOnly = false);
            void enqueueInstanceOutput(const hir::MonomorphKey* HostKey, std::size_t OutputGeneration, ModuleId RequestorModule, std::uint32_t InstantiationDepth, const struct InstantiationTraceNode* ParentTrace, core::SourceId TriggerSource, core::SourceRange TriggerSpan);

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
            std::unordered_map<InstantiatedDeclKey, hir::HirGlobalVar, InstantiatedDeclKeyHash> PendingGlobals;
            std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> PublishedGlobals;
            std::unordered_map<const CandidateDiagnostics*, std::vector<PendingMonomorphTask>> CandidateTasks;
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
