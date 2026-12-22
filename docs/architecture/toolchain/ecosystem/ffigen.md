# `ink-ffi` C/C++ 双向绑定生成工具

- **源码路径**：`src/include/ink/toolchain/ffigen/`（`c_header_exporter.h`、`clang_header_importer.h`）、`src/lib/toolchain/ffigen/`、`src/tools/ink-ffi/`

---

### arch-ecosystem-ffigen

**Ink 导出 C 头文件（`CHeaderExporter`）与 C 头文件导入 Ink 绑定（`ClangHeaderImporter`）** `[DONE]`

FFI 安全类型边界、布局规则、调用约定与外部符号修饰分别以 [`layout-repr-c`](../../../semantic/09-layout-and-ffi.md#layout-repr-c)、[`ffi-abi`](../../../semantic/09-layout-and-ffi.md#ffi-abi) 与 [`ffi-link-symbol`](../../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 为唯一事实来源（SSOT）；本节仅定义双向代码生成器的映射与接口。

## 正向导出：Ink → C11 / C++17 头文件（`export-header`）

直接读取目标包的 `.inkmeta`（无需重新编译或保留源码）：

1. **导出范围**。从[逐声明链接记录](../../inkmeta/schema.md#arch-inkmeta-link)选择目标包的公开外部声明及全部显式导出，按拓扑序补齐签名引用的 C 布局结构体、联合体、枚举和不透明类型。普通公开 Ink 定义不能仅凭可见性成为 C 入口。所选函数及回调须有可表达的目标 C 系调用约定，默认 Ink 调用约定没有隐式 C 包装。全局数据按[变量链接 ABI](../../../semantic/09-layout-and-ffi.md#ffi-link-symbol)单独检查类型、只读性、对齐与名字，生成外部声明，避免在头中定义存储。
2. **精确类型与布局映射**：
   - 定宽标量映射为 `<stdint.h>` / `<stdbool.h>` / `<stddef.h>` 对应类型（`char` → `uint32_t`，`isize`/`usize` → `ptrdiff_t`/`size_t`）；
   - 打包属性按目标处理。C++17 把 `alignas(N)` 放在类关键字之后。C11 不在独立的 `struct` 声明前加 `_Alignas`。仅在成员对齐能保持整个布局时对成员使用 `_Alignas(N)`，否则选用目标明确支持的类型属性；
   - 非默认调用约定（含显式 `cdecl`）按目标生成对应编译器属性宏；
   - 依据 [`ConcreteTypeLayout`](../../inkmeta/schema.md#arch-inkmeta-container) 核对目标方言下的大小、对齐、字段偏移与[物理传参分类](../../codegen/abi.md#目标-abi-分类结果)。关闭静态断言也不豁免生成器检查。仅对完整定义发射断言，跳过不透明声明。
3. **链接名核对**。由记录取得最终目标符号，选择可表示的基础标识符。例如 `#[linkExport("other")]` 的 C 函数可直接声明为 `other`，不得再次修饰记录中的最终名字。C++17 将函数和数据声明置于 `extern "C" { ... }` 中，`--namespace` 仅包裹声明作用域。对非法标识符、关键字或同名冲突，只有目标方言具有可验证的符号别名机制时才使用无冲突标识符并显式绑定原符号。按目标声明重算物理签名和最终链接名，逐字节核对。所选项不满足导出条件或无法证明一致时，报 [`INK-L0007`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)，不交付残缺头文件。

验收在库外分别编译 C11 和带 `--namespace api` 的 C++17 使用方，对函数及变量取址并让引用留在目标文件中。比对未定义符号和发布记录，覆盖显式改名、平台前缀和约定后缀。ELF 下 `namespace api { extern "C" { int first(void); } }` 应引用 `first`。另测默认 Ink 函数和目标无法表示的别名，均在头文件生成阶段失败。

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
- 先按目标 Clang AST 解析 `RecordDecl`、`EnumDecl`、`TypedefDecl`、`FunctionDecl` 与 `VarDecl`，解析失败报 [`INK-L0008`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)。形参数组使用 C 已调整后的真实参数类型。按筛选结果追踪签名所需的完整类型依赖，保留调用约定和符号身份。
- 含位域、无法安全映射或命中 `--opaque-type` 的记录，以[`ffi-link-symbol`](../../../semantic/09-layout-and-ffi.md#ffi-link-symbol)检查每个使用位置。沿别名、嵌套字段、数组元素、全局、函数与回调的形参和返回类型传播需要完整布局的约束，合法的不透明指针处停止。可表示项生成对应的 `#[repr("C")]`、`#[abi("C")]`、`#[linkImport]` 和不透明声明。
- 请求中存在不可表示的使用时，报 [`INK-L0011`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)，列出从选中符号到不支持字段的路径，禁止交付不完整文件或把按值接口改为传指针。例如 `struct Bits { unsigned a:1; };` 的指针接口可单独导入，但同时选择 `void use(struct Bits b);` 时须拒绝此次生成。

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
| | `-- <CLANG_ARGS...>` | 透传给 Clang 预处理/解析器的 `-I`、`-D`、`-isystem` 等参数 |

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
