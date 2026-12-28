# Stage 4 实施与验收记录

## 审查后复验

本次基于 `97a266e7` 的工作区，Windows x64 Debug 和 Release 分别运行 `run_all_tests`，均为 1197 项通过、0 项失败、0 项跳过。另有 2 项按平台条件排除。当前[阶段清单](cmake/stage4_diagnostic_checks.json)有 52 个用例、24 个主规则锚点和 79 个不同的诊断码。按主验证层统计，`component` 5 项、`diagnostic` 25 项、`ir` 1 项、`native` 3 项、`source` 18 项。验证层和诊断由本轮运行记录核对。

循环展开、求值预算与查询依赖复用生产检查路径。块体展开循环的解释结果与原生结果都为累计 4、清理 4 次。数组逆序析构由 [std.core](src/std/core/mod.ink) 负责。格式化的两条执行路径共用最短有效数字逻辑。

以下阶段初验时的总数和归档日志保留原有时间范围。复验可执行 `cmake --build build/r35-Debug --target run_all_tests` 和 `cmake --build build/r35-Release --target run_all_tests`。

## 初验基线

阶段初验时在 1077 项基线上新增 39 项 Stage 4 回归，Debug、Release 各注册并执行 **1116 项**，均为 **1116 通过、0 失败、0 跳过**。[`stage4_diagnostic_checks.json`](cmake/stage4_diagnostic_checks.json) 追踪 39 项 Stage 4 用例、76 个 Stage 4 诊断与对应规范锚点，跨阶段全部 **311 个**字面发射诊断码（Stage 1–4）均有运行期断言归属。同一语义会话下使用真实 [`src/std/builtin.ink`](src/std/builtin.ink) 与 [`src/std/core/{mod.ink,util.ink}`](src/std/core/mod.ink) 完成 `comptime for (i: i32 in 0..4)` 的泛型范围实例化、脱糖与解释执行，核对完整迭代（和 `6`、清理 `4` 次）与早退（和 `1`、清理 `3` 次）均与规范一致。

起点为 `2323b3e9`。范围以[实施路线图](docs/architecture/implementation-roadmap.md#阶段-4-泛型与编译期求值)、[泛型范围的编译期迭代](docs/architecture/implementation-roadmap.md#泛型范围的编译期迭代)、[集合与范围的分阶段回归](docs/architecture/implementation-roadmap.md#集合与范围的分阶段回归)、[下标写入的三轮回归](docs/architecture/implementation-roadmap.md#下标写入的三轮回归)及[协程的分阶段验收](docs/architecture/implementation-roadmap.md#协程的分阶段验收)（4–5 泛型、反射与编译期部分）为准。本记录只列出实现、复用组件、实测证据与面向 Stage 5 的交接输入，规则正文以链接目标为准。

| 步骤与依据 | 复用组件与新增实现 | 验收入口和状态 |
| --- | --- | --- |
| 4.1 [编译期解释器、账本与物化](docs/architecture/sema/comptime.md#arch-sema-comptime)、[安全沙箱文件读取](docs/architecture/sema/comptime.md#arch-sema-file-reads)、[求值形式](docs/semantic/08-comptime-and-metaprog.md#ct-eval-forms)、[物化规则](docs/semantic/08-comptime-and-metaprog.md#ct-materialize)、[重复序列](docs/semantic/05-expressions-and-flow.md#op-collection-literal) | 复用 `ComptimeValue`、`ConstValPool`、`ValueMaterializer` 与 `scalar_constant_folder.cpp`，新增 `ComptimeAllocTable`、`ComptimeEvaluator`、`SandboxFileReader`；同一解释器服务函数调用、泛型实例、属性实参、静态初值与编译期块，取函数体前执行调用资格检查；按目标位宽与字节序管理寿命/借用/原址重建/持久槽/预算/只读物化与联合体活跃字段校验；拆分 `executeStmt`/`evalExprInFrame` 热点分支并设置 MSVC `/STACK:16777216` 防止 Debug 栈溢出 | `Stage4ComptimeEvalTest`（9 项）在 Debug/Release 全通过，含预算边界、联合体有/无活跃字段物化、沙箱文件读取与失效、`SelfNode` 原址、重复序列 `[v; N]` 复验 |
| 4.2 [两阶段检查与独立语法根](docs/architecture/sema/generics.md#arch-sema-generics-phase1)、[统一五步推导](docs/architecture/sema/generics.md#arch-sema-generics-deduce)、[泛型规则](docs/semantic/07-generics.md#gen-two-phase)、[泛型扩展](docs/architecture/sema/types.md#arch-sema-extend) | 复用 `OverloadResolver`、`ExtendRegistry`、`TypeResolver`，新增 `src/include/ink/sema/generics/` 与 `src/lib/sema/generics/`（`TemplateBinder`、`TemplateDeduction`、`TemplateSubstituter`）。覆盖参数遮蔽、独立默认实参语法根、显式/具名/依赖别名/值参数/`nullptr`/外层期望类型、`where` 短路与上下文闭包不重放、参数包展开与索引、`forward` 转发模式及泛型 `extend` 宿主推导与优先级 | `Stage4GenericsTest`（7 项）在 Debug/Release 全通过 |
| 4.3 [按需实例化与任务队列](docs/architecture/sema/generics.md#arch-sema-generics-instantiate)、[候选效果隔离](docs/architecture/sema/diagnostics.md#arch-sema-candidate-effects)、[可达性](docs/architecture/sema/emission.md#arch-sema-reachability)、[下标写入三轮](docs/architecture/implementation-roadmap.md#下标写入的三轮回归) | 复用 `CandidateBatch`、`CandidateEffectScope`、`SemaSession::internMonomorphKey`、`ReachabilityCollector` 与 Stage 3 发射链，新增 `InstantiationEngine`。区分 SFINAE 淘汰、选中函数体硬错误与约束通过后的名义定义体错误，实现缓存去重、递归深度上限、实例隔离、泛型静态字段、编译期/运行期可达集分离与 `linkonce_odr` 发射 | `Stage4InstantiationTest`（5 项）、`IndexWriteTest.GenericEntryThreeRoundIndexWriteAndCandidateEffects`（1 项）、`Stage4GenericsCodegenTest`（1 项，O0/O2 原生）全通过 |
| 4.4 [编译期语句与表达式](docs/architecture/sema/check.md#arch-sema-check)、[声明展开](docs/architecture/sema/expand.md#arch-sema-expand)、[驱动阶段](docs/architecture/sema/driver.md#arch-sema-driver)、[`typeof`](docs/semantic/08-comptime-and-metaprog.md#ct-typeof) | 扩展 `DeclExpander`（新增 `decl_expander_comptime.cpp`）、`TypeChecker`（新增 `type_checker_comptime.cpp`）、`LabelScopeStack` 与 `SemaDriver` Phase 0–5。覆盖函数体与声明容器内的 `comptime if`/`for`/`{}`、零轮/多轮独立绑定、未命中分支跳过、非法跨运行期分支跳转、`typeof` 不求值边界，以及 Phase 4 静态校验项按展开序与实例执行且重试不重复提交 | `Stage4ComptimeFlowTest`（4 项）在 Debug/Release 全通过 |
| 4.5 [空代码片段](docs/architecture/sema/expand.md#arch-sema-quote-splice)、[装饰器结果视图](docs/semantic/08-comptime-and-metaprog.md#meta-decorator-views)、[内建语言项绑定](docs/architecture/sema/session.md#arch-sema-builtin-methods) | 复用 `parser::parseCodeSlot`、`WellKnownItems` 与真实 `src/std/builtin.ink`，新增 `QuoteSpliceEngine`（本阶段负责空 `quote` 构造、种类推导、槽合法性校验）与 `DeclExpander::bindBuiltinModuleDeclarations`。验证 `TypeAugment()`、`InterfaceAugment()`、`FuncWrap(body = quote[CodeKind.Stmt] {})` 默认值与缺必填项，用真实 `builtin.ink` 副本验证 `size` 返回类型篡改、缺失/重复项与用户同名空体方法失败阶段 | `Stage4QuoteBuiltinTest`（3 项）全通过；同步更新 `Stage3BootstrapProjectTest` 使用真实 `src/std/builtin.ink` |
| 4.6 [编译期与运行期反射](docs/architecture/sema/reflect.md#arch-sema-reflect-runtime)、[反射规范](docs/semantic/10-reflection.md#meta-reflect-comptime)、[规范类型名](docs/semantic/10-reflection.md#reflect-type-name) | 复用 Stage 3 `RuntimeReflectPlan`、HIR 与 `GlobalDataEmitter`，新增 `ComptimeReflectBuilder`、`RuntimeReflectPlanner` 与 `src/lib/codegen/function_reflect.cpp`。分离基础类型描述符与 `#[reflect]` 成员元数据表，实现五类运行期句柄降低、动态查询原语、继承字段宿主/声明宿主与写权限/有效对齐校验、规范名 DAG 长度预检与失败路径清理 | `Stage4ReflectSemaTest`（2 项）与 `Stage4ReflectCodegenTest`（1 项，O0/O2 原生）全通过 |
| 4.7 [自举输入](docs/architecture/toolchain/driver/inkc.md#arch-driver-bootstrap-inputs)、[核心标准库](docs/std/README.md#核心包)、[范围与迭代](docs/std/core.md#范围与迭代)、[泛型范围的编译期迭代](docs/architecture/implementation-roadmap.md#泛型范围的编译期迭代) | 按规范编写真实源码 [`src/std/core/util.ink`](src/std/core/util.ink) 与 [`src/std/core/mod.ink`](src/std/core/mod.ink)，接入 `DeclExpander::bindCoreModuleDeclarations`、10 项 Prelude 白名单与扩展自动激活、核心内建原语（`__ink_swap`/`__ink_raw_alloc_array`/`__ink_raw_free_array` 逆序非平凡析构/`__ink_float_to_string`/`__ink_char_from_u32` 等）、六种范围下标、列表与字典二元组定长数组展开（区分 `&const` 投影与按值迭代）及 `comptime for` 迭代协议脱糖 | `Stage4CoreRangeIntegrationTest`（4 项）与 `Stage4CoreCodegenTest`（1 项，O0/O2 原生返回 `100` 且逆序析构 `321`）全通过 |
| Stage 4 [协程专项](docs/architecture/implementation-roadmap.md#协程的分阶段验收)（4–5 测试声明阶段） | 复用 `CoroutineBindingTest` 与测试声明（`Task`/`Generator`/`AsyncGenerator`），扩展泛型绑定、SFINAE 与体内硬错误、`Task[void]`、可写/只读引用、接口视图、嵌套任务、非法生成器元素（`INK-S0792`/`S0796`）、`typeof` vs 实际编译期调用（`INK-S0901`）、接口兑现及词法告警抑制 | `CoroutineBindingTest.Stage4GenericCoroutineBindingSfinaeComptimeAndInterfaceImpl`（1 项）全通过；保留用例供 Stage 5.3–5.4 换用真实 `std.task`/`std.iter` 与 `@wrap` 复验 |

## 基线与构建环境

- 起始提交：`2323b3e9`（继承 Stage 3 的 1077 项基线；保留工作区原有改动 `.idea/workspace.xml` 与未跟踪提示词文件）。
- 主构建目录：`build/`（VS 2022 x64，`INK_BUILD_MODE=debug`，`INK_LLVM_TARGETS=Native`）。`clang-format` 19.1.5 位于 `C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin\clang-format.exe`。
- 宿主配置（`Debug`/`Release`）、`INK_BUILD_MODE` 与 Ink 产物优化等级（`O0`/`O2`）保持分离；Stage 4 新增的 3 项原生 CodeGen 回归均分别发射并在 Windows x64 宿主上执行 O0 与 O2 产物。
- Debug 验证发现并修复了两类真实问题：
  1. MSVC `/Od` 下 `ComptimeEvaluator::executeStmt`（57 KB/帧）与 `evalExprInFrame`（72 KB/帧）导致深层递归超出 Windows 默认 1 MB 栈（`0xC00000FD`）。已将大 `switch` 分支拆分为细粒度私有辅助方法，并在 [`CMakeLists.txt`](CMakeLists.txt) 为 MSVC 可执行目标配置 `/STACK:16777216`（不涉及 `src/third_party`）。
  2. [`Stage3BootstrapProjectTest.BootstrapModuleTreeIdentityAndReservedConflicts`](src/testcase/toolchain/stage3_bootstrap_project_test.cpp) 原先使用 1 行旧桩 `builtin.ink`，4.5 启用 `std.builtin` 完整性校验后按规报 `INK-S0001`；已改为使用真实 [`src/std/builtin.ink`](src/std/builtin.ink) 经 `CompilerDriver --bootstrap-mode builtin` 编译。

## 专项回归实测明细

### 1. 泛型 `Entry` 的 `e[0] = 1` 三轮下标写入（`IndexWriteTest.GenericEntryThreeRoundIndexWriteAndCandidateEffects`）

| 轮次 | 输入形态 | 预期与实测结果 | 读依赖、名称探测与私有告警隔离 |
| --- | --- | --- | --- |
| 第 1 轮 | `Entry[T]` 仅有返回 `&T` 的 `__getitem__` | 经可写引用更新通过，0 错误；`Entry[i32]` 下标写入生成引用赋值 HIR | 记录 `__getitem__` 与 `__setitem__` 路径读依赖及负向名称探测；仅提交胜方路径私有告警（`INK-S9007` 1 条） |
| 第 2 轮 | 保留引用 getter，新增接受 `i32` 值的 `__setitem__` | 报 `INK-S0731`（歧义），不交付写入 HIR | 两侧读依赖均保留；歧义时**双方**候选私有告警均不提交（0 条 `INK-S9007`） |
| 第 3 轮 | 保留整数 setter，将 `__getitem__` 返回改为按值 `T` | 选中整数 setter，0 错误，交付 setter 调用 HIR | 仅提交胜方 setter 路径私有告警，不提交淘汰路径私有告警 |

### 2. 重复序列 `[v; N]` 解释器复验（`Stage4ComptimeEvalTest.RepeatSemanticsMatchesStage2ExecutionContract`）

| 场景 | 预期与实测结果 |
| --- | --- |
| `[v; 0]` / `[]` 与 `[sideEffect(); 0]` | `[sideEffect(); 0]` 执行操作数求值 1 次并析构临时值 1 次，结果为长度 0 数组；空数组 `[]` 不触发操作数求值 |
| `[v; 1]`（左值 / 右值 / 按值推入 / 只读借用） | 右值直接构造入唯一元素（0 次拷贝、1 次析构）；左值按值拷贝 1 次、退出按逆序析构；只读借用保留来源地址身份 |
| `[v; 2]`（左值 / 右值） | 操作数仅求值 1 次，拷贝构造出 2 个元素（或 1 移入 + 1 拷贝符合规范），析构 2 次且顺序与 Stage 2 原生契约一致 |

### 3. `Probe[T].Ready` 约束告警与候选隔离（`Stage4InstantiationTest.ProbeReadyShareableWarningAndCandidatePrivateIsolation`）

| 场景 | 预期与实测结果 |
| --- | --- |
| 外层候选约束求值触发 `Probe[T].Ready` 中的 `compileWarning` 后该候选落选 | 默认交付 **1 条** `INK-S9015`（跨查询可共享告警不随候选回滚丢弃） |
| 同一已完成查询缓存命中 | 复查不再重复发射 `INK-S9015`（仍保持 1 条） |
| 两次独立查询执行（不同类型实参） | 各自保留独立 `INK-S9015`（共 2 条） |
| 候选私有告警（`INK-S9007`）在候选落选时 | 随 `CandidateEffectScope` 回滚丢弃，同时保留查询读依赖供普通请求重算 |

### 4. 泛型范围的编译期迭代（`Stage4CoreRangeIntegrationTest.RealStdCoreComptimeForRangeBreakDeferAndTempCleanup`）

在同一语义会话中加载真实 [`src/std/builtin.ink`](src/std/builtin.ink)、[`src/std/core/util.ink`](src/std/core/util.ink) 与 [`src/std/core/mod.ink`](src/std/core/mod.ink)，对普通函数块内的 `comptime for (i: i32 in 0..4)` 完成真实泛型范围实例化、迭代协议脱糖，并由 `ComptimeEvaluator` 解释执行（每轮入口首条语句登记 `defer`）：

| 用例组 | 核心逻辑 | 预期值 | 实测结果 |
| --- | --- | --- | --- |
| 完整迭代 | `comptime for (i: i32 in 0..4) { defer { drops += 1; } sum += i; }` | `sum == 6`, `drops == 4` | 通过（`sum == 6`, `drops == 4`） |
| 早退 `break` | 累加前加入 `if (i == 2) { break; }`（入口已登记 `defer`） | `sum == 1`, `drops == 3` | 通过（`sum == 1`, `drops == 3`） |
| 零轮范围 | `0..0` | `sum == 0`, `drops == 0` | 通过（`sum == 0`, `drops == 0`） |
| 数组、切片与临时值清理 | 定长数组 `[3]i32`、切片 `slice[i32]` 及带 `__deinit__` 的临时可迭代源 | 元素累加正确且每轮/临时源析构次数精确 | 通过 |

## 验收结果、归档日志与负例探针

| 配置 / 检查项 | 实测结果 | 证据路径 |
| --- | --- | --- |
| Debug 全量 `run_all_tests` | **1116 声明、1116 注册、1116 通过、0 失败、0 跳过** | `build/stage4-audit/run_all_tests-Debug.log`、`build/stage4-audit/stage0-Debug.xml`、`build/stage4-audit/ctest-list-Debug.{txt,json}` |
| Release 全量 `run_all_tests` | **1116 声明、1116 注册、1116 通过、0 失败、0 跳过** | `build/stage4-audit/run_all_tests-Release.log`、`build/stage4-audit/stage0-Release.xml`、`build/stage4-audit/ctest-list-Release.{txt,json}` |
| Stage 0–4 诊断覆盖追踪 | Stage 0: 35 诊断；Stage 1: 138 诊断/74 用例；Stage 2: 109 诊断/288 用例；Stage 3: 69 诊断/43 用例；Stage 4: **76 诊断/39 用例**（39/39 预期层已验，0 降级、0 排除）；Stage 1–4 全部 **311 个**字面发射诊断码均有归属 | [`cmake/stage4_diagnostic_checks.json`](cmake/stage4_diagnostic_checks.json)、[`cmake/check_stage0_coverage.py`](cmake/check_stage0_coverage.py) |
| 覆盖检查自测与临时副本 4 项负例 | `test_stage0_coverage.py` **31/31 通过**；基于归档 `ctest-list-Release.json` 与 `stage0-Release.xml` 临时副本验证：错误预期诊断（`INK-S9999`）、漏注册、漏执行、标记跳过四项均返回非零退出码并报错，恢复后 clean 通过 | `build/stage4-audit/test_stage0_coverage.log`、`build/stage4-audit/coverage_negative_probes.log` |
| 格式、文档与依赖边界 | `clang-format` 19.1.5 格式化与 `--check` 全部 494 个自有源文件通过；`check_docs.py`（192 文法非终结符、441 规则、9127 链接/锚点、360 架构诊断码）通过；`check_frontend_dependencies.py` 通过；`git diff --check` 通过 | `build/stage4-audit/format_sources_check.log`、`build/stage4-audit/check_docs.log`、`build/stage4-audit/check_frontend_dependencies.log` |

- 39 项 Stage 4 追踪用例按步骤分布：4.1（9 项）、4.2（7 项）、4.3（8 项，含 Generic `Entry` 三轮、协程绑定、泛型原生 CodeGen）、4.4（4 项）、4.5（3 项）、4.6（3 项）、4.7（5 项）；按验证层分布：`component` 3 项、`source` 9 项、`diagnostic` 24 项、`native` 3 项（O0/O2 宿主执行，含 `without_host: "object"` 回退层）。

## 面向 Stage 5 的交接清单

| 类别 | 保留输入与配置 | Stage 4 运行环境 | Stage 5 复验目标 |
| --- | --- | --- | --- |
| 基础库源码 | [`src/std/builtin.ink`](src/std/builtin.ink)、[`src/std/core/mod.ink`](src/std/core/mod.ink)、[`src/std/core/util.ink`](src/std/core/util.ink) | 同一语义会话加载（4.7）与独立 `BuildingBuiltin`（4.5） | 5.4 拆分为独立会话：`BuildingBuiltin` -> `BuildingCore` -> `Normal`/`NoCore` 只读内存快照 |
| 范围迭代、重复序列与泛型下标三轮 | `Stage4CoreRangeIntegrationTest`、`RepeatSemanticsMatchesStage2ExecutionContract`、`GenericEntryThreeRoundIndexWriteAndCandidateEffects` 源码及诊断/清理预期 | 同一语义会话 | 5.4 挂接真实只读内存快照重跑并做规范 HIR 结构对照（`arch-inspect-hir-snapshots`） |
| 空片段、展开、反射身份与静态校验 | `Stage4QuoteBuiltinTest`、`Stage4ComptimeFlowTest`、`Stage4ReflectSemaTest` | 同一语义会话、无装饰器/完整拼接 | 5.1–5.3 扩展至暂挂查找/试算复核、9 类完整 `quote`/`splice`、自定义属性/标签、装饰器、`@wrap` 与阶段视图 |
| 协程测试组 | `CoroutineBindingTest.Stage4GenericCoroutineBindingSfinaeComptimeAndInterfaceImpl` | 测试声明环境（非真实定义包） | 5.3–5.4 补 `@wrap` 原体，并换用真实 `std.task` 与 `std.iter` 源码包快照复验 |
| 目标与语义配置 | 宿主 `x86_64-pc-windows-msvc` 与合成 32/64 位 `TargetSpec`、`SemaConfigLimits` 默认与自定义预算 | 单元测试夹具 | 5.4–5.5 沿用同一目标配置执行 `workspace_check` 与 [`src/testcase/std/optional.ink`](src/testcase/std/optional.ink) |

## 适用范围、未验证项与未决设计

| 适用范围 | Stage 4 已验证 | 留待后续阶段 |
| --- | --- | --- |
| 单包（同会话多模块） | 4.1–4.7 全量解释器、泛型、展开、反射、真实 `std.builtin` + `std.core` 与 `comptime for` 范围迭代 | Stage 5.1–5.3 补齐暂挂试探复核、完整 `quote`/`splice`、自定义属性、装饰器与 `@wrap` |
| 内存跨包 | 尚未接入 `ink::workspace_model` / `ink::workspace_check` | Stage 5.0、5.4、5.5 以独立会话只读快照验证基础库、三包转发、`std.task`/`std.iter` 与 `optional.ink` |
| 原生集成 | Windows x64 上 O0/O2 验证泛型特化、运行期成员反射、`std.core` 范围/切片/数组与逆序 `freeArray` 析构 | Stage 6 正式 `.inkmeta` 发布、混合已发布依赖、正式链接与协程执行器；非 Windows x64 目标机执行未运行 |
| 追加装载与工作区调度 | 保持既有接口兼容 | Stage 7 完整工作区调度、Stage 8 追加装载 |

- 未决设计 `[OPEN]` 保持原状（[`reflect-dynamic-type`](docs/semantic/10-reflection.md#reflect-dynamic-type)、[独占拥有指针](docs/todo.md#独占拥有指针)），未改动任何规范文档。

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
