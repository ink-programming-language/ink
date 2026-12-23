# Ink 编译器与工具链分步实施路线图

### arch-roadmap

**实施顺序、前置依赖与阶段验收** `[PARTIAL]`

从[当前实现](../../README.md)出发，各阶段的集成里程碑给出可执行的验收路径。阶段号表示建议的开发顺序，与 [Sema 的编译阶段](sema/driver.md#arch-sema-driver)和[工具链优先级](toolchain/README.md#arch-toolchain-roadmap)分开使用。

| 阶段 | 集成里程碑与验收问题 |
| --- | --- |
| [0 基础与前端](#阶段-0-基础与前端) | 旧接口的使用方是否已迁移，源码能否经过[词法、条件裁剪和解析](#前端联调)得到预期的 AST？ |
| [1 标量与测试基座](#阶段-1-标量与测试基座) | 能否从源码定位诊断，并在宿主上执行[两种来源的 HIR 生成的代码](#标量函数的宿主执行)？ |
| [2 值类型与生命周期](#阶段-2-值类型与生命周期) | 能否在核对布局后，实际观察[结构体的构造、移动与析构](#结构体的生命周期)？ |
| [3 多模块与多态](#阶段-3-多模块与多态) | 能否验证多态分派，并串联[跨模块调用、启动与退出](#跨模块调用与启动)？ |
| [4 泛型与编译期求值](#阶段-4-泛型与编译期求值) | 能否用基础库源码完成[泛型范围的编译期迭代](#泛型范围的编译期迭代)？ |
| [5 元编程与源码包检查](#阶段-5-元编程与源码包检查) | 基础库与消费包能否在[独立语义会话间](#源码包的跨会话检查)完成检查？ |
| [6 发布与原生集成](#阶段-6-发布与原生集成) | 能否先完成[最小包发布与消费](#最小包发布与消费)，再从空 Sysroot [逐批验收正式工具链](#正式工具链的分批验收)？ |
| [7 工作区与日常工具](#阶段-7-工作区与日常工具) | 在多包工程中[修改上游接口](#工作区的跨包修改)后，构建、检查、测试与编辑结果能否同步更新？ |
| [8 互操作与分发](#阶段-8-互操作与分发) | 能否在[第二个目标上安装并运行消费包](#跨目标交付)，并独立验收工具和追加装载？ |

每步先按所链接的设计选定正反例，随实现补齐组件与集成测试。源码位置按[编译器模块](README.md#目录与-c-模块一一映射)、[语义子模块](sema/README.md#子模块与源码目录映射)和[工具链目标](toolchain/README.md#目录库模块与可执行文件映射)定位。按[验证与覆盖追踪](#验证与覆盖追踪)保留每个里程碑的输入、输出和反例。进入下一阶段后仍运行先前用例。[设计文档同步](#设计文档同步范围)与[待决规则](#待决设计与后续验收)分别追踪。临时测试输入的结果不能替代真实入口的验收。

## 阶段 0 基础与前端

先按[项目说明中的构建与测试](../../README.md)配置测试目录，记录文档检查和 CTest 的初始失败项。逐批迁移，每批都要能构建。删除旧接口时同步迁移最后一批调用方。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 0.1 | 扩展[构建目标](../../CMakeLists.txt)、[测试注册](../../src/testcase/CMakeLists.txt)和[边界检查脚本](../../cmake/CheckFrontendDependencies.cmake)，按[前端边界](frontend/README.md#arch-frontend-boundary)接入 `ink::target` | 分别检查编译目标和纯接口目标，覆盖无实现目录的头文件库 |
| 0.2 | 补齐 [Core 数值支持](sema/session.md#arch-sema-core-items)、[请求配置](sema/session.md#arch-sema-config)、[名称池](frontend/README.md#arch-frontend-name-pool)、[取消支持](sema/query.md#arch-sema-query-cancellation)、[诊断与源码定位](sema/diagnostics.md#arch-sema-diagnostics)、[有效级别](toolchain/diagnostics.md#arch-core-diagnostic-severity)、[源长度的注册前检查](frontend/tokenizer.md#源长度的检查边界)和[结构化输出](toolchain/diagnostics.md#arch-toolchain-cli-common) | 在 `src/testcase/core` 验证[通用整数存储边界](../../src/testcase/core/integer_bits_test.cpp)（保留 257 位正例）、输入失败返回、请求隔离、并发读写、跨文件和无源码诊断 |
| 0.3 | 完成[目标适配](sema/session.md#arch-sema-target)，同步迁移[预处理目标配置](frontend/preprocessor.md#诊断与当前实现差异)、[预处理测试](../../src/testcase/preprocessor/preprocessor_test.cpp)和[目标测试](../../src/testcase/core/target_context_test.cpp)，清点 [Core 配置](../../src/include/ink/core/config/config.def)、[用户诊断](../../src/include/ink/core/diagnostic/diagnostic_user.def)与[内部诊断](../../src/include/ink/core/diagnostic/diagnostic_ice.def)中的 InkVM 残留 | 按下文[核对旧接口的使用方](#旧接口迁移核对)，清除旧接口后对照目标矩阵检查布局、调用约定、外部修饰与预处理环境 |
| 0.4 | 将[内存输入](frontend/tokenizer.md#源长度的检查边界)接入 0.2 的入口。按[词法差异](frontend/tokenizer.md#当前实现与目标规则的差异)迁移 [Tokenizer 词表](../../src/include/ink/frontend/tokenizer/token.def)，同步修改[预处理运算符与诊断用例](frontend/preprocessor.md#诊断与当前实现差异)、解析器、错误恢复和[现有词表断言](../../src/testcase/tokenizer/identifiers_symbols_test.cpp) | 在 `src/testcase/tokenizer` 跑[词法](../Ink-Lexical-Rules.md)、[预处理文法](../Ink-Preprocessor-Rules.bnf)与[主文法](../Ink-grammar-Rules.bnf)对照，复查数字、符号与位置。分别核对长度边界的注册次数和[内部错误](frontend/tokenizer.md#内部诊断)的隔离测试 |
| 0.5 | 处理 [Preprocessor 其余差异](frontend/preprocessor.md#诊断与当前实现差异)，将请求配置接入 [`FrontendContext`](frontend/README.md#arch-frontend-boundary) | 在 `src/testcase/preprocessor` 覆盖裁剪、环境摘要、位置传递与并发请求 |
| 0.6 | 按 [AST 差异表](frontend/parser.md#arch-frontend-ast-gaps)迁移 [Parser](frontend/parser.md#arch-frontend-parser)、转储与错误恢复，补齐[游标回放](frontend/parser.md#arch-frontend-cursor)和[声明起源](frontend/parser.md#arch-frontend-decl-origin) | 在 `src/testcase/parser` 对照直读与回放的[前瞻消歧](frontend/parser.md#相邻性检查与非-ll1-前瞻消歧)。对[主文法](../Ink-grammar-Rules.bnf)的 `TopLevelFuncDecl` 使用完整 `TemplateHeader`，只交换装饰器与属性的位置做正反例 |
| 0.7 | 准备[语言项自举](sema/session.md#arch-sema-core-items)所需的 [`std.builtin` 源码](../../src/std/builtin.ink)，补齐[切片](../std/builtin.md#切片)、[字符串](../std/string.md#字节视图)、[可选值](../std/optional.md#可选值)及[反射内建方法源码](sema/session.md#arch-sema-builtin-methods)与元编程声明 | 扩展[解析与转储测试](../../src/testcase/parser/builtin_test.cpp)，检查方法体正反例，连同 [optional 用例](../../src/testcase/std/optional.ink)一起回归 |

### 前端联调

0.7 将同一文件经分词、[条件裁剪](../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)和解析，选取两个已支持的目标，让不同分支各保留一个名称不同的函数。核对 AST 只含所选声明，位置指向原文件。再在其中一个分支引入可正常分词的函数签名语法错误，切换目标，检查只有选中该分支时才产生解析诊断。

**通过条件**　现有和新增的 Core、Target 与前端测试通过，文法和依赖边界检查通过，初始失败项均已复验。

### 旧接口迁移核对

0.3 删除定义前，按目标枚举、配置键、环境变量、诊断枚举及编号反查使用方，核对[诊断域](../../src/include/ink/core/diagnostic/diagnostic.h)。本次迁移停用旧 VM 诊断，保留原域值 `0x04` 空位，不用它给替换用例分配新编号。迁移[诊断注册测试](../../src/testcase/core/diagnostic/diagnostic_test.cpp)时，同批替换下列夹具，区分停用编号与[漏测项](#诊断与语言覆盖)。

- [配置测试](../../src/testcase/core/config/config_manager_test.cpp)继续覆盖类型断言、非法默认值、环境覆盖与数值边界。
- [格式化测试](../../src/testcase/core/diagnostic/diagnostic_formatter_test.cpp)同步更新诊断种类、编号与消息，保留有源码和无源码场景。
- [宏测试](../../src/testcase/core/support/core_define_test.cpp)保留 `REPORT_IF`、`REPORT_ICE_IF` 的条件求值、参数副作用及终止检查。

## 阶段 1 标量与测试基座

先用标量、指针与引用、自由函数、局部绑定和基本控制流做组件联调。阶段 1–3 只在测试目标中提供缺少的内建身份与运行库桩。把源码用例交给[阶段 5](#源码包的跨会话检查)复验，依赖正式发行物的结果按[阶段 6](#正式工具链的分批验收)核对。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 1.1 | 建立 [HIR 类型与布局](hir/types.md#arch-hir-types)、[容器](hir/nodes.md#arch-hir-containers)、[起源](hir/nodes.md#arch-hir-origin)和[构造器](hir/builder.md#arch-hir-builder)，先覆盖本阶段的[语句](hir/nodes.md#arch-hir-stmts)和[表达式](hir/nodes.md#arch-hir-exprs) | 检查驻留、分配、构建与冻结，生成供后端独立测试的函数体 |
| 1.2 | 按[语义模块依赖](sema/README.md#子模块内部依赖-dag)建立[会话](sema/session.md#arch-sema-session)、[查询引擎](sema/query.md#arch-sema-query)、[诊断](sema/diagnostics.md#arch-sema-diagnostics)、[告警策略](sema/diagnostics.md#arch-sema-lint-policy)和[驱动](sema/driver.md#arch-sema-driver)骨架 | 组件测试覆盖查询环、失败传播、取消和重复查询 |
| 1.3 | 接入基本[名称解析](sema/resolve.md#arch-sema-name-resolve)、[类型解析](sema/types.md#arch-sema-type-resolve)。准备含 `string` 的测试用[内建身份](sema/session.md#arch-sema-core-items)，先实现[位置和命名实参绑定](sema/check.md#arch-sema-overload)与字面量求值，完成[内建属性绑定与解码](sema/expand.md#arch-sema-attr-pipeline)，再联调[表达式与调用](sema/check.md#arch-sema-typecheck)、[流分析](sema/flow.md#arch-sema-flow)与[可达性](sema/emission.md#arch-sema-emission) | 覆盖 `#[abi("C")]`、`#[linkExport("f")]`、错误的实参名与类型、签名前后校验、外部调用与导出、[告警抑制](sema/diagnostics.md#arch-sema-lint-allow)、数值与[发散检查](sema/flow.md#arch-sema-divergence)，对照阶段 0 测试预留语法。按 [`conv-implicit-literal`](../semantic/02-types-and-conversions.md#conv-implicit-literal) 比较 `(1 << 254) > 0` 与 `(1 << 255) > 0`，区分精确比较和中间运算溢出 |
| 1.4 | 接通[目标解析](toolchain/driver/inkc.md#arch-driver-target-sysroot)与[标量 ABI](codegen/abi.md#目标-abi-分类结果)。先从 2.1 的[类型键编码](sema/types.md#arch-sema-type-key)实现普通函数声明键和空实例键，从 3.2 的[目标预检](sema/driver.md#arch-sema-target-failure)接入标量签名的装饰参数字节数，再实现[符号修饰](sema/types.md#arch-sema-mangler)。在实现后端之前，先提供 `ink::inkmeta` 中的[构建键](inkmeta/schema.md#arch-inkmeta-reuse)和[辅助库引用](inkmeta/schema.md#arch-inkmeta-link) | 以导出函数调用内部函数，对照两者的链接名和签名，验证公开头可独立编译 |
| 1.5 | 配置 [LLVM 构建](codegen/README.md#构建系统与前序模块前置接口约定)，接通标量所需的[全局数据服务](codegen/emit.md#arch-codegen-globals)、[函数发射](codegen/emit.md#arch-codegen-functions)、[后端发射](codegen/driver.md#arch-codegen-driver)、宿主[目标辅助库](codegen/emit.md#目标辅助库)及[陷阱与默认堆入口](codegen/emit.md#aot-运行时入口) | 按下述路径生成目标文件并链接到宿主。对照[算术降低](codegen/emit.md#核心降低规则)与[浮点精度](codegen/emit.md#浮点精度)测优化前后结果和实际辅助引用，另用无法满足精度要求的配置测 [`INK-G0001`](codegen/driver.md#arch-codegen-diagnostics) |
| 1.6 | 按[工具链依赖图](toolchain/README.md#工具链模块依赖-dag严格无环)先建驱动与检查库所需的最小可链接目标。接入 `inkc` 的[前端输出路径](toolchain/driver/inkc.md#arch-driver-emit-plan)、[单文件输入](toolchain/driver/inkc.md#arch-driver-package-roots)、[共享 HIR 打印器](toolchain/inspect/meta.md#arch-inspect-hir)，将[行注释范围](frontend/tokenizer.md#arch-frontend-line-comments)接入[诊断验证器](toolchain/quality/testing.md#arch-quality-verify) | 独立链接驱动客户端，通过 CLI 测前端产物，直接调用组件测 HIR 快照和诊断匹配，覆盖真实注释、字符串与块注释中的伪标记、首个词法错误前后的标记。按[源长度边界](frontend/tokenizer.md#源长度的检查边界)复验文件入口的失败诊断和退出码。原始字节错误保留组件测试，接入 CTest |

### 标量函数的宿主执行

1.5 用同一导出签名做两组宿主测试。源码组从以下文件开始，依次经前端、语义检查、HIR 构建和 LLVM 发射，手工组单独验证后端。

```ink
func diff(a: i32, b: i32) -> i32 {
    return a - b;
}

#[abi("C")] #[linkExport("ink_sub")]
public func runSub(a: i32, b: i32) -> i32 {
    return diff(a, b);
}
```

1. 在测试目标中分别使用 1.3 从源码得到和 1.1 手工构造的冻结 `HirFuncBody`。各自保留对应的 `SemaSession`、函数声明、签名和符号修饰器，按 1.4 的目标配置 `llvm::Module` 的三元组、数据布局与 `AbiLowering`。
2. 对不需要反射数据的标量函数，用空 `RuntimeReflectPlan` 构造 `GlobalDataEmitter`。用 [`FunctionEmitter`](codegen/emit.md#函数发射接口) 建立函数声明并调用 `emitFunctionBody`，核对初始 IR 中的调用和减法。将同一模块交给 `BackendEmitter` 优化、验证和写出目标。两组各自链接一个宿主程序。
3. 由宿主向 `ink_sub` 传入 `9` 和 `4`，核对不同优化级别下的返回值 `5`。在测试输入中把减法换成加法，保持预期不变，确认初始 IR 断言和宿主断言能各自检出错误。手写 LLVM IR 的用例只计入后端测试。

**通过条件**　前端输出、语义诊断、HIR 快照和两组宿主执行均通过。源码组必须使用本次检查产出的函数体，保留初始 IR 与宿主结果各自检出错误的记录。用户包编译及 `NoCore` 的[自举依赖校验](sema/driver.md#arch-sema-bootstrap-timing)在阶段 6 使用正式驱动验收。

## 阶段 2 值类型与生命周期

在阶段 1 的基础上扩展非泛型值类型。先接入常量求值与属性支持，布局可用后再联调静态初值与生命周期。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 2.1 | 扩展[属性解码](sema/expand.md#arch-sema-attr-pipeline)和[常量求值](sema/comptime.md#arch-sema-comptime)，先做普通字段和方法的[成员登记](sema/resolve.md#arch-sema-member-registration)，再实现[名义类型检查](sema/types.md#arch-sema-nominal-hierarchy)、[类型与别名解析](sema/types.md#arch-sema-type-resolve)、[布局](sema/types.md#arch-sema-layout-ffi)、[FFI 资格](sema/query.md#3-ffi-安全资格指针环共归纳)及其余[类型键](sema/types.md#arch-sema-type-key) | 用常量表达式复验 1.3，检查重复字段的 `INK-S0211`。以结构体、枚举、联合体、元组与数组覆盖递归、表示与目标边界 |
| 2.2 | 接入[物化器](sema/comptime.md#arch-sema-materialize)的基础路径，实现[初始化资格](sema/query.md#arch-sema-qualification)与[全局初始化](sema/query.md#arch-sema-global-init) | 复验枚举判别值、数组长度，比较预制常量与实际求值结果，测试全局依赖环和初始化分类 |
| 2.3 | 先接通非泛型[重载筛选](sema/check.md#arch-sema-overload)、[候选副作用](sema/diagnostics.md#arch-sema-candidate-effects)、[查询隔离](sema/query.md#arch-sema-candidate-results)、[读依赖](sema/query.md#arch-sema-query-dependencies)与[收尾](sema/driver.md#arch-sema-candidate-commit)，再实现[协议查询](sema/query.md#4-协议能力查询缓存protocolquerycache)、[构造检查](sema/flow.md#arch-sema-construction)、[移动与清理](sema/flow.md#arch-sema-move-drop)、[赋值计划](hir/nodes.md#arch-hir-assign-result)和[借用分析](sema/flow.md#arch-sema-flow-lifetimes) | 按 [`init-definite`](../semantic/04-calls-and-lifecycle.md#init-definite) 分别测 `self` 的字段访问、完整对象访问与 `defer`，另测协议查询环、循环收敛、路径数和部分移出 |
| 2.4 | 扩展[转换](sema/check.md#arch-sema-conversions)、[重载决议](sema/check.md#arch-sema-overload)、[协议脱糖](sema/check.md#arch-sema-desugar)和 [HIR 构建](sema/check.md#arch-sema-hir-hooks)，覆盖[分支与 `switch`](sema/check.md#arch-sema-typecheck)、整数下标、自定义下标、数组转视图、判空链、集合直接项、[重复序列](hir/nodes.md#重复序列的来源与目标槽)与定长数组投影、堆操作 | 按[下标写入的三轮回归](#下标写入的三轮回归)核对路径选择、候选私有告警和两条路径的读依赖。按[集合回归](#集合与范围的分阶段回归)核对 HIR 中的求值和清理计划，覆盖无效运算、转换、判空链与集合诊断。阶段 4 补解释执行与迭代展开，阶段 6 对照成功用例的原生结果 |
| 2.5 | 实现[聚合分类](codegen/abi.md#ink-聚合物理分类)与[外部 ABI 降低](codegen/abi.md#llvm-符号与签名降低)，扩展[全局数据](codegen/emit.md#arch-codegen-globals)、[复合值降低](codegen/emit.md#核心降低规则)、跨目标[辅助库表与调用追踪](codegen/emit.md#目标辅助库)及[字符串、退出清理入口](codegen/emit.md#aot-运行时入口) | 用 i386 后端输入核对不同对齐下的辅助引用。以[COFF 导入夹具](codegen/emit.md#arch-codegen-coff-dll)检查函数和数据的存储类与重定位，在已支持的目标对照 Clang 产物，在有运行环境的目标上测双向调用，用预制常量测联合体发射，用宿主强符号测默认分配器归档。执行下述生命周期用例和[重复序列](#集合与范围的分阶段回归)的后端测试 |

### 结构体的生命周期

2.5 沿用[标量测试](#标量函数的宿主执行)的源码路径，用单独的文件验证[绑定移出](../semantic/03-memory-and-ownership.md#mem-raii-move)和[作用域清理](../semantic/04-calls-and-lifecycle.md#drop-order)。宿主只传递标量。

```ink
struct Guard {
    var counter: *i32;

    func __deinit__(&self) -> void {
        *self.counter += 1;
    }
}

#[abi("C")] #[linkExport("ink_drop")]
func checkDrop(x: i32) -> i32 {
    var n: i32 = 0;
    var seen: i32 = 0;
    {
        var first = Guard(&n);
        {
            var second = move(first);
            *second.counter = x;
        }
        seen = n;
    }
    return 10 * seen + n;
}
```

宿主调用 `ink_drop(5)` 应得到 `66`。只检查最终计数无法发现析构推迟到外层的错误。另在移动后插入对 `first.counter` 的读取，核对语义错误且不执行该变体。

**通过条件**　值类型组件、布局、清理和已配置的 ABI 对照通过。源码组的移动诊断、两层退出时的计数与重复序列的执行记录均符合预期。3.2 接入[分配器桥接](codegen/emit.md#核心降低规则)，4.1 补 [`mem-union-plain`](../semantic/03-memory-and-ownership.md#mem-union-plain) 的物化测试，阶段 6 用正式包复验。

### 集合与范围的分阶段回归

- 2.4 按 [`op-collection-literal`](../semantic/05-expressions-and-flow.md#op-collection-literal) 为 `[v; N]` 选取 `N` 为 0、1 和 2 的用例。对照[数组与列表的 HIR](hir/nodes.md#重复序列的来源与目标槽)检查来源表达式、目标槽、投影和清理计划，区分 `[sideEffect(); 0]` 与空数组。为左值、右值、按值推入和只读借用分别写出预期事件序列。
- 2.5 用独立后端输入首次实测来源求值、拷贝、析构次数与次序，记录每次拷贝或借用的来源对象身份。4.1 用解释器对照同一组预期。6.6 用正式包验证原生数组和自定义列表，6.7 换用标准库列表。
- 4.7 在[范围脱糖](sema/check.md#arch-sema-desugar)就绪后，按 [`op-indexing-slicing`](../semantic/05-expressions-and-flow.md#op-indexing-slicing) 复验六种范围下标、边界和越界。对长度至少为 3 的数组以 `arr[1..3]` 为正例、`const r = 1..3; arr[r]` 为负例，核对端点定型和诊断。另对照列表中的定长数组展开和字典中的二元组数组展开，核对投影与按值迭代的区别。6.6 复验可执行用例，越界陷阱用隔离进程。
- 4.7 用自定义字典记录[字面量](../semantic/05-expressions-and-flow.md#op-collection-literal)各次调用，6.7 与 [`Map`](../std/collections.md#字面量构造)比较重复键结果。用引用键和只可拷贝值检查展开。各容器以同一[批量清理](../std/collections.md#通用接口)过程服务清空、析构和移动赋值。用删除再插入改变迭代顺序，再对照三条路径的析构日志，核对移除交付和旧目标释放。查询断言命中项，避免把比较器调用日志当成接口承诺。
- 6.7 用不可拷贝的非终类在连续列表中删除、重排和扩容，编译期另用带 `type` 字段的类型。核对[私有搬出](../semantic/03-memory-and-ownership.md#mem-buffer-take)后的槽位与析构次数。负例覆盖公开调用、私有函数取值、借用子切片、基类投影和模板重放丢失来源。

### 下标写入的三轮回归

按 [`Entry` 原例](../semantic/05-expressions-and-flow.md#op-index-protocol)逐轮修改同一模块，观察 `e[0] = 1`。2.4 对照[下标脱糖](sema/check.md#arch-sema-desugar)检查赋值。另在两条路径的试探窗口分别注入可区分的[候选私有告警](sema/diagnostics.md#arch-sema-candidate-effects)，检查胜出、歧义和落选时的提交记录。检查[查询读依赖](sema/query.md#arch-sema-query-dependencies)中两条路径的读取和名称探测，避免[整包重算](inkmeta/schema.md#arch-inkmeta-reuse)掩盖漏边。

| 轮次 | 源码变更 | 2.4 与 HIR 组 | 目标文件组 |
| --- | --- | --- | --- |
| 1 | 使用原例 | 经可写引用更新 `n`，组件只提交可写引用路径的私有告警 | 首次发布，记录构建代，原样重建确认命中 |
| 2 | 增加 `func __setitem__(&self, v: i32, i: usize) -> void { self.n = v; }` | 报 [`INK-S0731`](sema/diagnostics.md#表达式转换调用与控制流-ink-s0700)，不提交任一路径的私有告警，不交付本轮 HIR | 不得命中或交付新目标，[清单](inkmeta/schema.md#arch-inkmeta-publication)仍指向可读的首轮产物 |
| 3 | 保留新增重载，仅把 `__getitem__` 返回类型从 `&i32` 改为 `i32` | 调用整数写入重载，组件只提交其路径的私有告警 | 确认未误用首轮产物，核对发布的新代与本轮交付 |

6.3 按[包驱动输出](codegen/driver.md#arch-codegen-outputs)分组，6.5 用[正式驱动](toolchain/driver/inkc.md#arch-driver-emit-plan)复跑。每组各自沿用一个增量目录，每轮另用干净目录关闭增量进行对照。两组都比较诊断、成功状态和本轮实际交付，排除遗留文件。只有 `--emit=hir,obj` 组在成功时[比较 HIR](toolchain/inspect/meta.md#arch-inspect-hir-snapshots)。`--emit=obj` 组不接入中间结果接收器，另核对驱动返回的 `ReusedIncrementalCache` 和固定代。表中告警注入只用于组件。

另备同模块[导出函数](../semantic/09-layout-and-ffi.md#ffi-link-symbol)变体，让 `Entry` 多一个初值为 0 的计数字段，仅整数 setter 递增它。导出函数执行原例写入并返回该计数。6.6 对上述两种请求分别做增量与全量构建。将每次成功发布的产物链接为独立动态库，各用一个新宿主进程调用导出函数，首轮应为 0，第三轮应为 1。第二轮不执行旧文件。只比较 `n` 无法检出错用首轮路径。

## 阶段 3 多模块与多态

先建立跨模块身份与可见性，再按使用顺序接入分派和启动所需的数据。程序级核验和正式链接在阶段 6 验收。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 3.1 | 接入[模块图与导入](sema/resolve.md#arch-sema-module-graph)、[名称解析](sema/resolve.md#arch-sema-name-resolve)、[可见性](sema/resolve.md#可见性边界visibilitychecker)，将 2.1 的[成员登记](sema/resolve.md#arch-sema-member-registration)扩展到跨模块查找 | 用磁盘工程验证路径、别名、循环导入、同名成员可见性与消歧，覆盖[公开签名校验](sema/resolve.md#公开签名校验)的可见性反例。准备[自举样例的模块树](toolchain/driver/inkc.md#arch-driver-bootstrap-inputs)，按[标准库身份](toolchain/driver/inkc.md#arch-driver-bootstrap-identity)核对单文件、目录根和保留名冲突 |
| 3.2 | 扩展[封口与分配器校验](sema/emission.md#arch-sema-emission)、[包内符号检查](sema/emission.md#arch-sema-link-symbols)、[目标能力检查](sema/driver.md#arch-sema-target-failure)、[发射前符号核验](codegen/driver.md#arch-codegen-link-symbols)与[桥接发射](codegen/emit.md#核心降低规则) | 检查 `#[globalAllocator]` 的桥接符号、外部符号冲突及[本地名分配](codegen/driver.md#目标文件内的本地名字) |
| 3.3 | 实现[继承与接口](sema/types.md#arch-sema-nominal-hierarchy)，先完成[基础类型描述符与接口索引](sema/reflect.md#arch-sema-reflect-runtime)，再接入[多态转换](sema/check.md#arch-sema-conversions)、[接口槽](codegen/abi.md#接口方法槽签名)及[分派](codegen/emit.md#有效表查找) | 覆盖派生类构造、不可达转换、未启用成员反射的类型、异址描述符、析构期分派和[堆对象删除](codegen/emit.md#堆对象删除) |
| 3.4 | 实现 [`func` 闭包分析与脱糖](sema/check.md#arch-sema-desugar)、[上下文推导](sema/check.md#arch-sema-overload)、[单槽入口](sema/types.md#闭包的单槽入口)、[入口可达性](sema/emission.md#闭包入口的可达性)和[转发桩](codegen/emit.md#单槽闭包转发桩) | 组合捕获、存储、函数指针转换、重定位与清理测试 |
| 3.5 | 完成非泛型 [`extend` 登记](sema/resolve.md#arch-sema-visible-extensions)、[声明校验](sema/types.md#arch-sema-extend)与[分层重载决议](sema/check.md#arch-sema-overload) | 按 [`call-overload-viable`](../semantic/04-calls-and-lifecycle.md#call-overload-viable) 分别测主层无可行候选、唯一胜出和歧义，复查落选候选的私有告警与查询结果 |
| 3.6 | 实现[初始化钩子调度](sema/emission.md#arch-sema-init-order)、[动态初始化发射](codegen/emit.md#核心降低规则)和[启动桩](codegen/driver.md#arch-codegen-driver) | 用分册中的依赖图与环诊断用例测调度器。按[跨模块用例](#跨模块调用与启动)分开验证计划和启动对象 |

### 跨模块调用与启动

3.6 把[减法源码](#标量函数的宿主执行)放在包 `demo` 的 `mod.ink`，同包的 `watch.ink` 用 `from demo import runSub;` 导入。由隔离宿主提供记录整数事件的 C 函数，父进程在子进程退出后核对日志。

1. 在 `watch.ink` 中用[负优先级钩子](../semantic/01-basic-concepts.md#basic-init-hook)记录 `1`，用普通函数[动态初始化](../semantic/01-basic-concepts.md#basic-global-init)一个全局结构体，初始化时记录 `2`，析构时记录 `4`。默认优先级钩子记录 `runSub(9, 4)` 的结果。
2. 用[调度器](sema/emission.md#arch-sema-init-order)对照预期顺序。单独用上述模块的真实符号和已知计划[生成启动对象](codegen/driver.md#arch-codegen-driver)，由宿主链接器将它与两个模块的代码及[退出服务](codegen/emit.md#aot-运行时入口)链接。宿主入口只记录 `3` 并正常退出。
3. 完整链接的事件应为 `[1, 2, 5, 3, 4]`。仅去掉启动对象后应为 `[3]`。两次都不手动调用钩子，宿主也不读取全局对象。

**通过条件**　多模块解析、分派、闭包和扩展的组件测试通过。调度结果和两份进程日志各自通过核对。6.6 用真实清单生成计划并复验相同的启动与退出顺序。

## 阶段 4 泛型与编译期求值

先让求值器支持泛型约束和展开，再用基础库源码检验特性之间的依赖。此阶段按组件验收，完整基础包检查安排在阶段 5。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 4.1 | 扩展[求值器](sema/comptime.md#arch-sema-comptime)、[调用资格](sema/comptime.md#arch-sema-callable)、[结果槽](sema/comptime.md#arch-sema-eval-destination)、[持久存储](sema/comptime.md#arch-sema-persistent-slots)、[物化](sema/comptime.md#arch-sema-materialize)和[文件访问](sema/comptime.md#arch-sema-file-reads) | 运行[重复序列回归](#集合与范围的分阶段回归)，以可在编译期求值的函数调用复验 1.3 的属性实参。覆盖资源上限、存储寿命、联合体物化、目标位宽和文件依赖。大尺寸边界优先用合成输入测预检与索引 |
| 4.2 | 完成[模板定义检查](sema/generics.md#arch-sema-generics-phase1)、[语法根](sema/generics.md#arch-sema-syntax-root)、[推导](sema/generics.md#arch-sema-generics-deduce)、[参数包](sema/generics.md#参数包展开归属packexpander)和[泛化扩展](sema/types.md#arch-sema-extend) | 覆盖定义点、实例化点、参数遮蔽、约束、闭包实参与扩展推导 |
| 4.3 | 将 2.3 的候选隔离与收尾扩展到模板代入，接通[实例化](sema/generics.md#arch-sema-generics-instantiate)及[模板可达性](sema/emission.md#arch-sema-template-reachability) | 检查 [SFINAE 边界](sema/generics.md#sfinae-与硬错误严格分界sfinaediagtrap)、失败候选、递归实例、转发特化、工作队列及发射结果。用泛型实例复验 2.4 的双路径下标，并对照[诊断回归](sema/diagnostics.md#arch-sema-candidate-effects)检查约束中的 `compileWarning` |
| 4.4 | 实现[编译期语句与表达式](sema/check.md#arch-sema-typecheck)、[声明级条件与循环](sema/expand.md#arch-sema-decl-iteration)、[静态校验队列](sema/expand.md#arch-sema-validation-items)和[驱动调度](sema/driver.md#六道阶段栅栏phase-0--phase-5与精确执行序) | 分开验证语句与顶层声明。循环先测参数包、元组和经典循环，覆盖同模块函数与泛型实例，补充 `typeof`、编译期调用、循环和跳转的负例 |
| 4.5 | 实现 [`meta-decorator-views`](../semantic/08-comptime-and-metaprog.md#meta-decorator-views) 所需的[空 `quote` 片段构造与校验](sema/expand.md#arch-sema-quote-splice)，接入[语言项绑定](sema/session.md#arch-sema-core-items) | 用 0.7 的[内建方法](sema/session.md#arch-sema-builtin-methods)测签名不符与用户同名方法，复验声明形状、默认初始化和缺失依赖，覆盖 `TypeAugment` 等返回结构 |
| 4.6 | 实现[编译期反射](sema/reflect.md#arch-sema-reflect-comptime)，在 3.3 基础上补[运行期成员元数据](sema/reflect.md#arch-sema-reflect-runtime)、[字段访问](sema/reflect.md#arch-sema-reflect-field-access)与[句柄降低](codegen/emit.md#核心降低规则) | 检查方法顺序、声明身份、字段对齐、原语调用、具体方法体、句柄操作与[参数清理](codegen/emit.md#内建调用的形参清理)。装饰器视图和自定义标签随阶段 5 验收 |
| 4.7 | 按[自举输入](toolchain/driver/inkc.md#arch-driver-bootstrap-inputs)准备模块，编写 [`std.core`](../std/README.md#stdcore) 源码，接通[核心原语与 Prelude](sema/session.md#arch-sema-core-items)、[范围与迭代脱糖](sema/check.md#arch-sema-desugar)，补 2.4 的[范围下标与容器展开](#集合与范围的分阶段回归)及 4.4 的迭代循环 | 用范围、数组和切片测 `comptime for`，覆盖零轮、提前退出与临时值清理。分组检查[数值](../std/numeric.md#数值与字符)、[字符串](../std/string.md#字符串扩展)、[数组与指针](../std/core.md)、[内存操作](../std/memory.md#动态堆数组)、[范围](../std/range.md#范围类型)与[格式化](../std/formatting.md#文本格式化) |

### 泛型范围的编译期迭代

4.7 使用本阶段接入的基础库源码，在同一会话检查 [`comptime for (i: i32 in 0..4)`](../semantic/08-comptime-and-metaprog.md#ct-for) 的实例化与脱糖。在函数中用普通块累加 `i`，再由解释器执行该函数。完整迭代的和为 `6`。在累加前加入 `if (i == 2) { break; }` 后应为 `1`。另在每轮进入时登记 `defer` 计数，分别核对 `4` 次与 `3` 次清理。

**通过条件**　泛型、解释执行、反射、空片段与声明级校验测试通过。保留上述函数和基础库所需的展开用例供阶段 5 整包检查。

## 阶段 5 元编程与源码包检查

先按[依赖图](toolchain/README.md#工具链模块依赖-dag严格无环)建立 `ink::workspace_model` 和 `ink::workspace_check` 所需的最小目标，实现 [`CheckOnly`](toolchain/workspace/scheduler.md#arch-workspace-check) 所需的包快照与消费会话适配器，随 5.2–5.3 接入[跨快照身份映射](toolchain/workspace/scheduler.md#arch-workspace-check-identity)，阶段 7 再接入工作区调度。此处只验收语义结果，原生测试仍使用独立的后端夹具。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 5.1 | 完成[声明展开](sema/expand.md#arch-sema-expand)、[展开位置](sema/expand.md#arch-sema-decl-position)、[暂挂查找](sema/resolve.md#arch-sema-pending-lookup)、[查询等待](sema/query.md#arch-sema-expansion-wait)与[试探复核](sema/expand.md#arch-sema-expansion-recheck) | 覆盖同一容器和循环导入中的重入、顺序变换、复核与依赖环 |
| 5.2 | 接入[自定义属性](sema/expand.md#arch-sema-attr-pipeline)、运行期标签（[`attr-runtime-tag`](../semantic/08-comptime-and-metaprog.md#attr-runtime-tag)）、[词法卫生](sema/resolve.md#arch-sema-quote-hygiene)、[片段归属](sema/session.md#arch-sema-fragment-owners)及完整的 [`quote` 与 `splice`](sema/expand.md#arch-sema-quote-splice) | 覆盖属性挂载、嵌套回放、动态名称、跨实例身份、同号捕获槽、只读存储和代码槽 |
| 5.3 | 完成[装饰器、`@wrap` 与实例产物](sema/expand.md#arch-sema-decorators)、[阶段视图](sema/reflect.md#arch-sema-stage-views)、[静态校验](sema/expand.md#arch-sema-validation-items)与[实例启动计划](sema/emission.md#arch-sema-init-order) | 组合验证 `declShape`、包装、实例隔离、生成成员重名及启动计划，补齐阶段 4 留下的展开用例 |
| 5.4 | 传入[自举样例](toolchain/driver/inkc.md#arch-driver-bootstrap-inputs)的模块，按[自举时序](sema/driver.md#arch-sema-bootstrap-timing)依次检查 `std.builtin`、`std.core` 和消费包，通过[会话模块接口](sema/session.md#arch-sema-session)对接独立会话 | 按[跨会话检查](#源码包的跨会话检查)复跑阶段 1–4 的源码用例。按[扩展来源](sema/resolve.md#arch-sema-visible-extensions)检查内存依赖，联动 5.5。跑[三包转发](toolchain/workspace/scheduler.md#arch-workspace-check-identity)的纯内存用例，核对同值属性的 `asRecord` 身份。测试上游变更与失败传播 |
| 5.5 | 执行 [optional 原文件](../../src/testcase/std/optional.ink)的声明级编译期断言。另按 [`ffi-link-symbol`](../semantic/09-layout-and-ffi.md#ffi-link-symbol) 编写导出的运行期用例，按 [`ct-only-types`](../semantic/08-comptime-and-metaprog.md#ct-only-types) 选取可对照的场景 | 按[可选值接口](../std/optional.md#可选值)补上载荷切换、赋值、移动和析构测试。本步检查两套源码，6.6 执行运行期用例 |

### 源码包的跨会话检查

5.4–5.5 用同一目标从完整源码分别构建基础两包的内存快照，另开消费会话。依赖上层库的用例再按[标准库身份](toolchain/driver/inkc.md#arch-driver-bootstrap-identity)和[自举时序](sema/driver.md#arch-sema-bootstrap-timing)检查所需定义包，将它们的快照交给消费方。协程所需输入见[协程的分阶段验收](#协程的分阶段验收)。

**通过条件**　核对模块映射、声明键与直接依赖，逐例记录完整语义诊断和编译期断言结果。仅对[封口成功](sema/driver.md#错误恢复与失败传播规则)的同一待检包保留[可比较的 HIR 快照](toolchain/inspect/meta.md#arch-inspect-hir-snapshots)。移除必需依赖后应能检出失败，恢复后在新会话重跑。按[覆盖追踪](#验证与覆盖追踪)分别报告单包和内存跨包结果，保留源码、配置及依赖集合供[正式工具链](#正式工具链的分批验收)复验。发布、原生运行与追加装载单独记录。

## 阶段 6 发布与原生集成

用真实包编译和发布路径验收 [P0](toolchain/README.md#arch-toolchain-roadmap)。先在独立目录通过包编译库验证发布与加载。再用[原生工具链](toolchain/ecosystem/debug.md#arch-ecosystem-native-inputs)准备平台环境，从空目标 Sysroot 验收正式驱动。两次构建均从源码开始，不依赖阶段 5 的内存快照、预装标准库或上次构建的产物。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 6.1 | 实现 [`.inkmeta` 容器](inkmeta/format.md#arch-inkmeta-format)、[记录编码](inkmeta/format.md#arch-inkmeta-wire)、[大块存储](inkmeta/schema.md#arch-inkmeta-blobs)与[容量预检](inkmeta/format.md#arch-inkmeta-capacity)，完成[格式定版](#格式定版) | 分开验证独立投影、定版后的目录读写、历史向量、损坏拒绝与发布容量边界 |
| 6.2 | 完成 [`EffectiveFeatures`](inkmeta/schema.md#arch-inkmeta-feature-variant)、[语义记录](inkmeta/schema.md#arch-inkmeta-container)、[实体身份](inkmeta/schema.md#arch-inkmeta-identity)、[模块接口](inkmeta/schema.md#arch-inkmeta-interface)、[模板](inkmeta/schema.md#arch-inkmeta-template)、[求值体](inkmeta/schema.md#arch-inkmeta-bodies)、[代码片段](inkmeta/schema.md#arch-inkmeta-fragments)、[属性](inkmeta/schema.md#arch-inkmeta-attr-slot)、[阶段视图](inkmeta/schema.md#arch-inkmeta-stage-view)和[反射](inkmeta/schema.md#arch-inkmeta-reflection)的往返 | 核对空表、显式假值、乱序、重名与[整数位宽反例](inkmeta/schema.md#arch-inkmeta-values)。按[准入测试](inkmeta/schema.md#arch-inkmeta-checks)分别改变表头 ABI 和调用 ABI。通过 `InkMetaModuleProvider` 测试[结构校验](inkmeta/schema.md#arch-inkmeta-validate)、按需加载、[失败传播](sema/driver.md#arch-sema-load-failure)及 [HIR 恢复](hir/builder.md#arch-hir-builder)。运行[协程记录](inkmeta/schema.md#协程记录的分层校验)的准入与结构用例 |
| 6.3 | 先完成[启动清单](inkmeta/schema.md#arch-inkmeta-module-init)、[原生导入记录](inkmeta/schema.md#arch-inkmeta-native-imports)、[机器兼容性](inkmeta/schema.md#arch-inkmeta-machine-compat)和 [`ProgramLinkVerifier`](inkmeta/schema.md#arch-inkmeta-link)，再集成 [`PackageCompiler`](codegen/driver.md#arch-codegen-driver)、[代际发布](inkmeta/schema.md#arch-inkmeta-publication)、[依赖复验与复用](inkmeta/schema.md#arch-inkmeta-reuse)、[告警重放](inkmeta/schema.md#arch-inkmeta-warnings)、[失败回退](codegen/driver.md#arch-codegen-dependency-fallback)与[输出交付](codegen/driver.md#arch-codegen-outputs) | 先跑[最小包发布与消费](#最小包发布与消费)和[协程形参角色核验](inkmeta/schema.md#协程记录的分层校验)。再按[跨包用例](inkmeta/schema.md#arch-inkmeta-checks)测物理契约恢复、替换失败、旧代读取、懒加载损坏与重建。复查跨包公开签名及发布后的有效特性表，按[版本复验](inkmeta/schema.md#arch-inkmeta-reuse)仅改变语义版本重跑增量与无源码依赖用例。按[下标三轮回归](#下标写入的三轮回归)分别验收中间输出和缓存复用。另测 [COFF 来源切换](codegen/emit.md#arch-codegen-coff-dll)对复用的影响，以及删除增量分区后跨包冲突的检出 |
| 6.4 | 完成 [`inkc` 非链接路径](toolchain/driver/inkc.md#arch-driver-inkc)、[目标与 Sysroot](toolchain/driver/inkc.md#arch-driver-target-sysroot)、[`DebugInfoEmitter`](toolchain/ecosystem/debug.md#arch-ecosystem-debug)、[`ink-demangle`](toolchain/inspect/demangle.md#arch-inspect-demangle) 和 [`ink-meta`](toolchain/inspect/meta.md#arch-inspect-meta) | 准备[发射组合](toolchain/driver/inkc.md#arch-driver-emit-plan)、[诊断验证](toolchain/quality/testing.md#arch-quality-verify)、[依赖闭包检查](toolchain/inspect/meta.md#检查所用的依赖闭包)、[HIR 打印对照](toolchain/inspect/meta.md#arch-inspect-hir)和 [ABI 差异](toolchain/inspect/meta.md#arch-inspect-diff)测试，随 6.5–6.6 运行 |
| 6.5 | 先完成[目标 C 运行库的独立构建](toolchain/ecosystem/debug.md#arch-ecosystem-runtime-build)，组装运行库与[辅助库](codegen/emit.md#目标辅助库)，包含 [`__ink_f32_to_string` 和 `__ink_f64_to_string`](codegen/emit.md#aot-运行时入口)。用正式驱动按[自举输入](toolchain/driver/inkc.md#arch-driver-bootstrap-inputs)构建并发布 `std.builtin`、`std.core` 和消费包，按[目标发行清单](toolchain/ecosystem/debug.md#arch-ecosystem-sysroot-delivery)暂存已完成部分 | 按[分批验收](#正式工具链的分批验收)完成基础包及其消费方的跨进程复验。按[下标三轮回归](#下标写入的三轮回归)复验两组请求。验证无源码消费、调试配置变更及 `--emit=obj` 首次发布、命中与交付失败 |
| 6.6 | 将 6.3 的核验器和 3.6 的启动桩接入 [`ink-link`](toolchain/driver/linker.md#arch-driver-linker)，构建[链接辅助程序](toolchain/driver/linker.md#arch-driver-lld-isolation)，联调[内建 LLD](toolchain/driver/linker.md#内建-lld-的并发边界)、外部链接器、[显式链接](toolchain/driver/inkc.md#arch-driver-emit-plan)、[静态归档](toolchain/driver/linker.md#配套目标和静态归档)及独立动态库，在组件测试中向包驱动注入[单包归档回调](codegen/driver.md#arch-codegen-package-archive) | 对照[链接时序](toolchain/driver/linker.md#严格链接执行时序)分别测只读核验和实际写出，包括 `--kind=exe --verify-only`。用[程序入口](../semantic/01-basic-concepts.md#basic-program-entry)的两种签名实际链接、启动并核对参数、返回值和退出清理。核对[链接用例](#链接与原生复验)。用真实归档器测种类切换和失败，保留不同特性配置的单包归档与清单。按[目标发行清单](toolchain/ecosystem/debug.md#arch-ecosystem-sysroot-delivery)测试暂存目录的辅助调用链接。用原生宿主加载独立动态库，复验基础库、用户包和[跨 DLL 导出表](codegen/emit.md#arch-codegen-coff-dll) |
| 6.7 | 实现[内部标准库发行构建器](toolchain/driver/inkc.md#arch-driver-std-builder)，从 6.5 的暂存目录接续构建[全部上层包](../std/README.md#上层标准库)，补齐[运行库入口](codegen/emit.md#aot-运行时入口)并重新组装目标目录 | 按[上层库自举与分发](toolchain/ecosystem/debug.md#arch-ecosystem-std-delivery)核对身份授权、锁布局、换代重建与运行库更新。完成[上层包复验](#正式工具链的分批验收)和[集合回归](#集合与范围的分阶段回归)。按[原子与锁的降低验收](codegen/emit.md#arch-codegen-atomics)核对 IR 和多线程行为，用真实源码复验[辅助库链接](toolchain/ecosystem/debug.md#arch-ecosystem-sysroot-delivery) |

### 格式定版

1. 6.1 先按[必需特性登记](inkmeta/format.md#必需特性登记)清点持久化变化，逐字段对照上一代，核对每组的独立正文投影和[变体向量](inkmeta/format.md#变体向量)。6.2 的独立记录工作可在此时并行。
2. 在原登记表中确定发行次版本并逐项绑定扩展位。在副本中分别模拟位号未绑定、重号、复用历史位、越界、次版本缺失和字段未归组，检查生成器拒绝产出可发布的读写器。

3. 从同一登记表生成读写器和测试数据，锁定单比特向量。验收[历史容器](inkmeta/format.md#建议的格式验收场景)及[跨代向量](inkmeta/format.md#跨代向量)的目录检查。

**通过条件**　以上检查通过后，6.2 才能开始整包准入，6.3 才能发布。6.2 补齐跨代准入与记录解码，6.3 开始保存整包向量，随[正式工具链](#正式工具链的分批验收)补齐各组非空样本。

### 最小包发布与消费

6.3 直接调用 [`PackageCompiler::compilePackage`](codegen/driver.md#arch-codegen-driver)，使用宿主目标、空输出目录和阶段 5 保留的源码。按[包根映射](toolchain/driver/inkc.md#arch-driver-package-roots)和[自举模式](sema/driver.md#arch-sema-bootstrap-timing)逐包指定会话选项、包名、根与文件列表、[依赖闭包与直接边](inkmeta/schema.md#arch-inkmeta-dependency-edges)、清单与配套目标路径。设 `PublishPackage = true`、`EnableIncremental = false`、`DebugInfo = DebugInfoLevel::None`，不注入归档或源码回退回调。

1. 按[自举时序](sema/driver.md#arch-sema-bootstrap-timing)依次发布 `std.builtin`、`std.core` 和[当前完整语义包正例](inkmeta/format.md#当前完整语义包正例)中的 `m`。记录每次发布的实际路径、构建代与配套产物，释放会话、注册表和读租约，下游只从清单重新加载。
2. 移走 `m` 源码，在新会话中编译并发布消费包。核对正例中的查询与编译期调用结果，再用新注册表加载全部产物，要求 `wireAndVerifyAllDependencies` 与 [`ProgramLinkVerifier::verify`](inkmeta/schema.md#arch-inkmeta-link) 均通过。实际链接和运行在 6.6 验收。
3. 在测试副本中成功加载依赖，释放读租约后移走 `m` 的清单。保持依赖路径不变，用新注册表和空的消费包输出目录重试。要求报告缺失的依赖，且不发布消费包。恢复清单后重新编译应成功。

### 正式工具链的分批验收

沿用[跨会话检查](#源码包的跨会话检查)留存的源码、配置与依赖集合，按标准库依赖划分阶段 1–5 的源码用例。第一批最多只需基础两包，第二批依赖上层包。各批先构建所需的其他源码依赖，再在新进程中用正式 `inkc` 加载已发布的依赖。对适用的正反例单独运行 [`--verify-diagnostics`](toolchain/quality/testing.md#arch-quality-verify)。对编译成功且有可比快照的用例，再按[发射计划](toolchain/driver/inkc.md#arch-driver-emit-plan)单独请求 `--emit=hir` 并比对结果。分批复跑语义包正反例和[具名组的验收样本](inkmeta/format.md#具名组的验收样本)，记录尚缺哪一包及复验步骤。

- **6.5 基础包**　从空目标目录自举，完成第一批的诊断、快照与整包复验。用正式驱动重建[最小包用例](#最小包发布与消费)，再次移走 `m` 源码后检查消费包。另跑[自举与 `--no-core` 正反例](toolchain/driver/inkc.md#arch-driver-bootstrap-inputs)，核对[自动与显式依赖合并](toolchain/driver/inkc.md#arch-driver-bootstrap-identity)、跨代拒绝和[扩展查找](sema/resolve.md#arch-sema-visible-extensions)。对照 5.4 的声明、实例身份与 [`basic-prelude-builtin`](../semantic/01-basic-concepts.md#basic-prelude-builtin) 绑定结果。使用本次发布的上游分别测试[全部从清单加载](inkmeta/schema.md#arch-inkmeta-checks)和组件级的[固定上游与内存转发](toolchain/workspace/scheduler.md#arch-workspace-check-identity)。
- **6.6 基础包链接**　用第一批的可执行用例完成[链接与原生复验](#链接与原生复验)，核对宿主调用、程序入口和退出日志。为最小包用例增加[程序入口](../semantic/01-basic-concepts.md#basic-program-entry) `func main() -> i32 { return id(7); }`，从已发布的 `m` 导入 `id`，运行后核对退出码 `7`。
- **6.7 上层包**　按[上层库自举与分发](toolchain/ecosystem/debug.md#arch-ecosystem-std-delivery)接续构建，并在另一空目录从源码重建完整目标。核对两次的包集合、直接边与公开接口，检查 `std.task` 先于 `std.iter` 发布。将完整发行物放到独立目录，移走暂存目录与依赖源码，保留声明所需的[资源根](toolchain/workspace/manifest.md#arch-workspace-comptime-access)。显式指定 [Sysroot 根](toolchain/driver/inkc.md#arch-driver-target-sysroot)，检查显式依赖与未引入的包，逐包运行[上层标准库](../std/README.md#上层标准库)的接口用例。受管理安装在 8.4 复验。完成第二批的诊断、快照、整包及原生复验，包括真实的内存序绑定、集合私有搬出和[协程执行](#协程的分阶段验收)。

### 链接与原生复验

6.6 在已准备依赖与运行库的同一环境中，对可链接为独立动态库的消费包执行 `inkc --crate-type=dylib --emit=link app.ink`。再移除 `--crate-type=dylib`，按[发射计划](toolchain/driver/inkc.md#arch-driver-emit-plan)核对 `INK-D0001`。按[进程隔离](toolchain/driver/linker.md#arch-driver-lld-isolation)连续发起成功、失败、成功三次链接，核对进程身份、诊断、临时目录和上一份可用输出。注入[不可重入结果](toolchain/driver/linker.md#内建-lld-的并发边界)，另测[最终调试产物](toolchain/ecosystem/debug.md#arch-ecosystem-debug-delivery)的生成、冲突和失败交付。

**原生复验**　按[批次](#正式工具链的分批验收)用真实用户源码和包产物重跑早期用例。覆盖标量与 ABI、联合体物化、[下标写入](#下标写入的三轮回归)及[集合与范围](#集合与范围的分阶段回归)的求值与清理、分配器覆写、构造与清理、多态与闭包、反射、[基础库](../std/README.md#stdcore)和 5.5 的运行期用例。用 6.5 的两个转换入口，由宿主传入两种宽度的浮点值，按[浮点数格式](../std/formatting.md#浮点数格式)比对运行期与编译期结果并检查字符串释放。用跨包实例与真实启动桩复验 3.6 和 5.3 的启动、退出与去重记录。

**通过条件**　干净构建、增量命中、移走依赖源码后重建消费包、审计和原生复验均通过。两批结果分别记录，发行前逐项核对[具名组](inkmeta/format.md#具名组的验收样本)覆盖并锁定整包字节向量，待复验项不计通过。单包配套归档、最终静态归档、独立动态库、可执行目标的只读核验与实际运行分别报告，标明目标平台、工具链和调试产物。

## 阶段 7 工作区与日常工具

在阶段 6 已验证的发布和调试信息路径上接入 [P1](toolchain/README.md#arch-toolchain-roadmap)。并行推进格式化、测试发现和 IDE，使用同一个样例工程验收。按[档案与覆盖顺序](toolchain/workspace/manifest.md#arch-workspace-profile-defaults)把默认配置、继承和命令行覆盖与完整显式配置对照。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 7.1 | 实现[清单](toolchain/workspace/manifest.md#arch-workspace-manifest)、[锁文件](toolchain/workspace/manifest.md#arch-workspace-lockfile)、[特性求解](toolchain/workspace/manifest.md#arch-workspace-features)、[测试根](toolchain/workspace/manifest.md#arch-workspace-test-roots)和[源码身份](toolchain/workspace/manifest.md#arch-workspace-source-identity)，接入本地[发行变体选择](inkmeta/schema.md#arch-inkmeta-feature-variant)，按[UI 分组](toolchain/quality/testing.md#arch-quality-ui-discovery)交付独立请求 | 先按[独立客户端检查](toolchain/README.md#工具链模块依赖-dag严格无环)单独验证 `ink::workspace_model` 能读取固定清单。再对照工作区成员、依赖来源、测试发现与路径别名矩阵。将 6.6 的归档、清单和随附特性声明作为[候选输入](toolchain/workspace/manifest.md#arch-workspace-variant-discovery)，分别从固定清单和索引测沿用、重选、无匹配与缺少声明，区分未设置和显式假值。检查 UI 负例与普通、集成源码隔离 |
| 7.2 | 为 `ink` 接入[工程调度](toolchain/workspace/scheduler.md#arch-workspace-scheduler)、[并发重建](toolchain/workspace/scheduler.md#arch-workspace-rebuild)、[原生输入](toolchain/workspace/scheduler.md#arch-workspace-native-inputs)、[内存检查](toolchain/workspace/scheduler.md#arch-workspace-check)及[统一命令入口](toolchain/workspace/scheduler.md#arch-workspace-cli) | 用 [`ink run`](toolchain/workspace/scheduler.md#arch-workspace-cli) 复验 6.6 的入口与退出码，按[档案用例](toolchain/workspace/manifest.md#arch-workspace-profile-defaults)核对[缓存指纹](toolchain/workspace/scheduler.md#构建指纹与代际缓存布局)、并发读写、旧代回收和换代重排。在缓存命中、提交前后和链接期间分别触发[整次请求取消](toolchain/workspace/scheduler.md#arch-workspace-cancellation)，与上游换代交错复验。按下文用两个独立的 `dylib` 成员测[内建 LLD 的并发边界](toolchain/driver/linker.md#内建-lld-的并发边界)。测试本地源码打包与 `ink pkg publish --prebuilt-target <TRIPLE> --dry-run`。另按[无源码发行物用例](toolchain/workspace/scheduler.md#arch-workspace-prebuilt)搬迁、导入并链接三包工程 |
| 7.3 | 在 1.6 基础上接入完整的 [Trivia 与非活跃区间收集](toolchain/README.md#arch-toolchain-prereqs)与 [`ink-fmt`](toolchain/quality/fmt.md#arch-quality-fmt) | 按[改写校验](toolchain/quality/fmt.md#无损前提与词法安全守卫)分组测纯空白编辑、导入排序、尾逗号和保护区，另测幂等及后续声明的身份稳定性 |
| 7.4 | 先接入[文档模型](toolchain/quality/docgen.md#arch-quality-docgen)，再实现[测试发现与报告](toolchain/quality/testing.md#arch-quality-testing) | 按[UI 验收用例](toolchain/quality/testing.md#arch-quality-ui-cases)先测单文件与多文件请求，接入发现后再测 `ink-test --ui --list`、诊断匹配和篡改期望后的失败。按[测试构建图](toolchain/workspace/scheduler.md#arch-workspace-test-graphs)复查集成包发现和测试依赖隔离，用[单测运行桩](toolchain/quality/testing.md#arch-quality-unit)与文档测试验证[进程调度与参数](toolchain/quality/testing.md#文档测试与进程验收)，对照普通构建检查仅测试导入的隔离 |
| 7.5 | 实现[分析服务](toolchain/ide/analysis.md#arch-ide-analysis)、[快照](toolchain/ide/analysis.md#arch-ide-snapshot-inputs)与 [`ink-lsp`](toolchain/ide/lsp.md#arch-ide-lsp) 的基础能力，为 8.1 准备代码操作接口 | 对照普通与测试工程图，覆盖跨包失效、取消、[文件访问授权变化](toolchain/ide/analysis.md#arch-ide-io-checks)、诊断、导航、补全、[签名与布局等悬停信息](toolchain/ide/lsp.md#协议能力与自定义扩展表)、签名帮助、重命名、格式化、非活跃区间和[坐标转换](toolchain/ide/lsp.md#文档坐标转换) |

**7.1–7.2 的依赖求解验收**　从成员直接声明开始，换成[工作区共享条目](toolchain/workspace/manifest.md#arch-workspace-shared-dependencies)，核对实际边、路径基准和冲突。加入[标准库依赖](toolchain/workspace/manifest.md#arch-workspace-std-dependencies)。在同一工程中切换构建、检查、测试与发布的求解请求，7.4 再从测试命令复跑，按[开发依赖](toolchain/workspace/manifest.md#arch-workspace-dev-dependencies)核对特性、锁定、指纹和发布清单。按[版本约束](toolchain/workspace/manifest.md#arch-workspace-version-req)测首次求解、加入候选、显式更新、无解、锁定与离线重建，8.5 接入远端后复跑。

**7.4 的工具链联调**　对同一包的[文档链接](toolchain/quality/docgen.md#arch-quality-doc-links)和[独立测试包](toolchain/quality/testing.md#独立测试包)保留各自的来源位置。更换构建代后复查签名索引和用例绑定。混合预期陷阱、普通失败和取消，按[测试事件](toolchain/quality/testing.md#测试进程事件)核对实际终止原因，交换完成顺序后复查[输出通道](toolchain/quality/testing.md#测试输出与捕获)和[批次状态](toolchain/diagnostics.md#arch-toolchain-cli-common)。

**7.2 的并行链接验收**　在启用内建 LLD 的配置下执行 `ink build --workspace -j 2 --linker lld --keep-going`。在两个任务到达调用器时同步，验证由两个独立子进程执行。另用干净目录复测，仅向其中一个任务的原生链接命令加入不存在的库，核对失败诊断归属和另一成员的动态库产物。再按[链接进程隔离](toolchain/driver/linker.md#arch-driver-lld-isolation)复验链接与代码生成交错及后续发射。

### 工作区的跨包修改

7.5 将[最小包用例](#最小包发布与消费)的 `m` 和消费方作为两个源码成员，复用 6.6 的入口。先在同一工程完成 [`ink check` 和 `ink run`](toolchain/workspace/scheduler.md#arch-workspace-cli)、测试发现和跨包导航。仅在上游将 `id` 改名并保存，消费方继续使用旧名。核对编辑器与重新检查都能定位失效的导入，构建失败时不运行旧产物。同步修改消费方及其测试后重跑，确认诊断消失、导航指向新声明且退出码与 6.6 一致。

**通过条件**　普通构建、测试发现、检查、格式化与编辑流程使用一致的工程输入。默认与自定义档案、依赖求解、真实 UI 发现、并发重排、整次取消、进程与工具隔离各自通过回归。对照[正文提取](toolchain/quality/docgen.md#arch-quality-docgen)复查悬停和文档测试的同源结果。

## 阶段 8 互操作与分发

按 [P2 与 P3](toolchain/README.md#arch-toolchain-roadmap)分开验收开发工具与分发。受控追加装载单独验证，沿用阶段 6 的工程源码，从首批开始重新组装供装载器管理的输入。

| 步骤 | 实施任务 | 同步验证 |
| --- | --- | --- |
| 8.1 | 实现 [`ink-lint`](toolchain/quality/lint.md#arch-quality-lint) 与[自动修复](toolchain/quality/lint.md#自动修复安全不变量fixitengine)，接通 [`textDocument/codeAction` 与高级查询](toolchain/ide/lsp.md#协议能力与自定义扩展表)。通过[独立迁移入口](toolchain/quality/lint.md#arch-quality-member-migration)接入[旧点号访问复核](sema/check.md#arch-sema-member-migration) | 复验[扩展规则清单与抑制](toolchain/quality/lint.md#arch-quality-lint)，验证 QuickFix、导入补全、编辑冲突与过期快照，复查展开、布局、HIR 和内联提示。迁移先用夹具测同名成员、实例冲突与 `p?.add(1)`。按[旧版绑定来源](sema/check.md#arch-sema-migration-input)验证缺失或过期时仅提示，再用固定旧分析器的真实快照验证跨实例试改和自动应用。只有合成记录时保留自动迁移待验 |
| 8.2 | 完成 [`ink-doc`](toolchain/quality/docgen.md#arch-quality-docgen) 和[调试器类型视图](toolchain/ecosystem/debug.md#arch-ecosystem-debug) | 比较源码与元数据生成的 API 视图，分开验收[正文链接检查](toolchain/quality/docgen.md#arch-quality-doc-links)的组件和 CLI。在目标调试器复验 6.6 的[最终调试产物](toolchain/ecosystem/debug.md#arch-ecosystem-debug-delivery) |
| 8.3 | 为 [`ink-ffi`](toolchain/ecosystem/ffigen.md#arch-ecosystem-ffigen) 先建最小导入目标，核验固定版本 `libclang` 的传递链接图。选取通过[隔离检查](toolchain/README.md#工具链模块依赖-dag严格无环)的公开前端组件，再实现双向绑定 | 在启用和关闭 Clang 的配置中检查链接图。用真实 C、C++ 使用方核对头文件、目标符号与导入诊断，复验 6.6 的 DLL 函数和数据 |
| 8.4 | 补齐 [RISC-V 外部 ABI](codegen/abi.md#arch-codegen-riscv-abi)，实现 [`inkup` 与多目标 Sysroot 管理](toolchain/ecosystem/debug.md#arch-ecosystem-inkup) | 先复验未支持配置的能力诊断，再按[目标原生工具链输入](toolchain/ecosystem/debug.md#arch-ecosystem-native-inputs)测试自动定位、禁用宿主回退、移走 CRT 后的诊断，比对 ABI 并交叉运行，按[目标发行清单](toolchain/ecosystem/debug.md#arch-ecosystem-sysroot-delivery)测干净安装、切换及消费包重建，复验真实辅助调用、缺库、缺入口和[上层库安装](toolchain/ecosystem/debug.md#arch-ecosystem-std-delivery) |
| 8.5 | 接入[远程仓库发布与获取](toolchain/workspace/scheduler.md#arch-workspace-remote-registry)，复用 7.1–7.2 的变体选择和打包 | 在隔离仓库验证同版追加变体、重复提交与拒绝覆盖。从空缓存获取、核验并链接完整闭包，断网后按锁定代重建，单列 7.2 的本地预演结果 |
| 8.6 | 先单独构建[进程级装载器](toolchain/driver/linker.md#arch-driver-managed-loader)，按[受控装载输入](toolchain/driver/linker.md#arch-driver-managed-load)在 Linux x86-64 上用 ELF PIC 目标组装 B 的完整闭包，从空注册表走通[首批装载](sema/emission.md#arch-sema-loaded-state)的核验、绑定、调度、重定位、启动与发布 | 检查不支持的输入在启动前失败，核对首批绑定、实际启动记录和退出登记。发布成功后通过 B 改写 `G[i32].s`，记录地址与新值 |
| 8.7 | 从首批已提交的状态建立[本批注册表](inkmeta/schema.md#arch-inkmeta-link)，联合核验新旧输入，复用 8.6 的装载流程追加 C | 按[装载器用例](sema/emission.md#arch-sema-loaded-state)验证 C 读到 B 改写后的值且地址相同，核对函数指针、运行时身份和共享实例的启动次数。另按[跨批用例](toolchain/driver/linker.md#arch-driver-managed-loader)测原驱动释放、清单换代、替换分配器和旧模块的新实例。加入定义冲突，确认核验失败时尚未重定位或运行本批用户代码 |
| 8.8 | 按[装载失败边界](../semantic/01-basic-concepts.md#basic-runtime-loading)实现准备失败回滚、启动失败处理和[正常退出清理](../semantic/01-basic-concepts.md#basic-global-init) | 按[装载器用例](sema/emission.md#arch-sema-loaded-state)检查追加准备失败后原环境不变且可重试。用独立进程验证两种用户初始化失败均终止进程，按[异常终止约定](../semantic/01-basic-concepts.md#basic-program-entry)核对清理边界。另在正常退出时核对两批的清理顺序与次数 |

### 跨目标交付

8.4 选用与宿主机器类型不同且有运行器的受支持目标，按[目标 C 运行库构建](toolchain/ecosystem/debug.md#arch-ecosystem-runtime-build)和[标准库发行构建](toolchain/driver/inkc.md#arch-driver-std-builder)生成独立发行物。在干净安装中重建[最小包用例](#最小包发布与消费)，移走 `m` 源码后按 6.6 的方式链接并运行消费包。比对退出码，检查实际链接输入均来自所选目标。换入不匹配的运行库复验拒绝路径，再切回宿主目标重建。

**通过条件**　按交付项分别验收。工具联调、跨目标运行、远程发布和装载器各自的集成测试通过后，才计为该项完成。按[装载器支持顺序](toolchain/driver/linker.md#arch-driver-managed-loader)在后续目标上分别重跑 8.6–8.8。目标环境不可用、旧版绑定缺失与语言设计未决分别记录。

## 协程的分阶段验收

以下任务穿插在现有阶段内。语法夹具、手工 HIR 和真实包分开记录。正式的协程泛型与执行器集成依赖阶段 4 至 6，不以早期夹具代替。

| 接入阶段 | 交付与复验 |
| --- | --- |
| 0 前端 | 按[词法规则](../Ink-Lexical-Rules.md#标识符与关键字)同步 `token.def`、分词和语法测试。按[解析器](frontend/parser.md#arch-frontend-parser)复验方法、局部声明、闭包、前缀优先级、生成器修饰顺序、`yield;`、`for await`、片段、未选分支和错误恢复，逐项核对 AST 起源 |
| 1–2 定型与生命周期 | 用最小的已绑定任务与生成器声明核对定型和 HIR，用独立后端输入核对分段 IR。覆盖[声明与等待](sema/check.md#arch-sema-async)、[生成器与取项](sema/check.md#arch-sema-generators)、[取消边](sema/flow.md#arch-sema-suspend)及[分段发射](codegen/emit.md#arch-codegen-async)。分别核对未启动丢弃、无等待体、立即完成、重复挂起、短路不进入、循环重入和每一挂起点取消的控制流与清理计划。比较引用结果的读写地点和直接返回局部的诊断，拒绝不可移动结果。分别检查空生成器、`yield await`、裸返回、同步析构和清理体中的非法挂起 |
| 2–3 原生调用 | 2.5 首次执行前链接[协程发射的测试驱动](runtime/README.md#协程发射的测试驱动)，逐轮运行上一组通过检查的可执行用例，语义反例只核对诊断。按[协程参数交接](codegen/abi.md#arch-codegen-task-abi)与[生成器表](codegen/abi.md#arch-codegen-generator-abi)核对直接和间接调用。3.3 接入虚调用，3.4 补闭包。为不可移动参数记录地址，让 `send(move(file), await getPort())` 分别立即完成、挂起后恢复、挂起后取消，记录交接次数与析构序列。另测跨段选址、匿名守卫、部分构造、临时数组和闭包环境。对[失效访问](../semantic/03-memory-and-ownership.md#escape-ub-contract)只验证约定的静态检查和可观察的寿命边界，不执行 UB 来断言结果 |
| 4–5 泛型与元编程 | 阶段 4 用测试声明验证泛型和元编程。5.4 按[定义包绑定](sema/session.md#arch-sema-task-items)准备真实任务和生成器源码，先检查 `std.task`，再按[包间依赖](toolchain/ecosystem/debug.md#arch-ecosystem-std-delivery)检查 `std.iter`。用[内存快照](#源码包的跨会话检查)重跑定型测试。覆盖别名、同名用户类型、`Task[void]`、可写及只读引用、接口视图、嵌套任务、非法生成器元素、签名淘汰与体内硬错误、`typeof` 和实际编译期调用、包装原体、接口兑现、[反射](../semantic/10-reflection.md#meta-reflect-signature)及[词法告警抑制](sema/diagnostics.md#arch-sema-lint-allow) |
| 6 发布与执行 | 6.2 用独立构造的[协程记录](inkmeta/schema.md#arch-inkmeta-async)验证往返，按[分层校验](inkmeta/schema.md#协程记录的分层校验)在 6.2 和 6.3 分别运行反例。6.5 准备[运行库入口](runtime/README.md#arch-runtime-task)。6.7 按[上层包批次](#正式工具链的分批验收)发布真实包并复跑元数据用例。仅链接正式运行库，由同步入口和宿主逐轮驱动分别完成[执行器集成](runtime/README.md#执行器集成)。移走依赖源码复验模板、同步转交、异步调用和跨包取项 |
| 7–8 工具与分发 | 对照 [HIR 快照](toolchain/inspect/meta.md#arch-inspect-hir-snapshots)、[IDE 结果](toolchain/ide/analysis.md#arch-ide-analysis)和[原生调试信息](toolchain/ecosystem/debug.md#arch-ecosystem-debug)。在不同指针宽度及调试和优化构建下复测帧地址、销毁次数、拒绝不兼容的包和 [C ABI 边界](../semantic/09-layout-and-ffi.md#layout-repr-c) |

## 验证与覆盖追踪

### 测试接入

| 时机 | 要纳入构建与回归的工作 |
| --- | --- |
| 新增目标时 | 依照[全局工程约定](README.md#全局工程实现契约)、[模块图](README.md#模块依赖-dag严格无环)及[工具链依赖图](toolchain/README.md#工具链模块依赖-dag严格无环)验证依赖和头文件。对编译 C++ 的自有实体目标接入[无异常配置](../../CMakeLists.txt)，纯接口目标通过独立消费者验证 |
| 新增用例时 | 在 [CTest 注册点](../../src/testcase/CMakeLists.txt)接入组件、源码、快照与进程用例，补齐 [`run_all_tests`](../../CMakeLists.txt) 对工具、生成对象和宿主程序的依赖。对照 `ctest -N` 清单，并用临时错误预期验证新增测试确实能失败 |
| 首次接入组件时 | 在 `src/testcase` 下按模块归置单测。分开保存 AST、[HIR](toolchain/inspect/meta.md#arch-inspect-hir-snapshots)、初始 LLVM IR 与优化后 IR 的快照，按[发射约束](codegen/emit.md#arch-codegen-functions)核对相关函数和指令 |
| 首次执行原生代码时 | 将触发陷阱、无副作用无限循环和退出析构的用例放入独立子进程。父进程记录进入测试点的信号、超时、终止原因和退出清理日志，按优化级别分别运行 |
| 扩展平台或依赖时 | 按[目标配置](codegen/README.md#构建系统与前序模块前置接口约定)列出宿主和交叉目标的 LLVM 后端、参考 Clang、Ink Sysroot、[原生工具链与运行器](toolchain/ecosystem/debug.md#arch-ecosystem-native-inputs)、[目标运行库的构建输入](toolchain/ecosystem/debug.md#arch-ecosystem-runtime-build)以及 LLD、Clang 组件开关。分别记录分类器测试、跨目标 IR 与符号比对、目标环境执行结果 |

### 诊断与语言覆盖

从阶段 0 起，按[稳定规则编号](../semantic/README.md#稳定规则编号约定)、文法产生式或诊断注册项关联实际测试。复用分册的验收场景，记录负责阶段、用例标识、检查层、目标配置、使用的测试桩或真实依赖、预期与实测结果。分册的[设计状态](../semantic/README.md#状态标记约定)与实现进度分别统计。

| 测试入口 | 验收依据 | 验收记录 |
| --- | --- | --- |
| 源码与 UI | [前端诊断](../../src/include/ink/core/diagnostic/diagnostic_user.def)、[语义诊断](sema/diagnostics.md#arch-sema-diagnostics)与[诊断验证协议](toolchain/quality/testing.md#arch-quality-verify) | 按特性落地时间增加正反例，阶段 5 对照语义结果，阶段 6 [按依赖分批](#正式工具链的分批验收)通过正式 `inkc --verify-diagnostics` 复跑适用项 |
| 组件故障注入和隔离进程 | [元数据诊断](inkmeta/format.md#arch-inkmeta-diagnostics)、[后端诊断](codegen/driver.md#arch-codegen-diagnostics)与[内部错误](sema/diagnostics.md#ice-诊断码表) | 记录故障位置、错误类别、终止路径及发布前后产物 |
| 实际工具进程 | [工具链诊断](toolchain/diagnostics.md#arch-toolchain-diagnostics)与[公共 CLI 契约](toolchain/diagnostics.md#arch-toolchain-cli-common) | 核对退出码、结构化输出、通道和文件副作用 |

在阶段 0 接入注册表与测试清单的差集检查。每阶段从设计分册的诊断注册表逐码对照实现和用例，将缺项分配到首次支持该特性的阶段。对照已登记、已注册到 CTest 和本次实际执行的用例。临时移除一项测试注册或跳过执行，确认能分别检出漏注册和未执行。

阶段退出前完成以下核对。

1. 分别报告单包、跨包、原生集成和追加装载的适用项、通过项、失败项与未验证项。对临时夹具注明正式复验步骤。未验证项注明缺少的目标环境、待决设计或其他原因及复验步骤，不计作通过。
2. 运行[格式检查](../../cmake/format_sources.py)和[文档检查](../README.md#差异与工具检查)，在实际配置的构建目录运行 `run_all_tests`，核对本阶段应测项和运行结果。

## 设计文档同步范围

在自举、模块解析和安装验收中交叉核对下列入口。

| 设计文档 | 联调检查 |
| --- | --- |
| [`basic-module-path`](../semantic/01-basic-concepts.md#basic-module-path) | 用该节的目录根、相对导入与越界用例核对[驱动登记的包身份](toolchain/driver/inkc.md#arch-driver-bootstrap-identity) |
| [`basic-prelude-builtin`](../semantic/01-basic-concepts.md#basic-prelude-builtin) | 逐次移除导入和直接依赖，分别复验名称查找和模块解析 |
| [上层标准库](../std/README.md#上层标准库) | 按根模块逐行核对[发行验收](toolchain/ecosystem/debug.md#arch-ecosystem-std-delivery)使用的包及接口 |

## 待决设计与后续验收

发行次版本与扩展位安排在 6.1 [格式定版](#格式定版)时确定，当前以[必需特性登记](inkmeta/format.md#必需特性登记)为准。

`[OPEN]` 下表只安排受影响的后续工作。设计进度在各自定义处维护，定案后回到对应阶段补实现和正式验收。

| 设计依据 | 需要回到的阶段与任务 |
| --- | --- |
| [独占拥有指针](../todo.md#独占拥有指针) | 上层标准库阶段评估，不作为协程阶段的前置依赖 |
| [`reflect-dynamic-type`](../semantic/10-reflection.md#reflect-dynamic-type) 及[相关议题](../semantic/10-reflection.md#4-运行期构造新类型) | 4、6、8　复查反射、持久化和运行时集成 |
