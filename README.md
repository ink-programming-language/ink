# ink

当前主干已实现 Core、目标平台描述、词法分析、条件预处理、语法分析和 AST 构建。前端库可解析源码，`inkc` 目前只执行词法检查。语义分析和从 Ink 源码到执行的完整流程仍待实现。

VM 支持逻辑模块、链接、指令编码、镜像校验与发射、加载和现有指令集的执行；LLVM InkVM 后端可将 LLVM IR 降低为 VM 模块。

精简前的完整主干保存在 [`saved-execution`](https://github.com/ink-programming-language/ink/tree/saved-execution) 分支，快照提交为 `22c3946c4737a7942fc28ab7cfa6f78e6fa3bd31`。原有 semantic 实现、IR、execution、ABI、LLVM backend、inkc 及其测试和文档可在该分支查看。

## 前端规范

- [词法规则](docs/Ink-Lexical-Rules.md)
- [预处理文法](docs/Ink-Preprocessor-Rules.bnf)
- [主语言文法](docs/Ink-grammar-Rules.bnf)
- [语义规范与规则索引](docs/semantic/README.md)
- [标准库](docs/std/README.md)
- 编译器架构　[词法分析](docs/architecture/tokenizer.md)、[语法分析](docs/architecture/parser.md)、[语义分析](docs/architecture/semantic.md)、[高层语义 IR](docs/architecture/hir.md)、[编译期求值](docs/architecture/comptime.md)、[包级语义元数据](docs/architecture/inkmeta.md)、[元数据容器格式](docs/architecture/inkmeta-format.md)、[代码生成](docs/architecture/codegen.md)

[命令行接口](docs/command-line.md)列出各工具接受的输入、选项和退出码。

## 构建与测试

初始化固定版本的第三方依赖：

```powershell
git submodule update --init --recursive
```

使用 Visual Studio 2022 构建并运行全部启用的测试：

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

使用其他生成器时可按工具链调整生成参数；单配置生成器使用 `-DCMAKE_BUILD_TYPE=Release`，运行 CTest 时可省略 `-C Release`。

自有 C/C++ 代码统一使用仓库 `.clang-format`，与 `dispatch.cpp` 的 CLion 格式一致。使用 Python 3.10+ 和 clang-format 19 或更新版本运行 `python cmake/format_sources.py` 格式化，或追加 `--check` 只检查；工具不在 PATH 时可指定 `--clang-format <可执行文件路径>`。格式化范围包括头文件和 `.def`，排除第三方依赖、构建产物及生成的数据片段。CMake 同样使用四空格缩进，完整命令保持在同一行。

项目自有 C++ 目标统一要求 C++23，编译器和标准库必须支持显式对象参数（deducing this）和 `std::forward_like`；配置阶段会编译探测这两个特性。语言标准通过目标级 `cxx_std_23` 声明，第三方目标保留各自的标准要求。CMake 会根据工具链选择标准选项；部分 CMake/MSVC 组合将 C++23 映射为 `/std:c++latest`。

`-DINK_BUILD_MODE=debug|development|shipping` 选择 Ink 构建模式，默认 `debug`。CMake 将 `src/include/ink/core/config.in` 配置为构建目录下的 `include/ink/core/config.h`，提供目标平台、指针大小、字节序、编译器身份与版本，以及互斥的 `INK_BUILD_DEBUG`、`INK_BUILD_DEVELOPMENT`、`INK_BUILD_SHIPPING` 宏。字节序由 `CMAKE_CXX_BYTE_ORDER` 自动检测，通过互斥的 `INK_PLATFORM_LITTLE_ENDIAN`、`INK_PLATFORM_BIG_ENDIAN` 表示；无法确定目标字节序时配置失败。所有布尔宏均定义为 `0` 或 `1`，使用 `#if` 判断。`ink::config` 将生成头目录传递给各模块；生成文件不写入源码树。

`core_define.h` 的 `INK_ENABLE_ASSERTIONS` 统一控制八个断言宏：`check`、`checkMsgf`、`checkAlways`、`checkAlwaysMsgf`、`ensure`、`ensureMsgf`、`ensureAlways`、`ensureAlwaysMsgf`。check 和 ensure 采用对称的 `xxx`、`xxxMsgf`、`xxxAlways`、`xxxAlwaysMsgf` 命名。Debug 和 Development 开启，Shipping 关闭。失败时先输出并刷新日志，再在附加了调试器时触发断点；继续执行后，check 终止进程，ensure 返回 `false`。普通 ensure 每个调用点仅报告和中断一次，`ensureAlways` 和 `ensureAlwaysMsgf` 每次失败都报告和中断；check 每次失败都会终止，因此它的 Always 版本与对应普通版本行为相同。Shipping 中 check 不求值，ensure 保留条件求值，所有断言消息参数均不求值。`panic` 始终终止。Ink 模式独立于 `CMAKE_BUILD_TYPE`、`--config` 和 `NDEBUG`，不改变编译器优化或调试信息选项；例如 `cmake -S . -B build -DINK_BUILD_MODE=shipping` 配合 `cmake --build build --config Release` 选择 Shipping 行为和 Release 编译选项。多配置生成器的同一构建目录共用所选 Ink 模式，不同模式请使用不同构建目录。

`ink_tests` 覆盖 Core、词法分析、预处理、语法分析、VM 和 LLVM InkVM 后端。构建该目标时还会构建 `inkc`、`ink-tokenize` 和 `ink-interpreter`，CTest 会运行这些工具的进程测试。可用 `cmake --build build --config Release --target run_all_tests` 构建并运行全部启用的测试。

运行 `python cmake/check_docs.py` 可检查文法引用、终结符对齐、语义规则编号及 `docs/` 下的链接和锚点。该检查不会对示例执行语义分析。

启用 `BUILD_TESTING` 时，配置阶段检查 Frontend/Core 的 CMake 目标依赖，CTest 的 `FrontendDependencyBoundaryTest` 检查对应源码和头文件，禁止引入 IR、VM 或 Semantic。源码检查使用轻量文本匹配，覆盖 include 和命名空间引用；可单独运行 `ctest --test-dir build -C Release -R FrontendDependencyBoundaryTest --output-on-failure`。

LLVM/Clang 固定版本为 22.1.8。tokenizer 直接使用 Clang 的 `UnicodeCharSets.h` 和 LLVM 支持库的 Unicode 接口。NFC 校验使用 utf8proc 2.9.0 的 Unicode 15.1 实现。spdlog 1.17.0 负责所有自有 C++ 文本输出。各命令行工具自行配置输出。`inkc` 和 `ink-tokenize` 使用 cxxopts 3.3.1 解析参数，`ink-interpreter` 使用 LLVM CommandLine。`inkc` 和 `ink-tokenize` 暂不转换命令行参数和路径的 UTF-8 编码。所有自有 C++ 编译目标在目标级关闭异常。

Core 的公共头文件按职责放在 `src/include/ink/core` 下的 `support`、`source`、`name`、`numeric`、`diagnostic` 和 `config` 子目录，实现和测试在各自的 Core 目录中按相同职责组织；构建仍使用单个 `ink::core` 库，公共命名空间仍为 `ink::core`。`diagnostic/diagnostic.h` 定义诊断数据和元数据接口，参数 schema 与 traits、构造器、消费接口、引擎和格式化器分别位于 `diagnostic_traits.h`、`diagnostic_builder.h`、`diagnostic_consumer.h`、`diagnostic_engine.h` 和 `diagnostic_formatter.h`，调用方按需包含。

Core 的资源限制和默认配置见 [config.def](src/include/ink/core/config/config.def)。内部编译错误经 spdlog 输出后触发 panic，普通源码错误通过诊断引擎报告。

工具配置 `InkVersion` 的默认值为 `0.0.1`，可由 `INK_VERSION` 覆盖。预处理条件中的 [`ink.version`](docs/semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 取自调用方创建的环境。[`PreprocessorEnvironment::createStandard`](src/include/ink/frontend/preprocessor/preprocessor.h) 省略版本参数时使用 `0.1.0`，不会自动读取工具配置。

`ink::frontend` 是 C++23 静态库，提供共享上下文、词法分析、条件预处理、语法分析与 AST。公共接口位于 [src/include/ink/frontend](src/include/ink/frontend)，实现位于 [src/lib/frontend](src/lib/frontend)。词法测试用辅助函数将 `char8_t` UTF-8 字面量显式转换为字节字符串，与其他前端测试链接同一套库。

VM 后端由独立的 `ink::vm` 库提供，链接 `ink::core` 和 VM 运行时库 `ink::vm_runtime`，命名空间为 `ink::vm`。VM 运行时链接独立桩库 `ink::runtime_stub`，Windows 平台桩仅在 Windows 目标构建和链接，详见 [VM 运行时](docs/VM-Runtime.md)。头文件、实现和测试分别位于 `src/include/ink/backend/vm`、`src/lib/backend/vm` 和 `src/testcase/backend/vm`。`module` 目录提供 `MachineModule`、`MachineFunction`、`MachineBasicBlock` 的所有权结构，`MachineInstructionBuilder` 按操作数类型创建并插入具体 VM 指令；模块与函数还提供常量、全局数据和栈帧布局描述，详见 [VM 内存模型与指令构建](docs/VM-Module.md)。`serialization` 目录提供模块文本序列化和反序列化，目前为临时实现，后续需要迭代为正式版，见 [TODO](docs/todo.md)。`opcode.def` 统一定义操作码、`r/m/i/b` 逻辑操作数形式和指令类别，`register.def` 为 BP、SP、PC、ZERO 定义独立编号。强类型指令模型提供 ADD、四种无条件跳转、显式比较条件跳转、CALL 及 RET；`jmp` 引用同一函数的基本块，`jmpi` 使用 PC 相对立即位移，`jmpr` 使用寄存器目标，`jmpm` 从内存读取目标。条件跳转在一条指令内比较两个显式来源并跳转，例如 `je64mib [bp + 16], 42, done`；提供 8/16/32/64 位的内存／内存及内存／立即数形式，区分有符号和无符号关系，不保存隐式比较状态。`AddressOperand` 支持寄存器或符号相对内存地址，`ImmediateOperand` 支持数值或符号地址加偏移；文本用 `[@name]` 表示内存访问，用 `@name` 表示地址值。`linker` 目录的 `ModuleLinker` 已实现强符号、Local/External、显式外部声明、严格符号解析和深克隆，将多个 `MachineModule` 合并为一个独立拥有全部节点的逻辑模块，详见 [VM 模块链接器](docs/VM-Linker.md)。

`executable` 目录保存镜像字节、入口、统一动态导入符号、导出符号与八字节地址重定位记录，并提供结构校验。VM 镜像固定使用小端序；`DynamicImportSymbol` 保存待加载解析的符号 `Name`，动态导入按名称去重。镜像结构和校验见 [VM 可执行镜像模型](docs/VM-Executable.md)，编码方案见 [VM 指令编码格式讨论稿](docs/VM-Instruction-Format.md)。指令编码、镜像布局与发射、加载器及当前指令集的执行均已实现。镜像磁盘读写、公共指令解码器、通用 native adapter 和 lowering 仍待实现。运行时约定见 [VM 运行时设计讨论稿](docs/VM-Runtime.md)。

VM 函数的参数槽、返回槽、可变参数调用预留区和 CALL/RET 流程见 [VM 调用约定](docs/VM-Calling-Convention.md)。

成对的 const／非 const 访问器使用 C++23 显式对象参数合并定义，保持原来的引用、指针和只读节点数组返回类型。值成员直接通过 `Self` 访问；借用引用和指针指向的对象使用 `std::forward_like<decltype(Self) &>` 传播只读属性，并保持右值调用仍返回借用的左值引用或指针。所有借用结果仍受原对象及底层存储的生命周期约束。

`frontend::FrontendContext` 直接借用 `core::SourceManager` 和 `core::DiagnosticEngine`，二者必须比上下文存活更久；tokenizer 使用这些服务而不依赖工具层。现有工具和测试各自拥有服务实例，以保持编译会话之间的源码和诊断隔离。

[`inkc::CompilationContext`](src/tools/inkc/compilation_context.h) 是 `inkc` 私有的编译会话，拥有目标描述、源码管理器和诊断引擎。库和测试不依赖此类型。

Target 目录提供目标平台描述，头文件位于 `src/include/ink/target`。`target::TargetContext`、`target::PointerWidth` 和 `target::ByteOrder` 定义在 `ink/target/target_context.h` 中；`TargetContext` 保存指针宽度、字节序及标量对齐信息，`native()` 返回宿主目标。inkc 私有的 `CompilationContext` 保存这一描述。

Core 的 `Singleton<T>` 提供按需初始化的单例基类；派生类将构造、析构函数设为私有，并声明 `Singleton<T>` 为友元。`NamePool::instance()` 提供进程共享的名称池，名称句柄和字符串视图在池增长时保持有效。`NAME_None` 与默认构造的 `Name{}` 相等，索引均为 `Name::InvalidIndex`，表示无效句柄；空字符串不会注册，查找未命中的名称返回该无效句柄。名称池不预注册字符串 `"None"`，该字符串可作为普通名称注册。名称池操作需要调用方进行并发同步。

`core::IntegerBits` 保存固定宽度的多字位模式，声明位于 `src/include/ink/core/numeric/integer_bits.h`。有效位宽为 1 至 `IntegerBits::MaxBitWidth`（2²³），所有位宽都允许；该上限约束编译器存储资源，不表示后端或外部 ABI 已支持这些类型。`words()` 按数值位次从低到高返回只读的 64 位字，最高字超出位宽的位始终为零，与宿主及目标字节序无关。`fromWords()` 允许补齐高零和忽略额外高零，但拒绝任何非零越界位；`fromUnsigned()`、`fromSigned()` 检查宿主整数是否适合所选位宽，失败返回 `std::nullopt`。`zeroExtend()`、`signExtend()` 和 `truncate()` 显式改变位宽，`negated()` 保留位宽并按补码取负；这些是数值基础操作，没有接入源码隐式转换或常量折叠。`tryGetUInt64()`、`tryGetInt64()` 在不能精确表示时返回 `std::nullopt`，不会丢弃高位。
