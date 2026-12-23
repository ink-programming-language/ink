# `ink-ffi` C/C++ 双向绑定生成工具

- **源码路径**：`src/include/ink/toolchain/ffigen/`（`c_header_exporter.h`、`clang_header_importer.h`）、`src/lib/toolchain/ffigen/`、`src/tools/ink-ffi/`

---

### arch-ecosystem-ffigen

**Ink 导出 C 头文件（`CHeaderExporter`）与 C 头文件导入 Ink 绑定（`ClangHeaderImporter`）** `[DONE]`

FFI 安全类型边界、布局规则、调用约定与外部符号修饰分别以 [`layout-repr-c`](../../../semantic/09-layout-and-ffi.md#layout-repr-c)、[`ffi-abi`](../../../semantic/09-layout-and-ffi.md#ffi-abi) 与 [`ffi-link-symbol`](../../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 为唯一事实来源（SSOT）；本节仅定义双向代码生成器的映射与接口。

## 正向导出：Ink → C11 / C++17 头文件（`export-header`）

直接读取目标包的 `.inkmeta`（无需重新编译或保留源码）：

1. **导出范围**。从[逐声明链接记录](../../inkmeta/schema.md#arch-inkmeta-link)选择目标包的公开外部声明及全部显式导出，收集签名引用的 C 布局结构体、联合体、枚举和不透明类型。普通公开 Ink 定义不能仅凭可见性成为 C 入口。所选函数及回调须有可表达的目标 C 系调用约定，默认 Ink 调用约定没有隐式 C 包装。全局数据按[变量链接 ABI](../../../semantic/09-layout-and-ffi.md#ffi-link-symbol)单独检查类型、只读性、对齐与名字，生成外部声明，避免在头中定义存储。
   - 按[FFI 资格](../../../semantic/09-layout-and-ffi.md#layout-repr-c)筛选后，以完整类型身份对引用图去重。为可前置声明的结构体和联合体确定稳定的标签名，先生成声明。把每个使用点对目标方言的需求分成只需声明与必须已有完整定义两类。指向结构体的普通指针可引用前置声明，按值字段和数组元素依赖完整定义。
   - 仅按完整定义依赖排序。回调类型、别名与枚举的声明在首次使用前按方言要求插入，必要时使用已声明的标签表示引用。不透明项只发声明，无法表达的依赖按下文导出失败处理。
2. **精确类型与布局映射**：
   - 定宽标量映射为 `<stdint.h>` / `<stdbool.h>` / `<stddef.h>` 对应类型（`char` → `uint32_t`，`isize`/`usize` → `ptrdiff_t`/`size_t`）；
   - 打包属性按目标处理。C++17 把 `alignas(N)` 放在类关键字之后。C11 不在独立的 `struct` 声明前加 `_Alignas`。仅在成员对齐能保持整个布局时对成员使用 `_Alignas(N)`，否则选用目标明确支持的类型属性；
   - 非默认调用约定（含显式 `cdecl`）按目标生成对应编译器属性宏；
   - 依据 [`ConcreteTypeLayout`](../../inkmeta/schema.md#arch-inkmeta-container) 核对目标方言下的大小、对齐、字段偏移与[物理传参分类](../../codegen/abi.md#目标-abi-分类结果)。关闭静态断言也不豁免生成器检查。仅对完整定义发射断言，跳过不透明声明。
3. **链接名核对**。由记录取得最终目标符号，选择可表示的基础标识符。例如 `#[linkExport("other")]` 的 C 函数可直接声明为 `other`，不得再次修饰记录中的最终名字。C++17 将函数和数据声明置于 `extern "C" { ... }` 中，`--namespace` 仅包裹声明作用域。对非法标识符、关键字或同名冲突，只有目标方言具有可验证的符号别名机制时才使用无冲突标识符并显式绑定原符号。按目标声明重算物理签名和最终链接名，逐字节核对。所选项不满足导出条件或无法证明一致时，报 [`INK-L0007`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)，不交付残缺头文件。
4. **Windows 消费端**。验证[同一接口的静态与 DLL 交付](../../codegen/emit.md#arch-codegen-coff-dll)。生成的头文件把外部函数和数据声明的导入修饰留给消费端可配置的宏，普通链接展开为空，使用 DLL 时展开为 `__declspec(dllimport)`。分别用 C 和 C++ 消费端核对数据读写、函数调用与导出表。

验收在库外分别编译 C11 和带 `--namespace api` 的 C++17 使用方，对函数及变量取址并让引用留在目标文件中。按目标导入方式比对引用和发布记录，DLL 间接引用与普通直接引用分别验证，覆盖显式改名、平台前缀和约定后缀。ELF 下 `namespace api { extern "C" { int first(void); } }` 应引用 `first`。另测默认 Ink 函数和目标无法表示的别名，均在头文件生成阶段失败。

另从[递归 Node 示例](../../../semantic/09-layout-and-ffi.md#layout-repr-c)生成两种头文件，再验证两个结构体通过指针互引、一个结构体持有接收自身指针的回调、一个按值嵌入另一个。确认前置声明齐全，大小及偏移断言位于定义之后。

以大小、对齐均为 16 且唯一字段 `m` 偏移为 0 的布局为例，以下为两种独立的输出。其他字段按相同方式逐个检查偏移。

```c
#include <stddef.h>
struct T { _Alignas(16) int m; };
_Static_assert(sizeof(struct T) == 16, "size");
_Static_assert(_Alignof(struct T) == 16, "alignment");
_Static_assert(offsetof(struct T, m) == 0, "offset");
```

```cpp
#include <cstddef>
struct alignas(16) T { int m; };
static_assert(sizeof(T) == 16, "size");
static_assert(alignof(T) == 16, "alignment");
static_assert(offsetof(T, m) == 0, "offset");
```

## 反向导入：C 头文件 → Ink 声明模块（`import-header`）

- 复用仓库已固定版本的 Clang 22.1.8（`src/third_party/llvm/clang`）。
- **私有头依赖约束**：遵守[仓库协作规范](../../../../AGENTS.md)的 Unicode/Clang 依赖约定，`ClangHeaderImporter` **只能调用 Clang 公开接口（`libclang` C API 或 `clang/include/` 公开 AST 头文件）**，严禁扩大对 `clang/lib` 私有头的依赖。
- 用[统一目标解析](../driver/inkc.md#arch-driver-target-sysroot)的结果配置 Clang。`HeaderImportOptions::ClangArgs` 由 [CLI 透传](../diagnostics.md#响应文件与参数透传)，在 Clang 处理其选项和间接输入后核对最终生效的架构、目标环境、ABI 标志、指针宽度及端序。透传项不得改写有效 Ink 目标，目标冲突按[目标诊断](../diagnostics.md#驱动与链接诊断码表-ink-d)处理。
- 按目标 Clang AST 解析 `RecordDecl`、`EnumDecl`、`TypedefDecl`、`FunctionDecl` 与 `VarDecl`，解析失败报 [`INK-L0008`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)。形参数组使用 C 已调整后的真实参数类型。按筛选结果追踪签名所需的完整类型依赖，保留调用约定和符号身份。
- 含位域、无法安全映射或命中 `--opaque-type` 的记录，以[`ffi-link-symbol`](../../../semantic/09-layout-and-ffi.md#ffi-link-symbol)检查每个使用位置。沿别名、嵌套字段、数组元素、全局、函数与回调的形参和返回类型传播需要完整布局的约束，合法的不透明指针处停止。可表示项生成对应的 `#[repr("C")]`、`#[abi("C")]`、`#[linkImport]` 和不透明声明。 对 DLL 来源，按[原生提供者](../../codegen/emit.md#arch-codegen-coff-dll)核对生成声明及目标符号，导入库和提供方式留在工程配置中。
- 交付前以 Clang 实际声明和记录布局为对照，逐项复算生成声明的尺寸、对齐、字段偏移、枚举表示、全局读写属性和平台最终符号。用[目标 ABI 分类器](../../codegen/abi.md#目标-abi-分类结果)核对两侧函数及回调的调用约定和物理传递方式。影响打包或枚举宽度的选项按实际结果校验，不能仅依参数拼写判断。
- 无法证明一致时按不可表示处理。请求中存在不可表示的使用时，报 [`INK-L0011`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)，列出从选中符号到不支持字段的路径，禁止交付不完整文件或把按值接口改为传指针。例如 `struct Bits { unsigned a:1; };` 的指针接口可单独导入，但同时选择 `void use(struct Bits b);` 时须拒绝此次生成。

回归时对同一头文件仅改变宏或搜索路径，检查选中声明仍按实际布局导入。再用与目标冲突的位宽选项，以及使按值结构体无法保持原布局的打包选项，区分目标冲突、解析失败与映射失败。

## 命令行语法与参数表

> 公共选项（含 `@<FILE>`）见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；目标三元组参数沿用 [`arch-driver-target-sysroot`](../driver/inkc.md#arch-driver-target-sysroot)。

```text
ink-ffi export-header --meta <PKG.inkmeta> -o <OUT.h> [OPTIONS]
ink-ffi import-header <INPUT.h> -o <OUT.ink> [OPTIONS] [-- CLANG_ARGS...]
```

| 子命令 | 参数 | 说明 |
| --- | --- | --- |
| `export-header` | `--meta <PATH>`、`--with-dep <PKG=PATH>...` | 目标包及其依赖 `.inkmeta` 清单 |
| | `-o <OUT.h>`、`--lang <c11\|cpp17>`、`--guard <MACRO>`、`--namespace <NS>` | 输出路径、C/C++ 语言方言、头文件保护宏与 C++ 命名空间 |
| | `--emit-static-asserts` / `--no-static-asserts` | 是否发射尺寸、对齐与字段偏移静态断言（默认开启） |
| `import-header` | `<INPUT.h>`、`-o <OUT.ink>`、`--target <TRIPLE>` | 输入 C 头文件、目标 Ink 文件与目标平台 |
| | `--allowlist-func <REGEX>`、`--allowlist-type <REGEX>`、`--allowlist-var <REGEX>`、`--blocklist-item <REGEX>` | 符号导入过滤正则（避免将整套系统头全部展开） |
| | `--opaque-type <REGEX>` | 强制将匹配的类型声明为不透明 FFI 类型 |
| | `-- <CLANG_ARGS...>` | 向 Clang 传递 `-I`、`-D`、`-isystem` 等参数，适用[反向导入的目标核对](#arch-ecosystem-ffigen) |

## 核心类与核心接口

```cpp
namespace ink::ffigen
{
    enum class ExportLanguage : std::uint8_t
    {
        C11,
        Cpp17,
    };

    struct HeaderExportOptions
    {
            ExportLanguage Language = ExportLanguage::C11;
            std::optional<std::string> IncludeGuardMacro;
            std::optional<std::string> CppNamespace;
            bool EmitStaticLayoutAsserts = true;
    };

    struct HeaderImportOptions
    {
            driver::TargetSpecRequest TargetSpec;
            std::vector<std::string> AllowlistFunctions;
            std::vector<std::string> AllowlistTypes;
            std::vector<std::string> AllowlistVars;
            std::vector<std::string> BlocklistItems;
            std::vector<std::string> OpaqueTypes;
            std::vector<std::string> ClangArgs;
    };

    class CHeaderExporter final
    {
        public:
            static std::expected<std::string, core::Diagnostic> exportHeader(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore, const target::TargetContext& Target, const HeaderExportOptions& Options);
    };

    class ClangHeaderImporter final
    {
        public:
            static std::expected<std::string, core::Diagnostic> importHeader(std::string_view HeaderPath, const HeaderImportOptions& Options);
    };
} // namespace ink::ffigen
```
