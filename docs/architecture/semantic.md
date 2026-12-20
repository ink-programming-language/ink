# `ink::sema` 编译器语义分析架构契约 `[DONE]`

本文定义 `ink::sema` 的目标架构与核心类接口。[语言规则](../semantic/README.md)及其[稳定编号](../semantic/README.md#稳定规则编号约定)不随内部类或处理流程的调整而改变。[设计状态](../semantic/README.md#状态标记约定)与[实现进度](../../README.md)分开记录。

**目标编译流程**

[`AST`](../../src/include/ink/frontend/parser/parser.h) → [Sema](#arch-sema-session) → [单层定型 HIR](hir.md#arch-hir) → [LLVM IR 与 AOT / InkVM 后端](codegen.md#arch-codegen)

Sema 以包（及包内循环导入模块构成的强连通分量）为单位解析声明、展开编译期结构、执行两阶段模板检查与按需单态化，将具体函数与全局变量脱糖为 [`ink::hir`](hir.md#arch-hir) 并完成流敏感校验，同时输出包级语义元数据 [`.inkmeta`](inkmeta.md#arch-inkmeta)。编译器不设独立的 CFG 级 MIR；结构化清理、两阶段构造完成点与移动检查直接在 HIR 上完成，由 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 与 [`LLVMCodeGen`](codegen.md#arch-codegen) 共用同一份 `HirFuncBody`。

| Sema 核心类 | 核心职责 |
| --- | --- |
| `SemaDriver` | 以[三层混合驱动模型](#arch-sema-driver)按模块 SCC 推进五道阶段栅栏并排空 `MonomorphWorklist` |
| `SemaSession` | 维护[模块身份、声明表、规范类型表](#arch-sema-session)、[语言项绑定](#arch-sema-core-items)、[卫生标记表](comptime.md#arch-sema-quote-hygiene)与模块级实例化产物登记表 |
| `SemaContext` | 持有前端服务与配置，在基础模块预登记阶段[注册内置属性](#arch-sema-attr-pipeline) |
| `ModuleInterface` | 统一封装源码模块与[依赖包 `.inkmeta`](inkmeta.md#arch-inkmeta) 的按需查询入口 |
| `QueryEngine` | 管理[细粒度语义查询依赖图、结果缓存与环检测](#arch-sema-session) |
| `NameResolver` | 维护词法作用域图、导入合并、可见 `extend` 扩展表与卫生名称查找 |
| `AttributeResolver` / `BuiltinAttrDecoder` | 执行[属性实参匹配、编译期求值与内置属性解码](#arch-sema-attr-pipeline) |
| `DeclExpander` | 执行第 1 次 AST 声明壳递归，按 [`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order) 驱动声明级展开并构建 `TemplateSkeleton` |
| `TemplateInstantiator` | 在调用方按 `MonomorphKey` 执行实参推导、`where` 短路求值与类型/函数单态化 |
| `TypeChecker` | 执行第 2 次 `TypeNode` 递归与第 3 次 `Stmt`/`Expr` 双向递归，脱糖并通过 [`HirBuilder`](hir.md#arch-hir-builder) 一遍构建 `HirFuncBody` |
| `FlowAnalyzer` | 在 `HirFuncBody` 树上执行[构造器字段确定性初始化](#arch-sema-construction)、移动状态跟踪、`DropFlag` 分配、[赋值写入模式判定](#arch-sema-hir-hooks)与 `defer` 冲突检查 |
| `ReachabilityCollector` | 分析跨包模板、默认参数与可求值体的可达符号，确定[符号导出范围与 `linkonce_odr` 发射计划](#arch-sema-emission) |
| `ComptimeEvaluator` | 在 HIR 树上执行[静态初值求值](#arch-sema-session)、[属性与装饰器求值](#arch-sema-attr-pipeline)、[片段插值](comptime.md#arch-sema-quote-hygiene)与跨期常量物化 |

---

### arch-sema-driver

**三层混合驱动框架、AST 分层递归遍历与端到端串联** `[DONE]`

Ink 允许同作用域后向引用、同包模块循环导入、编译期分支裁剪与 `@decorator` 动态注入声明，同时要求未被引用的具体函数与未实例化模板在定义点完成静态检查。因此 `SemaDriver` 采用**“外层模块 SCC 阶段栅栏 + 内层 `QueryEngine` 按需记忆化拉取 + 旁路 `MonomorphWorklist` 待单态化队列”**的三层混合驱动架构：

| 驱动层级 | 机制与职责边界 |
| --- | --- |
| **外层：模块 SCC 阶段栅栏（Phase Barrier）** | 对本包内 `import` 图求 Tarjan 强连通分量（SCC），按拓扑序将每个 SCC 依次推过五道固定栅栏，保证 [`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order) 的同作用域展开不动点与声明顺序确定，且不漏检未调用的具体函数与模板定义点 |
| **内层：`QueryEngine` 按需拉取与环检测** | 同一栅栏内遇到跨声明前向依赖（如返回类型中的 `(typeof(fn()))`、装饰器调用 `declShape(B)`、`GlobalInitValue(A) → GlobalInitValue(B)`）时，以 `QueryKey` 压栈递归拉取目标并缓存结果，重复命中 `InProgress` 键时立即截断报告依赖环 |
| **旁路：`MonomorphWorklist` 待单态化队列** | 签名定型或函数体检查命中泛型实例时，泛型类型同步完成字段布局及早展开并将活跃非模板方法压入队列，泛型函数调用同样压入队列；在栅栏三循环出队生成调用方本地 `HirFuncBody` 直至队列排空，避免深层模板调用链耗尽编译器宿主 C++ 调用栈 |

**AST 的三次有界递归遍历与 HIR 切换边界**

编译器不对 `ast::TranslationUnit` 做单趟从根到叶的穿透递归，而是按语法树深度将 AST 递归切分为三次有明确停止边界的递归下降遍历（Scoped Recursive-Descent Walks）：

1. **第 1 次 AST 递归（声明壳层 `ast::Decl`）—— 位于栅栏一**：
   - `DeclExpander::expandDeclContainer` 从 `TranslationUnit::Items` 出发，递归遍历模块、`CompositeTypeDecl::Members`、`InterfaceDecl::Members`、`ExtendDecl::Members` 及命中的声明级 `ComptimeDeclIf` / `ComptimeDeclFor`。
   - **停止边界**：遇到 `FuncDecl::Body`（`BlockStmt*`）与普通字段/形参的 `TypeNode*` 立即停止下探；遇到带 `TemplateHeader` 的泛型声明，单独调用 `visitTemplatePhase1` 递归非依赖节点（跳过 `comptime if / for` 分支体内部）固化 `TemplateSkeleton` 后停止。
   - **局部表达式切入**：仅在求值声明级 `comptime if` 条件、`comptime for` 迭代源、非依赖属性或 `@decorator` 实参时，局部调用 `TypeChecker::checkExpr` 将该小棵表达式子树转为 `HirExpr` 交给 `ComptimeEvaluator` 求值，把 `Parser::parseCodeSlot` 解析出的新 `ast::Decl*` 原位拼入容器继续递归。
2. **第 2 次 AST 递归（签名与类型树 `ast::TypeNode`）—— 位于栅栏二**：
   - `TypeChecker::resolveTypeNode` 对所有非泛型声明头上的形参类型、返回类型、基类与字段 `TypeNode*` 做自底向上递归（`PointerType`、`ReferenceType`、`FuncType`、`NamedType`、`ParenType`）。
   - 遇到泛型类型实例（如 `a.Box[i32]`）时调用 `TemplateInstantiator::instantiateNominalType` 恢复模板 AST 并对其实例成员跑第 1、2 次递归算出字节布局，同时将其活跃非模板方法推入 `MonomorphWorklist`；遇到值泛型实参或 `(typeof(expr))` 时局部调用 `checkExpr`。
3. **第 3 次 AST 递归（语句与表达式树 `ast::Stmt` + `ast::Expr` 双向递归）—— 位于栅栏三与栅栏四**：
   - `TypeChecker::checkAndLowerFunctionBody`（栅栏三）与全局变量 `Init` 检查（栅栏四）通过 `checkStmt` 和双向 `checkExpr(ExprAst, ExpectedType)` 递归遍历函数体与初始化器 AST：自顶向下传递期望类型（定型字面量、集合与未标注 Lambda），自底向上合成实际 `TypeId`、`PlaceCategory` 与 `IsUnalignedPacked`，原位跳过未命中的语句级 `ComptimeIfStmt` / `ComptimeForStmt` 分支、平铺展开 `${ ... }`、脱糖 `for-in` / `?.` / `orelse`，并通过 [`HirBuilder`](hir.md#arch-hir-builder) **一遍递归成型产出不可变的 `HirFuncBody`**，全程不原地改写原始 AST。
   - **AST 到 HIR 的硬切换边界**：`HirFuncBody` 一旦建成，后续的 `FlowAnalyzer`、`ComptimeEvaluator`、`.inkmeta` 的 `CheckedHirEvalBody` 序列化以及 `LLVMCodeGen::FunctionEmitter` **全部直接在 `HirStmt` / `HirExpr` 树上递归遍历，不再回访原始 AST**。仅有未实例化的泛型模板将 `TemplateSkeleton` 中的原始 AST 写入 `.inkmeta` 的 `TemplateAstBody`，供下游调用方包按需解码后送入上述第 2、3 次递归。

**给定输入 AST 串联生成 `.inkmeta` 与目标码的端到端序列**

由 [`PackageCompiler::compilePackage`](codegen.md#arch-codegen-driver) 注入一组本包 [`ParsedUnit`](../../src/include/ink/frontend/parser/parser.h) 与依赖包 `.inkmeta` 路径后，完整串联调用链如下：

| 步序 | 阶段栅栏 | 驱动入口与核心协作调用链 | 阶段输入 → 阶段产出 |
| --- | --- | --- | --- |
| `0` | 会话装配与零解码挂载 | `PackageCompiler` 构造 `SemaSession` → 恢复 `WellKnownItems` → `PackageMetadataStore::loadFromFile` 只校验依赖 `.inkmeta` 头部与 `Manifest` 并挂载 `InkMetaModuleProvider` → `SemaSession::registerSourceModule` 登记源码 AST 并划分模块导入图 SCC | `ParsedUnit[]` + 依赖 `.inkmeta` → `ModuleScc[]` |
| `1` | 栅栏一：预登记与结构展开 | `SemaDriver::runPhase1ExpandDecls` → `NameResolver` 建模块根作用域、绑定 `import` 与 `extend`、预登记静态声明 `DefId` → `DeclExpander::expandModuleScc` 执行**第 1 次 AST 递归**至不动点，泛型声明固化 `TemplateSkeleton` | 原始顶层 `ast::Decl*` → 展开后声明表 + `TemplateSkeleton` |
| `2` | 栅栏二：签名定型与布局封口 | `SemaDriver::runPhase2CheckSignatures` → `QueryEngine(DeclSignature)` → `BuiltinAttrDecoder::decodeForDecl` + `TypeChecker::resolveTypeNode` 执行**第 2 次 AST 递归** → `LayoutTable` 计算具体布局、类虚表与接口表 → 执行静态校验装饰器与声明级 `comptime { ... }` | 展开后声明头 → `SemFuncSig` + `TypeLayout` + 初始 `MonomorphWorklist` |
| `3` | 栅栏三：函数体 HIR 化、队列排空与流分析 | `SemaDriver::runPhase3LowerBodies` → `TypeChecker::checkAndLowerFunctionBody` 执行**第 3 次 AST 双向递归**经 `HirBuilder` 产出本包具体 `HirFuncBody` → `drainMonomorphWorklist` 循环调用 `TemplateInstantiator::instantiateFunction`（按需从依赖 `.inkmeta` 懒解码 `TemplateAstBody`）在调用方 `HirArena` 生成单态化 `HirFuncBody` → `FlowAnalyzer::analyzeFunction` 遍历 HIR 树回填 `DropFlag` 与 `AssignmentMode` | 函数体 AST + 跨包模板 AST → 完整 `HirFuncBody[]` |
| `4` | 栅栏四：全局初值按需求值与物化 | `SemaDriver::runPhase4EvalGlobalInits` → `QueryEngine(GlobalInitValue)` → `TypeChecker::checkExpr` 定型初值 AST → `ComptimeEvaluator::evaluateAndMaterialize` 直接解释执行 HIR（跨包调用时按 `EvalBodyRef` 从依赖 `.inkmeta` 懒解码 `CheckedHirEvalBody`）→ `ValueMaterializer` 校验无堆泄漏并驻留 `ConstValId` | 全局/静态初始化器 AST → `HirGlobalVar`（含物化 `ConstValId`） |
| `5` | 栅栏五：跨模块可达性封口 | `SemaDriver::runPhase5CollectReachability` → `ReachabilityCollector::analyzePackageExports` 标记跨模块可达的 `private` 实体为 `ExternalStrong`、调用方本地单态化成员为 `LinkOnceOdr`（+ COMDAT）、请求模块专属顶层装饰器钩子为 `LocalInternal` | `HirModule[]` → `EmittedSymbolPlan[]` |
| `6A` | 代码产物发射（`.o` / `.obj` 或 `.inkvm`） | `SymbolMangler` 修饰符号（单态化成员按原定义包身份修饰）→ `AbiLowering` 映射目标签名 → `GlobalDataEmitter` 两遍发射静态存储、虚表与 `TypeDesc` → `FunctionEmitter` + `LexicalCleanupStack` 遍历 HIR 生成无异常 `llvm::Module` → `BackendEmitter` 输出物理机 `.obj` 或 `vm::MachineModule` | `HirModule[]` + `EmittedSymbolPlan[]` → `.o` / `.obj` 或 `.inkvm` |
| `6B` | 元数据原子发布（`.inkmeta`） | `InkMetaSerializer::emitPackageMetadata` 两遍预留 `LocalRef` → 未实例化模板写 `TemplateAstBody` + `Phase1BindingTable`，可跨包求值函数写 `CheckedHirEvalBody`，本包用到的跨包泛型写 `InstanceTypeRef` → `InkMetaContainerWriter::writeAtomicallyToFile` 原子落盘 | `SemaSession` + `HirModule[]` → `.inkmeta` |

```cpp
namespace ink::sema
{
    struct PendingMonomorphTask
    {
            hir::MonomorphKey Key;
            ModuleId RequestorModule;
            core::SourceRange TriggerSpan;
    };

    class SemaDriver final
    {
        public:
            SemaDriver(SemaSession& Session, ConstValPool& ConstPool);

            bool compilePackage(std::span<const ModuleId> PackageModules, std::vector<std::unique_ptr<hir::HirModule>>& OutHirModules, ReachabilityCollector& OutReachability);
            void enqueueFunctionInstantiation(const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceRange TriggerSpan);

        private:
            std::vector<std::vector<ModuleId>> computeModuleSccs(std::span<const ModuleId> PackageModules) const;
            bool runPhase1ExpandDecls(std::span<const ModuleId> SccModules, DeclExpander& Expander);
            bool runPhase2CheckSignatures(std::span<const ModuleId> SccModules, TypeChecker& Checker, BuiltinAttrDecoder& AttrDecoder);
            bool runPhase3LowerBodies(std::span<const ModuleId> SccModules, TypeChecker& Checker, TemplateInstantiator& Instantiator, FlowAnalyzer& Flow, std::span<hir::HirModule* const> SccHirModules);
            bool drainMonomorphWorklist(TemplateInstantiator& Instantiator, FlowAnalyzer& Flow, std::unordered_map<std::uint32_t, hir::HirModule*>& HirModuleById);
            bool runPhase4EvalGlobalInits(std::span<const ModuleId> SccModules, TypeChecker& Checker, ComptimeEvaluator& Evaluator, std::unordered_map<std::uint32_t, hir::HirModule*>& HirModuleById);
            void runPhase5CollectReachability(std::span<const ModuleId> AllPackageModules, ReachabilityCollector& Reachability);

            SemaSession& Session;
            ConstValPool& ConstPool;
            std::vector<PendingMonomorphTask> MonomorphWorklist;
            std::unordered_set<hir::MonomorphKey> EnqueuedMonomorphKeys;
    };
} // namespace ink::sema
```

---

### arch-sema-session

**模块身份、查询引擎与虚表索引** `[DONE]`

- `SemaSession` 按[规范化模块路径](../semantic/01-basic-concepts.md#basic-module-path)缓存 `ModuleId`，并用物理文件索引检测别名。跨模块导出统一使用 `hir::DefId{ModuleId, LocalDefIndex}`。
- `ModuleInterface` 统一提供源码模块和[包级语义元数据](inkmeta.md#arch-inkmeta)的查询。命中后跳过该模块的词法和整模块语法分析，延迟解析的 [`quote` 片段](inkmeta.md#arch-inkmeta-fragments)仍在原定阶段通过 [`parseCodeSlot`](../../src/include/ink/frontend/parser/parser.h) 处理。`QueryEngine` 以[同包循环导入](../semantic/01-basic-concepts.md#basic-module-cycle)形成的强连通分量为联合解析单元。
- `SemaSession` 持有 [`hir::TypeTable`](hir.md#arch-hir-types)，用 `TypeId` 索引本次会话的规范类型，并从同一份类型信息生成[类型种类](../semantic/10-reflection.md#reflect-type-kind)和[跨单元类型键](../semantic/09-layout-and-ffi.md#ffi-type-key)。`.inkmeta` 保存声明和展开位置的稳定路径，导入方恢复原声明及其实例上下文后再分配本地索引。会话内的 `TypeId`、`LocalDefIndex` 和[卫生标记](comptime.md#arch-sema-quote-hygiene)的临时编号不进入键。
- `FuncType` 的 AST 节点保留 `func` 或 `func_ptr` 的拼写。Sema 解析属性后按 [`ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi) 建立规范 `hir::SemFuncSig`。`.inkmeta`、单态化键和[反射签名](../semantic/10-reflection.md#meta-reflect-signature)均从该类型取得表示形式，不能仅根据 ABI 或目标槽宽推断。

**查询边界**

- `QueryEngine` 用 `InProgress` 检测编译期值、类型、初值、`declShape(T)` 和元编程展开的环。合法递归和展开时机见 [`basic-decl-order`](../semantic/01-basic-concepts.md#basic-decl-order) 与 [`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order)。
- [静态初值依赖](../semantic/01-basic-concepts.md#basic-global-init)使用两种查询。`GlobalDeclType(G)` 仅求值显式类型，`GlobalInitValue(G)` 先查询前者再求初值。取址 `&G` 只发起前一种查询并生成符号重定位。`G` 标识具体存储，由声明的 `DefId` 和所属类型的[单态化键](../semantic/07-generics.md#gen-packs-and-value-params)（如有）确定。经导入别名或派生类访问同一声明时沿用原键。
- 模板定义骨架按声明身份 `DefId` 缓存，实例化成员表按[单态化键](../semantic/07-generics.md#gen-packs-and-value-params)缓存。实例化时不能把依赖实参的成员回填到定义点视图。每个请求模块单独维护[实例化时生成的顶层声明](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)的登记表 `ModuleInstantiationRegistry`，命中共享实例缓存时也必须检查该表以补齐当前请求模块的专属顶层产物。
- [比较运算查询](../semantic/05-expressions-and-flow.md#op-comparison-query)与[拷贝能力查询](../semantic/03-memory-and-ownership.md#mem-copy-protocol)复用相应的表达式检查器。缓存键须区分操作、规范类型和名称查找环境（含访问权限与可见扩展）。直接查询声明和协议，避免实例化 `optional[type]` 时递归构造 [`TypeInfo`](../semantic/10-reflection.md#meta-reflect-comptime)。

**静态初值的按需求值**

1. `QueryEngine` 按查询键检测依赖环，函数递归本身不构成查询环。若当前依赖链上已有同一键，从栈中首次出现该键的位置截取环，报告各次读取或类型查询的位置。未成环时，命中有效缓存就直接返回结果，否则将查询压栈并标记为 `InProgress`。
2. 求 `GlobalInitValue(A)` 时，`ComptimeEvaluator` 建立独立求值帧，显式和隐式调用沿用当前初值的求值上下文。实际读取运行期全局或静态字段 `B` 时，先按 [`basic-global-init`](../semantic/01-basic-concepts.md#basic-global-init) 检查读取权限，再记录 `GlobalInitValue(A) → GlobalInitValue(B)`、读取位置和调用路径。暂停 `A`，按第 1 步查询 `B`，得到结果后继续。即使命中缓存也保留这条依赖。
3. 完成 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize) 的物化、临时对象清理和泄漏检查后才发布初值。查询结束时出栈并清除 `InProgress`。失败时向上传递错误，不能返回部分结果或预留符号的内容。

**接口表生成与使用**

1. `QueryEngine` 检查父接口图是否有环，按 [`iface-disambig`](../semantic/06-oop-and-interfaces.md#iface-disambig) 缓存按声明身份索引的方法集合和查找关系。`extend` 只登记在[模块扩展表](../semantic/06-oop-and-interfaces.md#extend-methods)中。
2. 类型定义单元确定[类虚方法覆写关系](../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)并[绑定接口实现](../semantic/06-oop-and-interfaces.md#iface-class-ref-self)。在运行期视图中按 [`layout-pointer-abi`](../semantic/09-layout-and-ffi.md#layout-pointer-abi) 分配类虚表和静态接口表的槽位，生成[接口索引](../semantic/09-layout-and-ffi.md#layout-type-desc)和按需生成的[反射接口列表](../semantic/10-reflection.md#reflect-interfaces)，用 `.inkmeta` 导出表信息。
3. `ComptimeEvaluator` 和 [`LLVMCodeGen`](codegen.md#arch-codegen) 共用[有效表选择](../semantic/06-oop-and-interfaces.md#iface-polymorphism)与[动态匹配](../semantic/02-types-and-conversions.md#conv-dyncast)规则。编译期按[调用点阶段](../semantic/08-comptime-and-metaprog.md#ct-eval-forms)查询规范类型的覆写和接口绑定关系，运行期访问只读表。对类对象，构造或析构中的 `vptr` 写入使缓存的查询结果失效。
4. **接口视图**。非空视图的 `vtable_ptr` 指向建立视图时的[接口表](../semantic/09-layout-and-ffi.md#layout-pointer-abi) `(T, I)`。读取该表的 `type_desc_ptr` 所指[描述符](../semantic/09-layout-and-ffi.md#layout-type-desc)的 `kind`。对 `Struct`、`Enum`、`Union` 直接使用该表，无须从 `data_ptr` 读取 `vptr`。对 `Class`，每次需要有效表时在 `data_ptr->vptr->iface_table_ptr` 指向的接口索引中查找 `I`。父接口上转通过有效表的 `parent_vtables` 取表。进入[接口默认方法](../semantic/06-oop-and-interfaces.md#iface-class-ref-self)时，由适配桩建立接收者视图。
5. **动态查询**。直接访问类对象时取当前 `vptr` 指向的类虚表，经接口视图访问时取上一步的有效表。表头的 `type_desc_ptr` 提供动态匹配所需的实现类型。按 [`conv-dyncast`](../semantic/02-types-and-conversions.md#conv-dyncast) 匹配时，类目标沿 `base` 链向上查找，接口目标从索引取出相应的表。`RuntimeTypeInfo` 对应的元数据引用模块内共享的 `TypeDesc`，`kind()` 从中读取类型种类。[动态反射与布局查询](../semantic/10-reflection.md#reflect-runtime)分别读取表头的 `rtti_ptr`、`size` 和 `align`。

**会话、查询引擎与名称解析核心类**

```cpp
namespace ink::sema
{
    struct ModuleId
    {
            std::uint32_t Index = 0xFFFF'FFFFU;
    };

    struct ScopeId
    {
            std::uint32_t Index = 0xFFFF'FFFFU;
    };

    enum class SemDeclKind : std::uint8_t
    {
        Module,
        Function,
        Method,
        Constructor,
        InitHookMethod,
        DeinitMethod,
        GlobalVar,
        Field,
        StaticField,
        Struct,
        Class,
        Union,
        Enum,
        EnumVariant,
        Interface,
        TypeAlias,
        Extend,
        Attribute,
        Decorator,
        Closure,
    };

    struct SemDeclHeader
    {
            hir::DefId Def;
            hir::DefId OwnerDef;
            SemDeclKind Kind = SemDeclKind::Function;
            core::Name Name = core::NAME_None;
            frontend::ast::VisibilityKind Visibility = frontend::ast::VisibilityKind::Default;
            bool IsTemplate = false;
            bool IsComptime = false;
            std::uint32_t ExpandedOrder = 0;
            HygieneId Hygiene;
            std::span<const struct AppliedAttribute> AppliedAttrs;
            const struct DeclAttrSummary* DecodedAttrs = nullptr;
            core::SourceRange Span;
    };

    enum class QueryKind : std::uint8_t
    {
        ExpandDeclScope,
        DeclSignature,
        DeclShapeView,
        TypeLayoutCompute,
        GlobalDeclType,
        GlobalInitValue,
        ComptimeConstEval,
        InterfaceHierarchy,
        TemplateInstantiation,
        ProtocolCapability,
    };

    struct QueryKey
    {
            QueryKind Kind = QueryKind::DeclSignature;
            hir::DefId TargetDef;
            hir::TypeId TargetType;
            const hir::MonomorphKey* InstanceKey = nullptr;
            ScopeId LookupEnv;
            std::uint8_t SubOpCode = 0;

            bool operator==(const QueryKey& Other) const noexcept;
    };

    enum class QueryStatus : std::uint8_t
    {
        InProgress,
        Completed,
        Failed,
    };

    struct QueryEdge
    {
            QueryKey Callee;
            core::SourceRange TriggerSpan;
    };

    class QueryEngine final
    {
        public:
            explicit QueryEngine(core::DiagnosticEngine& Diagnostics);

            bool beginQuery(const QueryKey& Key, core::SourceRange TriggerSpan);
            void recordDependency(const QueryKey& Target, core::SourceRange UseSpan);
            void finishQuery(const QueryKey& Key, bool Succeeded);

            std::optional<QueryStatus> statusOf(const QueryKey& Key) const noexcept;
            std::span<const QueryEdge> dependenciesOf(const QueryKey& Key) const noexcept;
            void invalidateSubgraph(const QueryKey& ChangedRoot);

        private:
            struct ActiveFrame
            {
                    QueryKey Key;
                    core::SourceRange TriggerSpan;
            };

            void reportCycleFrom(std::size_t FirstIndex, const QueryKey& RepeatedKey, core::SourceRange TriggerSpan);

            core::DiagnosticEngine& Diagnostics;
            std::vector<ActiveFrame> ActiveStack;
            std::unordered_map<QueryKey, QueryStatus> States;
            std::unordered_map<QueryKey, std::vector<QueryEdge>> DependencyGraph;
    };

    class ModuleInterface
    {
        public:
            virtual ~ModuleInterface() = default;

            virtual ModuleId moduleId() const noexcept = 0;
            virtual std::string_view canonicalPath() const noexcept = 0;
            virtual bool isLoadedFromMetadata() const noexcept = 0;

            virtual std::span<const hir::DefId> lookupExportedDecls(core::Name SymbolName) = 0;
            virtual bool hasPrivateOrUnimportableDecl(core::Name SymbolName) = 0;
            virtual std::optional<ModuleId> probeChildModule(core::Name Segment) = 0;
            virtual std::span<const hir::DefId> visibleExtensions() = 0;

            virtual const SemDeclHeader* loadDeclHeader(hir::DefId Def) = 0;
            virtual const struct TemplateSkeleton* loadTemplateSkeleton(hir::DefId TemplateDef) = 0;
            virtual const hir::HirFuncBody* loadEvaluatableBody(hir::DefId FuncDef, const hir::MonomorphKey* Instance) = 0;
    };

    class NameResolver final
    {
        public:
            explicit NameResolver(class SemaSession& Session);

            ScopeId createScope(ScopeId Parent, ModuleId OwnerModule, bool IsTypeScope, bool IsFunctionBoundary);
            bool declareSymbol(ScopeId Scope, core::Name Name, hir::DefId Def, HygieneId Hygiene, std::uint32_t LexicalOrder, core::SourceRange Span);
            void registerModuleImport(ModuleId Importer, core::Name LocalAlias, ModuleId TargetModule, core::SourceRange Span);
            void registerActiveExtension(ModuleId ActiveInModule, hir::DefId ExtendDef);

            std::span<const hir::DefId> lookupUnqualified(ScopeId UseScope, core::Name Name, HygieneId RefHygiene, std::uint32_t UseOrder, bool* OutDependsOnPendingExpansion);
            std::span<const hir::DefId> lookupTypeMembers(hir::TypeId ReceiverType, core::Name MemberName, ModuleId QueryingModule);

        private:
            SemaSession& Session;
            std::vector<struct LexicalScopeNode> Scopes;
            std::unordered_map<std::uint32_t, std::vector<hir::DefId>> ModuleExtensionIndex;
    };

    class SemaSession final
    {
        public:
            SemaSession(SemaContext& Context, const target::TargetContext& Target);

            SemaContext& context() noexcept;
            const target::TargetContext& target() const noexcept;
            hir::HirArena& hirArena() noexcept;
            hir::TypeTable& typeTable() noexcept;
            hir::LayoutTable& layoutTable() noexcept;
            QueryEngine& queryEngine() noexcept;
            NameResolver& nameResolver() noexcept;
            HygieneTable& hygieneTable() noexcept;
            struct WellKnownItems& wellKnownItems() noexcept;

            std::expected<ModuleId, core::Diagnostic> registerSourceModule(std::string CanonicalPath, core::SourceId Source, std::string PhysicalFileKey, frontend::ast::TranslationUnit* AstRoot);
            bool attachMetadataModule(std::unique_ptr<ModuleInterface> MetaProvider);
            ModuleInterface* getModule(ModuleId Id) const noexcept;
            std::optional<ModuleId> findModuleByPath(std::string_view CanonicalPath) const noexcept;

            hir::DefId allocateDefId(ModuleId OwnerModule, struct SemDeclHeader Header);
            const SemDeclHeader* getDeclHeader(hir::DefId Id) const noexcept;
            bool recordModuleInstantiationOutput(ModuleId RequestorModule, const hir::MonomorphKey& HostInstance, std::uint32_t DecoratorExpansionOrdinal, hir::DefId GeneratedTopLevelDef);

        private:
            SemaContext& Context;
            const target::TargetContext& Target;
            hir::HirArena Arena;
            hir::TypeTable Types;
            hir::LayoutTable Layouts;
            QueryEngine Queries;
            HygieneTable Hygiene;
            NameResolver Resolver;
            std::unique_ptr<WellKnownItems> CoreItems;
            std::vector<std::unique_ptr<ModuleInterface>> Modules;
            std::unordered_map<std::string, ModuleId> PathToModule;
            std::unordered_map<std::string, ModuleId> PhysicalPathToModule;
    };
} // namespace ink::sema
```

---

### arch-sema-core-items

**基础模块、核心包的自举与语言项绑定** `[DONE]`

`SemaSession` 用 `WellKnownItems` 将 `WellKnownItemKind` 映射到[声明身份](#arch-sema-session) `DefId`。只在构建工具链指定的模块时，按所属模块、宿主和声明形状建立绑定，无需新增源码属性或语法。后续查询、单态化和降低均按 `DefId` 识别语言项。别名沿用原身份，不按用户声明的名称、字段、方法或布局重新匹配。

**自举顺序**

1. **建立 `std.builtin`**。工具链提供基础模块的 Ink 源码。自举时不导入自身、核心包或上层标准库。为该模块创建唯一的 `ModuleId` 和作用域，预登记标量、原生类型构造器、[内置属性](#arch-sema-attr-pipeline)和[原语](../semantic/01-basic-concepts.md#basic-prelude-reserved)。对要由源码定义的类型只预留身份。
2. **绑定源码声明**。按 [`basic-decl-order`](../semantic/01-basic-concepts.md#basic-decl-order) 先收集声明头，将[三种内置类型](../semantic/02-types-and-conversions.md#type-builtin-representation)、[`TypeKind`](../semantic/10-reflection.md#reflect-type-kind) 及[元信息声明](../semantic/10-reflection.md#meta-reflect-comptime)绑定到预留身份。在解析元信息字段前，按普通泛型声明登记 [`optional`](../std/optional.md#可选值)，供反射签名与迭代协议按 `DefId` 引用。生成可选结果时调用源码构造器，不依赖其私有字段或偏移。再解析相互引用的签名和字段，如 `TypeInfo.fields` 中的 `slice[FieldInfo]`。校验泛型形参、字段顺序、可见性、类型和[目标布局](../semantic/09-layout-and-ffi.md#layout-pointer-abi)，校验编译器依赖的方法签名。必需声明缺失、重复或不匹配时报告编译错误，禁止发布部分绑定或回退为普通结构体。
3. **检查方法体**。编译器先向所属类型提供需要特殊语义的成员，如切片的 `fromRawParts`。这类操作使用编译器提供的声明，不引入无体 Ink 方法或 FFI 导入。源码方法走普通的[两阶段检查](../semantic/07-generics.md#gen-two-phase)。例如 [`string.len`](../std/string.md#字节视图) 用目标 `usize` 位宽生成长度掩码，无需依赖核心包的 `isize.MAX`。`string.bytes` 调用的 [`fromRawParts`](../semantic/02-types-and-conversions.md#type-builtin-compound) 在检查函数体前已经可用。`len`、`asPtr` 和 `bytes` 无需专用操作码。
4. **构建 `std.core`**。核心包使用 Ink 编写，只依赖 `std.builtin` 的公开接口和编译器绑定的内部操作，不依赖操作系统、外部 I/O 或动态堆集合。驱动在内部构建模式（如 `--building-core`）下加载已验证的基础模块，关闭外部核心包自动加载。登记核心包的内部操作，检查源码和脱糖所需的语言项。内部操作只在所属模块绑定，不导出同名函数，访问权限仍按[模块级可见性](../semantic/01-basic-concepts.md#basic-vis-default)检查。
5. **发布和加载**。每个模块通过检查后，将绑定、签名、模板体和[编译期求值](../semantic/08-comptime-and-metaprog.md#ct-materialize)需要的 `HirFuncBody` 与私有依赖写入 `.inkmeta`。保留已解析的字段和操作身份，导入方无需重新查找私有名字。按[隐式 Prelude](../semantic/01-basic-concepts.md#basic-prelude-builtin)选择加载的层级，先恢复基础模块，再恢复所需的核心包。复用前校验目标布局、编译器所需的声明及模块依赖。基础模块变更时按[增量缓存依赖](comptime.md#arch-sema-comptime)重新验证依赖它的核心包和调用方。

**语言项的实现与降低**

- **原生操作**。数组存储、指针步进、[字符串字面量及其物化](#arch-sema-hir-hooks)由编译器处理。内置类型在 [`ink::hir`](hir.md#arch-hir-types) 中保留原生类型身份。对表示字段的普通访问按已绑定的字段映射到对应的槽位，编译期表示见 [`arch-sema-comptime`](comptime.md#arch-sema-comptime)。
- **核心包方法**。普通算法使用 Ink 实现，需要特殊语义的步骤按定义身份绑定。
  - [`getUnchecked`](../std/core.md#无检查借用) 调用内部操作 `indexUnchecked`。它与[普通下标](../semantic/05-expressions-and-flow.md#op-indexing-slicing)共用元素定位逻辑，保留数组或切片、`usize` 下标和借用的可写性，不经 `isize` 缩窄。`ComptimeEvaluator` 在定位底层槽前完成当前视图的长度检查。普通下标的[覆盖赋值](../semantic/03-memory-and-ownership.md#mem-raii-assign)与[复合赋值](../semantic/05-expressions-and-flow.md#op-compound-assign)保留各自的求值及写回顺序。
  - [浮点位模式方法](../std/numeric.md#浮点常量与位模式)用 Ink 实现。[`char.fromU32`](../std/numeric.md#字符构造) 使用编译器支持的 Unicode 标量构造，避免生成 [`cast[char](u32)`](../semantic/02-types-and-conversions.md#conv-cast) 或指针重解释。
  - [槽位交换](../std/memory.md#槽位交换)在运行期可降低为内建搬移，在编译期使用解释器的槽位身份。
  - [动态数组](../std/memory.md#动态堆数组)的单参 `allocArray` 用 `new[ptr]` 在目标槽构造，数组和元组的分量沿用[聚合右值就地构造](../semantic/03-memory-and-ownership.md#mem-raii-move)。
  - 双参 `allocArray` 的循环体使用核心包内部的拷贝初始化操作。自举时按定义身份绑定该操作并随泛型体保留，不向 Prelude 增加原语。运行期降低和 `ComptimeEvaluator` 均以按值形参槽为源、当前未初始化的元素槽为目标。若调用 `__copy__`，直接将元素槽用作返回槽，逐元素使用[完整对象的构造流程](#arch-sema-construction)。
- **上层标准库**。加载时绑定可选项 `DefaultMap`。缺失时的处理见 [`type-stdlib-bridge`](../semantic/02-types-and-conversions.md#type-stdlib-bridge)。
- **脱糖**。`TypeChecker` 通过 `WellKnownItems` 和协议方法将[范围表达式](../semantic/02-types-and-conversions.md#type-builtin-range)、[`for-in`](../semantic/05-expressions-and-flow.md#iter-for-in)、[协议集合字面量](../semantic/05-expressions-and-flow.md#op-collection-literal)与[自定义显式转换](../semantic/02-types-and-conversions.md#conv-cast)降低为 HIR 结构体构造、静态或实例方法调用（含泛型）与 HIR 循环。
- **后续处理**。单态化、`ComptimeEvaluator`、LLVM IR 降低及 VM 链接复用普通函数管线。LLVM 优化器可内联核心计数循环，或在满足运行期 as-if 语义时，将协议字面量中连续的纯常量项合并为 `.rodata` 表后循环插入。

```cpp
namespace ink::sema
{
    enum class WellKnownItemKind : std::uint8_t
    {
        SliceType,
        MutSliceType,
        StringType,
        OptionalType,
        RangeType,
        RangeInclusiveType,
        DefaultMapType,
        TypeKindEnum,
        TypeInfoStruct,
        FieldInfoStruct,
        FuncInfoStruct,
        AttrInfoStruct,
        RuntimeTypeInfoStruct,
        SliceFromRawParts,
        IndexUncheckedIntrinsic,
        CharFromU32Intrinsic,
        SwapIntrinsic,
        CopyInitElementIntrinsic,
        Count,
    };

    struct WellKnownItems
    {
            std::array<hir::DefId, static_cast<std::size_t>(WellKnownItemKind::Count)> Bindings{};

            bool bind(WellKnownItemKind Kind, hir::DefId Def) noexcept;
            hir::DefId require(WellKnownItemKind Kind) const noexcept;
            std::optional<hir::DefId> tryGet(WellKnownItemKind Kind) const noexcept;
    };
} // namespace ink::sema
```

**绑定验证示例**

| 验证场景 | 预期结果 |
| --- | --- |
| 将[切片声明](../std/builtin.md#切片)中 `mut_slice[T].data` 改为只读指针 | 构建基础模块时报告声明不匹配。普通模块的同形结构体仍走[默认布局](../semantic/09-layout-and-ffi.md#layout-struct-default) |
| 仅从 `.inkmeta` 加载基础模块，调用方持有 `s: slice[i32]` | `s.len()` 通过已绑定的字段身份读取长度，直接访问 `s.count` 仍按[表示字段的可见性](../semantic/02-types-and-conversions.md#type-builtin-representation)报编译错误 |

---

### arch-sema-attr-pipeline

**属性注册、求值与解码** `[DONE]`

1. **注册**。`SemaContext` 在[基础模块预登记](#arch-sema-core-items)时将 [`attr-model`](../semantic/08-comptime-and-metaprog.md#attr-model) 中的内置属性注册到 `std.builtin`，加载时按原身份导入隐式 Prelude。内置属性与用户的 `AttributeDecl` 共用 `AttributeDef`。
   - `BuiltinAttrKind` 标识内置属性。除 `MetaTarget` 枚举位外，`AttrTargetMask` 还为 `#[allow(...)]` 的内部目标保留专用位。`DeclScopeMask` 编码作用域过滤条件。
   - `Repeatable`、`AttrRetention`、`Params` 和 `MetaRecordType` 保存其余声明信息。仅 `#[allow(...)]` 启用 `RawIdentifierArgs` 解析诊断名。
2. **解析与求值**。`AttributeResolver` 复用实参匹配器，`evalDeclAttributes` 按 [`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order) 生成 `AppliedAttribute`，包括展开生成的声明。`ComptimeEvaluator` 将已求值实参写为 `ConstValId`，`AppliedAttribute` 保存[求值状态](../semantic/10-reflection.md#meta-reflect-attribute)。已求值的自定义属性由 `AppliedAttribute` 关联编译期只读记录槽 `RecordAllocId`。生成 [`AttrInfo`](../semantic/10-reflection.md#meta-reflect-attribute) 时用可空的槽标识表示用户数据。`asRecord` 查询成功时用该标识构造 [`ConstPtrVal`](comptime.md#arch-sema-comptime)，与运行期 Tag 的静态符号分开表示。
3. **内建解码**。完整语义检查期间，`BuiltinAttrDecoder` 仅对 `BuiltinKind != BuiltinAttrKind::None` 检查互斥和上下文限制。解码结果写入 `DeclAttrSummary`，供类型检查、布局和代码生成读取。

```cpp
namespace ink::sema
{
    enum class BuiltinAttrKind : std::uint8_t
    {
        None,
        Repr,
        Packed,
        Align,
        Tag,
        Abi,
        LinkImport,
        LinkExport,
        Init,
        GlobalAllocator,
        Virtual,
        Override,
        Final,
        Mutable,
        NonCopyable,
        NonMovable,
        NoReturn,
        Reflect,
        Allow,
    };

    struct AttributeDef
    {
            hir::DefId AttrDefId;
            BuiltinAttrKind BuiltinKind = BuiltinAttrKind::None;
            std::uint32_t TargetMask = 0;
            std::uint8_t ScopeMask = 0;
            bool IsRepeatable = false;
            bool RawIdentifierArgs = false;
            std::uint8_t Retention = 0;
            hir::TypeId MetaRecordType;
    };

    struct AppliedAttribute
    {
            hir::DefId AttrDefId;
            BuiltinAttrKind BuiltinKind = BuiltinAttrKind::None;
            bool IsEvaluated = false;
            std::span<const hir::ConstValId> EvaluatedArgs;
            std::uint32_t ReadonlyRecordSlotId = 0xFFFF'FFFFU;
            core::SourceRange Span;
    };

    struct DeclAttrSummary
    {
            bool IsReprC = false;
            bool IsPacked = false;
            bool IsVirtual = false;
            bool IsOverride = false;
            bool IsFinal = false;
            bool IsMutableField = false;
            bool IsNonCopyable = false;
            bool IsNonMovable = false;
            bool IsNoReturn = false;
            bool IsReflect = false;
            bool IsGlobalAllocator = false;
            bool IsLinkImport = false;
            bool IsLinkExport = false;
            bool IsInitHook = false;
            std::int32_t InitPriority = 0;
            std::uint64_t ExplicitAlign = 0;
            hir::TypeId ExplicitEnumTagType;
            hir::AbiKind ExplicitAbi = hir::AbiKind::Ink;
            bool HasExplicitAbi = false;
            core::Name ExplicitLinkSymbol = core::NAME_None;
    };

    class SemaContext final
    {
        public:
            SemaContext(frontend::FrontendContext& Frontend, const core::ConfigManager& Config);

            frontend::FrontendContext& frontend() noexcept;
            core::SourceManager& sourceManager() noexcept;
            core::DiagnosticEngine& diagnostics() noexcept;
            const core::ConfigManager& config() const noexcept;

            void registerBuiltinAttributes(SemaSession& Session, ModuleId BuiltinModule);
            const AttributeDef* findAttributeDef(hir::DefId AttrDef) const noexcept;

        private:
            frontend::FrontendContext& Frontend;
            const core::ConfigManager& Config;
            std::unordered_map<std::uint64_t, AttributeDef> RegisteredAttributes;
    };

    class AttributeResolver final
    {
        public:
            AttributeResolver(SemaSession& Session, class ComptimeEvaluator& Evaluator);

            std::span<const AppliedAttribute> evalDeclAttributes(hir::DefId TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, bool AllowDeferDependent);

        private:
            SemaSession& Session;
            ComptimeEvaluator& Evaluator;
    };

    class BuiltinAttrDecoder final
    {
        public:
            explicit BuiltinAttrDecoder(SemaSession& Session);

            bool decodeForDecl(hir::DefId TargetDecl, std::span<const AppliedAttribute> Attrs, DeclAttrSummary& OutSummary);

        private:
            SemaSession& Session;
    };
} // namespace ink::sema
```

---

### arch-sema-construction

**两阶段构造的语义检查与流敏感分析** `[DONE]`

1. **方法绑定**。Sema 按 [`init-syntax-scope`](../semantic/04-calls-and-lifecycle.md#init-syntax-scope) 和 [`init-default-synth`](../semantic/04-calls-and-lifecycle.md#init-default-synth) 建立 `__construct__` 候选集，另按具体类型在 [`hir::TypeLayout::CompleteInitHookChain`](hir.md#arch-hir-types) 中记录从根基类到本层 `__init__` 的 `DefId` 序列。类型定义单元在 `.inkmeta` 中保留编译器调用各层钩子所需的入口和依赖，跨模块降低无需从调用方作用域查找私有方法。
2. **控制流检查**。在插入隐式基类调用与字段默认值前，Sema 解析构造委托并检查委托环。`FlowState` 按 [`init-definite`](../semantic/04-calls-and-lifecycle.md#init-definite) 分别记录在所有到达路径上都已初始化的字段集合 `MustInitFields`，以及在至少一条路径上已初始化的字段集合 `MayInitFields`。在汇合点分别取交集与并集，供字段读取、首次写入和正常出口检查。接收者 `self` 的使用权限由所在阶段决定，不随集合填满而提前改变。
3. **目标槽**。[`hir::ConstructPlan`](hir.md#arch-hir-exprs) 记录选定的构造、拷贝或直接初始化操作、目标槽及其所属目标是 `CompleteObject` 还是 `BaseSubobject`。降低基类调用和委托时复用外层的完成操作。降低独立子对象时为其单独生成完成操作。[就地构造](../semantic/03-memory-and-ownership.md#mem-raii-move)与[纯右值返回链](../semantic/04-calls-and-lifecycle.md#drop-order)通过隐式目标槽地址 `sret` 传递存储位置，沿链保留目标是完整对象还是基类子对象的信息。仅凭返回类型和地址无法区分两者。
4. **完成点**。`ComptimeEvaluator` 与 [`LLVMCodeGen`](codegen.md#arch-codegen) 共用按 [`init-complete`](../semantic/04-calls-and-lifecycle.md#init-complete) 生成的 `ConstructPlan`。降低基类 [`__copy__`](../semantic/03-memory-and-ownership.md#mem-struct-copy) 时，通过 `ReturnsPendingInitHookFlag` 将直接构造返回路径上尚未执行的钩子入口交给完整对象的完成操作，同时把返回已初始化局部值的路径区分开，避免因存储复用改变钩子的执行时机。
   - 编译期解释器在构造帧中跟踪已写入的字段，在完整对象就绪时更新分配账本的 [`InitBitmap`](comptime.md#arch-sema-comptime)。内嵌字段先就绪时仅开放该字段，宿主仍由外层构造帧跟踪。
   - `LLVMCodeGen` 在 `CompleteObject` 完成点为 `class` 写入实际目标类型的 `vptr`，随后按已绑定的入口生成钩子调用。优化不得把虚表写入移过可观察的回调，也不得把基类钩子内部的虚调用直接绑定到基类实现，除非已证明目标相同。构造表达式的后继代码接在钩子链的正常出口。

```cpp
namespace ink::sema
{
    enum class SlotState : std::uint8_t
    {
        Uninitialized,
        Initialized,
        MovedFrom,
        MaybeInitialized,
    };

    struct FlowState
    {
            std::vector<SlotState> LocalSlotStates;
            std::vector<std::uint64_t> MustInitFieldBits;
            std::vector<std::uint64_t> MayInitFieldBits;
            bool BaseConstructedOnAllPaths = false;
            bool BaseConstructedOnAnyPath = false;
            bool IsDiverged = false;

            static FlowState join(const FlowState& Left, const FlowState& Right);
    };

    class FlowAnalyzer final
    {
        public:
            FlowAnalyzer(SemaSession& Session, hir::HirBuilder& Builder);

            bool analyzeFunction(hir::HirFuncBody& Body, bool IsConstructor, hir::TypeId ConstructedOwnerType);

        private:
            void analyzeBlock(const hir::HirBlockStmt* Block, FlowState& State);
            void analyzeStmt(const hir::HirStmt* Statement, FlowState& State);
            void analyzeExpr(const hir::HirExpr* Expression, FlowState& State);
            bool checkDeferMoveConflicts(const hir::HirBlockStmt* DeferBody, const FlowState& EnclosingState);
            hir::DropFlagId ensureDropFlag(hir::HirFuncBody& Body, hir::LocalSlotId Slot);

            SemaSession& Session;
            hir::HirBuilder& Builder;
            std::vector<hir::LocalSlotId> ActiveDeferReferencedSlots;
    };
} // namespace ink::sema
```

---

### arch-sema-hir-hooks

**模板单态化、HIR 脱糖降低与预留接口** `[DONE]`

- **模板骨架与调用方单态化**。`DeclExpander` 对泛型声明完成定义点第一阶段检查后固化 `TemplateSkeleton`，按 [`gen-dependent-lookup`](../semantic/07-generics.md#gen-dependent-lookup) 将模板体内各节点的名称绑定划分为已确定实体、定义点候选集或待展开延迟查找三态。调用方模块触发实例化时，`TemplateInstantiator` 按 [`gen-two-phase`](../semantic/07-generics.md#gen-two-phase) 选择活跃分支并在调用方包的 `HirArena` 中生成具体成员布局与 `HirFuncBody`（见 [`arch-sema-emission`](#arch-sema-emission)）。局部类型缓存按 [`gen-packs-and-value-params`](../semantic/07-generics.md#gen-packs-and-value-params) 的局部类型身份索引，保留键中的 `ForwardModes`。
- **构造、赋值与清理**。`TypeChecker` 与 `FlowAnalyzer` 在构建 [`HirFuncBody`](hir.md#arch-hir-containers) 时，让拥有型 RAII 对象与 `defer` 共用 [`HirCleanupScope`](hir.md#arch-hir-containers) 的逆序[清理路径](../semantic/04-calls-and-lifecycle.md#drop-order)。
  - `HirAssignStmt` 保留 [`mem-raii-assign`](../semantic/03-memory-and-ownership.md#mem-raii-assign) 判定的 [`AssignmentMode`](hir.md#arch-hir-stmts)，供 `ComptimeEvaluator` 和 `LLVMCodeGen` 共用。调用自定义[拷贝赋值](../semantic/03-memory-and-ownership.md#mem-copy-assign)时，将目标与源的地址直接传给 `__assign__`，不为目标插入 `drop_in_place`。若[拷贝构造](../semantic/03-memory-and-ownership.md#mem-struct-copy)或拷贝赋值取用派生类右值的基类子对象，语句级清理项仍对应完整的派生类临时对象槽。
  - 将[判空链](../semantic/05-expressions-and-flow.md#op-optional-chain)与[指针回退](../semantic/05-expressions-and-flow.md#op-nullable-ops)脱糖为 HIR 条件分支，用 `StmtTemporary` 槽保存接收者。`optional` 复用普通结构体、[联合体活跃字段](../semantic/03-memory-and-ownership.md#mem-union-pod)和[就地构造](#arch-sema-construction)的处理，不设专用 HIR 类型或操作。
  - 对分支汇合后处于 `MaybeInitialized` 的[局部拥有绑定](../semantic/03-memory-and-ownership.md#mem-raii-move)，`FlowAnalyzer` 分配 `DropFlagId`，供 `ConditionalDropThenMoveReplace` 赋值模式和 `DropSlotIfFlagged` 清理动作使用。仅在绑定首次初始化或重建完成时置位，[移出绑定](../semantic/03-memory-and-ownership.md#mem-raii-move)时清零。[显式析构、`ptrTake` 与槽位恢复](../semantic/04-calls-and-lifecycle.md#drop-rebuild)均不改写该标志。
  - 析构方法体的 `HirCleanupScope` 在本层析构体执行期间维持当前层虚表。存在直接基类时，按 [`drop-raii-aggregate`](../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate) 的动态类型回退时机插入 `RollbackClassVptrToBase` 清理动作。
  - [多态释放](../semantic/03-memory-and-ownership.md#mem-new-delete)与[原地析构](../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)分别降低为虚表头 `delete_thunk` 和 `drop_in_place` 调用。接口分派复用[有效表查询](#arch-sema-session)。
- **静态存储与重定位**
  - 本地全局变量与静态字段按 [`place-const-value`](../semantic/03-memory-and-ownership.md#place-const-value) 选择存储段。只读常量进入 `.rodata`，`var` 进入 `.data` 或 `.bss`。具有内部可变性的运行期 `const` 进入 `.data`，对 `#[mutable]` 子区间禁用 LLVM `constant` 标记和常量传播折叠。导入符号使用外部重定位。
  - [物化](../semantic/08-comptime-and-metaprog.md#ct-materialize)标量、枚举和空指针或空切片时，在表达式位置可直接内联为 IR 立即数；需发射静态实体或初始化聚合目标槽时按目标布局序列化字节（填充字节及联合体未覆盖尾部补零）。非空单槽函数指针重定位到相应代码入口，非空 `*const Interface` 的 `vtable_ptr` 重定位到对应静态接口表 `(T, I)`。
  - [静态字符串](../semantic/02-types-and-conversions.md#type-string)带[只读标志](../semantic/09-layout-and-ffi.md#layout-pointer-abi)发射到 `.rodata`。[类型键](../semantic/09-layout-and-ffi.md#ffi-type-key)、[描述符和接口索引](../semantic/09-layout-and-ffi.md#layout-type-desc)、虚表及[反射元数据](../semantic/10-reflection.md#reflect-runtime)也在该段。先为各表预留符号，再为相互引用的指针生成重定位。`RuntimeTypeInfoVal(TypeId)` 物化时引用该类型的反射记录。
  - InkVM 后端将对 `StaticGlobal`、静态只读字节序列、`RuntimeTypeInfoVal` 与 `FunctionSym` 的引用降低为 [`MachineGlobalRelocation`](../../src/include/ink/backend/vm/module/machine_global_variable.h)，保留 `i64` 加数。
- **闭包与间接调用**。擦除[有捕获闭包](../semantic/04-calls-and-lifecycle.md#closure-fn-value)时生成堆环境调用桩与析构桩。对[立即调用的 Lambda](../semantic/04-calls-and-lifecycle.md#closure-type-inference)，直接在当前栈帧内联展开或直接调用。按 [`call-arg-syntax`](../semantic/04-calls-and-lifecycle.md#call-arg-syntax) 完成实参绑定后，HIR 保留被调值的规范 `SemFuncSig`。对同一签名的 Ink 间接调用，`func_ptr` 路径向统一入口传空环境指针 `nullptr`，双槽 `func` 路径传入所存 `env_ptr`。[函数指针转函数值](../semantic/02-types-and-conversions.md#conv-implicit-callable)直接复用该统一入口，无需在运行期分配堆闭包。外部 ABI 回调按各自的调用约定降低。
- **跨后端调用与链接**。AOT 与 InkVM 通过轻量调用桩和析构适配桩衔接，共享布局与地址稳定性契约见 [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)。跨模块链接见 [`arch-sema-emission`](#arch-sema-emission)。
- **控制流降低**
  - [经典 `for`](../semantic/05-expressions-and-flow.md#flow-for-classic) 在 `HirLoopStmt` 中保留独立 `StepBlock`，`continue` 经 `BodyBlock` 清理路径进入 `StepBlock`。
  - 为 [`switch`](../semantic/05-expressions-and-flow.md#flow-switch) 的 `string` 分支在代码生成期展开长度预筛与字节比较，标量与枚举类型直接映射为 LLVM `switch` 指令。各分支持有独立 `HirCleanupScope`。
  - 按 [`flow-noreturn`](../semantic/05-expressions-and-flow.md#flow-noreturn) 为 `#[noreturn]` 函数标注不可返回属性，并在发散调用与静态发散分支末尾插入 `HirUnreachableStmt`。
- **预留接口**。对[预留特性](../semantic/README.md#预留特性)的语义错误，`TypeChecker` 发出 `NotYetImplemented` 诊断，并为 `try` 与 `yield` 保留独立分派入口。

```cpp
namespace ink::sema
{
    enum class Phase1BindingKind : std::uint8_t
    {
        ResolvedEntity,
        CandidateSet,
        DeferredLookup,
    };

    struct Phase1Binding
    {
            std::uint32_t AstNodeOrdinal = 0;
            Phase1BindingKind Kind = Phase1BindingKind::ResolvedEntity;
            hir::DefId ResolvedDef;
            std::span<const hir::DefId> Candidates;
            core::Name DeferredName = core::NAME_None;
            HygieneId RefHygiene;
            ScopeId LexicalScope;
    };

    struct TemplateSkeleton
    {
            hir::DefId TemplateDef;
            ModuleId OriginModule;
            ScopeId DefinitionScope;
            const frontend::ast::Decl* ExpandedAstRoot = nullptr;
            std::span<const Phase1Binding> Phase1Bindings;
            std::span<const hir::DefId> VisibleExtensionsAtDef;
    };

    class DeclExpander final
    {
        public:
            DeclExpander(SemaSession& Session, AttributeResolver& Attrs, ComptimeEvaluator& Evaluator);

            bool expandModuleScc(std::span<const ModuleId> SccModules);
            bool expandNominalShape(hir::DefId NominalDef);
            const TemplateSkeleton* buildTemplateSkeleton(hir::DefId TemplateDef);

        private:
            bool expandDeclContainer(ScopeId ContainerScope, std::span<frontend::ast::Decl* const> RawDecls, std::vector<hir::DefId>& OutExpandedDecls);
            void visitTemplatePhase1(const frontend::ast::Decl* TemplateAst, ScopeId DefScope, std::vector<Phase1Binding>& OutBindings);

            SemaSession& Session;
            AttributeResolver& Attrs;
            ComptimeEvaluator& Evaluator;
    };

    class TemplateInstantiator final
    {
        public:
            TemplateInstantiator(SemaSession& Session, SemaDriver& Driver, DeclExpander& Expander, class TypeChecker& Checker);

            std::expected<std::span<const hir::GenericArg>, core::Diagnostic> deduceAndCheckArgs(hir::DefId TemplateDef, std::span<const frontend::ast::GenericArg> ExplicitArgs, std::span<const hir::TypeId> CallArgTypes, std::optional<hir::TypeId> ExpectedReturnType, core::SourceRange CallSpan, bool IsSfinaeContext);
            std::expected<hir::TypeId, core::Diagnostic> instantiateNominalType(const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceRange UseSpan);
            std::expected<const hir::HirFuncBody*, core::Diagnostic> instantiateFunction(const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceRange UseSpan);

        private:
            SemaSession& Session;
            SemaDriver& Driver;
            DeclExpander& Expander;
            TypeChecker& Checker;
            std::unordered_map<hir::MonomorphKey, hir::TypeId> InstantiatedTypes;
            std::unordered_map<hir::MonomorphKey, const hir::HirFuncBody*> InstantiatedFunctions;
    };

    class TypeChecker final
    {
        public:
            TypeChecker(SemaSession& Session, SemaDriver& Driver, TemplateInstantiator& Instantiator, ComptimeEvaluator& Evaluator, hir::HirBuilder& Builder);

            hir::TypeId resolveTypeNode(const frontend::ast::TypeNode* Node, ScopeId Scope, const hir::MonomorphKey* ActiveSubst);
            bool checkDeclSignature(hir::DefId DeclDef);
            const hir::HirFuncBody* checkAndLowerFunctionBody(hir::DefId FuncDef, const frontend::ast::BlockStmt* BodyAst, const hir::MonomorphKey* ActiveSubst, ModuleId RequestorModule);
            const hir::HirExpr* checkExpr(const frontend::ast::Expr* ExprAst, std::optional<hir::TypeId> ExpectedType);

        private:
            const hir::HirStmt* checkStmt(const frontend::ast::Stmt* StmtAst, hir::CleanupScopeId CurrentScope);
            bool appendExpandedStmts(const frontend::ast::Stmt* StmtAst, hir::CleanupScopeId CurrentScope, std::vector<const hir::HirStmt*>& OutStmts);

            SemaSession& Session;
            SemaDriver& Driver;
            TemplateInstantiator& Instantiator;
            ComptimeEvaluator& Evaluator;
            hir::HirBuilder& Builder;
            hir::TypeId CurrentReturnType;
    };
} // namespace ink::sema
```

#### arch-sema-emission

**跨模块符号与实例发射（目标设计）**

编译器由 `ReachabilityCollector` 分析[发布范围](inkmeta.md#arch-inkmeta-bodies)内的运行期依赖。若其他模块或下游包单态化生成的代码可能引用某一实体，发射该实体的单元须为它预留可达的机器符号。先确定[共享定义的身份和一致性要求](../semantic/09-layout-and-ffi.md#ffi-shared-definition)，再选择机器链接属性。

| 实体 | 发射位置与机器链接属性 |
| --- | --- |
| 仅在一个机器模块内部使用且不可被跨模块模板、默认实参或内联求值引用的定义 | 在该模块生成 `Local`（LLVM `internal`）定义 |
| 有唯一提供方的 Ink 跨模块入口或存储（含被公开模板、默认实参或 `quote` 片段引用的 `private` 函数与静态存储） | 定义方生成 `External` 强定义，引用方记录相同的编译器修饰名与声明。修饰名保留定义模块和声明路径，区分重载和生成声明。显式 FFI 符号另按 [`ffi-link-symbol`](../semantic/09-layout-and-ffi.md#ffi-link-symbol) 命名 |
| 在调用方包按需单态化的泛型实例成员（函数、方法、类虚表、静态接口表、`TypeDesc`、运行期 `static` 字段） | 每个需要该成员的编译单元在本地生成 `LinkOnceODR` 候选定义。按具体函数、静态字段或表**分别**关联原定义方身份与 `MonomorphKey`，不得用一个宿主实例键强行捆绑未使用的成员，也不得改为调用方模块私有 `Local` 符号 |
| 请求模块专属的[顶层装饰器产物](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)（如 `@register` 生成的 `#[init]` 钩子） | 在请求实例化的模块本地生成 `Local` 定义并登记入该模块的启动钩子表。链接器合并共享实例成员时，各请求模块各自的注册钩子均完整保留 |

例如，A 的公开函数 `foo` 以私有函数 `helper()` 的返回值为默认实参。`ReachabilityCollector` 扫描 `foo` 的默认表达式时将 `helper` 标记为跨模块可达：A 在目标码中为 `helper` 发射 `External` 修饰符号（同时在 `a.inkmeta` 中保持 `Visibility = Private`，拒绝 B 的源码直接调用 `a.helper()`）。即使 A 内部没有任何调用，LLVM 也不会裁掉 `helper`。B 省略该默认实参时引用 `@a.helper`，显式传参时则不产生该符号引用。

AOT 端用 LLVM `linkonce_odr` 和目标格式支持的合并机制（ELF / COFF COMDAT 或 Mach-O coalesced section）发射单态化候选定义。驱动在交给本机链接器合并前核对各输入 `.inkmeta` 的共享定义校验摘要。目标不支持合并时，驱动在最终链接前选出一份等价定义，其余单元改为外部声明。InkVM 端按 [`LinkOnceODR` 方案](../VM-Linker.md#linkonceodr)合并，保留完整声明和定义校验信息直到检查结束，不依赖仅含名称和只读标记的旧式外部符号表。

静态链接只能合并本次输入。混合运行或后续动态加载时，加载器在重定位前按实体身份查找已有共享存储与可取址入口。已有兼容定义时复用其地址（保证跨模块静态字段同址与单槽 `func_ptr` 判等），首次提供时登记，冲突时撤销本次新增登记并报加载错误。调用约定适配、地址寿命与热替换见 [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)。

```cpp
namespace ink::sema
{
    enum class MachineLinkageKind : std::uint8_t
    {
        LocalInternal,
        ExternalStrong,
        LinkOnceOdr,
        ExternalImport,
    };

    struct EmittedSymbolPlan
    {
            hir::DefId EntityDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            MachineLinkageKind Linkage = MachineLinkageKind::LocalInternal;
            std::string MangledSymbolName;
            bool NeedsComdatGroup = false;
    };

    class ReachabilityCollector final
    {
        public:
            explicit ReachabilityCollector(SemaSession& Session);

            void analyzePackageExports(std::span<const ModuleId> PackageModules);
            MachineLinkageKind linkageForFunction(const hir::HirFuncBody& Body) const noexcept;
            MachineLinkageKind linkageForGlobal(const hir::HirGlobalVar& Global) const noexcept;
            bool isReachableForCrossPackageEval(hir::DefId FuncDef) const noexcept;
            std::span<const EmittedSymbolPlan> symbolPlans() const noexcept;

        private:
            void markTemplateAndDefaultArgDeps(hir::DefId RootExport);
            void markEvaluatableBodyDeps(const hir::HirFuncBody& Body);

            SemaSession& Session;
            std::unordered_set<std::uint64_t> CrossModuleRuntimeReachable;
            std::unordered_set<std::uint64_t> CrossPackageEvalReachable;
            std::vector<EmittedSymbolPlan> Plans;
    };
} // namespace ink::sema
```

---

### arch-sema-target

**目标平台与底层运行期错误映射** `[DONE]`

**目标查询**

[预处理目标环境](../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)、[前端布局](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)和[全局符号导入导出](../semantic/09-layout-and-ffi.md#ffi-link-symbol)的修饰、类型检查、解析与生成共用同一份 [`ink::target::TargetContext`](../../src/include/ink/target/target_context.h) 配置。

| 用途 | 现有接口 | 计划补充 |
| --- | --- | --- |
| 目标平台与执行后端 | `arch()`、`os()` | `backend()` 单独查询执行后端（`TargetBackend::AOT` / `TargetBackend::InkVM`），将执行后端与目标 CPU 架构解耦 |
| 整数与指针宽度 | [`isize` / `usize`](../semantic/02-types-and-conversions.md#type-builtin-scalar) 使用 `pointerWidth()`。数据和函数指针分别用 `pointerByteWidth()` 和 `functionPointerByteWidth()`。C `int` 使用 `cIntBitWidth()` / `cIntByteWidth()` | — |
| 对齐与填充 | `integerAlignment(...)`、`floatAlignment(...)`、`pointerAlignment()`、`functionPointerAlignment()` | `maxAlignment()` 查询最大支持对齐，另提供尾部填充规则查询 |

**调用约定与 C 变参降低**

1. Sema 按 [`ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi) 在名称校验后查询 `TargetContext`。设计要求结合 `arch()`、`os()` 与 `backend()` 判断目标支持情况，复用现有的 `isVariadicCapableCallingConvention(...)`、`supportsCallingConvention(...)`、`supportsCVariadic()` 和 `supportsVariadicCallingConvention(...)`。
2. `TypeChecker` 在生成 `HirCallExpr` 前为 [C 变参提升](../semantic/09-layout-and-ffi.md#ffi-c-variadic)插入显式 `HirCastExpr`（`i8`/`i16`/`bool` → C `int`、`f32` → `f64`）。[`emitInkVMMachineModule`](../../src/include/ink/backend/llvm_inkvm/inkvm_target.h) 与 [`InkVMTargetLowering`](../../src/lib/backend/llvm_inkvm/InkVMISelLowering.h) 等后端入口也要校验调用约定和变参支持，拒绝无法降低的调用，禁止静默降级。

**InkVM 诊断与指令映射**

| 语言规则 | 降低目标 |
| --- | --- |
| [确定性运行期陷阱](../semantic/03-memory-and-ownership.md#escape-ub-contract) | [`VMExecutionFailed`](../../src/include/ink/core/diagnostic/diagnostic_user.def) |
| [浮点到整型转换](../semantic/02-types-and-conversions.md#conv-cast) | [`F64tosi64rr` / `F64toui64rr`](../../src/include/ink/backend/vm/instruction/opcode.def) |
| [有符号整型除余](../semantic/02-types-and-conversions.md#arith-int-div-rem) | [`sdiv64rrr` / `srem64rrr`](../../src/include/ink/backend/vm/instruction/opcode.def) |
| [浮点比较](../semantic/02-types-and-conversions.md#arith-float) | [`fcmp64o*` / `fcmp64une`](../../src/include/ink/backend/vm/instruction/float_compare.def) |
