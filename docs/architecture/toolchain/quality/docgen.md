# `ink-doc` API 文档生成器

- **源码路径**：`src/include/ink/toolchain/docgen/`（`doc_model.h`、`doc_builder.h`、`doc_renderer.h`）、`src/lib/toolchain/docgen/`、`src/tools/ink-doc/`

---

### arch-quality-docgen

**双源文档模型构建、多格式渲染与 `[OPEN]` 文档注释接入点** `[PARTIAL]`

## 核心能力与数据来源

`ink::docgen` 直接消费语义分析结果（[`SemaSession`](../../sema/session.md#arch-sema-session)）或无源码依赖包（[`PackageMetadataStore`](../../inkmeta/schema.md#arch-inkmeta-reuse)），保证文档中的类型签名、泛型 `where` 约束、`interface` 实现关系、可见 `extend` 扩展方法、已物化的 `comptime const` 值以及目标布局（`size`/`align`/`#[repr("C")]`/`#[packed]`）与编译器判定完全一致，不依赖正则解析源码。

> [!NOTE]
> **显式留白 `[OPEN]`**：[词法规则](../../../Ink-Lexical-Rules.md#3-注释)当前尚未定义专用文档注释 Token 或内置文档属性。本架构通过抽象接口 `DocCommentExtractor` 解耦文档正文来源（未来可接 Trivia 注释提取或 `#[doc(...)]` 属性提取），在文档注释语法定稿前，模型构建器仍可无文档正文地输出完整 API 索引与签名。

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
| `--check-links` | 严格校验文档正文中的跨符号引用；发现悬空引用报 [`INK-L0006`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)（退出码 `1`） |
| `--open` | 渲染完成后以系统默认浏览器打开入口页 |

## 核心类与核心接口

```cpp
namespace ink::docgen
{
    enum class DocOutputFormat : std::uint8_t
    {
        Html,
        Markdown,
        Json,
    };

    struct DocItemEntry
    {
            std::string CanonicalPath;
            std::string DisplayName;
            sema::SemDeclKind Kind = sema::SemDeclKind::Function;
            frontend::ast::VisibilityKind Visibility = frontend::ast::VisibilityKind::Default;
            std::string RenderedSignature;
            std::string DocMarkdown;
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
            std::string PackageName;
            std::string SemVer;
            std::string TargetTriple;
            std::vector<DocItemEntry> Items; // 按规范模块路径与展开序确定性排序
    };

    struct DocBuildOptions
    {
            bool IncludePrivateItems = false;
            bool CheckCrossLinks = false;
            std::unordered_map<std::string, std::string> ExternHtmlRootUrls;
    };

    // [OPEN] 文档正文提取钩子：待文档注释词法或属性约定定稿后接入。
    class DocCommentExtractor
    {
        public:
            virtual ~DocCommentExtractor() = default;
            virtual std::optional<std::string> extractDocMarkdown(const sema::SemaSession& Session, hir::DefId DeclDef) const = 0;
    };

    class DocModelBuilder final
    {
        public:
            explicit DocModelBuilder(const DocCommentExtractor* Extractor = nullptr);

            std::expected<DocPackageModel, core::Diagnostic> buildFromSession(sema::SemaSession& Session, std::span<const sema::ModuleId> Modules, const DocBuildOptions& Options);
            std::expected<DocPackageModel, core::Diagnostic> buildFromMetadata(inkmeta::PackageMetadataStore& Store, const DocBuildOptions& Options);

        private:
            const DocCommentExtractor* Extractor = nullptr;
    };

    class DocRenderer
    {
        public:
            virtual ~DocRenderer() = default;
            virtual std::expected<void, core::Diagnostic> render(std::span<const DocPackageModel> Packages, std::string_view OutputDir, std::string_view BaseUrl) const = 0;
    };
} // namespace ink::docgen
```
