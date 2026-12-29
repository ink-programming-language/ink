#include "ink/toolchain/docgen/doc_builder.h"

#include "ink/frontend/ast/ast_decl.h"
#include "ink/lexical/identifier.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::docgen
{
    namespace
    {
        bool isHorizontalWhitespace(char Ch) noexcept
        {
            return Ch == ' ' || Ch == '\t';
        }

        // Check whether Gap consists exclusively of a single physical newline (\r\n, \n, or \r) followed by horizontal whitespace.
        bool isSingleLineBreakWithIndent(std::string_view Gap) noexcept
        {
            std::size_t Pos = 0U;
            while (Pos < Gap.size() && isHorizontalWhitespace(Gap[Pos]))
            {
                ++Pos;
            }
            if (Pos >= Gap.size())
            {
                return false;
            }
            if (Gap[Pos] == '\r')
            {
                ++Pos;
                if (Pos < Gap.size() && Gap[Pos] == '\n')
                {
                    ++Pos;
                }
            }
            else if (Gap[Pos] == '\n')
            {
                ++Pos;
            }
            else
            {
                return false;
            }
            while (Pos < Gap.size() && isHorizontalWhitespace(Gap[Pos]))
            {
                ++Pos;
            }
            return Pos == Gap.size();
        }

        // Check whether Gap between a leading attribute/decorator and the next attribute or declaration head
        // contains no blank lines, comments, or preprocessor directives.
        bool isCleanAttachmentGap(std::string_view Gap) noexcept
        {
            std::size_t NewlineCount = 0U;
            for (std::size_t I = 0U; I < Gap.size(); ++I)
            {
                const char Ch = Gap[I];
                if (isHorizontalWhitespace(Ch))
                {
                    continue;
                }
                if (Ch == '\r')
                {
                    if (I + 1U < Gap.size() && Gap[I + 1U] == '\n')
                    {
                        ++I;
                    }
                    ++NewlineCount;
                    if (NewlineCount > 1U)
                    {
                        return false;
                    }
                    continue;
                }
                if (Ch == '\n')
                {
                    ++NewlineCount;
                    if (NewlineCount > 1U)
                    {
                        return false;
                    }
                    continue;
                }
                return false;
            }
            return true;
        }

        struct LeadingPrefixRanges
        {
                std::uint32_t DeclStart = 0U;
                std::vector<core::SourceRange> MetaItems;
        };

        void appendModifiers(const frontend::ast::DeclModifiers& Mods, std::vector<core::SourceRange>& Out)
        {
            for (const auto& Dec : Mods.Decorators)
            {
                if (Dec.Span.isValid())
                {
                    Out.push_back(Dec.Span);
                }
            }
            for (const auto& Attr : Mods.Attributes)
            {
                if (Attr.Span.isValid())
                {
                    Out.push_back(Attr.Span);
                }
            }
        }

        std::optional<LeadingPrefixRanges> extractDeclAttachmentInfo(const sema::SemDeclHeader& Header)
        {
            if (Header.AstDecl == nullptr)
            {
                return std::nullopt;
            }
            const core::SourceRange AstSpan = Header.AstDecl->getSourceRange();
            if (!AstSpan.isValid())
            {
                return std::nullopt;
            }
            LeadingPrefixRanges Info;
            Info.DeclStart = AstSpan.getBegin().getByteOffset();

            switch (Header.AstDecl->getKind())
            {
            case frontend::ast::DeclKind::Func:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::FuncDecl>(Header.AstDecl);
                    appendModifiers(D->modifiers(), Info.MetaItems);
                    break;
                }
            case frontend::ast::DeclKind::Var:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::VarDecl>(Header.AstDecl);
                    appendModifiers(D->modifiers(), Info.MetaItems);
                    break;
                }
            case frontend::ast::DeclKind::CompositeType:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(Header.AstDecl);
                    appendModifiers(D->modifiers(), Info.MetaItems);
                    break;
                }
            case frontend::ast::DeclKind::Interface:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::InterfaceDecl>(Header.AstDecl);
                    appendModifiers(D->modifiers(), Info.MetaItems);
                    break;
                }
            case frontend::ast::DeclKind::Extend:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::ExtendDecl>(Header.AstDecl);
                    appendModifiers(D->modifiers(), Info.MetaItems);
                    break;
                }
            case frontend::ast::DeclKind::TypeAlias:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::TypeAliasDecl>(Header.AstDecl);
                    appendModifiers(D->modifiers(), Info.MetaItems);
                    break;
                }
            case frontend::ast::DeclKind::Attribute:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::AttributeDecl>(Header.AstDecl);
                    appendModifiers(D->modifiers(), Info.MetaItems);
                    break;
                }
            case frontend::ast::DeclKind::Decorator:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::DecoratorDecl>(Header.AstDecl);
                    appendModifiers(D->modifiers(), Info.MetaItems);
                    break;
                }
            case frontend::ast::DeclKind::EnumCase:
                {
                    const auto* D = frontend::ast::cast<frontend::ast::EnumCaseDecl>(Header.AstDecl);
                    for (const auto& Attr : D->Attributes)
                    {
                        if (Attr.Span.isValid())
                        {
                            Info.MetaItems.push_back(Attr.Span);
                        }
                    }
                    break;
                }
            default:
                break;
            }

            std::sort(Info.MetaItems.begin(), Info.MetaItems.end(), [](core::SourceRange A, core::SourceRange B)
                      {
                          return A.getBegin().getByteOffset() < B.getBegin().getByteOffset();
                      });
            return Info;
        }
    } // namespace

    DocCommentExtractor::DocCommentExtractor(const core::SourceManager& Sources, std::span<const DocSourceInput> Inputs)
        : Sources(Sources)
    {
        SortedCommentsBySource.reserve(Inputs.size());
        for (const auto& Entry : Inputs)
        {
            std::vector<core::SourceRange> Sorted(Entry.LineComments.begin(), Entry.LineComments.end());
            std::sort(Sorted.begin(), Sorted.end(), [](core::SourceRange A, core::SourceRange B)
                      {
                          return A.getBegin().getByteOffset() < B.getBegin().getByteOffset();
                      });
            SortedCommentsBySource.insert_or_assign(Entry.Source, std::move(Sorted));
        }
    }

    DocBody DocCommentExtractor::extractDocBody(const sema::SemaSession& Session, hir::DefId DeclDef) const
    {
        DocBody Result;
        Result.Status = DocBodyStatus::Unavailable;

        const auto* Header = Session.findLoadedDeclHeader(DeclDef);
        if (Header == nullptr || Header->IsSynthesized || !Header->Origin.Source.valid() || !Header->Origin.ExpansionChain.empty())
        {
            return Result;
        }

        const auto Buffer = Sources.findSource(Header->Origin.Source);
        if (Buffer == nullptr || !Buffer->hasSourceText())
        {
            return Result;
        }

        const auto CommentIt = SortedCommentsBySource.find(Header->Origin.Source);
        if (CommentIt == SortedCommentsBySource.end())
        {
            return Result;
        }
        const auto& SortedComments = CommentIt->second;

        const std::string_view SourceText = Buffer->text();
        Result.OriginalSource = Header->Origin.Source;

        const auto PrefixInfo = extractDeclAttachmentInfo(*Header);
        if (!PrefixInfo.has_value())
        {
            return Result;
        }

        // Verify there is no blank line / comment / directive breaking attachment between leading attributes and the decl body.
        // Note: AstDecl's Span starts at the first modifier (decorator/attribute/visibility/keyword).
        std::size_t AnchorOffset = PrefixInfo->DeclStart;
        if (!PrefixInfo->MetaItems.empty())
        {
            AnchorOffset = std::min<std::size_t>(AnchorOffset, PrefixInfo->MetaItems.front().getBegin().getByteOffset());
            // Verify each gap between consecutive meta items and after the last meta item to the declaration keyword/name.
            for (std::size_t I = 0U; I + 1U < PrefixInfo->MetaItems.size(); ++I)
            {
                const std::uint32_t EndPos = PrefixInfo->MetaItems[I].getEnd().getByteOffset();
                const std::uint32_t NextPos = PrefixInfo->MetaItems[I + 1U].getBegin().getByteOffset();
                if (EndPos <= NextPos && NextPos <= SourceText.size())
                {
                    if (!isCleanAttachmentGap(SourceText.substr(EndPos, NextPos - EndPos)))
                    {
                        Result.Status = DocBodyStatus::Absent;
                        return Result;
                    }
                }
            }
            const std::uint32_t LastMetaEnd = PrefixInfo->MetaItems.back().getEnd().getByteOffset();
            // Find the start of the first non-whitespace token after the last meta item, up to Origin.Span.getBegin().
            const std::uint32_t OriginStart = Header->Origin.Span.isValid() ? Header->Origin.Span.getBegin().getByteOffset() : PrefixInfo->DeclStart;
            if (LastMetaEnd <= OriginStart && OriginStart <= SourceText.size())
            {
                // Scan from LastMetaEnd to OriginStart: any blank line (two consecutive newlines with only spaces/tabs)
                // or any line/block comment or `#if` directive breaks doc-comment attachment!
                const std::string_view Between = SourceText.substr(LastMetaEnd, OriginStart - LastMetaEnd);
                std::size_t Pos = 0U;
                while (Pos < Between.size())
                {
                    // Check for blank line (two physical newlines separated only by horizontal whitespace).
                    if (Between[Pos] == '\r' || Between[Pos] == '\n')
                    {
                        std::size_t Scan = Pos + 1U;
                        if (Between[Pos] == '\r' && Scan < Between.size() && Between[Scan] == '\n')
                        {
                            ++Scan;
                        }
                        while (Scan < Between.size() && isHorizontalWhitespace(Between[Scan]))
                        {
                            ++Scan;
                        }
                        if (Scan < Between.size() && (Between[Scan] == '\r' || Between[Scan] == '\n'))
                        {
                            Result.Status = DocBodyStatus::Absent;
                            return Result;
                        }
                        Pos = Scan;
                        continue;
                    }
                    if (Between.substr(Pos).starts_with("//") || Between.substr(Pos).starts_with("/*") || Between.substr(Pos).starts_with("#if") || Between.substr(Pos).starts_with("#elif") || Between.substr(Pos).starts_with("#else") || Between.substr(Pos).starts_with("#endif"))
                    {
                        Result.Status = DocBodyStatus::Absent;
                        return Result;
                    }
                    ++Pos;
                }
            }
        }

        if (AnchorOffset > SourceText.size())
        {
            Result.Status = DocBodyStatus::Absent;
            return Result;
        }

        // Find the last line comment that strictly ends at or before AnchorOffset via binary search.
        const auto Upper = std::upper_bound(SortedComments.begin(), SortedComments.end(), AnchorOffset, [](std::size_t Offset, core::SourceRange Range)
                                            {
                                                return Offset < Range.getEnd().getByteOffset();
                                            });
        if (Upper == SortedComments.begin())
        {
            Result.Status = DocBodyStatus::Absent;
            return Result;
        }
        const std::optional<std::size_t> LastIdx = static_cast<std::size_t>(Upper - SortedComments.begin() - 1);

        auto IsDocComment = [&](core::SourceRange Range) -> bool
        {
            const std::uint32_t B = Range.getBegin().getByteOffset();
            const std::uint32_t E = Range.getEnd().getByteOffset();
            if (B > E || E > SourceText.size())
            {
                return false;
            }
            return lexical::isLineDocComment(SourceText.substr(B, E - B));
        };

        const core::SourceRange LastComment = SortedComments[*LastIdx];
        if (!IsDocComment(LastComment))
        {
            Result.Status = DocBodyStatus::Absent;
            return Result;
        }
        const std::string_view TailGap = SourceText.substr(LastComment.getEnd().getByteOffset(), AnchorOffset - LastComment.getEnd().getByteOffset());
        if (!isSingleLineBreakWithIndent(TailGap))
        {
            Result.Status = DocBodyStatus::Absent;
            return Result;
        }

        std::size_t FirstIdx = *LastIdx;
        while (FirstIdx > 0U)
        {
            const core::SourceRange Prev = SortedComments[FirstIdx - 1U];
            const core::SourceRange Curr = SortedComments[FirstIdx];
            if (!IsDocComment(Prev))
            {
                break;
            }
            const std::uint32_t PrevEnd = Prev.getEnd().getByteOffset();
            const std::uint32_t CurrBegin = Curr.getBegin().getByteOffset();
            if (PrevEnd > CurrBegin || CurrBegin > SourceText.size())
            {
                break;
            }
            if (!isSingleLineBreakWithIndent(SourceText.substr(PrevEnd, CurrBegin - PrevEnd)))
            {
                break;
            }
            --FirstIdx;
        }

        Result.Status = DocBodyStatus::Present;
        Result.OriginalLines.reserve(*LastIdx - FirstIdx + 1U);
        for (std::size_t I = FirstIdx; I <= *LastIdx; ++I)
        {
            const core::SourceRange RawRange = SortedComments[I];
            std::uint32_t ContentBegin = RawRange.getBegin().getByteOffset() + 3U;
            const std::uint32_t ContentEnd = RawRange.getEnd().getByteOffset();
            if (ContentBegin < ContentEnd && SourceText[ContentBegin] == ' ')
            {
                ++ContentBegin;
            }
            Result.OriginalLines.emplace_back(core::SourceLocation::fromByteOffset(ContentBegin), core::SourceLocation::fromByteOffset(ContentEnd));
            if (I > FirstIdx)
            {
                Result.Markdown.push_back('\n');
            }
            Result.Markdown.append(SourceText.substr(ContentBegin, ContentEnd - ContentBegin));
        }

        return Result;
    }

    std::optional<std::string> DocCommentExtractor::extractDocMarkdown(const sema::SemaSession& Session, hir::DefId DeclDef) const
    {
        DocBody Body = extractDocBody(Session, DeclDef);
        if (Body.Status == DocBodyStatus::Present)
        {
            return std::move(Body.Markdown);
        }
        return std::nullopt;
    }
} // namespace ink::toolchain::docgen
