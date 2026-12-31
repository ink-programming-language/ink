#include "ast_codec_internal.h"

namespace ink::inkmeta::wire
{
    namespace ast_detail
    {
        MetaError makeAstError(const AstDecodeCallbacks& Cb, std::string Message)
        {
            MetaError Error;
            Error.Kind = MetaErrorKind::InvalidRecordPayload;
            Error.ArtifactPath = std::string(Cb.ArtifactPath);
            Error.Message = std::move(Message);
            Error.Section = Cb.Section;
            Error.RecordIndex = Cb.RecordIndex;
            return Error;
        }

        std::string_view numericBaseName(core::NumericBase Base) noexcept
        {
            switch (Base)
            {
            case core::NumericBase::Binary:
                return "Binary";
            case core::NumericBase::Octal:
                return "Octal";
            case core::NumericBase::Decimal:
                return "Decimal";
            case core::NumericBase::Hexadecimal:
                return "Hexadecimal";
            }
            return "Decimal";
        }

        std::optional<core::NumericBase> parseNumericBase(std::string_view Name) noexcept
        {
            if (Name == "Binary")
            {
                return core::NumericBase::Binary;
            }
            if (Name == "Octal")
            {
                return core::NumericBase::Octal;
            }
            if (Name == "Decimal")
            {
                return core::NumericBase::Decimal;
            }
            if (Name == "Hexadecimal")
            {
                return core::NumericBase::Hexadecimal;
            }
            return std::nullopt;
        }

        std::string_view stringModeName(frontend::tokenizer::StringMode Mode) noexcept
        {
            switch (Mode)
            {
            case frontend::tokenizer::StringMode::EscapedSingleLine:
                return "EscapedSingleLine";
            case frontend::tokenizer::StringMode::RawSingleLine:
                return "RawSingleLine";
            case frontend::tokenizer::StringMode::EscapedMultiline:
                return "EscapedMultiline";
            case frontend::tokenizer::StringMode::RawMultiline:
                return "RawMultiline";
            }
            return "EscapedSingleLine";
        }

        std::optional<frontend::tokenizer::StringMode> parseStringMode(std::string_view Name) noexcept
        {
            if (Name == "EscapedSingleLine")
            {
                return frontend::tokenizer::StringMode::EscapedSingleLine;
            }
            if (Name == "RawSingleLine")
            {
                return frontend::tokenizer::StringMode::RawSingleLine;
            }
            if (Name == "EscapedMultiline")
            {
                return frontend::tokenizer::StringMode::EscapedMultiline;
            }
            if (Name == "RawMultiline")
            {
                return frontend::tokenizer::StringMode::RawMultiline;
            }
            return std::nullopt;
        }

        std::string_view tokenKindWireName(frontend::tokenizer::TokenKind Kind) noexcept
        {
            return frontend::tokenizer::tokenKindName(Kind);
        }

        std::optional<frontend::tokenizer::TokenKind> parseTokenKindWire(std::string_view Name) noexcept
        {
#define INK_TOKEN(Kind, DisplayName)                 \
    if (Name == #Kind)                               \
    {                                                \
        return frontend::tokenizer::TokenKind::Kind; \
    }
#define INK_KEYWORD(Kind, DisplayName, Spelling)     \
    if (Name == #Kind)                               \
    {                                                \
        return frontend::tokenizer::TokenKind::Kind; \
    }
#define INK_SYMBOL(Kind, DisplayName, Spelling)      \
    if (Name == #Kind)                               \
    {                                                \
        return frontend::tokenizer::TokenKind::Kind; \
    }
#define INK_DIRECTIVE(Kind, DisplayName, Spelling)   \
    if (Name == #Kind)                               \
    {                                                \
        return frontend::tokenizer::TokenKind::Kind; \
    }
#include "ink/frontend/tokenizer/token.def"
#undef INK_DIRECTIVE
#undef INK_SYMBOL
#undef INK_KEYWORD
#undef INK_TOKEN
            return std::nullopt;
        }

        std::string_view unaryOpWireName(frontend::ast::UnaryOpKind Op) noexcept
        {
            switch (Op)
            {
#define INK_AST_UNARY_OP(Name, Tok)        \
    case frontend::ast::UnaryOpKind::Name: \
        return #Name;
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_UNARY_OP
            case frontend::ast::UnaryOpKind::ConstPointer:
                return "ConstPointer";
            case frontend::ast::UnaryOpKind::ConstReference:
                return "ConstReference";
            }
            return "Plus";
        }

        std::optional<frontend::ast::UnaryOpKind> parseUnaryOpWire(std::string_view Name) noexcept
        {
#define INK_AST_UNARY_OP(Kind, Tok)              \
    if (Name == #Kind)                           \
    {                                            \
        return frontend::ast::UnaryOpKind::Kind; \
    }
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_UNARY_OP
            if (Name == "ConstPointer")
            {
                return frontend::ast::UnaryOpKind::ConstPointer;
            }
            if (Name == "ConstReference")
            {
                return frontend::ast::UnaryOpKind::ConstReference;
            }
            return std::nullopt;
        }

        std::string_view binaryOpWireName(frontend::ast::BinaryOpKind Op) noexcept
        {
            switch (Op)
            {
#define INK_AST_BINARY_OP(Name, Tok, Level) \
    case frontend::ast::BinaryOpKind::Name: \
        return #Name;
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_BINARY_OP
            }
            return "Add";
        }

        std::optional<frontend::ast::BinaryOpKind> parseBinaryOpWire(std::string_view Name) noexcept
        {
#define INK_AST_BINARY_OP(Kind, Tok, Level)       \
    if (Name == #Kind)                            \
    {                                             \
        return frontend::ast::BinaryOpKind::Kind; \
    }
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_BINARY_OP
            return std::nullopt;
        }

        std::string_view assignOpWireName(frontend::ast::AssignOpKind Op) noexcept
        {
            switch (Op)
            {
#define INK_AST_ASSIGN_OP(Name)             \
    case frontend::ast::AssignOpKind::Name: \
        return #Name;
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_ASSIGN_OP
            }
            return "Assign";
        }

        std::optional<frontend::ast::AssignOpKind> parseAssignOpWire(std::string_view Name) noexcept
        {
#define INK_AST_ASSIGN_OP(Kind)                   \
    if (Name == #Kind)                            \
    {                                             \
        return frontend::ast::AssignOpKind::Kind; \
    }
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_ASSIGN_OP
            return std::nullopt;
        }

        std::string_view memberAccessWireName(frontend::ast::MemberAccessKind Kind) noexcept
        {
            switch (Kind)
            {
            case frontend::ast::MemberAccessKind::Dot:
                return "Dot";
            case frontend::ast::MemberAccessKind::Arrow:
                return "Arrow";
            case frontend::ast::MemberAccessKind::QuestionDot:
                return "QuestionDot";
            }
            return "Dot";
        }

        std::optional<frontend::ast::MemberAccessKind> parseMemberAccessWire(std::string_view Name) noexcept
        {
            if (Name == "Dot")
            {
                return frontend::ast::MemberAccessKind::Dot;
            }
            if (Name == "Arrow")
            {
                return frontend::ast::MemberAccessKind::Arrow;
            }
            if (Name == "QuestionDot")
            {
                return frontend::ast::MemberAccessKind::QuestionDot;
            }
            return std::nullopt;
        }

        std::string_view declSlotWireName(frontend::ast::DeclSlotKind Kind) noexcept
        {
            switch (Kind)
            {
            case frontend::ast::DeclSlotKind::TopLevel:
                return "TopLevel";
            case frontend::ast::DeclSlotKind::TypeMember:
                return "TypeMember";
            case frontend::ast::DeclSlotKind::InterfaceMember:
                return "InterfaceMember";
            case frontend::ast::DeclSlotKind::Local:
                return "Local";
            }
            return "TopLevel";
        }

        std::optional<frontend::ast::DeclSlotKind> parseDeclSlotWire(std::string_view Name) noexcept
        {
            if (Name == "TopLevel")
            {
                return frontend::ast::DeclSlotKind::TopLevel;
            }
            if (Name == "TypeMember")
            {
                return frontend::ast::DeclSlotKind::TypeMember;
            }
            if (Name == "InterfaceMember")
            {
                return frontend::ast::DeclSlotKind::InterfaceMember;
            }
            if (Name == "Local")
            {
                return frontend::ast::DeclSlotKind::Local;
            }
            return std::nullopt;
        }

        std::string_view mutabilityWireName(frontend::ast::MutabilityKind Kind) noexcept
        {
            return Kind == frontend::ast::MutabilityKind::Const ? "Const" : "Var";
        }

        std::optional<frontend::ast::MutabilityKind> parseMutabilityWire(std::string_view Name) noexcept
        {
            if (Name == "Var")
            {
                return frontend::ast::MutabilityKind::Var;
            }
            if (Name == "Const")
            {
                return frontend::ast::MutabilityKind::Const;
            }
            return std::nullopt;
        }

        std::string_view refModifierWireName(frontend::ast::RefModifierKind Kind) noexcept
        {
            switch (Kind)
            {
            case frontend::ast::RefModifierKind::None:
                return "None";
            case frontend::ast::RefModifierKind::Ref:
                return "Ref";
            case frontend::ast::RefModifierKind::ConstRef:
                return "ConstRef";
            }
            return "None";
        }

        std::optional<frontend::ast::RefModifierKind> parseRefModifierWire(std::string_view Name) noexcept
        {
            if (Name == "None")
            {
                return frontend::ast::RefModifierKind::None;
            }
            if (Name == "Ref")
            {
                return frontend::ast::RefModifierKind::Ref;
            }
            if (Name == "ConstRef")
            {
                return frontend::ast::RefModifierKind::ConstRef;
            }
            return std::nullopt;
        }

        std::string_view forInModeWireName(frontend::ast::ForInBindingMode Mode) noexcept
        {
            switch (Mode)
            {
            case frontend::ast::ForInBindingMode::Default:
                return "Default";
            case frontend::ast::ForInBindingMode::Var:
                return "Var";
            case frontend::ast::ForInBindingMode::Const:
                return "Const";
            case frontend::ast::ForInBindingMode::Ref:
                return "Ref";
            case frontend::ast::ForInBindingMode::ConstRef:
                return "ConstRef";
            }
            return "Default";
        }

        std::optional<frontend::ast::ForInBindingMode> parseForInModeWire(std::string_view Name) noexcept
        {
            if (Name == "Default")
            {
                return frontend::ast::ForInBindingMode::Default;
            }
            if (Name == "Var")
            {
                return frontend::ast::ForInBindingMode::Var;
            }
            if (Name == "Const")
            {
                return frontend::ast::ForInBindingMode::Const;
            }
            if (Name == "Ref")
            {
                return frontend::ast::ForInBindingMode::Ref;
            }
            if (Name == "ConstRef")
            {
                return frontend::ast::ForInBindingMode::ConstRef;
            }
            return std::nullopt;
        }

        std::string_view compositeTypeWireName(frontend::ast::CompositeTypeKind Kind) noexcept
        {
            switch (Kind)
            {
            case frontend::ast::CompositeTypeKind::Struct:
                return "Struct";
            case frontend::ast::CompositeTypeKind::Class:
                return "Class";
            case frontend::ast::CompositeTypeKind::Union:
                return "Union";
            case frontend::ast::CompositeTypeKind::Enum:
                return "Enum";
            }
            return "Struct";
        }

        std::optional<frontend::ast::CompositeTypeKind> parseCompositeTypeWire(std::string_view Name) noexcept
        {
            if (Name == "Struct")
            {
                return frontend::ast::CompositeTypeKind::Struct;
            }
            if (Name == "Class")
            {
                return frontend::ast::CompositeTypeKind::Class;
            }
            if (Name == "Union")
            {
                return frontend::ast::CompositeTypeKind::Union;
            }
            if (Name == "Enum")
            {
                return frontend::ast::CompositeTypeKind::Enum;
            }
            return std::nullopt;
        }

        std::string_view quoteDelimWireName(frontend::ast::QuoteDelimiterKind Kind) noexcept
        {
            switch (Kind)
            {
            case frontend::ast::QuoteDelimiterKind::Brace:
                return "Brace";
            case frontend::ast::QuoteDelimiterKind::Paren:
                return "Paren";
            case frontend::ast::QuoteDelimiterKind::Bracket:
                return "Bracket";
            }
            return "Brace";
        }

        std::optional<frontend::ast::QuoteDelimiterKind> parseQuoteDelimWire(std::string_view Name) noexcept
        {
            if (Name == "Brace")
            {
                return frontend::ast::QuoteDelimiterKind::Brace;
            }
            if (Name == "Paren")
            {
                return frontend::ast::QuoteDelimiterKind::Paren;
            }
            if (Name == "Bracket")
            {
                return frontend::ast::QuoteDelimiterKind::Bracket;
            }
            return std::nullopt;
        }

        WireAtom makeTokenOriginAtom(const frontend::ast::TokenOrigin& Orig, core::SourceId DefaultSource, const AstEncodeCallbacks& Cb)
        {
            if (!Orig.Span.isValid() && !Orig.hasOrdinal() && !Orig.Source.valid())
            {
                return WireAtom::makeNull();
            }
            const core::SourceId Src = Orig.Source.valid() ? Orig.Source : DefaultSource;
            const LocalRef Ref = Cb.InternTokenOrigin(Src, Orig.Span, Orig.PrePruneOrdinal);
            return Ref.isValid() ? WireAtom::makeTokenOrigin(Ref) : WireAtom::makeNull();
        }

        WireAtom makeSpanOriginAtom(core::SourceId Source, core::SourceRange Span, std::uint32_t Ordinal, const AstEncodeCallbacks& Cb)
        {
            if (!Span.isValid() && Ordinal == frontend::tokenizer::Token::InvalidPrePruneOrdinal)
            {
                return WireAtom::makeNull();
            }
            const LocalRef Ref = Cb.InternTokenOrigin(Source, Span, Ordinal);
            return Ref.isValid() ? WireAtom::makeTokenOrigin(Ref) : WireAtom::makeNull();
        }

        WireAtom makeNameAtom(core::Name Name, const AstEncodeCallbacks& Cb)
        {
            if (Name == core::NAME_None)
            {
                return WireAtom::makeNull();
            }
            return WireAtom::makeName(Cb.InternString(core::NamePool::instance().text(Name)));
        }

        WireAtom makeBlobFromString(std::string_view Text, const AstEncodeCallbacks& Cb)
        {
            return WireAtom::makeBlob(Cb.InternBlob(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size())));
        }

        WireAtom makeSubstitutionAtom(const frontend::ast::QuoteSubstitution& Sub, const AstEncodeCallbacks& Cb)
        {
            if (!Sub.isBound() || !Cb.ResolveSubstitution)
            {
                return WireAtom::makeNull();
            }
            if (const auto Resolved = Cb.ResolveSubstitution(Sub))
            {
                return WireAtom::makeSubstitution(Resolved->OriginBuildUuid, Resolved->Ref);
            }
            return WireAtom::makeNull();
        }

        // Forward declarations for mutually recursive AST structural encoders.
        std::expected<WireAtom, MetaError> encodeDeclNameAtom(const frontend::ast::DeclName& Name, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeBindingNameAtom(const frontend::ast::BindingName& Name, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeArgumentAtom(const frontend::ast::Argument& Arg, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeAttrItemRecord(const frontend::ast::AttrItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeAttributesSeq(std::span<const frontend::ast::Attribute> Attrs, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeDecoratorsSeq(std::span<const frontend::ast::Decorator> Decos, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeParamListRecord(const frontend::ast::ParamList& List, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeModifiersAtom(const frontend::ast::DeclModifiers* Mods, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeBindingTargetAtom(const frontend::ast::BindingTarget* Target, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeStmtInitAtom(const frontend::ast::StmtInit& Init, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeInitExprHeaderAtom(const frontend::ast::InitExprHeader& Header, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeForHeaderAtom(const frontend::ast::ForHeader& Header, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeBaseItemRecord(const frontend::ast::BaseItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
        std::expected<WireAtom, MetaError> encodeQuoteTokenAtom(const frontend::ast::QuoteToken& Tok, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);

        std::expected<WireAtom, MetaError> encodeDeclNameAtom(const frontend::ast::DeclName& Name, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireField> F;
            F.push_back({"Span", makeSpanOriginAtom(Source, Name.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            if (Name.isDynamicIdent())
            {
                auto DynOrd = encodeAstExpr(Name.dynamicIdent(), Source, Table, Cb);
                if (!DynOrd)
                {
                    return std::unexpected(std::move(DynOrd.error()));
                }
                F.push_back({"DynamicIdent", WireAtom::makeNodeOrdinal(*DynOrd)});
                F.push_back({"Identifier", WireAtom::makeNull()});
            }
            else
            {
                F.push_back({"DynamicIdent", WireAtom::makeNull()});
                F.push_back({"Identifier", makeNameAtom(Name.identifier(), Cb)});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeBindingNameAtom(const frontend::ast::BindingName& Name, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireField> F;
            F.push_back({"Span", makeSpanOriginAtom(Source, Name.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            if (Name.isDiscard())
            {
                F.push_back({"Kind", WireAtom::makeEnum("Discard")});
                F.push_back({"DynamicIdent", WireAtom::makeNull()});
                F.push_back({"Identifier", WireAtom::makeNull()});
            }
            else if (Name.isDynamicIdent())
            {
                auto DynOrd = encodeAstExpr(Name.dynamicIdent(), Source, Table, Cb);
                if (!DynOrd)
                {
                    return std::unexpected(std::move(DynOrd.error()));
                }
                F.push_back({"Kind", WireAtom::makeEnum("DynamicIdent")});
                F.push_back({"DynamicIdent", WireAtom::makeNodeOrdinal(*DynOrd)});
                F.push_back({"Identifier", WireAtom::makeNull()});
            }
            else
            {
                F.push_back({"Kind", WireAtom::makeEnum("Identifier")});
                F.push_back({"DynamicIdent", WireAtom::makeNull()});
                F.push_back({"Identifier", makeNameAtom(Name.identifier(), Cb)});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeArgumentAtom(const frontend::ast::Argument& Arg, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            auto ValOrd = encodeAstExpr(Arg.Value, Source, Table, Cb);
            if (!ValOrd)
            {
                return std::unexpected(std::move(ValOrd.error()));
            }
            std::vector<WireField> F;
            F.push_back({"EllipsisTokenOrdinal", Arg.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(Arg.EllipsisTokenOrdinal) : WireAtom::makeNull()});
            F.push_back({"IsPackExpansion", WireAtom::makeBool(Arg.IsPackExpansion)});
            if (Arg.Label)
            {
                auto LabelAtom = encodeDeclNameAtom(*Arg.Label, Source, Table, Cb);
                if (!LabelAtom)
                {
                    return std::unexpected(std::move(LabelAtom.error()));
                }
                F.push_back({"Label", std::move(*LabelAtom)});
            }
            else
            {
                F.push_back({"Label", WireAtom::makeNull()});
            }
            F.push_back({"Span", makeSpanOriginAtom(Source, Arg.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            F.push_back({"Value", WireAtom::makeNodeOrdinal(*ValOrd)});
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeMetaPathAtom(const frontend::ast::MetaPath& Path, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireAtom> Segs;
            for (const auto& Seg : Path.Segments)
            {
                auto A = encodeDeclNameAtom(Seg, Source, Table, Cb);
                if (!A)
                {
                    return std::unexpected(std::move(A.error()));
                }
                Segs.push_back(std::move(*A));
            }
            std::vector<WireField> F;
            if (Path.GenericArgs)
            {
                std::vector<WireAtom> GArgs;
                for (const auto& G : *Path.GenericArgs)
                {
                    auto A = encodeArgumentAtom(G, Source, Table, Cb);
                    if (!A)
                    {
                        return std::unexpected(std::move(A.error()));
                    }
                    GArgs.push_back(std::move(*A));
                }
                F.push_back({"GenericArgs", WireAtom::makeSequence(std::move(GArgs))});
            }
            else
            {
                F.push_back({"GenericArgs", WireAtom::makeNull()});
            }
            F.push_back({"Segments", WireAtom::makeSequence(std::move(Segs))});
            F.push_back({"Span", makeSpanOriginAtom(Source, Path.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeAttrItemRecord(const frontend::ast::AttrItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            auto PathAtom = encodeMetaPathAtom(Item.Path, Source, Table, Cb);
            if (!PathAtom)
            {
                return std::unexpected(std::move(PathAtom.error()));
            }
            std::vector<WireField> F;
            if (Item.Args)
            {
                std::vector<WireAtom> Args;
                for (const auto& A : *Item.Args)
                {
                    auto Enc = encodeArgumentAtom(A, Source, Table, Cb);
                    if (!Enc)
                    {
                        return std::unexpected(std::move(Enc.error()));
                    }
                    Args.push_back(std::move(*Enc));
                }
                F.push_back({"Args", WireAtom::makeSequence(std::move(Args))});
                F.push_back({"HasArgs", WireAtom::makeBool(true)});
            }
            else
            {
                F.push_back({"Args", WireAtom::makeSequence({})});
                F.push_back({"HasArgs", WireAtom::makeBool(false)});
            }
            F.push_back({"Path", std::move(*PathAtom)});
            F.push_back({"Span", makeSpanOriginAtom(Source, Item.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeAttributesSeq(std::span<const frontend::ast::Attribute> Attrs, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireAtom> Out;
            for (const auto& Attr : Attrs)
            {
                std::vector<WireAtom> Items;
                for (const auto& Item : Attr.Items)
                {
                    auto Rec = encodeAttrItemRecord(Item, Source, Table, Cb);
                    if (!Rec)
                    {
                        return std::unexpected(std::move(Rec.error()));
                    }
                    Items.push_back(std::move(*Rec));
                }
                std::vector<WireField> F;
                F.push_back({"Items", WireAtom::makeSequence(std::move(Items))});
                F.push_back({"Span", makeSpanOriginAtom(Source, Attr.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                Out.push_back(WireAtom::makeRecord(std::move(F)));
            }
            return WireAtom::makeSequence(std::move(Out));
        }

        std::expected<WireAtom, MetaError> encodeDecoratorsSeq(std::span<const frontend::ast::Decorator> Decos, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireAtom> Out;
            for (const auto& Deco : Decos)
            {
                auto PathAtom = encodeMetaPathAtom(Deco.Path, Source, Table, Cb);
                if (!PathAtom)
                {
                    return std::unexpected(std::move(PathAtom.error()));
                }
                std::vector<WireField> F;
                if (Deco.Args)
                {
                    std::vector<WireAtom> Args;
                    for (const auto& A : *Deco.Args)
                    {
                        auto Enc = encodeArgumentAtom(A, Source, Table, Cb);
                        if (!Enc)
                        {
                            return std::unexpected(std::move(Enc.error()));
                        }
                        Args.push_back(std::move(*Enc));
                    }
                    F.push_back({"Args", WireAtom::makeSequence(std::move(Args))});
                }
                else
                {
                    F.push_back({"Args", WireAtom::makeNull()});
                }
                F.push_back({"AtTokenOrdinal", Deco.AtTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(Deco.AtTokenOrdinal) : WireAtom::makeNull()});
                F.push_back({"Path", std::move(*PathAtom)});
                F.push_back({"Span", makeSpanOriginAtom(Source, Deco.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                Out.push_back(WireAtom::makeRecord(std::move(F)));
            }
            return WireAtom::makeSequence(std::move(Out));
        }

        std::expected<WireAtom, MetaError> encodeSpliceItemAtom(const frontend::ast::SpliceItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            auto SpOrd = encodeAstExpr(Item.Splice, Source, Table, Cb);
            if (!SpOrd)
            {
                return std::unexpected(std::move(SpOrd.error()));
            }
            std::vector<WireField> F;
            F.push_back({"EllipsisTokenOrdinal", Item.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(Item.EllipsisTokenOrdinal) : WireAtom::makeNull()});
            F.push_back({"IsPackExpansion", WireAtom::makeBool(Item.IsPackExpansion)});
            F.push_back({"Splice", WireAtom::makeNodeOrdinal(*SpOrd)});
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeParamListRecord(const frontend::ast::ParamList& List, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireAtom> Params;
            for (const auto& P : List.Params)
            {
                std::vector<WireField> PF;
                PF.push_back({"IntroducerOrigin", makeTokenOriginAtom(P.Introducer, Source, Cb)});
                PF.push_back({"Span", makeSpanOriginAtom(Source, P.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                if (const auto* Sp = P.splice())
                {
                    auto SpAtom = encodeSpliceItemAtom(*Sp, Source, Table, Cb);
                    if (!SpAtom)
                    {
                        return std::unexpected(std::move(SpAtom.error()));
                    }
                    PF.push_back({"IsSplice", WireAtom::makeBool(true)});
                    PF.push_back({"Splice", std::move(*SpAtom)});
                }
                else
                {
                    const auto& N = *P.normal();
                    auto NameAtom = encodeBindingNameAtom(N.Name, Source, Table, Cb);
                    if (!NameAtom)
                    {
                        return std::unexpected(std::move(NameAtom.error()));
                    }
                    PF.push_back({"IsSplice", WireAtom::makeBool(false)});
                    PF.push_back({"EllipsisTokenOrdinal", N.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(N.EllipsisTokenOrdinal) : WireAtom::makeNull()});
                    PF.push_back({"IsForward", WireAtom::makeBool(N.IsForward)});
                    PF.push_back({"IsPack", WireAtom::makeBool(N.IsPack)});
                    PF.push_back({"Name", std::move(*NameAtom)});
                    if (N.Type != nullptr)
                    {
                        auto Ord = encodeAstType(N.Type, Source, Table, Cb);
                        if (!Ord)
                        {
                            return std::unexpected(std::move(Ord.error()));
                        }
                        PF.push_back({"Type", WireAtom::makeNodeOrdinal(*Ord)});
                    }
                    else
                    {
                        PF.push_back({"Type", WireAtom::makeNull()});
                    }
                    if (N.DefaultValue != nullptr)
                    {
                        auto Ord = encodeAstExpr(N.DefaultValue, Source, Table, Cb);
                        if (!Ord)
                        {
                            return std::unexpected(std::move(Ord.error()));
                        }
                        PF.push_back({"DefaultValue", WireAtom::makeNodeOrdinal(*Ord)});
                    }
                    else
                    {
                        PF.push_back({"DefaultValue", WireAtom::makeNull()});
                    }
                }
                Params.push_back(WireAtom::makeRecord(std::move(PF)));
            }
            std::vector<WireField> F;
            F.push_back({"HasCVariadic", WireAtom::makeBool(List.HasCVariadic)});
            F.push_back({"Params", WireAtom::makeSequence(std::move(Params))});
            F.push_back({"Span", makeSpanOriginAtom(Source, List.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            F.push_back({"VariadicSpan", makeSpanOriginAtom(Source, List.VariadicSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeModifiersAtom(const frontend::ast::DeclModifiers* Mods, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            if (Mods == nullptr)
            {
                return WireAtom::makeNull();
            }
            auto Attrs = encodeAttributesSeq(Mods->Attributes, Source, Table, Cb);
            auto Decos = encodeDecoratorsSeq(Mods->Decorators, Source, Table, Cb);
            if (!Attrs || !Decos)
            {
                return std::unexpected(!Attrs ? std::move(Attrs.error()) : std::move(Decos.error()));
            }
            std::vector<WireField> F;
            F.push_back({"AsyncSpan", Mods->IsAsync ? makeSpanOriginAtom(Source, Mods->AsyncSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb) : WireAtom::makeNull()});
            F.push_back({"Attributes", std::move(*Attrs)});
            F.push_back({"Decorators", std::move(*Decos)});
            F.push_back({"GeneratorSpan", Mods->IsGenerator ? makeSpanOriginAtom(Source, Mods->GeneratorSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb) : WireAtom::makeNull()});
            F.push_back({"IsAsync", WireAtom::makeBool(Mods->IsAsync)});
            F.push_back({"IsComptime", WireAtom::makeBool(Mods->IsComptime)});
            F.push_back({"IsGenerator", WireAtom::makeBool(Mods->IsGenerator)});
            F.push_back({"IsStatic", WireAtom::makeBool(Mods->IsStatic)});
            F.push_back({"Visibility", WireAtom::makeEnum(std::string(visibilityWireName(Mods->Visibility)))});
            if (Mods->Template != nullptr)
            {
                std::vector<WireAtom> TParams;
                for (const auto& TP : Mods->Template->Params)
                {
                    std::vector<WireField> TPF;
                    TPF.push_back({"IntroducerOrigin", makeTokenOriginAtom(TP.Introducer, Source, Cb)});
                    TPF.push_back({"Span", makeSpanOriginAtom(Source, TP.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    if (const auto* Sp = TP.splice())
                    {
                        auto SpA = encodeSpliceItemAtom(*Sp, Source, Table, Cb);
                        if (!SpA)
                        {
                            return std::unexpected(std::move(SpA.error()));
                        }
                        TPF.push_back({"IsSplice", WireAtom::makeBool(true)});
                        TPF.push_back({"Splice", std::move(*SpA)});
                    }
                    else
                    {
                        const auto& N = *TP.normal();
                        auto NA = encodeDeclNameAtom(N.Name, Source, Table, Cb);
                        if (!NA)
                        {
                            return std::unexpected(std::move(NA.error()));
                        }
                        TPF.push_back({"IsSplice", WireAtom::makeBool(false)});
                        TPF.push_back({"EllipsisTokenOrdinal", N.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(N.EllipsisTokenOrdinal) : WireAtom::makeNull()});
                        TPF.push_back({"IsPack", WireAtom::makeBool(N.IsPack)});
                        TPF.push_back({"Name", std::move(*NA)});
                        if (N.Type != nullptr)
                        {
                            auto Ord = encodeAstType(N.Type, Source, Table, Cb);
                            if (!Ord)
                            {
                                return std::unexpected(std::move(Ord.error()));
                            }
                            TPF.push_back({"Type", WireAtom::makeNodeOrdinal(*Ord)});
                        }
                        else
                        {
                            TPF.push_back({"Type", WireAtom::makeNull()});
                        }
                        if (N.DefaultValue != nullptr)
                        {
                            auto Ord = encodeAstExpr(N.DefaultValue, Source, Table, Cb);
                            if (!Ord)
                            {
                                return std::unexpected(std::move(Ord.error()));
                            }
                            TPF.push_back({"DefaultValue", WireAtom::makeNodeOrdinal(*Ord)});
                        }
                        else
                        {
                            TPF.push_back({"DefaultValue", WireAtom::makeNull()});
                        }
                    }
                    TParams.push_back(WireAtom::makeRecord(std::move(TPF)));
                }
                std::vector<WireField> TF;
                TF.push_back({"Params", WireAtom::makeSequence(std::move(TParams))});
                TF.push_back({"Span", makeSpanOriginAtom(Source, Mods->Template->Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                if (Mods->Template->Where != nullptr)
                {
                    std::vector<WireAtom> WItems;
                    for (const auto& W : Mods->Template->Where->Items)
                    {
                        auto PredOrd = encodeAstExpr(W.Predicate, Source, Table, Cb);
                        if (!PredOrd)
                        {
                            return std::unexpected(std::move(PredOrd.error()));
                        }
                        std::vector<WireField> WF;
                        WF.push_back({"PackExpansionOrigin", W.PackExpansion ? makeTokenOriginAtom(*W.PackExpansion, Source, Cb) : WireAtom::makeNull()});
                        WF.push_back({"Predicate", WireAtom::makeNodeOrdinal(*PredOrd)});
                        WF.push_back({"Span", makeSpanOriginAtom(Source, W.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                        WItems.push_back(WireAtom::makeRecord(std::move(WF)));
                    }
                    std::vector<WireField> WCF;
                    WCF.push_back({"Items", WireAtom::makeSequence(std::move(WItems))});
                    WCF.push_back({"Span", makeSpanOriginAtom(Source, Mods->Template->Where->Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    TF.push_back({"Where", WireAtom::makeRecord(std::move(WCF))});
                }
                else
                {
                    TF.push_back({"Where", WireAtom::makeNull()});
                }
                F.push_back({"Template", WireAtom::makeRecord(std::move(TF))});
            }
            else
            {
                F.push_back({"Template", WireAtom::makeNull()});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeBindingTargetAtom(const frontend::ast::BindingTarget* Target, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            if (Target == nullptr)
            {
                return WireAtom::makeNull();
            }
            std::vector<WireField> F;
            F.push_back({"IntroducerOrigin", makeTokenOriginAtom(Target->Introducer, Source, Cb)});
            F.push_back({"Span", makeSpanOriginAtom(Source, Target->Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            if (Target->isTuple())
            {
                std::vector<WireAtom> Elems;
                for (const auto& Item : Target->elements())
                {
                    std::vector<WireField> IF;
                    IF.push_back({"Span", makeSpanOriginAtom(Source, Item.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    if (const auto* Rest = Item.rest())
                    {
                        IF.push_back({"IsRest", WireAtom::makeBool(true)});
                        IF.push_back({"IntroducerOrigin", makeTokenOriginAtom(Rest->Introducer, Source, Cb)});
                        if (Rest->Name)
                        {
                            auto NA = encodeDeclNameAtom(*Rest->Name, Source, Table, Cb);
                            if (!NA)
                            {
                                return std::unexpected(std::move(NA.error()));
                            }
                            IF.push_back({"Name", std::move(*NA)});
                        }
                        else
                        {
                            IF.push_back({"Name", WireAtom::makeNull()});
                        }
                    }
                    else
                    {
                        auto Sub = encodeBindingTargetAtom(Item.subTarget(), Source, Table, Cb);
                        if (!Sub)
                        {
                            return std::unexpected(std::move(Sub.error()));
                        }
                        IF.push_back({"IsRest", WireAtom::makeBool(false)});
                        IF.push_back({"SubTarget", std::move(*Sub)});
                    }
                    Elems.push_back(WireAtom::makeRecord(std::move(IF)));
                }
                F.push_back({"IsTuple", WireAtom::makeBool(true)});
                F.push_back({"Elements", WireAtom::makeSequence(std::move(Elems))});
            }
            else
            {
                auto NA = encodeBindingNameAtom(*Target->name(), Source, Table, Cb);
                if (!NA)
                {
                    return std::unexpected(std::move(NA.error()));
                }
                F.push_back({"IsTuple", WireAtom::makeBool(false)});
                F.push_back({"Name", std::move(*NA)});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeStmtInitAtom(const frontend::ast::StmtInit& Init, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            if (Init.empty())
            {
                return WireAtom::makeNull();
            }
            std::vector<WireField> F;
            if (const auto* D = Init.decl())
            {
                auto Ord = encodeAstDecl(D, Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Decl", WireAtom::makeNodeOrdinal(*Ord)});
                F.push_back({"Kind", WireAtom::makeEnum("Decl")});
            }
            else
            {
                std::vector<WireAtom> Stmts;
                for (const auto* S : Init.stmts())
                {
                    auto Ord = encodeAstStmt(S, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    Stmts.push_back(WireAtom::makeNodeOrdinal(*Ord));
                }
                F.push_back({"Kind", WireAtom::makeEnum("Stmts")});
                F.push_back({"Stmts", WireAtom::makeSequence(std::move(Stmts))});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeInitExprHeaderAtom(const frontend::ast::InitExprHeader& Header, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            auto InitA = encodeStmtInitAtom(Header.Init, Source, Table, Cb);
            if (!InitA)
            {
                return std::unexpected(std::move(InitA.error()));
            }
            std::vector<WireField> F;
            if (Header.Condition != nullptr)
            {
                auto CondOrd = encodeAstExpr(Header.Condition, Source, Table, Cb);
                if (!CondOrd)
                {
                    return std::unexpected(std::move(CondOrd.error()));
                }
                F.push_back({"Condition", WireAtom::makeNodeOrdinal(*CondOrd)});
            }
            else
            {
                F.push_back({"Condition", WireAtom::makeNull()});
            }
            F.push_back({"Init", std::move(*InitA)});
            F.push_back({"Span", makeSpanOriginAtom(Source, Header.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeForHeaderAtom(const frontend::ast::ForHeader& Header, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireField> F;
            F.push_back({"Span", makeSpanOriginAtom(Source, Header.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            if (const auto* InH = Header.forIn())
            {
                auto TargetA = encodeBindingTargetAtom(InH->Target, Source, Table, Cb);
                auto IterOrd = encodeAstExpr(InH->Iterable, Source, Table, Cb);
                if (!TargetA || !IterOrd)
                {
                    return std::unexpected(!TargetA ? std::move(TargetA.error()) : std::move(IterOrd.error()));
                }
                F.push_back({"BindingMode", WireAtom::makeEnum(std::string(forInModeWireName(InH->BindingMode)))});
                F.push_back({"IsForIn", WireAtom::makeBool(true)});
                F.push_back({"Iterable", WireAtom::makeNodeOrdinal(*IterOrd)});
                F.push_back({"Target", std::move(*TargetA)});
                if (InH->Type != nullptr)
                {
                    auto TOrd = encodeAstType(InH->Type, Source, Table, Cb);
                    if (!TOrd)
                    {
                        return std::unexpected(std::move(TOrd.error()));
                    }
                    F.push_back({"Type", WireAtom::makeNodeOrdinal(*TOrd)});
                }
                else
                {
                    F.push_back({"Type", WireAtom::makeNull()});
                }
            }
            else
            {
                const auto& Classic = *Header.classic();
                auto InitA = encodeStmtInitAtom(Classic.Init, Source, Table, Cb);
                if (!InitA)
                {
                    return std::unexpected(std::move(InitA.error()));
                }
                F.push_back({"Init", std::move(*InitA)});
                F.push_back({"IsForIn", WireAtom::makeBool(false)});
                if (Classic.Condition != nullptr)
                {
                    auto CondOrd = encodeAstExpr(Classic.Condition, Source, Table, Cb);
                    if (!CondOrd)
                    {
                        return std::unexpected(std::move(CondOrd.error()));
                    }
                    F.push_back({"Condition", WireAtom::makeNodeOrdinal(*CondOrd)});
                }
                else
                {
                    F.push_back({"Condition", WireAtom::makeNull()});
                }
                std::vector<WireAtom> Steps;
                for (const auto* S : Classic.StepStmts)
                {
                    auto SOrd = encodeAstStmt(S, Source, Table, Cb);
                    if (!SOrd)
                    {
                        return std::unexpected(std::move(SOrd.error()));
                    }
                    Steps.push_back(WireAtom::makeNodeOrdinal(*SOrd));
                }
                F.push_back({"StepStmts", WireAtom::makeSequence(std::move(Steps))});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeBaseTypeRecord(const frontend::ast::BaseType& Base, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            auto TOrd = encodeAstType(Base.Type, Source, Table, Cb);
            if (!TOrd)
            {
                return std::unexpected(std::move(TOrd.error()));
            }
            std::vector<WireField> F;
            F.push_back({"EllipsisTokenOrdinal", Base.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(Base.EllipsisTokenOrdinal) : WireAtom::makeNull()});
            F.push_back({"IsPackExpansion", WireAtom::makeBool(Base.IsPackExpansion)});
            F.push_back({"Span", makeSpanOriginAtom(Source, Base.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            F.push_back({"Type", WireAtom::makeNodeOrdinal(*TOrd)});
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeComptimeBaseBranchAtom(const frontend::ast::ComptimeBaseBranch& Branch, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireField> F;
            F.push_back({"Span", makeSpanOriginAtom(Source, Branch.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            if (Branch.isSpliceBlock())
            {
                std::vector<WireAtom> Items;
                for (const auto& I : Branch.items())
                {
                    auto A = encodeBaseItemRecord(I, Source, Table, Cb);
                    if (!A)
                    {
                        return std::unexpected(std::move(A.error()));
                    }
                    Items.push_back(std::move(*A));
                }
                F.push_back({"IsSpliceBlock", WireAtom::makeBool(true)});
                F.push_back({"Items", WireAtom::makeSequence(std::move(Items))});
            }
            else
            {
                auto BA = encodeBaseTypeRecord(*Branch.singleBase(), Source, Table, Cb);
                if (!BA)
                {
                    return std::unexpected(std::move(BA.error()));
                }
                F.push_back({"IsSpliceBlock", WireAtom::makeBool(false)});
                F.push_back({"SingleBase", std::move(*BA)});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeBaseItemRecord(const frontend::ast::BaseItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireField> F;
            F.push_back({"Span", makeSpanOriginAtom(Source, Item.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            if (const auto* Base = Item.base())
            {
                auto BA = encodeBaseTypeRecord(*Base, Source, Table, Cb);
                if (!BA)
                {
                    return std::unexpected(std::move(BA.error()));
                }
                F.push_back({"Base", std::move(*BA)});
                F.push_back({"IsComptimeIf", WireAtom::makeBool(false)});
            }
            else
            {
                const auto* CIf = Item.comptimeIf();
                auto CondOrd = encodeAstExpr(CIf->Condition, Source, Table, Cb);
                auto ThenA = encodeComptimeBaseBranchAtom(CIf->ThenBranch, Source, Table, Cb);
                if (!CondOrd || !ThenA)
                {
                    return std::unexpected(!CondOrd ? std::move(CondOrd.error()) : std::move(ThenA.error()));
                }
                std::vector<WireAtom> Elifs;
                for (const auto& E : CIf->ElifBranches)
                {
                    auto ECond = encodeAstExpr(E.Condition, Source, Table, Cb);
                    auto EBr = encodeComptimeBaseBranchAtom(E.Branch, Source, Table, Cb);
                    if (!ECond || !EBr)
                    {
                        return std::unexpected(!ECond ? std::move(ECond.error()) : std::move(EBr.error()));
                    }
                    std::vector<WireField> EF;
                    EF.push_back({"Branch", std::move(*EBr)});
                    EF.push_back({"Condition", WireAtom::makeNodeOrdinal(*ECond)});
                    EF.push_back({"Span", makeSpanOriginAtom(Source, E.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    Elifs.push_back(WireAtom::makeRecord(std::move(EF)));
                }
                std::vector<WireField> IF;
                IF.push_back({"Condition", WireAtom::makeNodeOrdinal(*CondOrd)});
                IF.push_back({"ElifBranches", WireAtom::makeSequence(std::move(Elifs))});
                if (CIf->ElseBranch)
                {
                    auto ElseA = encodeComptimeBaseBranchAtom(*CIf->ElseBranch, Source, Table, Cb);
                    if (!ElseA)
                    {
                        return std::unexpected(std::move(ElseA.error()));
                    }
                    IF.push_back({"ElseBranch", std::move(*ElseA)});
                }
                else
                {
                    IF.push_back({"ElseBranch", WireAtom::makeNull()});
                }
                IF.push_back({"Span", makeSpanOriginAtom(Source, CIf->Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                IF.push_back({"ThenBranch", std::move(*ThenA)});
                F.push_back({"ComptimeIf", WireAtom::makeRecord(std::move(IF))});
                F.push_back({"IsComptimeIf", WireAtom::makeBool(true)});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeTypeSegmentSuffixSeq(std::span<const frontend::ast::TypeSegmentSuffix> Suffixes, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireAtom> Out;
            for (const auto& S : Suffixes)
            {
                std::vector<WireField> F;
                F.push_back({"Span", makeSpanOriginAtom(Source, S.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                if (const auto* GArgs = S.genericArgs())
                {
                    std::vector<WireAtom> Items;
                    for (const auto& G : *GArgs)
                    {
                        auto A = encodeArgumentAtom(G, Source, Table, Cb);
                        if (!A)
                        {
                            return std::unexpected(std::move(A.error()));
                        }
                        Items.push_back(std::move(*A));
                    }
                    F.push_back({"GenericArgs", WireAtom::makeSequence(std::move(Items))});
                    F.push_back({"IsGenericArgs", WireAtom::makeBool(true)});
                }
                else
                {
                    auto Ord = encodeAstExpr(S.packIndex(), Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"IsGenericArgs", WireAtom::makeBool(false)});
                    F.push_back({"PackIndex", WireAtom::makeNodeOrdinal(*Ord)});
                }
                Out.push_back(WireAtom::makeRecord(std::move(F)));
            }
            return WireAtom::makeSequence(std::move(Out));
        }

        std::expected<WireAtom, MetaError> encodeTypeSegmentsSeq(std::span<const frontend::ast::TypeSegment> Segments, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireAtom> Out;
            for (const auto& Seg : Segments)
            {
                auto SufA = encodeTypeSegmentSuffixSeq(Seg.Suffixes, Source, Table, Cb);
                if (!SufA)
                {
                    return std::unexpected(std::move(SufA.error()));
                }
                std::vector<WireField> F;
                F.push_back({"Span", makeSpanOriginAtom(Source, Seg.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                F.push_back({"Suffixes", std::move(*SufA)});
                if (const auto* Name = Seg.name())
                {
                    auto NA = encodeDeclNameAtom(*Name, Source, Table, Cb);
                    if (!NA)
                    {
                        return std::unexpected(std::move(NA.error()));
                    }
                    F.push_back({"IsSplice", WireAtom::makeBool(false)});
                    F.push_back({"Name", std::move(*NA)});
                }
                else
                {
                    auto SpOrd = encodeAstExpr(Seg.splice(), Source, Table, Cb);
                    if (!SpOrd)
                    {
                        return std::unexpected(std::move(SpOrd.error()));
                    }
                    F.push_back({"IsSplice", WireAtom::makeBool(true)});
                    F.push_back({"Splice", WireAtom::makeNodeOrdinal(*SpOrd)});
                }
                Out.push_back(WireAtom::makeRecord(std::move(F)));
            }
            return WireAtom::makeSequence(std::move(Out));
        }

        std::expected<WireAtom, MetaError> encodeQuoteTokenAtom(const frontend::ast::QuoteToken& Tok, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireField> F;
            F.push_back({"Span", makeSpanOriginAtom(Source, Tok.span(), frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            switch (Tok.kind())
            {
            case frontend::ast::QuoteTokenKind::RawToken:
                {
                    const auto& Raw = *Tok.raw();
                    F.push_back({"Kind", WireAtom::makeEnum("RawToken")});
                    F.push_back({"PrePruneOrdinal", Raw.PrePruneOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(Raw.PrePruneOrdinal) : WireAtom::makeNull()});
                    F.push_back({"TokenKind", WireAtom::makeEnum(std::string(tokenKindWireName(Raw.Kind)))});
                    if (const auto* N = std::get_if<core::Name>(&Raw.Payload))
                    {
                        F.push_back({"PayloadKind", WireAtom::makeEnum("Name")});
                        F.push_back({"Name", makeNameAtom(*N, Cb)});
                    }
                    else if (const auto* Num = std::get_if<frontend::ast::QuoteNumericPayload>(&Raw.Payload))
                    {
                        F.push_back({"PayloadKind", WireAtom::makeEnum("Numeric")});
                        F.push_back({"Base", WireAtom::makeEnum(std::string(numericBaseName(Num->Base)))});
                        F.push_back({"Raw", makeBlobFromString(Num->Raw, Cb)});
                    }
                    else if (const auto* Str = std::get_if<frontend::ast::QuoteStringPayload>(&Raw.Payload))
                    {
                        F.push_back({"PayloadKind", WireAtom::makeEnum("String")});
                        F.push_back({"Decoded", makeBlobFromString(Str->Decoded, Cb)});
                        F.push_back({"Mode", WireAtom::makeEnum(std::string(stringModeName(Str->Mode)))});
                    }
                    else if (const auto* Ch = std::get_if<frontend::ast::QuoteCharPayload>(&Raw.Payload))
                    {
                        F.push_back({"PayloadKind", WireAtom::makeEnum("Char")});
                        F.push_back({"CharRaw", WireAtom::makeBool(Ch->Raw)});
                        F.push_back({"CharValue", WireAtom::makeUnsigned(static_cast<std::uint64_t>(Ch->Value))});
                    }
                    else
                    {
                        F.push_back({"PayloadKind", WireAtom::makeEnum("None")});
                    }
                    break;
                }
            case frontend::ast::QuoteTokenKind::Splice:
            case frontend::ast::QuoteTokenKind::DynamicIdent:
            case frontend::ast::QuoteTokenKind::Substitution:
                {
                    const auto& P = *Tok.placeholder();
                    const char* KStr = (Tok.kind() == frontend::ast::QuoteTokenKind::Splice) ? "Splice" : (Tok.kind() == frontend::ast::QuoteTokenKind::DynamicIdent ? "DynamicIdent" : "Substitution");
                    F.push_back({"Kind", WireAtom::makeEnum(KStr)});
                    F.push_back({"DollarSpan", makeSpanOriginAtom(Source, P.DollarSpan, P.PrePruneOrdinal, Cb)});
                    F.push_back({"IsDynamicIdent", WireAtom::makeBool(P.IsDynamicIdent)});
                    F.push_back({"Substitution", makeSubstitutionAtom(P.Substitution, Cb)});
                    if (P.Inner != nullptr)
                    {
                        auto Ord = encodeAstExpr(P.Inner, Source, Table, Cb);
                        if (!Ord)
                        {
                            return std::unexpected(std::move(Ord.error()));
                        }
                        F.push_back({"Inner", WireAtom::makeNodeOrdinal(*Ord)});
                    }
                    else
                    {
                        F.push_back({"Inner", WireAtom::makeNull()});
                    }
                    break;
                }
            case frontend::ast::QuoteTokenKind::SpliceBraceGroup:
            case frontend::ast::QuoteTokenKind::EscapedSpliceGroup:
            case frontend::ast::QuoteTokenKind::DelimitedGroup:
                {
                    const auto& G = *Tok.group();
                    const char* KStr = (Tok.kind() == frontend::ast::QuoteTokenKind::SpliceBraceGroup) ? "SpliceBraceGroup" : (Tok.kind() == frontend::ast::QuoteTokenKind::EscapedSpliceGroup ? "EscapedSpliceGroup" : "DelimitedGroup");
                    F.push_back({"Kind", WireAtom::makeEnum(KStr)});
                    F.push_back({"CloseOrigin", makeSpanOriginAtom(Source, G.CloseSpan, G.ClosePrePruneOrdinal, Cb)});
                    F.push_back({"Delimiter", WireAtom::makeEnum(std::string(quoteDelimWireName(G.Delimiter)))});
                    F.push_back({"DollarCount", WireAtom::makeUnsigned(G.DollarCount)});
                    F.push_back({"IsDynamicIdent", WireAtom::makeBool(G.IsDynamicIdent)});
                    F.push_back({"OpenOrigin", makeSpanOriginAtom(Source, G.OpenSpan, G.OpenPrePruneOrdinal, Cb)});
                    std::vector<WireAtom> Children;
                    for (const auto& Child : G.Children)
                    {
                        auto CA = encodeQuoteTokenAtom(Child, Source, Table, Cb);
                        if (!CA)
                        {
                            return std::unexpected(std::move(CA.error()));
                        }
                        Children.push_back(std::move(*CA));
                    }
                    F.push_back({"Children", WireAtom::makeSequence(std::move(Children))});
                    break;
                }
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeDeclSpliceBranchAtom(const frontend::ast::DeclSpliceBranch& Branch, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireField> F;
            F.push_back({"Span", makeSpanOriginAtom(Source, Branch.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            if (Branch.isSpliceDecl())
            {
                auto Ord = encodeAstDecl(Branch.spliceDecl(), Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"IsSpliceDecl", WireAtom::makeBool(true)});
                F.push_back({"SpliceDecl", WireAtom::makeNodeOrdinal(*Ord)});
            }
            else
            {
                std::vector<WireAtom> Decls;
                for (const auto* D : Branch.decls())
                {
                    auto Ord = encodeAstDecl(D, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    Decls.push_back(WireAtom::makeNodeOrdinal(*Ord));
                }
                F.push_back({"Decls", WireAtom::makeSequence(std::move(Decls))});
                F.push_back({"IsSpliceDecl", WireAtom::makeBool(false)});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<WireAtom, MetaError> encodeComptimeStmtBranchAtom(const frontend::ast::ComptimeStmtBranch& Branch, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
        {
            std::vector<WireField> F;
            F.push_back({"Span", makeSpanOriginAtom(Source, Branch.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
            if (const auto* Blk = Branch.block())
            {
                auto Ord = encodeAstStmt(Blk, Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Kind", WireAtom::makeEnum("Block")});
                F.push_back({"Node", WireAtom::makeNodeOrdinal(*Ord)});
            }
            else if (const auto* SBlk = Branch.spliceBlock())
            {
                auto Ord = encodeAstStmt(SBlk, Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Kind", WireAtom::makeEnum("SpliceBlock")});
                F.push_back({"Node", WireAtom::makeNodeOrdinal(*Ord)});
            }
            else
            {
                auto Ord = encodeAstDecl(Branch.spliceDecl(), Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Kind", WireAtom::makeEnum("SpliceDecl")});
                F.push_back({"Node", WireAtom::makeNodeOrdinal(*Ord)});
            }
            return WireAtom::makeRecord(std::move(F));
        }

        std::expected<frontend::ast::TokenOrigin, MetaError> AstDecoderContext::decOrigin(const WireAtom& A, bool Optional) const
        {
            if (A.Tag == AtomTag::Null)
            {
                if (Optional)
                {
                    return frontend::ast::TokenOrigin{};
                }
                return std::unexpected(makeAstError(Cb, "required TokenOrigin is null"));
            }
            if (A.Tag != AtomTag::TokenOrigin)
            {
                return std::unexpected(makeAstError(Cb, "expected TokenOrigin Atom"));
            }
            return Cb.DecodeTokenOrigin(A.asRef());
        }

        std::expected<core::SourceRange, MetaError> AstDecoderContext::decSpan(const WireAtom& A) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return core::SourceRange{};
            }
            auto O = decOrigin(A, true);
            if (!O)
            {
                return std::unexpected(std::move(O.error()));
            }
            return O->Span;
        }

        std::expected<core::Name, MetaError> AstDecoderContext::decName(const WireAtom& A) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return core::NAME_None;
            }
            if (A.Tag != AtomTag::Name)
            {
                return std::unexpected(makeAstError(Cb, "expected Name Atom"));
            }
            auto S = Cb.ReadString(A.asRef());
            if (!S)
            {
                return std::unexpected(std::move(S.error()));
            }
            return AstCtx.internName(*S);
        }

        std::expected<std::string_view, MetaError> AstDecoderContext::decBlobStr(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Blob)
            {
                return std::unexpected(makeAstError(Cb, "expected Blob Atom"));
            }
            auto B = Cb.ReadBlob(A.asRef());
            if (!B)
            {
                return std::unexpected(std::move(B.error()));
            }
            return AstCtx.copyString(std::string_view(reinterpret_cast<const char*>(B->data()), B->size()));
        }

        std::expected<const frontend::ast::Expr*, MetaError> AstDecoderContext::getExpr(const WireAtom& A, bool Optional) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return Optional ? std::expected<const frontend::ast::Expr*, MetaError>{nullptr} : std::unexpected(makeAstError(Cb, "required Expr ordinal is null"));
            }
            if (A.Tag != AtomTag::NodeOrdinal || A.asNodeOrdinal() >= CurrentIdx || Out.Exprs[A.asNodeOrdinal()] == nullptr)
            {
                return std::unexpected(makeAstError(Cb, "invalid or non-post-order AST Expr ordinal"));
            }
            return Out.Exprs[A.asNodeOrdinal()];
        }

        std::expected<const frontend::ast::Stmt*, MetaError> AstDecoderContext::getStmt(const WireAtom& A, bool Optional) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return Optional ? std::expected<const frontend::ast::Stmt*, MetaError>{nullptr} : std::unexpected(makeAstError(Cb, "required Stmt ordinal is null"));
            }
            if (A.Tag != AtomTag::NodeOrdinal || A.asNodeOrdinal() >= CurrentIdx || Out.Stmts[A.asNodeOrdinal()] == nullptr)
            {
                return std::unexpected(makeAstError(Cb, "invalid or non-post-order AST Stmt ordinal"));
            }
            return Out.Stmts[A.asNodeOrdinal()];
        }

        std::expected<const frontend::ast::BlockStmt*, MetaError> AstDecoderContext::getBlock(const WireAtom& A, bool Optional) const
        {
            auto S = getStmt(A, Optional);
            if (!S)
            {
                return std::unexpected(std::move(S.error()));
            }
            if (*S == nullptr)
            {
                return nullptr;
            }
            const auto* Blk = frontend::ast::dynCast<frontend::ast::BlockStmt>(*S);
            if (Blk == nullptr)
            {
                return std::unexpected(makeAstError(Cb, "expected BlockStmt ordinal"));
            }
            return Blk;
        }

        std::expected<const frontend::ast::Decl*, MetaError> AstDecoderContext::getDecl(const WireAtom& A, bool Optional) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return Optional ? std::expected<const frontend::ast::Decl*, MetaError>{nullptr} : std::unexpected(makeAstError(Cb, "required Decl ordinal is null"));
            }
            if (A.Tag != AtomTag::NodeOrdinal || A.asNodeOrdinal() >= CurrentIdx || Out.Decls[A.asNodeOrdinal()] == nullptr)
            {
                return std::unexpected(makeAstError(Cb, "invalid or non-post-order AST Decl ordinal"));
            }
            return Out.Decls[A.asNodeOrdinal()];
        }

        std::expected<const frontend::ast::TypeNode*, MetaError> AstDecoderContext::getType(const WireAtom& A, bool Optional) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return Optional ? std::expected<const frontend::ast::TypeNode*, MetaError>{nullptr} : std::unexpected(makeAstError(Cb, "required TypeNode ordinal is null"));
            }
            if (A.Tag != AtomTag::NodeOrdinal || A.asNodeOrdinal() >= CurrentIdx || Out.Types[A.asNodeOrdinal()] == nullptr)
            {
                return std::unexpected(makeAstError(Cb, "invalid or non-post-order AST TypeNode ordinal"));
            }
            return Out.Types[A.asNodeOrdinal()];
        }

        std::uint32_t AstDecoderContext::optOrdinal(const WireAtom& A) const noexcept
        {
            return (A.Tag == AtomTag::Unsigned) ? static_cast<std::uint32_t>(A.asUnsigned()) : frontend::tokenizer::Token::InvalidPrePruneOrdinal;
        }

        std::expected<frontend::ast::QuoteSubstitution, MetaError> AstDecoderContext::decSub(const WireAtom& A, bool IsDynamicIdent) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return frontend::ast::QuoteSubstitution{};
            }
            if (A.Tag != AtomTag::Substitution)
            {
                return std::unexpected(makeAstError(Cb, "expected Substitution Atom"));
            }
            if (!Cb.DecodeSubstitution)
            {
                return std::unexpected(makeAstError(Cb, "unexpected Substitution Atom without DecodeSubstitution callback"));
            }
            return Cb.DecodeSubstitution(A.asQualified().OriginBuildUuid, A.asQualified().Ref, IsDynamicIdent);
        }

        std::expected<frontend::ast::DeclName, MetaError> AstDecoderContext::decDeclName(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected DeclName record"));
            }
            const auto* SpanF = findField(A.asRecord(), "Span");
            const auto* IdF = findField(A.asRecord(), "Identifier");
            const auto* DynF = findField(A.asRecord(), "DynamicIdent");
            if (!SpanF || !IdF || !DynF)
            {
                return std::unexpected(makeAstError(Cb, "malformed DeclName"));
            }
            auto Sp = decSpan(SpanF->Value);
            if (!Sp)
            {
                return std::unexpected(std::move(Sp.error()));
            }
            if (DynF->Value.Tag != AtomTag::Null)
            {
                auto E = getExpr(DynF->Value, false);
                if (!E || !frontend::ast::isa<frontend::ast::DynamicIdentExpr>(*E))
                {
                    return std::unexpected(makeAstError(Cb, "invalid DynamicIdent in DeclName"));
                }
                return frontend::ast::DeclName::makeDynamicIdent(frontend::ast::cast<frontend::ast::DynamicIdentExpr>(*E), *Sp);
            }
            auto N = decName(IdF->Value);
            if (!N)
            {
                return std::unexpected(std::move(N.error()));
            }
            return frontend::ast::DeclName::makeIdentifier(*N, *Sp);
        }

        std::expected<frontend::ast::BindingName, MetaError> AstDecoderContext::decBindingName(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected BindingName record"));
            }
            const auto* KindF = findField(A.asRecord(), "Kind");
            const auto* SpanF = findField(A.asRecord(), "Span");
            const auto* IdF = findField(A.asRecord(), "Identifier");
            const auto* DynF = findField(A.asRecord(), "DynamicIdent");
            if (!KindF || !SpanF || !IdF || !DynF || KindF->Value.Tag != AtomTag::Enum)
            {
                return std::unexpected(makeAstError(Cb, "malformed BindingName"));
            }
            auto Sp = decSpan(SpanF->Value);
            if (!Sp)
            {
                return std::unexpected(std::move(Sp.error()));
            }
            if (KindF->Value.asEnum() == "Discard")
            {
                return frontend::ast::BindingName::makeDiscard(*Sp);
            }
            if (KindF->Value.asEnum() == "DynamicIdent")
            {
                auto E = getExpr(DynF->Value, false);
                if (!E || !frontend::ast::isa<frontend::ast::DynamicIdentExpr>(*E))
                {
                    return std::unexpected(makeAstError(Cb, "invalid DynamicIdent in BindingName"));
                }
                return frontend::ast::BindingName{frontend::ast::cast<frontend::ast::DynamicIdentExpr>(*E), *Sp};
            }
            if (KindF->Value.asEnum() == "Identifier")
            {
                auto N = decName(IdF->Value);
                if (!N)
                {
                    return std::unexpected(std::move(N.error()));
                }
                return frontend::ast::BindingName{*N, *Sp};
            }
            return std::unexpected(makeAstError(Cb, "unknown BindingName Kind"));
        }

        std::expected<frontend::ast::Argument, MetaError> AstDecoderContext::decArg(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected Argument record"));
            }
            const auto* LabelF = findField(A.asRecord(), "Label");
            const auto* ValF = findField(A.asRecord(), "Value");
            const auto* PackF = findField(A.asRecord(), "IsPackExpansion");
            const auto* EllF = findField(A.asRecord(), "EllipsisTokenOrdinal");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!LabelF || !ValF || !PackF || !EllF || !SpanF || PackF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed Argument"));
            }
            auto Val = getExpr(ValF->Value, false);
            auto Sp = decSpan(SpanF->Value);
            if (!Val || !Sp)
            {
                return std::unexpected(!Val ? std::move(Val.error()) : std::move(Sp.error()));
            }
            frontend::ast::Argument OutArg;
            if (LabelF->Value.Tag != AtomTag::Null)
            {
                auto L = decDeclName(LabelF->Value);
                if (!L)
                {
                    return std::unexpected(std::move(L.error()));
                }
                OutArg.Label = *L;
            }
            OutArg.Value = *Val;
            OutArg.IsPackExpansion = PackF->Value.asBool();
            OutArg.EllipsisTokenOrdinal = optOrdinal(EllF->Value);
            OutArg.Span = *Sp;
            return OutArg;
        }

        std::expected<frontend::ast::MetaPath, MetaError> AstDecoderContext::decMetaPath(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected MetaPath record"));
            }
            const auto* SegsF = findField(A.asRecord(), "Segments");
            const auto* GArgsF = findField(A.asRecord(), "GenericArgs");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!SegsF || !GArgsF || !SpanF || SegsF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "malformed MetaPath"));
            }
            std::vector<frontend::ast::DeclName> Segs;
            for (const auto& S : SegsF->Value.asSequence())
            {
                auto DN = decDeclName(S);
                if (!DN)
                {
                    return std::unexpected(std::move(DN.error()));
                }
                Segs.push_back(*DN);
            }
            std::optional<std::span<const frontend::ast::GenericArg>> GArgs;
            if (GArgsF->Value.Tag == AtomTag::Sequence)
            {
                std::vector<frontend::ast::GenericArg> Vec;
                for (const auto& G : GArgsF->Value.asSequence())
                {
                    auto Arg = decArg(G);
                    if (!Arg)
                    {
                        return std::unexpected(std::move(Arg.error()));
                    }
                    Vec.push_back(*Arg);
                }
                GArgs = AstCtx.copySpan(Vec);
            }
            auto Sp = decSpan(SpanF->Value);
            if (!Sp)
            {
                return std::unexpected(std::move(Sp.error()));
            }
            return frontend::ast::MetaPath{AstCtx.copySpan(Segs), GArgs, *Sp};
        }

        std::expected<frontend::ast::AttrItem, MetaError> AstDecoderContext::decAttrItemFields(std::span<const WireField> F, core::SourceRange FallbackSpan) const
        {
            const auto* PathF = findField(F, "Path");
            const auto* HasArgsF = findField(F, "HasArgs");
            const auto* ArgsF = findField(F, "Args");
            const auto* SpanF = findField(F, "Span");
            if (!PathF || !HasArgsF || !ArgsF || HasArgsF->Value.Tag != AtomTag::Bool || ArgsF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "malformed AttrItem"));
            }
            auto Path = decMetaPath(PathF->Value);
            if (!Path)
            {
                return std::unexpected(std::move(Path.error()));
            }
            std::optional<std::span<const frontend::ast::Argument>> Args;
            if (HasArgsF->Value.asBool())
            {
                std::vector<frontend::ast::Argument> Vec;
                for (const auto& A : ArgsF->Value.asSequence())
                {
                    auto Arg = decArg(A);
                    if (!Arg)
                    {
                        return std::unexpected(std::move(Arg.error()));
                    }
                    Vec.push_back(*Arg);
                }
                Args = AstCtx.copySpan(Vec);
            }
            core::SourceRange Sp = FallbackSpan;
            if (SpanF != nullptr)
            {
                auto DecSp = decSpan(SpanF->Value);
                if (!DecSp)
                {
                    return std::unexpected(std::move(DecSp.error()));
                }
                Sp = *DecSp;
            }
            return frontend::ast::AttrItem{*Path, Args, Sp};
        }

        std::expected<std::span<const frontend::ast::Attribute>, MetaError> AstDecoderContext::decAttrs(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "expected Attributes sequence"));
            }
            std::vector<frontend::ast::Attribute> OutAttrs;
            for (const auto& Elem : A.asSequence())
            {
                if (Elem.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Attribute"));
                }
                const auto* ItemsF = findField(Elem.asRecord(), "Items");
                const auto* SpanF = findField(Elem.asRecord(), "Span");
                if (!ItemsF || !SpanF || ItemsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Attribute fields"));
                }
                std::vector<frontend::ast::AttrItem> Items;
                for (const auto& I : ItemsF->Value.asSequence())
                {
                    if (I.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed AttrItem in Attribute"));
                    }
                    auto Dec = decAttrItemFields(I.asRecord(), {});
                    if (!Dec)
                    {
                        return std::unexpected(std::move(Dec.error()));
                    }
                    Items.push_back(*Dec);
                }
                auto Sp = decSpan(SpanF->Value);
                if (!Sp)
                {
                    return std::unexpected(std::move(Sp.error()));
                }
                OutAttrs.push_back({AstCtx.copySpan(Items), *Sp});
            }
            return AstCtx.copySpan(OutAttrs);
        }

        std::expected<std::span<const frontend::ast::Decorator>, MetaError> AstDecoderContext::decDecos(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "expected Decorators sequence"));
            }
            std::vector<frontend::ast::Decorator> OutDecos;
            for (const auto& Elem : A.asSequence())
            {
                if (Elem.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Decorator"));
                }
                const auto* PathF = findField(Elem.asRecord(), "Path");
                const auto* ArgsF = findField(Elem.asRecord(), "Args");
                const auto* AtF = findField(Elem.asRecord(), "AtTokenOrdinal");
                const auto* SpanF = findField(Elem.asRecord(), "Span");
                if (!PathF || !ArgsF || !AtF || !SpanF)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Decorator fields"));
                }
                auto Path = decMetaPath(PathF->Value);
                auto Sp = decSpan(SpanF->Value);
                if (!Path || !Sp)
                {
                    return std::unexpected(!Path ? std::move(Path.error()) : std::move(Sp.error()));
                }
                std::optional<std::span<const frontend::ast::Argument>> Args;
                if (ArgsF->Value.Tag == AtomTag::Sequence)
                {
                    std::vector<frontend::ast::Argument> Vec;
                    for (const auto& ArgA : ArgsF->Value.asSequence())
                    {
                        auto Arg = decArg(ArgA);
                        if (!Arg)
                        {
                            return std::unexpected(std::move(Arg.error()));
                        }
                        Vec.push_back(*Arg);
                    }
                    Args = AstCtx.copySpan(Vec);
                }
                OutDecos.push_back({*Path, Args, optOrdinal(AtF->Value), *Sp});
            }
            return AstCtx.copySpan(OutDecos);
        }

        std::expected<frontend::ast::SpliceItem, MetaError> AstDecoderContext::decSpliceItem(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected SpliceItem record"));
            }
            const auto* SpF = findField(A.asRecord(), "Splice");
            const auto* PackF = findField(A.asRecord(), "IsPackExpansion");
            const auto* EllF = findField(A.asRecord(), "EllipsisTokenOrdinal");
            if (!SpF || !PackF || !EllF || PackF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed SpliceItem"));
            }
            auto E = getExpr(SpF->Value, false);
            if (!E || !frontend::ast::isa<frontend::ast::SpliceExpr>(*E))
            {
                return std::unexpected(makeAstError(Cb, "invalid SpliceExpr in SpliceItem"));
            }
            return frontend::ast::SpliceItem{frontend::ast::cast<frontend::ast::SpliceExpr>(*E), PackF->Value.asBool(), optOrdinal(EllF->Value)};
        }

        std::expected<frontend::ast::ParamList, MetaError> AstDecoderContext::decParamList(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected ParamList record"));
            }
            const auto* ParamsF = findField(A.asRecord(), "Params");
            const auto* VarF = findField(A.asRecord(), "HasCVariadic");
            const auto* VSpanF = findField(A.asRecord(), "VariadicSpan");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!ParamsF || !VarF || !VSpanF || !SpanF || ParamsF->Value.Tag != AtomTag::Sequence || VarF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed ParamList"));
            }
            std::vector<frontend::ast::Param> Params;
            for (const auto& PA : ParamsF->Value.asSequence())
            {
                if (PA.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Param"));
                }
                const auto* IsSpF = findField(PA.asRecord(), "IsSplice");
                const auto* IntroF = findField(PA.asRecord(), "IntroducerOrigin");
                const auto* PSpF = findField(PA.asRecord(), "Span");
                if (!IsSpF || !IntroF || !PSpF || IsSpF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Param fields"));
                }
                auto Intro = decOrigin(IntroF->Value, true);
                auto PSp = decSpan(PSpF->Value);
                if (!Intro || !PSp)
                {
                    return std::unexpected(!Intro ? std::move(Intro.error()) : std::move(PSp.error()));
                }
                if (IsSpF->Value.asBool())
                {
                    const auto* SpF = findField(PA.asRecord(), "Splice");
                    auto Sp = SpF ? decSpliceItem(SpF->Value) : std::unexpected(makeAstError(Cb, "missing Splice in Param"));
                    if (!Sp)
                    {
                        return std::unexpected(std::move(Sp.error()));
                    }
                    Params.push_back({*Sp, *Intro, *PSp});
                }
                else
                {
                    const auto* FwdF = findField(PA.asRecord(), "IsForward");
                    const auto* PackF = findField(PA.asRecord(), "IsPack");
                    const auto* EllF = findField(PA.asRecord(), "EllipsisTokenOrdinal");
                    const auto* NameF = findField(PA.asRecord(), "Name");
                    const auto* TypeF = findField(PA.asRecord(), "Type");
                    const auto* DefF = findField(PA.asRecord(), "DefaultValue");
                    if (!FwdF || !PackF || !EllF || !NameF || !TypeF || !DefF || FwdF->Value.Tag != AtomTag::Bool || PackF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed NormalParam"));
                    }
                    auto BN = decBindingName(NameF->Value);
                    auto T = getType(TypeF->Value, true);
                    auto Def = getExpr(DefF->Value, true);
                    if (!BN || !T || !Def)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid NormalParam subnode"));
                    }
                    Params.push_back({frontend::ast::NormalParam{FwdF->Value.asBool(), PackF->Value.asBool(), optOrdinal(EllF->Value), *BN, *T, *Def}, *Intro, *PSp});
                }
            }
            auto VSp = decSpan(VSpanF->Value);
            auto Sp = decSpan(SpanF->Value);
            if (!VSp || !Sp)
            {
                return std::unexpected(!VSp ? std::move(VSp.error()) : std::move(Sp.error()));
            }
            return frontend::ast::ParamList{AstCtx.copySpan(Params), VarF->Value.asBool(), *VSp, *Sp};
        }

        std::expected<const frontend::ast::DeclModifiers*, MetaError> AstDecoderContext::decModifiers(const WireAtom& A) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return nullptr;
            }
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected DeclModifiers record"));
            }
            const auto* AttrsF = findField(A.asRecord(), "Attributes");
            const auto* DecosF = findField(A.asRecord(), "Decorators");
            const auto* TplF = findField(A.asRecord(), "Template");
            const auto* VisF = findField(A.asRecord(), "Visibility");
            const auto* StatF = findField(A.asRecord(), "IsStatic");
            const auto* CtF = findField(A.asRecord(), "IsComptime");
            const auto* AsyncF = findField(A.asRecord(), "IsAsync");
            const auto* GenF = findField(A.asRecord(), "IsGenerator");
            const auto* ASpanF = findField(A.asRecord(), "AsyncSpan");
            const auto* GSpanF = findField(A.asRecord(), "GeneratorSpan");
            if (!AttrsF || !DecosF || !TplF || !VisF || !StatF || !CtF || !AsyncF || !GenF || !ASpanF || !GSpanF || VisF->Value.Tag != AtomTag::Enum || StatF->Value.Tag != AtomTag::Bool || CtF->Value.Tag != AtomTag::Bool || AsyncF->Value.Tag != AtomTag::Bool || GenF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed DeclModifiers"));
            }
            auto Attrs = decAttrs(AttrsF->Value);
            auto Decos = decDecos(DecosF->Value);
            const auto Vis = parseVisibilityWire(VisF->Value.asEnum());
            auto ASp = decSpan(ASpanF->Value);
            auto GSp = decSpan(GSpanF->Value);
            if (!Attrs || !Decos || !Vis || !ASp || !GSp)
            {
                return std::unexpected(makeAstError(Cb, "invalid DeclModifiers subfields"));
            }
            if (!AsyncF->Value.asBool() && ASpanF->Value.Tag != AtomTag::Null)
            {
                return std::unexpected(makeAstError(Cb, "non-null AsyncSpan when IsAsync is false"));
            }
            if (!GenF->Value.asBool() && GSpanF->Value.Tag != AtomTag::Null)
            {
                return std::unexpected(makeAstError(Cb, "non-null GeneratorSpan when IsGenerator is false"));
            }
            const frontend::ast::TemplateHeader* TplPtr = nullptr;
            if (TplF->Value.Tag == AtomTag::Record)
            {
                const auto* TParamsF = findField(TplF->Value.asRecord(), "Params");
                const auto* WhereF = findField(TplF->Value.asRecord(), "Where");
                const auto* TSpanF = findField(TplF->Value.asRecord(), "Span");
                if (!TParamsF || !WhereF || !TSpanF || TParamsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed TemplateHeader"));
                }
                std::vector<frontend::ast::TemplateParam> TParams;
                for (const auto& TPA : TParamsF->Value.asSequence())
                {
                    if (TPA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed TemplateParam"));
                    }
                    const auto* IsSpF = findField(TPA.asRecord(), "IsSplice");
                    const auto* IntroF = findField(TPA.asRecord(), "IntroducerOrigin");
                    const auto* PSpF = findField(TPA.asRecord(), "Span");
                    if (!IsSpF || !IntroF || !PSpF || IsSpF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed TemplateParam header"));
                    }
                    auto Intro = decOrigin(IntroF->Value, true);
                    auto PSp = decSpan(PSpF->Value);
                    if (!Intro || !PSp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid TemplateParam origin"));
                    }
                    if (IsSpF->Value.asBool())
                    {
                        const auto* SpF = findField(TPA.asRecord(), "Splice");
                        auto Sp = SpF ? decSpliceItem(SpF->Value) : std::unexpected(makeAstError(Cb, "missing Splice"));
                        if (!Sp)
                        {
                            return std::unexpected(std::move(Sp.error()));
                        }
                        TParams.push_back({*Sp, *Intro, *PSp});
                    }
                    else
                    {
                        const auto* NameF = findField(TPA.asRecord(), "Name");
                        const auto* TypeF = findField(TPA.asRecord(), "Type");
                        const auto* PackF = findField(TPA.asRecord(), "IsPack");
                        const auto* EllF = findField(TPA.asRecord(), "EllipsisTokenOrdinal");
                        const auto* DefF = findField(TPA.asRecord(), "DefaultValue");
                        if (!NameF || !TypeF || !PackF || !EllF || !DefF || PackF->Value.Tag != AtomTag::Bool)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed NormalTemplateParam"));
                        }
                        auto DN = decDeclName(NameF->Value);
                        auto T = getType(TypeF->Value, true);
                        auto Def = getExpr(DefF->Value, true);
                        if (!DN || !T || !Def)
                        {
                            return std::unexpected(makeAstError(Cb, "invalid NormalTemplateParam subnode"));
                        }
                        TParams.push_back({frontend::ast::NormalTemplateParam{*DN, *T, PackF->Value.asBool(), optOrdinal(EllF->Value), *Def}, *Intro, *PSp});
                    }
                }
                const frontend::ast::WhereClause* WherePtr = nullptr;
                if (WhereF->Value.Tag == AtomTag::Record)
                {
                    const auto* WItemsF = findField(WhereF->Value.asRecord(), "Items");
                    const auto* WSpanF = findField(WhereF->Value.asRecord(), "Span");
                    if (!WItemsF || !WSpanF || WItemsF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed WhereClause"));
                    }
                    std::vector<frontend::ast::WhereItem> WItems;
                    for (const auto& WIA : WItemsF->Value.asSequence())
                    {
                        if (WIA.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed WhereItem"));
                        }
                        const auto* PredF = findField(WIA.asRecord(), "Predicate");
                        const auto* PackOrigF = findField(WIA.asRecord(), "PackExpansionOrigin");
                        const auto* WISpanF = findField(WIA.asRecord(), "Span");
                        if (!PredF || !PackOrigF || !WISpanF)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed WhereItem fields"));
                        }
                        auto Pred = getExpr(PredF->Value, false);
                        auto WSp = decSpan(WISpanF->Value);
                        if (!Pred || !WSp)
                        {
                            return std::unexpected(makeAstError(Cb, "invalid WhereItem subnode"));
                        }
                        std::optional<frontend::ast::TokenOrigin> PackOrig;
                        if (PackOrigF->Value.Tag != AtomTag::Null)
                        {
                            auto PO = decOrigin(PackOrigF->Value, false);
                            if (!PO)
                            {
                                return std::unexpected(std::move(PO.error()));
                            }
                            PackOrig = *PO;
                        }
                        WItems.push_back({*Pred, PackOrig, *WSp});
                    }
                    auto WSp = decSpan(WSpanF->Value);
                    if (!WSp)
                    {
                        return std::unexpected(std::move(WSp.error()));
                    }
                    WherePtr = AstCtx.make<frontend::ast::WhereClause>(AstCtx.copySpan(WItems), *WSp);
                }
                auto TSp = decSpan(TSpanF->Value);
                if (!TSp)
                {
                    return std::unexpected(std::move(TSp.error()));
                }
                TplPtr = AstCtx.make<frontend::ast::TemplateHeader>(AstCtx.copySpan(TParams), WherePtr, *TSp);
            }
            auto* Mod = AstCtx.make<frontend::ast::DeclModifiers>();
            Mod->Attributes = *Attrs;
            Mod->Decorators = *Decos;
            Mod->Template = TplPtr;
            Mod->Visibility = *Vis;
            Mod->IsStatic = StatF->Value.asBool();
            Mod->IsComptime = CtF->Value.asBool();
            Mod->IsAsync = AsyncF->Value.asBool();
            Mod->IsGenerator = GenF->Value.asBool();
            Mod->AsyncSpan = *ASp;
            Mod->GeneratorSpan = *GSp;
            return Mod;
        }

        std::expected<const frontend::ast::BindingTarget*, MetaError> AstDecoderContext::decBindingTarget(const WireAtom& A) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return nullptr;
            }
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected BindingTarget record"));
            }
            const auto* IsTupF = findField(A.asRecord(), "IsTuple");
            const auto* IntroF = findField(A.asRecord(), "IntroducerOrigin");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!IsTupF || !IntroF || !SpanF || IsTupF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed BindingTarget"));
            }
            auto Intro = decOrigin(IntroF->Value, true);
            auto Sp = decSpan(SpanF->Value);
            if (!Intro || !Sp)
            {
                return std::unexpected(makeAstError(Cb, "invalid BindingTarget origin"));
            }
            if (IsTupF->Value.asBool())
            {
                const auto* ElemsF = findField(A.asRecord(), "Elements");
                if (!ElemsF || ElemsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "missing Elements in tuple BindingTarget"));
                }
                std::vector<frontend::ast::TupleBindingItem> Items;
                for (const auto& IA : ElemsF->Value.asSequence())
                {
                    if (IA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed TupleBindingItem"));
                    }
                    const auto* IsRestF = findField(IA.asRecord(), "IsRest");
                    const auto* ISpF = findField(IA.asRecord(), "Span");
                    if (!IsRestF || !ISpF || IsRestF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed TupleBindingItem fields"));
                    }
                    auto ISp = decSpan(ISpF->Value);
                    if (!ISp)
                    {
                        return std::unexpected(std::move(ISp.error()));
                    }
                    if (IsRestF->Value.asBool())
                    {
                        const auto* RIntroF = findField(IA.asRecord(), "IntroducerOrigin");
                        const auto* RNameF = findField(IA.asRecord(), "Name");
                        auto RIntro = RIntroF ? decOrigin(RIntroF->Value, true) : std::unexpected(makeAstError(Cb, "missing rest Introducer"));
                        if (!RIntro)
                        {
                            return std::unexpected(std::move(RIntro.error()));
                        }
                        std::optional<frontend::ast::DeclName> RN;
                        if (RNameF && RNameF->Value.Tag != AtomTag::Null)
                        {
                            auto DN = decDeclName(RNameF->Value);
                            if (!DN)
                            {
                                return std::unexpected(std::move(DN.error()));
                            }
                            RN = *DN;
                        }
                        Items.push_back({frontend::ast::TupleRestBinding{RN, *RIntro}, *ISp});
                    }
                    else
                    {
                        const auto* SubF = findField(IA.asRecord(), "SubTarget");
                        auto Sub = SubF ? decBindingTarget(SubF->Value) : std::unexpected(makeAstError(Cb, "missing SubTarget"));
                        if (!Sub)
                        {
                            return std::unexpected(std::move(Sub.error()));
                        }
                        Items.push_back({*Sub, *ISp});
                    }
                }
                return AstCtx.make<frontend::ast::BindingTarget>(AstCtx.copySpan(Items), *Intro, *Sp);
            }
            const auto* NameF = findField(A.asRecord(), "Name");
            auto BN = NameF ? decBindingName(NameF->Value) : std::unexpected(makeAstError(Cb, "missing BindingName"));
            if (!BN)
            {
                return std::unexpected(std::move(BN.error()));
            }
            return AstCtx.make<frontend::ast::BindingTarget>(*BN, *Intro, *Sp);
        }

        std::expected<frontend::ast::StmtInit, MetaError> AstDecoderContext::decStmtInit(const WireAtom& A) const
        {
            if (A.Tag == AtomTag::Null)
            {
                return frontend::ast::StmtInit{};
            }
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected StmtInit record"));
            }
            const auto* KindF = findField(A.asRecord(), "Kind");
            if (!KindF || KindF->Value.Tag != AtomTag::Enum)
            {
                return std::unexpected(makeAstError(Cb, "malformed StmtInit"));
            }
            if (KindF->Value.asEnum() == "Decl")
            {
                const auto* DF = findField(A.asRecord(), "Decl");
                auto D = DF ? getDecl(DF->Value, false) : std::unexpected(makeAstError(Cb, "missing Decl in StmtInit"));
                if (!D)
                {
                    return std::unexpected(std::move(D.error()));
                }
                return frontend::ast::StmtInit::makeDecl(*D);
            }
            if (KindF->Value.asEnum() != "Stmts")
            {
                return std::unexpected(makeAstError(Cb, "unknown StmtInit Kind"));
            }
            const auto* SF = findField(A.asRecord(), "Stmts");
            if (!SF || SF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "missing Stmts in StmtInit"));
            }
            std::vector<const frontend::ast::Stmt*> Vec;
            for (const auto& SA : SF->Value.asSequence())
            {
                auto S = getStmt(SA, false);
                if (!S)
                {
                    return std::unexpected(std::move(S.error()));
                }
                Vec.push_back(*S);
            }
            return frontend::ast::StmtInit::makeStmts(AstCtx.copySpan(Vec));
        }

        std::expected<frontend::ast::InitExprHeader, MetaError> AstDecoderContext::decInitExprHeader(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected InitExprHeader record"));
            }
            const auto* InitF = findField(A.asRecord(), "Init");
            const auto* CondF = findField(A.asRecord(), "Condition");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!InitF || !CondF || !SpanF)
            {
                return std::unexpected(makeAstError(Cb, "malformed InitExprHeader"));
            }
            auto Init = decStmtInit(InitF->Value);
            auto Cond = getExpr(CondF->Value, true);
            auto Sp = decSpan(SpanF->Value);
            if (!Init || !Cond || !Sp)
            {
                return std::unexpected(makeAstError(Cb, "invalid InitExprHeader subfields"));
            }
            return frontend::ast::InitExprHeader{*Init, *Cond, *Sp};
        }

        std::expected<frontend::ast::ForHeader, MetaError> AstDecoderContext::decForHeader(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected ForHeader record"));
            }
            const auto* IsInF = findField(A.asRecord(), "IsForIn");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!IsInF || !SpanF || IsInF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed ForHeader"));
            }
            auto Sp = decSpan(SpanF->Value);
            if (!Sp)
            {
                return std::unexpected(std::move(Sp.error()));
            }
            if (IsInF->Value.asBool())
            {
                const auto* ModeF = findField(A.asRecord(), "BindingMode");
                const auto* TargetF = findField(A.asRecord(), "Target");
                const auto* TypeF = findField(A.asRecord(), "Type");
                const auto* IterF = findField(A.asRecord(), "Iterable");
                if (!ModeF || !TargetF || !TypeF || !IterF || ModeF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ForInHeader"));
                }
                const auto Mode = parseForInModeWire(ModeF->Value.asEnum());
                auto Target = decBindingTarget(TargetF->Value);
                auto Type = getType(TypeF->Value, true);
                auto Iter = getExpr(IterF->Value, false);
                if (!Mode || !Target || !Type || !Iter)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ForInHeader subfields"));
                }
                return frontend::ast::ForHeader{frontend::ast::ForInHeader{*Mode, *Target, *Type, *Iter, *Sp}, *Sp};
            }
            const auto* InitF = findField(A.asRecord(), "Init");
            const auto* CondF = findField(A.asRecord(), "Condition");
            const auto* StepsF = findField(A.asRecord(), "StepStmts");
            if (!InitF || !CondF || !StepsF || StepsF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "malformed ForClassicHeader"));
            }
            auto Init = decStmtInit(InitF->Value);
            auto Cond = getExpr(CondF->Value, true);
            if (!Init || !Cond)
            {
                return std::unexpected(makeAstError(Cb, "invalid ForClassicHeader subfields"));
            }
            std::vector<const frontend::ast::Stmt*> Steps;
            for (const auto& SA : StepsF->Value.asSequence())
            {
                auto S = getStmt(SA, false);
                if (!S)
                {
                    return std::unexpected(std::move(S.error()));
                }
                Steps.push_back(*S);
            }
            return frontend::ast::ForHeader{frontend::ast::ForClassicHeader{*Init, *Cond, AstCtx.copySpan(Steps), *Sp}, *Sp};
        }

        std::expected<frontend::ast::BaseType, MetaError> AstDecoderContext::decBaseType(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected BaseType record"));
            }
            const auto* TypeF = findField(A.asRecord(), "Type");
            const auto* PackF = findField(A.asRecord(), "IsPackExpansion");
            const auto* EllF = findField(A.asRecord(), "EllipsisTokenOrdinal");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!TypeF || !PackF || !EllF || !SpanF || PackF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed BaseType"));
            }
            auto T = getType(TypeF->Value, false);
            auto Sp = decSpan(SpanF->Value);
            if (!T || !Sp)
            {
                return std::unexpected(!T ? std::move(T.error()) : std::move(Sp.error()));
            }
            return frontend::ast::BaseType{*T, PackF->Value.asBool(), optOrdinal(EllF->Value), *Sp};
        }

        std::expected<frontend::ast::ComptimeBaseBranch, MetaError> AstDecoderContext::decComptimeBaseBranch(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected ComptimeBaseBranch"));
            }
            const auto* IsBlkF = findField(A.asRecord(), "IsSpliceBlock");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!IsBlkF || !SpanF || IsBlkF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed ComptimeBaseBranch"));
            }
            auto Sp = decSpan(SpanF->Value);
            if (!Sp)
            {
                return std::unexpected(std::move(Sp.error()));
            }
            if (IsBlkF->Value.asBool())
            {
                const auto* ItemsF = findField(A.asRecord(), "Items");
                if (!ItemsF || ItemsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "missing Items in ComptimeBaseBranch"));
                }
                std::vector<frontend::ast::BaseItem> Items;
                for (const auto& IA : ItemsF->Value.asSequence())
                {
                    auto BI = decBaseItem(IA);
                    if (!BI)
                    {
                        return std::unexpected(std::move(BI.error()));
                    }
                    Items.push_back(*BI);
                }
                return frontend::ast::ComptimeBaseBranch{AstCtx.copySpan(Items), *Sp};
            }
            const auto* SingleF = findField(A.asRecord(), "SingleBase");
            auto BT = SingleF ? decBaseType(SingleF->Value) : std::unexpected(makeAstError(Cb, "missing SingleBase"));
            if (!BT)
            {
                return std::unexpected(std::move(BT.error()));
            }
            return frontend::ast::ComptimeBaseBranch{*BT, *Sp};
        }

        std::expected<frontend::ast::BaseItem, MetaError> AstDecoderContext::decBaseItemFields(std::span<const WireField> F, core::SourceRange FallbackSpan) const
        {
            const auto* IsIfF = findField(F, "IsComptimeIf");
            const auto* SpanF = findField(F, "Span");
            if (!IsIfF || IsIfF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed BaseItem"));
            }
            core::SourceRange Sp = FallbackSpan;
            if (SpanF != nullptr)
            {
                auto DecSp = decSpan(SpanF->Value);
                if (!DecSp)
                {
                    return std::unexpected(std::move(DecSp.error()));
                }
                Sp = *DecSp;
            }
            if (!IsIfF->Value.asBool())
            {
                const auto* BF = findField(F, "Base");
                auto BT = BF ? decBaseType(BF->Value) : std::unexpected(makeAstError(Cb, "missing Base in BaseItem"));
                if (!BT)
                {
                    return std::unexpected(std::move(BT.error()));
                }
                return frontend::ast::BaseItem{*BT, Sp};
            }
            const auto* CIfF = findField(F, "ComptimeIf");
            if (!CIfF || CIfF->Value.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "missing ComptimeIf in BaseItem"));
            }
            const auto* CondF = findField(CIfF->Value.asRecord(), "Condition");
            const auto* ThenF = findField(CIfF->Value.asRecord(), "ThenBranch");
            const auto* ElifsF = findField(CIfF->Value.asRecord(), "ElifBranches");
            const auto* ElseF = findField(CIfF->Value.asRecord(), "ElseBranch");
            const auto* IfSpF = findField(CIfF->Value.asRecord(), "Span");
            if (!CondF || !ThenF || !ElifsF || !ElseF || !IfSpF || ElifsF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "malformed ComptimeBaseIf"));
            }
            auto Cond = getExpr(CondF->Value, false);
            auto Then = decComptimeBaseBranch(ThenF->Value);
            auto IfSp = decSpan(IfSpF->Value);
            if (!Cond || !Then || !IfSp)
            {
                return std::unexpected(makeAstError(Cb, "invalid ComptimeBaseIf subfields"));
            }
            std::vector<frontend::ast::ComptimeBaseElifBranch> Elifs;
            for (const auto& EA : ElifsF->Value.asSequence())
            {
                if (EA.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeBaseElifBranch"));
                }
                const auto* EC = findField(EA.asRecord(), "Condition");
                const auto* EB = findField(EA.asRecord(), "Branch");
                const auto* ES = findField(EA.asRecord(), "Span");
                if (!EC || !EB || !ES)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeBaseElifBranch fields"));
                }
                auto DecC = getExpr(EC->Value, false);
                auto DecB = decComptimeBaseBranch(EB->Value);
                auto DecS = decSpan(ES->Value);
                if (!DecC || !DecB || !DecS)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeBaseElifBranch subfields"));
                }
                Elifs.push_back({*DecC, *DecB, *DecS});
            }
            std::optional<frontend::ast::ComptimeBaseBranch> ElseBr;
            if (ElseF->Value.Tag != AtomTag::Null)
            {
                auto EB = decComptimeBaseBranch(ElseF->Value);
                if (!EB)
                {
                    return std::unexpected(std::move(EB.error()));
                }
                ElseBr = *EB;
            }
            auto* CIfPtr = AstCtx.make<frontend::ast::ComptimeBaseIf>(*Cond, *Then, AstCtx.copySpan(Elifs), ElseBr, *IfSp);
            return frontend::ast::BaseItem{CIfPtr, Sp};
        }

        std::expected<frontend::ast::BaseItem, MetaError> AstDecoderContext::decBaseItem(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected BaseItem record"));
            }
            return decBaseItemFields(A.asRecord(), {});
        }

        std::expected<std::span<const frontend::ast::TypeSegmentSuffix>, MetaError> AstDecoderContext::decSuffixes(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "expected Suffixes sequence"));
            }
            std::vector<frontend::ast::TypeSegmentSuffix> Vec;
            for (const auto& SA : A.asSequence())
            {
                if (SA.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeAstError(Cb, "malformed TypeSegmentSuffix"));
                }
                const auto* IsGF = findField(SA.asRecord(), "IsGenericArgs");
                const auto* SpF = findField(SA.asRecord(), "Span");
                if (!IsGF || !SpF || IsGF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed TypeSegmentSuffix fields"));
                }
                auto Sp = decSpan(SpF->Value);
                if (!Sp)
                {
                    return std::unexpected(std::move(Sp.error()));
                }
                if (IsGF->Value.asBool())
                {
                    const auto* GAF = findField(SA.asRecord(), "GenericArgs");
                    if (!GAF || GAF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "missing GenericArgs"));
                    }
                    std::vector<frontend::ast::GenericArg> Args;
                    for (const auto& GA : GAF->Value.asSequence())
                    {
                        auto Arg = decArg(GA);
                        if (!Arg)
                        {
                            return std::unexpected(std::move(Arg.error()));
                        }
                        Args.push_back(*Arg);
                    }
                    Vec.push_back({AstCtx.copySpan(Args), *Sp});
                }
                else
                {
                    const auto* PIF = findField(SA.asRecord(), "PackIndex");
                    auto PI = PIF ? getExpr(PIF->Value, false) : std::unexpected(makeAstError(Cb, "missing PackIndex"));
                    if (!PI)
                    {
                        return std::unexpected(std::move(PI.error()));
                    }
                    Vec.push_back({*PI, *Sp});
                }
            }
            return AstCtx.copySpan(Vec);
        }

        std::expected<std::span<const frontend::ast::TypeSegment>, MetaError> AstDecoderContext::decTypeSegments(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "expected TypeSegments sequence"));
            }
            std::vector<frontend::ast::TypeSegment> Segs;
            for (const auto& SA : A.asSequence())
            {
                if (SA.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeAstError(Cb, "malformed TypeSegment"));
                }
                const auto* IsSpF = findField(SA.asRecord(), "IsSplice");
                const auto* SufF = findField(SA.asRecord(), "Suffixes");
                const auto* SpF = findField(SA.asRecord(), "Span");
                if (!IsSpF || !SufF || !SpF || IsSpF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed TypeSegment fields"));
                }
                auto Suf = decSuffixes(SufF->Value);
                auto Sp = decSpan(SpF->Value);
                if (!Suf || !Sp)
                {
                    return std::unexpected(!Suf ? std::move(Suf.error()) : std::move(Sp.error()));
                }
                if (IsSpF->Value.asBool())
                {
                    const auto* SF = findField(SA.asRecord(), "Splice");
                    auto E = SF ? getExpr(SF->Value, false) : std::unexpected(makeAstError(Cb, "missing Splice"));
                    if (!E || !frontend::ast::isa<frontend::ast::SpliceExpr>(*E))
                    {
                        return std::unexpected(makeAstError(Cb, "invalid SpliceExpr in TypeSegment"));
                    }
                    Segs.push_back({frontend::ast::cast<frontend::ast::SpliceExpr>(*E), *Suf, *Sp});
                }
                else
                {
                    const auto* NF = findField(SA.asRecord(), "Name");
                    auto DN = NF ? decDeclName(NF->Value) : std::unexpected(makeAstError(Cb, "missing Name in TypeSegment"));
                    if (!DN)
                    {
                        return std::unexpected(std::move(DN.error()));
                    }
                    Segs.push_back({*DN, *Suf, *Sp});
                }
            }
            return AstCtx.copySpan(Segs);
        }

        std::expected<frontend::ast::QuoteToken, MetaError> AstDecoderContext::decQuoteToken(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected QuoteToken record"));
            }
            const auto* KindF = findField(A.asRecord(), "Kind");
            const auto* SpanF = findField(A.asRecord(), "Span");
            if (!KindF || !SpanF || KindF->Value.Tag != AtomTag::Enum)
            {
                return std::unexpected(makeAstError(Cb, "malformed QuoteToken"));
            }
            auto Sp = decSpan(SpanF->Value);
            if (!Sp)
            {
                return std::unexpected(std::move(Sp.error()));
            }
            const std::string_view K = KindF->Value.asEnum();
            if (K == "RawToken")
            {
                const auto* TKF = findField(A.asRecord(), "TokenKind");
                const auto* OrdF = findField(A.asRecord(), "PrePruneOrdinal");
                const auto* PKF = findField(A.asRecord(), "PayloadKind");
                if (!TKF || !OrdF || !PKF || TKF->Value.Tag != AtomTag::Enum || PKF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed RawToken"));
                }
                const auto TK = parseTokenKindWire(TKF->Value.asEnum());
                if (!TK)
                {
                    return std::unexpected(makeAstError(Cb, "unknown TokenKind in QuoteToken"));
                }
                frontend::ast::QuoteRawToken Raw{*TK, optOrdinal(OrdF->Value), std::monostate{}};
                const std::string_view PK = PKF->Value.asEnum();
                if (PK == "Name")
                {
                    const auto* NF = findField(A.asRecord(), "Name");
                    auto N = NF ? decName(NF->Value) : std::unexpected(makeAstError(Cb, "missing Name"));
                    if (!N)
                    {
                        return std::unexpected(std::move(N.error()));
                    }
                    Raw.Payload = *N;
                }
                else if (PK == "Numeric")
                {
                    const auto* BF = findField(A.asRecord(), "Base");
                    const auto* RF = findField(A.asRecord(), "Raw");
                    const auto Base = (BF && BF->Value.Tag == AtomTag::Enum) ? parseNumericBase(BF->Value.asEnum()) : std::nullopt;
                    auto RawStr = RF ? decBlobStr(RF->Value) : std::unexpected(makeAstError(Cb, "missing Raw"));
                    if (!Base || !RawStr)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed QuoteNumericPayload"));
                    }
                    Raw.Payload = frontend::ast::QuoteNumericPayload{*Base, *RawStr};
                }
                else if (PK == "String")
                {
                    const auto* MF = findField(A.asRecord(), "Mode");
                    const auto* DF = findField(A.asRecord(), "Decoded");
                    const auto Mode = (MF && MF->Value.Tag == AtomTag::Enum) ? parseStringMode(MF->Value.asEnum()) : std::nullopt;
                    auto DecStr = DF ? decBlobStr(DF->Value) : std::unexpected(makeAstError(Cb, "missing Decoded"));
                    if (!Mode || !DecStr)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed QuoteStringPayload"));
                    }
                    Raw.Payload = frontend::ast::QuoteStringPayload{*Mode, *DecStr};
                }
                else if (PK == "Char")
                {
                    const auto* VF = findField(A.asRecord(), "CharValue");
                    const auto* RF = findField(A.asRecord(), "CharRaw");
                    if (!VF || !RF || VF->Value.Tag != AtomTag::Unsigned || RF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed QuoteCharPayload"));
                    }
                    Raw.Payload = frontend::ast::QuoteCharPayload{static_cast<char32_t>(VF->Value.asUnsigned()), RF->Value.asBool()};
                }
                else if (PK != "None")
                {
                    return std::unexpected(makeAstError(Cb, "unknown QuoteRawToken PayloadKind"));
                }
                return frontend::ast::QuoteToken::makeRaw(*Sp, Raw);
            }
            if (K == "Splice" || K == "DynamicIdent" || K == "Substitution")
            {
                const auto* InnerF = findField(A.asRecord(), "Inner");
                const auto* DSpF = findField(A.asRecord(), "DollarSpan");
                const auto* SubF = findField(A.asRecord(), "Substitution");
                const auto* DynF = findField(A.asRecord(), "IsDynamicIdent");
                if (!InnerF || !DSpF || !SubF || !DynF || DynF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed QuotePlaceholderPayload"));
                }
                auto Inner = getExpr(InnerF->Value, true);
                auto DOrig = decOrigin(DSpF->Value, true);
                auto Sub = decSub(SubF->Value, DynF->Value.asBool());
                if (!Inner || !DOrig || !Sub)
                {
                    return std::unexpected(makeAstError(Cb, "invalid QuotePlaceholderPayload subfields"));
                }
                const auto QK = (K == "Splice") ? frontend::ast::QuoteTokenKind::Splice : (K == "DynamicIdent" ? frontend::ast::QuoteTokenKind::DynamicIdent : frontend::ast::QuoteTokenKind::Substitution);
                return frontend::ast::QuoteToken::makePlaceholder(QK, *Sp, {*Inner, DOrig->Span, DOrig->PrePruneOrdinal, *Sub, DynF->Value.asBool()});
            }
            if (K == "SpliceBraceGroup" || K == "EscapedSpliceGroup" || K == "DelimitedGroup")
            {
                const auto* OpenF = findField(A.asRecord(), "OpenOrigin");
                const auto* CloseF = findField(A.asRecord(), "CloseOrigin");
                const auto* DelimF = findField(A.asRecord(), "Delimiter");
                const auto* DolF = findField(A.asRecord(), "DollarCount");
                const auto* DynF = findField(A.asRecord(), "IsDynamicIdent");
                const auto* ChildF = findField(A.asRecord(), "Children");
                if (!OpenF || !CloseF || !DelimF || !DolF || !DynF || !ChildF || DelimF->Value.Tag != AtomTag::Enum || DolF->Value.Tag != AtomTag::Unsigned || DynF->Value.Tag != AtomTag::Bool || ChildF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed QuoteGroupPayload"));
                }
                auto Open = decOrigin(OpenF->Value, true);
                auto Close = decOrigin(CloseF->Value, true);
                const auto Delim = parseQuoteDelimWire(DelimF->Value.asEnum());
                if (!Open || !Close || !Delim)
                {
                    return std::unexpected(makeAstError(Cb, "invalid QuoteGroupPayload subfields"));
                }
                std::vector<frontend::ast::QuoteToken> Children;
                for (const auto& CA : ChildF->Value.asSequence())
                {
                    auto Child = decQuoteToken(CA);
                    if (!Child)
                    {
                        return std::unexpected(std::move(Child.error()));
                    }
                    Children.push_back(*Child);
                }
                const auto QK = (K == "SpliceBraceGroup") ? frontend::ast::QuoteTokenKind::SpliceBraceGroup : (K == "EscapedSpliceGroup" ? frontend::ast::QuoteTokenKind::EscapedSpliceGroup : frontend::ast::QuoteTokenKind::DelimitedGroup);
                return frontend::ast::QuoteToken::makeGroup(QK, *Sp, {AstCtx.copySpan(Children), Open->Span, Close->Span, Open->PrePruneOrdinal, Close->PrePruneOrdinal, static_cast<std::uint32_t>(DolF->Value.asUnsigned()), *Delim, DynF->Value.asBool()});
            }
            return std::unexpected(makeAstError(Cb, "unknown QuoteToken kind"));
        }

        std::expected<frontend::ast::DeclSpliceBranch, MetaError> AstDecoderContext::decDeclSpliceBranch(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected DeclSpliceBranch"));
            }
            const auto* IsSpF = findField(A.asRecord(), "IsSpliceDecl");
            const auto* SpF = findField(A.asRecord(), "Span");
            if (!IsSpF || !SpF || IsSpF->Value.Tag != AtomTag::Bool)
            {
                return std::unexpected(makeAstError(Cb, "malformed DeclSpliceBranch"));
            }
            auto Sp = decSpan(SpF->Value);
            if (!Sp)
            {
                return std::unexpected(std::move(Sp.error()));
            }
            if (IsSpF->Value.asBool())
            {
                const auto* SF = findField(A.asRecord(), "SpliceDecl");
                auto D = SF ? getDecl(SF->Value, false) : std::unexpected(makeAstError(Cb, "missing SpliceDecl"));
                if (!D || !frontend::ast::isa<frontend::ast::SpliceDecl>(*D))
                {
                    return std::unexpected(makeAstError(Cb, "invalid SpliceDecl"));
                }
                return frontend::ast::DeclSpliceBranch{frontend::ast::cast<frontend::ast::SpliceDecl>(*D), *Sp};
            }
            const auto* DF = findField(A.asRecord(), "Decls");
            if (!DF || DF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeAstError(Cb, "missing Decls in DeclSpliceBranch"));
            }
            std::vector<const frontend::ast::Decl*> Decls;
            for (const auto& DA : DF->Value.asSequence())
            {
                auto D = getDecl(DA, false);
                if (!D)
                {
                    return std::unexpected(std::move(D.error()));
                }
                Decls.push_back(*D);
            }
            return frontend::ast::DeclSpliceBranch{AstCtx.copySpan(Decls), *Sp};
        }

        std::expected<frontend::ast::ComptimeStmtBranch, MetaError> AstDecoderContext::decComptimeStmtBranch(const WireAtom& A) const
        {
            if (A.Tag != AtomTag::Record)
            {
                return std::unexpected(makeAstError(Cb, "expected ComptimeStmtBranch"));
            }
            const auto* KindF = findField(A.asRecord(), "Kind");
            const auto* NodeF = findField(A.asRecord(), "Node");
            const auto* SpF = findField(A.asRecord(), "Span");
            if (!KindF || !NodeF || !SpF || KindF->Value.Tag != AtomTag::Enum)
            {
                return std::unexpected(makeAstError(Cb, "malformed ComptimeStmtBranch"));
            }
            auto Sp = decSpan(SpF->Value);
            if (!Sp)
            {
                return std::unexpected(std::move(Sp.error()));
            }
            if (KindF->Value.asEnum() == "Block")
            {
                auto B = getBlock(NodeF->Value, false);
                if (!B)
                {
                    return std::unexpected(std::move(B.error()));
                }
                return frontend::ast::ComptimeStmtBranch{*B, *Sp};
            }
            if (KindF->Value.asEnum() == "SpliceBlock")
            {
                auto S = getStmt(NodeF->Value, false);
                if (!S || !frontend::ast::isa<frontend::ast::SpliceBlockStmt>(*S))
                {
                    return std::unexpected(makeAstError(Cb, "invalid SpliceBlockStmt"));
                }
                return frontend::ast::ComptimeStmtBranch{frontend::ast::cast<frontend::ast::SpliceBlockStmt>(*S), *Sp};
            }
            if (KindF->Value.asEnum() == "SpliceDecl")
            {
                auto D = getDecl(NodeF->Value, false);
                if (!D || !frontend::ast::isa<frontend::ast::SpliceDecl>(*D))
                {
                    return std::unexpected(makeAstError(Cb, "invalid SpliceDecl"));
                }
                return frontend::ast::ComptimeStmtBranch{frontend::ast::cast<frontend::ast::SpliceDecl>(*D), *Sp};
            }
            return std::unexpected(makeAstError(Cb, "unknown ComptimeStmtBranch Kind"));
        }
    } // namespace ast_detail

    using namespace ast_detail;

    std::expected<std::uint32_t, MetaError> encodeAstAttrItem(const frontend::ast::AttrItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
    {
        auto PathAtom = encodeMetaPathAtom(Item.Path, Source, Table, Cb);
        if (!PathAtom)
        {
            return std::unexpected(std::move(PathAtom.error()));
        }
        std::vector<WireField> F;
        if (Item.Args)
        {
            std::vector<WireAtom> Args;
            for (const auto& A : *Item.Args)
            {
                auto Enc = encodeArgumentAtom(A, Source, Table, Cb);
                if (!Enc)
                {
                    return std::unexpected(std::move(Enc.error()));
                }
                Args.push_back(std::move(*Enc));
            }
            F.push_back({"Args", WireAtom::makeSequence(std::move(Args))});
            F.push_back({"HasArgs", WireAtom::makeBool(true)});
        }
        else
        {
            F.push_back({"Args", WireAtom::makeSequence({})});
            F.push_back({"HasArgs", WireAtom::makeBool(false)});
        }
        F.push_back({"Path", std::move(*PathAtom)});
        const std::uint32_t Ord = static_cast<std::uint32_t>(Table.Nodes.size());
        Table.Nodes.push_back({"AttrItem", Cb.InternTokenOrigin(Source, Item.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal), std::move(F)});
        return Ord;
    }

    std::expected<std::uint32_t, MetaError> encodeAstBaseItem(const frontend::ast::BaseItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
    {
        auto Rec = encodeBaseItemRecord(Item, Source, Table, Cb);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        const std::uint32_t Ord = static_cast<std::uint32_t>(Table.Nodes.size());
        Table.Nodes.push_back({"BaseItem", Cb.InternTokenOrigin(Source, Item.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal), std::move(Rec->mutableRecord())});
        return Ord;
    }

    // ---- AST Post-Order Decoder ----

    std::expected<DecodedAstTable, MetaError> decodeAstNodeTable(std::span<const WireNode> Nodes, frontend::ast::ASTContext& AstCtx, const AstDecodeCallbacks& Cb)
    {
        DecodedAstTable Out;
        Out.Decls.assign(Nodes.size(), nullptr);
        Out.Stmts.assign(Nodes.size(), nullptr);
        Out.Exprs.assign(Nodes.size(), nullptr);
        Out.Types.assign(Nodes.size(), nullptr);
        Out.AttrItems.assign(Nodes.size(), nullptr);
        Out.BaseItems.assign(Nodes.size(), nullptr);
        Out.Kinds.reserve(Nodes.size());

        AstDecoderContext Ctx{AstCtx, Cb, Out, 0U};

        for (std::uint32_t I = 0U; I < Nodes.size(); ++I)
        {
            Ctx.CurrentIdx = I;
            const auto& Node = Nodes[I];
            Out.Kinds.push_back(Node.KindName);
            auto NodeOrig = Cb.DecodeTokenOrigin(Node.OriginRef);
            if (!NodeOrig)
            {
                return std::unexpected(std::move(NodeOrig.error()));
            }
            const core::SourceRange Span = NodeOrig->Span;
            const auto& F = Node.Fields;
            const std::string_view K = Node.KindName;

            std::expected<bool, MetaError> Handled = false;
            if (K.ends_with("Type"))
            {
                Handled = decodeAstTypeNode(Ctx, K, F, Span);
            }
            else if (K.ends_with("Expr"))
            {
                Handled = decodeAstExprNode(Ctx, K, F, Span);
            }
            else if (K.ends_with("Stmt"))
            {
                Handled = decodeAstStmtNode(Ctx, K, F, Span);
            }
            else if (K.ends_with("Decl") || K.starts_with("ComptimeDecl"))
            {
                Handled = decodeAstDeclNode(Ctx, K, F, Span);
            }
            else
            {
                if (K == "AttrItem")
                {
                    auto Item = Ctx.decAttrItemFields(F, Span);
                    if (!Item)
                    {
                        return std::unexpected(std::move(Item.error()));
                    }
                    Out.AttrItems[I] = AstCtx.make<frontend::ast::AttrItem>(*Item);
                }
                else if (K == "BaseItem")
                {
                    auto Item = Ctx.decBaseItemFields(F, Span);
                    if (!Item)
                    {
                        return std::unexpected(std::move(Item.error()));
                    }
                    Out.BaseItems[I] = AstCtx.make<frontend::ast::BaseItem>(*Item);
                }
                else
                {
                    Handled = false;
                }
                if (Out.AttrItems[I] != nullptr || Out.BaseItems[I] != nullptr)
                {
                    Handled = true;
                }
            }
            if (!Handled)
            {
                return std::unexpected(std::move(Handled.error()));
            }
            if (!*Handled)
            {
                return std::unexpected(makeAstError(Cb, "unknown AST node kind '" + Node.KindName + "'"));
            }
        }
        return Out;
    }

    void writeQuoteTokenTree(RecordPayloadWriter& Out, std::span<const frontend::ast::QuoteToken> Tokens, core::SourceId DefaultSource, const QuoteTokenEncodeCallbacks& Cb)
    {
        struct WriteFrame
        {
                std::span<const frontend::ast::QuoteToken> Slice;
                std::size_t Index = 0U;
        };

        Out.writeULEB32(static_cast<std::uint32_t>(Tokens.size()));
        std::vector<WriteFrame> Stack;
        if (!Tokens.empty())
        {
            Stack.push_back({Tokens, 0U});
        }
        while (!Stack.empty())
        {
            auto& Top = Stack.back();
            if (Top.Index >= Top.Slice.size())
            {
                Stack.pop_back();
                continue;
            }
            const frontend::ast::QuoteToken& Tok = Top.Slice[Top.Index++];
            const std::uint32_t PreOrd = Tok.raw() ? Tok.raw()->PrePruneOrdinal : (Tok.placeholder() ? Tok.placeholder()->PrePruneOrdinal : frontend::tokenizer::Token::InvalidPrePruneOrdinal);
            Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Tok.span(), PreOrd));
            switch (Tok.kind())
            {
            case frontend::ast::QuoteTokenKind::RawToken:
                {
                    const auto& Raw = *Tok.raw();
                    Out.writeFramedString("RawToken");
                    Out.writeFramedString(tokenKindWireName(Raw.Kind));
                    if (const auto* N = std::get_if<core::Name>(&Raw.Payload))
                    {
                        Out.writeFramedString("Ident");
                        Out.writeLocalRef(Cb.InternString(core::NamePool::instance().text(*N)));
                    }
                    else if (const auto* Num = std::get_if<frontend::ast::QuoteNumericPayload>(&Raw.Payload))
                    {
                        Out.writeFramedString("Numeric");
                        Out.writeFramedString(numericBaseName(Num->Base));
                        Out.writeLocalRef(Cb.InternBlob(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Num->Raw.data()), Num->Raw.size())));
                    }
                    else if (const auto* Str = std::get_if<frontend::ast::QuoteStringPayload>(&Raw.Payload))
                    {
                        Out.writeFramedString("String");
                        Out.writeFramedString(stringModeName(Str->Mode));
                        Out.writeLocalRef(Cb.InternBlob(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Str->Decoded.data()), Str->Decoded.size())));
                    }
                    else if (const auto* Ch = std::get_if<frontend::ast::QuoteCharPayload>(&Raw.Payload))
                    {
                        Out.writeFramedString("Char");
                        Out.writeULEB32(static_cast<std::uint32_t>(Ch->Value));
                        Out.writeBool(Ch->Raw);
                    }
                    else
                    {
                        Out.writeFramedString("None");
                    }
                    break;
                }
            case frontend::ast::QuoteTokenKind::DelimitedGroup:
                {
                    const auto& Grp = *Tok.group();
                    Out.writeFramedString("Group");
                    Out.writeFramedString(quoteDelimWireName(Grp.Delimiter));
                    Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Grp.OpenSpan, Grp.OpenPrePruneOrdinal));
                    Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Grp.CloseSpan, Grp.ClosePrePruneOrdinal));
                    Out.writeULEB32(static_cast<std::uint32_t>(Grp.Children.size()));
                    if (!Grp.Children.empty())
                    {
                        Stack.push_back({Grp.Children, 0U});
                    }
                    break;
                }
            case frontend::ast::QuoteTokenKind::SpliceBraceGroup:
                {
                    const auto& Grp = *Tok.group();
                    Out.writeFramedString("SpliceBraceGroup");
                    Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Grp.OpenSpan, Grp.OpenPrePruneOrdinal));
                    Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Grp.CloseSpan, Grp.ClosePrePruneOrdinal));
                    Out.writeULEB32(static_cast<std::uint32_t>(Grp.Children.size()));
                    if (!Grp.Children.empty())
                    {
                        Stack.push_back({Grp.Children, 0U});
                    }
                    break;
                }
            case frontend::ast::QuoteTokenKind::EscapedSpliceGroup:
                {
                    const auto& Grp = *Tok.group();
                    Out.writeFramedString("EscapedSpliceGroup");
                    Out.writeFramedString(quoteDelimWireName(Grp.Delimiter));
                    Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Grp.OpenSpan, Grp.OpenPrePruneOrdinal));
                    Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Grp.CloseSpan, Grp.ClosePrePruneOrdinal));
                    Out.writeULEB32(Grp.DollarCount);
                    Out.writeBool(Grp.IsDynamicIdent);
                    Out.writeULEB32(static_cast<std::uint32_t>(Grp.Children.size()));
                    if (!Grp.Children.empty())
                    {
                        Stack.push_back({Grp.Children, 0U});
                    }
                    break;
                }
            case frontend::ast::QuoteTokenKind::Splice:
            case frontend::ast::QuoteTokenKind::DynamicIdent:
                {
                    const auto& Ph = *Tok.placeholder();
                    Out.writeFramedString(Tok.kind() == frontend::ast::QuoteTokenKind::Splice ? "Splice" : "DynamicIdent");
                    const std::uint32_t ExprIdx = Cb.RegisterInterpolationExpr ? Cb.RegisterInterpolationExpr(Ph.Inner) : 0U;
                    Out.writeULEB32(ExprIdx);
                    Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Ph.DollarSpan, Ph.PrePruneOrdinal));
                    break;
                }
            case frontend::ast::QuoteTokenKind::Substitution:
                {
                    const auto& Ph = *Tok.placeholder();
                    Out.writeFramedString("Substitution");
                    const auto Resolved = Cb.ResolveSubstitution ? Cb.ResolveSubstitution(Ph.Substitution) : std::nullopt;
                    const std::array<std::uint8_t, 16> ZeroUuid{};
                    Out.writeUuid(Resolved ? Resolved->OriginBuildUuid : ZeroUuid);
                    Out.writeLocalRef(Resolved ? Resolved->Ref : LocalRef::null());
                    Out.writeBool(Ph.IsDynamicIdent);
                    Out.writeLocalRef(Cb.InternTokenOrigin(DefaultSource, Ph.DollarSpan, Ph.PrePruneOrdinal));
                    break;
                }
            }
        }
    }

    std::expected<std::vector<frontend::ast::QuoteToken>, MetaError> readQuoteTokenTree(RecordPayloadReader& In, frontend::ast::ASTContext& AstCtx, const QuoteTokenDecodeCallbacks& Cb, bool AllowPlaceholders)
    {
        auto MakeErr = [&](std::string Msg)
        {
            return makeWireError(Cb.ArtifactPath, std::move(Msg), Cb.Section, Cb.RecordIndex, In.cursor());
        };
        auto DecodeOrig = [&](LocalRef R) -> std::expected<frontend::ast::TokenOrigin, MetaError>
        {
            if (R.isNull())
            {
                return frontend::ast::TokenOrigin{};
            }
            if (!R.isValid())
            {
                return std::unexpected(MakeErr("invalid TokenOrigin ref in QuotePart"));
            }
            return Cb.DecodeTokenOrigin(R);
        };

        std::uint32_t RootCount = 0U;
        if (!In.readULEB32(RootCount) || static_cast<std::uint64_t>(RootCount) * 8ULL > In.remaining())
        {
            return std::unexpected(MakeErr("invalid root QuotePart count"));
        }

        struct GroupFrame
        {
                bool IsRoot = false;
                frontend::ast::QuoteTokenKind Kind = frontend::ast::QuoteTokenKind::DelimitedGroup;
                core::SourceRange Span;
                frontend::ast::QuoteGroupPayload Payload;
                std::uint32_t Remaining = 0U;
                std::vector<frontend::ast::QuoteToken> Children;
        };

        std::vector<GroupFrame> Stack;
        std::uint64_t ReservedTailBytes = 0ULL;
        constexpr std::uint64_t MinBytesPerPart = 8ULL;

        GroupFrame Root;
        Root.IsRoot = true;
        Root.Remaining = RootCount;
        Root.Children.reserve(std::min<std::uint32_t>(RootCount, 4096U));
        if (RootCount == 0U)
        {
            return Root.Children;
        }
        ReservedTailBytes = static_cast<std::uint64_t>(RootCount - 1U) * MinBytesPerPart;
        Stack.push_back(std::move(Root));

        auto CommitPart = [&](frontend::ast::QuoteToken Tok) -> std::optional<std::vector<frontend::ast::QuoteToken>>
        {
            for (;;)
            {
                auto& Top = Stack.back();
                Top.Children.push_back(Tok);
                --Top.Remaining;
                if (Top.Remaining > 0U)
                {
                    ReservedTailBytes -= MinBytesPerPart;
                    return std::nullopt;
                }
                if (Top.IsRoot)
                {
                    return std::move(Top.Children);
                }
                Top.Payload.Children = AstCtx.copySpan(Top.Children);
                Tok = frontend::ast::QuoteToken::makeGroup(Top.Kind, Top.Span, Top.Payload);
                Stack.pop_back();
            }
        };

        for (;;)
        {
            LocalRef OrigRef;
            std::string Branch;
            if (!In.readLocalRef(OrigRef) || !OrigRef.isWellFormed() || !In.readFramedString(Branch))
            {
                return std::unexpected(MakeErr("malformed QuotePart header"));
            }
            auto Orig = DecodeOrig(OrigRef);
            if (!Orig)
            {
                return std::unexpected(std::move(Orig.error()));
            }
            if (Branch == "RawToken")
            {
                std::string TokKindStr;
                std::string PayloadKind;
                if (!In.readFramedString(TokKindStr) || !In.readFramedString(PayloadKind))
                {
                    return std::unexpected(MakeErr("malformed RawToken QuotePart"));
                }
                const auto TokKind = parseTokenKindWire(TokKindStr);
                if (!TokKind)
                {
                    return std::unexpected(MakeErr("unknown TokenKind '" + TokKindStr + "' in QuotePart"));
                }
                frontend::ast::QuoteRawToken Raw;
                Raw.Kind = *TokKind;
                Raw.PrePruneOrdinal = Orig->PrePruneOrdinal;
                if (PayloadKind == "Ident")
                {
                    LocalRef NRef;
                    if (!In.readLocalRef(NRef) || !NRef.isValid())
                    {
                        return std::unexpected(MakeErr("invalid Ident ref in RawToken QuotePart"));
                    }
                    auto NStr = Cb.ReadString(NRef);
                    if (!NStr)
                    {
                        return std::unexpected(std::move(NStr.error()));
                    }
                    Raw.Payload = core::NamePool::instance().intern(*NStr);
                }
                else if (PayloadKind == "Numeric")
                {
                    std::string BaseStr;
                    LocalRef BlobRef;
                    if (!In.readFramedString(BaseStr) || !In.readLocalRef(BlobRef) || !BlobRef.isValid())
                    {
                        return std::unexpected(MakeErr("malformed Numeric payload in RawToken QuotePart"));
                    }
                    const auto Base = parseNumericBase(BaseStr);
                    auto Bytes = Cb.ReadBlob(BlobRef);
                    if (!Base || !Bytes)
                    {
                        return std::unexpected(!Bytes ? std::move(Bytes.error()) : MakeErr("unknown NumericBase in QuotePart"));
                    }
                    Raw.Payload = frontend::ast::QuoteNumericPayload{*Base, AstCtx.copyString(std::string_view(reinterpret_cast<const char*>(Bytes->data()), Bytes->size()))};
                }
                else if (PayloadKind == "String")
                {
                    std::string ModeStr;
                    LocalRef BlobRef;
                    if (!In.readFramedString(ModeStr) || !In.readLocalRef(BlobRef) || !BlobRef.isValid())
                    {
                        return std::unexpected(MakeErr("malformed String payload in RawToken QuotePart"));
                    }
                    const auto Mode = parseStringMode(ModeStr);
                    auto Bytes = Cb.ReadBlob(BlobRef);
                    if (!Mode || !Bytes)
                    {
                        return std::unexpected(!Bytes ? std::move(Bytes.error()) : MakeErr("unknown StringMode in QuotePart"));
                    }
                    Raw.Payload = frontend::ast::QuoteStringPayload{*Mode, AstCtx.copyString(std::string_view(reinterpret_cast<const char*>(Bytes->data()), Bytes->size()))};
                }
                else if (PayloadKind == "Char")
                {
                    std::uint32_t Cp = 0U;
                    bool IsRaw = false;
                    if (!In.readULEB32(Cp) || !In.readBool(IsRaw))
                    {
                        return std::unexpected(MakeErr("malformed Char payload in RawToken QuotePart"));
                    }
                    Raw.Payload = frontend::ast::QuoteCharPayload{static_cast<char32_t>(Cp), IsRaw};
                }
                else if (PayloadKind != "None")
                {
                    return std::unexpected(MakeErr("unknown RawToken payload kind '" + PayloadKind + "'"));
                }
                if (auto Done = CommitPart(frontend::ast::QuoteToken::makeRaw(Orig->Span, Raw)))
                {
                    return std::move(*Done);
                }
            }
            else if (Branch == "Group" || Branch == "SpliceBraceGroup" || Branch == "EscapedSpliceGroup")
            {
                frontend::ast::QuoteGroupPayload Grp;
                frontend::ast::QuoteTokenKind GrpKind = frontend::ast::QuoteTokenKind::DelimitedGroup;
                if (Branch == "Group")
                {
                    std::string DelimStr;
                    if (!In.readFramedString(DelimStr))
                    {
                        return std::unexpected(MakeErr("missing Delimiter in Group QuotePart"));
                    }
                    const auto D = parseQuoteDelimWire(DelimStr);
                    if (!D)
                    {
                        return std::unexpected(MakeErr("unknown QuoteDelimiterKind '" + DelimStr + "'"));
                    }
                    Grp.Delimiter = *D;
                    GrpKind = frontend::ast::QuoteTokenKind::DelimitedGroup;
                }
                else if (Branch == "SpliceBraceGroup")
                {
                    Grp.Delimiter = frontend::ast::QuoteDelimiterKind::Brace;
                    GrpKind = frontend::ast::QuoteTokenKind::SpliceBraceGroup;
                }
                else
                {
                    std::string DelimStr;
                    if (!In.readFramedString(DelimStr))
                    {
                        return std::unexpected(MakeErr("missing Delimiter in EscapedSpliceGroup QuotePart"));
                    }
                    const auto D = parseQuoteDelimWire(DelimStr);
                    if (!D)
                    {
                        return std::unexpected(MakeErr("unknown QuoteDelimiterKind '" + DelimStr + "'"));
                    }
                    Grp.Delimiter = *D;
                    GrpKind = frontend::ast::QuoteTokenKind::EscapedSpliceGroup;
                }
                LocalRef OpenRef;
                LocalRef CloseRef;
                if (!In.readLocalRef(OpenRef) || !OpenRef.isWellFormed() || !In.readLocalRef(CloseRef) || !CloseRef.isWellFormed())
                {
                    return std::unexpected(MakeErr("malformed open/close origins in Group QuotePart"));
                }
                auto OpenOrig = DecodeOrig(OpenRef);
                auto CloseOrig = DecodeOrig(CloseRef);
                if (!OpenOrig || !CloseOrig)
                {
                    return std::unexpected(!OpenOrig ? std::move(OpenOrig.error()) : std::move(CloseOrig.error()));
                }
                Grp.OpenSpan = OpenOrig->Span;
                Grp.OpenPrePruneOrdinal = OpenOrig->PrePruneOrdinal;
                Grp.CloseSpan = CloseOrig->Span;
                Grp.ClosePrePruneOrdinal = CloseOrig->PrePruneOrdinal;
                if (Branch == "EscapedSpliceGroup")
                {
                    if (!In.readULEB32(Grp.DollarCount) || !In.readBool(Grp.IsDynamicIdent))
                    {
                        return std::unexpected(MakeErr("malformed EscapedSpliceGroup metadata"));
                    }
                }
                std::uint32_t ChildCount = 0U;
                const bool CountOk = In.readULEB32(ChildCount);
                const std::uint64_t Needed = static_cast<std::uint64_t>(ChildCount) * MinBytesPerPart;
                if (!CountOk || Needed > In.remaining() || In.remaining() - Needed < ReservedTailBytes)
                {
                    return std::unexpected(MakeErr("QuotePart group child count exceeds remaining bytes"));
                }
                if (ChildCount == 0U)
                {
                    if (auto Done = CommitPart(frontend::ast::QuoteToken::makeGroup(GrpKind, Orig->Span, Grp)))
                    {
                        return std::move(*Done);
                    }
                    continue;
                }
                GroupFrame ChildFrame;
                ChildFrame.IsRoot = false;
                ChildFrame.Kind = GrpKind;
                ChildFrame.Span = Orig->Span;
                ChildFrame.Payload = Grp;
                ChildFrame.Remaining = ChildCount;
                ChildFrame.Children.reserve(std::min<std::uint32_t>(ChildCount, 4096U));
                ReservedTailBytes += static_cast<std::uint64_t>(ChildCount - 1U) * MinBytesPerPart;
                Stack.push_back(std::move(ChildFrame));
            }
            else if (Branch == "Splice" || Branch == "DynamicIdent")
            {
                if (!AllowPlaceholders)
                {
                    return std::unexpected(MakeErr("unescaped Splice/DynamicIdent placeholder is forbidden inside ConstructedCodeFragment"));
                }
                std::uint32_t ExprIdx = 0U;
                LocalRef DollarOrigRef;
                if (!In.readULEB32(ExprIdx) || !In.readLocalRef(DollarOrigRef) || !DollarOrigRef.isWellFormed())
                {
                    return std::unexpected(MakeErr("malformed Splice/DynamicIdent QuotePart"));
                }
                auto DollarOrig = DecodeOrig(DollarOrigRef);
                if (!DollarOrig)
                {
                    return std::unexpected(std::move(DollarOrig.error()));
                }
                const frontend::ast::Expr* InnerExpr = Cb.ResolveInterpolationExpr ? Cb.ResolveInterpolationExpr(ExprIdx) : nullptr;
                if (InnerExpr == nullptr)
                {
                    return std::unexpected(MakeErr("out-of-range interpolation expression index in QuoteTemplate"));
                }
                const bool IsDyn = (Branch == "DynamicIdent");
                const auto QK = IsDyn ? frontend::ast::QuoteTokenKind::DynamicIdent : frontend::ast::QuoteTokenKind::Splice;
                if (auto Done = CommitPart(frontend::ast::QuoteToken::makePlaceholder(QK, Orig->Span, {InnerExpr, DollarOrig->Span, DollarOrig->PrePruneOrdinal, {}, IsDyn})))
                {
                    return std::move(*Done);
                }
            }
            else if (Branch == "Substitution")
            {
                std::array<std::uint8_t, 16> OrigUuid{};
                LocalRef SubRef;
                bool IsDyn = false;
                LocalRef DollarOrigRef;
                if (!In.readUuid(OrigUuid) || !In.readLocalRef(SubRef) || !SubRef.isValid() || !In.readBool(IsDyn) || !In.readLocalRef(DollarOrigRef) || !DollarOrigRef.isWellFormed())
                {
                    return std::unexpected(MakeErr("malformed Substitution QuotePart"));
                }
                auto DollarOrig = DecodeOrig(DollarOrigRef);
                if (!DollarOrig)
                {
                    return std::unexpected(std::move(DollarOrig.error()));
                }
                if (!Cb.DecodeSubstitution)
                {
                    return std::unexpected(MakeErr("missing DecodeSubstitution callback for Substitution QuotePart"));
                }
                auto Sub = Cb.DecodeSubstitution(OrigUuid, SubRef, IsDyn);
                if (!Sub)
                {
                    return std::unexpected(std::move(Sub.error()));
                }
                if (auto Done = CommitPart(frontend::ast::QuoteToken::makePlaceholder(frontend::ast::QuoteTokenKind::Substitution, Orig->Span, {nullptr, DollarOrig->Span, DollarOrig->PrePruneOrdinal, *Sub, IsDyn})))
                {
                    return std::move(*Done);
                }
            }
            else
            {
                return std::unexpected(MakeErr("unknown QuotePart branch '" + Branch + "'"));
            }
        }
    }
} // namespace ink::inkmeta::wire
