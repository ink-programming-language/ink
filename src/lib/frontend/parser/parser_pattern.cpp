#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    namespace
    {
        bool canStartRangeBoundToken(const Token& Entry, bool IsSpliceStart) noexcept
        {
            if (IsSpliceStart)
            {
                return true;
            }
            return Entry.isOneOf(TokenKind::Minus, TokenKind::IntegerLiteral, TokenKind::FloatLiteral, TokenKind::CharLiteral, TokenKind::Identifier);
        }
    } // namespace

    ast::Pattern* ParserImpl::parsePattern()
    {
        RecursionScope Guard(*this, "pattern");
        if (!Guard)
        {
            return Ast.make<ast::ErrorPattern>(currentSpan());
        }
        ast::Pattern* First = parsePatternAtom();
        return parseOrTail(First);
    }

    ast::Pattern* ParserImpl::parseOrTail(ast::Pattern* FirstAtom)
    {
        if (!check(TokenKind::Pipe))
        {
            return FirstAtom;
        }
        std::vector<ast::Pattern*> Alternatives;
        Alternatives.push_back(FirstAtom);
        while (match(TokenKind::Pipe))
        {
            Alternatives.push_back(parsePatternAtom());
        }
        return Ast.make<ast::OrPattern>(Ast.copySpan(Alternatives), SourceRange(FirstAtom->getSourceRange().getBegin(), Alternatives.back()->getSourceRange().getEnd()));
    }

    ast::Pattern* ParserImpl::parsePatternFromFirstDeclName(ast::DeclName FirstName)
    {
        RecursionScope Guard(*this, "pattern");
        if (!Guard)
        {
            return Ast.make<ast::ErrorPattern>(FirstName.Span);
        }
        ast::Pattern* First = parsePatternAtomFromFirstDeclName(FirstName);
        return parseOrTail(First);
    }

    ast::Pattern* ParserImpl::parsePatternFromBindingPrefix(ast::MutabilityKind Mutability, ast::DeclName Name, SourceLocation StartLoc)
    {
        RecursionScope Guard(*this, "pattern");
        if (!Guard)
        {
            return Ast.make<ast::ErrorPattern>(spanFrom(StartLoc));
        }
        ast::TypeNode* Type = match(TokenKind::Colon) ? parseType() : nullptr;
        ast::Pattern* Binding = Ast.make<ast::BindingPattern>(true, Mutability, ast::BindingName::fromDeclName(Name), Type, spanFrom(StartLoc));
        return parseOrTail(Binding);
    }

    ast::Pattern* ParserImpl::parsePatternAtomFromFirstDeclName(ast::DeclName FirstName)
    {
        const SourceLocation StartLoc = FirstName.Span.getBegin();
        if (match(TokenKind::Colon))
        {
            ast::TypeNode* Type = parseType();
            return Ast.make<ast::BindingPattern>(false, ast::MutabilityKind::Const, ast::BindingName::fromDeclName(FirstName), Type, spanFrom(StartLoc));
        }
        ast::NamedType* Path = parseNamedTypeFromFirstName(FirstName);
        return parsePathPatternTail(Path, StartLoc);
    }

    ast::RangeBound* ParserImpl::parseRangeBound()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (match(TokenKind::Minus))
        {
            if (check(TokenKind::IntegerLiteral))
            {
                const Token Tok = advance();
                const auto& Info = std::get<tokenizer::NumericInfo>(Tok.Payload);
                return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Integer, true, Ast.copyString(tokenRaw(Tok)), Info.Base, 0, false, nullptr, spanFrom(StartLoc)});
            }
            if (check(TokenKind::FloatLiteral))
            {
                const Token Tok = advance();
                return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Float, true, Ast.copyString(tokenRaw(Tok)), core::NumericBase::Decimal, 0, false, nullptr, spanFrom(StartLoc)});
            }
            if (check(TokenKind::Identifier) || isAtSpliceStart())
            {
                ast::NamedType* Path = parseNamedType();
                return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Path, true, {}, core::NumericBase::Decimal, 0, false, Path, spanFrom(StartLoc)});
            }
            reportExpected("numeric literal or path after '-' in range bound");
            return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Integer, true, {}, core::NumericBase::Decimal, 0, false, nullptr, spanFrom(StartLoc)});
        }
        if (check(TokenKind::IntegerLiteral))
        {
            const Token Tok = advance();
            const auto& Info = std::get<tokenizer::NumericInfo>(Tok.Payload);
            return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Integer, false, Ast.copyString(tokenRaw(Tok)), Info.Base, 0, false, nullptr, Tok.Span});
        }
        if (check(TokenKind::FloatLiteral))
        {
            const Token Tok = advance();
            return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Float, false, Ast.copyString(tokenRaw(Tok)), core::NumericBase::Decimal, 0, false, nullptr, Tok.Span});
        }
        if (check(TokenKind::CharLiteral))
        {
            const Token Tok = advance();
            const auto& Info = std::get<tokenizer::CharInfo>(Tok.Payload);
            return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Char, false, {}, core::NumericBase::Decimal, Info.Value, Info.Raw, nullptr, Tok.Span});
        }
        if (check(TokenKind::Identifier) || isAtSpliceStart())
        {
            ast::NamedType* Path = parseNamedType();
            return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Path, false, {}, core::NumericBase::Decimal, 0, false, Path, Path->getSourceRange()});
        }
        reportExpected("range bound");
        return Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Integer, false, {}, core::NumericBase::Decimal, 0, false, nullptr, currentSpan()});
    }

    ast::Pattern* ParserImpl::parsePatternAtom()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (isAtSpliceStart())
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            return parsePatternAtomFromFirstDeclName(ast::DeclName::makeSplice(Splice, Splice->getSourceRange()));
        }
        if (check(TokenKind::Underscore))
        {
            const SourceRange UnderSpan = advance().Span;
            if (match(TokenKind::Colon))
            {
                ast::TypeNode* Type = parseType();
                return Ast.make<ast::BindingPattern>(false, ast::MutabilityKind::Const, ast::BindingName::makeDiscard(UnderSpan), Type, spanFrom(StartLoc));
            }
            return Ast.make<ast::WildcardPattern>(UnderSpan);
        }
        if (check(TokenKind::KwVar) || check(TokenKind::KwConst))
        {
            const ast::MutabilityKind Mut = check(TokenKind::KwVar) ? ast::MutabilityKind::Var : ast::MutabilityKind::Const;
            advance();
            const ast::DeclName Name = parseDeclName();
            ast::TypeNode* Type = match(TokenKind::Colon) ? parseType() : nullptr;
            return Ast.make<ast::BindingPattern>(true, Mut, ast::BindingName::fromDeclName(Name), Type, spanFrom(StartLoc));
        }
        if (check(TokenKind::DotDot) || check(TokenKind::DotDotEqual))
        {
            const bool Inclusive = check(TokenKind::DotDotEqual);
            advance();
            ast::RangeBound* End = parseRangeBound();
            return Ast.make<ast::RangePattern>(nullptr, End, Inclusive, spanFrom(StartLoc));
        }
        if (check(TokenKind::Minus) || check(TokenKind::IntegerLiteral) || check(TokenKind::FloatLiteral) || check(TokenKind::CharLiteral))
        {
            ast::RangeBound* StartBound = parseRangeBound();
            if (check(TokenKind::DotDot) || check(TokenKind::DotDotEqual))
            {
                const bool Inclusive = check(TokenKind::DotDotEqual);
                advance();
                ast::RangeBound* EndBound = nullptr;
                if (Inclusive || canStartRangeBoundToken(peek(), isAtSpliceStart()))
                {
                    EndBound = parseRangeBound();
                }
                return Ast.make<ast::RangePattern>(StartBound, EndBound, Inclusive, spanFrom(StartLoc));
            }
            switch (StartBound->Kind)
            {
            case ast::RangeBoundKind::Integer:
                return Ast.make<ast::LiteralPattern>(ast::LiteralPatternKind::Integer, StartBound->Negated, StartBound->RawText, StartBound->NumericBase, 0, false, tokenizer::StringMode::EscapedSingleLine, std::string_view{}, false, nullptr, StartBound->Span);
            case ast::RangeBoundKind::Float:
                return Ast.make<ast::LiteralPattern>(ast::LiteralPatternKind::Float, StartBound->Negated, StartBound->RawText, core::NumericBase::Decimal, 0, false, tokenizer::StringMode::EscapedSingleLine, std::string_view{}, false, nullptr, StartBound->Span);
            case ast::RangeBoundKind::Char:
                return Ast.make<ast::LiteralPattern>(ast::LiteralPatternKind::Char, false, std::string_view{}, core::NumericBase::Decimal, StartBound->CharValue, StartBound->CharRaw, tokenizer::StringMode::EscapedSingleLine, std::string_view{}, false, nullptr, StartBound->Span);
            case ast::RangeBoundKind::Path:
                return Ast.make<ast::LiteralPattern>(ast::LiteralPatternKind::NegatedPath, true, std::string_view{}, core::NumericBase::Decimal, 0, false, tokenizer::StringMode::EscapedSingleLine, std::string_view{}, false, StartBound->Path, StartBound->Span);
            }
        }
        if (check(TokenKind::StringLiteral))
        {
            const Token& StrToken = advance();
            const auto& Info = std::get<tokenizer::StringInfo>(StrToken.Payload);
            return Ast.make<ast::LiteralPattern>(ast::LiteralPatternKind::String, false, std::string_view{}, core::NumericBase::Decimal, 0, false, Info.Mode, Ast.copyString(Info.Decoded), false, nullptr, StrToken.Span);
        }
        if (check(TokenKind::KwTrue) || check(TokenKind::KwFalse))
        {
            const bool Value = check(TokenKind::KwTrue);
            const SourceRange BoolSpan = advance().Span;
            return Ast.make<ast::LiteralPattern>(ast::LiteralPatternKind::Bool, false, std::string_view{}, core::NumericBase::Decimal, 0, false, tokenizer::StringMode::EscapedSingleLine, std::string_view{}, Value, nullptr, BoolSpan);
        }
        if (check(TokenKind::KwNullptr))
        {
            const SourceRange NullptrSpan = advance().Span;
            return Ast.make<ast::LiteralPattern>(ast::LiteralPatternKind::Nullptr, false, std::string_view{}, core::NumericBase::Decimal, 0, false, tokenizer::StringMode::EscapedSingleLine, std::string_view{}, false, nullptr, NullptrSpan);
        }
        if (check(TokenKind::LBracket))
        {
            return parseArrayPattern();
        }
        if (check(TokenKind::LParen))
        {
            return parseParenOrTuplePattern();
        }
        if (check(TokenKind::Identifier))
        {
            const Token& IdentToken = advance();
            return parsePatternAtomFromFirstDeclName(ast::DeclName::makeIdentifier(internToken(IdentToken), IdentToken.Span));
        }
        reportExpected("pattern");
        return Ast.make<ast::ErrorPattern>(currentSpan());
    }

    ast::Pattern* ParserImpl::parsePathPatternTail(ast::NamedType* Path, SourceLocation StartLoc)
    {
        if (check(TokenKind::LParen))
        {
            const SourceRange OpenSpan = advance().Span;
            ast::PatternArgList Args;
            if (!check(TokenKind::RParen))
            {
                Args = parsePatternArgList();
            }
            expectClosing(TokenKind::RParen, OpenSpan);
            return Ast.make<ast::PathPattern>(Path, true, Args, spanFrom(StartLoc));
        }
        if (check(TokenKind::DotDot) || check(TokenKind::DotDotEqual))
        {
            const bool Inclusive = check(TokenKind::DotDotEqual);
            advance();
            ast::RangeBound* StartBound = Ast.make<ast::RangeBound>(ast::RangeBound{ast::RangeBoundKind::Path, false, {}, core::NumericBase::Decimal, 0, false, Path, Path->getSourceRange()});
            ast::RangeBound* EndBound = nullptr;
            if (Inclusive || canStartRangeBoundToken(peek(), isAtSpliceStart()))
            {
                EndBound = parseRangeBound();
            }
            return Ast.make<ast::RangePattern>(StartBound, EndBound, Inclusive, spanFrom(StartLoc));
        }
        return Ast.make<ast::PathPattern>(Path, false, ast::PatternArgList{}, spanFrom(StartLoc));
    }

    ast::PatternArgList ParserImpl::parsePatternArgList()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        std::vector<ast::PatternArg> Args;
        while (!atEnd() && !check(TokenKind::RParen))
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation ArgStart = peek().Span.getBegin();
            if (check(TokenKind::Ellipsis))
            {
                const SourceRange EllipsisSpan = advance().Span;
                Args.push_back(ast::PatternArg{true, false, ast::MutabilityKind::Const, false, {}, false, {}, nullptr, EllipsisSpan});
            }
            else if (check(TokenKind::KwVar) || check(TokenKind::KwConst))
            {
                const ast::MutabilityKind Mut = check(TokenKind::KwVar) ? ast::MutabilityKind::Var : ast::MutabilityKind::Const;
                advance();
                const ast::DeclName Name = parseDeclName();
                if (match(TokenKind::Ellipsis))
                {
                    Args.push_back(ast::PatternArg{true, true, Mut, true, Name, false, {}, nullptr, spanFrom(ArgStart)});
                }
                else
                {
                    ast::Pattern* SubPattern = parsePatternFromBindingPrefix(Mut, Name, ArgStart);
                    Args.push_back(ast::PatternArg{false, false, ast::MutabilityKind::Const, false, {}, false, {}, SubPattern, SubPattern->getSourceRange()});
                }
            }
            else if (check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Assign))
            {
                const Token LabelToken = advance();
                advance();
                ast::Pattern* SubPattern = parsePattern();
                Args.push_back(ast::PatternArg{false, false, ast::MutabilityKind::Const, false, {}, true, ast::DeclName::makeIdentifier(internToken(LabelToken), LabelToken.Span), SubPattern, spanFrom(ArgStart)});
            }
            // Local LL(3): distinguish unmarked 'rest...' from type pack index 'Ts...[0]'.
            else if (check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Ellipsis) && (Cursor.isPreparsedSplice(2) || !peek(2).is(TokenKind::LBracket)))
            {
                const Token NameToken = advance();
                advance();
                Args.push_back(ast::PatternArg{true, false, ast::MutabilityKind::Const, true, ast::DeclName::makeIdentifier(internToken(NameToken), NameToken.Span), false, {}, nullptr, spanFrom(ArgStart)});
            }
            else if (isAtSpliceStart())
            {
                ast::SpliceExpr* Splice = parseSpliceExpr();
                const ast::DeclName FirstName = ast::DeclName::makeSplice(Splice, Splice->getSourceRange());
                if (match(TokenKind::Assign))
                {
                    ast::Pattern* SubPattern = parsePattern();
                    Args.push_back(ast::PatternArg{false, false, ast::MutabilityKind::Const, false, {}, true, FirstName, SubPattern, spanFrom(ArgStart)});
                }
                else if (check(TokenKind::Ellipsis) && (Cursor.isPreparsedSplice(1) || !peek(1).is(TokenKind::LBracket)))
                {
                    advance();
                    Args.push_back(ast::PatternArg{true, false, ast::MutabilityKind::Const, true, FirstName, false, {}, nullptr, spanFrom(ArgStart)});
                }
                else
                {
                    ast::Pattern* SubPattern = parsePatternFromFirstDeclName(FirstName);
                    Args.push_back(ast::PatternArg{false, false, ast::MutabilityKind::Const, false, {}, false, {}, SubPattern, spanFrom(ArgStart)});
                }
            }
            else
            {
                ast::Pattern* SubPattern = parsePattern();
                Args.push_back(ast::PatternArg{false, false, ast::MutabilityKind::Const, false, {}, false, {}, SubPattern, spanFrom(ArgStart)});
            }
            if (!match(TokenKind::Comma))
            {
                break;
            }
            if (check(TokenKind::RParen))
            {
                break;
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return ast::PatternArgList{Ast.copySpan(Args), spanFrom(StartLoc)};
    }

    ast::SequencePatternItem ParserImpl::parseSequencePatternItem()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (check(TokenKind::Ellipsis))
        {
            const SourceRange EllipsisSpan = advance().Span;
            return ast::SequencePatternItem{true, false, ast::MutabilityKind::Const, false, {}, nullptr, EllipsisSpan};
        }
        if (check(TokenKind::KwVar) || check(TokenKind::KwConst))
        {
            const ast::MutabilityKind Mut = check(TokenKind::KwVar) ? ast::MutabilityKind::Var : ast::MutabilityKind::Const;
            advance();
            const ast::DeclName Name = parseDeclName();
            if (match(TokenKind::Ellipsis))
            {
                return ast::SequencePatternItem{true, true, Mut, true, Name, nullptr, spanFrom(StartLoc)};
            }
            ast::Pattern* Pat = parsePatternFromBindingPrefix(Mut, Name, StartLoc);
            return ast::SequencePatternItem{false, false, ast::MutabilityKind::Const, false, {}, Pat, Pat->getSourceRange()};
        }
        // Local LL(3): distinguish 'rest...' from type pack index 'Ts...[0]'.
        if (check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Ellipsis) && (Cursor.isPreparsedSplice(2) || !peek(2).is(TokenKind::LBracket)))
        {
            const Token NameToken = advance();
            advance();
            return ast::SequencePatternItem{true, false, ast::MutabilityKind::Const, true, ast::DeclName::makeIdentifier(internToken(NameToken), NameToken.Span), nullptr, spanFrom(StartLoc)};
        }
        if (isAtSpliceStart())
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            const ast::DeclName FirstName = ast::DeclName::makeSplice(Splice, Splice->getSourceRange());
            if (check(TokenKind::Ellipsis) && (Cursor.isPreparsedSplice(1) || !peek(1).is(TokenKind::LBracket)))
            {
                advance();
                return ast::SequencePatternItem{true, false, ast::MutabilityKind::Const, true, FirstName, nullptr, spanFrom(StartLoc)};
            }
            ast::Pattern* Pat = parsePatternFromFirstDeclName(FirstName);
            return ast::SequencePatternItem{false, false, ast::MutabilityKind::Const, false, {}, Pat, Pat->getSourceRange()};
        }
        ast::Pattern* Pat = parsePattern();
        return ast::SequencePatternItem{false, false, ast::MutabilityKind::Const, false, {}, Pat, Pat->getSourceRange()};
    }

    ast::Pattern* ParserImpl::parseArrayPattern()
    {
        const SourceRange OpenSpan = advance().Span;
        std::vector<ast::SequencePatternItem> Items;
        if (!check(TokenKind::RBracket))
        {
            while (!atEnd())
            {
                const std::size_t Before = Cursor.progressStamp();
                Items.push_back(parseSequencePatternItem());
                if (!match(TokenKind::Comma))
                {
                    break;
                }
                if (check(TokenKind::RBracket))
                {
                    break;
                }
                if (Cursor.progressStamp() == Before)
                {
                    advance();
                }
            }
        }
        expectClosing(TokenKind::RBracket, OpenSpan);
        return Ast.make<ast::ArrayPattern>(Ast.copySpan(Items), spanFrom(OpenSpan.getBegin()));
    }

    ast::Pattern* ParserImpl::parseParenOrTuplePattern()
    {
        const SourceRange OpenSpan = advance().Span;
        if (match(TokenKind::RParen))
        {
            return Ast.make<ast::TuplePattern>(std::span<const ast::SequencePatternItem>{}, spanFrom(OpenSpan.getBegin()));
        }
        const ast::SequencePatternItem First = parseSequencePatternItem();
        if (match(TokenKind::Comma))
        {
            std::vector<ast::SequencePatternItem> Items;
            Items.push_back(First);
            if (!check(TokenKind::RParen))
            {
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Items.push_back(parseSequencePatternItem());
                    if (!match(TokenKind::Comma))
                    {
                        break;
                    }
                    if (check(TokenKind::RParen))
                    {
                        break;
                    }
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
            }
            expectClosing(TokenKind::RParen, OpenSpan);
            return Ast.make<ast::TuplePattern>(Ast.copySpan(Items), spanFrom(OpenSpan.getBegin()));
        }
        expectClosing(TokenKind::RParen, OpenSpan);
        if (First.IsRest)
        {
            std::vector<ast::SequencePatternItem> Items{First};
            return Ast.make<ast::TuplePattern>(Ast.copySpan(Items), spanFrom(OpenSpan.getBegin()));
        }
        return Ast.make<ast::ParenPattern>(First.SubPattern, spanFrom(OpenSpan.getBegin()));
    }

    ast::BindingTarget* ParserImpl::parseBindingTarget()
    {
        if (check(TokenKind::LParen))
        {
            return parseTupleBinding();
        }
        const ast::BindingName Name = parseBindingName();
        return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, Name, {}, Name.Span});
    }

    ast::BindingTarget* ParserImpl::parseTupleBinding()
    {
        RecursionScope Guard(*this, "tuple binding");
        if (!Guard)
        {
            return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Tuple, {}, {}, currentSpan()});
        }
        const SourceRange OpenSpan = advance().Span;
        if (match(TokenKind::RParen))
        {
            return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Tuple, {}, {}, spanFrom(OpenSpan.getBegin())});
        }
        auto ParseItem = [&]() -> ast::TupleBindingItem
        {
            const SourceLocation ItemStart = peek().Span.getBegin();
            ast::TupleBindingItem Item;
            if (check(TokenKind::Ellipsis))
            {
                const SourceRange EllipsisSpan = advance().Span;
                Item = ast::TupleBindingItem{true, false, {}, nullptr, EllipsisSpan};
            }
            else if (check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Ellipsis))
            {
                const Token NameToken = advance();
                advance();
                Item = ast::TupleBindingItem{true, true, ast::DeclName::makeIdentifier(internToken(NameToken), NameToken.Span), nullptr, spanFrom(ItemStart)};
            }
            else if (isAtSpliceStart())
            {
                ast::SpliceExpr* Splice = parseSpliceExpr();
                const ast::DeclName Name = ast::DeclName::makeSplice(Splice, Splice->getSourceRange());
                if (match(TokenKind::Ellipsis))
                {
                    Item = ast::TupleBindingItem{true, true, Name, nullptr, spanFrom(ItemStart)};
                }
                else
                {
                    auto* Target = Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, ast::BindingName::fromDeclName(Name), {}, Name.Span});
                    Item = ast::TupleBindingItem{false, false, {}, Target, Name.Span};
                }
            }
            else
            {
                ast::BindingTarget* SubTarget = parseBindingTarget();
                Item = ast::TupleBindingItem{false, false, {}, SubTarget, SubTarget->Span};
            }
            if (check(TokenKind::Colon))
            {
                const SourceLocation ColonStart = peek().Span.getBegin();
                advance();
                (void)parseType();
                reportInvalidSyntax(spanFrom(ColonStart), "tuple binding", "tuple binding items do not allow inline type annotations; annotate the outer tuple binding instead");
            }
            return Item;
        };
        std::vector<ast::TupleBindingItem> Items;
        const ast::TupleBindingItem First = ParseItem();
        Items.push_back(First);
        if (First.IsRest)
        {
            while (match(TokenKind::Comma))
            {
                if (check(TokenKind::RParen))
                {
                    break;
                }
                const std::size_t Before = Cursor.progressStamp();
                Items.push_back(ParseItem());
                if (Cursor.progressStamp() == Before)
                {
                    advance();
                }
            }
        }
        else
        {
            if (!match(TokenKind::Comma))
            {
                reportInvalidSyntax(spanFrom(OpenSpan.getBegin()), "tuple binding", "single-element tuple binding requires a trailing comma");
            }
            else if (!check(TokenKind::RParen))
            {
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Items.push_back(ParseItem());
                    if (!match(TokenKind::Comma))
                    {
                        break;
                    }
                    if (check(TokenKind::RParen))
                    {
                        break;
                    }
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
            }
        }
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Tuple, {}, Ast.copySpan(Items), spanFrom(OpenSpan.getBegin())});
    }
} // namespace ink::frontend::parser::detail
