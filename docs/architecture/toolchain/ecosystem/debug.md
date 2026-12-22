# 调试信息发射、调试器视图与 `inkup` 工具链管理

- **源码路径**：`src/include/ink/codegen/debug_info_emitter.h`（代码生成前置扩展）、`share/ink/debug/`（`ink_lldb.py`、`ink_gdb.py`、`ink.natvis`）、`src/include/ink/toolchain/manager/`、`src/lib/toolchain/manager/`、`src/tools/inkup/`

---

### arch-ecosystem-debug

**DWARF / CodeView 调试信息规划与调试器 Pretty-Printers** `[DONE]`

Ink 不另造独立操作系统调试器，而是通过“标准原生调试符号 + Ink ABI 视图脚本”无缝集成 LLDB、GDB 与 Visual Studio / WinDbg：

## 1. `ink::codegen::DebugInfoEmitter`（代码生成前置扩展）

读取 [`PackageBuildOptions.DebugInfo`](../../codegen/driver.md#arch-codegen-driver)，在 `FunctionEmitter` 与 `GlobalDataEmitter` 中经 LLVM `llvm::DIBuilder` 发射调试元数据：

- **目标格式自动选择**：ELF / Mach-O 目标发射 DWARF v5；Windows MSVC COFF 目标发射 CodeView（供 `lld-link`/`link.exe` 生成 `.pdb`）。
- **等级划分**：
  - `None`：不发射调试元数据；
  - `LineTables`：仅发射编译单元、子程序与指令行号表（供崩溃栈与采样剖析器定位，零类型调试体积开销）；
  - `Full`：完整发射所有具体类型、字段偏移、局部变量、参数、命名空间/模块路径及 `DeclOrigin` 源码位置（展开生成节点同时保留调用点内联链 `DILocation::InlinedAt`）。
- **与优化护栏兼容**：调试元数据指令不改变 [无异常函数降低](../../codegen/emit.md#arch-codegen-functions) 的控制流与浮点收缩契约。

## 2. 调试器类型视图脚本（`share/ink/debug/`）

视图脚本严格遵循 [`layout-pointer-abi`](../../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的内存布局契约，不重复定义 ABI 位布局：

| Ink 运行期表示 | 视图脚本展示逻辑 |
| --- | --- |
| `string` | 读取双槽 `{data, taggedLen}`：提取最高位区分 `[static]`/`[heap]`，按低位字节长度解码 UTF-8 文本预览 |
| `slice[T]` / `mut_slice[T]` | 读取 `{data, count}` 并按连续元素展开视图（上限保护防大数组拖慢调试器） |
| `optional[T]` | 读取内部状态位，无值显示 `none`，有值直接展示内嵌载荷 |
| `*Interface` / `&Interface` | 展示 `data_ptr`，并沿 `vtable_ptr->type_desc_ptr` 解析具体动态类型名称 |
| Ink ABI `func` | 展示 `vtable_ptr->invoker_fn` 反修饰名与闭包存储摘要 |
| `std` 集合（`List` / `Map` / `Set`） | 展开逻辑元素数量、容量与条目列表 |

---

### arch-ecosystem-inkup

**`inkup` 多版本工具链与交叉编译 Sysroot 管理器** `[DONE]`

`inkup` 面向多版本工具链切换与开箱即用的交叉编译，目录默认位于 `$INK_HOME`（未设置时取宿主用户目录 `~/.ink`）：

```text
$INK_HOME/
├── settings.toml                          # 默认工具链与目录覆写配置
├── toolchains/<version>-<host_triple>/
│   ├── bin/{ink,inkc,ink-link,ink-meta,ink-lsp,ink-fmt,...}
│   ├── lib/ink/sysroot/<target_triple>/   # 与 SysrootLocator 约定完全一致
│   └── share/ink/debug/
└── overrides.toml                         # 目录级工具链绑定
```

## 命令行语法与参数表

> 公共选项见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；执行失败统一报 [`INK-L0010`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)（退出码 `2`）。

```text
inkup <toolchain|target|component|override|show|which> [OPTIONS]
```

| 子命令 | 参数 | 说明 |
| --- | --- | --- |
| `inkup toolchain install <VER>` / `uninstall <VER>` / `list` | `--profile <minimal\|default\|complete>`、`--no-self-update` | 安装、卸载或列出本地工具链发行版（安装前强制校验清单 `SHA-256`） |
| `inkup default <VER>` | — | 切换全局默认工具链 |
| `inkup override set <VER>` / `unset` / `list` | `--path <DIR>` | 绑定指定项目目录使用的工具链版本 |
| `inkup target add <TRIPLE>` / `remove <TRIPLE>` / `list` | `--toolchain <VER>`、`--installed` | 安装或移除指定目标的预编译 `std.builtin`/`std.core`/`ink::runtime` Sysroot |
| `inkup component add <NAME>` / `remove <NAME>` / `list` | `--toolchain <VER>` | 管理可选组件（`ink-lsp`、`ink-fmt`、`ink-lint`、`ink-doc`、`ink-ffi`） |
| `inkup show` / `inkup which <TOOL>` | — | 打印当前生效工具链、已安装目标列表或解析出的实际工具二进制路径 |

## 核心类与核心接口

```cpp
namespace ink::toolchain_mgr
{
    struct InstalledToolchain
    {
            std::string Name;
            core::Version InkVersion = core::Version(0, 1, 0);
            std::string HostTriple;
            std::string InstallDir;
            std::vector<std::string> InstalledTargetTriples;
            std::vector<std::string> InstalledComponents;
    };

    struct ToolchainSelection
    {
            std::string ActiveToolchainName;
            std::string Reason; // "env:INK_TOOLCHAIN" | "override:<dir>" | "default"
            std::string BinDir;
    };

    class ToolchainRegistry final
    {
        public:
            explicit ToolchainRegistry(std::string InkHomeDir);

            std::expected<std::vector<InstalledToolchain>, core::Diagnostic> listInstalled() const;
            std::expected<ToolchainSelection, core::Diagnostic> resolveActiveToolchain(std::string_view WorkingDir) const;
            std::expected<void, core::Diagnostic> setDefault(std::string_view ToolchainName);
            std::expected<void, core::Diagnostic> setDirectoryOverride(std::string_view Directory, std::string_view ToolchainName);
            std::expected<void, core::Diagnostic> removeDirectoryOverride(std::string_view Directory);

        private:
            std::string InkHomeDir;
    };

    class SysrootInstaller final
    {
        public:
            explicit SysrootInstaller(ToolchainRegistry& Registry);

            std::expected<void, core::Diagnostic> installTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple, std::string_view ArchivePathOrUrl, std::span<const std::uint8_t, 32> ExpectedSha256);
            std::expected<void, core::Diagnostic> removeTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple);

        private:
            ToolchainRegistry& Registry;
    };
} // namespace ink::toolchain_mgr
```
