#include "ink/toolchain/formats/toml_codec.h"
#include "ink/toolchain/fmt/source_formatter.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/enum_codec.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/frontend/ast/ast_dumper.h"
#include "ink/frontend/context.h"
#include "ink/lexical/identifier.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_set>

namespace ink::toolchain::fmt
{
    namespace
    {
        namespace fs = std::filesystem;
        using frontend::tokenizer::CollectingTriviaReceiver;
        using frontend::tokenizer::Token;
        using frontend::tokenizer::TokenizedBuffer;
        using frontend::tokenizer::TokenKind;
        using frontend::tokenizer::TriviaKind;
        using frontend::tokenizer::TriviaToken;

        struct ByteSpan
        {
                std::size_t Begin = 0U;
                std::size_t End = 0U;
        };

        bool isDocCommentText(std::string_view Raw) noexcept
        {
            return lexical::isDocCommentText(Raw);
        }

        bool isMultilineStringToken(const Token& Tok, std::string_view Raw) noexcept
        {
            return Tok.is(TokenKind::StringLiteral) && (Raw.starts_with("\"\"\"") || Raw.starts_with("r\"\"\"") || Raw.starts_with("R\"\"\""));
        }

        // Check preprocessor #if/#elif/#else/#endif structural validity and record conditional spans & whether each section has balanced delimiters.
        struct CondSectionInfo
        {
                std::size_t BeginTokenIdx = 0U;
                std::size_t EndTokenIdx = 0U; // inclusive (#endif)
                std::size_t BeginByte = 0U;
                std::size_t EndByte = 0U;
                bool BalancedDelimiters = true;
        };

        bool analyzeCondSections(const std::vector<Token>& Tokens, std::vector<CondSectionInfo>& OutSections)
        {
            struct OpenSection
            {
                    std::size_t StartIdx = 0U;
                    bool SawElse = false;
                    std::size_t CurrentBranchStart = 0U;
                    std::vector<std::pair<std::size_t, std::size_t>> BranchRanges;
            };
            std::vector<OpenSection> Stack;

            const auto BranchIsBalanced = [&](std::size_t Lo, std::size_t Hi) -> bool
            {
                std::vector<TokenKind> Delims;
                for (std::size_t I = Lo; I < Hi; ++I)
                {
                    const TokenKind K = Tokens[I].Kind;
                    if (K == TokenKind::LParen || K == TokenKind::LBracket || K == TokenKind::LBrace)
                    {
                        Delims.push_back(K);
                    }
                    else if (K == TokenKind::RParen)
                    {
                        if (Delims.empty() || Delims.back() != TokenKind::LParen)
                        {
                            return false;
                        }
                        Delims.pop_back();
                    }
                    else if (K == TokenKind::RBracket)
                    {
                        if (Delims.empty() || Delims.back() != TokenKind::LBracket)
                        {
                            return false;
                        }
                        Delims.pop_back();
                    }
                    else if (K == TokenKind::RBrace)
                    {
                        if (Delims.empty() || Delims.back() != TokenKind::LBrace)
                        {
                            return false;
                        }
                        Delims.pop_back();
                    }
                }
                return Delims.empty();
            };

            for (std::size_t I = 0U; I < Tokens.size(); ++I)
            {
                const TokenKind K = Tokens[I].Kind;
                if (K == TokenKind::HashIf)
                {
                    // Must be followed by parenthesized non-empty condition.
                    if (I + 2U >= Tokens.size() || !Tokens[I + 1U].is(TokenKind::LParen))
                    {
                        return false;
                    }
                    int Depth = 0;
                    std::size_t J = I + 1U;
                    for (; J < Tokens.size() && !Tokens[J].is(TokenKind::EndOfFile); ++J)
                    {
                        if (Tokens[J].is(TokenKind::LParen))
                        {
                            ++Depth;
                        }
                        else if (Tokens[J].is(TokenKind::RParen))
                        {
                            if (--Depth == 0)
                            {
                                break;
                            }
                        }
                    }
                    if (Depth != 0 || J == I + 2U)
                    {
                        return false;
                    }
                    OpenSection Sec;
                    Sec.StartIdx = I;
                    Sec.CurrentBranchStart = J + 1U;
                    Stack.push_back(std::move(Sec));
                    I = J;
                }
                else if (K == TokenKind::HashElif)
                {
                    if (Stack.empty() || Stack.back().SawElse)
                    {
                        return false;
                    }
                    Stack.back().BranchRanges.emplace_back(Stack.back().CurrentBranchStart, I);
                    if (I + 2U >= Tokens.size() || !Tokens[I + 1U].is(TokenKind::LParen))
                    {
                        return false;
                    }
                    int Depth = 0;
                    std::size_t J = I + 1U;
                    for (; J < Tokens.size() && !Tokens[J].is(TokenKind::EndOfFile); ++J)
                    {
                        if (Tokens[J].is(TokenKind::LParen))
                        {
                            ++Depth;
                        }
                        else if (Tokens[J].is(TokenKind::RParen))
                        {
                            if (--Depth == 0)
                            {
                                break;
                            }
                        }
                    }
                    if (Depth != 0 || J == I + 2U)
                    {
                        return false;
                    }
                    Stack.back().CurrentBranchStart = J + 1U;
                    I = J;
                }
                else if (K == TokenKind::HashElse)
                {
                    if (Stack.empty() || Stack.back().SawElse)
                    {
                        return false;
                    }
                    Stack.back().BranchRanges.emplace_back(Stack.back().CurrentBranchStart, I);
                    Stack.back().SawElse = true;
                    Stack.back().CurrentBranchStart = I + 1U;
                }
                else if (K == TokenKind::HashEndif)
                {
                    if (Stack.empty())
                    {
                        return false;
                    }
                    OpenSection Top = std::move(Stack.back());
                    Stack.pop_back();
                    Top.BranchRanges.emplace_back(Top.CurrentBranchStart, I);
                    bool AllBal = true;
                    for (const auto& [Lo, Hi] : Top.BranchRanges)
                    {
                        if (!BranchIsBalanced(Lo, Hi))
                        {
                            AllBal = false;
                            break;
                        }
                    }
                    if (Stack.empty())
                    {
                        CondSectionInfo Info;
                        Info.BeginTokenIdx = Top.StartIdx;
                        Info.EndTokenIdx = I;
                        Info.BeginByte = Tokens[Top.StartIdx].Span.getBegin().getByteOffset();
                        Info.EndByte = Tokens[I].Span.getEnd().getByteOffset();
                        Info.BalancedDelimiters = AllBal;
                        OutSections.push_back(Info);
                    }
                }
            }
            return Stack.empty();
        }

        // Collect all `quote { ... }` / `quote[Expr] { ... }` / `quote (...)` byte ranges to protect verbatim.
        std::vector<ByteSpan> collectQuoteRanges(const std::vector<Token>& Tokens)
        {
            std::vector<ByteSpan> Out;
            for (std::size_t I = 0U; I < Tokens.size(); ++I)
            {
                if (!Tokens[I].is(TokenKind::KwQuote))
                {
                    continue;
                }
                std::size_t OpenIdx = I + 1U;
                if (OpenIdx >= Tokens.size())
                {
                    continue;
                }
                // Skip optional `[ Expr ]` type slot on `quote[Kind] { ... }` (Ink-grammar-Rules.bnf QuoteExpr).
                if (Tokens[OpenIdx].is(TokenKind::LBracket))
                {
                    int BracketDepth = 0;
                    std::size_t K = OpenIdx;
                    for (; K < Tokens.size() && !Tokens[K].is(TokenKind::EndOfFile); ++K)
                    {
                        if (Tokens[K].is(TokenKind::LBracket))
                        {
                            ++BracketDepth;
                        }
                        else if (Tokens[K].is(TokenKind::RBracket))
                        {
                            if (--BracketDepth == 0)
                            {
                                break;
                            }
                        }
                    }
                    if (BracketDepth != 0 || K + 1U >= Tokens.size())
                    {
                        continue;
                    }
                    OpenIdx = K + 1U;
                }
                const TokenKind OpenK = Tokens[OpenIdx].Kind;
                if (OpenK != TokenKind::LBrace && OpenK != TokenKind::LParen)
                {
                    continue;
                }
                const TokenKind CloseK = (OpenK == TokenKind::LBrace) ? TokenKind::RBrace : TokenKind::RParen;
                int Depth = 0;
                std::size_t J = OpenIdx;
                for (; J < Tokens.size() && !Tokens[J].is(TokenKind::EndOfFile); ++J)
                {
                    if (Tokens[J].Kind == OpenK)
                    {
                        ++Depth;
                    }
                    else if (Tokens[J].Kind == CloseK)
                    {
                        if (--Depth == 0)
                        {
                            break;
                        }
                    }
                }
                if (Depth == 0 && J < Tokens.size())
                {
                    Out.push_back(ByteSpan{Tokens[I].Span.getBegin().getByteOffset(), Tokens[J].Span.getEnd().getByteOffset()});
                    I = J;
                }
            }
            return Out;
        }

        bool isProtectedOffset(std::size_t Offset, std::span<const ByteSpan> Protected) noexcept
        {
            for (const auto& Sp : Protected)
            {
                if (Offset >= Sp.Begin && Offset < Sp.End)
                {
                    return true;
                }
            }
            return false;
        }

        // Determine if two tokens had zero bytes between them in the original source.
        bool areAdjacent(const Token& Left, const Token& Right) noexcept
        {
            return Left.Span.getEnd().getByteOffset() == Right.Span.getBegin().getByteOffset();
        }

        // Must preserve exact adjacency (either adjacent or separated, never flipped!) for lexical contract pairs.
        bool isAdjacencySensitivePair(const Token& Left, const Token& Right, std::string_view LeftRaw, std::string_view RightRaw) noexcept
        {
            // Consecutive unary signs: `- -x` vs `--x`, `+ +x` vs `++x` (op-prefix-signs).
            if ((Left.is(TokenKind::Minus) && Right.is(TokenKind::Minus)) || (Left.is(TokenKind::Plus) && Right.is(TokenKind::Plus)))
            {
                return true;
            }
            if ((Left.is(TokenKind::Amp) && Right.is(TokenKind::Amp)) || (LeftRaw == "?" && Right.is(TokenKind::Dot)))
            {
                return true;
            }
            if (Left.is(TokenKind::Bang) && (Right.is(TokenKind::KwIn) || Right.is(TokenKind::KwIs)))
            {
                return true;
            }
            if (LeftRaw == "$" || LeftRaw == "$$" || LeftRaw == "#" || RightRaw == "(" || RightRaw == "{" || RightRaw == "#")
            {
                if (LeftRaw.starts_with('$') || (Left.is(TokenKind::Hash) && Right.is(TokenKind::LParen)))
                {
                    return true;
                }
            }
            if (Left.is(TokenKind::Dot) && Right.is(TokenKind::Dot))
            {
                return true;
            }
            if (Left.is(TokenKind::Greater) && Right.is(TokenKind::Greater))
            {
                return true;
            }
            return false;
        }

        // Check whether formatting needs a single space between two tokens on the same line.
        bool needsSpaceBetween(const Token& Left, const Token& Right, std::string_view LeftRaw, std::string_view RightRaw, bool OriginallyAdjacent) noexcept
        {
            if (isAdjacencySensitivePair(Left, Right, LeftRaw, RightRaw))
            {
                return !OriginallyAdjacent;
            }
            // Preserve required spaces around relative dots in `from .. import foo;` and `from . import bar;`.
            if ((Left.is(TokenKind::KwFrom) && Right.isOneOf(TokenKind::Dot, TokenKind::DotDot)) || (Left.isOneOf(TokenKind::Dot, TokenKind::DotDot) && Right.is(TokenKind::KwImport)))
            {
                return true;
            }
            if (Left.isOneOf(TokenKind::LParen, TokenKind::LBracket, TokenKind::Dot, TokenKind::Bang, TokenKind::Tilde))
            {
                return false;
            }
            if (Right.isOneOf(TokenKind::RParen, TokenKind::RBracket, TokenKind::Comma, TokenKind::Semicolon, TokenKind::Dot, TokenKind::Colon))
            {
                return false;
            }
            // Keep `#[attr]` tight.
            if (Left.is(TokenKind::Hash) && Right.is(TokenKind::LBracket))
            {
                return false;
            }
            // Keep unary prefix operators tight if originally adjacent (`&self`, `*ptr`, `-1`, `!cond`).
            if (OriginallyAdjacent && Left.isOneOf(TokenKind::Amp, TokenKind::Star, TokenKind::Minus, TokenKind::Plus, TokenKind::Bang))
            {
                return false;
            }
            // Keep function call `foo(x)` and generic `Vec[T]` tight when originally adjacent or identifier -> `(`/ `[`.
            if ((Left.is(TokenKind::Identifier) || Left.is(TokenKind::RParen) || Left.is(TokenKind::RBracket)) && Right.isOneOf(TokenKind::LParen, TokenKind::LBracket))
            {
                return false;
            }
            // Keep `#if (cond)` spaced, `if (cond)` spaced, `func foo(` tight on `(`.
            if (Left.isOneOf(TokenKind::KwIf, TokenKind::KwWhile, TokenKind::KwFor, TokenKind::KwSwitch, TokenKind::HashIf, TokenKind::HashElif) && Right.is(TokenKind::LParen))
            {
                return true;
            }
            if (Left.is(TokenKind::Comma) || Left.is(TokenKind::Colon) || Left.is(TokenKind::Semicolon))
            {
                return true;
            }
            if (Right.is(TokenKind::LBrace))
            {
                return true;
            }
            if (Left.is(TokenKind::LBrace) && Right.is(TokenKind::RBrace))
            {
                return false;
            }
            if (Left.is(TokenKind::LBrace) || Right.is(TokenKind::RBrace))
            {
                return true;
            }
            // Binary operators, arrows, assignments, keywords, identifiers.
            if (Left.isOneOf(TokenKind::Assign, TokenKind::PlusAssign, TokenKind::MinusAssign, TokenKind::StarAssign, TokenKind::SlashAssign, TokenKind::PercentAssign, TokenKind::AmpAssign, TokenKind::PipeAssign, TokenKind::CaretAssign, TokenKind::ShiftLeftAssign, TokenKind::ShiftRightAssign, TokenKind::EqualEqual, TokenKind::BangEqual, TokenKind::Less, TokenKind::LessEqual, TokenKind::Greater, TokenKind::GreaterEqual, TokenKind::Arrow, TokenKind::FatArrow, TokenKind::Plus, TokenKind::Minus, TokenKind::Star, TokenKind::Slash, TokenKind::Percent, TokenKind::AmpAmp, TokenKind::PipePipe, TokenKind::Amp, TokenKind::Pipe, TokenKind::Caret))
            {
                return true;
            }
            if (Right.isOneOf(TokenKind::Assign, TokenKind::PlusAssign, TokenKind::MinusAssign, TokenKind::StarAssign, TokenKind::SlashAssign, TokenKind::PercentAssign, TokenKind::AmpAssign, TokenKind::PipeAssign, TokenKind::CaretAssign, TokenKind::ShiftLeftAssign, TokenKind::ShiftRightAssign, TokenKind::EqualEqual, TokenKind::BangEqual, TokenKind::Less, TokenKind::LessEqual, TokenKind::Greater, TokenKind::GreaterEqual, TokenKind::Arrow, TokenKind::FatArrow, TokenKind::Plus, TokenKind::Minus, TokenKind::Star, TokenKind::Slash, TokenKind::Percent, TokenKind::AmpAmp, TokenKind::PipePipe, TokenKind::Pipe, TokenKind::Caret))
            {
                return true;
            }
            if (Left.is(TokenKind::Identifier) || Right.is(TokenKind::Identifier))
            {
                return true;
            }
            return !OriginallyAdjacent;
        }

        // Check if any token at or after AfterIdx could contribute a PrePruneOrdinal position item to ffi-type-key
        // (docs/semantic/09-layout-and-ffi.md#ffi-type-key): expansion tokens ($, @, ..., for) and introducing keywords
        // (lambda, quote, func, extend, decorator, using, struct, class, union, enum, interface, attribute).
        bool hasSubsequentTypeKeyPositionToken(const std::vector<Token>& Tokens, std::size_t AfterIdx) noexcept
        {
            for (std::size_t I = AfterIdx; I < Tokens.size(); ++I)
            {
                if (Tokens[I].isOneOf(TokenKind::KwLambda, TokenKind::KwQuote, TokenKind::Dollar, TokenKind::At, TokenKind::Ellipsis, TokenKind::KwFor, TokenKind::KwFunc, TokenKind::KwExtend, TokenKind::KwDecorator, TokenKind::KwUsing, TokenKind::KwStruct, TokenKind::KwClass, TokenKind::KwUnion, TokenKind::KwEnum, TokenKind::KwInterface, TokenKind::KwAttribute))
                {
                    return true;
                }
            }
            return false;
        }

        struct ImportDeclSpan
        {
                std::size_t FirstTok = 0U;
                std::size_t LastTok = 0U; // inclusive (Semicolon)
                std::size_t StartByte = 0U;
                std::size_t EndByte = 0U;
                std::string ModulePath;
                std::string RootSegment;
                std::string RawText;
        };

        struct RecordedSortRun
        {
                std::size_t FirstTokenIdx = 0U;
                std::size_t EndTokenIdx = 0U; // exclusive
                std::vector<std::pair<std::size_t, std::size_t>> NewOrderTokenRanges;
        };

        // Detect sortable contiguous top-level `import a.b;` runs outside #if / quote, with no attributes, no aliases, no interleaved comments, and distinct root bindings.
        std::string applySortImportsPass(std::string_view SourceText, const std::vector<Token>& Tokens, const std::vector<TriviaToken>& Trivia, std::span<const ByteSpan> Protected, std::vector<RecordedSortRun>& OutRecorded)
        {
            // Index comments by byte range to ensure no comments attach to or sit between sorted imports.
            std::vector<ByteSpan> CommentSpans;
            for (const auto& T : Trivia)
            {
                if (T.Kind == TriviaKind::LineComment || T.Kind == TriviaKind::BlockComment)
                {
                    CommentSpans.push_back(ByteSpan{T.Span.getBegin().getByteOffset(), T.Span.getEnd().getByteOffset()});
                }
            }
            auto HasCommentIn = [&](std::size_t Lo, std::size_t Hi) -> bool
            {
                for (const auto& C : CommentSpans)
                {
                    if (C.End > Lo && C.Begin < Hi)
                    {
                        return true;
                    }
                }
                return false;
            };

            std::vector<ImportDeclSpan> Decls;
            int BraceDepth = 0;
            for (std::size_t I = 0U; I < Tokens.size(); ++I)
            {
                const Token& Tok = Tokens[I];
                if (Tok.is(TokenKind::LBrace))
                {
                    ++BraceDepth;
                    continue;
                }
                if (Tok.is(TokenKind::RBrace))
                {
                    if (BraceDepth > 0)
                    {
                        --BraceDepth;
                    }
                    continue;
                }
                if (BraceDepth != 0 || !Tok.is(TokenKind::KwImport))
                {
                    continue;
                }
                // Reject attributed imports (preceded by `]` of `#[...]`).
                if (I > 0U && Tokens[I - 1U].is(TokenKind::RBracket))
                {
                    continue;
                }
                const std::size_t StartByte = Tok.Span.getBegin().getByteOffset();
                if (isProtectedOffset(StartByte, Protected))
                {
                    continue;
                }
                // Match strictly `import ident ('.' ident)* ';'`.
                std::size_t J = I + 1U;
                std::string Path;
                std::string RootSeg;
                bool Valid = true;
                while (J < Tokens.size() && Tokens[J].is(TokenKind::Identifier))
                {
                    const std::string_view Seg = core::sourceTextInRange(SourceText, Tokens[J].Span);
                    if (RootSeg.empty())
                    {
                        RootSeg = std::string(Seg);
                    }
                    if (!Path.empty())
                    {
                        Path.push_back('.');
                    }
                    Path.append(Seg);
                    ++J;
                    if (J < Tokens.size() && Tokens[J].is(TokenKind::Dot))
                    {
                        ++J;
                        if (J >= Tokens.size() || !Tokens[J].is(TokenKind::Identifier))
                        {
                            Valid = false;
                            break;
                        }
                    }
                    else
                    {
                        break;
                    }
                }
                if (!Valid || Path.empty() || J >= Tokens.size() || !Tokens[J].is(TokenKind::Semicolon))
                {
                    continue;
                }
                const std::size_t EndByte = Tokens[J].Span.getEnd().getByteOffset();
                if (isProtectedOffset(EndByte - 1U, Protected) || HasCommentIn(StartByte, EndByte))
                {
                    continue;
                }
                ImportDeclSpan Decl;
                Decl.FirstTok = I;
                Decl.LastTok = J;
                Decl.StartByte = StartByte;
                Decl.EndByte = EndByte;
                Decl.ModulePath = std::move(Path);
                Decl.RootSegment = std::move(RootSeg);
                Decl.RawText = std::string(SourceText.substr(StartByte, EndByte - StartByte));
                Decls.push_back(std::move(Decl));
                I = J;
            }

            if (Decls.size() < 2U)
            {
                return std::string(SourceText);
            }

            // Group contiguous runs (no tokens, no comments, no blank lines between consecutive imports).
            struct RewriteOp
            {
                    std::size_t StartByte = 0U;
                    std::size_t EndByte = 0U;
                    std::string Replacement;
            };
            std::vector<RewriteOp> Ops;

            std::size_t RunStart = 0U;
            while (RunStart < Decls.size())
            {
                std::size_t RunEnd = RunStart + 1U;
                while (RunEnd < Decls.size())
                {
                    const auto& Prev = Decls[RunEnd - 1U];
                    const auto& Cur = Decls[RunEnd];
                    if (Cur.FirstTok != Prev.LastTok + 1U)
                    {
                        break;
                    }
                    if (HasCommentIn(Prev.EndByte, Cur.StartByte))
                    {
                        break;
                    }
                    const std::string_view Between = SourceText.substr(Prev.EndByte, Cur.StartByte - Prev.EndByte);
                    std::size_t Newlines = 0U;
                    for (const char Ch : Between)
                    {
                        if (Ch == '\n')
                        {
                            ++Newlines;
                        }
                    }
                    if (Newlines > 1U)
                    {
                        break;
                    }
                    ++RunEnd;
                }

                if (RunEnd - RunStart >= 2U)
                {
                    // Ensure distinct root bindings and no preceding doc comment attached to first import.
                    std::unordered_set<std::string> Roots;
                    bool DistinctRoots = true;
                    for (std::size_t K = RunStart; K < RunEnd; ++K)
                    {
                        if (!Roots.insert(Decls[K].RootSegment).second)
                        {
                            DistinctRoots = false;
                            break;
                        }
                    }
                    // Check if there is a doc comment immediately preceding RunStart.
                    bool PrecededByComment = false;
                    const std::size_t PrevTokEnd = (Decls[RunStart].FirstTok > 0U) ? Tokens[Decls[RunStart].FirstTok - 1U].Span.getEnd().getByteOffset() : 0U;
                    if (HasCommentIn(PrevTokEnd, Decls[RunStart].StartByte))
                    {
                        PrecededByComment = true;
                    }

                    if (DistinctRoots && !PrecededByComment)
                    {
                        std::vector<std::size_t> Order;
                        for (std::size_t K = RunStart; K < RunEnd; ++K)
                        {
                            Order.push_back(K);
                        }
                        std::ranges::stable_sort(Order, [&](std::size_t A, std::size_t B)
                                                 {
                                                     return Decls[A].ModulePath < Decls[B].ModulePath;
                                                 });
                        bool ChangedOrder = false;
                        for (std::size_t K = 0U; K < Order.size(); ++K)
                        {
                            if (Order[K] != RunStart + K)
                            {
                                ChangedOrder = true;
                                break;
                            }
                        }
                        if (ChangedOrder)
                        {
                            std::string Replaced;
                            RecordedSortRun Rec;
                            Rec.FirstTokenIdx = Decls[RunStart].FirstTok;
                            Rec.EndTokenIdx = Decls[RunEnd - 1U].LastTok + 1U;
                            for (std::size_t K = 0U; K < Order.size(); ++K)
                            {
                                if (K > 0U)
                                {
                                    Replaced.push_back('\n');
                                }
                                Replaced.append(Decls[Order[K]].RawText);
                                Rec.NewOrderTokenRanges.emplace_back(Decls[Order[K]].FirstTok, Decls[Order[K]].LastTok + 1U);
                            }
                            Ops.push_back(RewriteOp{Decls[RunStart].StartByte, Decls[RunEnd - 1U].EndByte, std::move(Replaced)});
                            OutRecorded.push_back(std::move(Rec));
                        }
                    }
                }
                RunStart = RunEnd;
            }

            if (Ops.empty())
            {
                return std::string(SourceText);
            }
            std::string Out;
            std::size_t Cursor = 0U;
            for (const auto& Op : Ops)
            {
                Out.append(SourceText.substr(Cursor, Op.StartByte - Cursor));
                Out.append(Op.Replacement);
                Cursor = Op.EndByte;
            }
            Out.append(SourceText.substr(Cursor));
            return Out;
        }

        // Insert missing trailing commas in non-empty multiline call/bracket lists outside #if / quote,
        // ONLY when doing so does not shift PrePruneOrdinal of any subsequent lambda-introducing token.
        std::string applyTrailingCommaPass(std::string_view SourceText, const std::vector<Token>& Tokens, std::span<const ByteSpan> Protected, std::vector<std::size_t>& OutInsertedAfterTokenIdx)
        {
            struct Insertion
            {
                    std::size_t Offset = 0U;
                    std::size_t AfterTokIdx = 0U;
            };
            std::vector<Insertion> Insertions;

            for (std::size_t I = 0U; I < Tokens.size(); ++I)
            {
                const Token& Open = Tokens[I];
                if (!Open.is(TokenKind::LParen) && !Open.is(TokenKind::LBracket))
                {
                    continue;
                }
                // Only apply to call ArgumentList `callee(...)` or bracket list literal `[...]` (skip `if (...)`, `while (...)`, `for (...)`, `switch (...)`, `func (...)`).
                if (Open.is(TokenKind::LParen))
                {
                    if (I == 0U || !Tokens[I - 1U].isOneOf(TokenKind::Identifier, TokenKind::RParen, TokenKind::RBracket))
                    {
                        continue;
                    }
                    // Skip function declarations, including generic and interface-qualified ones:
                    // `func name(...)`, `func name[T, ...](...)`, `func Iface.method[T](...)`.
                    const auto IsFuncDeclParen = [&](std::size_t ParenIdx) -> bool
                    {
                        std::size_t Cursor = ParenIdx;
                        if (Cursor >= 2U && Tokens[Cursor - 1U].is(TokenKind::RBracket))
                        {
                            int BracketDepth = 0;
                            bool Matched = false;
                            for (std::size_t K = Cursor; K-- > 0U;)
                            {
                                if (Tokens[K].is(TokenKind::RBracket))
                                {
                                    ++BracketDepth;
                                }
                                else if (Tokens[K].is(TokenKind::LBracket))
                                {
                                    if (--BracketDepth == 0)
                                    {
                                        Cursor = K;
                                        Matched = true;
                                        break;
                                    }
                                }
                            }
                            if (!Matched)
                            {
                                return false;
                            }
                        }
                        while (Cursor > 0U && Tokens[Cursor - 1U].isOneOf(TokenKind::Identifier, TokenKind::Dot))
                        {
                            --Cursor;
                        }
                        return Cursor > 0U && Tokens[Cursor - 1U].is(TokenKind::KwFunc);
                    };
                    if (IsFuncDeclParen(I))
                    {
                        continue;
                    }
                }
                else
                {
                    // Skip attribute `#[...]`, placement `new [...]`, pack-index `...[...]`, and subscript/generic `[...]`
                    // where the grammar forbids a trailing comma or distinguishes array repeat `[v; n]`.
                    if (I > 0U && Tokens[I - 1U].isOneOf(TokenKind::Hash, TokenKind::KwNew, TokenKind::Ellipsis, TokenKind::Identifier, TokenKind::RParen, TokenKind::RBracket, TokenKind::KwSelf, TokenKind::KwSuper, TokenKind::KwTemplate))
                    {
                        continue;
                    }
                }

                const TokenKind CloseK = Open.is(TokenKind::LParen) ? TokenKind::RParen : TokenKind::RBracket;
                int Depth = 0;
                bool HasTopLevelSemicolon = false;
                std::size_t J = I;
                for (; J < Tokens.size() && !Tokens[J].is(TokenKind::EndOfFile); ++J)
                {
                    if (Tokens[J].Kind == Open.Kind)
                    {
                        ++Depth;
                    }
                    else if (Tokens[J].Kind == CloseK)
                    {
                        if (--Depth == 0)
                        {
                            break;
                        }
                    }
                    else if (Depth == 1 && Tokens[J].is(TokenKind::Semicolon))
                    {
                        HasTopLevelSemicolon = true;
                    }
                }
                if (Depth != 0 || J <= I + 1U || J >= Tokens.size())
                {
                    continue;
                }
                if (Open.is(TokenKind::LBracket) && HasTopLevelSemicolon)
                {
                    // Repeat array literal `[expr; count]` does NOT allow a trailing comma.
                    continue;
                }
                const std::size_t OpenOff = Open.Span.getBegin().getByteOffset();
                const std::size_t CloseOff = Tokens[J].Span.getEnd().getByteOffset();
                if (isProtectedOffset(OpenOff, Protected) || isProtectedOffset(CloseOff - 1U, Protected))
                {
                    continue;
                }
                // Must be multiline (contains '\n' between open and close) and non-empty.
                const std::string_view SpanText = SourceText.substr(OpenOff, CloseOff - OpenOff);
                if (SpanText.find('\n') == std::string_view::npos)
                {
                    continue;
                }
                const Token& LastItem = Tokens[J - 1U];
                if (LastItem.is(TokenKind::Comma))
                {
                    continue;
                }
                // Ensure the closing delimiter is on a new line after LastItem.
                const std::size_t LastEnd = LastItem.Span.getEnd().getByteOffset();
                const std::size_t CloseBegin = Tokens[J].Span.getBegin().getByteOffset();
                if (SourceText.substr(LastEnd, CloseBegin - LastEnd).find('\n') == std::string_view::npos)
                {
                    continue;
                }
                // Guard PrePruneOrdinal stability for any subsequent position-sensitive token (ffi-type-key)!
                if (hasSubsequentTypeKeyPositionToken(Tokens, J))
                {
                    continue;
                }
                Insertions.push_back(Insertion{LastEnd, J - 1U});
            }

            if (Insertions.empty())
            {
                return std::string(SourceText);
            }
            std::ranges::sort(Insertions, {}, &Insertion::Offset);
            std::string Out;
            std::size_t Cursor = 0U;
            for (const auto& Ins : Insertions)
            {
                if (Ins.Offset < Cursor)
                {
                    continue;
                }
                Out.append(SourceText.substr(Cursor, Ins.Offset - Cursor));
                Out.push_back(',');
                Cursor = Ins.Offset;
                OutInsertedAfterTokenIdx.push_back(Ins.AfterTokIdx);
            }
            Out.append(SourceText.substr(Cursor));
            return Out;
        }

        // Format whitespace & indentation using lossless token + trivia stream while preserving protected ranges verbatim.
        std::string formatWhitespaceAndLayout(std::string_view SourceText, const std::vector<Token>& Tokens, const std::vector<TriviaToken>& Trivia, std::span<const ByteSpan> Protected, const FormatConfig& Config)
        {
            const std::string NewlineStr = [&]() -> std::string
            {
                if (Config.Newlines == NewlineStyle::Crlf)
                {
                    return "\r\n";
                }
                if (Config.Newlines == NewlineStyle::Preserve)
                {
                    if (SourceText.find("\r\n") != std::string_view::npos)
                    {
                        return "\r\n";
                    }
                }
                return "\n";
            }();

            auto MakeIndent = [&](int Level) -> std::string
            {
                if (Level <= 0)
                {
                    return {};
                }
                if (Config.UseTabs)
                {
                    return std::string(static_cast<std::size_t>(Level), '\t');
                }
                return std::string(static_cast<std::size_t>(Level) * Config.IndentWidth, ' ');
            };

            // Merge tokens and non-whitespace trivia (comments, newlines) in exact byte order.
            enum class ItemKind : std::uint8_t
            {
                Tok,
                Comment,
                Newline,
            };
            struct StreamItem
            {
                    ItemKind Kind = ItemKind::Tok;
                    std::size_t Begin = 0U;
                    std::size_t End = 0U;
                    std::size_t TokenIdx = 0U;
                    TriviaKind TrivKind = TriviaKind::Whitespace;
            };

            std::vector<StreamItem> Items;
            Items.reserve(Tokens.size() + Trivia.size());
            for (std::size_t I = 0U; I < Tokens.size(); ++I)
            {
                if (Tokens[I].is(TokenKind::EndOfFile))
                {
                    continue;
                }
                Items.push_back(StreamItem{ItemKind::Tok, Tokens[I].Span.getBegin().getByteOffset(), Tokens[I].Span.getEnd().getByteOffset(), I, TriviaKind::Whitespace});
            }
            for (const auto& Tr : Trivia)
            {
                if (Tr.Kind == TriviaKind::Whitespace)
                {
                    continue;
                }
                Items.push_back(StreamItem{Tr.Kind == TriviaKind::Newline ? ItemKind::Newline : ItemKind::Comment, Tr.Span.getBegin().getByteOffset(), Tr.Span.getEnd().getByteOffset(), 0U, Tr.Kind});
            }
            std::ranges::sort(Items, [](const StreamItem& A, const StreamItem& B)
                              {
                                  if (A.Begin != B.Begin)
                                  {
                                      return A.Begin < B.Begin;
                                  }
                                  return A.End < B.End;
                              });

            // Walk line-by-line (emitting protected ranges verbatim whenever encountered!).
            std::string Out;
            Out.reserve(SourceText.size() + 64U);
            int IndentLevel = 0;
            std::size_t Idx = 0U;
            std::size_t ConsecutiveBlankLines = 0U;
            bool HasEmittedAnyContent = false;

            while (Idx < Items.size())
            {
                // If current item starts inside a protected range, copy the entire protected range verbatim!
                const ByteSpan* HitProtected = nullptr;
                for (const auto& P : Protected)
                {
                    if (Items[Idx].Begin >= P.Begin && Items[Idx].Begin < P.End)
                    {
                        HitProtected = &P;
                        break;
                    }
                }
                if (HitProtected != nullptr)
                {
                    const std::size_t CopyBegin = HitProtected->Begin;
                    const std::size_t CopyEnd = HitProtected->End;
                    const bool MidLine = !Out.empty() && !Out.ends_with('\n');
                    if (MidLine)
                    {
                        // Inline protected block (e.g. `const q = quote { 1 };` or `foo(quote[Expr] { x })`):
                        // emit a single separating space if needed and copy strictly from CopyBegin without duplicating prefix tokens.
                        if (!Out.ends_with(' ') && !Out.ends_with('\t') && !Out.ends_with('(') && !Out.ends_with('[') && !Out.ends_with('{'))
                        {
                            Out.push_back(' ');
                        }
                        Out.append(SourceText.substr(CopyBegin, CopyEnd - CopyBegin));
                    }
                    else
                    {
                        // Start-of-line protected block: preserve only horizontal leading indentation on this line.
                        std::size_t LineStart = CopyBegin;
                        while (LineStart > 0U && (SourceText[LineStart - 1U] == ' ' || SourceText[LineStart - 1U] == '\t'))
                        {
                            --LineStart;
                        }
                        Out.append(SourceText.substr(LineStart, CopyEnd - LineStart));
                    }
                    HasEmittedAnyContent = true;
                    ConsecutiveBlankLines = 0U;
                    // Advance past all items inside the protected span.
                    while (Idx < Items.size() && Items[Idx].Begin < CopyEnd)
                    {
                        if (Items[Idx].Kind == ItemKind::Tok)
                        {
                            const TokenKind K = Tokens[Items[Idx].TokenIdx].Kind;
                            if (K == TokenKind::LBrace)
                            {
                                ++IndentLevel;
                            }
                            else if (K == TokenKind::RBrace && IndentLevel > 0)
                            {
                                --IndentLevel;
                            }
                        }
                        ++Idx;
                    }
                    if (Idx < Items.size() && Items[Idx].Kind == ItemKind::Newline)
                    {
                        Out.append(NewlineStr);
                        ++Idx;
                    }
                    continue;
                }

                // Collect all items on this physical line up to the next Newline.
                std::size_t LineEndIdx = Idx;
                while (LineEndIdx < Items.size() && Items[LineEndIdx].Kind != ItemKind::Newline)
                {
                    // Stop before entering a protected block mid-line so protected block gets handled cleanly.
                    if (isProtectedOffset(Items[LineEndIdx].Begin, Protected))
                    {
                        break;
                    }
                    ++LineEndIdx;
                }

                if (LineEndIdx == Idx)
                {
                    // Blank line! Collapse >1 consecutive blank lines to at most 1.
                    if (HasEmittedAnyContent && ConsecutiveBlankLines == 0U)
                    {
                        Out.append(NewlineStr);
                        ++ConsecutiveBlankLines;
                    }
                    ++Idx;
                    continue;
                }

                ConsecutiveBlankLines = 0U;

                // Check if line starts with closing delimiter or preprocessor directive (`#if`/`#elif`/`#else`/`#endif`) or `case`/`default`.
                int LineIndent = IndentLevel;
                bool IsPreprocDirective = false;
                if (Items[Idx].Kind == ItemKind::Tok)
                {
                    const TokenKind FirstK = Tokens[Items[Idx].TokenIdx].Kind;
                    if (FirstK == TokenKind::HashIf || FirstK == TokenKind::HashElif || FirstK == TokenKind::HashElse || FirstK == TokenKind::HashEndif)
                    {
                        IsPreprocDirective = true;
                        LineIndent = 0;
                    }
                    else if (FirstK == TokenKind::RBrace || FirstK == TokenKind::RParen || FirstK == TokenKind::RBracket)
                    {
                        LineIndent = std::max(0, LineIndent - 1);
                    }
                }

                // Handle Allman vs SameLine brace style for lines ending with `{`.
                bool SplitTrailingBraceToAllman = false;
                if (Config.Braces == BraceStyle::Allman && !IsPreprocDirective && LineEndIdx > Idx + 1U && Items[LineEndIdx - 1U].Kind == ItemKind::Tok && Tokens[Items[LineEndIdx - 1U].TokenIdx].is(TokenKind::LBrace))
                {
                    // Only split if there is no comment or inline `}` on the same line and it's not an empty `{}` or aggregate literal.
                    const Token& PrevBeforeBrace = Tokens[Items[LineEndIdx - 2U].TokenIdx];
                    if (Items[LineEndIdx - 2U].Kind == ItemKind::Tok && !PrevBeforeBrace.isOneOf(TokenKind::Assign, TokenKind::LParen, TokenKind::LBracket, TokenKind::Comma, TokenKind::KwQuote))
                    {
                        SplitTrailingBraceToAllman = true;
                    }
                }

                // Emit line content!
                const bool ContinuingInline = !Out.empty() && !Out.ends_with('\n');
                const bool StartsWithMultilineString = Items[Idx].Kind == ItemKind::Tok && isMultilineStringToken(Tokens[Items[Idx].TokenIdx], SourceText.substr(Items[Idx].Begin, Items[Idx].End - Items[Idx].Begin));
                if (!ContinuingInline && !StartsWithMultilineString)
                {
                    Out.append(MakeIndent(LineIndent));
                }
                else if (ContinuingInline)
                {
                    if (Items[Idx].Kind == ItemKind::Comment)
                    {
                        Out.push_back(' ');
                    }
                    else if (Items[Idx].Kind == ItemKind::Tok && !Tokens[Items[Idx].TokenIdx].isOneOf(TokenKind::Semicolon, TokenKind::Comma, TokenKind::RParen, TokenKind::RBracket, TokenKind::Dot, TokenKind::Colon))
                    {
                        Out.push_back(' ');
                    }
                }

                const std::size_t EmitLimit = SplitTrailingBraceToAllman ? (LineEndIdx - 1U) : LineEndIdx;
                for (std::size_t P = Idx; P < EmitLimit; ++P)
                {
                    const auto& Cur = Items[P];
                    const std::string_view CurRaw = SourceText.substr(Cur.Begin, Cur.End - Cur.Begin);
                    if (P > Idx)
                    {
                        const auto& Prev = Items[P - 1U];
                        const std::string_view PrevRaw = SourceText.substr(Prev.Begin, Prev.End - Prev.Begin);
                        if (Cur.Kind == ItemKind::Comment || Prev.Kind == ItemKind::Comment)
                        {
                            Out.push_back(' ');
                        }
                        else
                        {
                            const Token& LeftTok = Tokens[Prev.TokenIdx];
                            const Token& RightTok = Tokens[Cur.TokenIdx];
                            const bool OrigAdj = areAdjacent(LeftTok, RightTok);
                            if (needsSpaceBetween(LeftTok, RightTok, PrevRaw, CurRaw, OrigAdj))
                            {
                                Out.push_back(' ');
                            }
                        }
                    }
                    Out.append(CurRaw);
                }

                if (SplitTrailingBraceToAllman)
                {
                    Out.append(NewlineStr);
                    Out.append(MakeIndent(LineIndent));
                    Out.push_back('{');
                }

                HasEmittedAnyContent = true;

                // Update indent depth across all tokens on this line.
                for (std::size_t P = Idx; P < LineEndIdx; ++P)
                {
                    if (Items[P].Kind != ItemKind::Tok)
                    {
                        continue;
                    }
                    const TokenKind K = Tokens[Items[P].TokenIdx].Kind;
                    if (K == TokenKind::LBrace || K == TokenKind::LParen || K == TokenKind::LBracket)
                    {
                        ++IndentLevel;
                    }
                    else if ((K == TokenKind::RBrace || K == TokenKind::RParen || K == TokenKind::RBracket) && IndentLevel > 0)
                    {
                        --IndentLevel;
                    }
                }

                Idx = LineEndIdx;
                if (Idx < Items.size() && Items[Idx].Kind == ItemKind::Newline)
                {
                    Out.append(NewlineStr);
                    ++Idx;
                }
            }

            // Ensure non-empty files end with a single newline.
            if (!Out.empty() && !Out.ends_with('\n'))
            {
                Out.append(NewlineStr);
            }
            return Out;
        }

        // Verify semantic/lexical equivalence of formatted output against original tokens + recorded transforms + doc comments + AST.
        bool verifyFormattedEquivalence(std::string_view OrigText, const std::vector<Token>& OrigTokens, const std::vector<TriviaToken>& OrigTrivia, std::string_view FormattedText, const std::vector<RecordedSortRun>& SortRuns, const std::vector<std::size_t>& InsertedCommaAfterToks, bool CheckFullAst)
        {
            core::SourceManager VerifySources;
            core::CollectingDiagnosticConsumer VerifyCollector;
            core::DiagnosticEngine VerifyDiag(VerifySources);
            core::ScopedDiagnosticConsumer VerifySub(VerifyDiag, VerifyCollector);
            frontend::FrontendContext VerifyFrontend(VerifySources, VerifyDiag);

            CollectingTriviaReceiver FmtTriviaRec;
            frontend::tokenizer::TokenizeOptions FmtOpts;
            FmtOpts.Trivia = &FmtTriviaRec;
            auto FmtBufRes = frontend::tokenizer::tryTokenize(VerifyFrontend, std::string(FormattedText), FmtOpts);
            if (!FmtBufRes || !FmtBufRes->succeeded())
            {
                return false;
            }
            const auto& FmtTokens = FmtBufRes->tokens();
            const auto& FmtTrivia = FmtTriviaRec.trivia();

            // 1. Verify doc comment groups text, group boundaries, and declaration attachment (fmt.md rule 1).
            struct DocGroupInfo
            {
                    std::vector<std::string_view> Lines;
                    bool Attached = false;
                    TokenKind NextTokenKind = TokenKind::EndOfFile;
                    std::string_view NextTokenRaw;

                    bool operator==(const DocGroupInfo&) const noexcept = default;
            };
            auto CollectDocGroups = [](std::string_view Text, const std::vector<Token>& Toks, const std::vector<TriviaToken>& Triv) -> std::vector<DocGroupInfo>
            {
                std::vector<DocGroupInfo> Groups;
                auto IsCleanSingleBreak = [](std::string_view Gap) -> bool
                {
                    std::size_t Breaks = 0U;
                    for (std::size_t K = 0U; K < Gap.size(); ++K)
                    {
                        if (Gap[K] == ' ' || Gap[K] == '\t')
                        {
                            continue;
                        }
                        if (Gap[K] == '\r')
                        {
                            if (K + 1U < Gap.size() && Gap[K + 1U] == '\n')
                            {
                                ++K;
                            }
                            ++Breaks;
                        }
                        else if (Gap[K] == '\n')
                        {
                            ++Breaks;
                        }
                        else
                        {
                            return false;
                        }
                    }
                    return Breaks == 1U;
                };
                std::vector<core::SourceRange> DocSpans;
                for (const auto& T : Triv)
                {
                    if (T.Kind == TriviaKind::LineComment && isDocCommentText(core::sourceTextInRange(Text, T.Span)))
                    {
                        DocSpans.push_back(T.Span);
                    }
                }
                std::size_t I = 0U;
                while (I < DocSpans.size())
                {
                    DocGroupInfo Group;
                    Group.Lines.push_back(core::sourceTextInRange(Text, DocSpans[I]));
                    std::size_t Last = I;
                    while (Last + 1U < DocSpans.size())
                    {
                        const std::size_t E0 = DocSpans[Last].getEnd().getByteOffset();
                        const std::size_t B1 = DocSpans[Last + 1U].getBegin().getByteOffset();
                        if (E0 <= B1 && B1 <= Text.size() && IsCleanSingleBreak(Text.substr(E0, B1 - E0)))
                        {
                            ++Last;
                            Group.Lines.push_back(core::sourceTextInRange(Text, DocSpans[Last]));
                        }
                        else
                        {
                            break;
                        }
                    }
                    const std::size_t GroupEnd = DocSpans[Last].getEnd().getByteOffset();
                    for (const auto& Tok : Toks)
                    {
                        if (Tok.is(TokenKind::EndOfFile))
                        {
                            break;
                        }
                        const std::size_t TB = Tok.Span.getBegin().getByteOffset();
                        if (TB >= GroupEnd)
                        {
                            Group.Attached = (TB <= Text.size() && IsCleanSingleBreak(Text.substr(GroupEnd, TB - GroupEnd)));
                            if (Group.Attached)
                            {
                                Group.NextTokenKind = Tok.Kind;
                                Group.NextTokenRaw = core::sourceTextInRange(Text, Tok.Span);
                            }
                            break;
                        }
                    }
                    Groups.push_back(std::move(Group));
                    I = Last + 1U;
                }
                return Groups;
            };
            if (CollectDocGroups(OrigText, OrigTokens, OrigTrivia) != CollectDocGroups(FormattedText, FmtTokens, FmtTrivia))
            {
                return false;
            }

            // 2. Build expected token stream by applying recorded SortImports and TrailingCommaMultiline to OrigTokens.
            struct ExpectedTok
            {
                    TokenKind Kind = TokenKind::EndOfFile;
                    std::string Raw;
                    bool CheckAdjWithPrev = false;
                    bool ExpectedAdjWithPrev = false;
            };

            std::unordered_set<std::size_t> CommaAfterSet(InsertedCommaAfterToks.begin(), InsertedCommaAfterToks.end());
            std::vector<ExpectedTok> Expected;
            Expected.reserve(OrigTokens.size() + InsertedCommaAfterToks.size());

            std::size_t SortIdx = 0U;
            for (std::size_t I = 0U; I < OrigTokens.size();)
            {
                if (SortIdx < SortRuns.size() && I == SortRuns[SortIdx].FirstTokenIdx)
                {
                    const auto& Run = SortRuns[SortIdx++];
                    for (const auto& [Lo, Hi] : Run.NewOrderTokenRanges)
                    {
                        for (std::size_t K = Lo; K < Hi; ++K)
                        {
                            Expected.push_back(ExpectedTok{OrigTokens[K].Kind, std::string(core::sourceTextInRange(OrigText, OrigTokens[K].Span)), false, false});
                        }
                    }
                    I = Run.EndTokenIdx;
                    continue;
                }
                const auto Raw = core::sourceTextInRange(OrigText, OrigTokens[I].Span);
                bool CheckAdj = false;
                bool OrigAdj = false;
                if (I > 0U && !OrigTokens[I].is(TokenKind::EndOfFile))
                {
                    const auto PrevRaw = core::sourceTextInRange(OrigText, OrigTokens[I - 1U].Span);
                    if (isAdjacencySensitivePair(OrigTokens[I - 1U], OrigTokens[I], PrevRaw, Raw))
                    {
                        CheckAdj = true;
                        OrigAdj = areAdjacent(OrigTokens[I - 1U], OrigTokens[I]);
                    }
                }
                Expected.push_back(ExpectedTok{OrigTokens[I].Kind, std::string(Raw), CheckAdj, OrigAdj});
                if (CommaAfterSet.contains(I))
                {
                    Expected.push_back(ExpectedTok{TokenKind::Comma, ",", false, false});
                }
                ++I;
            }

            if (Expected.size() != FmtTokens.size())
            {
                return false;
            }
            for (std::size_t I = 0U; I < Expected.size(); ++I)
            {
                if (Expected[I].Kind != FmtTokens[I].Kind)
                {
                    return false;
                }
                const auto FmtRaw = core::sourceTextInRange(FormattedText, FmtTokens[I].Span);
                if (Expected[I].Raw != FmtRaw)
                {
                    return false;
                }
                if (Expected[I].CheckAdjWithPrev && I > 0U)
                {
                    if (areAdjacent(FmtTokens[I - 1U], FmtTokens[I]) != Expected[I].ExpectedAdjWithPrev)
                    {
                        return false;
                    }
                }
            }

            // 3. Re-parse AST when branch-independent (no #if sections) to prove syntax validity and identical AST structure
            //    ignoring optional trailing commas and recorded SortImports reordering (fmt.md rule 5).
            if (CheckFullAst)
            {
                frontend::preprocessor::PreprocessorEnvironment DefaultEnv;
                auto OrigBufRes = frontend::tokenizer::tryTokenize(VerifyFrontend, std::string(OrigText));
                if (!OrigBufRes || !OrigBufRes->succeeded())
                {
                    return false;
                }
                const auto OrigPre = frontend::preprocessor::preprocess(VerifyFrontend, *OrigBufRes, DefaultEnv);
                const auto OrigParsed = frontend::parser::parse(VerifyFrontend, OrigPre);
                const auto FmtPre = frontend::preprocessor::preprocess(VerifyFrontend, *FmtBufRes, DefaultEnv);
                const auto FmtParsed = frontend::parser::parse(VerifyFrontend, FmtPre);
                if (!OrigParsed.Succeeded || !FmtParsed.Succeeded || OrigParsed.Root == nullptr || FmtParsed.Root == nullptr)
                {
                    return false;
                }
                if (SortRuns.empty())
                {
                    if (frontend::ast::dumpAst(*OrigParsed.Root) != frontend::ast::dumpAst(*FmtParsed.Root))
                    {
                        return false;
                    }
                }
                else
                {
                    if (OrigParsed.Root->Items.size() != FmtParsed.Root->Items.size())
                    {
                        return false;
                    }
                    std::vector<std::string> OrigImports;
                    std::vector<std::string> FmtImports;
                    std::vector<std::string> OrigOther;
                    std::vector<std::string> FmtOther;
                    for (const auto* D : OrigParsed.Root->Items)
                    {
                        if (D != nullptr && D->getKind() == frontend::ast::DeclKind::DirectImport)
                        {
                            OrigImports.push_back(frontend::ast::dumpDecl(*D));
                        }
                        else if (D != nullptr)
                        {
                            OrigOther.push_back(frontend::ast::dumpDecl(*D));
                        }
                    }
                    for (const auto* D : FmtParsed.Root->Items)
                    {
                        if (D != nullptr && D->getKind() == frontend::ast::DeclKind::DirectImport)
                        {
                            FmtImports.push_back(frontend::ast::dumpDecl(*D));
                        }
                        else if (D != nullptr)
                        {
                            FmtOther.push_back(frontend::ast::dumpDecl(*D));
                        }
                    }
                    std::ranges::sort(OrigImports);
                    std::ranges::sort(FmtImports);
                    if (OrigImports != FmtImports || OrigOther != FmtOther)
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        std::vector<core::TextEdit> computeMinimalEdits(std::string_view Original, std::string_view Formatted)
        {
            if (Original == Formatted)
            {
                return {};
            }
            std::size_t Prefix = 0U;
            const std::size_t MinLen = std::min(Original.size(), Formatted.size());
            while (Prefix < MinLen && Original[Prefix] == Formatted[Prefix])
            {
                ++Prefix;
            }
            std::size_t OrigEnd = Original.size();
            std::size_t FmtEnd = Formatted.size();
            while (OrigEnd > Prefix && FmtEnd > Prefix && Original[OrigEnd - 1U] == Formatted[FmtEnd - 1U])
            {
                --OrigEnd;
                --FmtEnd;
            }
            return {core::TextEdit{core::SourceRange::fromByteOffsets(Prefix, OrigEnd), std::string(Formatted.substr(Prefix, FmtEnd - Prefix))}};
        }
        constexpr core::EnumEntry<BraceStyle> BraceStyleTable[] = {
            {BraceStyle::SameLine, "same-line"},
            {BraceStyle::SameLine, "SameLine"},
            {BraceStyle::Allman, "allman"},
            {BraceStyle::Allman, "Allman"},
        };

        constexpr core::EnumEntry<NewlineStyle> NewlineStyleTable[] = {
            {NewlineStyle::Preserve, "preserve"},
            {NewlineStyle::Preserve, "Preserve"},
            {NewlineStyle::Lf, "lf"},
            {NewlineStyle::Lf, "Lf"},
            {NewlineStyle::Crlf, "crlf"},
            {NewlineStyle::Crlf, "Crlf"},
        };

        static_assert(core::hasUniqueEnumNames(BraceStyleTable));
        static_assert(core::hasUniqueEnumNames(NewlineStyleTable));
    } // namespace

    std::optional<BraceStyle> parseBraceStyle(std::string_view Text) noexcept
    {
        return core::parseEnumFromTable(BraceStyleTable, Text);
    }

    std::string_view braceStyleName(BraceStyle Style) noexcept
    {
        return core::lookupEnumName(BraceStyleTable, Style, "same-line");
    }

    std::optional<NewlineStyle> parseNewlineStyle(std::string_view Text) noexcept
    {
        return core::parseEnumFromTable(NewlineStyleTable, Text);
    }

    std::string_view newlineStyleName(NewlineStyle Style) noexcept
    {
        return core::lookupEnumName(NewlineStyleTable, Style, "lf");
    }

    SourceFormatter::SourceFormatter(FormatConfig Config)
        : Config(std::move(Config))
    {
    }

    std::expected<FormatConfig, core::Diagnostic> SourceFormatter::loadConfig(std::string_view ConfigPath)
    {
        const auto Native = core::pathFromUtf8(ConfigPath);
        INK_RETURN_UNEXPECTED_IF(!Native, core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, std::string(ConfigPath), "invalid UTF-8 config path"));
        const auto Text = core::readFileText(*Native);
        INK_RETURN_UNEXPECTED_IF(!Text, core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, std::string(ConfigPath), Text.error().message()));
        FormatConfig Cfg;
        const auto ParsedConfig = formats::parseToml(*Text);
        INK_RETURN_UNEXPECTED_IF(!ParsedConfig, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(ConfigPath), ParsedConfig.error().Message));
        const auto& Fields = ParsedConfig->size() == 1U && ParsedConfig->begin()->second.isTable() ? *ParsedConfig->begin()->second.asTable() : *ParsedConfig;
        for (const auto& [Key, Value] : Fields)
        {
            if (Key == "indent-width" || Key == "indent_width")
            {
                const auto* N = Value.asInteger();
                INK_RETURN_UNEXPECTED_IF(!N || *N <= 0 || *N > 16, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "invalid indent-width"));
                Cfg.IndentWidth = static_cast<std::uint32_t>(*N);
            }
            else if (Key == "max-width" || Key == "max_line_width" || Key == "max-line-width")
            {
                const auto* N = Value.asInteger();
                INK_RETURN_UNEXPECTED_IF(!N || *N < 20 || *N > UINT32_MAX, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "invalid max-width"));
                Cfg.MaxLineWidth = static_cast<std::uint32_t>(*N);
            }
            else if (Key == "use-tabs" || Key == "use_tabs")
            {
                INK_RETURN_UNEXPECTED_IF(!Value.isBool(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "expected true or false"));
                Cfg.UseTabs = *Value.asBool();
            }
            else if (Key == "brace-style" || Key == "brace_style")
            {
                const auto Parsed = Value.isString() ? parseBraceStyle(*Value.asString()) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!Parsed, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "expected 'same-line' or 'allman'"));
                Cfg.Braces = *Parsed;
            }
            else if (Key == "newlines" || Key == "newline-style")
            {
                const auto Parsed = Value.isString() ? parseNewlineStyle(*Value.asString()) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!Parsed, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "expected 'preserve', 'lf', or 'crlf'"));
                Cfg.Newlines = *Parsed;
            }
            else if (Key == "sort-imports" || Key == "sort_imports")
            {
                INK_RETURN_UNEXPECTED_IF(!Value.isBool(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "expected true or false"));
                Cfg.SortImports = *Value.asBool();
            }
            else if (Key == "trailing-comma-multiline" || Key == "trailing_comma_multiline")
            {
                INK_RETURN_UNEXPECTED_IF(!Value.isBool(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "expected true or false"));
                Cfg.TrailingCommaMultiline = *Value.asBool();
            }
            else if (Key == "exclude-globs" || Key == "exclude_globs")
            {
                const auto* Arr = Value.asArray();
                INK_RETURN_UNEXPECTED_IF(!Arr, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "expected array of glob strings"));
                Cfg.ExcludeGlobs.clear();
                for (const auto& Elem : *Arr)
                {
                    INK_RETURN_UNEXPECTED_IF(!Elem.isString(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "expected string element in exclude-globs"));
                    Cfg.ExcludeGlobs.push_back(*Elem.asString());
                }
            }
            else
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "unknown .inkfmt.toml option"));
            }
        }
        return Cfg;
    }

    std::optional<std::string> SourceFormatter::discoverConfigFile(std::string_view StartPath)
    {
        auto PathOpt = core::pathFromUtf8(StartPath);
        if (!PathOpt)
        {
            return std::nullopt;
        }
        std::error_code Ec;
        fs::path Dir = fs::is_regular_file(*PathOpt, Ec) && !Ec ? PathOpt->parent_path() : *PathOpt;
        Ec.clear();
        Dir = fs::weakly_canonical(Dir, Ec);
        if (Ec)
        {
            return std::nullopt;
        }
        while (true)
        {
            const fs::path Candidate = Dir / core::FormatConfigFileName;
            Ec.clear();
            if (fs::is_regular_file(Candidate, Ec) && !Ec)
            {
                return core::pathToUtf8(Candidate).value_or("");
            }
            const fs::path Parent = Dir.parent_path();
            if (Parent.empty() || Parent == Dir)
            {
                break;
            }
            Dir = Parent;
        }
        return std::nullopt;
    }

    std::string SourceFormatter::buildUnifiedDiff(std::string_view PathLabel, std::string_view Original, std::string_view Formatted)
    {
        if (Original == Formatted)
        {
            return {};
        }
        auto SplitLines = [](std::string_view Text)
        {
            std::vector<std::string> Lines;
            std::size_t Pos = 0U;
            while (Pos < Text.size())
            {
                const std::size_t NL = Text.find('\n', Pos);
                if (NL == std::string_view::npos)
                {
                    Lines.emplace_back(Text.substr(Pos));
                    break;
                }
                std::string_view Line = Text.substr(Pos, NL - Pos);
                if (!Line.empty() && Line.back() == '\r')
                {
                    Line.remove_suffix(1U);
                }
                Lines.emplace_back(Line);
                Pos = NL + 1U;
            }
            return Lines;
        };
        const auto OrigLines = SplitLines(Original);
        const auto FmtLines = SplitLines(Formatted);
        std::ostringstream Out;
        Out << "--- " << PathLabel << "\n";
        Out << "+++ " << PathLabel << " (formatted)\n";
        Out << "@@ -1," << OrigLines.size() << " +1," << FmtLines.size() << " @@\n";
        for (const auto& L : OrigLines)
        {
            Out << "-" << L << "\n";
        }
        for (const auto& L : FmtLines)
        {
            Out << "+" << L << "\n";
        }
        return Out.str();
    }

    FormatResult SourceFormatter::formatSource(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics, core::SourceId Source, std::optional<core::SourceRange> RestrictRange) const
    {
        FormatResult Result;
        const auto Buf = Sources.findSource(Source);
        if (Buf == nullptr || !Buf->hasSourceText())
        {
            return Result;
        }
        const std::string_view OrigText = Buf->text();

        // Step 1: Tokenize with lossless Trivia collection.
        core::CollectingDiagnosticConsumer LocalCollector;
        core::DiagnosticEngine LocalDiag(Sources);
        core::ScopedDiagnosticConsumer LocalSub(LocalDiag, LocalCollector);
        frontend::FrontendContext Frontend(Sources, LocalDiag);

        CollectingTriviaReceiver TriviaRec;
        frontend::tokenizer::TokenizeOptions TokOpts;
        TokOpts.Trivia = &TriviaRec;
        const TokenizedBuffer TokBuf = frontend::tokenizer::tokenizeSource(Frontend, Source, TokOpts);
        if (!TokBuf.succeeded())
        {
            Diagnostics.report<core::DiagnosticKind::ToolFormatSyntaxError>(Source, core::SourceRange{}, Buf->name());
            return Result;
        }

        // Step 2: Check #if/#elif/#else/#endif structural validity and delimiter balance.
        std::vector<CondSectionInfo> CondSections;
        if (!analyzeCondSections(TokBuf.tokens(), CondSections))
        {
            Diagnostics.report<core::DiagnosticKind::ToolFormatSyntaxError>(Source, core::SourceRange{}, Buf->name());
            return Result;
        }

        // Step 3: When no #if sections exist, verify branch-independent syntax parses cleanly.
        if (CondSections.empty())
        {
            frontend::preprocessor::PreprocessorEnvironment DefaultEnv;
            const auto Preproc = frontend::preprocessor::preprocess(Frontend, TokBuf, DefaultEnv);
            const auto Parsed = frontend::parser::parse(Frontend, Preproc);
            if (!Parsed.Succeeded)
            {
                Diagnostics.report<core::DiagnosticKind::ToolFormatSyntaxError>(Source, core::SourceRange{}, Buf->name());
                return Result;
            }
        }

        // Build protected spans: quote blocks + all conditional sections (unbalanced sections protected verbatim; balanced sections disable SortImports/TrailingCommaMultiline).
        std::vector<ByteSpan> VerbatimProtected = collectQuoteRanges(TokBuf.tokens());
        std::vector<ByteSpan> TransformProtected = VerbatimProtected;
        for (const auto& Sec : CondSections)
        {
            const ByteSpan Sp{Sec.BeginByte, Sec.EndByte};
            TransformProtected.push_back(Sp);
            if (!Sec.BalancedDelimiters)
            {
                VerbatimProtected.push_back(Sp);
            }
        }

        std::string Working(OrigText);
        std::vector<RecordedSortRun> RecordedSorts;
        std::vector<std::size_t> RecordedCommas;

        // Step 4: Optional SortImports pass (only when formatting full file or whole run inside RestrictRange).
        bool WorkingChanged = false;
        if (Config.SortImports && !RestrictRange.has_value())
        {
            Working = applySortImportsPass(Working, TokBuf.tokens(), TriviaRec.trivia(), TransformProtected, RecordedSorts);
            WorkingChanged = !RecordedSorts.empty();
        }

        // Reuse Step 1's tokens when SortImports made no changes; only re-tokenize when Working changed.
        core::SourceManager WorkSources;
        core::CollectingDiagnosticConsumer WorkCollector;
        core::DiagnosticEngine WorkDiag(WorkSources);
        core::ScopedDiagnosticConsumer WorkSub(WorkDiag, WorkCollector);
        frontend::FrontendContext WorkFrontend(WorkSources, WorkDiag);

        CollectingTriviaReceiver WorkTriviaRec;
        frontend::tokenizer::TokenizeOptions WorkTokOpts;
        WorkTokOpts.Trivia = &WorkTriviaRec;
        std::optional<TokenizedBuffer> WorkBufStorage;
        const TokenizedBuffer* ActiveTokBuf = &TokBuf;
        const std::vector<TriviaToken>* ActiveTrivia = &TriviaRec.trivia();
        std::vector<ByteSpan> WorkVerbatimProtected = VerbatimProtected;
        std::vector<ByteSpan> WorkTransformProtected = TransformProtected;

        auto RetokenizeWorking = [&]() -> bool
        {
            WorkTriviaRec.clear();
            auto Res = frontend::tokenizer::tryTokenize(WorkFrontend, Working, WorkTokOpts);
            if (!Res || !Res->succeeded())
            {
                return false;
            }
            WorkBufStorage = std::move(*Res);
            ActiveTokBuf = &(*WorkBufStorage);
            ActiveTrivia = &WorkTriviaRec.trivia();
            std::vector<CondSectionInfo> WorkConds;
            analyzeCondSections(ActiveTokBuf->tokens(), WorkConds);
            WorkVerbatimProtected = collectQuoteRanges(ActiveTokBuf->tokens());
            WorkTransformProtected = WorkVerbatimProtected;
            for (const auto& Sec : WorkConds)
            {
                const ByteSpan Sp{Sec.BeginByte, Sec.EndByte};
                WorkTransformProtected.push_back(Sp);
                if (!Sec.BalancedDelimiters)
                {
                    WorkVerbatimProtected.push_back(Sp);
                }
            }
            return true;
        };

        if (WorkingChanged && !RetokenizeWorking())
        {
            Result.Succeeded = true;
            Result.Changed = false;
            Result.FormattedUtf8 = std::string(OrigText);
            return Result;
        }

        // Step 5: Optional TrailingCommaMultiline pass.
        if (Config.TrailingCommaMultiline && !RestrictRange.has_value())
        {
            Working = applyTrailingCommaPass(Working, ActiveTokBuf->tokens(), WorkTransformProtected, RecordedCommas);
            if (!RecordedCommas.empty() && !RetokenizeWorking())
            {
                Result.Succeeded = true;
                Result.Changed = false;
                Result.FormattedUtf8 = std::string(OrigText);
                return Result;
            }
        }

        // Step 6: Layout / whitespace / indentation pass.
        std::string Candidate = formatWhitespaceAndLayout(Working, ActiveTokBuf->tokens(), *ActiveTrivia, WorkVerbatimProtected, Config);

        // If RestrictRange was requested, splice only the formatted slice covering the overlapping lines back into OrigText.
        // Because formatting lines BEFORE LineLo can insert or remove newlines (e.g. Allman braces or multiline wraps),
        // map [LineLo, LineHi) onto Candidate via token-index correspondence instead of raw line numbers!
        if (RestrictRange.has_value() && RestrictRange->isValid())
        {
            const std::size_t Lo = std::min(RestrictRange->getBegin().getByteOffset(), OrigText.size());
            const std::size_t Hi = std::min(RestrictRange->getEnd().getByteOffset(), OrigText.size());
            if (Lo >= Hi)
            {
                Candidate = std::string(OrigText);
            }
            else
            {
                auto ExpandLineStart = [](std::string_view Text, std::size_t Pos) -> std::size_t
                {
                    while (Pos > 0U && Text[Pos - 1U] != '\n')
                    {
                        --Pos;
                    }
                    return Pos;
                };
                auto ExpandLineEnd = [](std::string_view Text, std::size_t Pos) -> std::size_t
                {
                    while (Pos < Text.size() && Text[Pos] != '\n')
                    {
                        ++Pos;
                    }
                    if (Pos < Text.size() && Text[Pos] == '\n')
                    {
                        ++Pos;
                    }
                    return Pos;
                };
                const std::size_t LineLo = ExpandLineStart(OrigText, Lo);
                const std::size_t LineHi = ExpandLineEnd(OrigText, Hi);

                // Find tokens inside [LineLo, LineHi) in OrigText and locate the matching token indices in Candidate.
                const auto& OrigTokens = TokBuf.tokens();
                std::optional<std::size_t> FirstTok;
                std::optional<std::size_t> LastTok;
                for (std::size_t I = 0U; I < OrigTokens.size(); ++I)
                {
                    if (OrigTokens[I].is(TokenKind::EndOfFile))
                    {
                        break;
                    }
                    const std::size_t TB = OrigTokens[I].Span.getBegin().getByteOffset();
                    const std::size_t TE = OrigTokens[I].Span.getEnd().getByteOffset();
                    if (TE > LineLo && TB < LineHi)
                    {
                        if (!FirstTok.has_value())
                        {
                            FirstTok = I;
                        }
                        LastTok = I;
                    }
                }

                bool SplicedOk = false;
                if (FirstTok.has_value() && LastTok.has_value())
                {
                    core::SourceManager CandSources;
                    core::CollectingDiagnosticConsumer CandCollector;
                    core::DiagnosticEngine CandDiag(CandSources);
                    core::ScopedDiagnosticConsumer CandSub(CandDiag, CandCollector);
                    frontend::FrontendContext CandFrontend(CandSources, CandDiag);
                    if (auto CandBuf = frontend::tokenizer::tryTokenize(CandFrontend, Candidate); CandBuf && CandBuf->succeeded() && CandBuf->tokens().size() == OrigTokens.size())
                    {
                        const auto& CandTokens = CandBuf->tokens();
                        const std::size_t CandTokBegin = CandTokens[*FirstTok].Span.getBegin().getByteOffset();
                        const std::size_t CandTokEnd = CandTokens[*LastTok].Span.getEnd().getByteOffset();
                        const std::size_t CandLo = ExpandLineStart(Candidate, CandTokBegin);
                        const std::size_t CandHi = ExpandLineEnd(Candidate, CandTokEnd);
                        if (CandLo <= CandHi && CandHi <= Candidate.size())
                        {
                            std::string Spliced;
                            Spliced.reserve(LineLo + (CandHi - CandLo) + (OrigText.size() - LineHi));
                            Spliced.append(OrigText.substr(0U, LineLo));
                            Spliced.append(Candidate.substr(CandLo, CandHi - CandLo));
                            Spliced.append(OrigText.substr(LineHi));
                            Candidate = std::move(Spliced);
                            SplicedOk = true;
                        }
                    }
                }
                if (!SplicedOk)
                {
                    Candidate = std::string(OrigText);
                }
            }
        }

        // Step 7: Strict Equivalence & Safety Verifier (falls back to OrigText if ANY invariant fails!).
        if (!verifyFormattedEquivalence(OrigText, TokBuf.tokens(), TriviaRec.trivia(), Candidate, RecordedSorts, RecordedCommas, CondSections.empty()))
        {
            Result.Succeeded = true;
            Result.Changed = false;
            Result.FormattedUtf8 = std::string(OrigText);
            return Result;
        }

        Result.Succeeded = true;
        Result.Changed = (Candidate != OrigText);
        Result.Edits = computeMinimalEdits(OrigText, Candidate);
        Result.FormattedUtf8 = std::move(Candidate);
        return Result;
    }
} // namespace ink::toolchain::fmt
