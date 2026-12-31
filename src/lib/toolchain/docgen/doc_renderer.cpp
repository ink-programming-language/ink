#include "ink/toolchain/docgen/doc_renderer.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/enum_codec.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/formats/json_mini.h"

#include <filesystem>
#include <functional>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace ink::toolchain::docgen
{
    namespace
    {
        namespace fs = std::filesystem;

        std::expected<fs::path, core::Diagnostic> outputRoot(std::string_view OutputDir)
        {
            auto Root = core::pathFromUtf8(OutputDir);
            INK_RETURN_UNEXPECTED_IF(!Root || Root->empty(), core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, std::string(OutputDir), "invalid output directory"));
            return std::move(*Root);
        }

        std::string escapeHtml(std::string_view Text)
        {
            std::string Out;
            Out.reserve(Text.size() + 16U);
            for (const char Ch : Text)
            {
                switch (Ch)
                {
                case '&':
                    Out.append("&amp;");
                    break;
                case '<':
                    Out.append("&lt;");
                    break;
                case '>':
                    Out.append("&gt;");
                    break;
                case '"':
                    Out.append("&quot;");
                    break;
                default:
                    Out.push_back(Ch);
                    break;
                }
            }
            return Out;
        }

        std::string toLowerHexStr(std::string_view Bytes)
        {
            return core::toLowerHex(Bytes);
        }

        constexpr core::EnumEntry<DocBodyStatus> DocBodyStatusTable[] = {
            {DocBodyStatus::Present, "present"},
            {DocBodyStatus::Absent, "absent"},
            {DocBodyStatus::Unavailable, "unavailable"},
        };

        std::string_view docStatusName(DocBodyStatus Status) noexcept
        {
            return core::lookupEnumName(DocBodyStatusTable, Status, "unavailable");
        }

        std::expected<void, core::Diagnostic> writeUtf8File(const fs::path& Path, std::string_view Content)
        {
            auto Written = core::writeFileText(Path, Content);
            if (!Written)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, core::pathToUtf8(Path).value_or("<invalid path>"), "failed to write doc output file: " + Written.error().message()));
            }
            return {};
        }

        std::string normalizeUrlPrefix(std::string_view Url)
        {
            if (Url.empty())
            {
                return {};
            }
            return Url.ends_with('/') ? std::string(Url) : (std::string(Url) + "/");
        }

        bool isSafeHref(std::string_view Url) noexcept
        {
            if (Url.empty())
            {
                return false;
            }
            if (Url.starts_with("javascript:") || Url.starts_with("vbscript:") || Url.starts_with("data:"))
            {
                return false;
            }
            return true;
        }

        std::string renderInlineMarkdownToHtml(std::string_view Line, std::size_t LineStartOffset, const std::unordered_map<std::uint64_t, std::string>& ResolvedHrefBySpan)
        {
            std::string Out;
            std::size_t I = 0U;
            while (I < Line.size())
            {
                if (Line[I] == '`')
                {
                    std::size_t Run = 0U;
                    while (I + Run < Line.size() && Line[I + Run] == '`')
                    {
                        ++Run;
                    }
                    std::size_t Close = I + Run;
                    bool Found = false;
                    while (Close < Line.size())
                    {
                        if (Line[Close] == '`')
                        {
                            std::size_t CloseRun = 0U;
                            while (Close + CloseRun < Line.size() && Line[Close + CloseRun] == '`')
                            {
                                ++CloseRun;
                            }
                            if (CloseRun == Run)
                            {
                                Found = true;
                                break;
                            }
                            Close += CloseRun;
                            continue;
                        }
                        ++Close;
                    }
                    if (Found)
                    {
                        Out.append("<code>");
                        Out.append(escapeHtml(Line.substr(I + Run, Close - (I + Run))));
                        Out.append("</code>");
                        I = Close + Run;
                        continue;
                    }
                }
                if (Line[I] == '[')
                {
                    std::size_t J = I + 1U;
                    std::size_t InnerBackticks = 0U;
                    bool FoundClose = false;
                    while (J < Line.size())
                    {
                        if (Line[J] == '`')
                        {
                            std::size_t Run = 0U;
                            while (J + Run < Line.size() && Line[J + Run] == '`')
                            {
                                ++Run;
                            }
                            if (InnerBackticks == 0U)
                            {
                                InnerBackticks = Run;
                            }
                            else if (Run == InnerBackticks)
                            {
                                InnerBackticks = 0U;
                            }
                            J += Run;
                            continue;
                        }
                        if (InnerBackticks == 0U && Line[J] == ']')
                        {
                            FoundClose = true;
                            break;
                        }
                        ++J;
                    }
                    if (FoundClose && J + 1U < Line.size() && Line[J + 1U] == '(')
                    {
                        const std::size_t TargetStart = J + 2U;
                        std::size_t K = TargetStart;
                        int ParenDepth = 1;
                        while (K < Line.size() && ParenDepth > 0)
                        {
                            if (Line[K] == '(')
                            {
                                ++ParenDepth;
                            }
                            else if (Line[K] == ')')
                            {
                                --ParenDepth;
                                if (ParenDepth == 0)
                                {
                                    break;
                                }
                            }
                            ++K;
                        }
                        if (ParenDepth == 0)
                        {
                            const std::string_view Label = Line.substr(I + 1U, J - (I + 1U));
                            std::string_view RawTarget = Line.substr(TargetStart, K - TargetStart);
                            while (!RawTarget.empty() && (RawTarget.front() == ' ' || RawTarget.front() == '\t'))
                            {
                                RawTarget.remove_prefix(1U);
                            }
                            while (!RawTarget.empty() && (RawTarget.back() == ' ' || RawTarget.back() == '\t'))
                            {
                                RawTarget.remove_suffix(1U);
                            }
                            const std::uint64_t SpanKey = (static_cast<std::uint64_t>(LineStartOffset + TargetStart) << 32U) | static_cast<std::uint64_t>(LineStartOffset + K);
                            std::optional<std::string> Href;
                            if (const auto It = ResolvedHrefBySpan.find(SpanKey); It != ResolvedHrefBySpan.end())
                            {
                                Href = It->second;
                            }
                            else if (!RawTarget.starts_with("ink:") && isSafeHref(RawTarget))
                            {
                                Href = std::string(RawTarget);
                            }
                            if (Href.has_value())
                            {
                                Out.append("<a href=\"");
                                Out.append(escapeHtml(*Href));
                                Out.append("\">");
                                Out.append(renderInlineMarkdownToHtml(Label, LineStartOffset + I + 1U, ResolvedHrefBySpan));
                                Out.append("</a>");
                            }
                            else
                            {
                                Out.append(renderInlineMarkdownToHtml(Label, LineStartOffset + I + 1U, ResolvedHrefBySpan));
                            }
                            I = K + 1U;
                            continue;
                        }
                    }
                }
                Out.append(escapeHtml(Line.substr(I, 1U)));
                ++I;
            }
            return Out;
        }

        std::string renderMarkdownToHtml(std::string_view Markdown, const std::unordered_map<std::uint64_t, std::string>& ResolvedHrefBySpan)
        {
            std::ostringstream Out;
            bool InFence = false;
            char FenceChar = '`';
            std::size_t FenceLen = 0U;
            bool InParagraph = false;
            bool InList = false;

            const auto CloseBlocks = [&]()
            {
                if (InParagraph)
                {
                    Out << "</p>\n";
                    InParagraph = false;
                }
                if (InList)
                {
                    Out << "</ul>\n";
                    InList = false;
                }
            };

            std::size_t Pos = 0U;
            while (Pos <= Markdown.size())
            {
                const std::size_t LineStart = Pos;
                const std::size_t Nl = Markdown.find('\n', Pos);
                const bool HasNl = (Nl != std::string_view::npos);
                const std::size_t LineEnd = HasNl ? Nl : Markdown.size();
                const std::string_view Line = Markdown.substr(LineStart, LineEnd - LineStart);

                std::size_t Trim = 0U;
                while (Trim < Line.size() && Trim < 3U && Line[Trim] == ' ')
                {
                    ++Trim;
                }

                // Fenced code blocks.
                if (Trim < Line.size() && (Line[Trim] == '`' || Line[Trim] == '~'))
                {
                    const char Ch = Line[Trim];
                    std::size_t Run = 0U;
                    while (Trim + Run < Line.size() && Line[Trim + Run] == Ch)
                    {
                        ++Run;
                    }
                    if (Run >= 3U)
                    {
                        if (!InFence)
                        {
                            CloseBlocks();
                            InFence = true;
                            FenceChar = Ch;
                            FenceLen = Run;
                            Out << "<pre><code>";
                            if (!HasNl)
                            {
                                break;
                            }
                            Pos = LineEnd + 1U;
                            continue;
                        }
                        if (Ch == FenceChar && Run >= FenceLen)
                        {
                            InFence = false;
                            Out << "</code></pre>\n";
                            if (!HasNl)
                            {
                                break;
                            }
                            Pos = LineEnd + 1U;
                            continue;
                        }
                    }
                }

                if (InFence)
                {
                    Out << escapeHtml(Line) << "\n";
                }
                else
                {
                    std::size_t FirstNonSpace = 0U;
                    while (FirstNonSpace < Line.size() && (Line[FirstNonSpace] == ' ' || Line[FirstNonSpace] == '\t'))
                    {
                        ++FirstNonSpace;
                    }
                    if (FirstNonSpace == Line.size())
                    {
                        CloseBlocks();
                    }
                    else if (Line[FirstNonSpace] == '#')
                    {
                        std::size_t Level = 0U;
                        while (FirstNonSpace + Level < Line.size() && Level < 6U && Line[FirstNonSpace + Level] == '#')
                        {
                            ++Level;
                        }
                        if (FirstNonSpace + Level < Line.size() && Line[FirstNonSpace + Level] == ' ')
                        {
                            CloseBlocks();
                            const std::size_t HeadingStart = FirstNonSpace + Level + 1U;
                            const std::size_t HtmlLevel = std::min<std::size_t>(6U, Level + 1U);
                            Out << "<h" << HtmlLevel << ">" << renderInlineMarkdownToHtml(Line.substr(HeadingStart), LineStart + HeadingStart, ResolvedHrefBySpan) << "</h" << HtmlLevel << ">\n";
                        }
                        else
                        {
                            if (InList)
                            {
                                Out << "</ul>\n";
                                InList = false;
                            }
                            if (!InParagraph)
                            {
                                Out << "<p>";
                                InParagraph = true;
                            }
                            else
                            {
                                Out << "\n";
                            }
                            Out << renderInlineMarkdownToHtml(Line, LineStart, ResolvedHrefBySpan);
                        }
                    }
                    else if ((Line[FirstNonSpace] == '-' || Line[FirstNonSpace] == '*') && FirstNonSpace + 1U < Line.size() && Line[FirstNonSpace + 1U] == ' ')
                    {
                        if (InParagraph)
                        {
                            Out << "</p>\n";
                            InParagraph = false;
                        }
                        if (!InList)
                        {
                            Out << "<ul>\n";
                            InList = true;
                        }
                        const std::size_t ItemStart = FirstNonSpace + 2U;
                        Out << "<li>" << renderInlineMarkdownToHtml(Line.substr(ItemStart), LineStart + ItemStart, ResolvedHrefBySpan) << "</li>\n";
                    }
                    else
                    {
                        if (InList)
                        {
                            Out << "</ul>\n";
                            InList = false;
                        }
                        if (!InParagraph)
                        {
                            Out << "<p>";
                            InParagraph = true;
                        }
                        else
                        {
                            Out << "\n";
                        }
                        Out << renderInlineMarkdownToHtml(Line, LineStart, ResolvedHrefBySpan);
                    }
                }

                if (!HasNl)
                {
                    break;
                }
                Pos = LineEnd + 1U;
            }
            if (InFence)
            {
                Out << "</code></pre>\n";
            }
            CloseBlocks();
            return Out.str();
        }

        class HtmlDocRenderer final : public DocRenderer
        {
            public:
                explicit HtmlDocRenderer(std::unordered_map<std::string, std::string> ExternHtmlRootUrls)
                    : ExternHtmlRootUrls(std::move(ExternHtmlRootUrls))
                {
                }

                std::expected<void, core::Diagnostic> render(std::span<const DocPackageModel> Packages, std::string_view OutputDir, std::string_view BaseUrl) const override
                {
                    INK_TRY_ASSIGN(const auto Root, outputRoot(OutputDir));
                    const std::string Prefix = normalizeUrlPrefix(BaseUrl);

                    // Index all rendered package declarations by StableDeclKeyBytes for ink: cross-link rewriting.
                    std::unordered_map<std::string, std::pair<std::string, std::string>> TargetHrefByKey;
                    for (const auto& Pkg : Packages)
                    {
                        const std::string PageName = Pkg.PackageName + ".html";
                        for (const auto& Item : Pkg.Items)
                        {
                            const std::string Anchor = toLowerHexStr(Item.StableDeclKeyBytes);
                            TargetHrefByKey.emplace(Item.StableDeclKeyBytes, std::make_pair(Pkg.PackageName, Prefix + PageName + "#decl-" + Anchor));
                        }
                    }

                    // Write stylesheet.
                    const std::string Css =
                        "body{font-family:system-ui,-apple-system,sans-serif;max-width:960px;margin:2rem auto;padding:0 1rem;color:#1e293b;line-height:1.6}"
                        "pre,code{font-family:ui-monospace,Consolas,monospace;background:#f1f5f9;border-radius:4px}"
                        "pre{padding:.75rem;overflow-x:auto}code{padding:.1rem .3rem}"
                        ".item{border-top:1px solid #e2e8f0;padding:1rem 0}.sig{font-weight:600;color:#0f172a}"
                        ".meta{color:#64748b;font-size:.9rem}\n";
                    if (auto Res = writeUtf8File(Root / "style.css", Css); !Res)
                    {
                        return Res;
                    }

                    // Write index.html + search-index.json + per-package HTML pages.
                    std::ostringstream IndexHtml;
                    IndexHtml << "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>Ink Documentation</title><link rel=\"stylesheet\" href=\"" << escapeHtml(Prefix) << "style.css\"></head><body>\n";
                    IndexHtml << "<h1>Ink API Documentation</h1><ul>\n";

                    formats::JsonArray SearchEntries;

                    for (const auto& Pkg : Packages)
                    {
                        const std::string PageName = Pkg.PackageName + ".html";
                        IndexHtml << "<li><a href=\"" << escapeHtml(Prefix + PageName) << "\">" << escapeHtml(Pkg.PackageName) << " (" << escapeHtml(Pkg.SemVer) << ")</a></li>\n";

                        std::ostringstream PkgHtml;
                        PkgHtml << "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>" << escapeHtml(Pkg.PackageName) << " - Ink Docs</title><link rel=\"stylesheet\" href=\"" << escapeHtml(Prefix) << "style.css\"></head><body>\n";
                        PkgHtml << "<p><a href=\"" << escapeHtml(Prefix) << "index.html\">All Packages</a></p>\n";
                        PkgHtml << "<h1>Package " << escapeHtml(Pkg.PackageName) << " <small>" << escapeHtml(Pkg.SemVer) << "</small></h1>\n";
                        PkgHtml << "<p class=\"meta\">Target: " << escapeHtml(Pkg.TargetTriple) << "</p>\n";

                        for (const auto& Item : Pkg.Items)
                        {
                            const std::string Anchor = toLowerHexStr(Item.StableDeclKeyBytes);
                            PkgHtml << "<section class=\"item\" id=\"decl-" << Anchor << "\">\n";
                            PkgHtml << "<pre class=\"sig\"><code>" << escapeHtml(Item.RenderedSignature) << "</code></pre>\n";
                            PkgHtml << "<div class=\"meta\">Path: <code>" << escapeHtml(Item.CanonicalPath) << "</code>";
                            if (Item.ByteSize.has_value() && Item.ByteAlign.has_value())
                            {
                                PkgHtml << " | size=" << *Item.ByteSize << ", align=" << *Item.ByteAlign;
                            }
                            if (Item.ComptimeValueText.has_value())
                            {
                                PkgHtml << " | value=<code>" << escapeHtml(*Item.ComptimeValueText) << "</code>";
                            }
                            if (Item.IsDeprecated)
                            {
                                PkgHtml << " | <strong>deprecated</strong>";
                            }
                            PkgHtml << "</div>\n";
                            if (Item.DocMarkdown.Status == DocBodyStatus::Present && !Item.DocMarkdown.Markdown.empty())
                            {
                                std::unordered_map<std::uint64_t, std::string> ResolvedHrefBySpan;
                                for (const auto& Link : Item.ResolvedLinks)
                                {
                                    const std::uint32_t B = static_cast<std::uint32_t>(Link.MarkdownSpan.getBegin().getByteOffset());
                                    const std::uint32_t E = static_cast<std::uint32_t>(Link.MarkdownSpan.getEnd().getByteOffset());
                                    const std::uint64_t SpanKey = (static_cast<std::uint64_t>(B) << 32U) | static_cast<std::uint64_t>(E);
                                    if (const auto It = TargetHrefByKey.find(Link.TargetDeclKeyBytes); It != TargetHrefByKey.end())
                                    {
                                        ResolvedHrefBySpan.emplace(SpanKey, It->second.second);
                                    }
                                    else if (B < E && E <= Item.DocMarkdown.Markdown.size())
                                    {
                                        std::string_view Raw = std::string_view(Item.DocMarkdown.Markdown).substr(B, E - B);
                                        if (Raw.starts_with("ink:"))
                                        {
                                            Raw.remove_prefix(4U);
                                            const std::size_t QPos = Raw.find('?');
                                            const std::string_view PathOnly = QPos == std::string_view::npos ? Raw : Raw.substr(0U, QPos);
                                            const std::size_t Dot = PathOnly.find('.');
                                            const std::string TargetPkg(Dot == std::string_view::npos ? PathOnly : PathOnly.substr(0U, Dot));
                                            if (const auto ExtIt = ExternHtmlRootUrls.find(TargetPkg); ExtIt != ExternHtmlRootUrls.end())
                                            {
                                                ResolvedHrefBySpan.emplace(SpanKey, normalizeUrlPrefix(ExtIt->second) + TargetPkg + ".html#decl-" + toLowerHexStr(Link.TargetDeclKeyBytes));
                                            }
                                        }
                                    }
                                }
                                PkgHtml << "<div class=\"doc\">\n"
                                        << renderMarkdownToHtml(Item.DocMarkdown.Markdown, ResolvedHrefBySpan)
                                        << "</div>\n";
                            }
                            if (!Item.ImplementedInterfaces.empty())
                            {
                                PkgHtml << "<div class=\"meta\">Implements: ";
                                for (std::size_t I = 0U; I < Item.ImplementedInterfaces.size(); ++I)
                                {
                                    if (I > 0U)
                                    {
                                        PkgHtml << ", ";
                                    }
                                    PkgHtml << "<code>" << escapeHtml(Item.ImplementedInterfaces[I]) << "</code>";
                                }
                                PkgHtml << "</div>\n";
                            }
                            if (!Item.VisibleExtendMethods.empty())
                            {
                                PkgHtml << "<div class=\"meta\">Extend methods:<ul>";
                                for (const auto& M : Item.VisibleExtendMethods)
                                {
                                    PkgHtml << "<li><code>" << escapeHtml(M) << "</code></li>";
                                }
                                PkgHtml << "</ul></div>\n";
                            }
                            PkgHtml << "</section>\n";

                            formats::JsonObject Entry;
                            Entry.emplace("package", formats::JsonValue{Pkg.PackageName});
                            Entry.emplace("path", formats::JsonValue{Item.CanonicalPath});
                            Entry.emplace("name", formats::JsonValue{Item.DisplayName});
                            Entry.emplace("signature", formats::JsonValue{Item.RenderedSignature});
                            Entry.emplace("href", formats::JsonValue{Prefix + PageName + "#decl-" + Anchor});
                            SearchEntries.push_back(formats::JsonValue{std::move(Entry)});
                        }

                        PkgHtml << "</body></html>\n";
                        if (auto Res = writeUtf8File(Root / PageName, PkgHtml.str()); !Res)
                        {
                            return Res;
                        }
                    }

                    IndexHtml << "</ul></body></html>\n";

                    if (auto Res = writeUtf8File(Root / "index.html", IndexHtml.str()); !Res)
                    {
                        return Res;
                    }
                    return writeUtf8File(Root / "search-index.json", formats::serializeJson(formats::JsonValue{std::move(SearchEntries)}, false) + "\n");
                }

            private:
                std::unordered_map<std::string, std::string> ExternHtmlRootUrls;
        };

        class MarkdownDocRenderer final : public DocRenderer
        {
            public:
                std::expected<void, core::Diagnostic> render(std::span<const DocPackageModel> Packages, std::string_view OutputDir, std::string_view BaseUrl) const override
                {
                    (void)BaseUrl;
                    INK_TRY_ASSIGN(const auto Root, outputRoot(OutputDir));
                    std::ostringstream Summary;
                    Summary << "# Ink API Documentation\n\n";

                    for (const auto& Pkg : Packages)
                    {
                        Summary << "- [" << Pkg.PackageName << " (" << Pkg.SemVer << ")](" << Pkg.PackageName << ".md)\n";
                        std::ostringstream Md;
                        Md << "# Package `" << Pkg.PackageName << "` (" << Pkg.SemVer << ")\n\n";
                        Md << "- Target: `" << Pkg.TargetTriple << "`\n\n";
                        for (const auto& Item : Pkg.Items)
                        {
                            Md << "## `" << Item.CanonicalPath << "`\n\n";
                            Md << "```ink\n"
                               << Item.RenderedSignature << "\n```\n\n";
                            if (Item.ByteSize.has_value() && Item.ByteAlign.has_value())
                            {
                                Md << "- Layout: size = `" << *Item.ByteSize << "`, align = `" << *Item.ByteAlign << "`\n";
                            }
                            if (Item.ComptimeValueText.has_value())
                            {
                                Md << "- Comptime value: `" << *Item.ComptimeValueText << "`\n";
                            }
                            if (Item.DocMarkdown.Status == DocBodyStatus::Present && !Item.DocMarkdown.Markdown.empty())
                            {
                                Md << "\n"
                                   << Item.DocMarkdown.Markdown << "\n\n";
                            }
                        }
                        if (auto Res = writeUtf8File(Root / (Pkg.PackageName + ".md"), Md.str()); !Res)
                        {
                            return Res;
                        }
                    }
                    return writeUtf8File(Root / "SUMMARY.md", Summary.str());
                }
        };

        class JsonDocRenderer final : public DocRenderer
        {
            public:
                std::expected<void, core::Diagnostic> render(std::span<const DocPackageModel> Packages, std::string_view OutputDir, std::string_view BaseUrl) const override
                {
                    (void)BaseUrl;
                    INK_TRY_ASSIGN(const auto Root, outputRoot(OutputDir));
                    return writeUtf8File(Root / "docs.json", serializeDocModelsToJson(Packages));
                }
        };
    } // namespace

    std::string serializeDocModelsToJson(std::span<const DocPackageModel> Packages)
    {
        formats::JsonArray PkgList;
        PkgList.reserve(Packages.size());
        for (const auto& Pkg : Packages)
        {
            formats::JsonObject PkgObj;
            PkgObj.emplace("package_name", formats::JsonValue{Pkg.PackageName});
            PkgObj.emplace("semver", formats::JsonValue{Pkg.SemVer});
            PkgObj.emplace("target_triple", formats::JsonValue{Pkg.TargetTriple});
            if (Pkg.BuildUuid.has_value())
            {
                PkgObj.emplace("build_uuid", formats::JsonValue{core::toLowerHex(*Pkg.BuildUuid)});
            }

            formats::JsonArray ItemsArr;
            ItemsArr.reserve(Pkg.Items.size());
            for (const auto& Item : Pkg.Items)
            {
                formats::JsonObject ItemObj;
                ItemObj.emplace("stable_decl_key", formats::JsonValue{toLowerHexStr(Item.StableDeclKeyBytes)});
                ItemObj.emplace("canonical_path", formats::JsonValue{Item.CanonicalPath});
                ItemObj.emplace("display_name", formats::JsonValue{Item.DisplayName});
                ItemObj.emplace("signature", formats::JsonValue{Item.RenderedSignature});
                ItemObj.emplace("doc_status", formats::JsonValue{std::string(docStatusName(Item.DocMarkdown.Status))});
                ItemObj.emplace("doc_markdown", formats::JsonValue{Item.DocMarkdown.Markdown});
                if (Item.ByteSize.has_value())
                {
                    ItemObj.emplace("byte_size", formats::JsonValue{static_cast<std::int64_t>(*Item.ByteSize)});
                }
                if (Item.ByteAlign.has_value())
                {
                    ItemObj.emplace("byte_align", formats::JsonValue{static_cast<std::int64_t>(*Item.ByteAlign)});
                }
                if (Item.ComptimeValueText.has_value())
                {
                    ItemObj.emplace("comptime_value", formats::JsonValue{*Item.ComptimeValueText});
                }

                formats::JsonArray ResolvedArr;
                for (const auto& Link : Item.ResolvedLinks)
                {
                    formats::JsonObject LObj;
                    LObj.emplace("target_decl_key", formats::JsonValue{toLowerHexStr(Link.TargetDeclKeyBytes)});
                    ResolvedArr.push_back(formats::JsonValue{std::move(LObj)});
                }
                ItemObj.emplace("resolved_links", formats::JsonValue{std::move(ResolvedArr)});

                formats::JsonArray UnverifiedArr;
                for (const auto& Link : Item.UnverifiedLinks)
                {
                    formats::JsonObject LObj;
                    LObj.emplace("reason", formats::JsonValue{Link.Reason});
                    UnverifiedArr.push_back(formats::JsonValue{std::move(LObj)});
                }
                ItemObj.emplace("unverified_links", formats::JsonValue{std::move(UnverifiedArr)});
                ItemObj.emplace("invalid_link_count", formats::JsonValue{static_cast<std::int64_t>(Item.InvalidLinks.size())});
                ItemsArr.push_back(formats::JsonValue{std::move(ItemObj)});
            }
            PkgObj.emplace("items", formats::JsonValue{std::move(ItemsArr)});

            formats::JsonArray UnverifiedItemsArr;
            for (const auto& Key : Pkg.UnverifiedItems)
            {
                UnverifiedItemsArr.push_back(formats::JsonValue{toLowerHexStr(Key)});
            }
            PkgObj.emplace("unverified_items", formats::JsonValue{std::move(UnverifiedItemsArr)});
            PkgList.push_back(formats::JsonValue{std::move(PkgObj)});
        }

        formats::JsonObject Root;
        Root.emplace("packages", formats::JsonValue{std::move(PkgList)});
        return formats::serializeJson(formats::JsonValue{std::move(Root)}, false) + "\n";
    }

    std::unique_ptr<DocRenderer> createDocRenderer(DocOutputFormat Format, std::unordered_map<std::string, std::string> ExternHtmlRootUrls)
    {
        switch (Format)
        {
        case DocOutputFormat::Html:
            return std::make_unique<HtmlDocRenderer>(std::move(ExternHtmlRootUrls));
        case DocOutputFormat::Markdown:
            return std::make_unique<MarkdownDocRenderer>();
        case DocOutputFormat::Json:
            return std::make_unique<JsonDocRenderer>();
        }
        return std::make_unique<HtmlDocRenderer>(std::move(ExternHtmlRootUrls));
    }
} // namespace ink::toolchain::docgen
