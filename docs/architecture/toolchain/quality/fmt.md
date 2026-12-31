# `ink-fmt` 保真源码格式化器

- **源码路径**：`src/include/ink/toolchain/fmt/`（`format_config.h`、`doc_ir.h`、`source_formatter.h`）、`src/lib/toolchain/fmt/`、`src/tools/ink-fmt/`

---

### arch-quality-fmt

**无损 Trivia 排版、`#if` 与 `quote` 保真及 `SourceFormatter`** `[DONE]`

## 无损前提与词法安全守卫

标准编译路径的 [`Tokenizer`](../../frontend/tokenizer.md#arch-frontend-tokenizer) 跳过注释与空白，[`Preprocessor`](../../frontend/preprocessor.md#arch-frontend-preprocessor) 裁剪未命中的 `#if` 分支，因此格式化器**不得**直接打印编译期 AST，而必须满足以下不变量：

1. **无损 Trivia 收集**：启用 [前置 Trivia 模式](../README.md#arch-toolchain-prereqs)，保留所有空白、物理换行、行注释与块注释的精确字节区间，构建轻量 CST 挂载前导/尾随注释。改写校验还须按[文档注释](../../../Ink-Lexical-Rules.md#31-文档注释)核对改写前后各组正文及其声明归属，包含原来未附着的组。
2. **条件块与残缺片段**：按[预处理文法](../../../Ink-Preprocessor-Rules.bnf)的 `CondSection` 和 `CondExpr` 识别指令层级，保留全部分支，不求值条件。每个分支可只贡献语法片段。仅在能证明各出口与后续语法上下文兼容时重排。遇到未配对括号、跨分支定界或无法证明安全的情况，原样保留覆盖相关指令与相邻定界符的最小安全区间，必要时保留整份文件。
3. **严格维持词法相邻性契约**：依据[词法接口契约](../../../Ink-Lexical-Rules.md#12-与预处理器及主文法的词法接口契约)，禁止在 `&&`、`?.`、`!in`、`!is`、`$(`、`$#(`、`${`、`$$(`、`$$#(` 与 `from .. import` 相对点号之间插入或合并空白，防止格式化后改变 Token 切分。对相同的一元正负号另按 [`op-prefix-signs`](../../../semantic/05-expressions-and-flow.md#op-prefix-signs) 保持两个前缀的相邻关系。用 `- -x` 和 `--x` 验证即使 Token 序列相同也不能相互改写。
4. **原样保护字面量与 `quote` 内部边界**：多行字符串（`"""..."""`、`r"""..."""`）内容与行续行转义绝不重排缩进；无法按主文法解析的 `quote` 原始片段保留相对空白与注释，避免破坏卫生/插值语法。
5. **改写校验**。空白编辑逐分支重分词，核对 Token 种类、原文、顺序和受约束的相邻关系。仅在普通区间允许下列两类有记录的变换。校验器先对原 Token 流应用已证明的变换，再与实际输出逐项比较。按[类型身份中的位置项](../../../semantic/09-layout-and-ffi.md#ffi-type-key)检查裁剪前的 Token 序号，连同后续源码与非活跃分支中可能贡献位置项的引入及展开 Token 一并核对，不能只比较改写列表的局部语法树。保护区、`quote`、条件指令及分支内部均禁用这两类变换，编辑不得跨越边界。
   - `SortImports` 只排列完整连续、无注释和属性、无别名且绑定根互异的顶层直接导入。按路径字节序排列整条声明，验证原声明一一对应、内部 Token 不变，且不影响[导入绑定](../../../semantic/01-basic-concepts.md#basic-module-path)和[初始化顺序](../../../semantic/01-basic-concepts.md#basic-init-order)。例如普通区间的 `import z; import a;` 可交换，移入 `#if` 后保序。
   - `TrailingCommaMultiline` 只在[文法](../../../Ink-grammar-Rules.bnf)允许可选尾逗号的非空多行列表末项后补一个缺失的逗号。重解析须仍选中同一产生式分支，忽略该逗号及位置后语法树相同。验收选择函数末尾的普通调用 `ArgumentList`，分别测试无尾逗号、已有尾逗号和 `quote` 中的同形片段。若补入逗号会改变后续 Lambda 引入 Token 的序号，则保留原列表。
6. 无法证明等价时撤销对应编辑。未命中分支的孤立 `)` 和跨 `#endif` 配对的括号均走保真回退。确定存在的词法错误、条件指令结构错误或不依赖分支选择即可判定的不可恢复语法错误才拒绝改写并报 [`INK-L0002`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)。

## 命令行语法与参数表

> 公共选项（`-h`/`--help`、`-V`/`--version`、`-v`/`--verbose`、`--error-format`、`--color`）与退出码见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)。经 `ink fmt` 调用时由上层按[工作区成员选择](../workspace/manifest.md#工作区成员选择)提供源码列表。`ink fmt` 的例外是未给出选择参数时取全部成员。

```text
ink-fmt [OPTIONS] [FILES_OR_DIRS...]
```

| 参数 | 说明 |
| --- | --- |
| `--check` | 仅检查格式是否符合规范，不改写磁盘；存在任意差异报 [`INK-L0001`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l) |
| `--diff` | 输出 Unified Diff 至 stdout，不改写磁盘 |
| `--stdin` | 从 stdin 读取 UTF-8 源码并将格式化结果写至 stdout（适合编辑器集成） |
| `--config <PATH>` | 显式指定配置文件（默认自目标文件向上查找 `.inkfmt.toml`） |
| `--range <START_LINE:END_LINE>` | 仅格式化指定闭区间行（主要供 [`ink-lsp`](../ide/lsp.md#arch-ide-lsp) `rangeFormatting` 调用） |
| `--indent-width <N>` / `--max-width <N>` / `--brace-style <same-line\|allman>` | 临时覆盖常用风格选项 |

## 核心类与核心接口

```cpp
namespace ink::toolchain::fmt
{
    enum class BraceStyle : std::uint8_t
    {
        SameLine,
        Allman,
    };

    enum class NewlineStyle : std::uint8_t
    {
        Preserve,
        Lf,
        Crlf,
    };

    struct FormatConfig
    {
            std::uint32_t IndentWidth = 4;
            std::uint32_t MaxLineWidth = 100;
            bool UseTabs = false;
            BraceStyle Braces = BraceStyle::SameLine;
            NewlineStyle Newlines = NewlineStyle::Lf;
            bool SortImports = true;
            bool TrailingCommaMultiline = true;
            std::vector<std::string> ExcludeGlobs;
    };

    struct FormatResult
    {
            bool Succeeded = false;
            bool Changed = false;
            std::string FormattedUtf8;
            std::vector<core::TextEdit> Edits; // 最小非重叠增量编辑列表，供 LSP 与 --diff 复用
    };

    // Wadler-Lindig 代数文档中间表示（Group / Concat / Line / HardLine / Indent / Text）。
    class DocIrBuilder final
    {
        public:
            std::string render(std::uint32_t MaxLineWidth, std::uint32_t IndentWidth, bool UseTabs) const;
    };

    class SourceFormatter final
    {
        public:
            explicit SourceFormatter(FormatConfig Config);

            static std::expected<FormatConfig, core::Diagnostic> loadConfig(std::string_view ConfigPath);
            FormatResult formatSource(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics, core::SourceId Source, std::optional<core::SourceRange> RestrictRange = std::nullopt) const;

        private:
            FormatConfig Config;
    };
} // namespace ink::toolchain::fmt
```
