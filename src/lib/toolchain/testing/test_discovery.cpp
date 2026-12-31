#include "ink/toolchain/testing/test_runner.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/ascii.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::testing
{
    namespace
    {
        std::string toLowerHexStr(std::string_view Bytes)
        {
            return core::toLowerHex(Bytes);
        }

        std::string trimAscii(std::string_view S)
        {
            return std::string(core::trimAscii(S));
        }

        // Lexically scan a snippet to find standalone `// ink-body` line comments outside strings and block comments.
        std::expected<std::optional<std::size_t>, std::string> findInkBodyDividerLine(std::string_view SnippetText, const std::vector<std::pair<std::size_t, std::size_t>>& LineOffsets)
        {
            frontend::tokenizer::CollectingLineCommentReceiver Rec;
            frontend::tokenizer::TokenizeOptions Opts;
            Opts.LineComments = &Rec;
            auto TokBuf = frontend::tokenizer::tokenizeInMemory("<doctest-scan>", std::string(SnippetText), Opts);
            if (!TokBuf)
            {
                return std::unexpected("failed to register doc test snippet for lexical scan");
            }

            std::optional<std::size_t> DividerLine;
            for (const auto& Comment : Rec.comments())
            {
                const std::size_t B = Comment.Span.getBegin().getByteOffset();
                const std::size_t E = Comment.Span.getEnd().getByteOffset();
                if (B > E || E > SnippetText.size())
                {
                    continue;
                }
                const std::string_view Text = SnippetText.substr(B, E - B);
                if (trimAscii(Text) != "// ink-body")
                {
                    continue;
                }
                // Verify the comment stands alone on its physical line (only horizontal whitespace before/after).
                for (std::size_t LineIdx = 0U; LineIdx < LineOffsets.size(); ++LineIdx)
                {
                    const auto [LStart, LEnd] = LineOffsets[LineIdx];
                    if (B >= LStart && E <= LEnd)
                    {
                        const std::string_view Before = SnippetText.substr(LStart, B - LStart);
                        const std::string_view After = SnippetText.substr(E, LEnd - E);
                        if (trimAscii(Before).empty() && trimAscii(After).empty())
                        {
                            if (DividerLine.has_value())
                            {
                                return std::unexpected("duplicate '// ink-body' divider in doc test fence");
                            }
                            DividerLine = LineIdx;
                        }
                        break;
                    }
                }
            }
            return DividerLine;
        }
    } // namespace

    std::vector<TestCaseDescriptor> TestDiscoveryHook::discoverUnitTests(const sema::SemaSession& Session, std::span<const sema::ModuleId> Modules) const
    {
        std::unordered_set<std::uint32_t> RequestedMods;
        for (const sema::ModuleId Mod : Modules)
        {
            RequestedMods.insert(Mod.Index);
        }

        // Prepare stable declaration keys on a const-casted session reference only if not yet prepared.
        sema::TypeKeyEncoder KeyEncoder(Session);
        static_cast<void>(KeyEncoder.prepareStableDeclKeys(Modules));

        // First collect all matching unit test entries in deterministic module + expansion order.
        struct RawEntry
        {
                sema::UnitTestEntry Entry;
                std::string ModulePath;
                std::string FuncName;
                std::uint32_t ExpandedOrder = 0U;
                std::string StableKeyBytes;
                std::string SourcePath;
                core::SourceRange Span;
        };

        std::vector<RawEntry> Collected;
        std::unordered_map<std::string, std::size_t> NameCounts;

        for (const sema::UnitTestEntry& UT : Session.unitTests())
        {
            if (!RequestedMods.empty() && !RequestedMods.contains(UT.Function.ModuleIndex))
            {
                continue;
            }
            const sema::SemDeclHeader* Header = Session.findLoadedDeclHeader(UT.Function);
            const sema::ModuleInterface* Mod = Session.getModule(sema::ModuleId{UT.Function.ModuleIndex});
            if (Header == nullptr || Mod == nullptr)
            {
                continue;
            }
            RawEntry Item;
            Item.Entry = UT;
            Item.ModulePath = std::string(Mod->canonicalPath());
            Item.FuncName = std::string(core::NamePool::instance().text(Header->Name));
            Item.ExpandedOrder = Header->ExpandedOrder;
            const auto KeyBytes = KeyEncoder.encodeStableDeclKey(UT.Function);
            Item.StableKeyBytes.assign(reinterpret_cast<const char*>(KeyBytes.data()), KeyBytes.size());
            Item.Span = Header->Origin.Span;
            if (Header->Origin.Source.valid())
            {
                if (const auto Buf = Session.context().sourceManager().findSource(Header->Origin.Source); Buf != nullptr)
                {
                    Item.SourcePath = std::string(Buf->name());
                }
            }
            ++NameCounts[Item.ModulePath + "::unit::" + Item.FuncName];
            Collected.push_back(std::move(Item));
        }

        std::sort(Collected.begin(), Collected.end(), [](const RawEntry& A, const RawEntry& B)
                  {
                      if (A.ModulePath != B.ModulePath)
                      {
                          return A.ModulePath < B.ModulePath;
                      }
                      if (A.ExpandedOrder != B.ExpandedOrder)
                      {
                          return A.ExpandedOrder < B.ExpandedOrder;
                      }
                      return A.Entry.Ordinal < B.Entry.Ordinal;
                  });

        std::vector<TestCaseDescriptor> Out;
        Out.reserve(Collected.size());
        const std::string PkgName = Session.options().CurrentPackageName;
        for (const auto& Item : Collected)
        {
            TestCaseDescriptor Desc;
            Desc.PackageName = PkgName;
            const std::string BaseName = Item.ModulePath + "::unit::" + Item.FuncName;
            if (NameCounts[BaseName] > 1U)
            {
                Desc.CanonicalTestName = BaseName + "#" + std::to_string(Item.ExpandedOrder);
            }
            else
            {
                Desc.CanonicalTestName = BaseName;
            }
            Desc.Kind = TestSuiteKind::Unit;
            Desc.UnitDeclKeyBytes = Item.StableKeyBytes;
            Desc.UnitDispatchSymbol = Item.Entry.DispatchSymbol;
            Desc.UnitOrdinal = Item.Entry.Ordinal;
            Desc.SourcePath = Item.SourcePath;
            Desc.Span = Item.Span;
            Out.push_back(std::move(Desc));
        }
        return Out;
    }

    std::expected<std::vector<DocTestSnippet>, core::Diagnostic> extractDocTestSnippets(const docgen::DocPackageModel& Model, const core::SourceManager* Sources)
    {
        std::vector<DocTestSnippet> Out;

        for (const auto& Item : Model.Items)
        {
            if (Item.DocMarkdown.Status != docgen::DocBodyStatus::Present || Item.DocMarkdown.Markdown.empty())
            {
                continue;
            }

            std::string OrigSourcePath;
            if (Sources != nullptr && Item.DocMarkdown.OriginalSource.has_value())
            {
                if (const auto Buf = Sources->findSource(*Item.DocMarkdown.OriginalSource); Buf != nullptr)
                {
                    OrigSourcePath = std::string(Buf->name());
                }
            }

            // Split Markdown into LF lines (matching OriginalLines 1-to-1).
            std::vector<std::string_view> Lines;
            const std::string_view Md = Item.DocMarkdown.Markdown;
            std::size_t Pos = 0U;
            while (Pos <= Md.size())
            {
                const std::size_t Nl = Md.find('\n', Pos);
                if (Nl == std::string_view::npos)
                {
                    Lines.push_back(Md.substr(Pos));
                    break;
                }
                Lines.push_back(Md.substr(Pos, Nl - Pos));
                Pos = Nl + 1U;
            }

            std::uint32_t FenceOrdinal = 0U;
            std::size_t I = 0U;
            while (I < Lines.size())
            {
                const std::string_view Line = Lines[I];
                std::size_t Indent = 0U;
                while (Indent < Line.size() && Indent < 3U && Line[Indent] == ' ')
                {
                    ++Indent;
                }
                if (Indent < Line.size() && (Line[Indent] == '`' || Line[Indent] == '~'))
                {
                    const char FenceChar = Line[Indent];
                    std::size_t FenceLen = 0U;
                    while (Indent + FenceLen < Line.size() && Line[Indent + FenceLen] == FenceChar)
                    {
                        ++FenceLen;
                    }
                    if (FenceLen >= 3U)
                    {
                        const std::string Info = trimAscii(Line.substr(Indent + FenceLen));
                        const std::size_t BodyStartLine = I + 1U;
                        std::size_t BodyEndLine = BodyStartLine;
                        bool FoundClose = false;
                        while (BodyEndLine < Lines.size())
                        {
                            const std::string_view Cur = Lines[BodyEndLine];
                            std::size_t CInd = 0U;
                            while (CInd < Cur.size() && CInd < 3U && Cur[CInd] == ' ')
                            {
                                ++CInd;
                            }
                            std::size_t CRun = 0U;
                            while (CInd + CRun < Cur.size() && Cur[CInd + CRun] == FenceChar)
                            {
                                ++CRun;
                            }
                            if (CRun >= FenceLen && trimAscii(Cur.substr(CInd + CRun)).empty())
                            {
                                FoundClose = true;
                                break;
                            }
                            ++BodyEndLine;
                        }

                        // Only explicit `ink program` or `ink statements` fences are executable doc tests!
                        // Plain `ink` fences are display-only and skipped.
                        if (Info == "ink program" || Info == "ink statements")
                        {
                            if (!FoundClose)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolDocCheckIncomplete>({}, Item.CanonicalPath, "unclosed doc test code fence"));
                            }
                            std::string RawSnippet;
                            std::vector<std::pair<std::size_t, std::size_t>> SnippetLineOffsets;
                            std::vector<core::SourceRange> MappedOrigLines;
                            for (std::size_t L = BodyStartLine; L < BodyEndLine; ++L)
                            {
                                const std::size_t S = RawSnippet.size();
                                RawSnippet.append(Lines[L]);
                                const std::size_t E = RawSnippet.size();
                                SnippetLineOffsets.emplace_back(S, E);
                                RawSnippet.push_back('\n');
                                if (L < Item.DocMarkdown.OriginalLines.size())
                                {
                                    MappedOrigLines.push_back(Item.DocMarkdown.OriginalLines[L]);
                                }
                            }

                            auto DividerRes = findInkBodyDividerLine(RawSnippet, SnippetLineOffsets);
                            if (!DividerRes)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolDocCheckIncomplete>({}, Item.CanonicalPath, DividerRes.error()));
                            }

                            DocTestSnippet Snip;
                            Snip.OwnerPackageName = Model.PackageName;
                            Snip.CanonicalTestName = Item.CanonicalPath + "::doc::" + toLowerHexStr(Item.StableDeclKeyBytes) + "::" + std::to_string(FenceOrdinal);
                            Snip.SourcePath = OrigSourcePath;
                            Snip.OriginalLines = std::move(MappedOrigLines);
                            ++FenceOrdinal;

                            if (Info == "ink program")
                            {
                                if (DividerRes->has_value())
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolDocCheckIncomplete>({}, Snip.CanonicalTestName, "'// ink-body' divider is invalid in 'ink program' doc test mode"));
                                }
                                Snip.Mode = "program";
                                Snip.BodySource = RawSnippet;
                                Snip.SynthesizedSource = RawSnippet;
                                Snip.SynthesizedLineToOriginal.reserve(Snip.OriginalLines.size());
                                for (const auto& Range : Snip.OriginalLines)
                                {
                                    Snip.SynthesizedLineToOriginal.push_back(Range);
                                }
                            }
                            else
                            {
                                Snip.Mode = "statements";
                                std::size_t PrefixLineCount = 0U;
                                std::size_t BodyFirstOrigLine = 0U;
                                if (DividerRes->has_value())
                                {
                                    const std::size_t DivLine = **DividerRes;
                                    PrefixLineCount = DivLine;
                                    BodyFirstOrigLine = DivLine + 1U;
                                    for (std::size_t K = 0U; K < DivLine; ++K)
                                    {
                                        const auto [S, E] = SnippetLineOffsets[K];
                                        Snip.PrefixSource.append(RawSnippet.substr(S, E - S));
                                        Snip.PrefixSource.push_back('\n');
                                    }
                                    for (std::size_t K = DivLine + 1U; K < SnippetLineOffsets.size(); ++K)
                                    {
                                        const auto [S, E] = SnippetLineOffsets[K];
                                        Snip.BodySource.append(RawSnippet.substr(S, E - S));
                                        Snip.BodySource.push_back('\n');
                                    }
                                }
                                else
                                {
                                    Snip.BodySource = RawSnippet;
                                }
                                std::ostringstream Synth;
                                if (!Snip.PrefixSource.empty())
                                {
                                    Synth << Snip.PrefixSource << "\n";
                                    for (std::size_t K = 0U; K < PrefixLineCount; ++K)
                                    {
                                        Snip.SynthesizedLineToOriginal.push_back(K < Snip.OriginalLines.size() ? std::optional<core::SourceRange>(Snip.OriginalLines[K]) : std::nullopt);
                                    }
                                    // Blank separator line between prefix and wrapper main.
                                    Snip.SynthesizedLineToOriginal.push_back(std::nullopt);
                                }
                                // Wrapper header: `func main() -> i32 {`
                                Synth << "func main() -> i32 {\n";
                                Snip.SynthesizedLineToOriginal.push_back(std::nullopt);
                                Synth << Snip.BodySource;
                                for (std::size_t K = BodyFirstOrigLine; K < SnippetLineOffsets.size(); ++K)
                                {
                                    Snip.SynthesizedLineToOriginal.push_back(K < Snip.OriginalLines.size() ? std::optional<core::SourceRange>(Snip.OriginalLines[K]) : std::nullopt);
                                }
                                // Wrapper trailer: blank line, `return 0;`, `}`
                                Synth << "\nreturn 0;\n}\n";
                                Snip.SynthesizedLineToOriginal.push_back(std::nullopt);
                                Snip.SynthesizedLineToOriginal.push_back(std::nullopt);
                                Snip.SynthesizedLineToOriginal.push_back(std::nullopt);
                                Snip.SynthesizedSource = Synth.str();
                            }

                            Out.push_back(std::move(Snip));
                        }

                        I = FoundClose ? (BodyEndLine + 1U) : BodyEndLine;
                        continue;
                    }
                }
                ++I;
            }
        }
        return Out;
    }

    std::expected<void, core::Diagnostic> precheckTestChannels(const TestRunRequest& Request, const std::optional<std::string>& LogFilePath)
    {
        const bool MachineStdout = (Request.ReportFormat == TestReportFormat::Json || Request.ReportFormat == TestReportFormat::JUnit) && !Request.ReportOutputPath.has_value();
        const bool StructuredStderr = (Request.ErrorStyle == core::DiagnosticOutputStyle::JsonLines || Request.ErrorStyle == core::DiagnosticOutputStyle::Sarif210);

        if (Request.NoCapture)
        {
            if (MachineStdout && !Request.StdoutCapturePath.has_value())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--nocapture", "cannot stream test stdout when stdout carries machine-readable test report (specify --output-report or --capture-stdout)"));
            }
            if (StructuredStderr && !Request.StderrCapturePath.has_value())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--nocapture", "cannot stream test stderr when stderr carries structured diagnostics (specify --capture-stderr)"));
            }
        }

        // Verify explicit capture/report/log file paths are mutually distinct.
        std::vector<std::pair<std::string_view, std::string>> Paths;
        auto AddNorm = [&](std::string_view Label, const std::optional<std::string>& P)
        {
            if (P.has_value() && !P->empty())
            {
                std::error_code Ec;
                const auto FsPath = core::validatedPath(*P);
                const auto Abs = std::filesystem::weakly_canonical(FsPath, Ec);
                Paths.emplace_back(Label, Ec ? *P : core::pathToUtf8(Abs).value_or(*P));
            }
        };
        AddNorm("--output-report", Request.ReportOutputPath);
        AddNorm("--capture-stdout", Request.StdoutCapturePath);
        AddNorm("--capture-stderr", Request.StderrCapturePath);
        AddNorm("--log-file", LogFilePath);

        for (std::size_t I = 0U; I < Paths.size(); ++I)
        {
            for (std::size_t J = I + 1U; J < Paths.size(); ++J)
            {
                if (Paths[I].second == Paths[J].second)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Paths[I].first), "output path conflicts with " + std::string(Paths[J].first)));
                }
            }
        }
        return {};
    }
} // namespace ink::toolchain::testing
