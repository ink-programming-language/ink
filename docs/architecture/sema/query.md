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
| `ExtendValidate` | `TargetDef`（`ExtendDecl`）。具体宿主分支另带 `TargetType`（规范宿主）、`InstanceKey`（代入的扩展实例，无则空）和 `QueryingModule`（扩展声明模块） | 声明分支按需运行 `ExtendValidator` 并写入 `SemaSession::ValidatedExtends`，支持 Phase 1 同 SCC 前向调用。具体分支按[扩展冲突复核](types.md#arch-sema-extend)独立记录校验结果及[定义环境的可见性和探测依赖](#arch-sema-query-dependencies)，不可写回声明级缓存。两者成环均报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ClassOrInterfaceHierarchy` | `TargetType`（规范 `hir::TypeId`，与 [`HierarchyBuilder`](types.md#arch-sema-nominal-hierarchy) 缓存键一致） | 检查类单继承链与父接口 DAG 是否有环，计算有效虚方法与接口声明集合；成环报 [`INK-S0501`](diagnostics.md#类继承接口与扩展-ink-s0500) / [`INK-S0530`](diagnostics.md#类继承接口与扩展-ink-s0500) |
| `EnumDiscriminant` | `TargetDef`（`EnumVariant`）+ 可选 `InstanceKey` | 求值枚举显式/递增判别值（含泛型枚举实例），支持前向引用同枚举其他变体；成环报 [`INK-S0421`](diagnostics.md#类型布局与-ffi-ink-s0400) |
| `TypeLayoutCompute` | `TargetType`（规范 `hir::TypeId`） | 推进[按值环、声明校验与布局计算](types.md#arch-sema-layout-ffi)，记录零长数组对元素对齐的依赖 |
| `FfiSafetyCheck` | `TargetType` | [FFI 资格](#3-ffi-安全资格指针环共归纳)的顶层缓存和依赖入口 |
| `GlobalDeclType` | `TargetDef`（全局/静态变量）+ 可选 `InstanceKey` | 仅求值全局/静态变量的显式声明类型（`&G` 取址只发起此查询，允许纯地址互指打破值环）；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `GlobalInitValue` | `TargetDef`（全局/静态变量）+ 可选 `InstanceKey` | 依赖 `GlobalDeclType`，按[初始化分类](#arch-sema-global-init)缓存 `HirGlobalVar` 及相应载荷。真正的初值求值环报 [`INK-S0151`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ComptimeConstEval` | `TargetDef`（`comptime const` / `static comptime const`）+ 可选 `InstanceKey` | 求值编译期常量并缓存于 `SemaSession::ComptimeConstVals`；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `CtorDelegationTarget` | `TargetDef`（`__construct__`）+ 可选 `InstanceKey` | 仅提取构造器首条可执行语句的直接委托目标 `InstantiatedDeclKey` 并缓存于 `SemaSession::CtorDelegationTargets`（不触发完整 `LowerFuncBody` 与 `FlowAnalyzer`），供 [`ConstructorFlowChecker::verifyNoDelegationCycle`](flow.md#arch-sema-construction) 独立 DFS 准确报告 [`INK-S0832`](diagnostics.md#所有权构造与流分析-ink-s0800) |
| `LowerFuncBody` | `Body`（完整 [`BodyLookupKey`](session.md#arch-sema-session)） | 降级具体函数体至 `HirFuncBody` 并缓存于 `SemaSession::LoweredBodies`；普通运行期自递归/互递归仅查 `DeclSignature` 不入栈，但在展开期经 [`demandLowerConcreteFunction`](driver.md#arch-sema-driver) 形成函数体降级环时由本查询截断并报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ProtocolCapability` | `TargetType` + `QueryingModule` + `TemplateDefModule` + `SubOpCode`（`ProtocolOpKind`） | 缓存 `isCopyConstructible`、`isCopyAssignable`、`isMoveAssignable`、`hasEq`、`hasLt`、`hasLe`、`hasGt`、`hasGe` 查询结果（与 `ProtocolQueryKey` 键空间一致）；成环报 [`INK-S0153`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `ReflectTypeInfo` | `TargetType`（规范 `hir::TypeId`） | 缓存 [`ComptimeReflectBuilder::buildTypeInfo`](reflect.md#arch-sema-reflect-comptime) 产出的完整 `TypeInfo` 编译期值于 `SemaSession::ReflectTypeInfoCache`；成环报 [`INK-S0150`](diagnostics.md#模块导入与查询环-ink-s0100) |
| `NegativeNameProbe` | `QueryingModule`（目标模块）+ `ProbedName`（`core::Name`） | 仅作内存中的反向失效索引，不入活动栈。与正向依赖一起按[探测记录](#arch-sema-query-dependencies)持久化 |

`QueryKey` 按 `Kind` 和表列载荷判等、散列。`LowerFuncBody` 从 [`demandLowerConcreteFunction`](driver.md#arch-sema-driver) 到查询状态、依赖边、候选暂存、失效与 `LoweredBodies` 读写都传入同一个 `Body`。该分支不再单独填写 `TargetDef` 或 `InstanceKey`。交错请求同一类型实例的 `MemberwiseCopyCtor` 和 `MemberwiseCopyAssign` 应能分别完成。仅当同一个函数体键重入活跃栈时才构成该查询的环。

## 核心算法与不变量

### arch-sema-query-cancellation

**可取消请求的会话边界** `[DONE]`

可取消的重算在独立、未发布的 [`SemaSession`](session.md#arch-sema-session) 中执行。可读取上一版冻结的输入，但查询状态、反向边、候选结果、诊断接收器和输出均为请求私有。复用需要修改的缓存前先复制。`SemaSessionOptions::Cancel` 使用下列 Core 信号，空令牌一直有效。发起方只把标志从 `false` 置为 `true`，一次请求结束后不复位或复用该标志。

```cpp
namespace ink::core
{
    struct CancellationToken final
    {
            std::shared_ptr<const std::atomic<bool>> Flag;

            bool isCancelled() const noexcept
            {
                return Flag != nullptr && Flag->load(std::memory_order_relaxed);
            }
    };
} // namespace ink::core
```

- 查询入栈前、工作队列取项前、长循环的有界批次之间、查询收尾及请求交付前轮询 `Cancel.isCancelled()`。取消优先于下节的正常规则。`tryBeginQuery` 返回 `QueryEnterResult::Cancelled` 且不入栈。活动调用逐层走提前退出路径，各层在解释普通失败、产生诊断或提交结果前检查信号，`QueryGuard` 即使由析构收尾也只撤栈、释放资源并返回 `NotStarted`，不写 `Failed` 或发布依赖。
- 驱动对已取消请求只交付 [`SemaCompileOutput::Cancelled`](driver.md#arch-sema-driver)，`Succeeded` 为假，舍弃整次会话及其缓冲区。宿主提交前执行[分析快照发布核验](../toolchain/ide/analysis.md#arch-ide-snapshot-inputs)。
- 回归覆盖候选试探、嵌套查询和最后一次查询完成后、宿主发布前取消。重发同一查询须与干净会话一致，旧请求不得交付诊断。

### 1. 压栈、记忆化、SFINAE 缓存隔离与环截断

1. **记录调用与查缓存**。`tryBeginQuery` 在检查状态前向当前调用者登记 `QueryEdge{Key, TriggerSource, TriggerSpan}`，首次进入、缓存命中与候选试探均经过此处。先按[候选查询的提交与回滚](#arch-sema-candidate-results)选择本次请求可见的结果。同一键仍在活动栈上时优先走第 2 步。否则若可见状态为 `Completed`，跨请求命中先核对[实例请求轨迹](driver.md#arch-sema-instantiation-order)和[执行预算](comptime.md#arch-sema-eval-budget)，再核对该版本所需的结果仍存在后才返回命中。缺值先按第 4 步失效。`Failed` 直接返回失败命中。
2. **命中 `InProgress`（检测到环）**：
   - 从随压栈和出栈同步维护的 `ActiveIndices` 取 `Key` 对应的索引 `FirstIndex`，并将 `ActiveStack[FirstIndex .. end]` 全部置为 `PoisonedByCycle = true`。
   - 截取子环 `ActiveStack[FirstIndex .. end] + Key`，按 `Key.Kind` 映射专用环诊断码（见上表）并经 [`SemaDiagEmitter`](diagnostics.md#arch-sema-diagnostics) 发射（环错均为 `HardError`，在 `SfinaeDiagTrap` 下亦立即透传并置 `HasHardError = true`），将环上每一次读取、类型引用或展开触发位置作为 `DiagnosticRelatedKind::CycleEdge` 附加到同一诊断，避免多处重复报错。
   - 返回 `QueryEnterResult::CycleDetected`，不再入栈。环上各帧退栈时走下表，后续访问命中 `CacheHitFailed`，同一环不重复报告。
3. **入栈与收尾**。将查询键、触发位置和 `DiagEmitter.hardErrorCount()` 快照压入 `ActiveStack`，置 `InProgress`，返回 `Entered`。仅 `Entered` 的 `QueryGuard` 可调用一次 `finish(Outcome)`，提前退出未调用时由析构按 `Failure` 收尾。调用方只传互斥的 `QueryOutcome`，由 `finishQuery` 按下表从上到下首次命中的一行决定状态、依赖和发布，出栈并返回最终状态。

   | 首个满足的条件 | 状态 | 依赖与结果 |
   | --- | --- | --- |
   | `Frame.PoisonedByCycle` 或 `DiagEmitter.hardErrorCount() > Frame.HardErrorCountAtEntry` | `Failed` | 保留失效所需输入和边，丢弃本帧未发布的结果 |
   | `Success`，已取得完整结果 | `Completed` | 保留依赖，发布一次 |
   | `PendingExpansion`，已登记[当前工作项的等待记录](#arch-sema-expansion-wait) | `NotStarted` | 撤销本轮临时结果、输入和正反向出边，由[展开工作项](expand.md#arch-sema-expansion-recheck)唤醒重算 |
   | `SubstitutionFailure`，本帧仅因候选试探可恢复失败 | `NotStarted` | 先[移交依赖](#arch-sema-query-dependencies)，再撤销本帧临时结果、输入和正反向出边 |
   | 其余情况 | `Failed` | 保留失效所需输入和边，丢弃本帧未发布的结果 |

   查询中的预留身份和临时数据仅供当前计算使用，只有 `Completed` 允许读作完整缓存，候选产物另受[提交规则](diagnostics.md#arch-sema-candidate-effects)约束。上层依赖未完成子查询时传递相应退出原因，不能把 `CacheHitFailed` 当成成功或可恢复失败。子候选淘汰后若决议本身成功，决议查询仍可提交。

   回归时让子查询报硬错误，外层恢复后仍传 `Success`，再次访问必须命中失败。另测同一环只报告一次、前向展开重算不沿用旧边，以及候选淘汰后普通上下文查询能重算并正常报错。

   `ActiveStack` 存在会话堆上。跨声明的按需拉取由显式工作栈执行，每帧由 `QueryContinuation` 保留下一条依赖的位置、局部结果与守卫。调度器按栈序显式收尾，守卫释放前不得销毁其帧。请求未完成的子键时保存续接点、压子帧并退回调度循环，子帧收尾后恢复调用者。别名、基类和按值布局的交替依赖也走这一入口，不让 C++ 递归深度随链长增长。挂起在栈内的调用仍处于 `InProgress`，与[离栈等待展开](#arch-sema-expansion-wait)分开。换帧时检查取消。用十万条非泛型别名链及末端回指版本分别验证成功与单次环诊断，另测长链取消。

4. **增量失效联动**：`QueryEngine` 持有 `SemaSession&`，`invalidateSubgraph(ChangedRoot)` 沿 `ReverseDependencyGraph` 清除受影响查询键状态及前后向陈旧依赖边、探测记录、文件记录索引和完整性标志的同时，按查询键种类调用 [`SemaSession`](session.md#arch-sema-session) 的全部集中失效接口（`invalidateTypeCaches`、`invalidateDeclDetails`、`invalidateInstantiatedAttrs`、`invalidateValidatedExtend`、`invalidateAttributeOrDecoratorDef`、`invalidateExpandedContainer`、`invalidateLoweredBody`、`invalidateComptimeConstVal`、`invalidateMaterializedGlobalInit`、`invalidateReflectTypeInfo`、`invalidateCtorDelegationTarget`）、[协议缓存的逐键失效](#4-协议能力查询缓存protocolquerycache)与[产物计划失效](expand.md#arch-sema-decorators)，并通过已注册回调通知 [`TemplateInstantiator`](generics.md#arch-sema-generics-instantiate) 清理受影响的泛型实例缓存，杜绝任何孤儿缓存残留。

### arch-sema-expansion-wait

**传递本轮展开的等待记录** `[DONE]`

1. [名称查找](resolve.md#arch-sema-pending-lookup)返回本轮尚未完成的生产项时，记录原使用点及依赖关系，将所有可能改变结果的工作项下标装入 `PendingExpansionWait::PendingProducers`。只待实例化的查找交给[定义点检查](generics.md#arch-sema-generics-phase1)，不建立本轮等待。
2. 由内向外传递同一等待记录。操作检查用 `OperationCheck` 的等待分支，表达式检查和泛型推导用各自的 `Wait`，约束用 `std::expected<bool, PendingExpansionWait>`，求值等需要同时返回诊断的入口用 `ExpansionResult<T>`。收到等待记录后停止消费当前结果，不能读布尔值、提交候选或发布缓存。各层已进入的查询显式调用 `finish(QueryOutcome::PendingExpansion)`，实际状态仍按[收尾优先级](#1-压栈记忆化sfinae-缓存隔离与环截断)确定。已失败的查询和[加载错误](driver.md#arch-sema-load-failure)不能转为等待。
3. 每次工作项尝试独立压入 `ExpansionDeferTrap`。仅返回 `bool`、指针或切片的中间接口先用 `recordExpansionWait` 将等待项并入栈顶，再返回 `false`、空指针或空切片。调用方在解释结果前检查 `pendingExpansion()`，有记录就继续上交。嵌套尝试分别归属各自工作项，退出守卫时恢复上一层。当前工作项在出栈前取走等待记录，按 [`ExpandControlFlow::Deferred` 的重试流程](expand.md#arch-sema-expansion-recheck)登记和唤醒。重试使用新守卫。

回归覆盖同一 SCC 中 `b.ready()` 新增候选和 `!hasEq(T)` 的比较约束等待生成名称。检查重试前没有最终决议或布尔缓存，生产项完成后得到与声明已就绪时相同的结果。

### arch-sema-candidate-results

**候选查询的提交与回滚** `[DONE]`

- 进入查询时若有当前候选，将 `Candidate->Warnings.size()` 记入 `WarningCountAtEntry`。若该查询读取或改变了[持久绑定](comptime.md#arch-sema-persistent-slots)的当前快照，或成功退出时该缓冲新增了[候选私有告警](diagnostics.md#arch-sema-candidate-effects)，将本次新结果、状态及相应缓存写入暂存区。依赖这类结果的新计算也随其暂存，包括跳过子查询即可返回的实例化、常量和能力缓存。没有该依赖、未触及持久绑定、通过下述首次请求复验且缓冲未增长的成功结果可在当前[展开尝试的发布边界](expand.md#arch-sema-expansion-recheck)内共享。命中已完成的查询时不再次执行求值体，也不重发求值时已交付的告警。同包跨构建复用见[告警保存与重放](../inkmeta/schema.md#arch-inkmeta-warnings)。仅在相同使用点且入口绑定版本一致时才可复用带快照的结果。否则从该点重算，不能从类型查询命中推定已提交写入。
- 查询或子查询触发[首次实例登记](driver.md#arch-sema-instantiation-order)而该登记尚属候选时，记录有序请求轨迹。只有能在命中方重放该轨迹的结果才能共享，否则连同依赖结果和实例缓存进入本候选暂存区。兄弟候选或正式请求命中共享结果前，从本次使用点的父链和可见登记集出发，逐项重放登记检查，并按[本次归属](diagnostics.md#arch-sema-candidate-effects)恢复所需任务。仅重放请求，不重做已经完成的求值或再次发告警。不能重放的版本对该请求不可见。无条件独立提交的定义体验证仍按[候选收尾](driver.md#arch-sema-candidate-commit)处理。
- 回归让浅路径候选先试探出实例，深路径兄弟再命中同一结果，交换胜负并使后者恰差一层超限。核对深度、首请求位置和任务归属同独立试探一致。
- [候选收尾](driver.md#arch-sema-candidate-commit)前地址稳定的 `CandidateDiagnostics` 是本次候选的内存身份。`TentativeResults[候选][QueryKey]` 保存独立版本，包含状态、读集、结果和缓存写集。查询先在活动帧积累写入，结束时根据上条选择发布位置。读取依次检查当前候选、父候选链、正式表，命中记录实际版本。状态、值和依赖必须来自同一版本。没有暂存读写的活动键仍参与统一判环。
- [候选收尾](driver.md#arch-sema-candidate-commit)时，内层胜出将暂存项转交父候选。最外层胜出才连同相应告警正式提交。未胜出则先[移交读依赖](#arch-sema-query-dependencies)，再撤销本候选的暂存项及相关缓存写入。此后对未提交结果的正式请求按需重算。不从淘汰候选重放其私有告警，不删除已有的正式结果或其他候选的暂存项。硬错误仍遵守[查询收尾优先级](#1-压栈记忆化sfinae-缓存隔离与环截断)。
- 暂存版本用会话内非零唯一序号标识。向父候选转交时保留序号、写集和读集。正式发布时将这些边的被调版本映射到正式表（版本 `0`），建立反向边。失效时按同一版本清除暂存写入，打断并重试依赖该版本的试探。用两个兄弟候选先后请求同键、交换胜负与收尾顺序，核对各自读边、结果和告警。

### arch-sema-query-dependencies

**试探依赖与名称探测** `[DONE]`

- 发起重载决议或泛化扩展匹配时，以当前查询为消费者。每个候选在独立的暂存区收集所读声明、类型与查询版本、名称探测及[文件读取](comptime.md#arch-sema-file-reads)。缓存命中也须收集。所有被检查过的候选都能改变决议，依赖的归属与[候选副作用](diagnostics.md#arch-sema-candidate-effects)的去留相互独立。以候选与决议查询键定位暂存区，跨多次代入窗口复用。由[候选收尾](driver.md#arch-sema-candidate-commit)调用 `finishCandidateReads` 完成移交。
- 因 `SubstitutionFailure` 回退查询或撤销[暂存的试探结果](#arch-sema-candidate-results)前，将其直接输入与出边移交给最近的保留帧。对仍保留的已完成子查询记录键和反向边，对将被撤销的中间查询递归摊开其输入，删掉指向已撤销记录的边。嵌套决议逐层并入，去重时保留来源位置。离开候选时，无论胜负都把读集并入决议消费者。没有可复验的所有者、键或版本时，相关结果不得标记为完整，按[增量复验](../inkmeta/schema.md#arch-inkmeta-reuse)重算。
- 在每次实际查找模块名称、通配导入或目录后调用 `recordLookupProbe`。按目标的规范路径记录，尚无模块身份的目录也可探测。`Name` 取可见性筛选前的同名声明集合。`from` 导入使用 `ExportName` 或 `Wildcard`，分别取[可导入的同名声明或全部声明](../../semantic/01-basic-concepts.md#basic-module-path)。`Found` 表示相应集合非空，`ResultHash` 按该集合的规范声明键及其内容版本排序计算。`Directory` 对指定子名或整个目录的模块入口、子目录与存在性作同样处理。文件系统枚举顺序不参与。
- 子模块探测和父模块导出探测分别保留命中与未命中。已有模块的 `Name` 或 `ExportName` 未命中时，另经 `recordNegativeNameProbe` 建立内存边。两者共享按模块与名称定位的失效索引，复验时仍按各自集合重算。失败诊断实际读取的隐藏项由 `Name` 探测记录。磁盘分流和回读见[依赖映射](../inkmeta/schema.md#arch-inkmeta-dep-mapping)。
- 回归时从缺失成员开始，补上后再删除。三次决议均应与全量重建选择相同，未命中的 `m.x` 与 `m.y` 必须可区分。[资源读取](comptime.md#arch-sema-file-reads)和[源码快照](../toolchain/ide/analysis.md#arch-ide-snapshot-inputs)即使对应同一规范路径也登记两类输入，分别以实际读取结果和源码版本复验。

### arch-sema-global-init

**全局变量与静态字段的按需分类** `[DONE]`

以声明的 `DefId` 和所属实例键定位原定义。导入别名与派生类访问沿用原键。按 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 区分以下依赖。

1. `GlobalDeclType` 只检查显式类型。`&G`、`addrOf(G)` 与不求值的 `typeof(G)` 按需取得类型和符号身份，均不读初值。以该规则中的 `StateA` / `StateB` 和 `BadTypeCycleA` / `BadTypeCycleB` 分别验证地址互指与声明类型环。真正读值或解引用时由[解释器访问检查](comptime.md#arch-sema-callable)选择诊断。
2. `GlobalInitValue` 先确认声明类型及[链接方向](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)，再选择 [`GlobalInitKind`](../hir/nodes.md#arch-hir-containers)。导入直接登记为 `ExternImport`，跳过本地初始化流程。跨包引用已发布定义时读取原分类，不能把普通模块导入当作外部符号。
3. 对本地运行期定义先用 [`checkAndLowerGlobalInit`](check.md#arch-sema-typecheck) 取得定型且完成流检查的初值体，记录静态候选及其待核验的基底。若非空只读切片需要证明数组基底具备[静态来源资格](../../semantic/08-comptime-and-metaprog.md#ct-materialize)，按同一键请求基底的初始化**分类**并登记依赖。前向声明可先挂起此项，待基底分类确定再完成，不能读取基底元素或把尚未分类当作动态。仅取地址不建此边。以静态候选为节点、所需基底为后继，交给[资格求解](#arch-sema-qualification)后发布分类。分类边不递归进入初值求值栈。
4. 静态项在独立帧中由 [`ValueMaterializer`](comptime.md#arch-sema-materialize) 完成物化和收尾，以 `registerMaterializedGlobalInit` 登记 `StaticMaterialized` 的常量。按上文的初始化规则检查泛型宿主的运行期静态字段，分类为动态时报 [`INK-S0968`](diagnostics.md#编译期求值反射与封口-ink-s0900)，附具体实例与初值位置。其余合法的动态项以原初值体登记 `DynamicGlobalInit` 入口和 `DynamicRuntime` 分类。静态物化和动态登记均不重做重载决议。分配器要求静态初始化，见[封口校验](emission.md#arch-sema-emission)。显式编译期求值失败不能退回动态执行。
5. 对照 `const View: slice[i32] = Data;` 在 `const Data: array[i32, 1] = [1];` 之前声明的情形。将数组初值替换为普通函数调用时，必须重新检查视图的分类。显式要求跨期物化的切片仍须通过物化器检查。

#### arch-sema-qualification

**必须满足全部依赖的资格查询** `[DONE]`

以下求解只适用于有限图上由本地条件和所有必要后继共同决定的资格。每种查询单独建图并维护缓存，只共享求解步骤。

1. 每个节点只展开一次，登记所有必要边及其反向索引。回到已登记节点时保留依赖边，继续检查其他条件。内部边不重入同一资格的 `QueryGuard`。未完成的外部输入按[查询规则](#arch-sema-query)等待或重试，不视作失败。
2. 将本地条件已经失败的节点入队。每次取出失败节点，将尚未淘汰的直接前驱标记为失败并入队，保留原因边。队列清空后其余节点通过。每个节点至多入队一次，每条边至多传播一次。
3. 仅在整次求解完成后发布结果。为受影响的查询保存依赖和失效边，包括经过环的路径，不能把暂定通过写入缓存。此过程不替代布局环、初始化求值环或模块启动顺序的检查。

### 3. FFI 安全资格指针环共归纳

[`FfiValidator::checkFfiSafetyGraph`](types.md#arch-sema-layout-ffi) 在布局已确定后按 [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c) 建图。外层经 `FfiSafetyCheck` 进入，内部按 `TypeId` 驻留节点。按值字段、数组元素、数据指针和函数签名各位置先做该位置的本地检查。允许直接终止的位置不建依赖边，例如返回位的 `void` 和数据指针的不透明目标。其余必要边交给[资格求解](#arch-sema-qualification)，结果写入会话缓存和 [`IsFfiSafe`](../hir/types.md#arch-hir-types)。

回归覆盖互递归指针、同一环上增加非法字段、指向不透明类型的指针，以及返回 `void` 的回调含合法或非法按值形参的情况。

### 4. 协议能力查询缓存（`ProtocolQueryCache`）

[`isCopyConstructible` / `isCopyAssignable` / `isMoveAssignable`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol) 与 [`hasEq` / `hasLt` / `hasLe` / `hasGt` / `hasGe`](../../semantic/05-expressions-and-flow.md#op-comparison-query) 复用表达式与生命周期检查器的 `OperationCheck<Selection>`，按各原语规定确定访问权限、调用阶段和模板定义点的扩展集合。`Selection` 由具体操作决定，例如[更新计划](types.md#arch-sema-nominal-hierarchy)或比较目标。检查完成后按下表处理。

| 结果 | 普通表达式 | 协议能力查询 | 候选[直接代换环境](../../semantic/07-generics.md#gen-two-phase)中要求该操作可用 |
| --- | --- | --- | --- |
| 可用，带选择结果 | 按所选操作继续检查和降级 | `true` | 继续筛选 |
| `UnavailableOperation`，带尚未发出的原因 | 在操作位置报告原因 | `false` | 记录为当前候选的淘汰原因 |
| `PendingExpansionWait` | [上交等待记录](#arch-sema-expansion-wait) | 暂挂 | 暂挂本次决议 |
| `ReportedOperationError`，已有硬错误 | 中止 | 查询失败 | 中止决议 |

- 将 [HIR 能力查询](../hir/nodes.md#arch-hir-exprs)中的操作、规范受查类型、查询模块及可空的模板定义模块一一映射到 `ProtocolQueryKey`，普通非模板位置的定义模块留无效值。跨包恢复时先映射两种模块身份，不能用当前消费包替换定义点。

- 可用性检查覆盖[重载决议及选定后的传参检查](check.md#arch-sema-overload)。缺少运算、歧义或按值拷贝失败均可返回不可用。选定后失败不重选操作。硬错误包括直接代换环境中的循环、超限等，按[诊断策略](diagnostics.md#sfinae-可捕获分类与抑制机制)立即报告。
- 能力查询自身不建立 `SfinaeDiagTrap`，内部真实候选仍各自按规定开窗。在 `where` 中调用能力谓词时，先取得布尔值再按约束表达式求值，例如 `!hasEq(T)` 可因比较不可用而成立。不得构造 `TypeInfo` 或操作数、执行待测操作或仅为探测实例化所选操作的函数体。
- `SemaSession` 以 `ProtocolQueryKey` 为键，仅将 `Completed` 查询的布尔值存入 `ProtocolQueryCache`。硬错误由查询状态记录。命中不提供具体方法身份，也不代替实际写入的对齐检查。依赖包括本级声明集合、基类及字段的协议选择结果，移动赋值回退到拷贝时仍保留对移动入口的未命中探测。
- 失效时把 `ProtocolCapability` 的四个键分量交给 `ProtocolQueryCache::erase`。与查询状态、依赖边一起移除同一版本，不能按类型清空其他模块或操作的条目。`clear()` 只和查询引擎整体重置同时使用。`Completed` 缺值时撤销该键的完成状态并重算。测试同一类型在 A、B 分别查比较能力和拷贝能力，改变 A 的可见扩展后逐键核对结果与全量一致。
- 回归覆盖 `struct S {}` 无可见比较时 `hasEq(S)` 为假、歧义与拷贝失败、约束环或超限。随后对相同类型直接写出非法比较，应按原位置正常诊断。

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
        MoveAssignable = 7,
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
            BodyLookupKey Body;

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

    enum class QueryOutcome : std::uint8_t
    {
        Success,
        PendingExpansion,
        SubstitutionFailure,
        Failure,
    };

    // 等待记录和 ExpansionResult 别名置于共享的 sema_records.h，供各阶段按值返回。
    struct PendingExpansionWait
    {
            std::vector<std::uint32_t> PendingProducers;
    };

    template<typename Value>
    using ExpansionResult = std::expected<Value, std::variant<core::Diagnostic, PendingExpansionWait>>;

    enum class QueryEnterResult : std::uint8_t
    {
        Entered,
        CacheHitCompleted,
        CacheHitFailed,
        CycleDetected,
        Cancelled,
    };

    enum class LookupProbeKind : std::uint8_t
    {
        Name,
        Wildcard,
        Directory,
        ExportName,
    };

    struct LookupProbe
    {
            std::string TargetModule; // 规范模块或目录路径
            core::Name ProbedName = core::NAME_None;
            LookupProbeKind Kind = LookupProbeKind::Name;
            bool Found = false;
            std::uint64_t ResultHash = 0;
    };

    struct FileReadRef
    {
            ModuleId ConsumingModule;
            std::size_t Index = 0; // 对应 SandboxFileReader::recordedDeps 的追加序号
    };

    struct QueryEdge
    {
            QueryKey Callee;
            core::SourceId TriggerSource;
            core::SourceRange TriggerSpan;
            std::size_t Version = 0; // 0 表示正式边，暂存边在正式发布时重映射
    };

    struct CandidateReadSet
    {
            QueryKey Consumer;
            std::vector<QueryEdge> Edges;
            std::vector<LookupProbe> Probes;
            std::vector<FileReadRef> FileReads;
            bool Complete = true;
    };

    struct TentativeQueryResult
    {
            std::size_t Version = 0;
            QueryStatus State = QueryStatus::NotStarted;
            CandidateReadSet Inputs;
    };

    class QueryEngine final
    {
        public:
            QueryEngine(class SemaSession& Session, class SemaDiagEmitter& DiagEmitter);
            ~QueryEngine(); // 类外定义，先按栈序收尾仍活动的查询

            void recordDependency(const QueryKey& Target, core::SourceId UseSource, core::SourceRange UseSpan);
            void recordNegativeNameProbe(ModuleId TargetModule, core::Name Name, core::SourceId UseSource, core::SourceRange UseSpan);
            void recordLookupProbe(const LookupProbe& Probe);
            void recordFileRead(FileReadRef Ref);
            void finishCandidateReads(const struct CandidateDiagnostics& Candidate, bool Selected);
            void finishCandidateResults(const struct CandidateDiagnostics& Candidate, bool Selected);
            std::span<const FileReadRef> fileReadsOf(const QueryKey& Key) const noexcept;
            std::span<const LookupProbe> lookupProbesOf(const QueryKey& Key) const noexcept;
            bool dependenciesComplete(const QueryKey& Key) const noexcept;

            QueryStatus statusOf(const QueryKey& Key) const noexcept;
            bool isActiveOnStack(const QueryKey& Key) const noexcept;
            std::size_t currentWriteVersion() const noexcept;
            std::size_t visibleVersion(const QueryKey& Key) const noexcept;
            bool isInExpansionDeferTrap() const noexcept;
            void recordExpansionWait(const PendingExpansionWait& Wait);
            const PendingExpansionWait* pendingExpansion() const noexcept;
            std::span<const QueryEdge> dependenciesOf(const QueryKey& Key) const noexcept;
            // 返回无序内部映射；跨构建持久化消费方（如 InkMetaSerializer）落盘前必须按规范键字节序排序。
            const std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash>& allDependencies() const noexcept;
            void setInstantiatorInvalidator(std::function<void(const QueryKey&)> Callback);
            void invalidateSubgraph(const QueryKey& ChangedRoot);

        private:
            friend class ExpansionDeferTrap;
            friend class QueryGuard;

            QueryEnterResult tryBeginQuery(const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            QueryStatus finishQuery(const QueryKey& Key, QueryOutcome Outcome);

            struct ActiveFrame
            {
                    QueryKey Key;
                    core::SourceId TriggerSource;
                    core::SourceRange TriggerSpan;
                    std::uint64_t HardErrorCountAtEntry = 0;
                    bool PoisonedByCycle = false;
                    const CandidateDiagnostics* Candidate = nullptr;
                    std::size_t WarningCountAtEntry = 0;
                    bool DependsOnTentativeResult = false;
                    TentativeQueryResult Pending;
                    std::unique_ptr<struct QueryContinuation> Continuation;
            };

            void reportCycleFrom(std::size_t FirstIndex, const QueryKey& RepeatedKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void removeEdgesFrom(const QueryKey& Owner);

            class SemaSession& Session;
            class SemaDiagEmitter& DiagEmitter;
            std::vector<std::optional<PendingExpansionWait>> ExpansionWaitStack;
            std::function<void(const QueryKey&)> InstantiatorInvalidator;
            std::deque<ActiveFrame> ActiveStack;
            std::unordered_map<QueryKey, std::size_t, QueryKeyHash> ActiveIndices;
            std::unordered_map<QueryKey, QueryStatus, QueryKeyHash> States;
            std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash> DependencyGraph;
            std::unordered_map<QueryKey, std::vector<QueryKey>, QueryKeyHash> ReverseDependencyGraph;
            std::unordered_map<QueryKey, std::vector<LookupProbe>, QueryKeyHash> LookupProbes;
            std::unordered_map<QueryKey, std::vector<FileReadRef>, QueryKeyHash> FileReads;
            std::unordered_map<QueryKey, bool, QueryKeyHash> CompleteInputs;
            std::unordered_map<const CandidateDiagnostics*, CandidateReadSet> CandidateReads;
            std::size_t NextVersion = 1;
            std::unordered_map<const CandidateDiagnostics*, std::unordered_map<QueryKey, TentativeQueryResult, QueryKeyHash>> TentativeResults;
    };

    // 为一次展开尝试保存等待记录，栈非空时允许暂挂。
    class ExpansionDeferTrap final
    {
        public:
            explicit ExpansionDeferTrap(QueryEngine& Engine) noexcept;
            ~ExpansionDeferTrap() noexcept;
            std::optional<PendingExpansionWait> takeWait() noexcept;

            ExpansionDeferTrap(const ExpansionDeferTrap&) = delete;
            ExpansionDeferTrap& operator=(const ExpansionDeferTrap&) = delete;

        private:
            QueryEngine& Engine;
    };

    // 仅为 Entered 的活动帧收尾。已显式 finish 的帧不在析构时重复处理。
    class QueryGuard final
    {
        public:
            QueryGuard(QueryEngine& Engine, const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan) noexcept;
            ~QueryGuard() noexcept;

            QueryGuard(const QueryGuard&) = delete;
            QueryGuard& operator=(const QueryGuard&) = delete;

            QueryEnterResult enterResult() const noexcept;
            QueryStatus finish(QueryOutcome Outcome);

        private:
            QueryEngine& Engine;
            QueryKey Key;
            QueryEnterResult Result = QueryEnterResult::Entered;
            bool Finished = false;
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

    struct UnavailableOperation
    {
            core::Diagnostic Reason;
    };

    struct ReportedOperationError
    {
    };

    template<typename Selection>
    using OperationCheck = std::variant<Selection, UnavailableOperation, PendingExpansionWait, ReportedOperationError>;

    class ProtocolQueryCache final
    {
        public:
            std::optional<bool> find(const ProtocolQueryKey& Key) const noexcept;
            void store(const ProtocolQueryKey& Key, bool Satisfied);
            void erase(const ProtocolQueryKey& Key) noexcept;
            void clear() noexcept;

        private:
            std::unordered_map<ProtocolQueryKey, bool, ProtocolQueryKeyHash> Entries;
    };
} // namespace ink::sema
```
