#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/numeric/numeric_literal.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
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

        template <typename... Functions>
        struct Overloaded : Functions...
        {
                using Functions::operator()...;
        };

        std::string valueTypeName(const PreprocessorValue& Value)
        {
            return std::visit(
                Overloaded{
                    [](bool) -> std::string
                    {
                        return "bool";
                    },
                    [](std::int64_t) -> std::string
                    {
                        return "int";
                    },
                    [](const std::string&) -> std::string
                    {
                        return "string";
                    },
                    [](const core::Version&) -> std::string
                    {
                        return "Version";
                    },
                    [](const PreprocessorEnumValue& EnumVal) -> std::string
                    {
                        return EnumVal.TypeName;
                    },
                    [](const PreprocessorList&) -> std::string
                    {
                        return "list";
                    },
                },
                Value.Storage);
        }

        bool validateFunctionResultValue(const PreprocessorValue& Value, std::string& ErrorOut)
        {
            if (!Value.isList())
            {
                return true;
            }
            const auto& Elements = std::get<PreprocessorList>(Value.Storage);
            for (const PreprocessorValue& Element : Elements)
            {
                if (Element.isList())
                {
                    ErrorOut = "preprocessor query function returned a nested list";
                    return false;
                }
                if (!isSameValueType(Elements.front(), Element))
                {
                    ErrorOut = "preprocessor query function returned a list with mismatched element types '" + valueTypeName(Element) + "' and '" + valueTypeName(Elements.front()) + "'";
                    return false;
                }
            }
            return true;
        }

        std::optional<int> compareOrderedValues(const PreprocessorValue& Left, const PreprocessorValue& Right) noexcept
        {
            if (Left.isInt() && Right.isInt())
            {
                const auto Ordering = std::get<std::int64_t>(Left.Storage) <=> std::get<std::int64_t>(Right.Storage);
                return Ordering < 0 ? -1 : (Ordering > 0 ? 1 : 0);
            }
            if (Left.isVersion() && Right.isVersion())
            {
                const auto Ordering = std::get<core::Version>(Left.Storage) <=> std::get<core::Version>(Right.Storage);
                return Ordering < 0 ? -1 : (Ordering > 0 ? 1 : 0);
            }
            return std::nullopt;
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
                    Output.reserve(Tokens.size());
                    parsePreprocessItems(true, false);
                    Output.push_back(Tokens.back());
                    return ErrorCount == 0;
                }

            private:
                struct NestingGuard final
                {
                        std::size_t& Depth;

                        explicit NestingGuard(std::size_t& Depth) noexcept
                            : Depth(Depth)
                        {
                            ++this->Depth;
                        }

                        ~NestingGuard() noexcept
                        {
                            --Depth;
                        }

                        NestingGuard(const NestingGuard&) = delete;
                        NestingGuard& operator=(const NestingGuard&) = delete;
                };

                core::SourceRange spanFrom(std::size_t StartPos) const noexcept
                {
                    return Position > StartPos ? core::SourceRange(Tokens[StartPos].Span.getBegin(), Tokens[Position - 1].Span.getEnd()) : Tokens[StartPos].Span;
                }
                const Token& peek() const noexcept
                {
                    return Position < Tokens.size() ? Tokens[Position] : Tokens.back();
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
                    ++ErrorCount;
                    Context.diagnosticEngine().report<DiagnosticKind::PreprocessorUnexpectedDirective>(Source, Entry.Span, describeTokenKind(Entry.Kind));
                }

                void reportExpected(const Token& Actual, std::string Expected)
                {
                    ++ErrorCount;
                    Context.diagnosticEngine().report<DiagnosticKind::PreprocessorExpectedToken>(Source, Actual.Span, std::move(Expected), describeTokenKind(Actual.Kind));
                }

                void reportInvalidCondition(core::SourceRange Span, std::string Description)
                {
                    ++ErrorCount;
                    Context.diagnosticEngine().report<DiagnosticKind::PreprocessorInvalidCondition>(Source, Span, std::move(Description));
                }

                void reportUnterminated(const Token& OpeningIf)
                {
                    ++ErrorCount;
                    core::Diagnostic Entry = core::makeDiagnosticBuilder<DiagnosticKind::PreprocessorUnterminatedConditional>(peek().Span).source(Source).related(DiagnosticRelatedKind::UnclosedPreprocessorDirective, Source, OpeningIf.Span).build();
                    Context.diagnosticEngine().report(std::move(Entry));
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
                    const std::size_t ErrorsBefore = ErrorCount;
                    if (!expect(TokenKind::LParen))
                    {
                        return false;
                    }
                    const std::size_t StartPos = Position;
                    const std::optional<PreprocessorValue> Result = parseCondOrExpr(Evaluate);
                    if (ExpressionDepthExceeded)
                    {
                        return false;
                    }
                    const core::SourceRange ExprSpan = spanFrom(StartPos);
                    if (!peek().is(TokenKind::RParen))
                    {
                        reportExpected(peek(), describeTokenKind(TokenKind::RParen));
                        skipToConditionEnd();
                        return false;
                    }
                    advance();
                    if (!Evaluate || ErrorCount != ErrorsBefore || !Result.has_value())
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
                    const NestingGuard DepthScope(NestingDepth);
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
                            reportInvalidCondition(Op.Span, "left operand of " + describeTokenKind(Op.Kind) + " must not be a list");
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
                                reportInvalidCondition(Op.Span, "right operand of " + describeTokenKind(Op.Kind) + " must be a list");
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
                    const auto Magnitude = core::parseUnsigned<std::uint64_t>(Input.raw(Literal), Input.numericBase(Literal));
                    constexpr std::uint64_t MinMagnitude = std::uint64_t{1} << 63U;
                    if (Minus && Magnitude && *Magnitude == MinMagnitude)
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
                    std::optional<PreprocessorValue> Operand;
                    const Token& Op = advance();
                    // Only a direct unary minus can admit the otherwise out-of-range magnitude 2^63.
                    const bool NegativeLiteral = Op.is(TokenKind::Minus) && peek().is(TokenKind::IntegerLiteral);
                    {
                        // enterExpression() already incremented NestingDepth; decrement automatically on exit.
                        struct UnwindDepth final
                        {
                                std::size_t& Depth;

                                ~UnwindDepth() noexcept
                                {
                                    --Depth;
                                }
                        } Scope{NestingDepth};
                        Operand = NegativeLiteral ? parseInteger(Evaluate, &Op) : parseCondUnaryExpr(Evaluate);
                    }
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
                        return PreprocessorValue(Input.stringText(StringToken));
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
                        auto Inner = parseCondOrExpr(Evaluate);
                        if (!leaveDelimitedExpression(TokenKind::RParen))
                        {
                            return std::nullopt;
                        }
                        return Inner;
                    }
                    reportExpected(Current, "preprocessor condition expression");
                    return std::nullopt;
                }

                std::optional<PreprocessorValue> parseCondPathOrCall(bool Evaluate)
                {
                    const Token& First = advance();
                    std::string Path(Input.identifierText(First));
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
                        Path.append(Input.identifierText(Segment));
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
                        // A short-circuited argument can retain its value even after a syntax error.
                        const std::size_t ErrorsBefore = ErrorCount;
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
                        if (!leaveDelimitedExpression(TokenKind::RParen) || !Evaluate || !ArgsValid || ErrorCount != ErrorsBefore)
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
                        std::string ValidationError;
                        if (!validateFunctionResultValue(*CallResult.Value, ValidationError))
                        {
                            reportInvalidCondition(core::SourceRange(First.Span.getBegin(), CallEnd), std::move(ValidationError));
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
                            const std::size_t ElemStartPos = Position;
                            auto Element = parseCondOrExpr(Evaluate);
                            const core::SourceRange ElemSpan = spanFrom(ElemStartPos);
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
                std::size_t ErrorCount = 0;
                bool ExpressionDepthExceeded = false;
        };
    } // namespace

    PreprocessedBuffer preprocess(FrontendContext& Context, const tokenizer::TokenizedBuffer& Input, const PreprocessorEnvironment& Environment)
    {
        PreprocessedBuffer Result;
        if (!Input.succeeded() || Input.tokens().empty())
        {
            return Result;
        }
        Result.Source = Input.registeredSource(Context.sourceManager());
        if (Result.Source == nullptr)
        {
            return Result;
        }
        Result.Payloads = Input.payloadArena();
        Result.Succeeded = Runner(Context, Environment, Input, Result.Tokens).run();
        return Result;
    }
} // namespace ink::frontend::preprocessor
