#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/frontend/tokenizer/unicode.h"

#include <llvm/ADT/ArrayRef.h>
#include <llvm/Support/SHA256.h>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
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

        // The same spelling tables drive enum registration and built-in value projection.
        constexpr std::pair<target::TargetOS, std::string_view> TargetOSNames[] = {
            {target::TargetOS::Unknown, "Unknown"},
            {target::TargetOS::Windows, "Windows"},
            {target::TargetOS::Linux, "Linux"},
            {target::TargetOS::MacOS, "MacOS"},
            {target::TargetOS::None, "None"},
        };

        constexpr std::pair<target::TargetArch, std::string_view> TargetArchNames[] = {
            {target::TargetArch::Unknown, "Unknown"},
            {target::TargetArch::X86, "X86"},
            {target::TargetArch::X86_64, "X86_64"},
            {target::TargetArch::AArch64, "AArch64"},
            {target::TargetArch::RiscV32, "RiscV32"},
            {target::TargetArch::RiscV64, "RiscV64"},
        };

        constexpr std::pair<target::TargetBackend, std::string_view> TargetBackendNames[] = {
            {target::TargetBackend::AOT, "AOT"},
        };

        constexpr std::pair<target::ByteOrder, std::string_view> ByteOrderNames[] = {
            {target::ByteOrder::LittleEndian, "LittleEndian"},
            {target::ByteOrder::BigEndian, "BigEndian"},
        };

        constexpr std::pair<BuildMode, std::string_view> BuildModeNames[] = {
            {BuildMode::Debug, "Debug"},
            {BuildMode::Release, "Release"},
        };

        template <typename Enum, std::size_t Size>
        std::string_view enumName(Enum Value, const std::pair<Enum, std::string_view> (&Names)[Size]) noexcept
        {
            for (const auto& [Entry, Name] : Names)
            {
                if (Entry == Value)
                {
                    return Name;
                }
            }
            return Names[0].second;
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
            std::uint64_t Value = 0;
            const char* End = Text.data() + Text.size();
            const auto Parsed = std::from_chars(Text.data(), End, Value, static_cast<int>(Base));
            if (Parsed.ec != std::errc{} || Parsed.ptr != End)
            {
                return std::nullopt;
            }
            return Value;
        }

        std::expected<std::string, PreprocessorKeyError> normalizeIdentifierSegment(std::string_view FullKey, std::string_view Segment, std::string_view Namespace)
        {
            if (Segment.empty())
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "empty key segment is not permitted"});
            }
            if (tokenizer::identifierPrefixLength(Segment) != Segment.size())
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "key segment must be one complete UTF-8 identifier"});
            }
            std::string Normalized;
            if (!tokenizer::unicode::normalizeNfc(Segment, Normalized))
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "failed to normalize key segment to Unicode NFC"});
            }
            const TokenKind Kind = tokenizer::classifyIdentifier(Normalized);
            if (Kind == TokenKind::Underscore)
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), Normalized, "standalone '_' is not a valid preprocessor key identifier"});
            }
            if (Kind != TokenKind::Identifier)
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

        PreprocessorValue toPreprocessorValue(bool Enabled)
        {
            return PreprocessorValue(Enabled);
        }

        PreprocessorValue toPreprocessorValue(const PreprocessorConfigValue& Value)
        {
            return std::visit([](const auto& Item)
                              {
                                  return PreprocessorValue(Item);
                              },
                              Value.Storage);
        }

        // Validate the whole input layer before committing any binding. Preserve input order for failures.
        template <typename ValueType>
        std::expected<void, PreprocessorKeyError> defineEntries(std::unordered_map<std::string, PreprocessorValue>& Values, std::span<const std::pair<std::string, ValueType>> Entries, bool AllowDotted)
        {
            const std::string Namespace = AllowDotted ? "config" : "feature";
            std::unordered_map<std::string, PreprocessorValue> Staged;
            Staged.reserve(Entries.size());
            for (const auto& [RawKey, Input] : Entries)
            {
                auto Canonical = normalizePreprocessorKey(RawKey, AllowDotted);
                if (!Canonical)
                {
                    return std::unexpected(std::move(Canonical.error()));
                }
                auto Value = toPreprocessorValue(Input);
                const auto [It, Inserted] = Staged.try_emplace(Namespace + "." + *Canonical, std::move(Value));
                if (!Inserted && It->second != Value)
                {
                    return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::ConflictingDuplicate, Namespace, RawKey, *Canonical, "conflicting values for canonical " + Namespace + " key '" + It->first + "'"});
                }
            }
            for (auto& [Key, Value] : Staged)
            {
                Values.insert_or_assign(Key, std::move(Value));
            }
            return {};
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
                    parsePreprocessItems(true, false);
                    Output.push_back(Tokens.back());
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
                    Context.diagnosticEngine().report<DiagnosticKind::PreprocessorUnexpectedDirective>(Source, Entry.Span, describeTokenKind(Entry.Kind));
                }

                void reportExpected(const Token& Actual, std::string Expected)
                {
                    HasError = true;
                    Context.diagnosticEngine().report<DiagnosticKind::PreprocessorExpectedToken>(Source, Actual.Span, std::move(Expected), describeTokenKind(Actual.Kind));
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
                    if (ExpressionDepthExceeded)
                    {
                        return false;
                    }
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

                // Recover iteratively so even a deeply nested rejected branch cannot consume a parent's #endif.
                void skipOverDepthSection(const Token& OpeningIf)
                {
                    std::size_t Depth = 1;
                    while (!atEnd())
                    {
                        const Token& Current = advance();
                        if (Current.is(TokenKind::HashIf))
                        {
                            ++Depth;
                        }
                        else if (Current.is(TokenKind::HashEndif) && --Depth == 0)
                        {
                            return;
                        }
                    }
                    reportUnterminated(OpeningIf);
                }

                void parseCondSection(bool ParentActive)
                {
                    const Token& OpeningIf = advance();
                    if (NestingDepth >= MaxNestingDepth)
                    {
                        reportInvalidCondition(OpeningIf.Span, "maximum preprocessor conditional nesting depth exceeded");
                        skipOverDepthSection(OpeningIf);
                        return;
                    }
                    ++NestingDepth;
                    bool BranchTaken = false;
                    bool SawElse = false;
                    bool IsElse = false;
                    for (;;)
                    {
                        const bool Eligible = ParentActive && !BranchTaken && !SawElse;
                        const bool Selected = IsElse ? Eligible : parseConditionHeader(Eligible);
                        if (ExpressionDepthExceeded)
                        {
                            ExpressionDepthExceeded = false;
                            skipOverDepthSection(OpeningIf);
                            break;
                        }
                        BranchTaken |= Selected;
                        SawElse |= IsElse;
                        parsePreprocessItems(Selected, true);
                        if (atEnd())
                        {
                            reportUnterminated(OpeningIf);
                            break;
                        }
                        const Token& Delimiter = advance();
                        if (Delimiter.is(TokenKind::HashEndif))
                        {
                            break;
                        }
                        if (SawElse)
                        {
                            reportUnexpectedDirective(Delimiter);
                        }
                        IsElse = Delimiter.is(TokenKind::HashElse);
                    }
                    --NestingDepth;
                }

                using OperandParser = std::optional<PreprocessorValue> (Runner::*)(bool);

                std::optional<PreprocessorValue> parseLogicalChain(bool Evaluate, TokenKind Kind, OperandParser ParseOperand)
                {
                    auto Left = (this->*ParseOperand)(Evaluate);
                    const bool ShortCircuitValue = Kind == TokenKind::PipePipe;
                    while (peek().is(Kind))
                    {
                        const Token& Op = advance();
                        if (Left && !Left->isBool())
                        {
                            reportInvalidCondition(Op.Span, "logical " + describeTokenKind(Kind) + " requires 'bool' operands");
                            Left.reset();
                        }
                        // A short-circuited operand still has to satisfy the full grammar.
                        const bool EvalRight = Evaluate && Left && std::get<bool>(Left->Storage) != ShortCircuitValue;
                        auto Right = (this->*ParseOperand)(EvalRight);
                        if (EvalRight)
                        {
                            if (Right && !Right->isBool())
                            {
                                reportInvalidCondition(Op.Span, "logical " + describeTokenKind(Kind) + " requires 'bool' operands");
                                Right.reset();
                            }
                            Left = std::move(Right);
                        }
                    }
                    return Left;
                }

                std::optional<PreprocessorValue> parseCondOrExpr(bool Evaluate)
                {
                    return parseLogicalChain(Evaluate, TokenKind::PipePipe, &Runner::parseCondAndExpr);
                }

                std::optional<PreprocessorValue> parseCondAndExpr(bool Evaluate)
                {
                    return parseLogicalChain(Evaluate, TokenKind::AmpAmp, &Runner::parseCondComparisonExpr);
                }

                std::optional<PreprocessorValue> parseCondComparisonExpr(bool Evaluate)
                {
                    auto Left = parseCondUnaryExpr(Evaluate);
                    if (!peek().isOneOf(TokenKind::EqualEqual, TokenKind::BangEqual, TokenKind::Less, TokenKind::LessEqual, TokenKind::Greater, TokenKind::GreaterEqual, TokenKind::KwIn, TokenKind::BangIn))
                    {
                        return Left;
                    }
                    const Token& Op = advance();
                    bool EvalRight = Evaluate;
                    if (Evaluate && Op.isOneOf(TokenKind::KwIn, TokenKind::BangIn))
                    {
                        if (Left && Left->isList())
                        {
                            reportInvalidCondition(Op.Span, "left operand of 'in' must not be a list");
                            Left.reset();
                        }
                        EvalRight = Left.has_value();
                    }
                    const std::optional<PreprocessorValue> Right = parseCondUnaryExpr(EvalRight);
                    if (!Evaluate || !EvalRight || !Left.has_value() || !Right.has_value())
                    {
                        return std::nullopt;
                    }
                    switch (Op.Kind)
                    {
                    case TokenKind::EqualEqual:
                    case TokenKind::BangEqual:
                        if (!isSameValueType(*Left, *Right))
                        {
                            reportInvalidCondition(Op.Span, "cannot compare incompatible types '" + valueTypeName(*Left) + "' and '" + valueTypeName(*Right) + "'");
                            return std::nullopt;
                        }
                        if (Left->isList())
                        {
                            const auto& LeftList = std::get<PreprocessorList>(Left->Storage);
                            const auto& RightList = std::get<PreprocessorList>(Right->Storage);
                            if (!LeftList.empty() && !RightList.empty() && !isSameValueType(LeftList.front(), RightList.front()))
                            {
                                reportInvalidCondition(Op.Span, "cannot compare lists with incompatible element types '" + valueTypeName(LeftList.front()) + "' and '" + valueTypeName(RightList.front()) + "'");
                                return std::nullopt;
                            }
                        }
                        return PreprocessorValue(Op.is(TokenKind::EqualEqual) ? *Left == *Right : *Left != *Right);
                    case TokenKind::Less:
                    case TokenKind::LessEqual:
                    case TokenKind::Greater:
                    case TokenKind::GreaterEqual:
                        {
                            const std::optional<int> Order = compareOrderedValues(*Left, *Right);
                            if (!Order.has_value())
                            {
                                reportInvalidCondition(Op.Span, "ordering comparison requires matching integer or Version operands");
                                return std::nullopt;
                            }
                            const bool Result = (Op.is(TokenKind::Less) && *Order < 0) || (Op.is(TokenKind::LessEqual) && *Order <= 0) || (Op.is(TokenKind::Greater) && *Order > 0) || (Op.is(TokenKind::GreaterEqual) && *Order >= 0);
                            return PreprocessorValue(Result);
                        }
                    case TokenKind::KwIn:
                    case TokenKind::BangIn:
                        {
                            if (!Right->isList())
                            {
                                reportInvalidCondition(Op.Span, "right operand of 'in' must be a list");
                                return std::nullopt;
                            }
                            const auto& Elements = std::get<PreprocessorList>(Right->Storage);
                            bool Found = false;
                            for (const PreprocessorValue& Element : Elements)
                            {
                                if (!isSameValueType(*Left, Element))
                                {
                                    reportInvalidCondition(Op.Span, "list element type '" + valueTypeName(Element) + "' does not match left operand type '" + valueTypeName(*Left) + "'");
                                    return std::nullopt;
                                }
                                if (*Left == Element)
                                {
                                    Found = true;
                                }
                            }
                            return PreprocessorValue(Op.is(TokenKind::KwIn) ? Found : !Found);
                        }
                    default:
                        break;
                    }
                    return std::nullopt;
                }

                // Count nested sections and expression descents. Leaves do not consume a level.
                bool enterExpression()
                {
                    if (NestingDepth >= MaxNestingDepth)
                    {
                        ExpressionDepthExceeded = true;
                        reportInvalidCondition(peek().Span, "maximum preprocessor expression nesting depth exceeded");
                        return false;
                    }
                    ++NestingDepth;
                    return true;
                }

                // On exhaustion, leave the rejected delimiter in place. The enclosing #if handles
                // recovery once all expression frames have unwound, including short-circuited ones.
                bool leaveDelimitedExpression(TokenKind Close)
                {
                    --NestingDepth;
                    return !ExpressionDepthExceeded && expect(Close);
                }

                std::optional<PreprocessorValue> parseInteger(bool Evaluate, const Token* Minus = nullptr)
                {
                    const Token& Literal = advance();
                    if (!Evaluate)
                    {
                        return std::nullopt;
                    }
                    const auto& Info = std::get<tokenizer::NumericInfo>(Literal.Payload);
                    const auto Magnitude = parseUnsignedInteger(Input.raw(Literal), Info.Base);
                    constexpr std::uint64_t MinMagnitude = std::uint64_t{1} << 63U;
                    if (Minus && Magnitude == MinMagnitude)
                    {
                        return PreprocessorValue(std::numeric_limits<std::int64_t>::min());
                    }
                    if (!Magnitude || *Magnitude >= MinMagnitude)
                    {
                        const auto Span = Minus ? core::SourceRange(Minus->Span.getBegin(), Literal.Span.getEnd()) : Literal.Span;
                        reportInvalidCondition(Span, "integer literal out of 64-bit signed range");
                        return std::nullopt;
                    }
                    const auto Value = static_cast<std::int64_t>(*Magnitude);
                    return PreprocessorValue(Minus ? -Value : Value);
                }

                std::optional<PreprocessorValue> parseCondUnaryExpr(bool Evaluate)
                {
                    if (!peek().isOneOf(TokenKind::Bang, TokenKind::Plus, TokenKind::Minus))
                    {
                        return parseCondPrimary(Evaluate);
                    }
                    if (!enterExpression())
                    {
                        return std::nullopt;
                    }
                    const Token& Op = advance();
                    // Only a direct unary minus can admit the otherwise out-of-range magnitude 2^63.
                    const bool NegativeLiteral = Op.is(TokenKind::Minus) && peek().is(TokenKind::IntegerLiteral);
                    auto Operand = NegativeLiteral ? parseInteger(Evaluate, &Op) : parseCondUnaryExpr(Evaluate);
                    --NestingDepth;
                    if (!Operand || NegativeLiteral)
                    {
                        return Operand;
                    }
                    if (Op.is(TokenKind::Bang))
                    {
                        if (!Operand->isBool())
                        {
                            reportInvalidCondition(Op.Span, "unary '!' requires a 'bool' operand");
                            return std::nullopt;
                        }
                        return PreprocessorValue(!std::get<bool>(Operand->Storage));
                    }
                    if (!Operand->isInt())
                    {
                        reportInvalidCondition(Op.Span, "unary " + describeTokenKind(Op.Kind) + " requires an integer operand");
                        return std::nullopt;
                    }
                    if (Op.is(TokenKind::Plus))
                    {
                        return Operand;
                    }
                    const auto Value = std::get<std::int64_t>(Operand->Storage);
                    if (Value == std::numeric_limits<std::int64_t>::min())
                    {
                        reportInvalidCondition(Op.Span, "integer negation overflow");
                        return std::nullopt;
                    }
                    return PreprocessorValue(-Value);
                }

                std::optional<PreprocessorValue> parseCondPrimary(bool Evaluate)
                {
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
                        return parseInteger(Evaluate);
                    }
                    if (Current.is(TokenKind::StringLiteral))
                    {
                        const Token& StringToken = advance();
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
                        if (!enterExpression())
                        {
                            return std::nullopt;
                        }
                        advance();
                        const std::optional<PreprocessorValue> Inner = parseCondOrExpr(Evaluate);
                        return leaveDelimitedExpression(TokenKind::RParen) ? Inner : std::nullopt;
                    }
                    reportExpected(Current, "preprocessor condition expression");
                    return std::nullopt;
                }

                std::optional<PreprocessorValue> parseCondPathOrCall(bool Evaluate)
                {
                    const Token& First = advance();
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
                        const Token& Segment = advance();
                        Path.push_back('.');
                        Path.append(std::get<tokenizer::IdentifierInfo>(Segment.Payload).Name);
                        EndLoc = Segment.Span.getEnd();
                    }
                    const core::SourceRange PathSpan(First.Span.getBegin(), EndLoc);
                    if (peek().is(TokenKind::LParen))
                    {
                        if (!enterExpression())
                        {
                            return std::nullopt;
                        }
                        advance();
                        std::vector<PreprocessorValue> Args;
                        bool ArgsValid = true;
                        if (!peek().is(TokenKind::RParen))
                        {
                            while (!atEnd())
                            {
                                auto Arg = parseCondOrExpr(Evaluate);
                                if (Evaluate)
                                {
                                    if (Arg.has_value())
                                    {
                                        Args.push_back(std::move(*Arg));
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
                        if (!leaveDelimitedExpression(TokenKind::RParen) || !Evaluate || !ArgsValid)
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
                    if (!enterExpression())
                    {
                        return std::nullopt;
                    }
                    advance();
                    PreprocessorList Elements;
                    bool AllValid = true;
                    if (!peek().is(TokenKind::RBracket))
                    {
                        while (!atEnd())
                        {
                            const core::SourceLocation ElemStart = peek().Span.getBegin();
                            auto Element = parseCondOrExpr(Evaluate);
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
                                    Elements.push_back(std::move(*Element));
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
                    if (!leaveDelimitedExpression(TokenKind::RBracket) || !Evaluate || !AllValid)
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
                bool ExpressionDepthExceeded = false;
        };
    } // namespace

    std::string_view targetOSName(target::TargetOS OS) noexcept
    {
        return enumName(OS, TargetOSNames);
    }

    std::string_view targetArchName(target::TargetArch Arch) noexcept
    {
        return enumName(Arch, TargetArchNames);
    }

    std::string_view targetBackendName(target::TargetBackend Backend) noexcept
    {
        return enumName(Backend, TargetBackendNames);
    }

    std::string_view byteOrderName(target::ByteOrder Order) noexcept
    {
        return enumName(Order, ByteOrderNames);
    }

    std::string_view buildModeName(BuildMode Mode) noexcept
    {
        return enumName(Mode, BuildModeNames);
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

    std::expected<PreprocessorEnvironment, PreprocessorKeyError> PreprocessorEnvironment::createStandard(const PreprocessorStandardOptions& Options)
    {
        PreprocessorEnvironment Env;
        Env.defineTarget(Options.Target);
        Env.defineBuildMode(Options.Mode);
        Env.defineInkVersion(Options.InkVersion);
        if (auto Res = Env.defineFeatures(Options.FeatureEntries); !Res)
        {
            return std::unexpected(std::move(Res.error()));
        }
        if (auto Res = Env.defineConfigs(Options.ConfigEntries); !Res)
        {
            return std::unexpected(std::move(Res.error()));
        }
        return Env;
    }

    void PreprocessorEnvironment::defineTarget(const target::TargetContext& Target)
    {
        for (const auto& Entry : TargetOSNames)
        {
            defineEnum("TargetOS", std::string(Entry.second));
        }
        for (const auto& Entry : TargetArchNames)
        {
            defineEnum("TargetArch", std::string(Entry.second));
        }
        for (const auto& Entry : TargetBackendNames)
        {
            defineEnum("TargetBackend", std::string(Entry.second));
        }
        for (const auto& Entry : ByteOrderNames)
        {
            defineEnum("ByteOrder", std::string(Entry.second));
        }

        defineValue("target.os", PreprocessorValue(PreprocessorEnumValue{"TargetOS", std::string(targetOSName(Target.os()))}));
        defineValue("target.arch", PreprocessorValue(PreprocessorEnumValue{"TargetArch", std::string(targetArchName(Target.arch()))}));
        defineValue("target.backend", PreprocessorValue(PreprocessorEnumValue{"TargetBackend", std::string(targetBackendName(Target.backend()))}));
        defineValue("target.pointerWidth", PreprocessorValue(static_cast<std::int64_t>(Target.pointerWidth())));
        defineValue("target.byteOrder", PreprocessorValue(PreprocessorEnumValue{"ByteOrder", std::string(byteOrderName(Target.byteOrder()))}));

        const auto Features = Target.enabledFeatures();
        TargetFeatures = std::make_shared<const std::vector<std::string>>(Features.begin(), Features.end());
        registerBuiltinFunction("target.hasFeature", [Enabled = TargetFeatures](std::span<const PreprocessorValue> Arguments) -> PreprocessorCallResult
                                {
                                    if (Arguments.size() != 1U || !Arguments[0].isString())
                                    {
                                        return {std::nullopt, "target.hasFeature() expects exactly 1 string argument"};
                                    }
                                    const std::string& Feature = std::get<std::string>(Arguments[0].Storage);
                                    return {PreprocessorValue(std::binary_search(Enabled->begin(), Enabled->end(), Feature)), {}};
                                });
    }

    void PreprocessorEnvironment::defineBuildMode(BuildMode Mode)
    {
        for (const auto& Entry : BuildModeNames)
        {
            defineEnum("BuildMode", std::string(Entry.second));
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
        const std::pair<std::string, bool> Entry{std::string(Name), Enabled};
        return defineFeatures({&Entry, 1U});
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineConfig(std::string_view Key, PreprocessorConfigValue Value)
    {
        const std::pair<std::string, PreprocessorConfigValue> Entry{std::string(Key), std::move(Value)};
        return defineConfigs({&Entry, 1U});
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineFeatures(std::span<const std::pair<std::string, bool>> Entries)
    {
        return defineEntries(Values, Entries, false);
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineConfigs(std::span<const std::pair<std::string, PreprocessorConfigValue>> Entries)
    {
        return defineEntries(Values, Entries, true);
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

    bool PreprocessorEnvironment::defineFunction(std::string Path, PreprocessorFunction Function)
    {
        if (!Function)
        {
            return false;
        }
        HasOpaqueCustomFunction = true;
        Functions.insert_or_assign(std::move(Path), std::move(Function));
        return true;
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
        return TargetFeatures ? std::span<const std::string>(*TargetFeatures) : std::span<const std::string>{};
    }

    bool PreprocessorEnvironment::hasTargetFeatureQuery() const noexcept
    {
        return TargetFeatures != nullptr;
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
        hashU8(Hasher, hasTargetFeatureQuery() ? 0x01U : 0x00U);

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

        hashU32LE(Hasher, static_cast<std::uint32_t>(targetFeatures().size()));
        for (const std::string& Feature : targetFeatures())
        {
            hashString(Hasher, Feature);
        }

        PreprocessorEnvDigest Digest;
        Digest.Sha256 = Hasher.final();
        return Digest;
    }

    PreprocessedBuffer preprocess(FrontendContext& Context, const tokenizer::TokenizedBuffer& Input, const PreprocessorEnvironment& Environment)
    {
        PreprocessedBuffer Result;
        if (!Input.succeeded())
        {
            return Result;
        }
        Result.Source = Input.registeredSource(Context.sourceManager());
        if (Result.Source == nullptr)
        {
            return Result;
        }
        Result.Succeeded = Runner(Context, Environment, Input, Result.Tokens).run();
        return Result;
    }
} // namespace ink::frontend::preprocessor
