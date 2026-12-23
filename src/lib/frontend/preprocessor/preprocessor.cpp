#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/frontend/tokenizer/unicode.h"

#include <llvm/ADT/ArrayRef.h>
#include <llvm/Support/SHA256.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ink::frontend::preprocessor
{
    namespace
    {
        using core::DiagnosticKind;
        using core::DiagnosticRelatedKind;
        using tokenizer::Token;
        using tokenizer::TokenKind;

        std::string describeTokenKind(TokenKind Kind)
        {
            if (Kind == TokenKind::EndOfFile)
            {
                return "end of file";
            }
            const std::string_view Spelling = tokenizer::tokenSpelling(Kind);
            if (!Spelling.empty())
            {
                return "'" + std::string(Spelling) + "'";
            }
            return tokenizer::tokenKindName(Kind);
        }

        std::string describeToken(const Token& Entry)
        {
            return describeTokenKind(Entry.Kind);
        }

        bool isSameValueType(const PreprocessorValue& Left, const PreprocessorValue& Right) noexcept
        {
            if (Left.Storage.index() != Right.Storage.index())
            {
                return false;
            }
            if (Left.isEnum())
            {
                return std::get<PreprocessorEnumValue>(Left.Storage).TypeName == std::get<PreprocessorEnumValue>(Right.Storage).TypeName;
            }
            return true;
        }

        std::string valueTypeName(const PreprocessorValue& Value)
        {
            if (Value.isBool())
            {
                return "bool";
            }
            if (Value.isInt())
            {
                return "int";
            }
            if (Value.isString())
            {
                return "string";
            }
            if (Value.isVersion())
            {
                return "Version";
            }
            if (Value.isEnum())
            {
                return std::get<PreprocessorEnumValue>(Value.Storage).TypeName;
            }
            return "list";
        }

        bool valuesEqual(const PreprocessorValue& Left, const PreprocessorValue& Right)
        {
            if (!isSameValueType(Left, Right))
            {
                return false;
            }
            if (Left.isBool())
            {
                return std::get<bool>(Left.Storage) == std::get<bool>(Right.Storage);
            }
            if (Left.isInt())
            {
                return std::get<std::int64_t>(Left.Storage) == std::get<std::int64_t>(Right.Storage);
            }
            if (Left.isString())
            {
                return std::get<std::string>(Left.Storage) == std::get<std::string>(Right.Storage);
            }
            if (Left.isVersion())
            {
                return std::get<core::Version>(Left.Storage) == std::get<core::Version>(Right.Storage);
            }
            if (Left.isEnum())
            {
                return std::get<PreprocessorEnumValue>(Left.Storage) == std::get<PreprocessorEnumValue>(Right.Storage);
            }
            const auto& LeftList = std::get<PreprocessorList>(Left.Storage);
            const auto& RightList = std::get<PreprocessorList>(Right.Storage);
            if (LeftList.size() != RightList.size())
            {
                return false;
            }
            for (std::size_t Index = 0; Index < LeftList.size(); ++Index)
            {
                if (!valuesEqual(LeftList[Index], RightList[Index]))
                {
                    return false;
                }
            }
            return true;
        }

        std::optional<int> compareOrderedValues(const PreprocessorValue& Left, const PreprocessorValue& Right) noexcept
        {
            if (Left.isInt() && Right.isInt())
            {
                const std::int64_t A = std::get<std::int64_t>(Left.Storage);
                const std::int64_t B = std::get<std::int64_t>(Right.Storage);
                return A < B ? -1 : (A > B ? 1 : 0);
            }
            if (Left.isVersion() && Right.isVersion())
            {
                const auto& A = std::get<core::Version>(Left.Storage);
                const auto& B = std::get<core::Version>(Right.Storage);
                const auto LeftTuple = std::tuple(A.getMajor(), A.getMinor(), A.getPatch());
                const auto RightTuple = std::tuple(B.getMajor(), B.getMinor(), B.getPatch());
                return LeftTuple < RightTuple ? -1 : (LeftTuple > RightTuple ? 1 : 0);
            }
            return std::nullopt;
        }

        std::optional<std::uint64_t> parseUnsignedInteger(std::string_view Text, core::NumericBase Base) noexcept
        {
            if (Base != core::NumericBase::Decimal)
            {
                if (Text.size() <= core::NumericBasePrefixLength)
                {
                    return std::nullopt;
                }
                Text.remove_prefix(core::NumericBasePrefixLength);
            }
            if (Text.empty())
            {
                return std::nullopt;
            }
            const auto Radix = static_cast<std::uint64_t>(Base);
            std::uint64_t Value = 0;
            for (const char Ch : Text)
            {
                std::uint64_t Digit = 0;
                if (Ch >= '0' && Ch <= '9')
                {
                    Digit = static_cast<std::uint64_t>(Ch - '0');
                }
                else if (Ch >= 'a' && Ch <= 'f')
                {
                    Digit = static_cast<std::uint64_t>(Ch - 'a' + 10);
                }
                else if (Ch >= 'A' && Ch <= 'F')
                {
                    Digit = static_cast<std::uint64_t>(Ch - 'A' + 10);
                }
                else
                {
                    return std::nullopt;
                }
                if (Digit >= Radix || Value > (std::numeric_limits<std::uint64_t>::max() - Digit) / Radix)
                {
                    return std::nullopt;
                }
                Value = Value * Radix + Digit;
            }
            return Value;
        }

        std::expected<std::string, PreprocessorKeyError> normalizeIdentifierSegment(std::string_view FullKey, std::string_view Segment, std::string_view Namespace)
        {
            if (Segment.empty())
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "empty key segment is not permitted"});
            }
            std::size_t Offset = 0;
            const tokenizer::unicode::DecodeResult First = tokenizer::unicode::decode(Segment, Offset);
            if (!First.Valid || First.Value == 0)
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "key segment is not valid UTF-8 without NUL"});
            }
            if (First.Value != '_' && !tokenizer::unicode::isXidStart(First.Value))
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "key segment must start with '_' or Unicode XID_Start"});
            }
            Offset += First.Length;
            while (Offset < Segment.size())
            {
                const tokenizer::unicode::DecodeResult Next = tokenizer::unicode::decode(Segment, Offset);
                if (!Next.Valid || Next.Value == 0)
                {
                    return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "key segment is not valid UTF-8 without NUL"});
                }
                if (!tokenizer::unicode::isXidContinue(Next.Value))
                {
                    return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "key segment contains non-XID_Continue character"});
                }
                Offset += Next.Length;
            }
            std::string Normalized;
            if (!tokenizer::unicode::normalizeNfc(Segment, Normalized))
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "failed to normalize key segment to Unicode NFC"});
            }
            if (Normalized == "_")
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), Normalized, "standalone '_' is not a valid preprocessor key identifier"});
            }
            if (tokenizer::lookupKeyword(Normalized).has_value())
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), Normalized, "keyword '" + Normalized + "' is not a valid preprocessor key identifier"});
            }
            return Normalized;
        }

        void hashU8(llvm::SHA256& Hasher, std::uint8_t Value)
        {
            Hasher.update(llvm::ArrayRef<std::uint8_t>(&Value, 1U));
        }

        void hashU32LE(llvm::SHA256& Hasher, std::uint32_t Value)
        {
            const std::array<std::uint8_t, 4> Bytes = {
                static_cast<std::uint8_t>(Value & 0xFFU),
                static_cast<std::uint8_t>((Value >> 8U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 16U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 24U) & 0xFFU),
            };
            Hasher.update(llvm::ArrayRef<std::uint8_t>(Bytes.data(), Bytes.size()));
        }

        void hashU64LE(llvm::SHA256& Hasher, std::uint64_t Value)
        {
            const std::array<std::uint8_t, 8> Bytes = {
                static_cast<std::uint8_t>(Value & 0xFFU),
                static_cast<std::uint8_t>((Value >> 8U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 16U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 24U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 32U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 40U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 48U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 56U) & 0xFFU),
            };
            Hasher.update(llvm::ArrayRef<std::uint8_t>(Bytes.data(), Bytes.size()));
        }

        void hashString(llvm::SHA256& Hasher, std::string_view Text)
        {
            hashU32LE(Hasher, static_cast<std::uint32_t>(Text.size()));
            if (!Text.empty())
            {
                Hasher.update(llvm::ArrayRef<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
            }
        }

        void hashPreprocessorValue(llvm::SHA256& Hasher, const PreprocessorValue& Value)
        {
            if (Value.isBool())
            {
                hashU8(Hasher, 0x01U);
                hashU8(Hasher, std::get<bool>(Value.Storage) ? 0x01U : 0x00U);
                return;
            }
            if (Value.isInt())
            {
                hashU8(Hasher, 0x02U);
                hashU64LE(Hasher, static_cast<std::uint64_t>(std::get<std::int64_t>(Value.Storage)));
                return;
            }
            if (Value.isString())
            {
                hashU8(Hasher, 0x03U);
                hashString(Hasher, std::get<std::string>(Value.Storage));
                return;
            }
            if (Value.isVersion())
            {
                hashU8(Hasher, 0x04U);
                const core::Version& Ver = std::get<core::Version>(Value.Storage);
                hashU32LE(Hasher, Ver.getMajor());
                hashU32LE(Hasher, Ver.getMinor());
                hashU32LE(Hasher, Ver.getPatch());
                return;
            }
            if (Value.isEnum())
            {
                hashU8(Hasher, 0x05U);
                const auto& EnumVal = std::get<PreprocessorEnumValue>(Value.Storage);
                hashString(Hasher, EnumVal.TypeName);
                hashString(Hasher, EnumVal.MemberName);
                return;
            }
            hashU8(Hasher, 0x06U);
            const auto& Elements = std::get<PreprocessorList>(Value.Storage);
            hashU32LE(Hasher, static_cast<std::uint32_t>(Elements.size()));
            for (const PreprocessorValue& Element : Elements)
            {
                hashPreprocessorValue(Hasher, Element);
            }
        }

        PreprocessorValue toPreprocessorValue(const PreprocessorConfigValue& Value)
        {
            if (std::holds_alternative<bool>(Value.Storage))
            {
                return PreprocessorValue(std::get<bool>(Value.Storage));
            }
            if (std::holds_alternative<std::int64_t>(Value.Storage))
            {
                return PreprocessorValue(std::get<std::int64_t>(Value.Storage));
            }
            return PreprocessorValue(std::get<std::string>(Value.Storage));
        }

        class Runner final
        {
            public:
                Runner(FrontendContext& Context, const PreprocessorEnvironment& Environment, const tokenizer::TokenizedBuffer& Input, std::vector<Token>& Output)
                    : Context(Context),
                      Environment(Environment),
                      Input(Input),
                      Tokens(Input.tokens()),
                      Output(Output),
                      Source(Input.sourceId()),
                      MaxNestingDepth(Context.limits().PreprocessorMaxNestingDepth)
                {
                }

                bool run()
                {
                    if (!Input.succeeded() || Tokens.empty() || !Tokens.back().is(TokenKind::EndOfFile))
                    {
                        return false;
                    }
                    parsePreprocessItems(true, false);
                    while (!atEnd())
                    {
                        if (peek().isOneOf(TokenKind::HashElif, TokenKind::HashElse, TokenKind::HashEndif))
                        {
                            reportUnexpectedDirective(peek());
                            advance();
                            parsePreprocessItems(true, false);
                        }
                        else
                        {
                            break;
                        }
                    }
                    if (!Tokens.empty() && Tokens.back().is(TokenKind::EndOfFile))
                    {
                        Output.push_back(Tokens.back());
                    }
                    return !HasError;
                }

            private:
                const Token& peek(std::size_t Offset = 0) const noexcept
                {
                    const std::size_t Target = Position + Offset;
                    if (Target < Tokens.size())
                    {
                        return Tokens[Target];
                    }
                    return Tokens.back();
                }

                const Token& advance() noexcept
                {
                    const Token& Current = peek();
                    if (Position + 1 < Tokens.size())
                    {
                        ++Position;
                    }
                    return Current;
                }

                bool atEnd() const noexcept
                {
                    return peek().is(TokenKind::EndOfFile);
                }

                void reportUnexpectedDirective(const Token& Entry)
                {
                    HasError = true;
                    Context.diagnosticEngine().report<DiagnosticKind::PreprocessorUnexpectedDirective>(Source, Entry.Span, describeToken(Entry));
                }

                void reportExpected(const Token& Actual, std::string Expected)
                {
                    HasError = true;
                    Context.diagnosticEngine().report<DiagnosticKind::PreprocessorExpectedToken>(Source, Actual.Span, std::move(Expected), describeToken(Actual));
                }

                void reportInvalidCondition(core::SourceRange Span, std::string Description)
                {
                    HasError = true;
                    Context.diagnosticEngine().report<DiagnosticKind::PreprocessorInvalidCondition>(Source, Span, std::move(Description));
                }

                void reportUnterminated(const Token& OpeningIf)
                {
                    HasError = true;
                    core::Diagnostic Entry = core::makeDiagnosticBuilder<DiagnosticKind::PreprocessorUnterminatedConditional>(peek().Span).related(DiagnosticRelatedKind::UnclosedPreprocessorDirective, OpeningIf.Span).build();
                    Entry.Source = Source;
                    Context.diagnosticEngine().report(Entry);
                }

                bool expect(TokenKind Expected)
                {
                    if (peek().is(Expected))
                    {
                        advance();
                        return true;
                    }
                    reportExpected(peek(), describeTokenKind(Expected));
                    return false;
                }

                void parsePreprocessItems(bool EmitActive, bool StopAtBranchDirective)
                {
                    while (!atEnd())
                    {
                        const Token& Current = peek();
                        if (Current.is(TokenKind::HashIf))
                        {
                            parseCondSection(EmitActive);
                            continue;
                        }
                        if (Current.isOneOf(TokenKind::HashElif, TokenKind::HashElse, TokenKind::HashEndif))
                        {
                            if (StopAtBranchDirective)
                            {
                                return;
                            }
                            reportUnexpectedDirective(Current);
                            advance();
                            continue;
                        }
                        if (EmitActive)
                        {
                            Output.push_back(Current);
                        }
                        advance();
                    }
                }

                bool parseConditionHeader(bool Evaluate)
                {
                    if (!expect(TokenKind::LParen))
                    {
                        return false;
                    }
                    const core::SourceRange ExprStart = peek().Span;
                    const std::optional<PreprocessorValue> Result = parseCondOrExpr(Evaluate);
                    const core::SourceRange ExprEnd = Position > 0 ? Tokens[Position - 1].Span : ExprStart;
                    const core::SourceRange ExprSpan(ExprStart.getBegin(), ExprEnd.getEnd());
                    if (!peek().is(TokenKind::RParen))
                    {
                        reportExpected(peek(), describeTokenKind(TokenKind::RParen));
                        skipToConditionEnd();
                    }
                    else
                    {
                        advance();
                    }
                    if (!Evaluate)
                    {
                        return false;
                    }
                    if (!Result.has_value())
                    {
                        return false;
                    }
                    if (!Result->isBool())
                    {
                        reportInvalidCondition(ExprSpan, "root condition must evaluate to 'bool', found '" + valueTypeName(*Result) + "'");
                        return false;
                    }
                    return std::get<bool>(Result->Storage);
                }

                void skipToConditionEnd()
                {
                    std::size_t Depth = 0;
                    while (!atEnd())
                    {
                        const Token& Current = peek();
                        if (Current.isOneOf(TokenKind::HashIf, TokenKind::HashElif, TokenKind::HashElse, TokenKind::HashEndif))
                        {
                            return;
                        }
                        if (Current.is(TokenKind::LParen))
                        {
                            ++Depth;
                        }
                        else if (Current.is(TokenKind::RParen))
                        {
                            if (Depth == 0)
                            {
                                advance();
                                return;
                            }
                            --Depth;
                        }
                        advance();
                    }
                }

                void parseCondSection(bool ParentActive)
                {
                    if (NestingDepth >= MaxNestingDepth)
                    {
                        reportInvalidCondition(peek().Span, "maximum preprocessor conditional nesting depth exceeded");
                        advance();
                        return;
                    }
                    ++NestingDepth;
                    const Token OpeningIf = advance();
                    bool BranchTaken = false;
                    const bool IfMatched = parseConditionHeader(ParentActive);
                    if (ParentActive && IfMatched)
                    {
                        BranchTaken = true;
                        parsePreprocessItems(true, true);
                    }
                    else
                    {
                        parsePreprocessItems(false, true);
                    }

                    bool SawElse = false;
                    while (!atEnd() && !peek().is(TokenKind::HashEndif))
                    {
                        if (peek().is(TokenKind::HashElif))
                        {
                            const Token ElifToken = advance();
                            if (SawElse)
                            {
                                reportUnexpectedDirective(ElifToken);
                            }
                            const bool ShouldEvaluate = ParentActive && !BranchTaken && !SawElse;
                            const bool ElifMatched = parseConditionHeader(ShouldEvaluate);
                            if (ShouldEvaluate && ElifMatched)
                            {
                                BranchTaken = true;
                                parsePreprocessItems(true, true);
                            }
                            else
                            {
                                parsePreprocessItems(false, true);
                            }
                        }
                        else if (peek().is(TokenKind::HashElse))
                        {
                            const Token ElseToken = advance();
                            if (SawElse)
                            {
                                reportUnexpectedDirective(ElseToken);
                                parsePreprocessItems(false, true);
                            }
                            else
                            {
                                SawElse = true;
                                parsePreprocessItems(ParentActive && !BranchTaken, true);
                            }
                        }
                        else
                        {
                            break;
                        }
                    }

                    if (peek().is(TokenKind::HashEndif))
                    {
                        advance();
                    }
                    else
                    {
                        reportUnterminated(OpeningIf);
                    }
                    --NestingDepth;
                }

                std::optional<PreprocessorValue> parseCondOrExpr(bool Evaluate)
                {
                    std::optional<PreprocessorValue> Left = parseCondAndExpr(Evaluate);
                    while (peek().is(TokenKind::PipePipe))
                    {
                        const Token Op = advance();
                        bool ShortCircuit = false;
                        if (Evaluate && Left.has_value())
                        {
                            if (!Left->isBool())
                            {
                                reportInvalidCondition(Op.Span, "logical '||' requires 'bool' operands");
                                Left.reset();
                            }
                            else if (std::get<bool>(Left->Storage))
                            {
                                ShortCircuit = true;
                            }
                        }
                        const bool EvalRight = Evaluate && Left.has_value() && !ShortCircuit;
                        const std::optional<PreprocessorValue> Right = parseCondAndExpr(EvalRight);
                        if (!Evaluate || !Left.has_value())
                        {
                            continue;
                        }
                        if (ShortCircuit)
                        {
                            Left = PreprocessorValue(true);
                            continue;
                        }
                        if (!Right.has_value())
                        {
                            Left.reset();
                            continue;
                        }
                        if (!Right->isBool())
                        {
                            reportInvalidCondition(Op.Span, "logical '||' requires 'bool' operands");
                            Left.reset();
                            continue;
                        }
                        Left = PreprocessorValue(std::get<bool>(Left->Storage) || std::get<bool>(Right->Storage));
                    }
                    return Left;
                }

                std::optional<PreprocessorValue> parseCondAndExpr(bool Evaluate)
                {
                    std::optional<PreprocessorValue> Left = parseCondComparisonExpr(Evaluate);
                    while (peek().is(TokenKind::AmpAmp))
                    {
                        const Token Op = advance();
                        bool ShortCircuit = false;
                        if (Evaluate && Left.has_value())
                        {
                            if (!Left->isBool())
                            {
                                reportInvalidCondition(Op.Span, "logical '&&' requires 'bool' operands");
                                Left.reset();
                            }
                            else if (!std::get<bool>(Left->Storage))
                            {
                                ShortCircuit = true;
                            }
                        }
                        const bool EvalRight = Evaluate && Left.has_value() && !ShortCircuit;
                        const std::optional<PreprocessorValue> Right = parseCondComparisonExpr(EvalRight);
                        if (!Evaluate || !Left.has_value())
                        {
                            continue;
                        }
                        if (ShortCircuit)
                        {
                            Left = PreprocessorValue(false);
                            continue;
                        }
                        if (!Right.has_value())
                        {
                            Left.reset();
                            continue;
                        }
                        if (!Right->isBool())
                        {
                            reportInvalidCondition(Op.Span, "logical '&&' requires 'bool' operands");
                            Left.reset();
                            continue;
                        }
                        Left = PreprocessorValue(std::get<bool>(Left->Storage) && std::get<bool>(Right->Storage));
                    }
                    return Left;
                }

                enum class CompOp : std::uint8_t
                {
                    None,
                    Eq,
                    Ne,
                    Lt,
                    Le,
                    Gt,
                    Ge,
                    In,
                    NotIn,
                };

                CompOp matchComparisonOp(core::SourceRange& OpSpan)
                {
                    const Token& First = peek();
                    switch (First.Kind)
                    {
                    case TokenKind::EqualEqual:
                        OpSpan = advance().Span;
                        return CompOp::Eq;
                    case TokenKind::BangEqual:
                        OpSpan = advance().Span;
                        return CompOp::Ne;
                    case TokenKind::Less:
                        OpSpan = advance().Span;
                        return CompOp::Lt;
                    case TokenKind::LessEqual:
                        OpSpan = advance().Span;
                        return CompOp::Le;
                    case TokenKind::Greater:
                        OpSpan = advance().Span;
                        return CompOp::Gt;
                    case TokenKind::GreaterEqual:
                        OpSpan = advance().Span;
                        return CompOp::Ge;
                    case TokenKind::KwIn:
                        OpSpan = advance().Span;
                        return CompOp::In;
                    case TokenKind::BangIn:
                        OpSpan = advance().Span;
                        return CompOp::NotIn;
                    default:
                        return CompOp::None;
                    }
                }

                std::optional<PreprocessorValue> parseCondComparisonExpr(bool Evaluate)
                {
                    const std::optional<PreprocessorValue> Left = parseCondUnaryExpr(Evaluate);
                    core::SourceRange OpSpan;
                    const CompOp Op = matchComparisonOp(OpSpan);
                    if (Op == CompOp::None)
                    {
                        return Left;
                    }
                    bool EvalRight = Evaluate;
                    if (Op == CompOp::In || Op == CompOp::NotIn)
                    {
                        if (Evaluate)
                        {
                            if (!Left.has_value())
                            {
                                EvalRight = false;
                            }
                            else if (Left->isList())
                            {
                                reportInvalidCondition(OpSpan, "left operand of 'in' must not be a list");
                                EvalRight = false;
                            }
                        }
                    }
                    const std::optional<PreprocessorValue> Right = parseCondUnaryExpr(EvalRight);
                    if (!Evaluate || !EvalRight || !Left.has_value() || !Right.has_value())
                    {
                        return std::nullopt;
                    }
                    switch (Op)
                    {
                    case CompOp::Eq:
                    case CompOp::Ne:
                        if (!isSameValueType(*Left, *Right))
                        {
                            reportInvalidCondition(OpSpan, "cannot compare incompatible types '" + valueTypeName(*Left) + "' and '" + valueTypeName(*Right) + "'");
                            return std::nullopt;
                        }
                        if (Left->isList())
                        {
                            const auto& LeftList = std::get<PreprocessorList>(Left->Storage);
                            const auto& RightList = std::get<PreprocessorList>(Right->Storage);
                            if (!LeftList.empty() && !RightList.empty() && !isSameValueType(LeftList.front(), RightList.front()))
                            {
                                reportInvalidCondition(OpSpan, "cannot compare lists with incompatible element types '" + valueTypeName(LeftList.front()) + "' and '" + valueTypeName(RightList.front()) + "'");
                                return std::nullopt;
                            }
                        }
                        return PreprocessorValue(Op == CompOp::Eq ? valuesEqual(*Left, *Right) : !valuesEqual(*Left, *Right));
                    case CompOp::Lt:
                    case CompOp::Le:
                    case CompOp::Gt:
                    case CompOp::Ge:
                        {
                            const std::optional<int> Order = compareOrderedValues(*Left, *Right);
                            if (!Order.has_value())
                            {
                                reportInvalidCondition(OpSpan, "ordering comparison requires matching integer or Version operands");
                                return std::nullopt;
                            }
                            const bool Result = (Op == CompOp::Lt && *Order < 0) || (Op == CompOp::Le && *Order <= 0) || (Op == CompOp::Gt && *Order > 0) || (Op == CompOp::Ge && *Order >= 0);
                            return PreprocessorValue(Result);
                        }
                    case CompOp::In:
                    case CompOp::NotIn:
                        {
                            if (!Right->isList())
                            {
                                reportInvalidCondition(OpSpan, "right operand of 'in' must be a list");
                                return std::nullopt;
                            }
                            const auto& Elements = std::get<PreprocessorList>(Right->Storage);
                            bool Found = false;
                            for (const PreprocessorValue& Element : Elements)
                            {
                                if (!isSameValueType(*Left, Element))
                                {
                                    reportInvalidCondition(OpSpan, "list element type '" + valueTypeName(Element) + "' does not match left operand type '" + valueTypeName(*Left) + "'");
                                    return std::nullopt;
                                }
                                if (valuesEqual(*Left, Element))
                                {
                                    Found = true;
                                }
                            }
                            return PreprocessorValue(Op == CompOp::In ? Found : !Found);
                        }
                    case CompOp::None:
                        break;
                    }
                    return std::nullopt;
                }

                std::optional<PreprocessorValue> parseCondUnaryExpr(bool Evaluate)
                {
                    if (peek().is(TokenKind::Bang))
                    {
                        if (NestingDepth >= MaxNestingDepth)
                        {
                            reportInvalidCondition(peek().Span, "maximum preprocessor expression nesting depth exceeded");
                            return std::nullopt;
                        }
                        const Token Op = advance();
                        ++NestingDepth;
                        const std::optional<PreprocessorValue> Operand = parseCondUnaryExpr(Evaluate);
                        --NestingDepth;
                        if (!Evaluate || !Operand.has_value())
                        {
                            return std::nullopt;
                        }
                        if (!Operand->isBool())
                        {
                            reportInvalidCondition(Op.Span, "unary '!' requires a 'bool' operand");
                            return std::nullopt;
                        }
                        return PreprocessorValue(!std::get<bool>(Operand->Storage));
                    }
                    if (peek().is(TokenKind::Plus))
                    {
                        if (NestingDepth >= MaxNestingDepth)
                        {
                            reportInvalidCondition(peek().Span, "maximum preprocessor expression nesting depth exceeded");
                            return std::nullopt;
                        }
                        const Token Op = advance();
                        ++NestingDepth;
                        const std::optional<PreprocessorValue> Operand = parseCondUnaryExpr(Evaluate);
                        --NestingDepth;
                        if (!Evaluate || !Operand.has_value())
                        {
                            return std::nullopt;
                        }
                        if (!Operand->isInt())
                        {
                            reportInvalidCondition(Op.Span, "unary '+' requires an integer operand");
                            return std::nullopt;
                        }
                        return Operand;
                    }
                    if (peek().is(TokenKind::Minus))
                    {
                        if (NestingDepth >= MaxNestingDepth)
                        {
                            reportInvalidCondition(peek().Span, "maximum preprocessor expression nesting depth exceeded");
                            return std::nullopt;
                        }
                        const Token Op = advance();
                        if (peek().is(TokenKind::IntegerLiteral))
                        {
                            const Token IntToken = advance();
                            if (!Evaluate)
                            {
                                return std::nullopt;
                            }
                            const auto& Info = std::get<tokenizer::NumericInfo>(IntToken.Payload);
                            const std::optional<std::uint64_t> Magnitude = parseUnsignedInteger(Input.raw(IntToken), Info.Base);
                            constexpr std::uint64_t MinMagnitude = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1ULL;
                            if (!Magnitude.has_value() || *Magnitude > MinMagnitude)
                            {
                                reportInvalidCondition(core::SourceRange(Op.Span.getBegin(), IntToken.Span.getEnd()), "integer literal out of 64-bit signed range");
                                return std::nullopt;
                            }
                            if (*Magnitude == MinMagnitude)
                            {
                                return PreprocessorValue(std::numeric_limits<std::int64_t>::min());
                            }
                            return PreprocessorValue(-static_cast<std::int64_t>(*Magnitude));
                        }
                        ++NestingDepth;
                        const std::optional<PreprocessorValue> Operand = parseCondUnaryExpr(Evaluate);
                        --NestingDepth;
                        if (!Evaluate || !Operand.has_value())
                        {
                            return std::nullopt;
                        }
                        if (!Operand->isInt())
                        {
                            reportInvalidCondition(Op.Span, "unary '-' requires an integer operand");
                            return std::nullopt;
                        }
                        const std::int64_t Value = std::get<std::int64_t>(Operand->Storage);
                        if (Value == std::numeric_limits<std::int64_t>::min())
                        {
                            reportInvalidCondition(Op.Span, "integer negation overflow");
                            return std::nullopt;
                        }
                        return PreprocessorValue(-Value);
                    }
                    return parseCondPrimary(Evaluate);
                }

                std::optional<PreprocessorValue> parseCondPrimary(bool Evaluate)
                {
                    if (NestingDepth >= MaxNestingDepth)
                    {
                        reportInvalidCondition(peek().Span, "maximum preprocessor expression nesting depth exceeded");
                        return std::nullopt;
                    }
                    const Token& Current = peek();
                    if (Current.is(TokenKind::KwTrue))
                    {
                        advance();
                        return Evaluate ? std::optional<PreprocessorValue>(PreprocessorValue(true)) : std::nullopt;
                    }
                    if (Current.is(TokenKind::KwFalse))
                    {
                        advance();
                        return Evaluate ? std::optional<PreprocessorValue>(PreprocessorValue(false)) : std::nullopt;
                    }
                    if (Current.is(TokenKind::IntegerLiteral))
                    {
                        const Token IntToken = advance();
                        if (!Evaluate)
                        {
                            return std::nullopt;
                        }
                        const auto& Info = std::get<tokenizer::NumericInfo>(IntToken.Payload);
                        const std::optional<std::uint64_t> Parsed = parseUnsignedInteger(Input.raw(IntToken), Info.Base);
                        if (!Parsed.has_value() || *Parsed > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                        {
                            reportInvalidCondition(IntToken.Span, "integer literal out of 64-bit signed range");
                            return std::nullopt;
                        }
                        return PreprocessorValue(static_cast<std::int64_t>(*Parsed));
                    }
                    if (Current.is(TokenKind::StringLiteral))
                    {
                        const Token StringToken = advance();
                        if (!Evaluate)
                        {
                            return std::nullopt;
                        }
                        return PreprocessorValue(std::get<tokenizer::StringInfo>(StringToken.Payload).Decoded);
                    }
                    if (Current.is(TokenKind::Identifier))
                    {
                        return parseCondPathOrCall(Evaluate);
                    }
                    if (Current.is(TokenKind::LBracket))
                    {
                        return parseCondList(Evaluate);
                    }
                    if (Current.is(TokenKind::LParen))
                    {
                        ++NestingDepth;
                        advance();
                        const std::optional<PreprocessorValue> Inner = parseCondOrExpr(Evaluate);
                        expect(TokenKind::RParen);
                        --NestingDepth;
                        return Inner;
                    }
                    reportExpected(Current, "preprocessor condition expression");
                    return std::nullopt;
                }

                std::optional<PreprocessorValue> parseCondPathOrCall(bool Evaluate)
                {
                    const Token First = advance();
                    std::string Path = std::get<tokenizer::IdentifierInfo>(First.Payload).Name;
                    core::SourceLocation EndLoc = First.Span.getEnd();
                    while (peek().is(TokenKind::Dot))
                    {
                        advance();
                        if (!peek().is(TokenKind::Identifier))
                        {
                            reportExpected(peek(), "identifier");
                            return std::nullopt;
                        }
                        const Token Segment = advance();
                        Path.push_back('.');
                        Path.append(std::get<tokenizer::IdentifierInfo>(Segment.Payload).Name);
                        EndLoc = Segment.Span.getEnd();
                    }
                    const core::SourceRange PathSpan(First.Span.getBegin(), EndLoc);
                    if (peek().is(TokenKind::LParen))
                    {
                        ++NestingDepth;
                        advance();
                        std::vector<PreprocessorValue> Args;
                        bool ArgsValid = true;
                        if (!peek().is(TokenKind::RParen))
                        {
                            while (!atEnd())
                            {
                                const std::optional<PreprocessorValue> Arg = parseCondOrExpr(Evaluate);
                                if (Evaluate)
                                {
                                    if (Arg.has_value())
                                    {
                                        Args.push_back(*Arg);
                                    }
                                    else
                                    {
                                        ArgsValid = false;
                                    }
                                }
                                if (!peek().is(TokenKind::Comma))
                                {
                                    break;
                                }
                                advance();
                                if (peek().is(TokenKind::RParen))
                                {
                                    break;
                                }
                            }
                        }
                        const core::SourceLocation CallEnd = peek().Span.getEnd();
                        expect(TokenKind::RParen);
                        --NestingDepth;
                        if (!Evaluate || !ArgsValid)
                        {
                            return std::nullopt;
                        }
                        const PreprocessorFunction* Fn = Environment.findFunction(Path);
                        if (Fn == nullptr)
                        {
                            reportInvalidCondition(core::SourceRange(First.Span.getBegin(), CallEnd), "unknown preprocessor query function '" + Path + "'");
                            return std::nullopt;
                        }
                        PreprocessorCallResult CallResult = (*Fn)(Args);
                        if (!CallResult.Value.has_value())
                        {
                            reportInvalidCondition(core::SourceRange(First.Span.getBegin(), CallEnd), CallResult.Error.empty() ? ("preprocessor query function '" + Path + "' failed") : CallResult.Error);
                            return std::nullopt;
                        }
                        return std::move(CallResult.Value);
                    }
                    if (!Evaluate)
                    {
                        return std::nullopt;
                    }
                    const PreprocessorValue* Found = Environment.findValue(Path);
                    if (Found == nullptr)
                    {
                        reportInvalidCondition(PathSpan, "unknown preprocessor environment symbol '" + Path + "'");
                        return std::nullopt;
                    }
                    return *Found;
                }

                std::optional<PreprocessorValue> parseCondList(bool Evaluate)
                {
                    ++NestingDepth;
                    advance();
                    PreprocessorList Elements;
                    bool AllValid = true;
                    if (!peek().is(TokenKind::RBracket))
                    {
                        while (!atEnd())
                        {
                            const core::SourceLocation ElemStart = peek().Span.getBegin();
                            const std::optional<PreprocessorValue> Element = parseCondOrExpr(Evaluate);
                            const core::SourceLocation ElemEnd = Position > 0 ? Tokens[Position - 1].Span.getEnd() : ElemStart;
                            const core::SourceRange ElemSpan(ElemStart, ElemEnd);
                            if (Evaluate)
                            {
                                if (!Element.has_value())
                                {
                                    AllValid = false;
                                }
                                else if (Element->isList())
                                {
                                    reportInvalidCondition(ElemSpan, "nested list is not allowed in preprocessor list literal");
                                    AllValid = false;
                                }
                                else if (!Elements.empty() && !isSameValueType(Elements.front(), *Element))
                                {
                                    reportInvalidCondition(ElemSpan, "preprocessor list element type '" + valueTypeName(*Element) + "' does not match first element type '" + valueTypeName(Elements.front()) + "'");
                                    AllValid = false;
                                }
                                else
                                {
                                    Elements.push_back(*Element);
                                }
                            }
                            if (!peek().is(TokenKind::Comma))
                            {
                                break;
                            }
                            advance();
                            if (peek().is(TokenKind::RBracket))
                            {
                                break;
                            }
                        }
                    }
                    expect(TokenKind::RBracket);
                    --NestingDepth;
                    if (!Evaluate || !AllValid)
                    {
                        return std::nullopt;
                    }
                    return PreprocessorValue(std::move(Elements));
                }

                FrontendContext& Context;
                const PreprocessorEnvironment& Environment;
                const tokenizer::TokenizedBuffer& Input;
                const std::vector<Token>& Tokens;
                std::vector<Token>& Output;
                core::SourceId Source;
                std::size_t MaxNestingDepth = 0;
                std::size_t Position = 0;
                std::size_t NestingDepth = 0;
                bool HasError = false;
        };
    } // namespace

    std::string_view targetOSName(target::TargetOS OS) noexcept
    {
        switch (OS)
        {
        case target::TargetOS::Unknown:
            return "Unknown";
        case target::TargetOS::Windows:
            return "Windows";
        case target::TargetOS::Linux:
            return "Linux";
        case target::TargetOS::MacOS:
            return "MacOS";
        case target::TargetOS::None:
            return "None";
        }
        return "Unknown";
    }

    std::string_view targetArchName(target::TargetArch Arch) noexcept
    {
        switch (Arch)
        {
        case target::TargetArch::Unknown:
            return "Unknown";
        case target::TargetArch::X86:
            return "X86";
        case target::TargetArch::X86_64:
            return "X86_64";
        case target::TargetArch::AArch64:
            return "AArch64";
        case target::TargetArch::RiscV32:
            return "RiscV32";
        case target::TargetArch::RiscV64:
            return "RiscV64";
        }
        return "Unknown";
    }

    std::string_view targetBackendName(target::TargetBackend Backend) noexcept
    {
        switch (Backend)
        {
        case target::TargetBackend::AOT:
            return "AOT";
        }
        return "AOT";
    }

    std::string_view byteOrderName(target::ByteOrder Order) noexcept
    {
        switch (Order)
        {
        case target::ByteOrder::LittleEndian:
            return "LittleEndian";
        case target::ByteOrder::BigEndian:
            return "BigEndian";
        }
        return "LittleEndian";
    }

    std::string_view buildModeName(BuildMode Mode) noexcept
    {
        switch (Mode)
        {
        case BuildMode::Debug:
            return "Debug";
        case BuildMode::Release:
            return "Release";
        }
        return "Debug";
    }

    std::expected<std::string, PreprocessorKeyError> normalizePreprocessorKey(std::string_view Key, bool AllowDotted)
    {
        const std::string_view Namespace = AllowDotted ? "config" : "feature";
        if (Key.empty())
        {
            return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(Key), {}, "preprocessor key must not be empty"});
        }
        if (!AllowDotted)
        {
            return normalizeIdentifierSegment(Key, Key, Namespace);
        }
        std::string Result;
        std::size_t Start = 0;
        while (true)
        {
            const std::size_t Dot = Key.find('.', Start);
            const std::string_view Segment = Dot == std::string_view::npos ? Key.substr(Start) : Key.substr(Start, Dot - Start);
            auto Normalized = normalizeIdentifierSegment(Key, Segment, Namespace);
            if (!Normalized.has_value())
            {
                return std::unexpected(std::move(Normalized.error()));
            }
            if (!Result.empty())
            {
                Result.push_back('.');
            }
            Result.append(*Normalized);
            if (Dot == std::string_view::npos)
            {
                break;
            }
            Start = Dot + 1U;
        }
        return Result;
    }

    PreprocessorEnvironment::PreprocessorEnvironment()
    {
        registerBuiltinFunction("version", [](std::span<const PreprocessorValue> Arguments) -> PreprocessorCallResult
                                {
                                    if (Arguments.size() != 3U)
                                    {
                                        return {std::nullopt, "version() expects exactly 3 integer arguments"};
                                    }
                                    std::uint32_t Parts[3] = {};
                                    for (std::size_t Index = 0; Index < 3U; ++Index)
                                    {
                                        if (!Arguments[Index].isInt())
                                        {
                                            return {std::nullopt, "version() arguments must be integers"};
                                        }
                                        const std::int64_t Value = std::get<std::int64_t>(Arguments[Index].Storage);
                                        if (Value < 0 || Value > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max()))
                                        {
                                            return {std::nullopt, "version() component out of range"};
                                        }
                                        Parts[Index] = static_cast<std::uint32_t>(Value);
                                    }
                                    return {PreprocessorValue(core::Version(Parts[0], Parts[1], Parts[2])), {}};
                                });
    }

    std::expected<PreprocessorEnvironment, PreprocessorKeyError> PreprocessorEnvironment::createStandard(const target::TargetContext& Target, BuildMode Mode, core::Version InkVersion)
    {
        PreprocessorStandardOptions Options;
        Options.Target = Target;
        Options.Mode = Mode;
        Options.InkVersion = InkVersion;
        Options.TargetFeatures.assign(Target.enabledFeatures().begin(), Target.enabledFeatures().end());
        return createStandard(Options);
    }

    std::expected<PreprocessorEnvironment, PreprocessorKeyError> PreprocessorEnvironment::createStandard(const PreprocessorStandardOptions& Options)
    {
        std::vector<std::pair<std::string, bool>> CombinedFeatures;
        CombinedFeatures.reserve(Options.FeatureEntries.size() + Options.Features.size());
        for (const auto& Entry : Options.FeatureEntries)
        {
            CombinedFeatures.push_back(Entry);
        }
        for (const auto& [Name, Enabled] : Options.Features)
        {
            CombinedFeatures.emplace_back(Name, Enabled);
        }

        std::vector<std::pair<std::string, PreprocessorConfigValue>> CombinedConfigs;
        CombinedConfigs.reserve(Options.ConfigEntries.size() + Options.Configs.size());
        for (const auto& Entry : Options.ConfigEntries)
        {
            CombinedConfigs.push_back(Entry);
        }
        for (const auto& [Key, Value] : Options.Configs)
        {
            CombinedConfigs.emplace_back(Key, Value);
        }

        PreprocessorEnvironment Env;
        Env.defineTarget(Options.Target, Options.TargetFeatures);
        Env.defineBuildMode(Options.Mode);
        Env.defineInkVersion(Options.InkVersion);
        if (const auto Res = Env.defineFeatures(CombinedFeatures); !Res.has_value())
        {
            return std::unexpected(Res.error());
        }
        if (const auto Res = Env.defineConfigs(CombinedConfigs); !Res.has_value())
        {
            return std::unexpected(Res.error());
        }
        return Env;
    }

    void PreprocessorEnvironment::defineTarget(const target::TargetContext& Target, std::span<const std::string> Features)
    {
        constexpr target::TargetOS AllOS[] = {
            target::TargetOS::Unknown,
            target::TargetOS::Windows,
            target::TargetOS::Linux,
            target::TargetOS::MacOS,
            target::TargetOS::None,
        };
        for (const target::TargetOS Entry : AllOS)
        {
            defineEnum("TargetOS", std::string(targetOSName(Entry)));
        }

        constexpr target::TargetArch AllArch[] = {
            target::TargetArch::Unknown,
            target::TargetArch::X86,
            target::TargetArch::X86_64,
            target::TargetArch::AArch64,
            target::TargetArch::RiscV32,
            target::TargetArch::RiscV64,
        };
        for (const target::TargetArch Entry : AllArch)
        {
            defineEnum("TargetArch", std::string(targetArchName(Entry)));
        }

        constexpr target::TargetBackend AllBackends[] = {
            target::TargetBackend::AOT,
        };
        for (const target::TargetBackend Entry : AllBackends)
        {
            defineEnum("TargetBackend", std::string(targetBackendName(Entry)));
        }

        constexpr target::ByteOrder AllOrders[] = {
            target::ByteOrder::LittleEndian,
            target::ByteOrder::BigEndian,
        };
        for (const target::ByteOrder Entry : AllOrders)
        {
            defineEnum("ByteOrder", std::string(byteOrderName(Entry)));
        }

        defineValue("target.os", PreprocessorValue(PreprocessorEnumValue{"TargetOS", std::string(targetOSName(Target.os()))}));
        defineValue("target.arch", PreprocessorValue(PreprocessorEnumValue{"TargetArch", std::string(targetArchName(Target.arch()))}));
        defineValue("target.backend", PreprocessorValue(PreprocessorEnumValue{"TargetBackend", std::string(targetBackendName(Target.backend()))}));
        defineValue("target.pointerWidth", PreprocessorValue(static_cast<std::int64_t>(Target.pointerWidth())));
        defineValue("target.byteOrder", PreprocessorValue(PreprocessorEnumValue{"ByteOrder", std::string(byteOrderName(Target.byteOrder()))}));

        TargetFeatures.assign(Features.begin(), Features.end());
        std::sort(TargetFeatures.begin(), TargetFeatures.end());
        TargetFeatures.erase(std::unique(TargetFeatures.begin(), TargetFeatures.end()), TargetFeatures.end());
        HasTargetFeatureQuery = true;

        std::unordered_set<std::string> EnabledFeatures(TargetFeatures.begin(), TargetFeatures.end());
        registerBuiltinFunction("target.hasFeature", [Enabled = std::move(EnabledFeatures)](std::span<const PreprocessorValue> Arguments) -> PreprocessorCallResult
                                {
                                    if (Arguments.size() != 1U || !Arguments[0].isString())
                                    {
                                        return {std::nullopt, "target.hasFeature() expects exactly 1 string argument"};
                                    }
                                    const std::string& Feature = std::get<std::string>(Arguments[0].Storage);
                                    return {PreprocessorValue(Enabled.contains(Feature)), {}};
                                });
    }

    void PreprocessorEnvironment::defineBuildMode(BuildMode Mode)
    {
        constexpr BuildMode AllModes[] = {
            BuildMode::Debug,
            BuildMode::Release,
        };
        for (const BuildMode Entry : AllModes)
        {
            defineEnum("BuildMode", std::string(buildModeName(Entry)));
        }
        defineValue("build.mode", PreprocessorValue(PreprocessorEnumValue{"BuildMode", std::string(buildModeName(Mode))}));
    }

    void PreprocessorEnvironment::defineInkVersion(core::Version Version)
    {
        defineValue("ink.version", PreprocessorValue(Version));
        defineValue("ink.version.major", PreprocessorValue(static_cast<std::int64_t>(Version.getMajor())));
        defineValue("ink.version.minor", PreprocessorValue(static_cast<std::int64_t>(Version.getMinor())));
        defineValue("ink.version.patch", PreprocessorValue(static_cast<std::int64_t>(Version.getPatch())));
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineFeature(std::string_view Name, bool Enabled)
    {
        auto Canonical = normalizePreprocessorKey(Name, false);
        if (!Canonical.has_value())
        {
            return std::unexpected(std::move(Canonical.error()));
        }
        defineValue("feature." + *Canonical, PreprocessorValue(Enabled));
        return {};
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineConfig(std::string_view Key, PreprocessorConfigValue Value)
    {
        auto Canonical = normalizePreprocessorKey(Key, true);
        if (!Canonical.has_value())
        {
            return std::unexpected(std::move(Canonical.error()));
        }
        defineValue("config." + *Canonical, toPreprocessorValue(Value));
        return {};
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineFeatures(std::span<const std::pair<std::string, bool>> Entries)
    {
        std::unordered_map<std::string, bool> Staged;
        Staged.reserve(Entries.size());
        for (const auto& [RawName, Enabled] : Entries)
        {
            auto Canonical = normalizePreprocessorKey(RawName, false);
            if (!Canonical.has_value())
            {
                return std::unexpected(std::move(Canonical.error()));
            }
            const auto [It, Inserted] = Staged.emplace(*Canonical, Enabled);
            if (!Inserted && It->second != Enabled)
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::ConflictingDuplicate, "feature", RawName, *Canonical, "conflicting values for canonical feature key 'feature." + *Canonical + "'"});
            }
        }
        for (const auto& [Canonical, Enabled] : Staged)
        {
            defineValue("feature." + Canonical, PreprocessorValue(Enabled));
        }
        return {};
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineConfigs(std::span<const std::pair<std::string, PreprocessorConfigValue>> Entries)
    {
        std::unordered_map<std::string, PreprocessorConfigValue> Staged;
        Staged.reserve(Entries.size());
        for (const auto& [RawKey, Value] : Entries)
        {
            auto Canonical = normalizePreprocessorKey(RawKey, true);
            if (!Canonical.has_value())
            {
                return std::unexpected(std::move(Canonical.error()));
            }
            const auto [It, Inserted] = Staged.emplace(*Canonical, Value);
            if (!Inserted && !(It->second == Value))
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::ConflictingDuplicate, "config", RawKey, *Canonical, "conflicting values for canonical config key 'config." + *Canonical + "'"});
            }
        }
        for (const auto& [Canonical, Value] : Staged)
        {
            defineValue("config." + Canonical, toPreprocessorValue(Value));
        }
        return {};
    }

    void PreprocessorEnvironment::defineValue(std::string Path, PreprocessorValue Value)
    {
        Values.insert_or_assign(std::move(Path), std::move(Value));
    }

    void PreprocessorEnvironment::defineEnum(std::string TypeName, std::string MemberName)
    {
        std::string FullPath = TypeName + "." + MemberName;
        Values.insert_or_assign(std::move(FullPath), PreprocessorValue(PreprocessorEnumValue{std::move(TypeName), std::move(MemberName)}));
    }

    void PreprocessorEnvironment::defineFunction(std::string Path, PreprocessorFunction Function)
    {
        HasOpaqueCustomFunction = true;
        Functions.insert_or_assign(std::move(Path), std::move(Function));
    }

    void PreprocessorEnvironment::registerBuiltinFunction(std::string Path, PreprocessorFunction Function)
    {
        Functions.insert_or_assign(std::move(Path), std::move(Function));
    }

    const PreprocessorValue* PreprocessorEnvironment::findValue(std::string_view Path) const noexcept
    {
        const auto Found = Values.find(std::string(Path));
        return Found == Values.end() ? nullptr : &Found->second;
    }

    const PreprocessorFunction* PreprocessorEnvironment::findFunction(std::string_view Path) const noexcept
    {
        const auto Found = Functions.find(std::string(Path));
        return Found == Functions.end() ? nullptr : &Found->second;
    }

    std::span<const std::string> PreprocessorEnvironment::targetFeatures() const noexcept
    {
        return TargetFeatures;
    }

    bool PreprocessorEnvironment::hasTargetFeatureQuery() const noexcept
    {
        return HasTargetFeatureQuery;
    }

    bool PreprocessorEnvironment::hasOpaqueCustomFunction() const noexcept
    {
        return HasOpaqueCustomFunction;
    }

    std::optional<PreprocessorEnvDigest> PreprocessorEnvironment::computeDigest() const
    {
        if (HasOpaqueCustomFunction)
        {
            return std::nullopt;
        }
        llvm::SHA256 Hasher;
        hashU8(Hasher, HasTargetFeatureQuery ? 0x01U : 0x00U);

        std::vector<const std::pair<const std::string, PreprocessorValue>*> SortedValues;
        SortedValues.reserve(Values.size());
        for (const auto& Entry : Values)
        {
            SortedValues.push_back(&Entry);
        }
        std::sort(SortedValues.begin(), SortedValues.end(), [](const auto* Left, const auto* Right)
                  {
                      return Left->first < Right->first;
                  });

        hashU32LE(Hasher, static_cast<std::uint32_t>(SortedValues.size()));
        for (const auto* Entry : SortedValues)
        {
            hashString(Hasher, Entry->first);
            hashPreprocessorValue(Hasher, Entry->second);
        }

        hashU32LE(Hasher, static_cast<std::uint32_t>(TargetFeatures.size()));
        for (const std::string& Feature : TargetFeatures)
        {
            hashString(Hasher, Feature);
        }

        PreprocessorEnvDigest Digest;
        Digest.Sha256 = Hasher.final();
        return Digest;
    }

    const std::string& PreprocessedBuffer::source() const noexcept
    {
        static const std::string Empty;
        return Source == nullptr ? Empty : Source->text();
    }

    const std::string& PreprocessedBuffer::sourceName() const noexcept
    {
        static const std::string Empty;
        return Source == nullptr ? Empty : Source->name();
    }

    core::SourceId PreprocessedBuffer::sourceId() const noexcept
    {
        return Source == nullptr ? core::SourceId{} : Source->id();
    }

    std::string_view PreprocessedBuffer::raw(const tokenizer::Token& Token) const noexcept
    {
        if (Source == nullptr || Token.Span.isInvalid() || Token.Span.getEnd().getByteOffset() > source().size())
        {
            return {};
        }
        return std::string_view(source()).substr(Token.Span.getBegin().getByteOffset(), Token.Span.size());
    }

    bool PreprocessedBuffer::isRegisteredWith(const core::SourceManager& Sources) const noexcept
    {
        const std::shared_ptr<const core::SourceBuffer> Registered = Sources.findSource(sourceId());
        return Registered != nullptr && Registered == Source;
    }

    Preprocessor::Preprocessor(FrontendContext& Context, const PreprocessorEnvironment& Environment)
        : Context(Context),
          Environment(Environment)
    {
    }

    PreprocessedBuffer Preprocessor::preprocess(const tokenizer::TokenizedBuffer& Input) const
    {
        PreprocessedBuffer Result;
        if (!Input.succeeded() || !Input.isRegisteredWith(Context.sourceManager()))
        {
            return Result;
        }
        Result.Source = Context.sourceManager().findSource(Input.sourceId());
        if (Result.Source == nullptr)
        {
            return Result;
        }
        Result.Succeeded = Runner(Context, Environment, Input, Result.Tokens).run();
        return Result;
    }

    PreprocessedBuffer preprocess(FrontendContext& Context, const tokenizer::TokenizedBuffer& Input, const PreprocessorEnvironment& Environment)
    {
        return Preprocessor(Context, Environment).preprocess(Input);
    }
} // namespace ink::frontend::preprocessor
