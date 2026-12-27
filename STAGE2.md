# Stage 2 实施与验收记录

本轮在 949 项基线上新增 46 项回归。Debug、Release 各注册并执行 995 项，均为 0 失败、0 跳过。独立 X86 与 AArch64 构建实际发射 11 个目标的 IR 和 O0、O2 对象，184 组签名通过参考 Clang 对照。目标机运行限 Windows x64。

起点为 `e3ec8258`。范围以[实施路线图](docs/architecture/implementation-roadmap.md#阶段-2-值类型与生命周期)为准。表中起点和补充工作按源码调用链记录，分轮结果见下。各条只记录实现与证据，规则正文以链接目标为准。逐项归属见[规则和诊断追踪清单](cmake/stage2_diagnostic_checks.json)。

| 步骤与依据 | 起点与待完成工作 | 验收入口和状态 |
| --- | --- | --- |
| 2.1 [属性](docs/architecture/sema/expand.md#arch-sema-attr-pipeline)、[成员登记](docs/architecture/sema/resolve.md#arch-sema-member-registration) | 已有内建属性表和模块声明登记。缺少成员作用域、冲突区分和常量读取，types 有反向实现依赖 | MemberRegistrationTest 已通过，依赖脚本已通过，Release 23 已通过全量 CTest |
| 2.1 [类型与名义检查](docs/architecture/sema/types.md#arch-sema-type-resolve) | 已有透明别名查询和 slice。补 array、tuple、字段、变体定型和标志传播 | NominalTypeTest 已通过，含枚举前向依赖、溢出及构造规则 |
| 2.1 [布局与 FFI](docs/architecture/sema/types.md#arch-sema-layout-ffi) | 标量路径已有，补名义布局、字段偏移和递归指针资格 | ValueLayoutTest 覆盖 11 条追踪项，含隐式枚举长链 |
| 2.1 [类型键](docs/architecture/sema/types.md#arch-sema-type-key) | 已有类型节点，补聚合常量键、非法宿主和重定位遍历 | TypeKeyTest、SemaManglingTest 首轮 25 项通过，截至 Release 23 全量复验通过 |
| 2.2 [物化](docs/architecture/sema/comptime.md#arch-sema-materialize)、[全局初始化](docs/architecture/sema/query.md#arch-sema-global-init) | 已有标量折叠、静态值缓存和动态初始化体。缺资格传播、求值环区分、聚合与静态来源检查 | ValueMaterializerTest 和 ValueInitializationTest 已通过，含静态字段、常量视图、预制值与增量失效 |
| 2.3 [重载](docs/architecture/sema/check.md#arch-sema-overload)、[流分析](docs/architecture/sema/flow.md#arch-sema-flow) | 已有自由函数候选和结构化流分析，需接通方法、协议、构造、借用、部分移动及清理 | 构造及委托、循环、移动返回、候选、固定投影、部分移动、defer 与取消边已测试。已复验 20 项选择树、40 项独立条件和转存别名，补测调用链、间接实参、保存地址重建、条件所有者与分支恢复 |
| 2.4 [检查与脱糖](docs/architecture/sema/check.md#arch-sema-desugar)、[HIR](docs/architecture/hir/nodes.md#arch-hir-exprs) | 已有标量表达式与部分构造记录。需逐一接通成员、下标、序列、转换、分支、堆与消费者 | Entry 三轮、重复序列、分支、判空、解构赋值与逆序清理通过源码测试 |
| 2.5 [ABI](docs/architecture/codegen/abi.md)、[发射](docs/architecture/codegen/emit.md) | 已有标量宿主测试及辅助引用追踪。补聚合、清理、跨目标、运行库入口与宿主对照 | Guard (5 → 66)、重复序列、COFF、i386、归档与宿主双向执行已跑，Clang 22.1.8 对照结果见下 |
| 1–2、2–3 [协程](docs/architecture/implementation-roadmap.md#协程的分阶段验收) | 前端语法和部分 HIR 已有，后端拒绝协程。需声明绑定、定型、跨段存储、恢复与取消 | C11 驱动、独立 HIR 帧及前端定型已跑，最小预绑定源码到原生执行及跨挂起清理已跑，另覆盖非平凡载荷、跨段保址、延迟取消与子结果竞态 |

## 基线

- 工作区起初干净。现有 `build` 为 VS 2022 x64，LLVM Native (X86)，Ink 构建模式 debug。配置 Release 与 Ink 构建模式相互独立。
- `python cmake/check_docs.py` 通过，441 条规则，9127 个链接及锚点，360 个架构诊断码。
- 修改前已有的 Release 产物共注册 747 项，首次并行 CTest 744 通过、3 失败。文件链接相关测试在沙箱外原样复跑 3 项通过。首次沙箱构建卡在 MSBuild 工作进程通信，沙箱外重建已包含并行编辑，不能计作干净基线构建。
- 验收按实际构建与 JUnit 本轮记录统计。跨包发布、正式运行库、完整泛型与解释器另按路线图后续阶段复验。

## 分轮验收记录

| 轮次 | 实际结果 | 修复和复验 |
| --- | --- | --- |
| Release 15 | 全量构建成功，CTest 871 项，863 通过，8 失败 | 修正两处保留字、待重建槽测试的推导类型、判空链返回槽断言、成员析构可达性、协程合成声明和常量索引的依赖方向 |
| Release 16 | 880 项，878 通过，2 失败 | 源码协程需要在可达性工作表中登记绑定的析构器实例，显式赋值检查需要更新目标文件 |
| Release 17 | 884 项，883 通过，1 失败，覆盖检查另报漏注册和两个缺少断言的旧诊断 | 前两项已通过。任务的 IR 应检查 poll 和取消边，生成器单独检查 resume。更新声明错误的旧用例 |
| Debug 20 | 890 项，886 通过，4 失败 | 全部为报告 S0828 时访问冲突。LLDB 指向 FlowAnalyzer 析构，发现同一轮构建中公共头变化，restoration.obj 早于其余流分析对象，用同一版本的公共头重编后四项均通过 |
| Debug 21 | 902 项，899 通过，3 失败 | 修正 await 关键字位置、用例中的保留字和独立 HIR 的实例键 |
| Release 22 | 914 项，911 通过，3 失败 | 解构写回和丢弃表达式的实现晚于该轮编译，下一轮重验 |
| Release 23 | 917 项全部通过 | 81 个 Stage 2 诊断、135 项追踪测试及 Stage 1–2 合计 203 个字面诊断发射点对应的诊断码通过检查 |
| Release 24 | 测试夹具编译失败，未启动全量 CTest | 绑定函数指针改用无捕获 lambda，消除 C2440 |
| Release 25 | 926 项，923 通过，3 失败 | 区分预绑定的两个构造器声明顺序，将协程实例创建放到 types 公开接口，消除跨层私有头引用 |
| Release 26 | 929 项，928 通过，1 失败 | 两个异步迭代执行用例通过，HIR 测试改为定位 await 所在初始化，不依赖其在循环重置语句之前 |
| Debug 27 | 编译失败，未启动 CTest | 冻结前的 deque 不满足连续存储要求，校验函数按实际可索引容器处理 |
| Debug 28 | 936 项，935 通过，1 失败 | 运行库驱动 C 文件在目标编译后更新，链接缺少 ink_live_bytes，需重编该目标 |
| Release 29 | 完整构建，注册并实际执行 940 项，全部通过 | 85 个 Stage 2 诊断、159 项追踪测试与 207 个 Stage 1–2 字面诊断码已核对，包括两个挂起点、switch 和 for 头部的退出清理 |
| Debug 30 | 945 项全部通过 | 复验 C11 运行库驱动、局部只读快照、就地构造及退出边析构读。将函数体读取和依赖记录移入 SemaSession 后复验模块边界 |
| Release 31 | 946 项，845 通过，101 失败 | 新增预检将 memcmp 误当作未支持调用。IR 层 libc 契约改用 LLVM TargetLibraryInfo 核对 |
| Release 32 | 后端专项 41 项，40 通过，1 失败 | Darwin 零填充缺少机器符号记录，补 FastISel 直接生成的已修饰 MCSymbol |
| Release 33 | 默认构建完成，947 项全部通过 | Stage 0 至 Stage 2 全量核对。Darwin O0 的 _memset 和 O2 的 ___bzero 均与实际重定位一致。重复字段 UI 子进程先拒绝错误位置，恢复正确位置后通过并输出上次声明位置 |
| Debug 34 | 默认构建完成，947 项全部通过 | 复验最终辅助库校验和 201 项追踪，覆盖 93 个 Stage 2 诊断与 56 条规则。Clang 173 项通过 |
| Release 35 | 947 项全部通过 | 将各新增用例与跟踪清单逐项求差，补齐 35 个已运行用例的归属。201 个追踪项、93 个 Stage 2 诊断通过 |
| Debug 36 | 949 项全部通过 | 生产语义路径增加借用记录采样及延迟初始化相关性用例。追踪项 203 个，93 个 Stage 2 诊断通过。参考 Clang 173 组通过 |
| Release 37 | 949 项全部通过，0 失败，0 跳过 | 源码声明、注册、运行结果一致，203 项追踪、93 个 Stage 2 诊断和 207 个跨阶段发射诊断码全部通过。参考 Clang 173 组通过 |
| Release 38 | 991 项全部通过 | 首轮补充 42 项测试。复核后追加条件恢复、条件所有者、取消竞态与挂起清理的诊断 |
| Release 39 | 默认构建通过，995 项全部通过 | 249 项追踪、64 条规则、102 个 Stage 2 诊断，Stage 1–2 合计 215 个发射诊断码均有实际断言 |
| Debug 40 | 默认构建通过，995 项全部通过 | 与 Release 相同的声明、注册、执行与诊断清单。两个本机构建另各对照 120 组实际发射和 64 组分类器签名 |
| 独立双后端 | 后端专项 52 项全部通过 | 另以 `--require-emission` 逐项核对参考 IR 和目标对象，184 项签名全部来自实际发射，未使用分类器替代 |

- Release 17 实际 JUnit 记录中的 NominalTypeTest.ManualMoveRequiresPlacementReconstruction 通过。对副本分别加入错误诊断、去掉注册、去掉执行记录及标记跳过，覆盖检查逐一拒绝，恢复后通过。覆盖脚本最初有 24 个 Python 测试。补充重复测试名与重复字段探针后共 25 项。
- LLVM 22.1.8 官方 Windows 发行包核验 SHA-256 后在 build/reference-clang 单独提取工具。Debug 21 和 Release 22 共对照 11 个目标的 129 组签名。其中 7 个 x86 目标的 85 组有目标机 IR 支持，4 个 ARM64 目标的 44 组仅核对分类器。Release 25、26 与 Debug 28 加入 alignstack、无符号字节和过对齐字段后，7 个 x86 目标 113 项发射、4 个 ARM64 目标 60 项分类对照通过。Windows x64 宿主运行双向 C、Ink 和 vectorcall，其他系统未在目标环境运行。
- 协程执行已覆盖最小预绑定声明经 Sema 到宿主、直接和间接等待、引用结果读写、异步生成器、循环重入、短路、未启动丢弃、两次挂起后就绪、延迟取消、交接前资源与部分构造的清理。C11 桩仅接入测试。

## 本轮按设计复查及修复

- **2.1、2.2**　[类型键](docs/architecture/sema/types.md#arch-sema-type-key)与[常量物化](docs/architecture/sema/comptime.md#arch-sema-materialize)共用声明判别值。拒绝未声明的枚举值、长度不符的重复数组、落在填充或未对齐存储中的静态借用。全局及静态字段初始化执行与局部一致的按值接收检查。枚举常量先核对语义标签，再按物理表示发射，覆盖隐式 i64 判别值 -7 和 255 分别用 i8 和 u8 存储。
- **2.3**　[借用与恢复](docs/architecture/sema/flow.md#arch-sema-flow-lifetimes)按检查点保留可达的来源、移出、定位与清理关系，处理多个空槽、延迟绑定、条件交叉重建、逆序 defer、移动赋值及回边。原先把 `const p = if (b) &x else &y` 当成完全未知的定位。保留原例，按 else 路径确定 x 仍空，要求一次 INK-S0828 并拒绝交付 HIR。另加可重绑 var 和未知参数正例，不从猜测的别名推出硬错误。
- **构造与析构**　[构造检查](docs/architecture/sema/flow.md#arch-sema-construction)处理候选私有试探、委托目标、首次绑定引用字段及合成拷贝。将析构体的直接调用、引用转发、条件表达式、嵌套所有者和 defer 读取投影回具体构造实参。保存地址重建更新新所有者，旧借用保持失效。对未知函数指针按 [escape-ub-contract](docs/semantic/03-memory-and-ownership.md#escape-ub-contract) 检查实参实际访问，不推定未知函数体会解引用。
- **2.4**　[转换](docs/semantic/02-types-and-conversions.md#conv-cast)优先采用内建规则，同型聚合左值执行拷贝，目标侧 `__cast_from__` 保留未定型实参参与决议。补指针成员运算、常量回绕及浮点零除告警。按[内置比较](docs/semantic/05-expressions-and-flow.md#op-builtin-eq-string)保留左地点至右侧求值完毕，比较嵌套数组和切片时短路，等待右侧期间可替换字符串。
- **2.5**　[聚合 ABI](docs/architecture/codegen/abi.md#ink-聚合物理分类)与生成器取项共用物理参数映射。32 字节对齐的载荷暴露了 `IndirectCallerCopyPtr` 漏项。使用 poll 实际初始化的对齐输出槽交接，避免二次构造和额外析构。对象检查对照目标架构、文件格式、已定义的 ABI 导出集合、外部调用重定位和平台符号修饰。
- **协程**　[挂起分析](docs/architecture/sema/flow.md#arch-sema-suspend)沿求值顺序建边，反向求活值、标志，前向保留地址到寿命结束。覆盖整槽覆盖、部分构造、循环 continue/break、子任务持有和已移出但将按原址重建的局部。将重建放在 await 或 yield 后，取消或销毁时在 `defer` 内的 `*p` 报 INK-S0824 及两个关联位置，提前重建则通过。
- **协程执行**　[测试驱动](docs/architecture/runtime/README.md#协程发射的测试驱动)检查取出、未取出、耗尽和循环退出。非平凡 optional 的正常轨迹为 129129。载荷已取出后挂起，立即、两次 Pending 后就绪及延迟取消合计 712712012。生产者构造载荷时挂起，同组三种模式合计 712712002。取消与子任务交付竞态另检查任务组确认前不析构、确认后销毁一次且先于 defer、不重复 poll 和不写父输出。

## 专项复验索引

- 结构体生命周期见 CodeGenHostExecutionTest 的 Guard 源码和 host_drop_driver.c。两个输入分别验证 5 返回 66、12 返回 143，移动后的投影另检查报错和拒绝交付。
- 下标写入见 index_write_test.cpp 的 Entry 三轮、候选私有副作用、失败和读依赖断言。重复序列见 repeat_execution_test.cpp 和 host_repeat_driver.c，按值、借用与定长数组合计 19 条事件路径。
- 协程见 CoroutineBindingTest、CoroutineDriverTest 和 CoroutineExecutionTest。测试用已绑定声明的来源与独立 HIR 输入分开。C11 桩核验 owner、传入帧、调度表、轮次、输出哨兵、延迟取消及析构顺序。对协程体的源码测试从实际 Sema 结果发射对象。
- 交叉 ABI 对照见下方命令。仅启用 X86 的产物对 ARM64 指定严格发射时按预期失败。对 ARM64 Windows 临时参考对象故意将外部目标换为 wrong_host_probe，检查器因缺少 host_probe 重定位拒绝该对象。还原后重新运行严格对照。

## 验收边界和复验方式

| 证据范围 | 已验证 | 尚未验证 |
| --- | --- | --- |
| 单包 | 依据真实源和最小预绑定声明生成 HIR，再发射 LLVM 及对象文件。单独的后端输入用于隔离组件 | 跨包、追加装载、正式 Sysroot 和执行器按路线图后续阶段复验 |
| Windows x64 | O0 和 O2 的 C 与 Ink 双向调用、vectorcall、默认分配器强符号覆盖、字符串、退出清理和协程 C11 桩 | 非 Windows 宿主和 Windows 32 位的目标环境执行 |
| x86 对照 | Win32 和 Win64 各 20 组，i686 和 x86_64 的 Linux GNU、musl 以及 x86_64 Darwin 各 16 组，共 120 组。另有 i386 对齐与 COFF 数据、函数重定位、Darwin 零填充专项 | Windows x64 以外的链接与执行需对应平台环境 |
| ARM64 对照 | Windows、Linux GNU、Linux musl、Darwin 各 16 组，合计 64 组。独立 LLVM 构建实际发射 IR 和 COFF、ELF、Mach-O 对象 | 未在 ARM64 系统执行，需对应的链接器、运行库和运行环境 |
| 生命周期 | 40 项独立条件、20 路选择树、循环回边、转存别名、析构与延迟恢复。两组独立检查各 20 项，每项 2 条备选。选择树通过两次别名转存后在最终访问点为 40 条。另测两个恢复义务的互补分支及清理 | 未知来源与动态下标保留不确定性，按静态检查契约处理 |
| 协程 | 预绑定任务与生成器、非平凡 optional、保址与活跃性、延迟取消和清理竞态均已核验 | 3.3、3.4 分别补虚调用与闭包，正式执行器及任务组按路线图后续阶段复验 |

当前阶段的最小绑定只放在测试夹具中。单独运行未加载 std.core 的 inkc 时，`move(x)` 会按未声明名字报 INK-S0201。Guard 以路线图规定的 SourceCodegenFixture 路径执行。4.7 接入完整 Prelude 后，应改用正式入口复验同一源码。第三方依赖和语言规范未修改。工作区中 IDE 自动更新的 .idea/workspace.xml 未回滚。

## 复验命令

以下使用已有的 Visual Studio x64 构建目录。PowerShell 的 CL=/MP6 与 CTEST_PARALLEL_LEVEL=6 只设置在本轮构建进程内。将 Release 改为 Debug 可复验另一配置。参考 Clang 位于本机构建目录，未安装到系统。

```powershell
$format = (Get-Item 'C:/Program Files/Microsoft Visual Studio/*/*/VC/Tools/Llvm/x64/bin/clang-format.exe').FullName
$env:CL = '/MP6'
$env:CTEST_PARALLEL_LEVEL = '6'
python cmake/format_sources.py --clang-format $format
python cmake/format_sources.py --clang-format $format --check
python cmake/check_docs.py
python -B cmake/check_frontend_dependencies.py
python -B cmake/test_stage0_coverage.py
cmake --build build --config Release --parallel 6
ctest --test-dir build -C Release -N
cmake --build build --config Release --target run_all_tests --parallel 6
python -B cmake/check_stage2_clang_abi.py --codegen-tests build/src/testcase/Release/ink_codegen_tests.exe --clang build/reference-clang/clang.exe
git diff --check
```

独立验证在 VS 2022 x64 开发环境运行。以下 `/Od` 用于编译宿主侧 LLVM 及测试工具。Ink 产物仍分别以 O0、O2 发射，参考 Clang 采用 freestanding C11。主构建目录保留原有 Native 配置。

```powershell
cmake -S . -B build/arm-check -G Ninja "-DINK_LLVM_TARGETS=X86;AArch64" -DCMAKE_BUILD_TYPE=Release "-DCMAKE_CXX_FLAGS_RELEASE=/Od /DNDEBUG /bigobj" "-DCMAKE_C_FLAGS_RELEASE=/Od /DNDEBUG" "-DINK_REFERENCE_CLANG=D:/github/ink/build/reference-clang/clang.exe"
cmake --build build/arm-check --target ink_codegen_tests ink_sema_tests --parallel 23
python -B cmake/check_stage2_clang_abi.py --codegen-tests build/arm-check/src/testcase/ink_codegen_tests.exe --clang build/reference-clang/clang.exe --require-emission
build/arm-check/src/testcase/ink_codegen_tests.exe '--gtest_filter=AggregateAbiTest.*:AggregateGlobalTest.*:CodeGenBackendTest.*:CoroutineExecutionTest.DispatchAndExecutorUseTargetUnsignedByteAbi'
```

- 与起点的 747 项比较，注册总数净增 248。字符串槽的旧负例改为检验更新和最终清理的 IR，保留穷尽 switch 的不可达断言。两个不适用于本配置的既有测试分别依赖 POSIX 环境和关闭断言，在注册前排除，未计为通过。Stage 2 的追踪清单没有排除项。
- 2.1 至 2.5 对应追踪测试数为 27、25、80、35、82。249 项含改写的字符串槽回归。部分诊断在不同阶段均须核对，诊断数不能跨阶段相加。用本次实际的 JUnit 用例副本分别制造错误诊断、漏注册、漏执行和跳过执行，四种均被拒绝，恢复后通过。
- 使用 clang-format 19.1.5 检查 434 个源文件。另核对 32 个新增或改动公共头的独立编译单元，55 个自有 C++ 目标在 Debug 和 Release 的编译参数均有 /EHs-c-。参考 Clang 为 22.1.8。完整输出可以从本机构建目录的 stage0-Release.xml、stage0-Debug.xml、s2-cross.log 和 stage2-audit/ 下的分项日志复核。

路线图[待决设计与后续验收](docs/architecture/implementation-roadmap.md#待决设计与后续验收)中的独占拥有指针与动态反射没有用于定义本阶段语义。后续验证还需用完整解释器复验值物化、联合体和重复序列，按 3.3、3.4 补虚调用和闭包环境，按 4.7 补标准库范围及普通迭代展开。
