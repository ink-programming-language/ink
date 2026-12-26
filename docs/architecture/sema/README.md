# `ink::sema` 编译器语义分析实现架构

### arch-sema-overview

**语义分析模块目录结构、子模块依赖与规范覆盖映射** `[DONE]`

`ink::sema` 对应 `src/include/ink/sema/` 与 `src/lib/sema/`，将通过 Layer 2 解析的包级 [`ParsedUnit`](../../../src/include/ink/frontend/parser/parser.h) 与依赖包 [`ModuleInterface`](session.md#arch-sema-session) 转化为已完成展开、类型检查、单态化、流敏感校验与静态初值物化的 [`ink::hir`](../hir/README.md#arch-hir) 模块，同时为 [`.inkmeta`](../inkmeta/README.md#arch-inkmeta) 序列化与 [`ink::codegen`](../codegen/README.md#arch-codegen) 提供可达性计划与反射元数据。

## 子模块与源码目录映射

| 文档 | 头文件子目录 | 实现子目录 | 核心类 | 职责概述 |
| --- | --- | --- | --- | --- |
| [driver.md](driver.md) | `sema/driver/` | `sema/driver/` | `SemaDriver`、`ModuleSccBuilder`、`MonomorphWorklist` | 三层混合驱动：包内模块 SCC 拓扑划分、六道阶段栅栏（Phase 0–5）、三次有界 AST 递归调度与阶段分离单态化队列排空 |
| [session.md](session.md) | `sema/session/` | `sema/session/` | `SemaContext`、`SemaSession`、`ModuleInterface`、`SourceModuleProvider`、`WellKnownItems` | 编译会话状态与持久语义详情表总管（含轻量身份头 `sema_ids.h`、无上向依赖的纯数据记录头 `sema_records.h`、诊断发射器、Lint 栈与协议缓存）、声明表、语言项自举绑定、[请求级资源上限](session.md#arch-sema-config)与目标平台查询适配；受控阶段回调统一由 `sema/session/sema_services.h` 声明并由 `sema/driver` 私有 `PhaseServices`（`src/lib/sema/driver/phase_services.h`）装配 |
| [query.md](query.md) | `sema/query/` | `sema/query/` | `QueryEngine`、`QueryKey`、`QueryGuard`、`ProtocolQueryCache` | 细粒度按需记忆化拉取、依赖边记录、依赖环截断报告、SFINAE 隔离缓存、资格反向传播与增量失效传播 |
| [resolve.md](resolve.md) | `sema/resolve/` | `sema/resolve/` | `ModuleGraph`、`ModulePathResolver`、`ImportBinder`、`NameResolver`、`HygieneTable`、`VisibilityChecker`、`ExtendRegistry`、`LabelScopeStack` | 模块路径映射与冲突检查、导入绑定与跨模块重载合并、词法作用域与非限定查找、`Self`/遮蔽/可见性、卫生标记与扩展索引 |
| [expand.md](expand.md) | `sema/expand/` | `sema/expand/` | `DeclExpander`、`AttributeResolver`、`BuiltinAttrDecoder`、`DecoratorEngine`、`QuoteSpliceEngine`、`InstanceOutputRegistry` | 第 1 次 AST 递归声明壳展开不动点、属性求值与内建解码、装饰器四角色执行与 `Wrap` 下沉、`quote` 插值与九类代码槽拼接 |
| [types.md](types.md) | `sema/types/` | `sema/types/` | `TypeResolver`、`ProtocolSignatureValidator`、`HierarchyBuilder`、`NominalChecker`、`OverloadCoexistenceChecker`、`ExtendValidator`、`LayoutCalculator`、`FfiValidator`、`TypeKeyEncoder`、`SymbolMangler` | 第 2 次 `TypeNode` 递归、透明 `using`、类单继承与虚表、接口层级/消歧/显式实现、重载共存校验、枚举判别值、`extend` 反推检验、目标布局与 `#[packed]`/`#[align]`/`#[repr("C")]`、FFI 安全、`TypeKey` 编码与跨模块确定性符号修饰 |
| [generics.md](generics.md) | `sema/generics/` | `sema/generics/` | `TemplatePhase1Checker`、`GenericDeducer`、`PackExpander`、`WhereEvaluator`、`TemplateInstantiator` | 两阶段模板检查与三态名称绑定、五步实参推导与刚性匹配、参数包展开、`where` 短路与 SFINAE/硬错误分离、按需检查方法体与调用方单态化 |
| [check.md](check.md) | `sema/check/` | `sema/check/` | `TypeChecker`、`UntypedNumericEvaluator`、`OverloadResolver`、`ConversionChecker`、`ProtocolDesugarer`、`SwitchChecker` | 第 3 次 `Stmt`/`Expr` 双向递归、未定型算术闭合与下推边界、按实参等级向量决议重载、五类隐式与六类显式转换、协议脱糖、闭包推导、分支统一、`typeof` 与 HIR 构造降低 |
| [flow.md](flow.md) | `sema/flow/` | `sema/flow/` | `FlowAnalyzer`、`ConstructorFlowChecker` | HIR 树前向数据流分析（循环求解与正式回填）：两阶段构造委托环与字段确定性初始化、移出/回边/直接借用冲突、`AssignmentMode` 判定、`DropFlag` 分配、`defer` 限制与纯结构化发散 |
| [comptime.md](comptime.md) | `sema/comptime/` | `sema/comptime/` | `ComptimeEvaluator`、`ComptimeAllocTable`、`ConstValPool`、`ValueMaterializer`、`SandboxFileReader` | 基于 HIR 的编译期解释器、分配账本与带寿命代数的指针出处模型、逻辑槽寻址、资源预算、跨期物化、堆泄漏检查与受控只读文件 I/O |
| [reflect.md](reflect.md) | `sema/reflect/` | `sema/reflect/` | `ComptimeReflectBuilder`、`RuntimeReflectPlanner`、`RuntimeReflectPlan` | `TypeInfo` / `*DeclInfo` / `AttrInfo` 编译期视图构造，以及 `#[reflect]`、`TypeDesc`、`InterfaceIndexEntry`、`Runtime*Info` 静态表规划与身份编码 |
| [emission.md](emission.md) | `sema/emission/` | `sema/emission/` | `ReachabilityCollector`、`InitHookScheduler`、`GlobalAllocatorValidator`、`FfiSymbolConflictChecker` | 跨模块运行时与求值体可达性分析、机器链接属性规划、`#[init]` 优先级拓扑排序、全局分配器唯一性与外部符号冲突检查 |
| [diagnostics.md](diagnostics.md) | `core/diagnostic/` + `sema/diagnostics/` | `core/diagnostic/` + `sema/diagnostics/` | `SemaDiagEmitter`、`LintRegistry`、`LintScopeStack`、`AllowScopeGuard`、`SfinaeDiagTrap`、`SfinaeSuspendGuard`、[`CandidateEffectScope`](diagnostics.md#arch-sema-candidate-effects) | 完整 `INK-S` 语义错误/告警/ICE 诊断码表、参数 Schema、`RelatedKind`、SFINAE 可捕获分类与 `#[allow(...)]` 抑制机制 |

## 子模块内部依赖 DAG

```mermaid
flowchart TB
    diag["diagnostics"]
    session["session"]
    query["query"]
    resolve["resolve"]
    types["types"]
    expand["expand"]
    generics["generics"]
    check["check"]
    flow["flow"]
    comptime["comptime"]
    reflect["reflect"]
    emission["emission"]
    driver["driver"]

    session --> diag
    query --> session
    resolve --> query
    types --> resolve
    types -.->|实现期属性解码，Stage 2 计划解耦| expand
    reflect --> types
    comptime --> types
    comptime --> reflect
    expand --> resolve
    expand --> comptime
    generics --> types
    generics --> expand
    check --> generics
    check --> comptime
    check --> reflect
    check --> flow
    flow --> session
    emission --> flow
    emission --> reflect
    driver --> expand
    driver --> types
    driver --> generics
    driver --> check
    driver --> flow
    driver --> comptime
    driver --> emission
```

> [!NOTE]
> - `ink::sema` 为单一静态库目标：上述 DAG 严格约束**头文件包含关系无环**（由 `cmake/check_frontend_dependencies.py` 自动守护）。`DeclAttrSummary`、`CodeFragmentRecord`、`Phase1BindingTable` 等由 `SemaSession` 持久持有的纯数据结构集中定义于无上向包含的底层头 `sema/session/sema_records.h`（杜绝 MSVC `std::deque<不完整类型>` 编译错误与头文件环）；`SemaSession` 经私有非虚 Pimpl `SemaSession::RuntimeState`（实现于 `src/lib/sema/driver/session_runtime.cpp`）持有 `QueryEngine` 与 `resolve` 子系统，不向公共头暴露内部桥接类型。
> - Stage 1 中 `check` 直接在实现期调用 `flow` 执行函数体流分析与回填（`flow` 仅依赖 `hir`、`sema/session` 与 `sema/diagnostics`，不反向依赖 `check`），`types` 在实现期借 `expand` 解码声明属性（待 Stage 2 进一步将属性解码输入抽离为只读摘要接口以解耦该边）。`expand`、`types`、`generics`、`check` 与 `comptime` 间的受控回调由 `sema/session/sema_services.h` 的窄接口与 `SemaDriver` 私有 `PhaseServices`（`src/lib/sema/driver/phase_services.h`）统一装配，持久语义结果归 [`SemaSession`](session.md#arch-sema-session)，运行时重入经 [`QueryEngine`](query.md#arch-sema-query) 统一护航与判环。
> - `GlobalAllocatorValidator` 与 `FfiSymbolConflictChecker` 实现独立拆分在 `src/lib/sema/emission/package_seal_validators.cpp`，与 `reachability_collector.cpp` 各自保持单一职责。

## 语义规范分册与实现模块索引

按[语义分册](../../semantic/README.md)查找各规则的实现归属。

| 语义规范分册 | 主实现模块 |
| --- | --- |
| [01 基础概念](../../semantic/01-basic-concepts.md) | [resolve.md](resolve.md)（模块路径、导入、作用域、遮蔽、`Self`、可见性）、[types.md](types.md)（重载维度共存校验）、[session.md](session.md)（Prelude）、[初始化分类](query.md#arch-sema-global-init)、[emission.md](emission.md#arch-sema-init-order)（动态全局初始化与 `#[init]` 启动顺序） |
| [02 类型与转换](../../semantic/02-types-and-conversions.md) | [types.md](types.md)（标量、复合类型、`using`、枚举判别值）、[session.md](session.md)（`std.builtin` 绑定）、[check.md](check.md)（字面量定型、隐式/显式转换、算术与常量折叠） |
| [03 内存、所有权与对象寿命](../../semantic/03-memory-and-ownership.md) | [types.md](types.md)（生命周期协议合成、`union` 白名单、`isUnmanaged`、`HasInteriorMutability`、`IsNonMovable`）、[query.md](query.md#4-协议能力查询缓存protocolquerycache)（构造与赋值能力）、[check.md](check.md)（`new`/`delete`、地点分类、解构赋值、切片与引用的直接悬垂检测）、[flow.md](flow.md)（移动、首次初始化、赋值计划、借用冲突）、[comptime.md](comptime.md)（编译期槽位与借用代数）、[emission.md](emission.md)（`#[globalAllocator]`） |
| [04 调用、构造与析构](../../semantic/04-calls-and-lifecycle.md) | [check.md](check.md)（传参、转发、同型直接初始化、重载决议、闭包推导）、[flow.md](flow.md)（两阶段构造、确定性析构、`defer`、返回值槽与 `DropFlag`）、[generics.md](generics.md)（`forward` 三态特化） |
| [05 表达式与控制流](../../semantic/05-expressions-and-flow.md) | [types.md](types.md)（协议声明签名校验）、[query.md](query.md)（比较查询缓存）、[check.md](check.md)（运算符与集合/`for-in` 脱糖、判空链、`switch`、`is`/`!is`、分支统一）、[flow.md](flow.md)（控制流发散与 `#[noreturn]`） |
| [06 对象与接口](../../semantic/06-oop-and-interfaces.md) | [types.md](types.md)（单继承、虚覆写、接口层级、显式实现、接口消歧、`extend` 目标与冲突）、[resolve.md](resolve.md)（`extend` 可见性）、[check.md](check.md)（`super` 与类型限定静态分派） |
| [07 泛型](../../semantic/07-generics.md) | [generics.md](generics.md)（两阶段检查、三态依赖查找、推导、参数包、值泛型、单态化键与按需检查方法体） |
| [08 编译期求值、元编程与属性声明](../../semantic/08-comptime-and-metaprog.md) | [expand.md](expand.md)（展开顺序、装饰器、`quote` 拼接、属性管线）、[resolve.md](resolve.md)（词法卫生）、[comptime.md](comptime.md)（解释器、物化、逻辑槽、资源上限与沙箱 I/O）、[check.md](check.md)（`typeof`、`comptime if`/`for`/块语句） |
| [09 布局与 FFI](../../semantic/09-layout-and-ffi.md) | [types.md](types.md)（指针/虚表/结构体/枚举/`#[repr("C")]`/`#[packed]`/`#[align]` 布局、FFI 资格、`TypeKey`）、[check.md](check.md)（C 变参提升）、[包内符号检查](emission.md#arch-sema-link-symbols)、[程序范围核验](../codegen/driver.md#arch-codegen-link-symbols)、[session.md](session.md#arch-sema-target)（目标平台适配） |
| [10 反射与运行期类型系统](../../semantic/10-reflection.md) | [reflect.md](reflect.md)（`TypeKind`、`typeInfo`、属性记录、`RuntimeTypeInfo` 族与 [`reflect-identity`](../../semantic/10-reflection.md#reflect-identity)） |
| [11 协程与异步执行](../../semantic/11-coroutines-and-async.md) | [语言项身份](session.md#arch-sema-task-items)、[协程签名与等待表达式](check.md#arch-sema-async)、[生成器与异步迭代](check.md#arch-sema-generators)、[挂起点与取消出口](flow.md#arch-sema-suspend)、[编译期调用](comptime.md#arch-sema-callable)、[可达性](emission.md#arch-sema-template-reachability) |
