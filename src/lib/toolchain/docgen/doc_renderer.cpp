#include "ink/toolchain/docgen/doc_renderer.h"

#include "ink/core/support/native_path.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace ink::toolchain::docgen
{
    namespace
    {
        namespace fs = std::filesystem;

        fs::path toFsPath(std::string_view Path)
        {
            if (auto Parsed = core::pathFromUtf8(Path))
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Path));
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

        std::string escapeJson(std::string_view Text)
        {
            std::string Out;
            Out.reserve(Text.size() + 16U);
            for (const unsigned char Ch : Text)
            {
                switch (Ch)
                {
                case '"':
                    Out.append("\\\"");
                    break;
                case '\\':
                    Out.append("\\\\");
                    break;
                case '\b':
                    Out.append("\\b");
                    break;
                case '\f':
                    Out.append("\\f");
                    break;
                case '\n':
                    Out.append("\\n");
                    break;
                case '\r':
                    Out.append("\\r");
                    break;
                case '\t':
                    Out.append("\\t");
                    break;
                default:
                    if (Ch < 0x20U)
                    {
                        char Buf[8];
                        std::snprintf(Buf, sizeof(Buf), "\\u%04x", static_cast<unsigned>(Ch));
                        Out.append(Buf);
                    }
                    else
                    {
                        Out.push_back(static_cast<char>(Ch));
                    }
                    break;
                }
            }
            return Out;
        }

        std::string toLowerHex(std::span<const std::uint8_t> Bytes)
        {
            static constexpr char Hex[] = "0123456789abcdef";
            std::string Out;
            Out.reserve(Bytes.size() * 2U);
            for (const std::uint8_t B : Bytes)
            {
                Out.push_back(Hex[(B >> 4U) & 0xFU]);
                Out.push_back(Hex[B & 0xFU]);
            }
            return Out;
        }

        std::string toLowerHexStr(std::string_view Bytes)
        {
            return toLowerHex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Bytes.data()), Bytes.size()));
        }

        std::string_view docStatusName(DocBodyStatus Status) noexcept
        {
            switch (Status)
            {
            case DocBodyStatus::Present:
                return "present";
            case DocBodyStatus::Absent:
                return "absent";
            case DocBodyStatus::Unavailable:
                return "unavailable";
            }
            return "unavailable";
        }

        std::expected<void, core::Diagnostic> writeUtf8File(const fs::path& Path, std::string_view Content)
        {
            std::error_code Ec;
            if (Path.has_parent_path())
            {
                fs::create_directories(Path.parent_path(), Ec);
                if (Ec)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Path.string(), "failed to create doc output directory: " + Ec.message()));
                }
            }
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            if (!Out)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Path.string(), "failed to open doc output file for writing"));
            }
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
            Out.flush();
            if (!Out)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Path.string(), "failed to write doc output file"));
            }
            return {};
        }

        class HtmlDocRenderer final : public DocRenderer
        {
            public:
                explicit HtmlDocRenderer(std::unordered_map<std::string, std::string> ExternUrls)
                    : ExternUrls(std::move(ExternUrls))
                {
                }

                std::expected<void, core::Diagnostic> render(std::span<const DocPackageModel> Packages, std::string_view OutputDir, std::string_view BaseUrl) const override
                {
                    const fs::path Root = toFsPath(OutputDir);
                    const std::string Prefix = BaseUrl.empty() ? std::string() : (BaseUrl.ends_with('/') ? std::string(BaseUrl) : (std::string(BaseUrl) + "/"));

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

                    std::ostringstream SearchJson;
                    SearchJson << "[";
                    bool FirstSearch = true;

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
                                PkgHtml << "<div class=\"doc\"><pre>" << escapeHtml(Item.DocMarkdown.Markdown) << "</pre></div>\n";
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

                            if (!FirstSearch)
                            {
                                SearchJson << ",";
                            }
                            FirstSearch = false;
                            SearchJson << "{\"package\":\"" << escapeJson(Pkg.PackageName) << "\",\"path\":\"" << escapeJson(Item.CanonicalPath) << "\",\"name\":\"" << escapeJson(Item.DisplayName) << "\",\"signature\":\"" << escapeJson(Item.RenderedSignature) << "\",\"href\":\"" << escapeJson(Prefix + PageName + "#decl-" + Anchor) << "\"}";
                        }

                        PkgHtml << "</body></html>\n";
                        if (auto Res = writeUtf8File(Root / PageName, PkgHtml.str()); !Res)
                        {
                            return Res;
                        }
                    }

                    IndexHtml << "</ul></body></html>\n";
                    SearchJson << "]\n";

                    if (auto Res = writeUtf8File(Root / "index.html", IndexHtml.str()); !Res)
                    {
                        return Res;
                    }
                    return writeUtf8File(Root / "search-index.json", SearchJson.str());
                }

            private:
                std::unordered_map<std::string, std::string> ExternUrls;
        };

        class MarkdownDocRenderer final : public DocRenderer
        {
            public:
                std::expected<void, core::Diagnostic> render(std::span<const DocPackageModel> Packages, std::string_view OutputDir, std::string_view BaseUrl) const override
                {
                    (void)BaseUrl;
                    const fs::path Root = toFsPath(OutputDir);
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
                    const fs::path Root = toFsPath(OutputDir);
                    return writeUtf8File(Root / "docs.json", serializeDocModelsToJson(Packages));
                }
        };
    } // namespace

    std::string serializeDocModelsToJson(std::span<const DocPackageModel> Packages)
    {
        std::ostringstream Os;
        Os << "{\"packages\":[";
        for (std::size_t Pi = 0U; Pi < Packages.size(); ++Pi)
        {
            const auto& Pkg = Packages[Pi];
            if (Pi > 0U)
            {
                Os << ",";
            }
            Os << "{\"package_name\":\"" << escapeJson(Pkg.PackageName) << "\",\"semver\":\"" << escapeJson(Pkg.SemVer) << "\",\"target_triple\":\"" << escapeJson(Pkg.TargetTriple) << "\"";
            if (Pkg.BuildUuid.has_value())
            {
                Os << ",\"build_uuid\":\"" << toLowerHex(*Pkg.BuildUuid) << "\"";
            }
            Os << ",\"items\":[";
            for (std::size_t I = 0U; I < Pkg.Items.size(); ++I)
            {
                const auto& Item = Pkg.Items[I];
                if (I > 0U)
                {
                    Os << ",";
                }
                Os << "{\"stable_decl_key\":\"" << toLowerHexStr(Item.StableDeclKeyBytes) << "\",\"canonical_path\":\"" << escapeJson(Item.CanonicalPath) << "\",\"display_name\":\"" << escapeJson(Item.DisplayName) << "\",\"signature\":\"" << escapeJson(Item.RenderedSignature) << "\",\"doc_status\":\"" << docStatusName(Item.DocMarkdown.Status) << "\",\"doc_markdown\":\"" << escapeJson(Item.DocMarkdown.Markdown) << "\"";
                if (Item.ByteSize.has_value())
                {
                    Os << ",\"byte_size\":" << *Item.ByteSize;
                }
                if (Item.ByteAlign.has_value())
                {
                    Os << ",\"byte_align\":" << *Item.ByteAlign;
                }
                if (Item.ComptimeValueText.has_value())
                {
                    Os << ",\"comptime_value\":\"" << escapeJson(*Item.ComptimeValueText) << "\"";
                }
                Os << ",\"resolved_links\":[";
                for (std::size_t L = 0U; L < Item.ResolvedLinks.size(); ++L)
                {
                    if (L > 0U)
                    {
                        Os << ",";
                    }
                    Os << "{\"target_decl_key\":\"" << toLowerHexStr(Item.ResolvedLinks[L].TargetDeclKeyBytes) << "\"}";
                }
                Os << "],\"unverified_links\":[";
                for (std::size_t L = 0U; L < Item.UnverifiedLinks.size(); ++L)
                {
                    if (L > 0U)
                    {
                        Os << ",";
                    }
                    Os << "{\"reason\":\"" << escapeJson(Item.UnverifiedLinks[L].Reason) << "\"}";
                }
                Os << "],\"invalid_link_count\":" << Item.InvalidLinks.size() << "}";
            }
            Os << "],\"unverified_items\":[";
            for (std::size_t U = 0U; U < Pkg.UnverifiedItems.size(); ++U)
            {
                if (U > 0U)
                {
                    Os << ",";
                }
                Os << "\"" << toLowerHexStr(Pkg.UnverifiedItems[U]) << "\"";
            }
            Os << "]}";
        }
        Os << "]}\n";
        return Os.str();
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
