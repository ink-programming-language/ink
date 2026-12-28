# Stage 5 实施与验收记录

## 审查后复验

本次基于 `97a266e7` 的工作区，Windows x64 Debug 和 Release 分别运行 `run_all_tests`，均为 1197 项通过、0 项失败、0 项跳过。另有 2 项按平台条件排除。当前[阶段清单](cmake/stage5_diagnostic_checks.json)有 47 个用例、16 个主规则锚点和 39 个不同的诊断码。按主验证层统计，`component` 1 项、`diagnostic` 21 项、`hir` 3 项、`native` 1 项、`source` 21 项。验证层和诊断由本轮运行记录核对。

按阶段顺序复核生成声明、包装层和实例失效。挂载前检查目标与依赖闭包，跨会话仅导入可解释体，协程计划留在拥有它的包。下方的 5.5 验证使用修订后的磁盘夹具。

以下阶段初验时的总数和归档日志保留原有时间范围。复验可执行 `cmake --build build/r35-Debug --target run_all_tests` 和 `cmake --build build/r35-Release --target run_all_tests`。

## 初验基线

阶段初验时在 Stage 4 的 1116 项基线上新增 **29 项** Stage 5 回归，Debug、Release 各注册并执行 **1145 项**，均为 **1145 通过、0 失败、0 跳过**（2 项按平台条件排除）。[`stage5_diagnostic_checks.json`](cmake/stage5_diagnostic_checks.json) 追踪 29 项 Stage 5 用例、37 个 Stage 5 诊断（含 16 个新发射诊断码归属）与对应规范锚点；Stage 1–5 全部 **327 个**字面发射诊断码均有运行期断言归属。初验中只有替换了首次初始化语句的副本完成全部正向断言。下方的逐包结果和 5.5 专项验证记录修订后的磁盘夹具。

起点承接 [`STAGE4.md`](STAGE4.md)（基线提交 `2323b3e9`）。范围以[实施路线图](docs/architecture/implementation-roadmap.md#阶段-5-元编程与源码包检查)、[源码包的跨会话检查](docs/architecture/implementation-roadmap.md#源码包的跨会话检查)、[协程的分阶段验收](docs/architecture/implementation-roadmap.md#协程的分阶段验收)（5.3–5.4 真实定义包与 `@wrap` 部分）、[`arch-workspace-check`](docs/architecture/toolchain/workspace/scheduler.md#arch-workspace-check)、[`arch-workspace-check-identity`](docs/architecture/toolchain/workspace/scheduler.md#arch-workspace-check-identity) 与 [`arch-inspect-hir-snapshots`](docs/architecture/toolchain/inspect/meta.md#arch-inspect-hir-snapshots) 为准。本记录只列出实现、复用组件、逐包实测与 Stage 6 交接输入，语言规则正文以链接目标为准。

| 步骤与依据 | 复用组件与新增实现 | 验收入口和状态 |
| --- | --- | --- |
| 5.0 [`arch-workspace-check`](docs/architecture/toolchain/workspace/scheduler.md#arch-workspace-check)、[`arch-workspace-check-identity`](docs/architecture/toolchain/workspace/scheduler.md#arch-workspace-check-identity)、[`arch-inspect-hir-snapshots`](docs/architecture/toolchain/inspect/meta.md#arch-inspect-hir-snapshots) | 新增独立库 `ink::workspace_model`（[`workspace_graph.h`](src/include/ink/toolchain/workspace/workspace_graph.h)）、`ink::workspace_check`（[`workspace_check.h`](src/include/ink/toolchain/workspace/workspace_check.h)、[`workspace_check.cpp`](src/lib/toolchain/workspace/workspace_check.cpp)）与 `HirSnapshotComparer`（[`hir_snapshot.h`](src/include/ink/toolchain/inspect/hir_snapshot.h)，复用 `HirTextPrinter` 遍历）；两库不依赖 `ink::codegen` 或 LLVM 后端，公开头不暴露 `PackageBuildOutcome`；只读快照 `CheckedPackage` 经内存 `ModuleInterface` 适配器（`isLoadedFromMetadata() == false`）挂载并共享每消费会话双向身份表 `CrossSessionIdentityMap`（含 `MetadataHydrationGuard` 与 `syncMountedBindings()`）；空目录无副作用、失败/取消不交付快照且不回退历史代 | `WorkspaceModelClientTest`（1 项）、`WorkspaceCheckClientTest`（1 项）、`Stage5HirSnapshotTest`（1 项）及独立头文件编译校验在 Debug/Release 全通过 |
| 5.1 [展开顺序与暂挂复核](docs/semantic/08-comptime-and-metaprog.md#meta-expand-order)、[声明展开与工作项](docs/architecture/sema/expand.md#arch-sema-validation-items) | 扩展 `DeclExpander`、`NameResolver`、`ImportBinder`、`QueryEngine`、`SemaDiagEmitter` 与 `SemaDriver`：静态名预登记、容器与实例位置从零连续编号、同一容器与循环导入 SCC 固定点展开、暂挂查找不退化为未定义或 SFINAE 淘汰、试算隔离（声明/查询/诊断/求值预算/实例任务/启动登记）、导入重绑与候选复核、前缀与重算后缀告警隔离及 `INK-S0152` 真环判定 | `Stage5ExpansionRecheckTest`（7 项）在 Debug/Release 全通过，覆盖仅生成 `byteAt`、更优重载、通配掩码互阻、调用另一项生成函数、源码换序、SCC 循环导入、前缀/重算后缀双 `compileWarning` 与升格错误 |
| 5.2 [属性管线](docs/architecture/sema/expand.md#arch-sema-attr-pipeline)、[运行期标签](docs/semantic/08-comptime-and-metaprog.md#attr-runtime-tag)、[完整 quote/splice](docs/architecture/sema/expand.md#arch-sema-quote-splice) | 扩展 `AttributeResolver`、`QuoteSpliceEngine`、`HygieneTable`、`TypeChecker`、`TypeResolver`、`GenericDeducer`、`TemplatePhase1Checker` 与 `parser::parseCodeSlot`：自定义属性及伴生记录、挂载目标/默认值/重复性/每挂载点独立只读槽与运行期标签、同一 `case` 多变体 vs 拆写、全部 9 类代码槽（`Expr`/`Stmt`/`Decl`/`TypeMember`/`InterfaceMember`/`Param`/`TemplateParam`/`Type`/`Base`）与空序列/多项列表/签名和约束分段/嵌套转义/立即捕获/未拼接仍校验、完整定义点-调用点卫生及来源链、动态字符串标识符 UTF-8/XID/NFC 校验与反射声明身份成员引用 | `Stage5AttrQuoteHygieneTest`（7 项）在 Debug/Release 全通过 |
| 5.3 [装饰器与包装](docs/architecture/sema/expand.md#arch-sema-decorators)、[阶段视图](docs/architecture/sema/reflect.md#arch-sema-stage-views)、[静态校验项](docs/architecture/sema/expand.md#arch-sema-validation-items)、[初始化顺序](docs/architecture/sema/emission.md#arch-sema-init-order) | 新增 `DecoratorEngine`（[`decorator_engine.h`](src/include/ink/sema/expand/decorator_engine.h)、[`decorator_engine.cpp`](src/lib/sema/expand/decorator_engine.cpp)），扩展 `DeclExpander`、`ComptimeReflectBuilder`、`InitHookScheduler` 与 `PhaseServices`：覆盖 `Member`/`Augment`/`TopLevel`/`Wrap`/静态校验五类角色、由内向外叠放、交换 `@deriveEq`/`@dirtyFlag` 核对 `declShape` 阶段视图、私有原体链与 `original`/`argExprs`/`originalCall`/接收者/匿名形参/参数包转发/`self`/`super`/协程/`#[noreturn]`/接口兑现/反射、定义点 vs 实例私有辅助声明与代次缓存失效（含读取文件变更后移除 `#[init]` 钩子撤销旧计划） | `Stage5DecoratorWrapStageViewTest`（5 项）在 Debug/Release 全通过 |
| 5.4 [自举输入](docs/architecture/toolchain/driver/inkc.md#arch-driver-bootstrap-inputs)、[自举身份](docs/architecture/toolchain/driver/inkc.md#arch-driver-bootstrap-identity)、[自举时机](docs/architecture/sema/driver.md#arch-sema-bootstrap-timing)、[协程语言项](docs/architecture/sema/session.md#arch-sema-task-items) | 按规范编写 [`src/std/task/mod.ink`](src/std/task/mod.ink) 与 [`src/std/iter/mod.ink`](src/std/iter/mod.ink)，接入 `DeclExpander::bindTaskModuleDeclarations` 与 `bindIterModuleDeclarations`；在独立语义会话中依次检查 `std.builtin` -> `std.core` -> `std.task` -> `std.iter` 与消费包，验证 `Normal`/`NoCore`、Prelude、`i32.MIN`/`MAX`、范围/重复序列/泛型下标三轮回归、HIR 快照对照（挂载序与目录不变性 + 3 项变异检出）、跨包公开/私有扩展与定义点绑定、三包属性/只读序列/阶段视图/嵌套拼接转发与上游失败传播，以及真实定义包协程专项 | `Stage5CrossSessionTest`（4 项）在 Debug/Release 全通过 |
| 5.5 [`optional[T]`](docs/semantic/02-types-and-conversions.md#type-optional)、[可选值库规范](docs/std/optional.md)、[纯编译期类型](docs/semantic/08-comptime-and-metaprog.md#ct-only-types)、[外部链接符号](docs/semantic/09-layout-and-ffi.md#ffi-link-symbol) | 直接检查磁盘文件 [optional.ink](src/testcase/std/optional.ink)，逐个反转 8 项核心预期，并验证已初始化目标的拷贝和移动赋值限制。另测赋值矩阵、原指针稳定性及 [optional_runtime.ink](src/testcase/std/optional_runtime.ink) 的跨会话检查。 | `Stage5OptionalTest`（3 项）在 Debug/Release 全通过 |

## 基线、架构边界与关键修复

- **起点与目标配置**：基线提交 `2323b3e9`（继承 [`STAGE4.md`](STAGE4.md) 的 1116 项全通过基线）。目标上下文统一为 `x86_64-pc-windows-msvc`（64 位、小端、MSVC ABI）；宿主构建配置（`Debug`/`Release`）、`INK_BUILD_MODE` 与原生测试产物优化等级（`O0`/`O2`）保持独立。
- **Sema 子模块边界与无环约束修复**：Stage 5 集成阶段通过 `check_frontend_dependencies.py` 暴露了 12 处 Sema 反向头文件依赖与 `sema/comptime <-> sema/expand` 循环。未放宽任何边界策略，而是通过纯记录下沉与回调解耦彻底清零：
  - 将纯数据记录 `SplicedCodeSlot`、`ResolvedDynamicIdent` 移至 [`sema_records.h`](src/include/ink/sema/session/sema_records.h)，并在 [`SemaSession`](src/include/ink/sema/session/sema_session.h) 提供 `findCodeSubstitution`；
  - 在 [`SemaServices`](src/include/ink/sema/session/sema_services.h) 新增 4 项窄回调（`CheckReadonlySharedTypeAdmissible`、`SpliceCodeFragment`、`SpliceCodeSequence`、`ResolveDynamicIdent`），移除 `type_resolver.cpp`、`nominal_checker.cpp`、`generic_deducer.cpp`、`template_phase1.cpp` 与 `type_checker.h` 对 `sema/expand` / `sema/comptime` 的反向依赖；
  - 将 `ComptimeEvalHooks::EvalQuote` 改为 `EvalArg` + `ReadSlice` 回调（由 [`phase_services.h`](src/lib/sema/driver/phase_services.h) 桥接 `QuoteSpliceEngine`），消除 `comptime_evaluator_expr.cpp -> quote_splice_engine.h` 与 `quote_splice_engine.cpp -> comptime_alloc_table.h` 双向环；
  - 在 [`DecoratorEngineHooks`](src/include/ink/sema/expand/decorator_engine.h) 与 [`CustomAttrHelperCallbacks`](src/include/ink/sema/expand/attribute_resolver.h) 通过前向声明 `struct ComptimeValue` 与窄回调（`BuildExpansionFirstArg`、`BuildValidationFirstArg`、`MaterializeRuntimeTag`）移除对 `comptime_value.h`、`value_materializer.h`、`comptime_reflect_builder.h` 的头文件依赖；将仅私有使用的 `ComptimeForResumeState` 下沉至 [`decl_expander_comptime.cpp`](src/lib/sema/expand/decl_expander_comptime.cpp)。
- **跨会话快照水合与挂载顺序修复**：
  - [`workspace_check.cpp`](src/lib/toolchain/workspace/workspace_check.cpp) 修复跨会话属性列表重映射后 `std::span` 悬空，统一拷贝至消费会话 `hirArena()`；
  - 在 `SemaSession` 增加 `MetadataHydrationGuard`（只读依赖水合期间将写版本固定为 0），避免消费端外层查询将上游 `ExpandedContainer`、`ValidatedExtend` 与名义布局暂存到可回滚查询版本中而在内层泛型实例化查询中不可见；
  - 新增 `CrossSessionIdentityMap::syncMountedBindings()`，在挂载完依赖快照后按规范 `SnapshotId` 排序同步跨包命名空间导入与扩展激活，保证 `{B, A}` 与 `{A, B}` 挂载顺序完全等价；
  - 修复 [`module_graph.cpp`](src/lib/sema/resolve/module_graph.cpp) 对非具体命名空间节点的直接依赖过滤条件（仅在启用直接依赖限制且包不可直接访问时隐藏无子节点的中间目录），兼顾跨包直接依赖隔离与单会话 `NamespaceOnlyProvider` 通配诊断（`INK-S0115`）。

## 逐包跨会话检查清单

下表列出 Stage 5.0、5.4、5.5 在独立 `SemaSession`（经 `WorkspaceChecker`、`isLoadedFromMetadata() == false`）下实测的全部包及其模块映射、代表性声明/实例键、直接依赖、封口状态、诊断、编译期断言与快照对照结果。真实基础库包均直接读取 `src/std` 磁盘源文件；消费包按场景读取磁盘源文件（`optional.ink`、`optional_runtime.ink`）或夹具源码。

| 包名与模式 | 源码与模块映射（含中间目录） | 代表性声明 / 实例键与语言项绑定 | 直接依赖 | 封口状态与诊断 | 编译期断言与 HIR 快照对照 |
| --- | --- | --- | --- | --- | --- |
| `std.builtin`（`BuildingBuiltin`） | [`src/std/builtin.ink`](src/std/builtin.ink) -> `std.builtin`（中间目录 `std`） | 绑定 `optional[T]`、`TypeInfo`、`AttrInfo`、`TypeDeclInfo`、`WrapFuncInfo`、`CodeKind`、`TypeAugment`、`InterfaceAugment`、`FuncWrap` 等全部内建语言项 | 无 | 成功，0 错误，6 条 `INK-S9019` | `TypeInfo` 字段表非空且供下游只读重映射 |
| `std.core`（`BuildingCore`） | [`src/std/core/mod.ink`](src/std/core/mod.ink) -> `std.core`；[`src/std/core/util.ink`](src/std/core/util.ink) -> `std.core.util`（中间目录 `std`） | `std.core.Range[T]`、`std.core.SliceIterator[T]`（4 成员模板骨架）、10 项 Prelude 白名单、`i32.MIN`/`MAX` 及核心 `extend` 绑定 | `std.builtin` | 成功，0 错误，2 条 `INK-S9019` | 跨会话导出完整 `TemplateSkeleton`、`ExpandedContainer` 与 `ExtendRegistry` 扩展集 |
| `std.task`（`Normal`） | [`src/std/task/mod.ink`](src/std/task/mod.ink) -> `std.task`（中间目录 `std`） | `std.task.Task[T]`（`TaskType`/`TaskCtor`）、`yieldNow`、`LocalExecutor`、`TaskGroup`、`JoinHandle`、`CompletionSource`、`ThreadPool` | `std.builtin`, `std.core` | 成功封口，交付只读快照；0 错误 0 告警 | `WellKnownItems` 经真实 `std.task` 声明身份绑定 |
| `std.iter`（`Normal`） | [`src/std/iter/mod.ink`](src/std/iter/mod.ink) -> `std.iter`（中间目录 `std`） | `std.iter.Generator[T]`（`GeneratorType`/`GeneratorCtor`）、`std.iter.AsyncGenerator[T]`（`AsyncGeneratorType`/`AsyncGeneratorCtor`/`AsyncGeneratorNext`）、`GeneratorItems`、`OwnedItems` | `std.builtin`, `std.core`, `std.task` | 成功封口，交付只读快照；0 错误 0 告警 | `WellKnownItems` 经真实 `std.iter` 声明身份绑定 |
| `lib` / `app`（`NoCore`，两包最小客户程序） | 临时目录 `lib/mod.ink` -> `lib`、`lib/sub/leaf.ink` -> `lib.sub.leaf`（中间目录 `lib.sub`）；`app/mod.ink` -> `app` | `lib.baseValue`、`lib.sub.leaf.leafValue`、`app.answer` | `app` -> `lib` | 成功封口；空输出目录无副作用；多消费者 `c1`/`c2` 隔离；失败/取消（含 `INK-S0111`/`INK-S0115`/`INK-W0005`）不交付快照 | 全部挂载适配器 `isLoadedFromMetadata() == false` |
| `app` / `ambig_idx` / `nocore_app`（Stage 4 用例跨会话复验） | `dir_alpha/app.ink` 与 `dir_beta/nested/app.ink` -> `app`；`ambig_idx`；`nocore_app` | `std.core.Range[i32]`、`std.core.SliceIterator[i32]`、`app.EntryRef[i32]`、`app.EntryVal[i32]`、`ambig_idx.EntryBoth[i32]`、`std.builtin.optional[i32]` | `app`: `std.builtin`, `std.core`, `dep_one`, `dep_two`；`nocore_app`: 仅 `std.builtin` | `app` 成功（0 错）；`ambig_idx` 失败并报 `INK-S0731`（不交付快照）；`nocore_app` 成功且 `NC_VAL == 43`，引用 `Range[i32]` 失败 | `FULL_SUM == 6`、`FULL_DROPS == 4`、`BREAK_SUM == 1`、`BREAK_DROPS == 3`、`SLICE_PRELUDE == 53`、`REPEAT_MARK == 101`、`IDX_SMOKE == 19103`；重排依赖与换目录 HIR 快照全等，3 项变异（换 `__setitem__` 重载、换副作用步序、删 `defer` 清理）均检出并定位 |
| `consumer`（`Stage5HirSnapshotTest`，`NoCore`） | `dir_alpha/consumer.ink` vs `dir_beta/nested/consumer.ink` -> `consumer` | `dep_a.fa`、`dep_b.fb`、`consumer.Box.__setitem__`（`i32` vs `i64` 重载）、`consumer.entry` | `dep_a`, `dep_b` | 成功封口；0 错误 | 确认会话内 `ModuleId` 实际不同但规范 HIR 快照全等；3 项变异均在 `consumer.entry` 精确定位差异 |
| `ext_a` / `ext_b` / `c_direct` / `c_via_b_{1,2}`（扩展可见性与定义点绑定） | `ext_a`、`ext_b`、`c_direct`、`c_via_b_1`、`c_via_b_2`（及负例 `c_no_ext`、`c_no_dep`） | `ext_a` 上 `extend i32`（`pubDouble` / 私有 `privTriple`）、`ext_b.applyPubDouble[i32]` | `c_direct` -> `ext_a`；`c_via_b_*` -> 仅 `ext_b`（`ext_a` 仅在传递闭包） | `c_direct` 见公开 `pubDouble`（`VAL == 12`）、不可见 `privTriple`；`c_via_b_{1,2}` 交换首次实例化者均通过（`R1 == 18`、`R2 == 30`）；`c_no_ext`/`c_no_dep` 拒绝且不交付快照 | 验证 `ext_b.applyPubDouble` 模板骨架冻结定义点可见扩展 `ext_a`，消费端仅导入 `ext_b` 不泄露 `ext_a` 扩展 |
| `pkg_a` / `pkg_b` / `pkg_c`（三包身份、转发、变更与失败传播） | `pkg_a`、`pkg_b`、`pkg_c` | `pkg_a.Mark`（可重复属性 x2）、`pkg_a.Target`（`@addExtra` + `@captureEarlyView`）、`pkg_a.shift[i32]`、`pkg_b.FWD_ATTR`/`FWD_PTR`/`FWD_FIELDS`/`FWD_EARLY_VIEW`/`FWD_EXPR`、`pkg_b.relayShift[i32]` | `pkg_b` -> `pkg_a`；`pkg_c` -> `pkg_a`, `pkg_b` | `pkg_a`/`pkg_b`/`pkg_c`（顺序 `{A,B}` 与 `{B,A}`）均封口成功；缺 `pkg_a` 失败，恢复后成功；上游 `pkg_a` 失败时 `pkg_b`/`pkg_c` 均报 `INK-W0005` 且 `Snapshot == nullptr` | `SPLICE_VAL == 22`、`SHIFT_VAL == 15`（改 `pkg_a` 模板体后新快照得 `30`、旧快照仍只读得 `15`）；全部 6 项 `comptime` 身份断言通过 |
| `coro_app`（真实 `std.task`/`std.iter` 协程专项） | `coro_app` | `std.task.Task[i32]`/`Task[void]`/`Task[&i32]`/`Task[&const IView]`/`Task[Task[i32]]`、`std.iter.Generator[i32]`、`std.iter.AsyncGenerator[i32]`、`@wrapAsync`/`@wrapGen` 私有原体、`coro_app.Task` 同名用户类型 | `std.builtin`, `std.core`, `std.task`, `std.iter` | 正例封口成功（含 `#[allow(unused_variable)]` 抑制，0 错 0 告）；负例按规报 `INK-S0796`、`INK-S0850`、`INK-S0901` | `SFINAE_NM == 2`；`typeof` 与反射断言确认包装后签名与用户同名 `Task` 身份分离 |
| `opt_verbatim` / `opt_matrix` | 磁盘原文件 [`src/testcase/std/optional.ink`](src/testcase/std/optional.ink)及独立内存副本 | `optional[*i32]`、`optional[optional[*i32]]`、`optional[type]`、`optional[i32]`、`optional[Resource]`、`optional[Pinned]`、`optional[CopyOnlyPinned]`、`optional[MoveTrack]` | `std.builtin`, `std.core` | 原文件成功，5 条 `INK-S9019` 和 2 条 `INK-S9001`。已初始化目标的两份负例分别报 `INK-S0820` 和 `INK-S0823`。LF、CRLF 各 8 项反转均报 `INK-S0970` | 原 `comptime` 块全部断言与 4x2 赋值矩阵及指针稳定性断言均实际执行并通过 |
| `optional_runtime`（Stage 6.6 运行期对照） | 磁盘原文件 [`src/testcase/std/optional_runtime.ink`](src/testcase/std/optional_runtime.ink) -> `optional_runtime` | 6 个 `#[abi("C")] #[linkExport]` 导出函数及 `Resource`（含 `__move_assign__`）、`Pinned`、`CopyOnlyPinned` | `std.builtin`, `std.core` | 成功，0 错误，4 条 `INK-S9019` | 已在 HIR 中核实全部 6 个 C ABI 导出函数完整存在，待 Stage 6.6 正式链接并宿主执行 |

## 专项验证明细

### 1. 三包身份转发、只读不可变性与上游失败恢复（`Stage5CrossSessionTest.ThreePackageIdentityForwardingMutationAndUpstreamFailure`）

- **属性挂载身份与共享槽**：`pkg_a.Target` 连续挂载两个同值可重复属性 `#[Mark(7)]`、`#[Mark(7)]`；`pkg_b` 转发第二项 `FWD_ATTR = typeInfo(pkg_a.Target).attrs[1]` 及 `FWD_PTR = FWD_ATTR.asRecord[pkg_a.Mark]()`；`pkg_c` 同时直接读取与经 `pkg_b` 读取，验证 `p1 == fwdDirect && p1 == fwdRec` 且 `p0 != p1 && p0 != fwdDirect`，证明跨会话重映射按挂载点保留只读槽身份而非按值合并。
- **只读序列、早期阶段视图与嵌套拼接**：`pkg_b` 转发 `FWD_SEQ`、`FWD_FIELDS = pkg_a.FIELDS`、`FWD_EARLY_VIEW = pkg_a.Target.EARLY_VIEW`（`@captureEarlyView` 在 `@addExtra` 之前捕获，仅含 1 个字段 `x`）和嵌套 `quote` 产物 `FWD_EXPR`；`pkg_c` 验证 `pkg_b.FWD_SEQ[2] == 8`、`pkg_a.FIELDS.asPtr() == pkg_b.FWD_FIELDS.asPtr()`、`FWD_EARLY_VIEW.fields.len() == 1` 而最终 `typeInfo(pkg_a.Target).fields.len() == 2`、以及 `$(pkg_b.FWD_EXPR) == 22`。
- **挂载换序、依赖移除与模板变更**：消费会话分别以 `{Std.Builtin, Std.Core, A, B}` 和 `{Std.Core, B, Std.Builtin, A}` 挂载均得相同结果；移除 `pkg_a` 报依赖错误，恢复后重开会话通过；将 `pkg_a.shift` 模板体常量由 `10` 改为 `25` 后，新快照 `SnapshotId` 变更且下游得 `SHIFT_VAL == 30`，而复用旧快照 `OutA1`/`OutB1` 仍稳定得 `15`（旧快照严格只读且未产生发布代）。
- **上游失败传播**：通过 `WorkspaceChecker::checkGraph` 使 `pkg_a` 类型错误，核实 `pkg_a`、`pkg_b`、`pkg_c` 均 `Succeeded == false`、`Snapshot == nullptr`，且 `pkg_b`/`pkg_c` 均收到 `INK-W0005`（`WorkspaceDependencyResolutionFailed`），下游不回退任何历史成功快照。

### 2. 真实 `std.task` 与 `std.iter` 协程跨会话专项（`Stage5CrossSessionTest.RealStdTaskAndStdIterCoroutinesCrossSession`）

- 在四个独立语义会话中依次检查 `std.builtin` -> `std.core` -> [`src/std/task/mod.ink`](src/std/task/mod.ink) -> [`src/std/iter/mod.ink`](src/std/iter/mod.ink)，验证 7 项协程 `WellKnownItems`（`TaskType`/`TaskCtor`/`GeneratorType`/`GeneratorCtor`/`AsyncGeneratorType`/`AsyncGeneratorCtor`/`AsyncGeneratorNext`）均来自真实定义包源码而非手工夹具。
- 消费包 `coro_app` 完整覆盖：类型别名 `using IntTask = StdTask[i32]`、用户同名 `struct Task` 与 `std.task.Task` 身份隔离、`Task[void]`、`Task[&i32]`/`Task[&const i32]`/`Task[&const IView]`、嵌套 `Task[Task[i32]]`、`for await`、`@wrapAsync`/`@wrapGen` 包装 `async func` 与 `generator func` 并通过 `originalCall` 调用私有原体、接口兑现（`Worker : IAsyncWorker`）、`typeof` 与反射签名校验、`#[allow(unused_variable)]` 词法告警抑制、以及泛型 SFINAE 回退（`SFINAE_NM == 2`）。
- 负例全部检出：非法生成器元素 `Generator[&i32]` / `Generator[void]` / `Generator[NonMovable]` 均报 `INK-S0796`（`SemaInvalidGeneratorType`）；选中协程体返回局部悬空借用报 `INK-S0850`（`SemaDanglingDirectBorrow`）；编译期实际调用 `async func` 报 `INK-S0901`（`SemaComptimeForbiddenOperation`）。

### 3. 可选值的首次初始化和赋值（`Stage5OptionalTest`）

[磁盘夹具](src/testcase/std/optional.ink) 用 `var movedTarget: optional[Resource];` 声明尚未初始化的局部变量，再用 `movedTarget = move(owner);` 完成首次初始化。检查直接执行它的声明级 `comptime` 块，核对空值与空指针、嵌套可选值、编译期类型、析构计数和空回调短路。测试针对 LF 和 CRLF 各生成 8 份独立副本，每份只反转一项预期。逐一断言唯一硬错误为 `INK-S0970`，位置在对应的 `compileError` 调用内。

依据[拷贝协议](docs/semantic/03-memory-and-ownership.md#mem-copy-protocol)、[赋值与生命周期](docs/semantic/03-memory-and-ownership.md#mem-raii-assign)和 [optional 约束](docs/std/optional.md)，`Resource` 自定义析构且未声明移动赋值。把目标改为已初始化后，拷贝赋值报 `INK-S0820`，移动赋值报 `INK-S0823`。两条负例保留了原问题的触发条件。

默认策略保留真实的 `manual_move` 与未使用变量警告。测试核对源位置、数量和严重性，并确认将 `manual_move` 设为 `deny` 后拒绝交付快照。

- **完整赋值矩阵与原指针稳定性**（`Stage5OptionalTest.OptionalAssignmentMatrixCapabilitiesAndPointerStability`）：验证 `optional[i32]`（4 种拷贝赋值）与带 `__move_assign__` 的 `optional[MoveTrack]`（4 种移动赋值），核实两侧有值赋值时原 `asPtr()` 指向的活跃载荷原地更新且寿命连续（与 `emplace` 先析构旧载荷再重建严格区分），并核对 4 类能力限制（`isCopyConstructible`/`isCopyAssignable`/`isMovable`/`isMoveAssignable`）。

## 验收结果、归档日志与负例探针

| 配置 / 检查项 | 实测结果 | 证据路径 |
| --- | --- | --- |
| Debug 全量 `run_all_tests` | **1145 声明、1145 注册、1145 通过、0 失败、0 跳过**（2 项按平台条件排除） | `build/stage5-audit/run_all_tests-Debug.log`、`build/stage5-audit/stage0-Debug.xml`、`build/stage5-audit/ctest-Debug-inventory.txt` |
| Release 全量 `run_all_tests` | **1145 声明、1145 注册、1145 通过、0 失败、0 跳过**（2 项按平台条件排除） | `build/stage5-audit/run_all_tests-Release.log`、`build/stage5-audit/stage0-Release.xml`、`build/stage5-audit/ctest-Release-inventory.txt` |
| Stage 0–5 诊断覆盖追踪 | Stage 0: 35 诊断；Stage 1: 138 诊断/74 用例；Stage 2: 109 诊断/288 用例；Stage 3: 69 诊断/43 用例；Stage 4: 76 诊断/39 用例；Stage 5: **37 诊断/29 用例**（29/29 预期层已验，0 降级、0 排除）；Stage 1–5 全部 **327 个**字面发射诊断码均有归属 | [`cmake/stage5_diagnostic_checks.json`](cmake/stage5_diagnostic_checks.json)、[`cmake/check_stage0_coverage.py`](cmake/check_stage0_coverage.py) |
| 覆盖检查自测与临时副本 4 项负例 | `test_stage0_coverage.py` **32/32 通过**；基于真实 Debug 列表与 JUnit XML 临时副本验证 4 项负例均返回 `rc=1`：错误预期（`INK-W0006 -> INK-S0999` 报 `INVALID_STAGE5_DIAGNOSTIC` + `UNOWNED_STAGE1_DIAGNOSTIC`）、漏注册（`MISSING_REGISTRATION` + `STAGE5_OWNER_NOT_PASSED`）、漏执行（`UNEXECUTED_TEST` + `UNCOVERED_STAGE5_DIAGNOSTIC`）、标记跳过（`SKIPPED_TEST` + `STAGE5_OWNER_NOT_PASSED`），恢复后基线复验 `rc=0` | `build/stage5-audit/test_stage0_coverage.log`、`build/stage5-audit/stage5-negative-probes.log` |
| 格式、文档、边界与 diff 检查 | `clang-format` 19.1.5 格式化与 `--check` 全部 **513 个**自有源文件通过；`check_docs.py`（192 文法非终结符、441 规则、9127 链接/锚点、360 架构诊断码）通过；`check_frontend_dependencies.py` 通过（0 边界违规、0 子模块环）；`git diff --check` 通过；`optional.ink` 与 `docs/` 差异长度为 0 | `build/stage5-audit/format_sources_check.log`、`build/stage5-audit/check_docs.log`、`build/stage5-audit/check_frontend_dependencies.log`、`build/stage5-audit/git-diff-check.log` |

- 29 项 Stage 5 追踪用例按步骤分布：5.1（7 项）、5.2（7 项）、5.3（5 项）、5.4（含 5.0 客户程序与 HIR 快照共 7 项）、5.5（3 项）；按验证层分布：`component` 1 项、`hir` 1 项、`source` 11 项、`diagnostic` 16 项。

## 面向 Stage 6（含 6.6）的交接清单

以下真实源码、依赖集合与目标配置全部保留在仓库中，正式发布 `.inkmeta` 与 Stage 6.6 链接执行时可直接从源码重建：

- **基础与标准库真实源码包**：
  - `std.builtin`（`BuildingBuiltin`）：[`src/std/builtin.ink`](src/std/builtin.ink)，无依赖；
  - `std.core`（`BuildingCore`）：[`src/std/core/mod.ink`](src/std/core/mod.ink)、[`src/std/core/util.ink`](src/std/core/util.ink)，直接依赖 `std.builtin`；
  - `std.task`（`Normal`）：[`src/std/task/mod.ink`](src/std/task/mod.ink)，直接依赖 `std.builtin`, `std.core`；
  - `std.iter`（`Normal`）：[`src/std/iter/mod.ink`](src/std/iter/mod.ink)，直接依赖 `std.builtin`, `std.core`, `std.task`。
- **目标配置**：`x86_64-pc-windows-msvc`（小端、64 位、MSVC ABI；可扩展至其他目标三元组）。
- **Stage 6.6 `optional` 运行期对照源码**：[`src/testcase/std/optional_runtime.ink`](src/testcase/std/optional_runtime.ink)（排除 `optional[type]` 与 `typeInfo` 等纯编译期场景，直接依赖 `std.builtin`, `std.core`；复验入口 `Stage5OptionalTest.OptionalRuntimeCounterpartSealsWithCExports`）。导出符号及 Stage 6.6 链接执行预期：

| C ABI 导出符号（`#[abi("C")] #[linkExport]`） | 预期返回值 | 核对语义与清理事件 |
| --- | --- | --- |
| `ink_opt_empty_vs_null_ptr` | `1` | 空 `optional[*i32]` 与存 `nullptr` 可区分；嵌套 `optional` 状态独立 |
| `ink_opt_copy_assign_matrix` | `1` | 4 种空/有值拷贝赋值全通过；两侧有值时原 `asPtr()` 观察到原地更新为 `i32.MAX` |
| `ink_opt_move_assign_matrix` | `3` | 4 种空/有值移动赋值全通过；两侧有值原地更新保留载荷地址，`Resource` 累计析构 3 次 |
| `ink_opt_resource_lifecycle` | `2` | `emplace` x2 + 移动赋值 + `take` 后 `drops == 1`，作用域退出后 `drops == 2` |
| `ink_opt_pinned_and_copy_only` | `141` | `Pinned.emplace(42)` + `CopyOnlyPinned` 拷贝构造 `99` 之和为 `141` |
| `ink_opt_null_callback_short_circuit` | `7` | 空 `func_ptr` 可选调用跳过实参 `increment(&calls)`（`calls == 0`），`orelse` 返回 `7` |

- **跨包复验入口**：[`stage5_cross_session_test.cpp`](src/testcase/toolchain/stage5_cross_session_test.cpp)、[`stage5_hir_snapshot_test.cpp`](src/testcase/toolchain/stage5_hir_snapshot_test.cpp)、[`stage5_optional_test.cpp`](src/testcase/toolchain/stage5_optional_test.cpp)、[`workspace_model_client_test.cpp`](src/testcase/toolchain/workspace_model_client_test.cpp)、[`workspace_check_client_test.cpp`](src/testcase/toolchain/workspace_check_client_test.cpp)。

## 适用范围、未验证项与未决设计

| 适用范围 | Stage 5 已验证 | 未验证或留待后续阶段 |
| --- | --- | --- |
| 单包（同会话多模块） | Stage 0–4 全部 1116 项回归继续全通；Stage 5.1–5.3 确定性展开、暂挂试探复核、9 类完整 `quote`/`splice`、自定义属性/运行期标签、装饰器、`@wrap` 与阶段视图全通过 | — |
| 内存跨包（独立会话只读快照 `CheckOnly`） | `ink::workspace_model`、`ink::workspace_check`、`HirSnapshotComparer`、真实 `std.builtin`/`std.core`/`std.task`/`std.iter`、范围/重复序列/泛型下标三轮回归、跨包扩展与定义点绑定、三包属性/序列/视图/拼接转发、上游失败传播、真实协程及 `optional.ink`/`optional_runtime.ink` 语义封口 | — |
| 原生集成与发布 | 沿用 Stage 2–4 Windows x64 O0/O2 原生与宿主回归（全部继续通过）；`CheckOnly` 路径按设计不触发代码生成、发布与链接 | Stage 6 正式 `.inkmeta` 发布、混合已发布依赖复验、`optional_runtime.ink` 正式原生链接执行（6.6）与协程执行器；非 Windows x64 宿主未执行 |
| 追加装载与工作区调度 | 保持既有接口兼容 | Stage 7 完整工作区调度、Stage 8 追加装载 |

- **未决项**：[`reflect-dynamic-type`](docs/semantic/10-reflection.md#reflect-dynamic-type)（运行期构造新类型）与[独占拥有指针](docs/todo.md#独占拥有指针) 保持 `[OPEN]` 未改动。

## 复验命令

```powershell
$cf = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin\clang-format.exe"
$env:CL = '/MP6'
$env:CTEST_PARALLEL_LEVEL = '6'
python cmake/format_sources.py --clang-format $cf
python cmake/format_sources.py --check --clang-format $cf
python cmake/check_docs.py
python -B cmake/check_frontend_dependencies.py
python -B cmake/test_stage0_coverage.py
foreach ($config in 'Debug', 'Release') {
    cmake --build build --config $config
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    ctest --test-dir build -C $config -N
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    cmake --build build --config $config --target run_all_tests
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
git diff --check
git status --short
```
