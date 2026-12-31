# `ink-doc` API 文档生成器

- **源码路径**：`src/include/ink/toolchain/docgen/`（`doc_model.h`、`doc_builder.h`、`doc_renderer.h`）、`src/lib/toolchain/docgen/`、`src/tools/ink-doc/`

---

### arch-quality-docgen

**双源文档模型构建、正文提取与多格式渲染** `[DONE]`

## 核心能力与数据来源

`ink::docgen` 直接消费语义分析结果（[`SemaSession`](../../sema/session.md#arch-sema-session)）或无源码依赖包（[`PackageMetadataStore`](../../inkmeta/schema.md#arch-inkmeta-reuse)），保证文档中的类型签名、泛型 `where` 约束、`interface` 实现关系、可见 `extend` 扩展方法、已物化的 `comptime const` 值以及目标布局（`size`/`align`/`#[repr("C")]`/`#[packed]`）与编译器判定完全一致，不依赖正则解析源码。

`DocCommentExtractor` 按[文档注释](../../../Ink-Lexical-Rules.md#31-文档注释)将[行注释范围](../../frontend/tokenizer.md#arch-frontend-line-comments)与当前解析单元的声明首部、前导属性范围匹配。用原文核对间隔，按 `SourceId` 与声明节点记录归属。仅对本轮保留的声明通过 `DefId` 关联原始节点，不按符号名或相邻声明猜测。同一次分析的正文以 LF 连接各行，模型的 `DocMarkdown`、[悬停](../ide/analysis.md#arch-ide-analysis)和[文档测试](testing.md#文档测试与进程验收)读取同一结果。

源码调用方将当前不可变快照中的 `SourceManager` 与每个解析单元的 `DocSourceInput` 交给提取器。构造前若缺少所需的注释表则重新收集。所有借用的范围与原文覆盖本次分析的寿命。`buildFromSession` 须有对应提取器，缺少输入不能当成零条正文。无源码包由 `buildFromMetadata` 构建索引和签名，可通过 `PublishedDocs` 另行传入带正文的文档模型。只在包构建代与[声明身份](../../inkmeta/schema.md#arch-inkmeta-identity)匹配时关联外部正文。没有匹配的数据时，仅交付可恢复的信息。

## 命令行语法与参数表

> 公共选项见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；工作区选择参数沿用 [`arch-workspace-cli`](../workspace/scheduler.md#arch-workspace-cli)，使用[工作区特性求值](../workspace/manifest.md#arch-workspace-features)的结果。目标与独立编译的特性选项沿用 [`arch-driver-inkc`](../driver/inkc.md#arch-driver-inkc)。

```text
ink-doc [OPTIONS]
```

| 参数 | 说明 |
| --- | --- |
| `-o <DIR>` / `--out-dir <DIR>` | 文档输出目录（默认 `<target-dir>/doc`） |
| `--format <html\|markdown\|json>` | 输出静态 HTML 站点（含离线搜索索引 JSON）、Markdown 分页或机器可读 JSON 模型 |
| `--no-deps` | 仅生成所选工作区成员包文档，跳过第三方依赖包 |
| `--document-private-items` | 将 `private` 声明纳入输出（供内部代码库审计） |
| `--base-url <URL>` / `--extern-html-root-url <PKG=URL>` | 配置站点基址与外部依赖包的跨站点文档链接前缀 |
| `--check-links` | 按[正文覆盖与链接验收](#arch-quality-doc-links)检查明确标出的跨符号引用与覆盖范围 |
| `--open` | 渲染完成后以系统默认浏览器打开入口页 |

### arch-quality-doc-links

**正文覆盖与链接验收** `[DONE]`

提取器与包模型共用 `DocBody`。找到原始声明并有附着时记为 `Present`，即使注释文本为空。已核对原始声明且没有附着时记为 `Absent`。无法取得原始声明、缺少已核验的外部正文或无法确认其覆盖范围时记为 `Unavailable`。无源码模式仅凭空串不能推断 `Absent`。模型构建使用 `extractDocBody`。只需要正文时调用 `extractDocMarkdown` 读取同一结果，`Present` 返回文本，另外两种情况返回 `std::nullopt`。

从源码提取时在 `DocBody::OriginalLines` 为每一行记录去掉注释标记后的原文字节范围，用 `OriginalSource` 保存对应的本次会话来源，包括空行，按行号对应 LF 分隔的正文。文档内的 UTF-8 范围按此表定位原文，不以拼接文本的偏移直接访问源文件。[文档测试](testing.md#独立测试包)保留该对应关系。跨包时不序列化本地 `SourceId`，只在能还原来源时关联原文。

在本次选中范围内将 `Unavailable` 的声明键写入 `UnverifiedItems`，将已解析的跨符号引用按正文范围和目标声明完整键记录，重载不得只凭同一展示名合并。`--check-links` 对不可核验范围报告覆盖缺口，不能把该范围标为已通过，也不能把缺正文误报为已确认的断链。

1. 从 Markdown 解析后的链接目标识别 `ink:` 前缀，只把该前缀后的内容作为符号引用。普通相对 URL、行内代码及代码围栏中的链接样文本不进入检查。写作 `ink:路径` 或 `ink:路径?sig=完整签名`。路径使用点分名称。签名用 UTF-8 百分号编码，按字节解码一次，`+` 保持原义。
2. 在注释所附声明的定义域按[名称查找](../../../semantic/01-basic-concepts.md#basic-prelude-builtin)取得可见候选。跨包路径须以完整规范模块名起头，按[导入与可见性](../../../semantic/01-basic-concepts.md#basic-module-path)核验。重载须带 `sig`，解码值与目标索引中的 `RenderedSignature` 全文逐字节比对。完整索引下语法无效、不可见、缺少必需签名或最终匹配数不是一项，均按无效链接处理。不得取第一个同名项。
3. 链接跨站时，前缀只决定站点地址，符号校验使用目标包、构建代和声明键匹配的完整索引。`DocBuildOptions::TargetIndexes` 由调用者从同批包的索引或已核验的外部文档模型构造，先建索引再校验正文。`--no-deps` 不生成依赖页，仍需能核对被引用的目标。只有 URL、缺失索引或无法恢复定义域时，将引用的来源键、正文范围和缺口原因记录为未核验。
4. 显式请求 `--check-links` 时，对已确定的无效引用报告 [`INK-L0006`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)，对所选范围内无法核验的正文或引用报告 [`INK-L0012`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)。两种结果均进入[批次归并](../diagnostics.md#arch-toolchain-cli-common)。`Absent` 表示已核验没有正文，不计作覆盖缺口。未请求严格检查时保留模型中的未核验信息。`buildFromSession` 和 `buildFromMetadata` 在可建模时交付模型，由调用者汇总模型中的断链及未核验记录，不能用第一处缺口跳过其余检查。

例如普通目标 `m.f` 不检查，`ink:m.f` 在可见的两个重载间不能唯一定位。若其中一项的完整签名为 `func f(x: i32) -> i32`，使用 `ink:m.f?sig=func%20f%28x%3A%20i32%29%20-%3E%20i32` 核对唯一命中。依次移走目标索引、恢复索引并删除目标，区分未核验和断链。

以[词法示例](../../../Ink-Lexical-Rules.md#31-文档注释)为输入，向正文加入指向另一可见声明的 `ink:` 链接和一个[显式测试片段](testing.md#独立测试包)。设置 `DocBuildOptions::CheckCrossLinks` 并调用 `buildFromSession`，核对链接目标、悬停正文和片段归属。只改目标名使其悬空，核对 [`--check-links`](#命令行语法与参数表) 报 [`INK-L0006`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l) 并按约定退出。改插空行和普通注释，检查不再产生该附着。另测字符串内的 `///`、被裁剪分支和注释同文的两个重载。只有索引与签名时不能把零引用计为断链检查通过。

## 核心类与核心接口

```cpp
namespace ink::toolchain::docgen
{
    enum class DocOutputFormat : std::uint8_t
    {
        Html,
        Markdown,
        Json,
    };

    enum class DocBodyStatus : std::uint8_t
    {
        Present,
        Absent,
        Unavailable,
    };

    struct DocBody
    {
            DocBodyStatus Status = DocBodyStatus::Unavailable;
            std::string Markdown;
            std::optional<core::SourceId> OriginalSource;
            std::vector<core::SourceRange> OriginalLines;
    };

    struct ResolvedDocLink
    {
            core::SourceRange MarkdownSpan;
            std::string TargetDeclKeyBytes;
    };

    struct UnverifiedDocLink
    {
            core::SourceRange MarkdownSpan;
            std::string Reason;
    };

    struct DocItemEntry
    {
            std::string StableDeclKeyBytes;
            std::string CanonicalPath;
            std::string DisplayName;
            sema::SemDeclKind Kind = sema::SemDeclKind::Function;
            frontend::ast::VisibilityKind Visibility = frontend::ast::VisibilityKind::Default;
            std::string RenderedSignature;
            DocBody DocMarkdown;
            std::vector<ResolvedDocLink> ResolvedLinks;
            std::vector<UnverifiedDocLink> UnverifiedLinks;
            std::vector<core::SourceRange> InvalidLinks;
            std::vector<std::string> ImplementedInterfaces;
            std::vector<std::string> VisibleExtendMethods;
            std::optional<std::uint64_t> ByteSize;
            std::optional<std::uint64_t> ByteAlign;
            std::optional<std::string> ComptimeValueText;
            bool IsComptimeOnly = false;
            bool IsDeprecated = false;
    };

    struct DocPackageModel
    {
            std::optional<std::array<std::uint8_t, 16>> BuildUuid;
            std::string PackageName;
            std::string SemVer;
            std::string TargetTriple;
            std::vector<DocItemEntry> Items; // 按规范模块路径与展开序确定性排序
            std::vector<std::string> UnverifiedItems;
    };

    struct DocBuildOptions
    {
            bool IncludePrivateItems = false;
            bool CheckCrossLinks = false;
            std::unordered_map<std::string, std::string> ExternHtmlRootUrls;
            std::span<const DocPackageModel> TargetIndexes;
    };

    struct DocSourceInput
    {
            core::SourceId Source;
            std::span<const core::SourceRange> LineComments;
    };

    class DocCommentExtractor final
    {
        public:
            DocCommentExtractor(const core::SourceManager& Sources, std::span<const DocSourceInput> Inputs);
            DocBody extractDocBody(const sema::SemaSession& Session, hir::DefId DeclDef) const;
            std::optional<std::string> extractDocMarkdown(const sema::SemaSession& Session, hir::DefId DeclDef) const;

        private:
            const core::SourceManager& Sources;
            std::span<const DocSourceInput> Inputs;
    };

    class DocModelBuilder final
    {
        public:
            explicit DocModelBuilder(const DocCommentExtractor* Extractor = nullptr);

            std::expected<DocPackageModel, core::Diagnostic> buildFromSession(sema::SemaSession& Session, std::span<const sema::ModuleId> Modules, const DocBuildOptions& Options);
            std::expected<DocPackageModel, core::Diagnostic> buildFromMetadata(inkmeta::PackageMetadataStore& Store, const DocBuildOptions& Options, const DocPackageModel* PublishedDocs = nullptr);

        private:
            const DocCommentExtractor* Extractor = nullptr;
    };

    class DocRenderer
    {
        public:
            virtual ~DocRenderer() = default;
            virtual std::expected<void, core::Diagnostic> render(std::span<const DocPackageModel> Packages, std::string_view OutputDir, std::string_view BaseUrl) const = 0;
    };
} // namespace ink::toolchain::docgen
```
