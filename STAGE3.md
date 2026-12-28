# Stage 3 实施与验收记录

## 审查后复验

本次基于 `97a266e7` 的工作区，Windows x64 Debug 和 Release 分别运行 `run_all_tests`，均为 1197 项通过、0 项失败、0 项跳过。另有 2 项按平台条件排除。当前[阶段清单](cmake/stage3_diagnostic_checks.json)有 64 个用例、32 个主规则锚点和 72 个不同的诊断码。按主验证层统计，`component` 1 项、`diagnostic` 28 项、`native` 17 项、`object` 2 项、`source` 16 项。验证层和诊断由本轮运行记录核对。

补齐目录模块导入、接口槽的宿主、闭包捕获与实例启动归属。通过实例方法与接口分派、分配器、捕获和参数顺序的原生对照。

以下阶段初验时的总数和归档日志保留原有时间范围。复验可执行 `cmake --build build/r35-Debug --target run_all_tests` 和 `cmake --build build/r35-Release --target run_all_tests`。

## 初验基线

阶段初验时在 1034 项基线上新增 43 项 Stage 3 回归，Debug、Release 各注册并执行 1077 项，均为 0 失败、0 跳过。`stage3_diagnostic_checks.json` 追踪 43 项用例、23 条语义规则与 69 个 Stage 3 诊断，跨阶段全部 254 个字面发射诊断码均有运行期断言归属。独立 `X86;AArch64` 双后端构建实际发射 11 个目标的 IR 和 O0、O2 对象，224 组签名通过参考 Clang 22.1.8 严格 `--require-emission` 对照。目标机原生执行限 Windows x64。

起点为 `3102dcc9`。范围以[实施路线图](docs/architecture/implementation-roadmap.md#阶段-3-多模块与多态)、[跨模块调用与启动](docs/architecture/implementation-roadmap.md#跨模块调用与启动)及[协程的分阶段验收](docs/architecture/implementation-roadmap.md#协程的分阶段验收)（2–3 原生调用）为准。表中只记录实现、复用组件与实测证据，规则正文以链接目标为准。逐项归属见[规则和诊断追踪清单](cmake/stage3_diagnostic_checks.json)。

| 步骤与依据 | 复用组件与新增实现 | 验收入口和状态 |
| --- | --- | --- |
| 3.1 [模块图与导入](docs/architecture/sema/resolve.md#arch-sema-module-graph)、[名称解析](docs/architecture/sema/resolve.md#arch-sema-name-resolve)、[可见性](docs/architecture/sema/resolve.md#可见性边界visibilitychecker)、[自举输入](docs/architecture/toolchain/driver/inkc.md#arch-driver-bootstrap-inputs) | 复用 `ModuleGraph`、`ModulePathResolver`、`SourceModuleProvider`、`NameResolver`、`VisibilityChecker`、`planSourceInputs` 与 `CompilerDriver`。补齐单文件根/目录根/`mod.ink`、大小写/NFC 校验、叶模块穿透与越界、未导入中间模块、公开签名泄露、Core Prelude 白名单、`--bootstrap-mode` 与保留包名冲突 | `Stage3ModuleVisibilityTest`（6 项）与 `Stage3BootstrapProjectTest`（3 项）在 Debug/Release 全通过，含正逆序输入一致性 |
| 3.2 [封口与分配器](docs/architecture/sema/emission.md#arch-sema-emission)、[包内符号](docs/architecture/sema/emission.md#arch-sema-link-symbols)、[目标预检](docs/architecture/sema/driver.md#arch-sema-target-failure)、[发射前核验与本地名](docs/architecture/codegen/driver.md#arch-codegen-link-symbols) | 扩展 `GlobalAllocatorValidator`、`FfiSymbolConflictChecker`、`ReachabilityCollector`、`TargetPrecheck` 与 `PackageEmitter`，新增 `LocalNameAllocator`。按目标修饰分组检查 FFI 冲突与运行库入口保留；仅定义包发射强符号 `__ink_heap_alloc`/`__ink_heap_free`；实现顺序无关的 `.local.N` 与 Mach-O `_` 避让，后端以 `INK-G0005` 拒绝显式与生成符号冲突 | `Stage3PackageSealTest`（3 项）与 `Stage3AllocatorSymbolTest`（6 项）全通过，O0/O2 验证强符号覆写、默认回退、OOM 陷阱、地址隔离与 Darwin 本地名 |
| 3.3 [继承与接口](docs/architecture/sema/types.md#arch-sema-nominal-hierarchy)、[基础类型描述符](docs/architecture/sema/reflect.md#arch-sema-reflect-runtime)、[多态转换](docs/architecture/sema/check.md#arch-sema-conversions)、[接口槽与分派](docs/architecture/codegen/abi.md#接口方法槽签名)、[堆对象删除](docs/architecture/codegen/emit.md#堆对象删除) | 扩展 `NominalChecker`、`LayoutCalculator`、`ConversionChecker`、`FlowAnalyzer`/`ConstructorFlow`、`GlobalDataEmitter` 与 `FunctionEmitter`，新增 `hierarchy_builder.cpp` 与 `function_polymorphism.cpp`。接入真实 `RuntimeReflectPlan`（未启用成员反射的类型描述符、未过滤基类链与按 `(hash64, key)` 排序的接口索引）、虚表与有效接口表查找、异址同型描述符比对、析构期 `Derived.tag -> Base.tag` 虚表回滚及多态 `delete` | `Stage3OopInterfaceTest`（4 项）与 `Stage3PolymorphismTest`（4 项，O0/O2 原生）全通过，覆盖自定义分配器下的原址、过对齐尺寸/对齐与精确析构释放序列 |
| 3.4 [闭包脱糖](docs/architecture/sema/check.md#arch-sema-desugar)、[上下文推导](docs/architecture/sema/check.md#arch-sema-overload)、[单槽入口与可达性](docs/architecture/sema/types.md#闭包的单槽入口)、[转发桩](docs/architecture/codegen/emit.md#单槽闭包转发桩) | 扩展 `ComptimeValue`、`ValueMaterializer`、`ReachabilityCollector`、`GlobalDataEmitter` 与 `FunctionEmitter`，新增 `type_checker_lambda.cpp` 与 `function_closures.cpp`。区分双槽 `func` 与单槽 `func_ptr`，完成上下文下推、重载共识/冲突（`INK-S0753`）、捕获与移动/借用约束、零捕获/内联/堆环境与清理、单槽入口去重与静态重定位地址一致、`f(replace(f))` 告警与求值顺序、空指针陷阱 | `Stage3ClosureFuncTest`（Sema 3 项 + CodeGen 3 项，O0/O2 原生）全通过 |
| 3.5 [非泛型扩展登记](docs/architecture/sema/resolve.md#arch-sema-visible-extensions)、[声明校验](docs/architecture/sema/types.md#arch-sema-extend)、[分层重载](docs/architecture/sema/check.md#arch-sema-overload) | 扩展 `ExtendRegistry`、`SourceModuleProvider`、`DeclExpander`、`TypeResolver`、`OverloadResolver` 与 `TypeChecker`，新增 `extend_validator.cpp`。落实目标/成员限制与冲突（`INK-S0570`/`S0571`/`S0574`/`S0575`/`S0564`/`S0518`）、模块/别名/通配/子模块激活矩阵与非激活边界、主层优先与派生到基类首可行层即止、歧义不回退（`INK-S0731`）、落选候选私有告警隔离、查询读依赖保留与增量失效 | `Stage3ExtendOverloadTest`（Sema 3 项 + CodeGen 1 项，O0/O2 原生）全通过 |
| 3.6 [初始化钩子调度](docs/architecture/sema/emission.md#arch-sema-init-order)、[动态初始化发射](docs/architecture/codegen/emit.md#核心降低规则)、[启动对象](docs/architecture/codegen/driver.md#arch-codegen-driver) | 扩展 `InitHookScheduler`、`ReachabilityCollector`、`PackageEmitter`，新增独立公开头与实现 `aot_program_init_synthesizer.{h,cpp}`（已接入独立头编译测试）及隔离宿主 `host_startup_driver.c`。支持同组钩子环 `INK-S0965`、重复计划去重与冲突拒绝 `INK-G0005`、大量单模块优先级组、`llvm.global_ctors`/`llvm.used` 与 `StaticExits` 登记 | `Stage3InitSchedulerTest`（2 项）与 `Stage3StartupObjectTest`（2 项，O0/O2 隔离进程）全通过；路线图 `demo` 完整链接日志为 `[1, 2, 5, 3, 4]`，仅移除启动对象为 `[3]` |
| 2–3 [协程原生调用](docs/architecture/implementation-roadmap.md#协程的分阶段验收)（跨 3.3、3.4） | 复用 Stage 2 协程驱动与预绑定声明，扩展 `suspend_flow.cpp`、`coroutine_verify.cpp`、`type_checker_lambda.cpp`、`type_checker_call.cpp`、`function_coroutine.cpp`、`function_calls.cpp`、`function_emitter.cpp` 与 `function_closures.cpp`（`take_invoker_fn` 交接后释放堆壳）。覆盖类虚/接口/默认接口/函数指针/双槽 `func` 的 `Task`/`Generator`/`AsyncGenerator`、不可移动参数保址、`send(move(file), await getPort())` 三态、部分构造/临时数组/匿名守卫、异步闭包环境接管与部分捕获取消 | `Stage3CoroutinePolyClosureTest`（3 项，O0/O2 原生）、`Stage3ClosureFuncTest.AsyncClosureAndCoroutineNegativeDiagnostics`（仅诊断，不执行 UB）及全部 22 项既有 `CoroutineExecutionTest` 全通过 |

## 基线

- 起始提交：`3102dcc9`。保留工作区原有改动 `.idea/workspace.xml` 与未跟踪文件 `STAGE3_PROMPT.md`。
- 主构建目录 `build/`：VS 2022 x64，`INK_BUILD_MODE=debug`，`INK_LLVM_TARGETS=Native`（X86）。辅助交叉验证目录 `build/arm-check/`：Ninja + MSVC Release，`INK_LLVM_TARGETS=X86;AArch64`。参考 Clang 位于 `build/reference-clang/clang.exe`（Clang 22.1.8）。`clang-format` 19.1.5 位于 VS 2022 LLVM 工具目录，调用时显式传入 `--clang-format`。
- 修改前基线：`run_all_tests` 1034/1034 通过；`check_docs.py`（441 规则、9127 链接/锚点、360 架构诊断码）、`check_frontend_dependencies.py`、`test_stage0_coverage.py`（29/29）、`format_sources.py --check` 均通过。
- 宿主机构建配置（`Debug`/`Release`）、Ink 构建模式（`INK_BUILD_MODE=debug`）与 Ink 产物优化级别（O0/O2）相互独立；所有 Stage 3 原生用例均分别以 Ink 产物 O0 与 O2 发射并执行。

## 本轮按步骤实现与复查要点

- **3.1 模块图、导入与可见性**：沿用 `planSourceInputs` -> `CompilerDriver` -> `SemaSession::registerSourceModule` -> `SemaDriver::compilePackage` 调用链。支持单文件根、目录根与 `mod.ink`、相对导入与多段包根（如 `std.core`）越界校验 `INK-S0107`、真实磁盘大小写与 NFC 检查 `INK-S0103`、叶目录冲突 `INK-S0105`、叶模块穿透 `INK-S0106`、未导入中间模块 `INK-S0109`、空中间目录 `from ns import leaf` 与通配拒绝 `INK-S0115`、私有访问 `INK-S0230`、含拥有者链与别名的公开签名泄露 `INK-S0231`、Core Prelude 10 项白名单与 `--no-core` 边界，以及 `--bootstrap-mode builtin|core` 与保留名冲突 `INK-D0001`/`INK-S0212`。正逆序输入产生一致 HIR 与诊断。
- **3.2 包级封口、符号与全局分配器**：`GlobalAllocatorValidator` 校验 `#[globalAllocator]` 挂载目标（`INK-S0321`）、`const` 非导入存储、包内及依赖唯一性（`INK-S0960`）、静态初始化资格（`INK-S0966`）及主定义 `alloc`/`free` 原始签名（`INK-S0961`）。仅定义包发射强符号 `__ink_heap_alloc`/`__ink_heap_free`，非定义包回退至默认归档实现；返回空指针时在隔离进程触发 OOM 陷阱。`FfiSymbolConflictChecker` 按目标修饰字节分组（Win32 `stdcall` 的 `@4`/`@8` 区分，同修饰冲突报 `INK-S0962`/`S0963`/`S0964`）并在 Sema 拦下运行库保留入口冲突 `INK-S0969`；Phase 5 目标预检覆盖静态方法栈字节溢出；`LocalNameAllocator` 在后端实现顺序无关的 `.local.N` 与 Mach-O `_` 前缀避让，显式与生成外部符号冲突在后端发射前报 `INK-G0005`。
- **3.3 继承、接口与多态**：`hierarchy_builder.cpp` 与 `NominalChecker` 完成基类/接口继承环（`INK-S0501`/`S0530`）、`final` 继承（`INK-S0502`）、多基类（`INK-S0503`）、值类型非接口基类（`INK-S0500`）、重接口/接口成员/覆盖/协变/默认参数/`noreturn`/非 `final` 按值 `self`/显式接口实现与默认方法歧义（`INK-S0510`–`S0542`）。`SemaDriver` Phase 5 将未启用成员反射的类、接口和实现接口的值类型接入真实 `RuntimeReflectPlan`（含未过滤 `DirectBaseType` 与按 `(hash64, key)` 排序的 `InterfaceIndex`）。后端实现虚表、`interface_index`、有效表查找、`dynCast`/`checkCast`/`is`（含空指针、不可达静态诊断 `INK-S0723`、恒真告警 `INK-S9004`、`checkCast` 陷阱、异址同型描述符匹配）、析构期间先将 `vptr` 从 `Derived` 回滚至 `Base` 再执行直接字段与基类析构，以及经 `*Base` / `*I` 多态 `delete` 时核对原址、过对齐具体类型尺寸/对齐与单次释放。
- **3.4 闭包与函数值**：`type_checker_lambda.cpp` 实现预期类型下推、部分标注、`orelse`、重载参数共识与冲突拒绝 `INK-S0753`（不做试探）、IIFE 推导、多返回统一与捕获约束（`INK-S0750`/`S0225`/`S0732`）。后端区分双槽 `func` 与单槽 `func_ptr`，支持零捕获/内联/堆环境与逆序捕获析构、单槽入口去重与静态重定位同址、C ABI 转发桩不复制函数体、`f(replace(f))` 中双槽调新入口而单槽调旧入口且各发一次 `INK-S9021`、空 `func_ptr -> func` 立即陷阱与空 `func_ptr(tick())` 先执行副作用再陷阱。旧 Stage 1 负例 `CodeGenBackendTest.RejectsUnsupportedDispatchAndStringSwitchBeforeEmission` 同步更新为核验双槽分派与字符串 `switch` 正常发射，同时保留目标失配时的 `INK-G0001` 发射前拒绝校验。
- **3.5 非泛型扩展与分层重载**：`extend_validator.cpp`、`DeclExpander`、`TypeResolver` 与 `SourceModuleProvider` 完成目标与成员限制（`INK-S0570`/`S0571`/`S0574`/`S0518`/`S0564`）及与主定义/基类/采纳默认/指针内建/同模块等价扩展的冲突检测（`INK-S0575`）；`SourceModuleProvider::ownedPublicExtensions()` 按扩展内成员可见性公开导出。`OverloadResolver::resolveLayeredCall` 落实 `call-overload-viable`：主层优先，仅在无可行候选时由派生到基类逐层尝试扩展，首个可行层即止且歧义 `INK-S0731` 不回退；`SemaWarnDeprecatedUse` 放入候选效果作用域实现落选私有告警隔离；跨类型/扩展查找显式向 `QueryEngine` 登记 `ExtendValidate` 读依赖，验证增量失效沿调用方传播。
- **3.6 初始化调度、启动对象与退出清理**：`InitHookScheduler` 补齐重复计划去重与冲突拒绝（`INK-G0005`），通过 `a -> z`（无钩子）与 `b` 的拓扑验证（先 `a` 后 `b`，加入 `z -> b` 后先 `b` 后 `a`）、合法导入环 vs 同组钩子环 `INK-S0965`、乱序输入确定性、静态退出 `Allocator` 先登记后析构以及 400 个单模块优先级组。`AotProgramInitSynthesizer` 由独立给定的 `ProgramStartupPlan` 发射单独启动对象，核对内部链接入口 `__ink_run_all_init_hooks`（含 `.local.1` 避让）、`llvm.global_ctors`（优先级 65535）、`llvm.used` 与 `StaticExits` 的 `__ink_register_global_dtor` 调用。路线图 `demo/mod.ink` + `demo/watch.ink` 搭配隔离 C 宿主 `host_startup_driver.c`（入口仅记录 `3` 并退出）在 O0 与 O2 实测：
  - **带启动对象**：严格为 **`[1, 2, 5, 3, 4]`**；
  - **仅移除启动对象**：严格为 **`[3]`**；
  - 静态初始化全局退出用例（`StaticExits` + `string` + 自定义分配器）：带启动对象为 **`[11, 3, 44]`**，仅移除启动对象为 **`[3]`**。
- **跨 3.3/3.4 协程集成**：接入 `ClosureEnv` 帧输入复制与 `ParamCleanupScope` 析构标志、`move(c)()` 拥有转移、`move(f)(await ...)` 接收者帧预留（同步扩展 `coroutine_verify.cpp`）、`HirMakeClosureExpr` 部分捕获取消清理及 `take_invoker_fn` 交接后释放堆壳（零泄漏）。在 O0 与 O2 原生验证类虚/接口/默认接口/函数指针/双槽 `func` 协程调用、`send(move(file), await getPort())` 与 `#[nonmovable]` 参数保址/交接次数/跨段选址/匿名守卫/部分构造/临时数组在立即完成、挂起恢复与挂起取消三态下的精确析构序列。语义反例（`INK-S0751`、左值异步闭包拷贝 `INK-S0819`、移动 `#[nonmovable]` `INK-S0810`）仅核对诊断。

## 验收结果与覆盖追踪

| 配置 / 检查项 | 实测结果 | 证据路径 |
| --- | --- | --- |
| Release 全量 `run_all_tests` | 1077 声明、1077 注册、1077 通过、0 失败、0 跳过（2 项配置条件排除） | `build/stage0-Release.xml` |
| Debug 全量 `run_all_tests` | 1077 声明、1077 注册、1077 通过、0 失败、0 跳过（2 项配置条件排除） | `build/stage0-Debug.xml` |
| Stage 0–3 覆盖追踪 | Stage 0: 35 诊断；Stage 1: 138 诊断/74 用例；Stage 2: 109 诊断/288 用例；Stage 3: 69 诊断/43 用例（43/43 预期层已验，0 降级、0 排除）；Stage 1–3 共 254 个字面发射诊断码全有归属 | [stage3_diagnostic_checks.json](cmake/stage3_diagnostic_checks.json)、[check_stage0_coverage.py](cmake/check_stage0_coverage.py) |
| 覆盖检查自测与临时副本负例 | `test_stage0_coverage.py` 30/30 通过；基于真实 `stage0-Release.xml` 与 `ctest --show-only=json-v1` 临时副本分别制造错误预期诊断、漏注册、漏执行和跳过，四项均被拒绝，恢复后通过 | [test_stage0_coverage.py](cmake/test_stage0_coverage.py) |
| 格式、文档与依赖边界 | `clang-format` 19.1.5 检查 460 个自有源文件通过；`check_docs.py` 通过；`check_frontend_dependencies.py` 通过；`git diff --check` 通过；独立公共头编译含新增 `codegen/aot_program_init_synthesizer.h` | [format_sources.py](cmake/format_sources.py)、[check_docs.py](cmake/check_docs.py)、[check_frontend_dependencies.py](cmake/check_frontend_dependencies.py) |
| 主构建参考 Clang 22.1.8 ABI 对照（Debug & Release） | 7 个 x86 目标 156 组实际发射 IR + O0/O2 对象匹配；4 个 ARM64 目标 68 组分类器匹配（合计 224 组） | [check_stage2_clang_abi.py](cmake/check_stage2_clang_abi.py) |
| 独立双后端 `build/arm-check`（`X86;AArch64`） | `--require-emission` 全 11 目标 224 组签名全部来自实际发射 IR 与 O0/O2 对象（零分类器降级）；交叉与 Stage 3 专项 80/80 通过 | `build/arm-check/src/testcase/ink_codegen_tests.exe` |

- 按 3.1–3.6 分布，43 项 Stage 3 追踪用例分别为 9、9、9、8、4、4 项；按检验层分布为 `component` 1 项、`source` 4 项、`diagnostic` 19 项、`object` 2 项、`native` 17 项（其中 17 项原生用例均含 `without_host: "object"` 回退层并在 Windows x64 上实际通过 O0 与 O2 隔离进程执行）。

## 适用范围、未验证项与后续边界

| 适用范围 | 本阶段已验证 | 未验证项与原因 / 正式复验阶段 |
| --- | --- | --- |
| 单包（多模块） | 真实磁盘多模块工程、`CompilerDriver` 路径与自举模式规划、全套 Sema/HIR/IR/对象发射与 Windows x64 O0/O2 宿主执行 | 正式标准库完整源码自举与全量 Prelude 接入按路线图 4.7 / 5.4 复验 |
| 跨包 | `#[globalAllocator]` 跨依赖唯一性与非定义包回退的测试 `ModuleInterface` 桩验证 | 真实 `.inkmeta` 发布、跨包加载与程序级清单核验（`ProgramLinkVerifier`）按路线图 6.1–6.3 复验 |
| 原生集成 | 宿主链接器直连多模块对象、独立启动对象、最小运行库桩与隔离 C 宿主（含 O0/O2、`[1, 2, 5, 3, 4]` / `[3]`、多态删除、闭包、协程与陷阱）；7 个 x86 目标及双后端 4 个 ARM64 目标的 IR 与 O0/O2 对象发射对照 | 正式 `inkc`/`ink-link`、正式目标 C 运行库与执行器按 6.5–6.7 复验；Windows x64 以外平台（Linux/macOS/Win32/ARM64）的真实目标环境链接与执行因缺少对应运行环境未运行，不计为通过 |
| 追加装载 | 保持启动计划与符号边界兼容 | 进程级受控追加装载与多批启动/退出清理按路线图 8.6–8.8 复验 |

- 路线图[待决设计与后续验收](docs/architecture/implementation-roadmap.md#待决设计与后续验收)中的 `[OPEN]` 项（[独占拥有指针](docs/todo.md#独占拥有指针)与 [`reflect-dynamic-type`](docs/semantic/10-reflection.md#reflect-dynamic-type)）均保持原状，未修改任何语言或架构规范文档。
- 完整泛型、完整成员反射、正式标准库自举与正式协程执行器均保留接口边界并延后至阶段 4–6；当前阶段所需的最小内建与协程声明绑定仅置于测试目标中。

## 复验命令

主构建目录（VS 2022 x64，将 `Release` 替换为 `Debug` 可复验另一配置）：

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
    cmake --build build --config $config --parallel 6
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    ctest --test-dir build -C $config -N
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    cmake --build build --config $config --target run_all_tests --parallel 6
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
python -B cmake/check_stage2_clang_abi.py --codegen-tests build/src/testcase/Release/ink_codegen_tests.exe --clang build/reference-clang/clang.exe
python -B cmake/check_stage2_clang_abi.py --codegen-tests build/src/testcase/Debug/ink_codegen_tests.exe --clang build/reference-clang/clang.exe
git diff --check
git status --short
```

独立 `X86;AArch64` 双后端严格对照（在 VS 2022 x64 开发者环境下运行）：

```powershell
cmd /c "call ""C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"" && cmake --build build/arm-check --target ink_codegen_tests ink_sema_tests --parallel 8 && python -B cmake/check_stage2_clang_abi.py --codegen-tests build/arm-check/src/testcase/ink_codegen_tests.exe --clang build/reference-clang/clang.exe --require-emission && build\arm-check\src\testcase\ink_codegen_tests.exe --gtest_filter=AggregateAbiTest.*:AggregateGlobalTest.*:CodeGenBackendTest.*:CoroutineExecutionTest.DispatchAndExecutorUseTargetUnsignedByteAbi:Stage3AllocatorSymbolTest.*:Stage3PolymorphismTest.*:Stage3ClosureFuncTest.*:Stage3ExtendOverloadTest.*:Stage3StartupObjectTest.*:Stage3CoroutinePolyClosureTest.*"
```
