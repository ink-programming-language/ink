# ink

Ink 仓库包含编译器、运行库、标准库和工作区工具。阶段 0 至 8 的测试由 `run_all_tests` 统一接入。各阶段的交付范围、状态与待验收项见[实施路线图](docs/architecture/implementation-roadmap.md)，本轮代码审查的依赖与验收用例见[重构路线图](docs/architecture/refactoring-roadmap.md)。异构目标的对象检查与宿主原生执行分别验收。

历史精简前的快照保存在 [`saved-execution`](https://github.com/ink-programming-language/ink/tree/saved-execution) 分支（提交 `22c3946c4737a7942fc28ab7cfa6f78e6fa3bd31`），旧版命令行文档可查阅[原命令行接口](docs/command-line.md)。

## 前端规范与学习文档

- [循序渐进学习指南](docs/learn/README.md)（从入门到高级系统编程的 16 章教程）
- [词法规则](docs/Ink-Lexical-Rules.md)
- [预处理文法](docs/Ink-Preprocessor-Rules.bnf)
- [主语言文法](docs/Ink-grammar-Rules.bnf)
- [语义规范与规则索引](docs/semantic/README.md)
- [标准库](docs/std/README.md)
- 编译器架构　[架构总览](docs/architecture/README.md)、[分步实施路线图](docs/architecture/implementation-roadmap.md)、[前端（词法/预处理/语法）](docs/architecture/frontend/README.md)、[语义分析](docs/architecture/sema/README.md)、[高层语义 IR](docs/architecture/hir/README.md)、[包级语义元数据](docs/architecture/inkmeta/README.md)、[代码生成](docs/architecture/codegen/README.md)、[工具链](docs/architecture/toolchain/README.md)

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

自有 C/C++ 代码统一使用仓库 `.clang-format`。使用 Python 3.10+ 和 clang-format 19 或更新版本运行 `python cmake/format_sources.py` 格式化，或追加 `--check` 只检查；工具不在 PATH 时可指定 `--clang-format <可执行文件路径>`。格式化范围包括头文件和 `.def`，排除第三方依赖、构建产物及生成的数据片段。CMake 同样使用四空格缩进，完整命令保持在同一行。

项目自有 C++ 目标统一要求 C++23，编译器和标准库必须支持显式对象参数（deducing this）和 `std::forward_like`；配置阶段会编译探测这两个特性。语言标准通过目标级 `cxx_std_23` 声明，第三方目标保留各自的标准要求。CMake 会根据工具链选择标准选项；部分 CMake/MSVC 组合将 C++23 映射为 `/std:c++latest`。

`-DINK_BUILD_MODE=debug|development|shipping` 选择 Ink 构建模式，默认 `debug`。CMake 将 `src/include/ink/core/config.in` 配置为构建目录下的 `include/ink/core/config.h`，提供目标平台、指针大小、字节序、编译器身份与版本，以及互斥的 `INK_BUILD_DEBUG`、`INK_BUILD_DEVELOPMENT`、`INK_BUILD_SHIPPING` 宏。字节序由 `CMAKE_CXX_BYTE_ORDER` 自动检测，通过互斥的 `INK_PLATFORM_LITTLE_ENDIAN`、`INK_PLATFORM_BIG_ENDIAN` 表示；无法确定目标字节序时配置失败。所有布尔宏均定义为 `0` 或 `1`，使用 `#if` 判断。`ink::config` 将生成头目录传递给各模块；生成文件不写入源码树。

`core_define.h` 的 `INK_ENABLE_ASSERTIONS` 统一控制断言宏：`core_define.h` 提供零 `fmt` 依赖的 `INK_CHECK`、`INK_ENSURE`、`INK_ENSURE_ALWAYS`，按需包含 `core_define_fmt.h` 可获得带格式化消息的 `INK_CHECK_MSGF`、`INK_ENSURE_MSGF`、`INK_ENSURE_ALWAYS_MSGF`。Debug 和 Development 开启，Shipping 关闭。失败时先输出并刷新日志，再在附加了调试器时触发断点；继续执行后，`INK_CHECK*` 终止进程，`INK_ENSURE*` 返回 `false`。普通 `INK_ENSURE` 每个调用点仅报告和中断一次，`INK_ENSURE_ALWAYS` 和 `INK_ENSURE_ALWAYS_MSGF` 每次失败都报告和中断。Shipping 中 `INK_CHECK*` 不求值，`INK_ENSURE*` 保留条件求值，所有断言消息参数均不求值。`INK_PANIC` 始终终止。条件诊断宏为 `INK_REPORT_IF` 与 `INK_REPORT_ICE_IF`。Ink 模式独立于 `CMAKE_BUILD_TYPE`、`--config` 和 `NDEBUG`，不改变编译器优化或调试信息选项；例如 `cmake -S . -B build -DINK_BUILD_MODE=shipping` 配合 `cmake --build build --config Release` 选择 Shipping 行为和 Release 编译选项。多配置生成器的同一构建目录共用所选 Ink 模式，不同模式请使用不同构建目录。

`ink_tests` 覆盖 Core、Target 和前端。启用测试时需要 Python 3.10+。使用 CTest 3.21+ 运行 `cmake --build build --config Release --target run_all_tests`，由[覆盖检查脚本](cmake/check_stage0_coverage.py)核对源码声明、CTest 注册与本轮 JUnit 执行结果，并列出通过诊断断言的用例。保留的防御性 ICE 与正常源码触发分开报告。单独运行 CTest 时按需设置 `INK_TEST_DIAGNOSTIC_COVERAGE=1` 采集断言记录。

运行 `python cmake/check_docs.py` 可检查文法引用、终结符对齐、语义规则编号及 `docs/` 下的链接和锚点。该检查不会对示例执行语义分析。

配置阶段始终执行[前端依赖检查](docs/architecture/frontend/README.md#arch-frontend-boundary)覆盖编译目标和纯接口目标（不依赖 `BUILD_TESTING`），启用 `BUILD_TESTING` 时同步补充测试目标与源码级边界检查。可单独运行 `ctest --test-dir build -C Release -R FrontendDependencyBoundaryTest --output-on-failure`。

LLVM/Clang 固定版本为 22.1.8。`ink::lexical` 隔离封装 Clang 的 `UnicodeCharSets.h` 与 utf8proc 2.9.0（Unicode 15.1）的 NFC 校验，供 `ink::frontend`（连同 LLVM 支持库的 Unicode 名称接口）与轻量工具链共用。spdlog 1.17.0 负责所有自有 C++ 文本输出。所有自有 C++ 编译目标在目标级关闭异常。

Core 的公共头文件按职责放在 `src/include/ink/core` 下的 `support`、`source`、`name`、`numeric`、`diagnostic` 和 `config` 子目录，实现和测试在各自的 Core 目录中按相同职责组织；构建仍使用单个 `ink::core` 库，公共命名空间仍为 `ink::core`。`diagnostic/diagnostic.h` 定义诊断数据和元数据接口，参数 schema 与 traits、构造器、消费接口、引擎和格式化器分别位于 `diagnostic_traits.h`、`diagnostic_builder.h`、`diagnostic_consumer.h`、`diagnostic_engine.h` 和 `diagnostic_formatter.h`，调用方按需包含。

Core 的资源限制和默认配置见 [config.def](src/include/ink/core/config/config.def)。内部编译错误经 spdlog 输出后触发 panic，普通源码错误通过诊断引擎报告。

Core 配置 `InkVersion` 的默认值为 `0.0.3`，可在请求级经 `resolveRequestConfig()` 按显式覆写、`INK_VERSION` 与默认值解析校验。预处理条件中的 [`ink.version`](docs/semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 取自调用方创建的环境；[`PreprocessorStandardOptions::InkVersion`](src/include/ink/frontend/preprocessor/preprocessor.h) 复用 `core::DefaultInkVersion`（来自 [config.def](src/include/ink/core/config/config.def)），不会自动读取运行时环境变量。

`ink::frontend` 是 C++23 静态库，提供共享上下文、词法分析、条件预处理、语法分析与 AST。公共接口位于 [src/include/ink/frontend](src/include/ink/frontend)，实现位于 [src/lib/frontend](src/lib/frontend)。词法测试用辅助函数将 `char8_t` UTF-8 字面量显式转换为字节字符串，与其他前端测试链接同一套库。

成对的 const／非 const 访问器使用 C++23 显式对象参数合并定义，保持原来的引用、指针和只读节点数组返回类型。值成员直接通过 `Self` 访问；借用引用和指针指向的对象使用 `std::forward_like<decltype(Self) &>` 传播只读属性，并保持右值调用仍返回借用的左值引用或指针。所有借用结果仍受原对象及底层存储的生命周期约束。

`frontend::FrontendContext` 直接借用 `core::SourceManager` 和 `core::DiagnosticEngine`，二者必须比上下文存活更久。

Target 模块提供目标平台描述，头文件位于 `src/include/ink/target`，实现位于 `src/lib/target`（编译为静态库 `ink::target`）。`target::TargetContext`、`target::PointerWidth` 和 `target::ByteOrder` 定义在 `ink/target/target_context.h` 中；`TargetContext` 保存指针宽度、字节序及标量对齐信息。`native()` 返回宿主目标。自定义目标用 `tryCreate()` 创建，校验失败时返回 `TargetValidationError`。已知架构可推导指针宽度，`TargetArch::Unknown` 必须显式提供宽度。

`NamePool::instance()` 提供进程共享的名称池，以不析构的进程级静态实例持有全部驻留拼写。`NAME_None` 与默认构造的 `Name{}` 相等，索引均为 `Name::InvalidIndex`，表示无效句柄；空字符串不会注册，查找未命中的名称返回该无效句柄。名称池不预注册字符串 `"None"`，该字符串可作为普通名称注册。并发访问与视图的有效期见[名称驻留与并发访问](docs/architecture/frontend/README.md#arch-frontend-name-pool)。

`core::IntegerBits` 保存固定宽度的多字位模式，声明位于 `src/include/ink/core/numeric/integer_bits.h`。有效位宽为 1 至 `IntegerBits::MaxBitWidth`（2²³），所有位宽都允许；该上限约束编译器存储资源，不表示后端或外部 ABI 已支持这些类型。`words()` 按数值位次从低到高返回只读的 64 位字，最高字超出位宽的位始终为零，与宿主及目标字节序无关。`fromWords()` 允许补齐高零和忽略额外高零，但拒绝任何非零越界位；`fromUnsigned()`、`fromSigned()` 检查宿主整数是否适合所选位宽，失败返回 `std::nullopt`。`zeroExtend()`、`signExtend()` 和 `truncate()` 显式改变位宽，`negated()` 保留位宽并按补码取负；这些是数值基础操作，没有接入源码隐式转换或常量折叠。`tryGetUInt64()`、`tryGetInt64()` 在不能精确表示时返回 `std::nullopt`，不会丢弃高位。

## 安装与独立验证

### 一键从源码构建并安装

提供跨平台一键源码安装脚本，自动完成子模块检查、构建完整工具链与运行库、安装 `COMPONENT ink`、执行 `ink-std-build` 生成预编译标准库 Sysroot、注册 `inkup default`、配置 `PATH` / `INK_HOME` 环境变量以及端到端编译运行验证：

- **Windows（PowerShell）**：

```powershell
powershell -ExecutionPolicy Bypass -File scripts/install-from-source.ps1
```

- **Linux / macOS（Bash）**：

```bash
./scripts/install-from-source.sh
```

常用参数：`--prefix <DIR>` / `-Prefix <DIR>` 指定自定义安装目录，`--ink-home <DIR>` / `-InkHome <DIR>` 覆盖 `INK_HOME`，`--no-path` / `-NoPath` 跳过环境变量写入，`--without-lld` / `-DisableLld` 关闭内置 LLD worker，`--uninstall` / `-Uninstall` 卸载并清理环境变量。

### 预编译二进制安装包（GitHub Releases）

[发布工作流](.github/workflows/release.yml)支持在推送标签（如 `v0.0.3`）或手动触发 `workflow_dispatch` 时，自动构建、端到端验证并发布各平台直接可执行安装包，下载运行即可完成工具链、标准库、运行库、调试视图、TextMate 语法与环境变量安装：

- **Windows (x64)**：`ink-0.0.3-x86_64-pc-windows-msvc-setup.exe`（图形化安装器，使用 `/CURRENTUSER /VERYSILENT /SUPPRESSMSGBOXES /NORESTART` 可为当前用户静默安装，支持从系统应用列表卸载）及便携版 `.zip`（内置 `install.cmd` / `install.ps1` / `uninstall.ps1`）。
- **macOS (arm64 / x64)**：`ink-0.0.3-<triple>.pkg`（双击原生安装器，安装至 `/Library/Ink` 并写入 `/etc/paths.d/ink`）、用户级自解压安装器 `ink-0.0.3-<triple>-installer.run` 及便携版 `.tar.gz`。
- **Linux (x64 / arm64)**：自解压安装器 `ink-0.0.3-<triple>-installer.run`（`chmod +x` 后直接运行，安装至 `~/.ink` 并配置 shell 环境变量与 `inkup default`）及便携版 `.tar.gz`。
- 随发布同时生成 `SHA256SUMS.txt` 与 `release-manifest.json`。

### 手动安装与独立验证

从既有构建目录手动安装全部自有组件（工具、运行库、头文件、标准库源码、调试脚本、TextMate 语法）并构建 Sysroot：

```powershell
$Prefix = Join-Path $PWD "build/installed"
cmake --build build --config Release --target ink_toolchain
cmake --install build --config Release --component ink --prefix "$Prefix"
& "$Prefix/bin/ink-std-build.exe" --manifest "$Prefix/share/ink/std/std_build_manifest.json" --sysroot-out "$Prefix/lib/ink/sysroot" --runtime-lib "$Prefix/lib/ink_runtime.lib"
```

也可直接调用 [打包脚本](scripts/package_release.py) 执行 `stage`、`package`、`verify` 与 `manifest`。可选工具按[工具目标清单](src/tools/CMakeLists.txt)安装。验证安装时使用空目录、清除当前进程中的 `INK_SYSROOT`，再通过安装目录的 `bin/ink` 或 `bin/inkc` 编译并执行消费程序。各目标的核验方式见[平台与交付](docs/architecture/toolchain/ecosystem/debug.md)。

[TextMate 依赖检查](editors/textmate/package.json)使用同目录锁文件。在 `editors/textmate` 下运行 `npm ci --ignore-scripts` 和 `npm test`，验证正则引擎、Wasm 加载与 `syntaxes/ink.tmLanguage.json` 词法高亮规则（此项未覆盖完整编辑器扩展打包）。
