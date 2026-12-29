#include "wire_codec.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <limits>
#include <unordered_map>

namespace ink::inkmeta::wire
{
    namespace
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

        const WireField* findAstField(std::span<const WireField> Fields, std::string_view Name) noexcept
        {
            const auto It = std::lower_bound(Fields.begin(), Fields.end(), Name, [](const WireField& Entry, std::string_view Key)
                                             {
                                                 return Entry.Name < Key;
                                             });
            return (It != Fields.end() && It->Name == Name) ? &(*It) : nullptr;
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
    } // namespace

    std::expected<std::uint32_t, MetaError> encodeAstType(const frontend::ast::TypeNode* Node, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
    {
        if (Node == nullptr)
        {
            return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "null AST TypeNode", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
        }
        if (const auto It = Table.PointerToOrdinal.find(Node); It != Table.PointerToOrdinal.end())
        {
            return It->second;
        }
        std::vector<WireField> F;
        std::string KindName;
        switch (Node->getKind())
        {
        case frontend::ast::TypeKind::Pointer:
            {
                KindName = "PointerType";
                const auto* T = static_cast<const frontend::ast::PointerType*>(Node);
                auto InnerOrd = encodeAstType(T->Inner, Source, Table, Cb);
                if (!InnerOrd)
                {
                    return std::unexpected(std::move(InnerOrd.error()));
                }
                F.push_back({"Inner", WireAtom::makeNodeOrdinal(*InnerOrd)});
                F.push_back({"IsConst", WireAtom::makeBool(T->IsConst)});
                F.push_back({"PrefixSpan", makeSpanOriginAtom(Source, T->PrefixSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                break;
            }
        case frontend::ast::TypeKind::Reference:
            {
                KindName = "ReferenceType";
                const auto* T = static_cast<const frontend::ast::ReferenceType*>(Node);
                auto InnerOrd = encodeAstType(T->Inner, Source, Table, Cb);
                if (!InnerOrd)
                {
                    return std::unexpected(std::move(InnerOrd.error()));
                }
                F.push_back({"Inner", WireAtom::makeNodeOrdinal(*InnerOrd)});
                F.push_back({"IsConst", WireAtom::makeBool(T->IsConst)});
                F.push_back({"PrefixSpan", makeSpanOriginAtom(Source, T->PrefixSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                break;
            }
        case frontend::ast::TypeKind::Named:
            {
                KindName = "NamedType";
                const auto* T = static_cast<const frontend::ast::NamedType*>(Node);
                auto Segs = encodeTypeSegmentsSeq(T->Segments, Source, Table, Cb);
                if (!Segs)
                {
                    return std::unexpected(std::move(Segs.error()));
                }
                F.push_back({"Segments", std::move(*Segs)});
                break;
            }
        case frontend::ast::TypeKind::Func:
            {
                KindName = "FuncType";
                const auto* T = static_cast<const frontend::ast::FuncType*>(Node);
                auto Attrs = encodeAttributesSeq(T->Attributes, Source, Table, Cb);
                if (!Attrs)
                {
                    return std::unexpected(std::move(Attrs.error()));
                }
                std::vector<WireAtom> Params;
                for (const auto& P : T->Params)
                {
                    auto PA = encodeBaseTypeRecord(P, Source, Table, Cb);
                    if (!PA)
                    {
                        return std::unexpected(std::move(PA.error()));
                    }
                    Params.push_back(std::move(*PA));
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"HasCVariadic", WireAtom::makeBool(T->HasCVariadic)});
                F.push_back({"Params", WireAtom::makeSequence(std::move(Params))});
                if (T->ReturnType != nullptr)
                {
                    auto RetOrd = encodeAstType(T->ReturnType, Source, Table, Cb);
                    if (!RetOrd)
                    {
                        return std::unexpected(std::move(RetOrd.error()));
                    }
                    F.push_back({"ReturnType", WireAtom::makeNodeOrdinal(*RetOrd)});
                }
                else
                {
                    F.push_back({"ReturnType", WireAtom::makeNull()});
                }
                F.push_back({"Spelling", WireAtom::makeEnum(std::string(funcTypeSpellingName(T->Spelling)))});
                F.push_back({"VariadicSpan", makeSpanOriginAtom(Source, T->VariadicSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                break;
            }
        case frontend::ast::TypeKind::Paren:
            {
                KindName = "ParenType";
                const auto* T = static_cast<const frontend::ast::ParenType*>(Node);
                auto InnerOrd = encodeAstExpr(T->Inner, Source, Table, Cb);
                auto SufA = encodeTypeSegmentSuffixSeq(T->Suffixes, Source, Table, Cb);
                auto TailA = encodeTypeSegmentsSeq(T->TailSegments, Source, Table, Cb);
                if (!InnerOrd || !SufA || !TailA)
                {
                    return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "failed to encode ParenType", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
                }
                F.push_back({"Inner", WireAtom::makeNodeOrdinal(*InnerOrd)});
                F.push_back({"Suffixes", std::move(*SufA)});
                F.push_back({"TailSegments", std::move(*TailA)});
                break;
            }
        case frontend::ast::TypeKind::Error:
            KindName = "ErrorType";
            break;
        }

        const std::uint32_t Ord = static_cast<std::uint32_t>(Table.Nodes.size());
        Table.Nodes.push_back({std::move(KindName), Cb.InternTokenOrigin(Source, Node->getSourceRange(), frontend::tokenizer::Token::InvalidPrePruneOrdinal), std::move(F)});
        Table.PointerToOrdinal.emplace(Node, Ord);
        return Ord;
    }

    std::expected<std::uint32_t, MetaError> encodeAstExpr(const frontend::ast::Expr* Node, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
    {
        if (Node == nullptr)
        {
            return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "null AST Expr", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
        }
        if (const auto It = Table.PointerToOrdinal.find(Node); It != Table.PointerToOrdinal.end())
        {
            return It->second;
        }
        std::vector<WireField> F;
        std::string KindName;
        switch (Node->getKind())
        {
        case frontend::ast::ExprKind::IntegerLiteral:
            {
                KindName = "IntegerLiteralExpr";
                const auto* E = static_cast<const frontend::ast::IntegerLiteralExpr*>(Node);
                F.push_back({"Base", WireAtom::makeEnum(std::string(numericBaseName(E->Base)))});
                F.push_back({"RawText", makeBlobFromString(E->RawText, Cb)});
                break;
            }
        case frontend::ast::ExprKind::FloatLiteral:
            {
                KindName = "FloatLiteralExpr";
                const auto* E = static_cast<const frontend::ast::FloatLiteralExpr*>(Node);
                F.push_back({"RawText", makeBlobFromString(E->RawText, Cb)});
                break;
            }
        case frontend::ast::ExprKind::CharLiteral:
            {
                KindName = "CharLiteralExpr";
                const auto* E = static_cast<const frontend::ast::CharLiteralExpr*>(Node);
                F.push_back({"Raw", WireAtom::makeBool(E->Raw)});
                F.push_back({"Value", WireAtom::makeUnsigned(static_cast<std::uint64_t>(E->Value))});
                break;
            }
        case frontend::ast::ExprKind::StringLiteral:
            {
                KindName = "StringLiteralExpr";
                const auto* E = static_cast<const frontend::ast::StringLiteralExpr*>(Node);
                F.push_back({"Decoded", makeBlobFromString(E->Decoded, Cb)});
                F.push_back({"Mode", WireAtom::makeEnum(std::string(stringModeName(E->Mode)))});
                break;
            }
        case frontend::ast::ExprKind::BoolLiteral:
            {
                KindName = "BoolLiteralExpr";
                const auto* E = static_cast<const frontend::ast::BoolLiteralExpr*>(Node);
                F.push_back({"Value", WireAtom::makeBool(E->Value)});
                break;
            }
        case frontend::ast::ExprKind::NullptrLiteral:
            KindName = "NullptrLiteralExpr";
            break;
        case frontend::ast::ExprKind::Identifier:
            {
                KindName = "IdentifierExpr";
                const auto* E = static_cast<const frontend::ast::IdentifierExpr*>(Node);
                F.push_back({"Name", makeNameAtom(E->Name, Cb)});
                break;
            }
        case frontend::ast::ExprKind::DynamicIdent:
            {
                KindName = "DynamicIdentExpr";
                const auto* E = static_cast<const frontend::ast::DynamicIdentExpr*>(Node);
                F.push_back({"DollarTokenOrdinal", E->DollarTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(E->DollarTokenOrdinal) : WireAtom::makeNull()});
                if (E->NameExpr != nullptr)
                {
                    auto Ord = encodeAstExpr(E->NameExpr, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"NameExpr", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"NameExpr", WireAtom::makeNull()});
                }
                F.push_back({"Substitution", makeSubstitutionAtom(E->Substitution, Cb)});
                break;
            }
        case frontend::ast::ExprKind::Discard:
            KindName = "DiscardExpr";
            break;
        case frontend::ast::ExprKind::Self:
            KindName = "SelfExpr";
            break;
        case frontend::ast::ExprKind::SuperMember:
            {
                KindName = "SuperMemberExpr";
                const auto* E = static_cast<const frontend::ast::SuperMemberExpr*>(Node);
                auto MA = encodeDeclNameAtom(E->Member, Source, Table, Cb);
                if (!MA)
                {
                    return std::unexpected(std::move(MA.error()));
                }
                F.push_back({"Member", std::move(*MA)});
                break;
            }
        case frontend::ast::ExprKind::SuperCall:
            {
                KindName = "SuperCallExpr";
                const auto* E = static_cast<const frontend::ast::SuperCallExpr*>(Node);
                std::vector<WireAtom> Args;
                for (const auto& A : E->Args)
                {
                    auto Enc = encodeArgumentAtom(A, Source, Table, Cb);
                    if (!Enc)
                    {
                        return std::unexpected(std::move(Enc.error()));
                    }
                    Args.push_back(std::move(*Enc));
                }
                F.push_back({"Args", WireAtom::makeSequence(std::move(Args))});
                break;
            }
        case frontend::ast::ExprKind::New:
            {
                KindName = "NewExpr";
                const auto* E = static_cast<const frontend::ast::NewExpr*>(Node);
                if (E->Placement != nullptr)
                {
                    auto Ord = encodeAstExpr(E->Placement, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"Placement", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"Placement", WireAtom::makeNull()});
                }
                auto TOrd = encodeAstType(E->TargetType, Source, Table, Cb);
                if (!TOrd)
                {
                    return std::unexpected(std::move(TOrd.error()));
                }
                F.push_back({"TargetType", WireAtom::makeNodeOrdinal(*TOrd)});
                std::vector<WireAtom> Args;
                for (const auto& A : E->Args)
                {
                    auto Enc = encodeArgumentAtom(A, Source, Table, Cb);
                    if (!Enc)
                    {
                        return std::unexpected(std::move(Enc.error()));
                    }
                    Args.push_back(std::move(*Enc));
                }
                F.push_back({"Args", WireAtom::makeSequence(std::move(Args))});
                break;
            }
        case frontend::ast::ExprKind::Paren:
            {
                KindName = "ParenExpr";
                const auto* E = static_cast<const frontend::ast::ParenExpr*>(Node);
                auto Ord = encodeAstExpr(E->Inner, Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Inner", WireAtom::makeNodeOrdinal(*Ord)});
                break;
            }
        case frontend::ast::ExprKind::Tuple:
        case frontend::ast::ExprKind::ArrayLiteral:
            {
                const bool IsTuple = (Node->getKind() == frontend::ast::ExprKind::Tuple);
                KindName = IsTuple ? "TupleExpr" : "ArrayLiteralExpr";
                const auto Elems = IsTuple ? static_cast<const frontend::ast::TupleExpr*>(Node)->Elements : static_cast<const frontend::ast::ArrayLiteralExpr*>(Node)->Elements;
                std::vector<WireAtom> Items;
                for (const auto& El : Elems)
                {
                    auto Ord = encodeAstExpr(El.Value, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    std::vector<WireField> EF;
                    EF.push_back({"EllipsisTokenOrdinal", El.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(El.EllipsisTokenOrdinal) : WireAtom::makeNull()});
                    EF.push_back({"IsPackExpansion", WireAtom::makeBool(El.IsPackExpansion)});
                    EF.push_back({"Span", makeSpanOriginAtom(Source, El.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    EF.push_back({"Value", WireAtom::makeNodeOrdinal(*Ord)});
                    Items.push_back(WireAtom::makeRecord(std::move(EF)));
                }
                F.push_back({"Elements", WireAtom::makeSequence(std::move(Items))});
                break;
            }
        case frontend::ast::ExprKind::ArrayRepeat:
            {
                KindName = "ArrayRepeatExpr";
                const auto* E = static_cast<const frontend::ast::ArrayRepeatExpr*>(Node);
                auto VOrd = encodeAstExpr(E->Value, Source, Table, Cb);
                auto COrd = encodeAstExpr(E->Count, Source, Table, Cb);
                if (!VOrd || !COrd)
                {
                    return std::unexpected(!VOrd ? std::move(VOrd.error()) : std::move(COrd.error()));
                }
                F.push_back({"Count", WireAtom::makeNodeOrdinal(*COrd)});
                F.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                break;
            }
        case frontend::ast::ExprKind::MapLiteral:
            {
                KindName = "MapLiteralExpr";
                const auto* E = static_cast<const frontend::ast::MapLiteralExpr*>(Node);
                std::vector<WireAtom> Entries;
                for (const auto& Ent : E->Entries)
                {
                    std::vector<WireField> EF;
                    EF.push_back({"Span", makeSpanOriginAtom(Source, Ent.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    if (const auto* Sp = Ent.spread())
                    {
                        auto VOrd = encodeAstExpr(Sp->Value, Source, Table, Cb);
                        if (!VOrd)
                        {
                            return std::unexpected(std::move(VOrd.error()));
                        }
                        EF.push_back({"EllipsisTokenOrdinal", Sp->EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(Sp->EllipsisTokenOrdinal) : WireAtom::makeNull()});
                        EF.push_back({"IsSpread", WireAtom::makeBool(true)});
                        EF.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                    }
                    else
                    {
                        const auto* KV = Ent.keyValue();
                        auto KOrd = encodeAstExpr(KV->Key, Source, Table, Cb);
                        auto VOrd = encodeAstExpr(KV->Value, Source, Table, Cb);
                        if (!KOrd || !VOrd)
                        {
                            return std::unexpected(!KOrd ? std::move(KOrd.error()) : std::move(VOrd.error()));
                        }
                        EF.push_back({"IsSpread", WireAtom::makeBool(false)});
                        EF.push_back({"Key", WireAtom::makeNodeOrdinal(*KOrd)});
                        EF.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                    }
                    Entries.push_back(WireAtom::makeRecord(std::move(EF)));
                }
                F.push_back({"Entries", WireAtom::makeSequence(std::move(Entries))});
                break;
            }
        case frontend::ast::ExprKind::UnresolvedSpreadCollection:
            {
                KindName = "UnresolvedSpreadCollectionExpr";
                const auto* E = static_cast<const frontend::ast::UnresolvedSpreadCollectionExpr*>(Node);
                std::vector<WireAtom> Spreads;
                for (const auto& Sp : E->Spreads)
                {
                    auto VOrd = encodeAstExpr(Sp.Value, Source, Table, Cb);
                    if (!VOrd)
                    {
                        return std::unexpected(std::move(VOrd.error()));
                    }
                    std::vector<WireField> SF;
                    SF.push_back({"EllipsisTokenOrdinal", Sp.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(Sp.EllipsisTokenOrdinal) : WireAtom::makeNull()});
                    SF.push_back({"Span", makeSpanOriginAtom(Source, Sp.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    SF.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                    Spreads.push_back(WireAtom::makeRecord(std::move(SF)));
                }
                F.push_back({"Spreads", WireAtom::makeSequence(std::move(Spreads))});
                break;
            }
        case frontend::ast::ExprKind::Unary:
            {
                KindName = "UnaryExpr";
                const auto* E = static_cast<const frontend::ast::UnaryExpr*>(Node);
                auto OpOrd = encodeAstExpr(E->Operand, Source, Table, Cb);
                if (!OpOrd)
                {
                    return std::unexpected(std::move(OpOrd.error()));
                }
                F.push_back({"Op", WireAtom::makeEnum(std::string(unaryOpWireName(E->Op)))});
                F.push_back({"OpSpan", makeSpanOriginAtom(Source, E->OpSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                F.push_back({"Operand", WireAtom::makeNodeOrdinal(*OpOrd)});
                break;
            }
        case frontend::ast::ExprKind::Await:
            {
                KindName = "AwaitExpr";
                const auto* E = static_cast<const frontend::ast::AwaitExpr*>(Node);
                auto OpOrd = encodeAstExpr(E->Operand, Source, Table, Cb);
                if (!OpOrd)
                {
                    return std::unexpected(std::move(OpOrd.error()));
                }
                F.push_back({"AwaitKeywordOrigin", makeTokenOriginAtom(E->Keyword, Source, Cb)});
                F.push_back({"Operand", WireAtom::makeNodeOrdinal(*OpOrd)});
                break;
            }
        case frontend::ast::ExprKind::Binary:
            {
                KindName = "BinaryExpr";
                const auto* E = static_cast<const frontend::ast::BinaryExpr*>(Node);
                auto LOrd = encodeAstExpr(E->Left, Source, Table, Cb);
                auto ROrd = encodeAstExpr(E->Right, Source, Table, Cb);
                if (!LOrd || !ROrd)
                {
                    return std::unexpected(!LOrd ? std::move(LOrd.error()) : std::move(ROrd.error()));
                }
                F.push_back({"Left", WireAtom::makeNodeOrdinal(*LOrd)});
                F.push_back({"Op", WireAtom::makeEnum(std::string(binaryOpWireName(E->Op)))});
                F.push_back({"OpSpan", makeSpanOriginAtom(Source, E->OpSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                F.push_back({"Right", WireAtom::makeNodeOrdinal(*ROrd)});
                break;
            }
        case frontend::ast::ExprKind::Range:
            {
                KindName = "RangeExpr";
                const auto* E = static_cast<const frontend::ast::RangeExpr*>(Node);
                if (E->Start != nullptr)
                {
                    auto Ord = encodeAstExpr(E->Start, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"Start", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"Start", WireAtom::makeNull()});
                }
                if (E->End != nullptr)
                {
                    auto Ord = encodeAstExpr(E->End, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"End", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"End", WireAtom::makeNull()});
                }
                F.push_back({"Inclusive", WireAtom::makeBool(E->Inclusive)});
                F.push_back({"OpSpan", makeSpanOriginAtom(Source, E->OpSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                break;
            }
        case frontend::ast::ExprKind::TypeTest:
            {
                KindName = "TypeTestExpr";
                const auto* E = static_cast<const frontend::ast::TypeTestExpr*>(Node);
                auto VOrd = encodeAstExpr(E->Value, Source, Table, Cb);
                auto TOrd = encodeAstType(E->TargetType, Source, Table, Cb);
                if (!VOrd || !TOrd)
                {
                    return std::unexpected(!VOrd ? std::move(VOrd.error()) : std::move(TOrd.error()));
                }
                F.push_back({"Negated", WireAtom::makeBool(E->Negated)});
                F.push_back({"OpSpan", makeSpanOriginAtom(Source, E->OpSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                F.push_back({"TargetType", WireAtom::makeNodeOrdinal(*TOrd)});
                F.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                break;
            }
        case frontend::ast::ExprKind::Call:
            {
                KindName = "CallExpr";
                const auto* E = static_cast<const frontend::ast::CallExpr*>(Node);
                auto COrd = encodeAstExpr(E->Callee, Source, Table, Cb);
                if (!COrd)
                {
                    return std::unexpected(std::move(COrd.error()));
                }
                std::vector<WireAtom> Args;
                for (const auto& A : E->Args)
                {
                    auto Enc = encodeArgumentAtom(A, Source, Table, Cb);
                    if (!Enc)
                    {
                        return std::unexpected(std::move(Enc.error()));
                    }
                    Args.push_back(std::move(*Enc));
                }
                F.push_back({"Args", WireAtom::makeSequence(std::move(Args))});
                F.push_back({"Callee", WireAtom::makeNodeOrdinal(*COrd)});
                F.push_back({"IsOptional", WireAtom::makeBool(E->IsOptional)});
                break;
            }
        case frontend::ast::ExprKind::SubscriptOrGeneric:
            {
                KindName = "SubscriptOrGenericExpr";
                const auto* E = static_cast<const frontend::ast::SubscriptOrGenericExpr*>(Node);
                auto TOrd = encodeAstExpr(E->Target, Source, Table, Cb);
                if (!TOrd)
                {
                    return std::unexpected(std::move(TOrd.error()));
                }
                std::vector<WireAtom> Args;
                for (const auto& A : E->Args)
                {
                    auto Enc = encodeArgumentAtom(A, Source, Table, Cb);
                    if (!Enc)
                    {
                        return std::unexpected(std::move(Enc.error()));
                    }
                    Args.push_back(std::move(*Enc));
                }
                F.push_back({"Args", WireAtom::makeSequence(std::move(Args))});
                F.push_back({"IsOptional", WireAtom::makeBool(E->IsOptional)});
                F.push_back({"Target", WireAtom::makeNodeOrdinal(*TOrd)});
                break;
            }
        case frontend::ast::ExprKind::PackIndex:
            {
                KindName = "PackIndexExpr";
                const auto* E = static_cast<const frontend::ast::PackIndexExpr*>(Node);
                auto TOrd = encodeAstExpr(E->Target, Source, Table, Cb);
                auto IOrd = encodeAstExpr(E->Index, Source, Table, Cb);
                if (!TOrd || !IOrd)
                {
                    return std::unexpected(!TOrd ? std::move(TOrd.error()) : std::move(IOrd.error()));
                }
                F.push_back({"Index", WireAtom::makeNodeOrdinal(*IOrd)});
                F.push_back({"Target", WireAtom::makeNodeOrdinal(*TOrd)});
                break;
            }
        case frontend::ast::ExprKind::MemberAccess:
            {
                KindName = "MemberAccessExpr";
                const auto* E = static_cast<const frontend::ast::MemberAccessExpr*>(Node);
                auto BOrd = encodeAstExpr(E->Base, Source, Table, Cb);
                auto MA = encodeDeclNameAtom(E->Member, Source, Table, Cb);
                if (!BOrd || !MA)
                {
                    return std::unexpected(!BOrd ? std::move(BOrd.error()) : std::move(MA.error()));
                }
                F.push_back({"AccessKind", WireAtom::makeEnum(std::string(memberAccessWireName(E->AccessKind)))});
                F.push_back({"Base", WireAtom::makeNodeOrdinal(*BOrd)});
                F.push_back({"Member", std::move(*MA)});
                F.push_back({"OperatorSpan", makeSpanOriginAtom(Source, E->OpSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                break;
            }
        case frontend::ast::ExprKind::If:
            {
                KindName = "IfExpr";
                const auto* E = static_cast<const frontend::ast::IfExpr*>(Node);
                auto COrd = encodeAstExpr(E->Condition, Source, Table, Cb);
                auto TOrd = encodeAstExpr(E->ThenExpr, Source, Table, Cb);
                auto EOrd = encodeAstExpr(E->ElseExpr, Source, Table, Cb);
                if (!COrd || !TOrd || !EOrd)
                {
                    return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "failed to encode IfExpr", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
                }
                std::vector<WireAtom> Elifs;
                for (const auto& Br : E->ElifBranches)
                {
                    auto EC = encodeAstExpr(Br.Condition, Source, Table, Cb);
                    auto ET = encodeAstExpr(Br.ThenExpr, Source, Table, Cb);
                    if (!EC || !ET)
                    {
                        return std::unexpected(!EC ? std::move(EC.error()) : std::move(ET.error()));
                    }
                    std::vector<WireField> EF;
                    EF.push_back({"Condition", WireAtom::makeNodeOrdinal(*EC)});
                    EF.push_back({"Span", makeSpanOriginAtom(Source, Br.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    EF.push_back({"ThenExpr", WireAtom::makeNodeOrdinal(*ET)});
                    Elifs.push_back(WireAtom::makeRecord(std::move(EF)));
                }
                F.push_back({"Condition", WireAtom::makeNodeOrdinal(*COrd)});
                F.push_back({"ElifBranches", WireAtom::makeSequence(std::move(Elifs))});
                F.push_back({"ElseExpr", WireAtom::makeNodeOrdinal(*EOrd)});
                F.push_back({"IsComptime", WireAtom::makeBool(E->IsComptime)});
                F.push_back({"ThenExpr", WireAtom::makeNodeOrdinal(*TOrd)});
                break;
            }
        case frontend::ast::ExprKind::FuncType:
            {
                KindName = "FuncTypeExpr";
                const auto* E = static_cast<const frontend::ast::FuncTypeExpr*>(Node);
                auto TOrd = encodeAstType(E->Type, Source, Table, Cb);
                if (!TOrd)
                {
                    return std::unexpected(std::move(TOrd.error()));
                }
                F.push_back({"Type", WireAtom::makeNodeOrdinal(*TOrd)});
                break;
            }
        case frontend::ast::ExprKind::Lambda:
            {
                KindName = "LambdaExpr";
                const auto* E = static_cast<const frontend::ast::LambdaExpr*>(Node);
                auto Attrs = encodeAttributesSeq(E->Attributes, Source, Table, Cb);
                if (!Attrs)
                {
                    return std::unexpected(std::move(Attrs.error()));
                }
                F.push_back({"AsyncSpan", E->IsAsync ? makeSpanOriginAtom(Source, E->AsyncSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb) : WireAtom::makeNull()});
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(E->Introducer, Source, Cb)});
                F.push_back({"IsAsync", WireAtom::makeBool(E->IsAsync)});
                F.push_back({"IsComptime", WireAtom::makeBool(E->IsComptime)});
                if (E->Captures)
                {
                    std::vector<WireAtom> Caps;
                    for (const auto& Cap : *E->Captures)
                    {
                        auto NA = encodeDeclNameAtom(Cap.Name, Source, Table, Cb);
                        if (!NA)
                        {
                            return std::unexpected(std::move(NA.error()));
                        }
                        std::vector<WireField> CF;
                        CF.push_back({"EllipsisTokenOrdinal", Cap.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(Cap.EllipsisTokenOrdinal) : WireAtom::makeNull()});
                        if (Cap.Init != nullptr)
                        {
                            auto Ord = encodeAstExpr(Cap.Init, Source, Table, Cb);
                            if (!Ord)
                            {
                                return std::unexpected(std::move(Ord.error()));
                            }
                            CF.push_back({"Init", WireAtom::makeNodeOrdinal(*Ord)});
                        }
                        else
                        {
                            CF.push_back({"Init", WireAtom::makeNull()});
                        }
                        CF.push_back({"IntroducerOrigin", makeTokenOriginAtom(Cap.Introducer, Source, Cb)});
                        CF.push_back({"IsPackExpansion", WireAtom::makeBool(Cap.IsPackExpansion)});
                        CF.push_back({"IsSelf", WireAtom::makeBool(Cap.IsSelf)});
                        CF.push_back({"Modifier", WireAtom::makeEnum(std::string(refModifierWireName(Cap.Modifier)))});
                        CF.push_back({"Name", std::move(*NA)});
                        CF.push_back({"Span", makeSpanOriginAtom(Source, Cap.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                        Caps.push_back(WireAtom::makeRecord(std::move(CF)));
                    }
                    F.push_back({"Captures", WireAtom::makeSequence(std::move(Caps))});
                }
                else
                {
                    F.push_back({"Captures", WireAtom::makeNull()});
                }
                std::vector<WireAtom> Params;
                for (const auto& P : E->Params)
                {
                    std::vector<WireField> PF;
                    PF.push_back({"IntroducerOrigin", makeTokenOriginAtom(P.Introducer, Source, Cb)});
                    PF.push_back({"Span", makeSpanOriginAtom(Source, P.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    if (const auto* Sp = P.splice())
                    {
                        auto SpA = encodeSpliceItemAtom(*Sp, Source, Table, Cb);
                        if (!SpA)
                        {
                            return std::unexpected(std::move(SpA.error()));
                        }
                        PF.push_back({"IsSplice", WireAtom::makeBool(true)});
                        PF.push_back({"Splice", std::move(*SpA)});
                    }
                    else
                    {
                        const auto& N = *P.normal();
                        auto NA = encodeBindingNameAtom(N.Name, Source, Table, Cb);
                        if (!NA)
                        {
                            return std::unexpected(std::move(NA.error()));
                        }
                        PF.push_back({"IsSplice", WireAtom::makeBool(false)});
                        PF.push_back({"EllipsisTokenOrdinal", N.EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(N.EllipsisTokenOrdinal) : WireAtom::makeNull()});
                        PF.push_back({"IsPack", WireAtom::makeBool(N.IsPack)});
                        PF.push_back({"Modifier", WireAtom::makeEnum(std::string(refModifierWireName(N.Modifier)))});
                        PF.push_back({"Name", std::move(*NA)});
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
                F.push_back({"Params", WireAtom::makeSequence(std::move(Params))});
                if (E->ReturnType != nullptr)
                {
                    auto ROrd = encodeAstType(E->ReturnType, Source, Table, Cb);
                    if (!ROrd)
                    {
                        return std::unexpected(std::move(ROrd.error()));
                    }
                    F.push_back({"ReturnType", WireAtom::makeNodeOrdinal(*ROrd)});
                }
                else
                {
                    F.push_back({"ReturnType", WireAtom::makeNull()});
                }
                if (const auto* Blk = E->blockBody())
                {
                    auto BOrd = encodeAstStmt(Blk, Source, Table, Cb);
                    if (!BOrd)
                    {
                        return std::unexpected(std::move(BOrd.error()));
                    }
                    F.push_back({"BodyIsBlock", WireAtom::makeBool(true)});
                    F.push_back({"Body", WireAtom::makeNodeOrdinal(*BOrd)});
                }
                else
                {
                    auto EOrd = encodeAstExpr(E->exprBody(), Source, Table, Cb);
                    if (!EOrd)
                    {
                        return std::unexpected(std::move(EOrd.error()));
                    }
                    F.push_back({"BodyIsBlock", WireAtom::makeBool(false)});
                    F.push_back({"Body", WireAtom::makeNodeOrdinal(*EOrd)});
                }
                break;
            }
        case frontend::ast::ExprKind::Comptime:
            {
                KindName = "ComptimeExpr";
                const auto* E = static_cast<const frontend::ast::ComptimeExpr*>(Node);
                auto Ord = encodeAstExpr(E->Inner, Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Inner", WireAtom::makeNodeOrdinal(*Ord)});
                break;
            }
        case frontend::ast::ExprKind::Forward:
            {
                KindName = "ForwardExpr";
                const auto* E = static_cast<const frontend::ast::ForwardExpr*>(Node);
                auto Ord = encodeAstExpr(E->Inner, Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Inner", WireAtom::makeNodeOrdinal(*Ord)});
                break;
            }
        case frontend::ast::ExprKind::Splice:
            {
                KindName = "SpliceExpr";
                const auto* E = static_cast<const frontend::ast::SpliceExpr*>(Node);
                F.push_back({"DollarTokenOrdinal", E->DollarTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(E->DollarTokenOrdinal) : WireAtom::makeNull()});
                if (E->Inner != nullptr)
                {
                    auto Ord = encodeAstExpr(E->Inner, Source, Table, Cb);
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
                F.push_back({"Substitution", makeSubstitutionAtom(E->Substitution, Cb)});
                break;
            }
        case frontend::ast::ExprKind::Quote:
            {
                KindName = "QuoteExpr";
                const auto* E = static_cast<const frontend::ast::QuoteExpr*>(Node);
                if (E->KindExpr != nullptr)
                {
                    auto Ord = encodeAstExpr(E->KindExpr, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"KindExpr", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"KindExpr", WireAtom::makeNull()});
                }
                std::vector<WireAtom> Toks;
                for (const auto& T : E->Tokens)
                {
                    auto TA = encodeQuoteTokenAtom(T, Source, Table, Cb);
                    if (!TA)
                    {
                        return std::unexpected(std::move(TA.error()));
                    }
                    Toks.push_back(std::move(*TA));
                }
                F.push_back({"Tokens", WireAtom::makeSequence(std::move(Toks))});
                break;
            }
        case frontend::ast::ExprKind::Error:
            KindName = "ErrorExpr";
            break;
        }

        const std::uint32_t Ord = static_cast<std::uint32_t>(Table.Nodes.size());
        Table.Nodes.push_back({std::move(KindName), Cb.InternTokenOrigin(Source, Node->getSourceRange(), frontend::tokenizer::Token::InvalidPrePruneOrdinal), std::move(F)});
        Table.PointerToOrdinal.emplace(Node, Ord);
        return Ord;
    }

    std::expected<std::uint32_t, MetaError> encodeAstStmt(const frontend::ast::Stmt* Node, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
    {
        if (Node == nullptr)
        {
            return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "null AST Stmt", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
        }
        if (const auto It = Table.PointerToOrdinal.find(Node); It != Table.PointerToOrdinal.end())
        {
            return It->second;
        }
        std::vector<WireField> F;
        std::string KindName;
        switch (Node->getKind())
        {
        case frontend::ast::StmtKind::Decl:
            {
                KindName = "DeclStmt";
                const auto* S = static_cast<const frontend::ast::DeclStmt*>(Node);
                auto Ord = encodeAstDecl(S->Declaration, Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Declaration", WireAtom::makeNodeOrdinal(*Ord)});
                break;
            }
        case frontend::ast::StmtKind::Block:
        case frontend::ast::StmtKind::SpliceBlock:
            {
                const bool IsSplice = (Node->getKind() == frontend::ast::StmtKind::SpliceBlock);
                KindName = IsSplice ? "SpliceBlockStmt" : "BlockStmt";
                const auto Stmts = IsSplice ? static_cast<const frontend::ast::SpliceBlockStmt*>(Node)->Statements : static_cast<const frontend::ast::BlockStmt*>(Node)->Statements;
                std::vector<WireAtom> Children;
                for (const auto* Child : Stmts)
                {
                    auto Ord = encodeAstStmt(Child, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    Children.push_back(WireAtom::makeNodeOrdinal(*Ord));
                }
                F.push_back({"Statements", WireAtom::makeSequence(std::move(Children))});
                break;
            }
        case frontend::ast::StmtKind::Expr:
            {
                KindName = "ExprStmt";
                const auto* S = static_cast<const frontend::ast::ExprStmt*>(Node);
                auto Ord = encodeAstExpr(S->Expression, Source, Table, Cb);
                if (!Ord)
                {
                    return std::unexpected(std::move(Ord.error()));
                }
                F.push_back({"Expression", WireAtom::makeNodeOrdinal(*Ord)});
                break;
            }
        case frontend::ast::StmtKind::Assign:
            {
                KindName = "AssignStmt";
                const auto* S = static_cast<const frontend::ast::AssignStmt*>(Node);
                auto TOrd = encodeAstExpr(S->Target, Source, Table, Cb);
                auto VOrd = encodeAstExpr(S->Value, Source, Table, Cb);
                if (!TOrd || !VOrd)
                {
                    return std::unexpected(!TOrd ? std::move(TOrd.error()) : std::move(VOrd.error()));
                }
                F.push_back({"Op", WireAtom::makeEnum(std::string(assignOpWireName(S->Op)))});
                F.push_back({"OpSpan", makeSpanOriginAtom(Source, S->OpSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                F.push_back({"Target", WireAtom::makeNodeOrdinal(*TOrd)});
                F.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                break;
            }
        case frontend::ast::StmtKind::If:
            {
                KindName = "IfStmt";
                const auto* S = static_cast<const frontend::ast::IfStmt*>(Node);
                auto HA = encodeInitExprHeaderAtom(S->Header, Source, Table, Cb);
                auto ThenOrd = encodeAstStmt(S->ThenBlock, Source, Table, Cb);
                if (!HA || !ThenOrd)
                {
                    return std::unexpected(!HA ? std::move(HA.error()) : std::move(ThenOrd.error()));
                }
                std::vector<WireAtom> Elifs;
                for (const auto& Br : S->ElifBranches)
                {
                    auto EHA = encodeInitExprHeaderAtom(Br.Header, Source, Table, Cb);
                    auto ETOrd = encodeAstStmt(Br.ThenBlock, Source, Table, Cb);
                    if (!EHA || !ETOrd)
                    {
                        return std::unexpected(!EHA ? std::move(EHA.error()) : std::move(ETOrd.error()));
                    }
                    std::vector<WireField> EF;
                    EF.push_back({"Header", std::move(*EHA)});
                    EF.push_back({"Span", makeSpanOriginAtom(Source, Br.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    EF.push_back({"ThenBlock", WireAtom::makeNodeOrdinal(*ETOrd)});
                    Elifs.push_back(WireAtom::makeRecord(std::move(EF)));
                }
                F.push_back({"ElifBranches", WireAtom::makeSequence(std::move(Elifs))});
                if (S->ElseBlock != nullptr)
                {
                    auto ElseOrd = encodeAstStmt(S->ElseBlock, Source, Table, Cb);
                    if (!ElseOrd)
                    {
                        return std::unexpected(std::move(ElseOrd.error()));
                    }
                    F.push_back({"ElseBlock", WireAtom::makeNodeOrdinal(*ElseOrd)});
                }
                else
                {
                    F.push_back({"ElseBlock", WireAtom::makeNull()});
                }
                F.push_back({"Header", std::move(*HA)});
                F.push_back({"ThenBlock", WireAtom::makeNodeOrdinal(*ThenOrd)});
                break;
            }
        case frontend::ast::StmtKind::ComptimeIf:
            {
                KindName = "ComptimeIfStmt";
                const auto* S = static_cast<const frontend::ast::ComptimeIfStmt*>(Node);
                auto COrd = encodeAstExpr(S->Condition, Source, Table, Cb);
                auto ThenA = encodeComptimeStmtBranchAtom(S->ThenBranch, Source, Table, Cb);
                if (!COrd || !ThenA)
                {
                    return std::unexpected(!COrd ? std::move(COrd.error()) : std::move(ThenA.error()));
                }
                std::vector<WireAtom> Elifs;
                for (const auto& Br : S->ElifBranches)
                {
                    auto EC = encodeAstExpr(Br.Condition, Source, Table, Cb);
                    auto EB = encodeComptimeStmtBranchAtom(Br.Branch, Source, Table, Cb);
                    if (!EC || !EB)
                    {
                        return std::unexpected(!EC ? std::move(EC.error()) : std::move(EB.error()));
                    }
                    std::vector<WireField> EF;
                    EF.push_back({"Branch", std::move(*EB)});
                    EF.push_back({"Condition", WireAtom::makeNodeOrdinal(*EC)});
                    EF.push_back({"Span", makeSpanOriginAtom(Source, Br.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    Elifs.push_back(WireAtom::makeRecord(std::move(EF)));
                }
                F.push_back({"Condition", WireAtom::makeNodeOrdinal(*COrd)});
                F.push_back({"ElifBranches", WireAtom::makeSequence(std::move(Elifs))});
                if (S->ElseBranch)
                {
                    auto ElseA = encodeComptimeStmtBranchAtom(*S->ElseBranch, Source, Table, Cb);
                    if (!ElseA)
                    {
                        return std::unexpected(std::move(ElseA.error()));
                    }
                    F.push_back({"ElseBranch", std::move(*ElseA)});
                }
                else
                {
                    F.push_back({"ElseBranch", WireAtom::makeNull()});
                }
                F.push_back({"ThenBranch", std::move(*ThenA)});
                break;
            }
        case frontend::ast::StmtKind::Switch:
            {
                KindName = "SwitchStmt";
                const auto* S = static_cast<const frontend::ast::SwitchStmt*>(Node);
                auto HA = encodeInitExprHeaderAtom(S->Header, Source, Table, Cb);
                if (!HA)
                {
                    return std::unexpected(std::move(HA.error()));
                }
                std::vector<WireAtom> Arms;
                for (const auto& Arm : S->Arms)
                {
                    auto BOrd = encodeAstStmt(Arm.Body, Source, Table, Cb);
                    if (!BOrd)
                    {
                        return std::unexpected(std::move(BOrd.error()));
                    }
                    std::vector<WireAtom> Cases;
                    for (const auto* C : Arm.CaseItems)
                    {
                        auto COrd = encodeAstExpr(C, Source, Table, Cb);
                        if (!COrd)
                        {
                            return std::unexpected(std::move(COrd.error()));
                        }
                        Cases.push_back(WireAtom::makeNodeOrdinal(*COrd));
                    }
                    std::vector<WireField> AF;
                    AF.push_back({"Body", WireAtom::makeNodeOrdinal(*BOrd)});
                    AF.push_back({"CaseItems", WireAtom::makeSequence(std::move(Cases))});
                    AF.push_back({"IsDefault", WireAtom::makeBool(Arm.IsDefault)});
                    AF.push_back({"Span", makeSpanOriginAtom(Source, Arm.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    Arms.push_back(WireAtom::makeRecord(std::move(AF)));
                }
                F.push_back({"Arms", WireAtom::makeSequence(std::move(Arms))});
                F.push_back({"Header", std::move(*HA)});
                break;
            }
        case frontend::ast::StmtKind::While:
        case frontend::ast::StmtKind::DoWhile:
            {
                const bool IsDo = (Node->getKind() == frontend::ast::StmtKind::DoWhile);
                KindName = IsDo ? "DoWhileStmt" : "WhileStmt";
                const auto* Cond = IsDo ? static_cast<const frontend::ast::DoWhileStmt*>(Node)->Condition : static_cast<const frontend::ast::WhileStmt*>(Node)->Condition;
                const auto* Body = IsDo ? static_cast<const frontend::ast::DoWhileStmt*>(Node)->Body : static_cast<const frontend::ast::WhileStmt*>(Node)->Body;
                auto COrd = encodeAstExpr(Cond, Source, Table, Cb);
                auto BOrd = encodeAstStmt(Body, Source, Table, Cb);
                if (!COrd || !BOrd)
                {
                    return std::unexpected(!COrd ? std::move(COrd.error()) : std::move(BOrd.error()));
                }
                F.push_back({"Body", WireAtom::makeNodeOrdinal(*BOrd)});
                F.push_back({"Condition", WireAtom::makeNodeOrdinal(*COrd)});
                break;
            }
        case frontend::ast::StmtKind::For:
            {
                KindName = "ForStmt";
                const auto* S = static_cast<const frontend::ast::ForStmt*>(Node);
                auto HA = encodeForHeaderAtom(S->Header, Source, Table, Cb);
                auto BOrd = encodeAstStmt(S->Body, Source, Table, Cb);
                if (!HA || !BOrd)
                {
                    return std::unexpected(!HA ? std::move(HA.error()) : std::move(BOrd.error()));
                }
                F.push_back({"AwaitKeywordOrigin", S->Await ? makeTokenOriginAtom(*S->Await, Source, Cb) : WireAtom::makeNull()});
                F.push_back({"Body", WireAtom::makeNodeOrdinal(*BOrd)});
                F.push_back({"Header", std::move(*HA)});
                F.push_back({"IsAwait", WireAtom::makeBool(S->Await.has_value())});
                break;
            }
        case frontend::ast::StmtKind::ComptimeFor:
            {
                KindName = "ComptimeForStmt";
                const auto* S = static_cast<const frontend::ast::ComptimeForStmt*>(Node);
                auto HA = encodeForHeaderAtom(S->Header, Source, Table, Cb);
                auto BA = encodeComptimeStmtBranchAtom(S->Body, Source, Table, Cb);
                if (!HA || !BA)
                {
                    return std::unexpected(!HA ? std::move(HA.error()) : std::move(BA.error()));
                }
                F.push_back({"Body", std::move(*BA)});
                F.push_back({"ForTokenOrdinal", S->ForTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(S->ForTokenOrdinal) : WireAtom::makeNull()});
                F.push_back({"Header", std::move(*HA)});
                break;
            }
        case frontend::ast::StmtKind::Labeled:
            {
                KindName = "LabeledStmt";
                const auto* S = static_cast<const frontend::ast::LabeledStmt*>(Node);
                auto LA = encodeDeclNameAtom(S->Label, Source, Table, Cb);
                auto BOrd = encodeAstStmt(S->Body, Source, Table, Cb);
                if (!LA || !BOrd)
                {
                    return std::unexpected(!LA ? std::move(LA.error()) : std::move(BOrd.error()));
                }
                F.push_back({"Body", WireAtom::makeNodeOrdinal(*BOrd)});
                F.push_back({"Label", std::move(*LA)});
                break;
            }
        case frontend::ast::StmtKind::ComptimeBlock:
            {
                KindName = "ComptimeBlockStmt";
                const auto* S = static_cast<const frontend::ast::ComptimeBlockStmt*>(Node);
                auto Attrs = encodeAttributesSeq(S->Attributes, Source, Table, Cb);
                auto BOrd = encodeAstStmt(S->Body, Source, Table, Cb);
                if (!Attrs || !BOrd)
                {
                    return std::unexpected(!Attrs ? std::move(Attrs.error()) : std::move(BOrd.error()));
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"Body", WireAtom::makeNodeOrdinal(*BOrd)});
                break;
            }
        case frontend::ast::StmtKind::Return:
            {
                KindName = "ReturnStmt";
                const auto* S = static_cast<const frontend::ast::ReturnStmt*>(Node);
                if (S->Value != nullptr)
                {
                    auto Ord = encodeAstExpr(S->Value, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"Value", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"Value", WireAtom::makeNull()});
                }
                break;
            }
        case frontend::ast::StmtKind::Break:
        case frontend::ast::StmtKind::Continue:
        case frontend::ast::StmtKind::ComptimeBreak:
        case frontend::ast::StmtKind::ComptimeContinue:
            {
                frontend::ast::DeclName Label;
                if (Node->getKind() == frontend::ast::StmtKind::Break)
                {
                    KindName = "BreakStmt";
                    Label = static_cast<const frontend::ast::BreakStmt*>(Node)->Label;
                }
                else if (Node->getKind() == frontend::ast::StmtKind::Continue)
                {
                    KindName = "ContinueStmt";
                    Label = static_cast<const frontend::ast::ContinueStmt*>(Node)->Label;
                }
                else if (Node->getKind() == frontend::ast::StmtKind::ComptimeBreak)
                {
                    KindName = "ComptimeBreakStmt";
                    Label = static_cast<const frontend::ast::ComptimeBreakStmt*>(Node)->Label;
                }
                else
                {
                    KindName = "ComptimeContinueStmt";
                    Label = static_cast<const frontend::ast::ComptimeContinueStmt*>(Node)->Label;
                }
                auto LA = encodeDeclNameAtom(Label, Source, Table, Cb);
                if (!LA)
                {
                    return std::unexpected(std::move(LA.error()));
                }
                F.push_back({"Label", std::move(*LA)});
                break;
            }
        case frontend::ast::StmtKind::Defer:
            {
                KindName = "DeferStmt";
                const auto* S = static_cast<const frontend::ast::DeferStmt*>(Node);
                auto BOrd = encodeAstStmt(S->Body, Source, Table, Cb);
                if (!BOrd)
                {
                    return std::unexpected(std::move(BOrd.error()));
                }
                F.push_back({"Body", WireAtom::makeNodeOrdinal(*BOrd)});
                break;
            }
        case frontend::ast::StmtKind::Yield:
            {
                KindName = "YieldStmt";
                const auto* S = static_cast<const frontend::ast::YieldStmt*>(Node);
                if (S->Value != nullptr)
                {
                    auto VOrd = encodeAstExpr(S->Value, Source, Table, Cb);
                    if (!VOrd)
                    {
                        return std::unexpected(std::move(VOrd.error()));
                    }
                    F.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                }
                else
                {
                    F.push_back({"Value", WireAtom::makeNull()});
                }
                F.push_back({"YieldKeywordOrigin", makeTokenOriginAtom(S->Keyword, Source, Cb)});
                break;
            }
        case frontend::ast::StmtKind::SplicePack:
            {
                KindName = "SplicePackStmt";
                const auto* S = static_cast<const frontend::ast::SplicePackStmt*>(Node);
                auto SpOrd = encodeAstExpr(S->Splice, Source, Table, Cb);
                if (!SpOrd)
                {
                    return std::unexpected(std::move(SpOrd.error()));
                }
                F.push_back({"EllipsisTokenOrdinal", S->EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(S->EllipsisTokenOrdinal) : WireAtom::makeNull()});
                F.push_back({"Splice", WireAtom::makeNodeOrdinal(*SpOrd)});
                break;
            }
        case frontend::ast::StmtKind::Error:
            KindName = "ErrorStmt";
            break;
        }

        const std::uint32_t Ord = static_cast<std::uint32_t>(Table.Nodes.size());
        Table.Nodes.push_back({std::move(KindName), Cb.InternTokenOrigin(Source, Node->getSourceRange(), frontend::tokenizer::Token::InvalidPrePruneOrdinal), std::move(F)});
        Table.PointerToOrdinal.emplace(Node, Ord);
        return Ord;
    }

    std::expected<std::uint32_t, MetaError> encodeAstDecl(const frontend::ast::Decl* Node, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb)
    {
        if (Node == nullptr)
        {
            return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "null AST Decl", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
        }
        if (const auto It = Table.PointerToOrdinal.find(Node); It != Table.PointerToOrdinal.end())
        {
            return It->second;
        }
        std::vector<WireField> F;
        std::string KindName;
        switch (Node->getKind())
        {
        case frontend::ast::DeclKind::DirectImport:
            {
                KindName = "DirectImportDecl";
                const auto* D = static_cast<const frontend::ast::DirectImportDecl*>(Node);
                auto Attrs = encodeAttributesSeq(D->Attributes, Source, Table, Cb);
                if (!Attrs)
                {
                    return std::unexpected(std::move(Attrs.error()));
                }
                std::vector<WireAtom> Targets;
                for (const auto& T : D->Targets)
                {
                    std::vector<WireAtom> Segs;
                    for (const auto N : T.Path.Segments)
                    {
                        Segs.push_back(makeNameAtom(N, Cb));
                    }
                    std::vector<WireField> TF;
                    TF.push_back({"Alias", makeNameAtom(T.Alias, Cb)});
                    TF.push_back({"PathSegments", WireAtom::makeSequence(std::move(Segs))});
                    TF.push_back({"PathSpan", makeSpanOriginAtom(Source, T.Path.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    TF.push_back({"Span", makeSpanOriginAtom(Source, T.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    Targets.push_back(WireAtom::makeRecord(std::move(TF)));
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"Targets", WireAtom::makeSequence(std::move(Targets))});
                break;
            }
        case frontend::ast::DeclKind::FromImport:
            {
                KindName = "FromImportDecl";
                const auto* D = static_cast<const frontend::ast::FromImportDecl*>(Node);
                auto Attrs = encodeAttributesSeq(D->Attributes, Source, Table, Cb);
                if (!Attrs)
                {
                    return std::unexpected(std::move(Attrs.error()));
                }
                std::vector<WireAtom> Segs;
                for (const auto N : D->ModulePath.Segments)
                {
                    Segs.push_back(makeNameAtom(N, Cb));
                }
                std::vector<WireAtom> Items;
                for (const auto& It : D->Items)
                {
                    std::vector<WireField> IF;
                    IF.push_back({"Alias", makeNameAtom(It.Alias, Cb)});
                    IF.push_back({"Name", makeNameAtom(It.Name, Cb)});
                    IF.push_back({"Span", makeSpanOriginAtom(Source, It.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    Items.push_back(WireAtom::makeRecord(std::move(IF)));
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"IsWildcard", WireAtom::makeBool(D->IsWildcard)});
                F.push_back({"Items", WireAtom::makeSequence(std::move(Items))});
                F.push_back({"ModulePathSegments", WireAtom::makeSequence(std::move(Segs))});
                F.push_back({"ModulePathSpan", makeSpanOriginAtom(Source, D->ModulePath.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                F.push_back({"RelativeDepth", WireAtom::makeUnsigned(D->RelativeDepth)});
                F.push_back({"RelativePrefixSpan", makeSpanOriginAtom(Source, D->RelativePrefixSpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                break;
            }
        case frontend::ast::DeclKind::Var:
            {
                KindName = "VarDecl";
                const auto* D = static_cast<const frontend::ast::VarDecl*>(Node);
                auto Mods = encodeModifiersAtom(D->ModifiersPtr, Source, Table, Cb);
                if (!Mods)
                {
                    return std::unexpected(std::move(Mods.error()));
                }
                std::vector<WireAtom> Bindings;
                for (const auto& B : D->Bindings)
                {
                    auto TA = encodeBindingTargetAtom(B.Target, Source, Table, Cb);
                    if (!TA)
                    {
                        return std::unexpected(std::move(TA.error()));
                    }
                    std::vector<WireField> BF;
                    if (B.Init != nullptr)
                    {
                        auto Ord = encodeAstExpr(B.Init, Source, Table, Cb);
                        if (!Ord)
                        {
                            return std::unexpected(std::move(Ord.error()));
                        }
                        BF.push_back({"Init", WireAtom::makeNodeOrdinal(*Ord)});
                    }
                    else
                    {
                        BF.push_back({"Init", WireAtom::makeNull()});
                    }
                    BF.push_back({"Span", makeSpanOriginAtom(Source, B.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    BF.push_back({"Target", std::move(*TA)});
                    if (B.Type != nullptr)
                    {
                        auto Ord = encodeAstType(B.Type, Source, Table, Cb);
                        if (!Ord)
                        {
                            return std::unexpected(std::move(Ord.error()));
                        }
                        BF.push_back({"Type", WireAtom::makeNodeOrdinal(*Ord)});
                    }
                    else
                    {
                        BF.push_back({"Type", WireAtom::makeNull()});
                    }
                    Bindings.push_back(WireAtom::makeRecord(std::move(BF)));
                }
                F.push_back({"Bindings", WireAtom::makeSequence(std::move(Bindings))});
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                F.push_back({"Modifiers", std::move(*Mods)});
                F.push_back({"Mutability", WireAtom::makeEnum(std::string(mutabilityWireName(D->Mutability)))});
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                break;
            }
        case frontend::ast::DeclKind::Func:
            {
                KindName = "FuncDecl";
                const auto* D = static_cast<const frontend::ast::FuncDecl*>(Node);
                auto Mods = encodeModifiersAtom(D->ModifiersPtr, Source, Table, Cb);
                auto NameA = encodeDeclNameAtom(D->Name, Source, Table, Cb);
                auto ParamsA = encodeParamListRecord(D->Params, Source, Table, Cb);
                if (!Mods || !NameA || !ParamsA)
                {
                    return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "failed to encode FuncDecl", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
                }
                if (D->Body != nullptr)
                {
                    auto Ord = encodeAstStmt(D->Body, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"Body", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"Body", WireAtom::makeNull()});
                }
                if (D->ExplicitInterfaceQualifier != nullptr)
                {
                    auto Ord = encodeAstType(D->ExplicitInterfaceQualifier, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"ExplicitInterfaceQualifier", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"ExplicitInterfaceQualifier", WireAtom::makeNull()});
                }
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                F.push_back({"Modifiers", std::move(*Mods)});
                F.push_back({"Name", std::move(*NameA)});
                F.push_back({"Params", std::move(*ParamsA)});
                if (D->Receiver)
                {
                    std::vector<WireField> RF;
                    RF.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Receiver->Introducer, Source, Cb)});
                    RF.push_back({"Modifier", WireAtom::makeEnum(std::string(refModifierWireName(D->Receiver->Modifier)))});
                    RF.push_back({"Span", makeSpanOriginAtom(Source, D->Receiver->Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    F.push_back({"Receiver", WireAtom::makeRecord(std::move(RF))});
                }
                else
                {
                    F.push_back({"Receiver", WireAtom::makeNull()});
                }
                if (D->ReturnType != nullptr)
                {
                    auto Ord = encodeAstType(D->ReturnType, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"ReturnType", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"ReturnType", WireAtom::makeNull()});
                }
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                break;
            }
        case frontend::ast::DeclKind::CompositeType:
            {
                KindName = "CompositeTypeDecl";
                const auto* D = static_cast<const frontend::ast::CompositeTypeDecl*>(Node);
                auto Mods = encodeModifiersAtom(D->ModifiersPtr, Source, Table, Cb);
                auto NameA = encodeDeclNameAtom(D->Name, Source, Table, Cb);
                if (!Mods || !NameA)
                {
                    return std::unexpected(!Mods ? std::move(Mods.error()) : std::move(NameA.error()));
                }
                std::vector<WireAtom> Bases;
                for (const auto& B : D->Bases)
                {
                    auto BA = encodeBaseItemRecord(B, Source, Table, Cb);
                    if (!BA)
                    {
                        return std::unexpected(std::move(BA.error()));
                    }
                    Bases.push_back(std::move(*BA));
                }
                F.push_back({"Bases", WireAtom::makeSequence(std::move(Bases))});
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                if (D->Members)
                {
                    std::vector<WireAtom> Members;
                    for (const auto* M : *D->Members)
                    {
                        auto Ord = encodeAstDecl(M, Source, Table, Cb);
                        if (!Ord)
                        {
                            return std::unexpected(std::move(Ord.error()));
                        }
                        Members.push_back(WireAtom::makeNodeOrdinal(*Ord));
                    }
                    F.push_back({"Members", WireAtom::makeSequence(std::move(Members))});
                }
                else
                {
                    F.push_back({"Members", WireAtom::makeNull()});
                }
                F.push_back({"Modifiers", std::move(*Mods)});
                F.push_back({"Name", std::move(*NameA)});
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                F.push_back({"TypeKind", WireAtom::makeEnum(std::string(compositeTypeWireName(D->TypeKind)))});
                break;
            }
        case frontend::ast::DeclKind::EnumCase:
            {
                KindName = "EnumCaseDecl";
                const auto* D = static_cast<const frontend::ast::EnumCaseDecl*>(Node);
                auto Attrs = encodeAttributesSeq(D->Attributes, Source, Table, Cb);
                if (!Attrs)
                {
                    return std::unexpected(std::move(Attrs.error()));
                }
                std::vector<WireAtom> Vars;
                for (const auto& V : D->Variants)
                {
                    auto NA = encodeDeclNameAtom(V.Name, Source, Table, Cb);
                    if (!NA)
                    {
                        return std::unexpected(std::move(NA.error()));
                    }
                    std::vector<WireField> VF;
                    if (V.Discriminant != nullptr)
                    {
                        auto Ord = encodeAstExpr(V.Discriminant, Source, Table, Cb);
                        if (!Ord)
                        {
                            return std::unexpected(std::move(Ord.error()));
                        }
                        VF.push_back({"Discriminant", WireAtom::makeNodeOrdinal(*Ord)});
                    }
                    else
                    {
                        VF.push_back({"Discriminant", WireAtom::makeNull()});
                    }
                    VF.push_back({"IntroducerOrigin", makeTokenOriginAtom(V.Introducer, Source, Cb)});
                    VF.push_back({"Name", std::move(*NA)});
                    VF.push_back({"Span", makeSpanOriginAtom(Source, V.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    Vars.push_back(WireAtom::makeRecord(std::move(VF)));
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                F.push_back({"Variants", WireAtom::makeSequence(std::move(Vars))});
                break;
            }
        case frontend::ast::DeclKind::Interface:
            {
                KindName = "InterfaceDecl";
                const auto* D = static_cast<const frontend::ast::InterfaceDecl*>(Node);
                auto Mods = encodeModifiersAtom(D->ModifiersPtr, Source, Table, Cb);
                auto NameA = encodeDeclNameAtom(D->Name, Source, Table, Cb);
                if (!Mods || !NameA)
                {
                    return std::unexpected(!Mods ? std::move(Mods.error()) : std::move(NameA.error()));
                }
                std::vector<WireAtom> Bases;
                for (const auto& B : D->Bases)
                {
                    auto BA = encodeBaseItemRecord(B, Source, Table, Cb);
                    if (!BA)
                    {
                        return std::unexpected(std::move(BA.error()));
                    }
                    Bases.push_back(std::move(*BA));
                }
                std::vector<WireAtom> Members;
                for (const auto* M : D->Members)
                {
                    auto Ord = encodeAstDecl(M, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    Members.push_back(WireAtom::makeNodeOrdinal(*Ord));
                }
                F.push_back({"Bases", WireAtom::makeSequence(std::move(Bases))});
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                F.push_back({"Members", WireAtom::makeSequence(std::move(Members))});
                F.push_back({"Modifiers", std::move(*Mods)});
                F.push_back({"Name", std::move(*NameA)});
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                break;
            }
        case frontend::ast::DeclKind::TypeAlias:
            {
                KindName = "TypeAliasDecl";
                const auto* D = static_cast<const frontend::ast::TypeAliasDecl*>(Node);
                auto Mods = encodeModifiersAtom(D->ModifiersPtr, Source, Table, Cb);
                auto NameA = encodeDeclNameAtom(D->Name, Source, Table, Cb);
                auto ExprOrd = encodeAstExpr(D->AliasedExpr, Source, Table, Cb);
                if (!Mods || !NameA || !ExprOrd)
                {
                    return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "failed to encode TypeAliasDecl", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
                }
                F.push_back({"AliasedExpr", WireAtom::makeNodeOrdinal(*ExprOrd)});
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                F.push_back({"Modifiers", std::move(*Mods)});
                F.push_back({"Name", std::move(*NameA)});
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                break;
            }
        case frontend::ast::DeclKind::Extend:
            {
                KindName = "ExtendDecl";
                const auto* D = static_cast<const frontend::ast::ExtendDecl*>(Node);
                auto Mods = encodeModifiersAtom(D->ModifiersPtr, Source, Table, Cb);
                auto TOrd = encodeAstType(D->TargetType, Source, Table, Cb);
                if (!Mods || !TOrd)
                {
                    return std::unexpected(!Mods ? std::move(Mods.error()) : std::move(TOrd.error()));
                }
                std::vector<WireAtom> Members;
                for (const auto* M : D->Members)
                {
                    auto Ord = encodeAstDecl(M, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    Members.push_back(WireAtom::makeNodeOrdinal(*Ord));
                }
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                F.push_back({"Members", WireAtom::makeSequence(std::move(Members))});
                F.push_back({"Modifiers", std::move(*Mods)});
                F.push_back({"TargetType", WireAtom::makeNodeOrdinal(*TOrd)});
                break;
            }
        case frontend::ast::DeclKind::Attribute:
            {
                KindName = "AttributeDecl";
                const auto* D = static_cast<const frontend::ast::AttributeDecl*>(Node);
                auto Mods = encodeModifiersAtom(D->ModifiersPtr, Source, Table, Cb);
                auto NameA = encodeDeclNameAtom(D->Name, Source, Table, Cb);
                if (!Mods || !NameA)
                {
                    return std::unexpected(!Mods ? std::move(Mods.error()) : std::move(NameA.error()));
                }
                std::vector<WireAtom> Opts;
                for (const auto& O : D->Options)
                {
                    auto VOrd = encodeAstExpr(O.Value, Source, Table, Cb);
                    if (!VOrd)
                    {
                        return std::unexpected(std::move(VOrd.error()));
                    }
                    std::vector<WireField> OF;
                    OF.push_back({"Key", makeNameAtom(O.Key, Cb)});
                    OF.push_back({"KeySpan", makeSpanOriginAtom(Source, O.KeySpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    OF.push_back({"Span", makeSpanOriginAtom(Source, O.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    OF.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                    Opts.push_back(WireAtom::makeRecord(std::move(OF)));
                }
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                F.push_back({"Modifiers", std::move(*Mods)});
                F.push_back({"Name", std::move(*NameA)});
                F.push_back({"Options", WireAtom::makeSequence(std::move(Opts))});
                if (D->Params)
                {
                    auto PA = encodeParamListRecord(*D->Params, Source, Table, Cb);
                    if (!PA)
                    {
                        return std::unexpected(std::move(PA.error()));
                    }
                    F.push_back({"Params", std::move(*PA)});
                }
                else
                {
                    F.push_back({"Params", WireAtom::makeNull()});
                }
                break;
            }
        case frontend::ast::DeclKind::Decorator:
            {
                KindName = "DecoratorDecl";
                const auto* D = static_cast<const frontend::ast::DecoratorDecl*>(Node);
                auto Mods = encodeModifiersAtom(D->ModifiersPtr, Source, Table, Cb);
                auto NameA = encodeDeclNameAtom(D->Name, Source, Table, Cb);
                auto ParamsA = encodeParamListRecord(D->Params, Source, Table, Cb);
                if (!Mods || !NameA || !ParamsA)
                {
                    return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "failed to encode DecoratorDecl", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
                }
                std::vector<WireAtom> Opts;
                for (const auto& O : D->Options)
                {
                    auto VOrd = encodeAstExpr(O.Value, Source, Table, Cb);
                    if (!VOrd)
                    {
                        return std::unexpected(std::move(VOrd.error()));
                    }
                    std::vector<WireField> OF;
                    OF.push_back({"Key", makeNameAtom(O.Key, Cb)});
                    OF.push_back({"KeySpan", makeSpanOriginAtom(Source, O.KeySpan, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    OF.push_back({"Span", makeSpanOriginAtom(Source, O.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    OF.push_back({"Value", WireAtom::makeNodeOrdinal(*VOrd)});
                    Opts.push_back(WireAtom::makeRecord(std::move(OF)));
                }
                if (D->Body != nullptr)
                {
                    auto Ord = encodeAstStmt(D->Body, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"Body", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"Body", WireAtom::makeNull()});
                }
                F.push_back({"IntroducerOrigin", makeTokenOriginAtom(D->Introducer, Source, Cb)});
                F.push_back({"Modifiers", std::move(*Mods)});
                F.push_back({"Name", std::move(*NameA)});
                F.push_back({"Options", WireAtom::makeSequence(std::move(Opts))});
                F.push_back({"Params", std::move(*ParamsA)});
                if (D->ReturnType != nullptr)
                {
                    auto Ord = encodeAstType(D->ReturnType, Source, Table, Cb);
                    if (!Ord)
                    {
                        return std::unexpected(std::move(Ord.error()));
                    }
                    F.push_back({"ReturnType", WireAtom::makeNodeOrdinal(*Ord)});
                }
                else
                {
                    F.push_back({"ReturnType", WireAtom::makeNull()});
                }
                break;
            }
        case frontend::ast::DeclKind::ComptimeIf:
            {
                KindName = "ComptimeDeclIf";
                const auto* D = static_cast<const frontend::ast::ComptimeDeclIf*>(Node);
                auto Attrs = encodeAttributesSeq(D->Attributes, Source, Table, Cb);
                auto COrd = encodeAstExpr(D->Condition, Source, Table, Cb);
                auto ThenA = encodeDeclSpliceBranchAtom(D->ThenBranch, Source, Table, Cb);
                if (!Attrs || !COrd || !ThenA)
                {
                    return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "failed to encode ComptimeDeclIf", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
                }
                std::vector<WireAtom> Elifs;
                for (const auto& E : D->ElifBranches)
                {
                    auto EC = encodeAstExpr(E.Condition, Source, Table, Cb);
                    auto EB = encodeDeclSpliceBranchAtom(E.Branch, Source, Table, Cb);
                    if (!EC || !EB)
                    {
                        return std::unexpected(!EC ? std::move(EC.error()) : std::move(EB.error()));
                    }
                    std::vector<WireField> EF;
                    EF.push_back({"Branch", std::move(*EB)});
                    EF.push_back({"Condition", WireAtom::makeNodeOrdinal(*EC)});
                    EF.push_back({"Span", makeSpanOriginAtom(Source, E.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Cb)});
                    Elifs.push_back(WireAtom::makeRecord(std::move(EF)));
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"Condition", WireAtom::makeNodeOrdinal(*COrd)});
                F.push_back({"ElifBranches", WireAtom::makeSequence(std::move(Elifs))});
                if (D->ElseBranch)
                {
                    auto ElseA = encodeDeclSpliceBranchAtom(*D->ElseBranch, Source, Table, Cb);
                    if (!ElseA)
                    {
                        return std::unexpected(std::move(ElseA.error()));
                    }
                    F.push_back({"ElseBranch", std::move(*ElseA)});
                }
                else
                {
                    F.push_back({"ElseBranch", WireAtom::makeNull()});
                }
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                F.push_back({"ThenBranch", std::move(*ThenA)});
                break;
            }
        case frontend::ast::DeclKind::ComptimeFor:
            {
                KindName = "ComptimeDeclFor";
                const auto* D = static_cast<const frontend::ast::ComptimeDeclFor*>(Node);
                auto Attrs = encodeAttributesSeq(D->Attributes, Source, Table, Cb);
                auto LA = encodeDeclNameAtom(D->Label, Source, Table, Cb);
                auto HA = encodeForHeaderAtom(D->Header, Source, Table, Cb);
                auto BA = encodeDeclSpliceBranchAtom(D->Body, Source, Table, Cb);
                if (!Attrs || !LA || !HA || !BA)
                {
                    return std::unexpected(MetaError{MetaErrorKind::InvalidRecordPayload, "failed to encode ComptimeDeclFor", {}, std::nullopt, {}, MetaSectionKind::Bodies, 0U, 0ULL});
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"Body", std::move(*BA)});
                F.push_back({"ForTokenOrdinal", D->ForTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(D->ForTokenOrdinal) : WireAtom::makeNull()});
                F.push_back({"Header", std::move(*HA)});
                F.push_back({"Label", std::move(*LA)});
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                break;
            }
        case frontend::ast::DeclKind::ComptimeBlock:
            {
                KindName = "ComptimeBlockDecl";
                const auto* D = static_cast<const frontend::ast::ComptimeBlockDecl*>(Node);
                auto Attrs = encodeAttributesSeq(D->Attributes, Source, Table, Cb);
                auto BOrd = encodeAstStmt(D->Body, Source, Table, Cb);
                if (!Attrs || !BOrd)
                {
                    return std::unexpected(!Attrs ? std::move(Attrs.error()) : std::move(BOrd.error()));
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"Body", WireAtom::makeNodeOrdinal(*BOrd)});
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                break;
            }
        case frontend::ast::DeclKind::ComptimeBreak:
        case frontend::ast::DeclKind::ComptimeContinue:
            {
                const bool IsBreak = (Node->getKind() == frontend::ast::DeclKind::ComptimeBreak);
                KindName = IsBreak ? "ComptimeBreakDecl" : "ComptimeContinueDecl";
                const auto Slot = IsBreak ? static_cast<const frontend::ast::ComptimeBreakDecl*>(Node)->Slot : static_cast<const frontend::ast::ComptimeContinueDecl*>(Node)->Slot;
                const auto Label = IsBreak ? static_cast<const frontend::ast::ComptimeBreakDecl*>(Node)->Label : static_cast<const frontend::ast::ComptimeContinueDecl*>(Node)->Label;
                auto LA = encodeDeclNameAtom(Label, Source, Table, Cb);
                if (!LA)
                {
                    return std::unexpected(std::move(LA.error()));
                }
                F.push_back({"Label", std::move(*LA)});
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(Slot)))});
                break;
            }
        case frontend::ast::DeclKind::Splice:
            {
                KindName = "SpliceDecl";
                const auto* D = static_cast<const frontend::ast::SpliceDecl*>(Node);
                auto Attrs = encodeAttributesSeq(D->Attributes, Source, Table, Cb);
                auto SpOrd = encodeAstExpr(D->Splice, Source, Table, Cb);
                if (!Attrs || !SpOrd)
                {
                    return std::unexpected(!Attrs ? std::move(Attrs.error()) : std::move(SpOrd.error()));
                }
                F.push_back({"Attributes", std::move(*Attrs)});
                F.push_back({"EllipsisTokenOrdinal", D->EllipsisTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? WireAtom::makeUnsigned(D->EllipsisTokenOrdinal) : WireAtom::makeNull()});
                F.push_back({"IsPackExpansion", WireAtom::makeBool(D->IsPackExpansion)});
                F.push_back({"Slot", WireAtom::makeEnum(std::string(declSlotWireName(D->Slot)))});
                F.push_back({"Splice", WireAtom::makeNodeOrdinal(*SpOrd)});
                break;
            }
        case frontend::ast::DeclKind::Error:
            KindName = "ErrorDecl";
            break;
        }

        const std::uint32_t Ord = static_cast<std::uint32_t>(Table.Nodes.size());
        Table.Nodes.push_back({std::move(KindName), Cb.InternTokenOrigin(Source, Node->getSourceRange(), frontend::tokenizer::Token::InvalidPrePruneOrdinal), std::move(F)});
        Table.PointerToOrdinal.emplace(Node, Ord);
        return Ord;
    }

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
        Table.Nodes.push_back({"BaseItem", Cb.InternTokenOrigin(Source, Item.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal), std::move(Rec->RecordVal)});
        return Ord;
    }

    // ---- AST Post-Order Decoder ----

    namespace
    {
        struct AstDecoderContext
        {
                frontend::ast::ASTContext& AstCtx;
                const AstDecodeCallbacks& Cb;
                DecodedAstTable& Out;
                std::uint32_t CurrentIdx = 0U;

                std::expected<frontend::ast::TokenOrigin, MetaError> decOrigin(const WireAtom& A, bool Optional) const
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
                    return Cb.DecodeTokenOrigin(A.RefVal);
                }

                std::expected<core::SourceRange, MetaError> decSpan(const WireAtom& A) const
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

                std::expected<core::Name, MetaError> decName(const WireAtom& A) const
                {
                    if (A.Tag == AtomTag::Null)
                    {
                        return core::NAME_None;
                    }
                    if (A.Tag != AtomTag::Name)
                    {
                        return std::unexpected(makeAstError(Cb, "expected Name Atom"));
                    }
                    auto S = Cb.ReadString(A.RefVal);
                    if (!S)
                    {
                        return std::unexpected(std::move(S.error()));
                    }
                    return AstCtx.internName(*S);
                }

                std::expected<std::string_view, MetaError> decBlobStr(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Blob)
                    {
                        return std::unexpected(makeAstError(Cb, "expected Blob Atom"));
                    }
                    auto B = Cb.ReadBlob(A.RefVal);
                    if (!B)
                    {
                        return std::unexpected(std::move(B.error()));
                    }
                    return AstCtx.copyString(std::string_view(reinterpret_cast<const char*>(B->data()), B->size()));
                }

                std::expected<const frontend::ast::Expr*, MetaError> getExpr(const WireAtom& A, bool Optional) const
                {
                    if (A.Tag == AtomTag::Null)
                    {
                        return Optional ? std::expected<const frontend::ast::Expr*, MetaError>{nullptr} : std::unexpected(makeAstError(Cb, "required Expr ordinal is null"));
                    }
                    if (A.Tag != AtomTag::NodeOrdinal || A.NodeOrdinalVal >= CurrentIdx || Out.Exprs[A.NodeOrdinalVal] == nullptr)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid or non-post-order AST Expr ordinal"));
                    }
                    return Out.Exprs[A.NodeOrdinalVal];
                }

                std::expected<const frontend::ast::Stmt*, MetaError> getStmt(const WireAtom& A, bool Optional) const
                {
                    if (A.Tag == AtomTag::Null)
                    {
                        return Optional ? std::expected<const frontend::ast::Stmt*, MetaError>{nullptr} : std::unexpected(makeAstError(Cb, "required Stmt ordinal is null"));
                    }
                    if (A.Tag != AtomTag::NodeOrdinal || A.NodeOrdinalVal >= CurrentIdx || Out.Stmts[A.NodeOrdinalVal] == nullptr)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid or non-post-order AST Stmt ordinal"));
                    }
                    return Out.Stmts[A.NodeOrdinalVal];
                }

                std::expected<const frontend::ast::BlockStmt*, MetaError> getBlock(const WireAtom& A, bool Optional) const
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

                std::expected<const frontend::ast::Decl*, MetaError> getDecl(const WireAtom& A, bool Optional) const
                {
                    if (A.Tag == AtomTag::Null)
                    {
                        return Optional ? std::expected<const frontend::ast::Decl*, MetaError>{nullptr} : std::unexpected(makeAstError(Cb, "required Decl ordinal is null"));
                    }
                    if (A.Tag != AtomTag::NodeOrdinal || A.NodeOrdinalVal >= CurrentIdx || Out.Decls[A.NodeOrdinalVal] == nullptr)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid or non-post-order AST Decl ordinal"));
                    }
                    return Out.Decls[A.NodeOrdinalVal];
                }

                std::expected<const frontend::ast::TypeNode*, MetaError> getType(const WireAtom& A, bool Optional) const
                {
                    if (A.Tag == AtomTag::Null)
                    {
                        return Optional ? std::expected<const frontend::ast::TypeNode*, MetaError>{nullptr} : std::unexpected(makeAstError(Cb, "required TypeNode ordinal is null"));
                    }
                    if (A.Tag != AtomTag::NodeOrdinal || A.NodeOrdinalVal >= CurrentIdx || Out.Types[A.NodeOrdinalVal] == nullptr)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid or non-post-order AST TypeNode ordinal"));
                    }
                    return Out.Types[A.NodeOrdinalVal];
                }

                std::uint32_t optOrdinal(const WireAtom& A) const noexcept
                {
                    return (A.Tag == AtomTag::Unsigned) ? static_cast<std::uint32_t>(A.UnsignedVal) : frontend::tokenizer::Token::InvalidPrePruneOrdinal;
                }

                std::expected<frontend::ast::QuoteSubstitution, MetaError> decSub(const WireAtom& A, bool IsDynamicIdent) const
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
                        return frontend::ast::QuoteSubstitution{};
                    }
                    return Cb.DecodeSubstitution(A.QualifiedVal.OriginBuildUuid, A.QualifiedVal.Ref, IsDynamicIdent);
                }

                std::expected<frontend::ast::DeclName, MetaError> decDeclName(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected DeclName record"));
                    }
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
                    const auto* IdF = findAstField(A.RecordVal, "Identifier");
                    const auto* DynF = findAstField(A.RecordVal, "DynamicIdent");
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

                std::expected<frontend::ast::BindingName, MetaError> decBindingName(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected BindingName record"));
                    }
                    const auto* KindF = findAstField(A.RecordVal, "Kind");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
                    const auto* IdF = findAstField(A.RecordVal, "Identifier");
                    const auto* DynF = findAstField(A.RecordVal, "DynamicIdent");
                    if (!KindF || !SpanF || !IdF || !DynF || KindF->Value.Tag != AtomTag::Enum)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed BindingName"));
                    }
                    auto Sp = decSpan(SpanF->Value);
                    if (!Sp)
                    {
                        return std::unexpected(std::move(Sp.error()));
                    }
                    if (KindF->Value.EnumOrStringVal == "Discard")
                    {
                        return frontend::ast::BindingName::makeDiscard(*Sp);
                    }
                    if (KindF->Value.EnumOrStringVal == "DynamicIdent")
                    {
                        auto E = getExpr(DynF->Value, false);
                        if (!E || !frontend::ast::isa<frontend::ast::DynamicIdentExpr>(*E))
                        {
                            return std::unexpected(makeAstError(Cb, "invalid DynamicIdent in BindingName"));
                        }
                        return frontend::ast::BindingName{frontend::ast::cast<frontend::ast::DynamicIdentExpr>(*E), *Sp};
                    }
                    auto N = decName(IdF->Value);
                    if (!N)
                    {
                        return std::unexpected(std::move(N.error()));
                    }
                    return frontend::ast::BindingName{*N, *Sp};
                }

                std::expected<frontend::ast::Argument, MetaError> decArg(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected Argument record"));
                    }
                    const auto* LabelF = findAstField(A.RecordVal, "Label");
                    const auto* ValF = findAstField(A.RecordVal, "Value");
                    const auto* PackF = findAstField(A.RecordVal, "IsPackExpansion");
                    const auto* EllF = findAstField(A.RecordVal, "EllipsisTokenOrdinal");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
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
                    OutArg.IsPackExpansion = PackF->Value.BoolVal;
                    OutArg.EllipsisTokenOrdinal = optOrdinal(EllF->Value);
                    OutArg.Span = *Sp;
                    return OutArg;
                }

                std::expected<frontend::ast::MetaPath, MetaError> decMetaPath(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected MetaPath record"));
                    }
                    const auto* SegsF = findAstField(A.RecordVal, "Segments");
                    const auto* GArgsF = findAstField(A.RecordVal, "GenericArgs");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
                    if (!SegsF || !GArgsF || !SpanF || SegsF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed MetaPath"));
                    }
                    std::vector<frontend::ast::DeclName> Segs;
                    for (const auto& S : SegsF->Value.SequenceVal)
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
                        for (const auto& G : GArgsF->Value.SequenceVal)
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

                std::expected<frontend::ast::AttrItem, MetaError> decAttrItemFields(std::span<const WireField> F, core::SourceRange FallbackSpan) const
                {
                    const auto* PathF = findAstField(F, "Path");
                    const auto* HasArgsF = findAstField(F, "HasArgs");
                    const auto* ArgsF = findAstField(F, "Args");
                    const auto* SpanF = findAstField(F, "Span");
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
                    if (HasArgsF->Value.BoolVal)
                    {
                        std::vector<frontend::ast::Argument> Vec;
                        for (const auto& A : ArgsF->Value.SequenceVal)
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

                std::expected<std::span<const frontend::ast::Attribute>, MetaError> decAttrs(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "expected Attributes sequence"));
                    }
                    std::vector<frontend::ast::Attribute> OutAttrs;
                    for (const auto& Elem : A.SequenceVal)
                    {
                        if (Elem.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed Attribute"));
                        }
                        const auto* ItemsF = findAstField(Elem.RecordVal, "Items");
                        const auto* SpanF = findAstField(Elem.RecordVal, "Span");
                        if (!ItemsF || !SpanF || ItemsF->Value.Tag != AtomTag::Sequence)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed Attribute fields"));
                        }
                        std::vector<frontend::ast::AttrItem> Items;
                        for (const auto& I : ItemsF->Value.SequenceVal)
                        {
                            if (I.Tag != AtomTag::Record)
                            {
                                return std::unexpected(makeAstError(Cb, "malformed AttrItem in Attribute"));
                            }
                            auto Dec = decAttrItemFields(I.RecordVal, {});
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

                std::expected<std::span<const frontend::ast::Decorator>, MetaError> decDecos(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "expected Decorators sequence"));
                    }
                    std::vector<frontend::ast::Decorator> OutDecos;
                    for (const auto& Elem : A.SequenceVal)
                    {
                        if (Elem.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed Decorator"));
                        }
                        const auto* PathF = findAstField(Elem.RecordVal, "Path");
                        const auto* ArgsF = findAstField(Elem.RecordVal, "Args");
                        const auto* AtF = findAstField(Elem.RecordVal, "AtTokenOrdinal");
                        const auto* SpanF = findAstField(Elem.RecordVal, "Span");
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
                            for (const auto& ArgA : ArgsF->Value.SequenceVal)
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

                std::expected<frontend::ast::SpliceItem, MetaError> decSpliceItem(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected SpliceItem record"));
                    }
                    const auto* SpF = findAstField(A.RecordVal, "Splice");
                    const auto* PackF = findAstField(A.RecordVal, "IsPackExpansion");
                    const auto* EllF = findAstField(A.RecordVal, "EllipsisTokenOrdinal");
                    if (!SpF || !PackF || !EllF || PackF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed SpliceItem"));
                    }
                    auto E = getExpr(SpF->Value, false);
                    if (!E || !frontend::ast::isa<frontend::ast::SpliceExpr>(*E))
                    {
                        return std::unexpected(makeAstError(Cb, "invalid SpliceExpr in SpliceItem"));
                    }
                    return frontend::ast::SpliceItem{frontend::ast::cast<frontend::ast::SpliceExpr>(*E), PackF->Value.BoolVal, optOrdinal(EllF->Value)};
                }

                std::expected<frontend::ast::ParamList, MetaError> decParamList(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected ParamList record"));
                    }
                    const auto* ParamsF = findAstField(A.RecordVal, "Params");
                    const auto* VarF = findAstField(A.RecordVal, "HasCVariadic");
                    const auto* VSpanF = findAstField(A.RecordVal, "VariadicSpan");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
                    if (!ParamsF || !VarF || !VSpanF || !SpanF || ParamsF->Value.Tag != AtomTag::Sequence || VarF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ParamList"));
                    }
                    std::vector<frontend::ast::Param> Params;
                    for (const auto& PA : ParamsF->Value.SequenceVal)
                    {
                        if (PA.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed Param"));
                        }
                        const auto* IsSpF = findAstField(PA.RecordVal, "IsSplice");
                        const auto* IntroF = findAstField(PA.RecordVal, "IntroducerOrigin");
                        const auto* PSpF = findAstField(PA.RecordVal, "Span");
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
                        if (IsSpF->Value.BoolVal)
                        {
                            const auto* SpF = findAstField(PA.RecordVal, "Splice");
                            auto Sp = SpF ? decSpliceItem(SpF->Value) : std::unexpected(makeAstError(Cb, "missing Splice in Param"));
                            if (!Sp)
                            {
                                return std::unexpected(std::move(Sp.error()));
                            }
                            Params.push_back({*Sp, *Intro, *PSp});
                        }
                        else
                        {
                            const auto* FwdF = findAstField(PA.RecordVal, "IsForward");
                            const auto* PackF = findAstField(PA.RecordVal, "IsPack");
                            const auto* EllF = findAstField(PA.RecordVal, "EllipsisTokenOrdinal");
                            const auto* NameF = findAstField(PA.RecordVal, "Name");
                            const auto* TypeF = findAstField(PA.RecordVal, "Type");
                            const auto* DefF = findAstField(PA.RecordVal, "DefaultValue");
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
                            Params.push_back({frontend::ast::NormalParam{FwdF->Value.BoolVal, PackF->Value.BoolVal, optOrdinal(EllF->Value), *BN, *T, *Def}, *Intro, *PSp});
                        }
                    }
                    auto VSp = decSpan(VSpanF->Value);
                    auto Sp = decSpan(SpanF->Value);
                    if (!VSp || !Sp)
                    {
                        return std::unexpected(!VSp ? std::move(VSp.error()) : std::move(Sp.error()));
                    }
                    return frontend::ast::ParamList{AstCtx.copySpan(Params), VarF->Value.BoolVal, *VSp, *Sp};
                }

                std::expected<const frontend::ast::DeclModifiers*, MetaError> decModifiers(const WireAtom& A) const
                {
                    if (A.Tag == AtomTag::Null)
                    {
                        return nullptr;
                    }
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected DeclModifiers record"));
                    }
                    const auto* AttrsF = findAstField(A.RecordVal, "Attributes");
                    const auto* DecosF = findAstField(A.RecordVal, "Decorators");
                    const auto* TplF = findAstField(A.RecordVal, "Template");
                    const auto* VisF = findAstField(A.RecordVal, "Visibility");
                    const auto* StatF = findAstField(A.RecordVal, "IsStatic");
                    const auto* CtF = findAstField(A.RecordVal, "IsComptime");
                    const auto* AsyncF = findAstField(A.RecordVal, "IsAsync");
                    const auto* GenF = findAstField(A.RecordVal, "IsGenerator");
                    const auto* ASpanF = findAstField(A.RecordVal, "AsyncSpan");
                    const auto* GSpanF = findAstField(A.RecordVal, "GeneratorSpan");
                    if (!AttrsF || !DecosF || !TplF || !VisF || !StatF || !CtF || !AsyncF || !GenF || !ASpanF || !GSpanF || VisF->Value.Tag != AtomTag::Enum || StatF->Value.Tag != AtomTag::Bool || CtF->Value.Tag != AtomTag::Bool || AsyncF->Value.Tag != AtomTag::Bool || GenF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed DeclModifiers"));
                    }
                    auto Attrs = decAttrs(AttrsF->Value);
                    auto Decos = decDecos(DecosF->Value);
                    const auto Vis = parseVisibilityWire(VisF->Value.EnumOrStringVal);
                    auto ASp = decSpan(ASpanF->Value);
                    auto GSp = decSpan(GSpanF->Value);
                    if (!Attrs || !Decos || !Vis || !ASp || !GSp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid DeclModifiers subfields"));
                    }
                    const frontend::ast::TemplateHeader* TplPtr = nullptr;
                    if (TplF->Value.Tag == AtomTag::Record)
                    {
                        const auto* TParamsF = findAstField(TplF->Value.RecordVal, "Params");
                        const auto* WhereF = findAstField(TplF->Value.RecordVal, "Where");
                        const auto* TSpanF = findAstField(TplF->Value.RecordVal, "Span");
                        if (!TParamsF || !WhereF || !TSpanF || TParamsF->Value.Tag != AtomTag::Sequence)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed TemplateHeader"));
                        }
                        std::vector<frontend::ast::TemplateParam> TParams;
                        for (const auto& TPA : TParamsF->Value.SequenceVal)
                        {
                            if (TPA.Tag != AtomTag::Record)
                            {
                                return std::unexpected(makeAstError(Cb, "malformed TemplateParam"));
                            }
                            const auto* IsSpF = findAstField(TPA.RecordVal, "IsSplice");
                            const auto* IntroF = findAstField(TPA.RecordVal, "IntroducerOrigin");
                            const auto* PSpF = findAstField(TPA.RecordVal, "Span");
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
                            if (IsSpF->Value.BoolVal)
                            {
                                const auto* SpF = findAstField(TPA.RecordVal, "Splice");
                                auto Sp = SpF ? decSpliceItem(SpF->Value) : std::unexpected(makeAstError(Cb, "missing Splice"));
                                if (!Sp)
                                {
                                    return std::unexpected(std::move(Sp.error()));
                                }
                                TParams.push_back({*Sp, *Intro, *PSp});
                            }
                            else
                            {
                                const auto* NameF = findAstField(TPA.RecordVal, "Name");
                                const auto* TypeF = findAstField(TPA.RecordVal, "Type");
                                const auto* PackF = findAstField(TPA.RecordVal, "IsPack");
                                const auto* EllF = findAstField(TPA.RecordVal, "EllipsisTokenOrdinal");
                                const auto* DefF = findAstField(TPA.RecordVal, "DefaultValue");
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
                                TParams.push_back({frontend::ast::NormalTemplateParam{*DN, *T, PackF->Value.BoolVal, optOrdinal(EllF->Value), *Def}, *Intro, *PSp});
                            }
                        }
                        const frontend::ast::WhereClause* WherePtr = nullptr;
                        if (WhereF->Value.Tag == AtomTag::Record)
                        {
                            const auto* WItemsF = findAstField(WhereF->Value.RecordVal, "Items");
                            const auto* WSpanF = findAstField(WhereF->Value.RecordVal, "Span");
                            if (!WItemsF || !WSpanF || WItemsF->Value.Tag != AtomTag::Sequence)
                            {
                                return std::unexpected(makeAstError(Cb, "malformed WhereClause"));
                            }
                            std::vector<frontend::ast::WhereItem> WItems;
                            for (const auto& WIA : WItemsF->Value.SequenceVal)
                            {
                                if (WIA.Tag != AtomTag::Record)
                                {
                                    return std::unexpected(makeAstError(Cb, "malformed WhereItem"));
                                }
                                const auto* PredF = findAstField(WIA.RecordVal, "Predicate");
                                const auto* PackOrigF = findAstField(WIA.RecordVal, "PackExpansionOrigin");
                                const auto* WISpanF = findAstField(WIA.RecordVal, "Span");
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
                    Mod->IsStatic = StatF->Value.BoolVal;
                    Mod->IsComptime = CtF->Value.BoolVal;
                    Mod->IsAsync = AsyncF->Value.BoolVal;
                    Mod->IsGenerator = GenF->Value.BoolVal;
                    Mod->AsyncSpan = *ASp;
                    Mod->GeneratorSpan = *GSp;
                    return Mod;
                }

                std::expected<const frontend::ast::BindingTarget*, MetaError> decBindingTarget(const WireAtom& A) const
                {
                    if (A.Tag == AtomTag::Null)
                    {
                        return nullptr;
                    }
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected BindingTarget record"));
                    }
                    const auto* IsTupF = findAstField(A.RecordVal, "IsTuple");
                    const auto* IntroF = findAstField(A.RecordVal, "IntroducerOrigin");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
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
                    if (IsTupF->Value.BoolVal)
                    {
                        const auto* ElemsF = findAstField(A.RecordVal, "Elements");
                        if (!ElemsF || ElemsF->Value.Tag != AtomTag::Sequence)
                        {
                            return std::unexpected(makeAstError(Cb, "missing Elements in tuple BindingTarget"));
                        }
                        std::vector<frontend::ast::TupleBindingItem> Items;
                        for (const auto& IA : ElemsF->Value.SequenceVal)
                        {
                            if (IA.Tag != AtomTag::Record)
                            {
                                return std::unexpected(makeAstError(Cb, "malformed TupleBindingItem"));
                            }
                            const auto* IsRestF = findAstField(IA.RecordVal, "IsRest");
                            const auto* ISpF = findAstField(IA.RecordVal, "Span");
                            if (!IsRestF || !ISpF || IsRestF->Value.Tag != AtomTag::Bool)
                            {
                                return std::unexpected(makeAstError(Cb, "malformed TupleBindingItem fields"));
                            }
                            auto ISp = decSpan(ISpF->Value);
                            if (!ISp)
                            {
                                return std::unexpected(std::move(ISp.error()));
                            }
                            if (IsRestF->Value.BoolVal)
                            {
                                const auto* RIntroF = findAstField(IA.RecordVal, "IntroducerOrigin");
                                const auto* RNameF = findAstField(IA.RecordVal, "Name");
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
                                const auto* SubF = findAstField(IA.RecordVal, "SubTarget");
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
                    const auto* NameF = findAstField(A.RecordVal, "Name");
                    auto BN = NameF ? decBindingName(NameF->Value) : std::unexpected(makeAstError(Cb, "missing BindingName"));
                    if (!BN)
                    {
                        return std::unexpected(std::move(BN.error()));
                    }
                    return AstCtx.make<frontend::ast::BindingTarget>(*BN, *Intro, *Sp);
                }

                std::expected<frontend::ast::StmtInit, MetaError> decStmtInit(const WireAtom& A) const
                {
                    if (A.Tag == AtomTag::Null)
                    {
                        return frontend::ast::StmtInit{};
                    }
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected StmtInit record"));
                    }
                    const auto* KindF = findAstField(A.RecordVal, "Kind");
                    if (!KindF || KindF->Value.Tag != AtomTag::Enum)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed StmtInit"));
                    }
                    if (KindF->Value.EnumOrStringVal == "Decl")
                    {
                        const auto* DF = findAstField(A.RecordVal, "Decl");
                        auto D = DF ? getDecl(DF->Value, false) : std::unexpected(makeAstError(Cb, "missing Decl in StmtInit"));
                        if (!D)
                        {
                            return std::unexpected(std::move(D.error()));
                        }
                        return frontend::ast::StmtInit::makeDecl(*D);
                    }
                    const auto* SF = findAstField(A.RecordVal, "Stmts");
                    if (!SF || SF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "missing Stmts in StmtInit"));
                    }
                    std::vector<const frontend::ast::Stmt*> Vec;
                    for (const auto& SA : SF->Value.SequenceVal)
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

                std::expected<frontend::ast::InitExprHeader, MetaError> decInitExprHeader(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected InitExprHeader record"));
                    }
                    const auto* InitF = findAstField(A.RecordVal, "Init");
                    const auto* CondF = findAstField(A.RecordVal, "Condition");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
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

                std::expected<frontend::ast::ForHeader, MetaError> decForHeader(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected ForHeader record"));
                    }
                    const auto* IsInF = findAstField(A.RecordVal, "IsForIn");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
                    if (!IsInF || !SpanF || IsInF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ForHeader"));
                    }
                    auto Sp = decSpan(SpanF->Value);
                    if (!Sp)
                    {
                        return std::unexpected(std::move(Sp.error()));
                    }
                    if (IsInF->Value.BoolVal)
                    {
                        const auto* ModeF = findAstField(A.RecordVal, "BindingMode");
                        const auto* TargetF = findAstField(A.RecordVal, "Target");
                        const auto* TypeF = findAstField(A.RecordVal, "Type");
                        const auto* IterF = findAstField(A.RecordVal, "Iterable");
                        if (!ModeF || !TargetF || !TypeF || !IterF || ModeF->Value.Tag != AtomTag::Enum)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed ForInHeader"));
                        }
                        const auto Mode = parseForInModeWire(ModeF->Value.EnumOrStringVal);
                        auto Target = decBindingTarget(TargetF->Value);
                        auto Type = getType(TypeF->Value, true);
                        auto Iter = getExpr(IterF->Value, false);
                        if (!Mode || !Target || !Type || !Iter)
                        {
                            return std::unexpected(makeAstError(Cb, "invalid ForInHeader subfields"));
                        }
                        return frontend::ast::ForHeader{frontend::ast::ForInHeader{*Mode, *Target, *Type, *Iter, *Sp}, *Sp};
                    }
                    const auto* InitF = findAstField(A.RecordVal, "Init");
                    const auto* CondF = findAstField(A.RecordVal, "Condition");
                    const auto* StepsF = findAstField(A.RecordVal, "StepStmts");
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
                    for (const auto& SA : StepsF->Value.SequenceVal)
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

                std::expected<frontend::ast::BaseType, MetaError> decBaseType(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected BaseType record"));
                    }
                    const auto* TypeF = findAstField(A.RecordVal, "Type");
                    const auto* PackF = findAstField(A.RecordVal, "IsPackExpansion");
                    const auto* EllF = findAstField(A.RecordVal, "EllipsisTokenOrdinal");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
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
                    return frontend::ast::BaseType{*T, PackF->Value.BoolVal, optOrdinal(EllF->Value), *Sp};
                }

                std::expected<frontend::ast::ComptimeBaseBranch, MetaError> decComptimeBaseBranch(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected ComptimeBaseBranch"));
                    }
                    const auto* IsBlkF = findAstField(A.RecordVal, "IsSpliceBlock");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
                    if (!IsBlkF || !SpanF || IsBlkF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ComptimeBaseBranch"));
                    }
                    auto Sp = decSpan(SpanF->Value);
                    if (!Sp)
                    {
                        return std::unexpected(std::move(Sp.error()));
                    }
                    if (IsBlkF->Value.BoolVal)
                    {
                        const auto* ItemsF = findAstField(A.RecordVal, "Items");
                        if (!ItemsF || ItemsF->Value.Tag != AtomTag::Sequence)
                        {
                            return std::unexpected(makeAstError(Cb, "missing Items in ComptimeBaseBranch"));
                        }
                        std::vector<frontend::ast::BaseItem> Items;
                        for (const auto& IA : ItemsF->Value.SequenceVal)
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
                    const auto* SingleF = findAstField(A.RecordVal, "SingleBase");
                    auto BT = SingleF ? decBaseType(SingleF->Value) : std::unexpected(makeAstError(Cb, "missing SingleBase"));
                    if (!BT)
                    {
                        return std::unexpected(std::move(BT.error()));
                    }
                    return frontend::ast::ComptimeBaseBranch{*BT, *Sp};
                }

                std::expected<frontend::ast::BaseItem, MetaError> decBaseItemFields(std::span<const WireField> F, core::SourceRange FallbackSpan) const
                {
                    const auto* IsIfF = findAstField(F, "IsComptimeIf");
                    const auto* SpanF = findAstField(F, "Span");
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
                    if (!IsIfF->Value.BoolVal)
                    {
                        const auto* BF = findAstField(F, "Base");
                        auto BT = BF ? decBaseType(BF->Value) : std::unexpected(makeAstError(Cb, "missing Base in BaseItem"));
                        if (!BT)
                        {
                            return std::unexpected(std::move(BT.error()));
                        }
                        return frontend::ast::BaseItem{*BT, Sp};
                    }
                    const auto* CIfF = findAstField(F, "ComptimeIf");
                    if (!CIfF || CIfF->Value.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "missing ComptimeIf in BaseItem"));
                    }
                    const auto* CondF = findAstField(CIfF->Value.RecordVal, "Condition");
                    const auto* ThenF = findAstField(CIfF->Value.RecordVal, "ThenBranch");
                    const auto* ElifsF = findAstField(CIfF->Value.RecordVal, "ElifBranches");
                    const auto* ElseF = findAstField(CIfF->Value.RecordVal, "ElseBranch");
                    const auto* IfSpF = findAstField(CIfF->Value.RecordVal, "Span");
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
                    for (const auto& EA : ElifsF->Value.SequenceVal)
                    {
                        if (EA.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed ComptimeBaseElifBranch"));
                        }
                        const auto* EC = findAstField(EA.RecordVal, "Condition");
                        const auto* EB = findAstField(EA.RecordVal, "Branch");
                        const auto* ES = findAstField(EA.RecordVal, "Span");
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

                std::expected<frontend::ast::BaseItem, MetaError> decBaseItem(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected BaseItem record"));
                    }
                    return decBaseItemFields(A.RecordVal, {});
                }

                std::expected<std::span<const frontend::ast::TypeSegmentSuffix>, MetaError> decSuffixes(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "expected Suffixes sequence"));
                    }
                    std::vector<frontend::ast::TypeSegmentSuffix> Vec;
                    for (const auto& SA : A.SequenceVal)
                    {
                        if (SA.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed TypeSegmentSuffix"));
                        }
                        const auto* IsGF = findAstField(SA.RecordVal, "IsGenericArgs");
                        const auto* SpF = findAstField(SA.RecordVal, "Span");
                        if (!IsGF || !SpF || IsGF->Value.Tag != AtomTag::Bool)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed TypeSegmentSuffix fields"));
                        }
                        auto Sp = decSpan(SpF->Value);
                        if (!Sp)
                        {
                            return std::unexpected(std::move(Sp.error()));
                        }
                        if (IsGF->Value.BoolVal)
                        {
                            const auto* GAF = findAstField(SA.RecordVal, "GenericArgs");
                            if (!GAF || GAF->Value.Tag != AtomTag::Sequence)
                            {
                                return std::unexpected(makeAstError(Cb, "missing GenericArgs"));
                            }
                            std::vector<frontend::ast::GenericArg> Args;
                            for (const auto& GA : GAF->Value.SequenceVal)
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
                            const auto* PIF = findAstField(SA.RecordVal, "PackIndex");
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

                std::expected<std::span<const frontend::ast::TypeSegment>, MetaError> decTypeSegments(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "expected TypeSegments sequence"));
                    }
                    std::vector<frontend::ast::TypeSegment> Segs;
                    for (const auto& SA : A.SequenceVal)
                    {
                        if (SA.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed TypeSegment"));
                        }
                        const auto* IsSpF = findAstField(SA.RecordVal, "IsSplice");
                        const auto* SufF = findAstField(SA.RecordVal, "Suffixes");
                        const auto* SpF = findAstField(SA.RecordVal, "Span");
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
                        if (IsSpF->Value.BoolVal)
                        {
                            const auto* SF = findAstField(SA.RecordVal, "Splice");
                            auto E = SF ? getExpr(SF->Value, false) : std::unexpected(makeAstError(Cb, "missing Splice"));
                            if (!E || !frontend::ast::isa<frontend::ast::SpliceExpr>(*E))
                            {
                                return std::unexpected(makeAstError(Cb, "invalid SpliceExpr in TypeSegment"));
                            }
                            Segs.push_back({frontend::ast::cast<frontend::ast::SpliceExpr>(*E), *Suf, *Sp});
                        }
                        else
                        {
                            const auto* NF = findAstField(SA.RecordVal, "Name");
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

                std::expected<frontend::ast::QuoteToken, MetaError> decQuoteToken(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected QuoteToken record"));
                    }
                    const auto* KindF = findAstField(A.RecordVal, "Kind");
                    const auto* SpanF = findAstField(A.RecordVal, "Span");
                    if (!KindF || !SpanF || KindF->Value.Tag != AtomTag::Enum)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed QuoteToken"));
                    }
                    auto Sp = decSpan(SpanF->Value);
                    if (!Sp)
                    {
                        return std::unexpected(std::move(Sp.error()));
                    }
                    const std::string_view K = KindF->Value.EnumOrStringVal;
                    if (K == "RawToken")
                    {
                        const auto* TKF = findAstField(A.RecordVal, "TokenKind");
                        const auto* OrdF = findAstField(A.RecordVal, "PrePruneOrdinal");
                        const auto* PKF = findAstField(A.RecordVal, "PayloadKind");
                        if (!TKF || !OrdF || !PKF || TKF->Value.Tag != AtomTag::Enum || PKF->Value.Tag != AtomTag::Enum)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed RawToken"));
                        }
                        const auto TK = parseTokenKindWire(TKF->Value.EnumOrStringVal);
                        if (!TK)
                        {
                            return std::unexpected(makeAstError(Cb, "unknown TokenKind in QuoteToken"));
                        }
                        frontend::ast::QuoteRawToken Raw{*TK, optOrdinal(OrdF->Value), std::monostate{}};
                        const std::string_view PK = PKF->Value.EnumOrStringVal;
                        if (PK == "Name")
                        {
                            const auto* NF = findAstField(A.RecordVal, "Name");
                            auto N = NF ? decName(NF->Value) : std::unexpected(makeAstError(Cb, "missing Name"));
                            if (!N)
                            {
                                return std::unexpected(std::move(N.error()));
                            }
                            Raw.Payload = *N;
                        }
                        else if (PK == "Numeric")
                        {
                            const auto* BF = findAstField(A.RecordVal, "Base");
                            const auto* RF = findAstField(A.RecordVal, "Raw");
                            const auto Base = (BF && BF->Value.Tag == AtomTag::Enum) ? parseNumericBase(BF->Value.EnumOrStringVal) : std::nullopt;
                            auto RawStr = RF ? decBlobStr(RF->Value) : std::unexpected(makeAstError(Cb, "missing Raw"));
                            if (!Base || !RawStr)
                            {
                                return std::unexpected(makeAstError(Cb, "malformed QuoteNumericPayload"));
                            }
                            Raw.Payload = frontend::ast::QuoteNumericPayload{*Base, *RawStr};
                        }
                        else if (PK == "String")
                        {
                            const auto* MF = findAstField(A.RecordVal, "Mode");
                            const auto* DF = findAstField(A.RecordVal, "Decoded");
                            const auto Mode = (MF && MF->Value.Tag == AtomTag::Enum) ? parseStringMode(MF->Value.EnumOrStringVal) : std::nullopt;
                            auto DecStr = DF ? decBlobStr(DF->Value) : std::unexpected(makeAstError(Cb, "missing Decoded"));
                            if (!Mode || !DecStr)
                            {
                                return std::unexpected(makeAstError(Cb, "malformed QuoteStringPayload"));
                            }
                            Raw.Payload = frontend::ast::QuoteStringPayload{*Mode, *DecStr};
                        }
                        else if (PK == "Char")
                        {
                            const auto* VF = findAstField(A.RecordVal, "CharValue");
                            const auto* RF = findAstField(A.RecordVal, "CharRaw");
                            if (!VF || !RF || VF->Value.Tag != AtomTag::Unsigned || RF->Value.Tag != AtomTag::Bool)
                            {
                                return std::unexpected(makeAstError(Cb, "malformed QuoteCharPayload"));
                            }
                            Raw.Payload = frontend::ast::QuoteCharPayload{static_cast<char32_t>(VF->Value.UnsignedVal), RF->Value.BoolVal};
                        }
                        return frontend::ast::QuoteToken::makeRaw(*Sp, Raw);
                    }
                    if (K == "Splice" || K == "DynamicIdent" || K == "Substitution")
                    {
                        const auto* InnerF = findAstField(A.RecordVal, "Inner");
                        const auto* DSpF = findAstField(A.RecordVal, "DollarSpan");
                        const auto* SubF = findAstField(A.RecordVal, "Substitution");
                        const auto* DynF = findAstField(A.RecordVal, "IsDynamicIdent");
                        if (!InnerF || !DSpF || !SubF || !DynF || DynF->Value.Tag != AtomTag::Bool)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed QuotePlaceholderPayload"));
                        }
                        auto Inner = getExpr(InnerF->Value, true);
                        auto DOrig = decOrigin(DSpF->Value, true);
                        auto Sub = decSub(SubF->Value, DynF->Value.BoolVal);
                        if (!Inner || !DOrig || !Sub)
                        {
                            return std::unexpected(makeAstError(Cb, "invalid QuotePlaceholderPayload subfields"));
                        }
                        const auto QK = (K == "Splice") ? frontend::ast::QuoteTokenKind::Splice : (K == "DynamicIdent" ? frontend::ast::QuoteTokenKind::DynamicIdent : frontend::ast::QuoteTokenKind::Substitution);
                        return frontend::ast::QuoteToken::makePlaceholder(QK, *Sp, {*Inner, DOrig->Span, DOrig->PrePruneOrdinal, *Sub, DynF->Value.BoolVal});
                    }
                    if (K == "SpliceBraceGroup" || K == "EscapedSpliceGroup" || K == "DelimitedGroup")
                    {
                        const auto* OpenF = findAstField(A.RecordVal, "OpenOrigin");
                        const auto* CloseF = findAstField(A.RecordVal, "CloseOrigin");
                        const auto* DelimF = findAstField(A.RecordVal, "Delimiter");
                        const auto* DolF = findAstField(A.RecordVal, "DollarCount");
                        const auto* DynF = findAstField(A.RecordVal, "IsDynamicIdent");
                        const auto* ChildF = findAstField(A.RecordVal, "Children");
                        if (!OpenF || !CloseF || !DelimF || !DolF || !DynF || !ChildF || DelimF->Value.Tag != AtomTag::Enum || DolF->Value.Tag != AtomTag::Unsigned || DynF->Value.Tag != AtomTag::Bool || ChildF->Value.Tag != AtomTag::Sequence)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed QuoteGroupPayload"));
                        }
                        auto Open = decOrigin(OpenF->Value, true);
                        auto Close = decOrigin(CloseF->Value, true);
                        const auto Delim = parseQuoteDelimWire(DelimF->Value.EnumOrStringVal);
                        if (!Open || !Close || !Delim)
                        {
                            return std::unexpected(makeAstError(Cb, "invalid QuoteGroupPayload subfields"));
                        }
                        std::vector<frontend::ast::QuoteToken> Children;
                        for (const auto& CA : ChildF->Value.SequenceVal)
                        {
                            auto Child = decQuoteToken(CA);
                            if (!Child)
                            {
                                return std::unexpected(std::move(Child.error()));
                            }
                            Children.push_back(*Child);
                        }
                        const auto QK = (K == "SpliceBraceGroup") ? frontend::ast::QuoteTokenKind::SpliceBraceGroup : (K == "EscapedSpliceGroup" ? frontend::ast::QuoteTokenKind::EscapedSpliceGroup : frontend::ast::QuoteTokenKind::DelimitedGroup);
                        return frontend::ast::QuoteToken::makeGroup(QK, *Sp, {AstCtx.copySpan(Children), Open->Span, Close->Span, Open->PrePruneOrdinal, Close->PrePruneOrdinal, static_cast<std::uint32_t>(DolF->Value.UnsignedVal), *Delim, DynF->Value.BoolVal});
                    }
                    return std::unexpected(makeAstError(Cb, "unknown QuoteToken kind"));
                }

                std::expected<frontend::ast::DeclSpliceBranch, MetaError> decDeclSpliceBranch(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected DeclSpliceBranch"));
                    }
                    const auto* IsSpF = findAstField(A.RecordVal, "IsSpliceDecl");
                    const auto* SpF = findAstField(A.RecordVal, "Span");
                    if (!IsSpF || !SpF || IsSpF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed DeclSpliceBranch"));
                    }
                    auto Sp = decSpan(SpF->Value);
                    if (!Sp)
                    {
                        return std::unexpected(std::move(Sp.error()));
                    }
                    if (IsSpF->Value.BoolVal)
                    {
                        const auto* SF = findAstField(A.RecordVal, "SpliceDecl");
                        auto D = SF ? getDecl(SF->Value, false) : std::unexpected(makeAstError(Cb, "missing SpliceDecl"));
                        if (!D || !frontend::ast::isa<frontend::ast::SpliceDecl>(*D))
                        {
                            return std::unexpected(makeAstError(Cb, "invalid SpliceDecl"));
                        }
                        return frontend::ast::DeclSpliceBranch{frontend::ast::cast<frontend::ast::SpliceDecl>(*D), *Sp};
                    }
                    const auto* DF = findAstField(A.RecordVal, "Decls");
                    if (!DF || DF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "missing Decls in DeclSpliceBranch"));
                    }
                    std::vector<const frontend::ast::Decl*> Decls;
                    for (const auto& DA : DF->Value.SequenceVal)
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

                std::expected<frontend::ast::ComptimeStmtBranch, MetaError> decComptimeStmtBranch(const WireAtom& A) const
                {
                    if (A.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "expected ComptimeStmtBranch"));
                    }
                    const auto* KindF = findAstField(A.RecordVal, "Kind");
                    const auto* NodeF = findAstField(A.RecordVal, "Node");
                    const auto* SpF = findAstField(A.RecordVal, "Span");
                    if (!KindF || !NodeF || !SpF || KindF->Value.Tag != AtomTag::Enum)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ComptimeStmtBranch"));
                    }
                    auto Sp = decSpan(SpF->Value);
                    if (!Sp)
                    {
                        return std::unexpected(std::move(Sp.error()));
                    }
                    if (KindF->Value.EnumOrStringVal == "Block")
                    {
                        auto B = getBlock(NodeF->Value, false);
                        if (!B)
                        {
                            return std::unexpected(std::move(B.error()));
                        }
                        return frontend::ast::ComptimeStmtBranch{*B, *Sp};
                    }
                    if (KindF->Value.EnumOrStringVal == "SpliceBlock")
                    {
                        auto S = getStmt(NodeF->Value, false);
                        if (!S || !frontend::ast::isa<frontend::ast::SpliceBlockStmt>(*S))
                        {
                            return std::unexpected(makeAstError(Cb, "invalid SpliceBlockStmt"));
                        }
                        return frontend::ast::ComptimeStmtBranch{frontend::ast::cast<frontend::ast::SpliceBlockStmt>(*S), *Sp};
                    }
                    auto D = getDecl(NodeF->Value, false);
                    if (!D || !frontend::ast::isa<frontend::ast::SpliceDecl>(*D))
                    {
                        return std::unexpected(makeAstError(Cb, "invalid SpliceDecl"));
                    }
                    return frontend::ast::ComptimeStmtBranch{frontend::ast::cast<frontend::ast::SpliceDecl>(*D), *Sp};
                }
        };
    } // namespace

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

            // ---- Types ----
            if (K == "PointerType" || K == "ReferenceType")
            {
                const auto* InnerF = findAstField(F, "Inner");
                const auto* ConstF = findAstField(F, "IsConst");
                const auto* PrefF = findAstField(F, "PrefixSpan");
                if (!InnerF || !ConstF || !PrefF || ConstF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Pointer/ReferenceType"));
                }
                auto Inner = Ctx.getType(InnerF->Value, false);
                auto Pref = Ctx.decSpan(PrefF->Value);
                if (!Inner || !Pref)
                {
                    return std::unexpected(!Inner ? std::move(Inner.error()) : std::move(Pref.error()));
                }
                Out.Types[I] = (K == "PointerType") ? static_cast<const frontend::ast::TypeNode*>(AstCtx.make<frontend::ast::PointerType>(*Inner, ConstF->Value.BoolVal, *Pref, Span)) : static_cast<const frontend::ast::TypeNode*>(AstCtx.make<frontend::ast::ReferenceType>(*Inner, ConstF->Value.BoolVal, *Pref, Span));
            }
            else if (K == "NamedType")
            {
                const auto* SegsF = findAstField(F, "Segments");
                auto Segs = SegsF ? Ctx.decTypeSegments(SegsF->Value) : std::unexpected(makeAstError(Cb, "malformed NamedType"));
                if (!Segs)
                {
                    return std::unexpected(std::move(Segs.error()));
                }
                Out.Types[I] = AstCtx.make<frontend::ast::NamedType>(*Segs, Span);
            }
            else if (K == "FuncType")
            {
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* SpellF = findAstField(F, "Spelling");
                const auto* ParamsF = findAstField(F, "Params");
                const auto* VarF = findAstField(F, "HasCVariadic");
                const auto* VSpF = findAstField(F, "VariadicSpan");
                const auto* RetF = findAstField(F, "ReturnType");
                if (!AttrsF || !SpellF || !ParamsF || !VarF || !VSpF || !RetF || SpellF->Value.Tag != AtomTag::Enum || ParamsF->Value.Tag != AtomTag::Sequence || VarF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed FuncType"));
                }
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                const auto Spell = parseFuncTypeSpelling(SpellF->Value.EnumOrStringVal);
                auto VSp = Ctx.decSpan(VSpF->Value);
                auto Ret = Ctx.getType(RetF->Value, true);
                if (!Attrs || !Spell || !VSp || !Ret)
                {
                    return std::unexpected(makeAstError(Cb, "invalid FuncType subfields"));
                }
                std::vector<frontend::ast::FuncTypeParam> Params;
                for (const auto& PA : ParamsF->Value.SequenceVal)
                {
                    auto BT = Ctx.decBaseType(PA);
                    if (!BT)
                    {
                        return std::unexpected(std::move(BT.error()));
                    }
                    Params.push_back(*BT);
                }
                Out.Types[I] = AstCtx.make<frontend::ast::FuncType>(*Attrs, *Spell, AstCtx.copySpan(Params), VarF->Value.BoolVal, *VSp, *Ret, Span);
            }
            else if (K == "ParenType")
            {
                const auto* InnerF = findAstField(F, "Inner");
                const auto* SufF = findAstField(F, "Suffixes");
                const auto* TailF = findAstField(F, "TailSegments");
                if (!InnerF || !SufF || !TailF)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ParenType"));
                }
                auto Inner = Ctx.getExpr(InnerF->Value, false);
                auto Suf = Ctx.decSuffixes(SufF->Value);
                auto Tail = Ctx.decTypeSegments(TailF->Value);
                if (!Inner || !Suf || !Tail)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ParenType subfields"));
                }
                Out.Types[I] = AstCtx.make<frontend::ast::ParenType>(*Inner, *Suf, *Tail, Span);
            }
            else if (K == "ErrorType")
            {
                Out.Types[I] = AstCtx.make<frontend::ast::ErrorType>(Span);
            }
            // ---- Standalone AttrItem / BaseItem roots ----
            else if (K == "AttrItem")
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
            // ---- Expressions ----
            else if (K == "IntegerLiteralExpr")
            {
                const auto* BaseF = findAstField(F, "Base");
                const auto* RawF = findAstField(F, "RawText");
                const auto Base = (BaseF && BaseF->Value.Tag == AtomTag::Enum) ? parseNumericBase(BaseF->Value.EnumOrStringVal) : std::nullopt;
                auto Raw = RawF ? Ctx.decBlobStr(RawF->Value) : std::unexpected(makeAstError(Cb, "missing RawText"));
                if (!Base || !Raw)
                {
                    return std::unexpected(makeAstError(Cb, "malformed IntegerLiteralExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::IntegerLiteralExpr>(*Raw, *Base, Span);
            }
            else if (K == "FloatLiteralExpr")
            {
                const auto* RawF = findAstField(F, "RawText");
                auto Raw = RawF ? Ctx.decBlobStr(RawF->Value) : std::unexpected(makeAstError(Cb, "missing RawText"));
                if (!Raw)
                {
                    return std::unexpected(std::move(Raw.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::FloatLiteralExpr>(*Raw, Span);
            }
            else if (K == "CharLiteralExpr")
            {
                const auto* ValF = findAstField(F, "Value");
                const auto* RawF = findAstField(F, "Raw");
                if (!ValF || !RawF || ValF->Value.Tag != AtomTag::Unsigned || RawF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed CharLiteralExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::CharLiteralExpr>(static_cast<char32_t>(ValF->Value.UnsignedVal), RawF->Value.BoolVal, Span);
            }
            else if (K == "StringLiteralExpr")
            {
                const auto* DecF = findAstField(F, "Decoded");
                const auto* ModeF = findAstField(F, "Mode");
                const auto Mode = (ModeF && ModeF->Value.Tag == AtomTag::Enum) ? parseStringMode(ModeF->Value.EnumOrStringVal) : std::nullopt;
                auto Dec = DecF ? Ctx.decBlobStr(DecF->Value) : std::unexpected(makeAstError(Cb, "missing Decoded"));
                if (!Mode || !Dec)
                {
                    return std::unexpected(makeAstError(Cb, "malformed StringLiteralExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::StringLiteralExpr>(*Dec, *Mode, Span);
            }
            else if (K == "BoolLiteralExpr")
            {
                const auto* ValF = findAstField(F, "Value");
                if (!ValF || ValF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed BoolLiteralExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::BoolLiteralExpr>(ValF->Value.BoolVal, Span);
            }
            else if (K == "NullptrLiteralExpr")
            {
                Out.Exprs[I] = AstCtx.make<frontend::ast::NullptrLiteralExpr>(Span);
            }
            else if (K == "IdentifierExpr")
            {
                const auto* NF = findAstField(F, "Name");
                auto N = NF ? Ctx.decName(NF->Value) : std::unexpected(makeAstError(Cb, "missing Name"));
                if (!N)
                {
                    return std::unexpected(std::move(N.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::IdentifierExpr>(*N, Span);
            }
            else if (K == "DynamicIdentExpr")
            {
                const auto* NEF = findAstField(F, "NameExpr");
                const auto* OrdF = findAstField(F, "DollarTokenOrdinal");
                const auto* SubF = findAstField(F, "Substitution");
                if (!NEF || !OrdF || !SubF)
                {
                    return std::unexpected(makeAstError(Cb, "malformed DynamicIdentExpr"));
                }
                auto NE = Ctx.getExpr(NEF->Value, true);
                auto Sub = Ctx.decSub(SubF->Value, true);
                if (!NE || !Sub)
                {
                    return std::unexpected(!NE ? std::move(NE.error()) : std::move(Sub.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::DynamicIdentExpr>(*NE, Span, Ctx.optOrdinal(OrdF->Value), *Sub);
            }
            else if (K == "DiscardExpr")
            {
                Out.Exprs[I] = AstCtx.make<frontend::ast::DiscardExpr>(Span);
            }
            else if (K == "SelfExpr")
            {
                Out.Exprs[I] = AstCtx.make<frontend::ast::SelfExpr>(Span);
            }
            else if (K == "SuperMemberExpr")
            {
                const auto* MF = findAstField(F, "Member");
                auto M = MF ? Ctx.decDeclName(MF->Value) : std::unexpected(makeAstError(Cb, "missing Member"));
                if (!M)
                {
                    return std::unexpected(std::move(M.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::SuperMemberExpr>(*M, Span);
            }
            else if (K == "SuperCallExpr")
            {
                const auto* ArgsF = findAstField(F, "Args");
                if (!ArgsF || ArgsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed SuperCallExpr"));
                }
                std::vector<frontend::ast::Argument> Args;
                for (const auto& AA : ArgsF->Value.SequenceVal)
                {
                    auto Arg = Ctx.decArg(AA);
                    if (!Arg)
                    {
                        return std::unexpected(std::move(Arg.error()));
                    }
                    Args.push_back(*Arg);
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::SuperCallExpr>(AstCtx.copySpan(Args), Span);
            }
            else if (K == "NewExpr")
            {
                const auto* PlaceF = findAstField(F, "Placement");
                const auto* TypeF = findAstField(F, "TargetType");
                const auto* ArgsF = findAstField(F, "Args");
                if (!PlaceF || !TypeF || !ArgsF || ArgsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed NewExpr"));
                }
                auto Place = Ctx.getExpr(PlaceF->Value, true);
                auto Type = Ctx.getType(TypeF->Value, false);
                if (!Place || !Type)
                {
                    return std::unexpected(!Place ? std::move(Place.error()) : std::move(Type.error()));
                }
                std::vector<frontend::ast::Argument> Args;
                for (const auto& AA : ArgsF->Value.SequenceVal)
                {
                    auto Arg = Ctx.decArg(AA);
                    if (!Arg)
                    {
                        return std::unexpected(std::move(Arg.error()));
                    }
                    Args.push_back(*Arg);
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::NewExpr>(*Place, *Type, AstCtx.copySpan(Args), Span);
            }
            else if (K == "ParenExpr")
            {
                const auto* InF = findAstField(F, "Inner");
                auto In = InF ? Ctx.getExpr(InF->Value, false) : std::unexpected(makeAstError(Cb, "missing Inner"));
                if (!In)
                {
                    return std::unexpected(std::move(In.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::ParenExpr>(*In, Span);
            }
            else if (K == "TupleExpr" || K == "ArrayLiteralExpr")
            {
                const auto* ElemsF = findAstField(F, "Elements");
                if (!ElemsF || ElemsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Tuple/ArrayLiteralExpr"));
                }
                std::vector<frontend::ast::ExpandableExpr> Elems;
                for (const auto& EA : ElemsF->Value.SequenceVal)
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ExpandableExpr"));
                    }
                    const auto* VF = findAstField(EA.RecordVal, "Value");
                    const auto* PF = findAstField(EA.RecordVal, "IsPackExpansion");
                    const auto* EF = findAstField(EA.RecordVal, "EllipsisTokenOrdinal");
                    const auto* SF = findAstField(EA.RecordVal, "Span");
                    if (!VF || !PF || !EF || !SF || PF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ExpandableExpr fields"));
                    }
                    auto V = Ctx.getExpr(VF->Value, false);
                    auto Sp = Ctx.decSpan(SF->Value);
                    if (!V || !Sp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid ExpandableExpr subnode"));
                    }
                    Elems.push_back({*V, PF->Value.BoolVal, Ctx.optOrdinal(EF->Value), *Sp});
                }
                Out.Exprs[I] = (K == "TupleExpr") ? static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::TupleExpr>(AstCtx.copySpan(Elems), Span)) : static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::ArrayLiteralExpr>(AstCtx.copySpan(Elems), Span));
            }
            else if (K == "ArrayRepeatExpr")
            {
                const auto* VF = findAstField(F, "Value");
                const auto* CF = findAstField(F, "Count");
                auto V = VF ? Ctx.getExpr(VF->Value, false) : std::unexpected(makeAstError(Cb, "missing Value"));
                auto C = CF ? Ctx.getExpr(CF->Value, false) : std::unexpected(makeAstError(Cb, "missing Count"));
                if (!V || !C)
                {
                    return std::unexpected(!V ? std::move(V.error()) : std::move(C.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::ArrayRepeatExpr>(*V, *C, Span);
            }
            else if (K == "MapLiteralExpr")
            {
                const auto* EntF = findAstField(F, "Entries");
                if (!EntF || EntF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed MapLiteralExpr"));
                }
                std::vector<frontend::ast::MapEntry> Entries;
                for (const auto& EA : EntF->Value.SequenceVal)
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed MapEntry"));
                    }
                    const auto* IsSpF = findAstField(EA.RecordVal, "IsSpread");
                    const auto* VF = findAstField(EA.RecordVal, "Value");
                    const auto* SF = findAstField(EA.RecordVal, "Span");
                    if (!IsSpF || !VF || !SF || IsSpF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed MapEntry fields"));
                    }
                    auto V = Ctx.getExpr(VF->Value, false);
                    auto Sp = Ctx.decSpan(SF->Value);
                    if (!V || !Sp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid MapEntry subnode"));
                    }
                    if (IsSpF->Value.BoolVal)
                    {
                        const auto* EF = findAstField(EA.RecordVal, "EllipsisTokenOrdinal");
                        Entries.push_back(frontend::ast::MapEntry::makeSpread({*V, EF ? Ctx.optOrdinal(EF->Value) : frontend::tokenizer::Token::InvalidPrePruneOrdinal, *Sp}));
                    }
                    else
                    {
                        const auto* KF = findAstField(EA.RecordVal, "Key");
                        auto Key = KF ? Ctx.getExpr(KF->Value, false) : std::unexpected(makeAstError(Cb, "missing MapEntry Key"));
                        if (!Key)
                        {
                            return std::unexpected(std::move(Key.error()));
                        }
                        Entries.push_back(frontend::ast::MapEntry::makeKeyValue(*Key, *V, *Sp));
                    }
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::MapLiteralExpr>(AstCtx.copySpan(Entries), Span);
            }
            else if (K == "UnresolvedSpreadCollectionExpr")
            {
                const auto* SpF = findAstField(F, "Spreads");
                if (!SpF || SpF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed UnresolvedSpreadCollectionExpr"));
                }
                std::vector<frontend::ast::SpreadItem> Spreads;
                for (const auto& SA : SpF->Value.SequenceVal)
                {
                    if (SA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed SpreadItem"));
                    }
                    const auto* VF = findAstField(SA.RecordVal, "Value");
                    const auto* EF = findAstField(SA.RecordVal, "EllipsisTokenOrdinal");
                    const auto* SF = findAstField(SA.RecordVal, "Span");
                    auto V = VF ? Ctx.getExpr(VF->Value, false) : std::unexpected(makeAstError(Cb, "missing SpreadItem Value"));
                    auto Sp = SF ? Ctx.decSpan(SF->Value) : std::unexpected(makeAstError(Cb, "missing SpreadItem Span"));
                    if (!V || !Sp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid SpreadItem"));
                    }
                    Spreads.push_back({*V, EF ? Ctx.optOrdinal(EF->Value) : frontend::tokenizer::Token::InvalidPrePruneOrdinal, *Sp});
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::UnresolvedSpreadCollectionExpr>(AstCtx.copySpan(Spreads), Span);
            }
            else if (K == "UnaryExpr")
            {
                const auto* OpF = findAstField(F, "Op");
                const auto* OpSpF = findAstField(F, "OpSpan");
                const auto* OperandF = findAstField(F, "Operand");
                if (!OpF || !OpSpF || !OperandF || OpF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed UnaryExpr"));
                }
                const auto Op = parseUnaryOpWire(OpF->Value.EnumOrStringVal);
                auto OpSp = Ctx.decSpan(OpSpF->Value);
                auto Operand = Ctx.getExpr(OperandF->Value, false);
                if (!Op || !OpSp || !Operand)
                {
                    return std::unexpected(makeAstError(Cb, "invalid UnaryExpr subfields"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::UnaryExpr>(*Op, *OpSp, *Operand, Span);
            }
            else if (K == "AwaitExpr")
            {
                const auto* OpF = findAstField(F, "Operand");
                const auto* KwF = findAstField(F, "AwaitKeywordOrigin");
                if (!OpF || !KwF)
                {
                    return std::unexpected(makeAstError(Cb, "malformed AwaitExpr"));
                }
                auto Op = Ctx.getExpr(OpF->Value, false);
                auto Kw = Ctx.decOrigin(KwF->Value, false);
                if (!Op || !Kw || !Kw->hasOrdinal())
                {
                    return std::unexpected(makeAstError(Cb, "invalid AwaitExpr operand or missing AwaitKeywordOrigin ordinal"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::AwaitExpr>(*Op, *Kw, Span);
            }
            else if (K == "BinaryExpr")
            {
                const auto* OpF = findAstField(F, "Op");
                const auto* OpSpF = findAstField(F, "OpSpan");
                const auto* LF = findAstField(F, "Left");
                const auto* RF = findAstField(F, "Right");
                if (!OpF || !OpSpF || !LF || !RF || OpF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed BinaryExpr"));
                }
                const auto Op = parseBinaryOpWire(OpF->Value.EnumOrStringVal);
                auto OpSp = Ctx.decSpan(OpSpF->Value);
                auto L = Ctx.getExpr(LF->Value, false);
                auto R = Ctx.getExpr(RF->Value, false);
                if (!Op || !OpSp || !L || !R)
                {
                    return std::unexpected(makeAstError(Cb, "invalid BinaryExpr subfields"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::BinaryExpr>(*Op, *OpSp, *L, *R, Span);
            }
            else if (K == "RangeExpr")
            {
                const auto* SF = findAstField(F, "Start");
                const auto* EF = findAstField(F, "End");
                const auto* IncF = findAstField(F, "Inclusive");
                const auto* OpSpF = findAstField(F, "OpSpan");
                if (!SF || !EF || !IncF || !OpSpF || IncF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed RangeExpr"));
                }
                auto S = Ctx.getExpr(SF->Value, true);
                auto E = Ctx.getExpr(EF->Value, true);
                auto OpSp = Ctx.decSpan(OpSpF->Value);
                if (!S || !E || !OpSp)
                {
                    return std::unexpected(makeAstError(Cb, "invalid RangeExpr subfields"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::RangeExpr>(*S, *E, IncF->Value.BoolVal, *OpSp, Span);
            }
            else if (K == "TypeTestExpr")
            {
                const auto* VF = findAstField(F, "Value");
                const auto* TF = findAstField(F, "TargetType");
                const auto* NegF = findAstField(F, "Negated");
                const auto* OpSpF = findAstField(F, "OpSpan");
                if (!VF || !TF || !NegF || !OpSpF || NegF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed TypeTestExpr"));
                }
                auto V = Ctx.getExpr(VF->Value, false);
                auto T = Ctx.getType(TF->Value, false);
                auto OpSp = Ctx.decSpan(OpSpF->Value);
                if (!V || !T || !OpSp)
                {
                    return std::unexpected(makeAstError(Cb, "invalid TypeTestExpr subfields"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::TypeTestExpr>(*V, *T, NegF->Value.BoolVal, *OpSp, Span);
            }
            else if (K == "CallExpr" || K == "SubscriptOrGenericExpr")
            {
                const bool IsCall = (K == "CallExpr");
                const auto* TargetF = findAstField(F, IsCall ? "Callee" : "Target");
                const auto* ArgsF = findAstField(F, "Args");
                const auto* OptF = findAstField(F, "IsOptional");
                if (!TargetF || !ArgsF || !OptF || ArgsF->Value.Tag != AtomTag::Sequence || OptF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Call/SubscriptExpr"));
                }
                auto Target = Ctx.getExpr(TargetF->Value, false);
                if (!Target)
                {
                    return std::unexpected(std::move(Target.error()));
                }
                std::vector<frontend::ast::Argument> Args;
                for (const auto& AA : ArgsF->Value.SequenceVal)
                {
                    auto Arg = Ctx.decArg(AA);
                    if (!Arg)
                    {
                        return std::unexpected(std::move(Arg.error()));
                    }
                    Args.push_back(*Arg);
                }
                Out.Exprs[I] = IsCall ? static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::CallExpr>(*Target, AstCtx.copySpan(Args), OptF->Value.BoolVal, Span)) : static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::SubscriptOrGenericExpr>(*Target, AstCtx.copySpan(Args), OptF->Value.BoolVal, Span));
            }
            else if (K == "PackIndexExpr")
            {
                const auto* TF = findAstField(F, "Target");
                const auto* IF = findAstField(F, "Index");
                auto T = TF ? Ctx.getExpr(TF->Value, false) : std::unexpected(makeAstError(Cb, "missing Target"));
                auto Idx = IF ? Ctx.getExpr(IF->Value, false) : std::unexpected(makeAstError(Cb, "missing Index"));
                if (!T || !Idx)
                {
                    return std::unexpected(!T ? std::move(T.error()) : std::move(Idx.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::PackIndexExpr>(*T, *Idx, Span);
            }
            else if (K == "MemberAccessExpr")
            {
                const auto* BF = findAstField(F, "Base");
                const auto* MF = findAstField(F, "Member");
                const auto* AKF = findAstField(F, "AccessKind");
                const auto* OpSpF = findAstField(F, "OperatorSpan");
                if (!BF || !MF || !AKF || !OpSpF || AKF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed MemberAccessExpr"));
                }
                const auto AK = parseMemberAccessWire(AKF->Value.EnumOrStringVal);
                auto B = Ctx.getExpr(BF->Value, false);
                auto M = Ctx.decDeclName(MF->Value);
                auto OpSp = Ctx.decSpan(OpSpF->Value);
                if (!AK || !B || !M || !OpSp)
                {
                    return std::unexpected(makeAstError(Cb, "invalid MemberAccessExpr subfields"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::MemberAccessExpr>(*B, *M, *AK, *OpSp, Span);
            }
            else if (K == "IfExpr")
            {
                const auto* CtF = findAstField(F, "IsComptime");
                const auto* CF = findAstField(F, "Condition");
                const auto* TF = findAstField(F, "ThenExpr");
                const auto* ElifsF = findAstField(F, "ElifBranches");
                const auto* EF = findAstField(F, "ElseExpr");
                if (!CtF || !CF || !TF || !ElifsF || !EF || CtF->Value.Tag != AtomTag::Bool || ElifsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed IfExpr"));
                }
                auto Cond = Ctx.getExpr(CF->Value, false);
                auto Then = Ctx.getExpr(TF->Value, false);
                auto Else = Ctx.getExpr(EF->Value, false);
                if (!Cond || !Then || !Else)
                {
                    return std::unexpected(makeAstError(Cb, "invalid IfExpr subnode"));
                }
                std::vector<frontend::ast::IfExprElifBranch> Elifs;
                for (const auto& EA : ElifsF->Value.SequenceVal)
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed IfExprElifBranch"));
                    }
                    const auto* EC = findAstField(EA.RecordVal, "Condition");
                    const auto* ET = findAstField(EA.RecordVal, "ThenExpr");
                    const auto* ES = findAstField(EA.RecordVal, "Span");
                    auto DecC = EC ? Ctx.getExpr(EC->Value, false) : std::unexpected(makeAstError(Cb, "missing Condition"));
                    auto DecT = ET ? Ctx.getExpr(ET->Value, false) : std::unexpected(makeAstError(Cb, "missing ThenExpr"));
                    auto DecS = ES ? Ctx.decSpan(ES->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!DecC || !DecT || !DecS)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid IfExprElifBranch"));
                    }
                    Elifs.push_back({*DecC, *DecT, *DecS});
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::IfExpr>(CtF->Value.BoolVal, *Cond, *Then, AstCtx.copySpan(Elifs), *Else, Span);
            }
            else if (K == "FuncTypeExpr")
            {
                const auto* TF = findAstField(F, "Type");
                auto T = TF ? Ctx.getType(TF->Value, false) : std::unexpected(makeAstError(Cb, "missing Type"));
                if (!T || !frontend::ast::isa<frontend::ast::FuncType>(*T))
                {
                    return std::unexpected(makeAstError(Cb, "invalid FuncType in FuncTypeExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::FuncTypeExpr>(frontend::ast::cast<frontend::ast::FuncType>(*T), Span);
            }
            else if (K == "LambdaExpr")
            {
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* CtF = findAstField(F, "IsComptime");
                const auto* AsyncF = findAstField(F, "IsAsync");
                const auto* ASpF = findAstField(F, "AsyncSpan");
                const auto* CapsF = findAstField(F, "Captures");
                const auto* ParamsF = findAstField(F, "Params");
                const auto* RetF = findAstField(F, "ReturnType");
                const auto* BodyBlkF = findAstField(F, "BodyIsBlock");
                const auto* BodyF = findAstField(F, "Body");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!AttrsF || !CtF || !AsyncF || !ASpF || !CapsF || !ParamsF || !RetF || !BodyBlkF || !BodyF || !IntroF || CtF->Value.Tag != AtomTag::Bool || AsyncF->Value.Tag != AtomTag::Bool || ParamsF->Value.Tag != AtomTag::Sequence || BodyBlkF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed LambdaExpr"));
                }
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto ASp = Ctx.decSpan(ASpF->Value);
                auto Ret = Ctx.getType(RetF->Value, true);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Attrs || !ASp || !Ret || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid LambdaExpr subfields"));
                }
                std::optional<std::span<const frontend::ast::CaptureItem>> Captures;
                if (CapsF->Value.Tag == AtomTag::Sequence)
                {
                    std::vector<frontend::ast::CaptureItem> Caps;
                    for (const auto& CA : CapsF->Value.SequenceVal)
                    {
                        if (CA.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed CaptureItem"));
                        }
                        const auto* ModF = findAstField(CA.RecordVal, "Modifier");
                        const auto* SelfF = findAstField(CA.RecordVal, "IsSelf");
                        const auto* PackF = findAstField(CA.RecordVal, "IsPackExpansion");
                        const auto* NameF = findAstField(CA.RecordVal, "Name");
                        const auto* InitF = findAstField(CA.RecordVal, "Init");
                        const auto* CIntroF = findAstField(CA.RecordVal, "IntroducerOrigin");
                        const auto* EllF = findAstField(CA.RecordVal, "EllipsisTokenOrdinal");
                        const auto* CSpF = findAstField(CA.RecordVal, "Span");
                        const auto Mod = (ModF && ModF->Value.Tag == AtomTag::Enum) ? parseRefModifierWire(ModF->Value.EnumOrStringVal) : std::nullopt;
                        if (!Mod || !SelfF || !PackF || !NameF || !InitF || !CIntroF || !EllF || !CSpF || SelfF->Value.Tag != AtomTag::Bool || PackF->Value.Tag != AtomTag::Bool)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed CaptureItem fields"));
                        }
                        auto DN = Ctx.decDeclName(NameF->Value);
                        auto Init = Ctx.getExpr(InitF->Value, true);
                        auto CIntro = Ctx.decOrigin(CIntroF->Value, true);
                        auto CSp = Ctx.decSpan(CSpF->Value);
                        if (!DN || !Init || !CIntro || !CSp)
                        {
                            return std::unexpected(makeAstError(Cb, "invalid CaptureItem subnode"));
                        }
                        Caps.push_back({*Mod, SelfF->Value.BoolVal, PackF->Value.BoolVal, *DN, *Init, *CIntro, Ctx.optOrdinal(EllF->Value), *CSp});
                    }
                    Captures = AstCtx.copySpan(Caps);
                }
                std::vector<frontend::ast::LambdaParam> Params;
                for (const auto& PA : ParamsF->Value.SequenceVal)
                {
                    if (PA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed LambdaParam"));
                    }
                    const auto* IsSpF = findAstField(PA.RecordVal, "IsSplice");
                    const auto* PIntroF = findAstField(PA.RecordVal, "IntroducerOrigin");
                    const auto* PSpF = findAstField(PA.RecordVal, "Span");
                    if (!IsSpF || !PIntroF || !PSpF || IsSpF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed LambdaParam header"));
                    }
                    auto PIntro = Ctx.decOrigin(PIntroF->Value, true);
                    auto PSp = Ctx.decSpan(PSpF->Value);
                    if (!PIntro || !PSp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid LambdaParam origin"));
                    }
                    if (IsSpF->Value.BoolVal)
                    {
                        const auto* SF = findAstField(PA.RecordVal, "Splice");
                        auto Sp = SF ? Ctx.decSpliceItem(SF->Value) : std::unexpected(makeAstError(Cb, "missing Splice"));
                        if (!Sp)
                        {
                            return std::unexpected(std::move(Sp.error()));
                        }
                        Params.push_back({*Sp, *PIntro, *PSp});
                    }
                    else
                    {
                        const auto* ModF = findAstField(PA.RecordVal, "Modifier");
                        const auto* PackF = findAstField(PA.RecordVal, "IsPack");
                        const auto* EllF = findAstField(PA.RecordVal, "EllipsisTokenOrdinal");
                        const auto* NameF = findAstField(PA.RecordVal, "Name");
                        const auto* TypeF = findAstField(PA.RecordVal, "Type");
                        const auto* DefF = findAstField(PA.RecordVal, "DefaultValue");
                        const auto Mod = (ModF && ModF->Value.Tag == AtomTag::Enum) ? parseRefModifierWire(ModF->Value.EnumOrStringVal) : std::nullopt;
                        if (!Mod || !PackF || !EllF || !NameF || !TypeF || !DefF || PackF->Value.Tag != AtomTag::Bool)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed NormalLambdaParam"));
                        }
                        auto BN = Ctx.decBindingName(NameF->Value);
                        auto T = Ctx.getType(TypeF->Value, true);
                        auto Def = Ctx.getExpr(DefF->Value, true);
                        if (!BN || !T || !Def)
                        {
                            return std::unexpected(makeAstError(Cb, "invalid NormalLambdaParam subnode"));
                        }
                        Params.push_back({frontend::ast::NormalLambdaParam{*Mod, PackF->Value.BoolVal, Ctx.optOrdinal(EllF->Value), *BN, *T, *Def}, *PIntro, *PSp});
                    }
                }
                frontend::ast::LambdaExpr::BodyType BodyVal;
                if (BodyBlkF->Value.BoolVal)
                {
                    auto B = Ctx.getBlock(BodyF->Value, false);
                    if (!B)
                    {
                        return std::unexpected(std::move(B.error()));
                    }
                    BodyVal = *B;
                }
                else
                {
                    auto E = Ctx.getExpr(BodyF->Value, false);
                    if (!E)
                    {
                        return std::unexpected(std::move(E.error()));
                    }
                    BodyVal = *E;
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::LambdaExpr>(*Attrs, CtF->Value.BoolVal, AsyncF->Value.BoolVal, *ASp, Captures, AstCtx.copySpan(Params), *Ret, BodyVal, *Intro, Span);
            }
            else if (K == "ComptimeExpr" || K == "ForwardExpr")
            {
                const auto* InF = findAstField(F, "Inner");
                auto In = InF ? Ctx.getExpr(InF->Value, false) : std::unexpected(makeAstError(Cb, "missing Inner"));
                if (!In)
                {
                    return std::unexpected(std::move(In.error()));
                }
                Out.Exprs[I] = (K == "ComptimeExpr") ? static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::ComptimeExpr>(*In, Span)) : static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::ForwardExpr>(*In, Span));
            }
            else if (K == "SpliceExpr")
            {
                const auto* InF = findAstField(F, "Inner");
                const auto* OrdF = findAstField(F, "DollarTokenOrdinal");
                const auto* SubF = findAstField(F, "Substitution");
                if (!InF || !OrdF || !SubF)
                {
                    return std::unexpected(makeAstError(Cb, "malformed SpliceExpr"));
                }
                auto In = Ctx.getExpr(InF->Value, true);
                auto Sub = Ctx.decSub(SubF->Value, false);
                if (!In || !Sub)
                {
                    return std::unexpected(!In ? std::move(In.error()) : std::move(Sub.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::SpliceExpr>(*In, Span, Ctx.optOrdinal(OrdF->Value), *Sub);
            }
            else if (K == "QuoteExpr")
            {
                const auto* KEF = findAstField(F, "KindExpr");
                const auto* ToksF = findAstField(F, "Tokens");
                if (!KEF || !ToksF || ToksF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed QuoteExpr"));
                }
                auto KE = Ctx.getExpr(KEF->Value, true);
                if (!KE)
                {
                    return std::unexpected(std::move(KE.error()));
                }
                std::vector<frontend::ast::QuoteToken> Toks;
                for (const auto& TA : ToksF->Value.SequenceVal)
                {
                    auto T = Ctx.decQuoteToken(TA);
                    if (!T)
                    {
                        return std::unexpected(std::move(T.error()));
                    }
                    Toks.push_back(*T);
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::QuoteExpr>(*KE, AstCtx.copySpan(Toks), Span);
            }
            else if (K == "ErrorExpr")
            {
                Out.Exprs[I] = AstCtx.make<frontend::ast::ErrorExpr>(Span);
            }
            // ---- Statements ----
            else if (K == "DeclStmt")
            {
                const auto* DF = findAstField(F, "Declaration");
                auto D = DF ? Ctx.getDecl(DF->Value, false) : std::unexpected(makeAstError(Cb, "missing Declaration"));
                if (!D)
                {
                    return std::unexpected(std::move(D.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::DeclStmt>(*D, Span);
            }
            else if (K == "BlockStmt" || K == "SpliceBlockStmt")
            {
                const auto* SF = findAstField(F, "Statements");
                if (!SF || SF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Block/SpliceBlockStmt"));
                }
                std::vector<const frontend::ast::Stmt*> Vec;
                for (const auto& SA : SF->Value.SequenceVal)
                {
                    auto S = Ctx.getStmt(SA, false);
                    if (!S)
                    {
                        return std::unexpected(std::move(S.error()));
                    }
                    Vec.push_back(*S);
                }
                Out.Stmts[I] = (K == "BlockStmt") ? static_cast<const frontend::ast::Stmt*>(AstCtx.make<frontend::ast::BlockStmt>(AstCtx.copySpan(Vec), Span)) : static_cast<const frontend::ast::Stmt*>(AstCtx.make<frontend::ast::SpliceBlockStmt>(AstCtx.copySpan(Vec), Span));
            }
            else if (K == "ExprStmt")
            {
                const auto* EF = findAstField(F, "Expression");
                auto E = EF ? Ctx.getExpr(EF->Value, false) : std::unexpected(makeAstError(Cb, "missing Expression"));
                if (!E)
                {
                    return std::unexpected(std::move(E.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::ExprStmt>(*E, Span);
            }
            else if (K == "AssignStmt")
            {
                const auto* TF = findAstField(F, "Target");
                const auto* OpF = findAstField(F, "Op");
                const auto* OpSpF = findAstField(F, "OpSpan");
                const auto* VF = findAstField(F, "Value");
                if (!TF || !OpF || !OpSpF || !VF || OpF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed AssignStmt"));
                }
                const auto Op = parseAssignOpWire(OpF->Value.EnumOrStringVal);
                auto T = Ctx.getExpr(TF->Value, false);
                auto V = Ctx.getExpr(VF->Value, false);
                auto OpSp = Ctx.decSpan(OpSpF->Value);
                if (!Op || !T || !V || !OpSp)
                {
                    return std::unexpected(makeAstError(Cb, "invalid AssignStmt subfields"));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::AssignStmt>(*T, *Op, *OpSp, *V, Span);
            }
            else if (K == "IfStmt")
            {
                const auto* HF = findAstField(F, "Header");
                const auto* ThenF = findAstField(F, "ThenBlock");
                const auto* ElifsF = findAstField(F, "ElifBranches");
                const auto* ElseF = findAstField(F, "ElseBlock");
                if (!HF || !ThenF || !ElifsF || !ElseF || ElifsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed IfStmt"));
                }
                auto H = Ctx.decInitExprHeader(HF->Value);
                auto Then = Ctx.getBlock(ThenF->Value, false);
                auto Else = Ctx.getBlock(ElseF->Value, true);
                if (!H || !Then || !Else)
                {
                    return std::unexpected(makeAstError(Cb, "invalid IfStmt subfields"));
                }
                std::vector<frontend::ast::IfStmtElifBranch> Elifs;
                for (const auto& EA : ElifsF->Value.SequenceVal)
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed IfStmtElifBranch"));
                    }
                    const auto* EH = findAstField(EA.RecordVal, "Header");
                    const auto* ET = findAstField(EA.RecordVal, "ThenBlock");
                    const auto* ES = findAstField(EA.RecordVal, "Span");
                    auto DecH = EH ? Ctx.decInitExprHeader(EH->Value) : std::unexpected(makeAstError(Cb, "missing Header"));
                    auto DecT = ET ? Ctx.getBlock(ET->Value, false) : std::unexpected(makeAstError(Cb, "missing ThenBlock"));
                    auto DecS = ES ? Ctx.decSpan(ES->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!DecH || !DecT || !DecS)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid IfStmtElifBranch"));
                    }
                    Elifs.push_back({*DecH, *DecT, *DecS});
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::IfStmt>(*H, *Then, AstCtx.copySpan(Elifs), *Else, Span);
            }
            else if (K == "ComptimeIfStmt")
            {
                const auto* CF = findAstField(F, "Condition");
                const auto* ThenF = findAstField(F, "ThenBranch");
                const auto* ElifsF = findAstField(F, "ElifBranches");
                const auto* ElseF = findAstField(F, "ElseBranch");
                if (!CF || !ThenF || !ElifsF || !ElseF || ElifsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeIfStmt"));
                }
                auto Cond = Ctx.getExpr(CF->Value, false);
                auto Then = Ctx.decComptimeStmtBranch(ThenF->Value);
                if (!Cond || !Then)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeIfStmt"));
                }
                std::vector<frontend::ast::ComptimeStmtElifBranch> Elifs;
                for (const auto& EA : ElifsF->Value.SequenceVal)
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ComptimeStmtElifBranch"));
                    }
                    const auto* EC = findAstField(EA.RecordVal, "Condition");
                    const auto* EB = findAstField(EA.RecordVal, "Branch");
                    const auto* ES = findAstField(EA.RecordVal, "Span");
                    auto DecC = EC ? Ctx.getExpr(EC->Value, false) : std::unexpected(makeAstError(Cb, "missing Condition"));
                    auto DecB = EB ? Ctx.decComptimeStmtBranch(EB->Value) : std::unexpected(makeAstError(Cb, "missing Branch"));
                    auto DecS = ES ? Ctx.decSpan(ES->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!DecC || !DecB || !DecS)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid ComptimeStmtElifBranch"));
                    }
                    Elifs.push_back({*DecC, *DecB, *DecS});
                }
                std::optional<frontend::ast::ComptimeStmtBranch> ElseBr;
                if (ElseF->Value.Tag != AtomTag::Null)
                {
                    auto EB = Ctx.decComptimeStmtBranch(ElseF->Value);
                    if (!EB)
                    {
                        return std::unexpected(std::move(EB.error()));
                    }
                    ElseBr = *EB;
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::ComptimeIfStmt>(*Cond, *Then, AstCtx.copySpan(Elifs), ElseBr, Span);
            }
            else if (K == "SwitchStmt")
            {
                const auto* HF = findAstField(F, "Header");
                const auto* ArmsF = findAstField(F, "Arms");
                if (!HF || !ArmsF || ArmsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed SwitchStmt"));
                }
                auto H = Ctx.decInitExprHeader(HF->Value);
                if (!H)
                {
                    return std::unexpected(std::move(H.error()));
                }
                std::vector<frontend::ast::SwitchArm> Arms;
                for (const auto& AA : ArmsF->Value.SequenceVal)
                {
                    if (AA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed SwitchArm"));
                    }
                    const auto* DefF = findAstField(AA.RecordVal, "IsDefault");
                    const auto* CasesF = findAstField(AA.RecordVal, "CaseItems");
                    const auto* BF = findAstField(AA.RecordVal, "Body");
                    const auto* SF = findAstField(AA.RecordVal, "Span");
                    if (!DefF || !CasesF || !BF || !SF || DefF->Value.Tag != AtomTag::Bool || CasesF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed SwitchArm fields"));
                    }
                    auto B = Ctx.getBlock(BF->Value, false);
                    auto Sp = Ctx.decSpan(SF->Value);
                    if (!B || !Sp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid SwitchArm"));
                    }
                    std::vector<const frontend::ast::Expr*> Cases;
                    for (const auto& CA : CasesF->Value.SequenceVal)
                    {
                        auto E = Ctx.getExpr(CA, false);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        Cases.push_back(*E);
                    }
                    Arms.push_back({DefF->Value.BoolVal, AstCtx.copySpan(Cases), *B, *Sp});
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::SwitchStmt>(*H, AstCtx.copySpan(Arms), Span);
            }
            else if (K == "WhileStmt" || K == "DoWhileStmt")
            {
                const auto* CF = findAstField(F, "Condition");
                const auto* BF = findAstField(F, "Body");
                auto Cond = CF ? Ctx.getExpr(CF->Value, false) : std::unexpected(makeAstError(Cb, "missing Condition"));
                auto Body = BF ? Ctx.getBlock(BF->Value, false) : std::unexpected(makeAstError(Cb, "missing Body"));
                if (!Cond || !Body)
                {
                    return std::unexpected(!Cond ? std::move(Cond.error()) : std::move(Body.error()));
                }
                Out.Stmts[I] = (K == "WhileStmt") ? static_cast<const frontend::ast::Stmt*>(AstCtx.make<frontend::ast::WhileStmt>(*Cond, *Body, Span)) : static_cast<const frontend::ast::Stmt*>(AstCtx.make<frontend::ast::DoWhileStmt>(*Body, *Cond, Span));
            }
            else if (K == "ForStmt")
            {
                const auto* IsAwF = findAstField(F, "IsAwait");
                const auto* AwOrigF = findAstField(F, "AwaitKeywordOrigin");
                const auto* HF = findAstField(F, "Header");
                const auto* BF = findAstField(F, "Body");
                if (!IsAwF || !AwOrigF || !HF || !BF || IsAwF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ForStmt"));
                }
                std::optional<frontend::ast::TokenOrigin> AwOrig;
                if (IsAwF->Value.BoolVal)
                {
                    auto AO = Ctx.decOrigin(AwOrigF->Value, false);
                    if (!AO || !AO->hasOrdinal())
                    {
                        return std::unexpected(makeAstError(Cb, "for await missing valid AwaitKeywordOrigin ordinal"));
                    }
                    AwOrig = *AO;
                }
                else if (AwOrigF->Value.Tag != AtomTag::Null)
                {
                    return std::unexpected(makeAstError(Cb, "non-await ForStmt must encode null AwaitKeywordOrigin"));
                }
                auto H = Ctx.decForHeader(HF->Value);
                auto B = Ctx.getBlock(BF->Value, false);
                if (!H || !B)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ForStmt subfields"));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::ForStmt>(AwOrig, *H, *B, Span);
            }
            else if (K == "ComptimeForStmt")
            {
                const auto* HF = findAstField(F, "Header");
                const auto* BF = findAstField(F, "Body");
                const auto* OrdF = findAstField(F, "ForTokenOrdinal");
                if (!HF || !BF || !OrdF)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeForStmt"));
                }
                auto H = Ctx.decForHeader(HF->Value);
                auto B = Ctx.decComptimeStmtBranch(BF->Value);
                if (!H || !B)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeForStmt"));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::ComptimeForStmt>(*H, *B, Ctx.optOrdinal(OrdF->Value), Span);
            }
            else if (K == "LabeledStmt")
            {
                const auto* LF = findAstField(F, "Label");
                const auto* BF = findAstField(F, "Body");
                auto L = LF ? Ctx.decDeclName(LF->Value) : std::unexpected(makeAstError(Cb, "missing Label"));
                auto B = BF ? Ctx.getStmt(BF->Value, false) : std::unexpected(makeAstError(Cb, "missing Body"));
                if (!L || !B)
                {
                    return std::unexpected(!L ? std::move(L.error()) : std::move(B.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::LabeledStmt>(*L, *B, Span);
            }
            else if (K == "ComptimeBlockStmt")
            {
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* BF = findAstField(F, "Body");
                auto Attrs = AttrsF ? Ctx.decAttrs(AttrsF->Value) : std::unexpected(makeAstError(Cb, "missing Attributes"));
                auto B = BF ? Ctx.getBlock(BF->Value, false) : std::unexpected(makeAstError(Cb, "missing Body"));
                if (!Attrs || !B)
                {
                    return std::unexpected(!Attrs ? std::move(Attrs.error()) : std::move(B.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::ComptimeBlockStmt>(*Attrs, *B, Span);
            }
            else if (K == "ReturnStmt")
            {
                const auto* VF = findAstField(F, "Value");
                auto V = VF ? Ctx.getExpr(VF->Value, true) : std::unexpected(makeAstError(Cb, "missing Value"));
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::ReturnStmt>(*V, Span);
            }
            else if (K == "BreakStmt" || K == "ContinueStmt" || K == "ComptimeBreakStmt" || K == "ComptimeContinueStmt")
            {
                const auto* LF = findAstField(F, "Label");
                auto L = LF ? Ctx.decDeclName(LF->Value) : std::unexpected(makeAstError(Cb, "missing Label"));
                if (!L)
                {
                    return std::unexpected(std::move(L.error()));
                }
                if (K == "BreakStmt")
                {
                    Out.Stmts[I] = AstCtx.make<frontend::ast::BreakStmt>(*L, Span);
                }
                else if (K == "ContinueStmt")
                {
                    Out.Stmts[I] = AstCtx.make<frontend::ast::ContinueStmt>(*L, Span);
                }
                else if (K == "ComptimeBreakStmt")
                {
                    Out.Stmts[I] = AstCtx.make<frontend::ast::ComptimeBreakStmt>(*L, Span);
                }
                else
                {
                    Out.Stmts[I] = AstCtx.make<frontend::ast::ComptimeContinueStmt>(*L, Span);
                }
            }
            else if (K == "DeferStmt")
            {
                const auto* BF = findAstField(F, "Body");
                auto B = BF ? Ctx.getStmt(BF->Value, false) : std::unexpected(makeAstError(Cb, "missing Body"));
                if (!B)
                {
                    return std::unexpected(std::move(B.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::DeferStmt>(*B, Span);
            }
            else if (K == "YieldStmt")
            {
                const auto* VF = findAstField(F, "Value");
                const auto* KwF = findAstField(F, "YieldKeywordOrigin");
                if (!VF || !KwF)
                {
                    return std::unexpected(makeAstError(Cb, "malformed YieldStmt"));
                }
                auto V = Ctx.getExpr(VF->Value, true);
                auto Kw = Ctx.decOrigin(KwF->Value, false);
                if (!V || !Kw || !Kw->hasOrdinal())
                {
                    return std::unexpected(makeAstError(Cb, "invalid YieldStmt value or missing YieldKeywordOrigin ordinal"));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::YieldStmt>(*V, *Kw, Span);
            }
            else if (K == "SplicePackStmt")
            {
                const auto* SpF = findAstField(F, "Splice");
                const auto* EllF = findAstField(F, "EllipsisTokenOrdinal");
                if (!SpF || !EllF)
                {
                    return std::unexpected(makeAstError(Cb, "malformed SplicePackStmt"));
                }
                auto E = Ctx.getExpr(SpF->Value, false);
                if (!E || !frontend::ast::isa<frontend::ast::SpliceExpr>(*E))
                {
                    return std::unexpected(makeAstError(Cb, "invalid SpliceExpr in SplicePackStmt"));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::SplicePackStmt>(frontend::ast::cast<frontend::ast::SpliceExpr>(*E), Ctx.optOrdinal(EllF->Value), Span);
            }
            else if (K == "ErrorStmt")
            {
                Out.Stmts[I] = AstCtx.make<frontend::ast::ErrorStmt>(Span);
            }
            // ---- Declarations ----
            else if (K == "DirectImportDecl")
            {
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* TargetsF = findAstField(F, "Targets");
                if (!AttrsF || !TargetsF || TargetsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed DirectImportDecl"));
                }
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                if (!Attrs)
                {
                    return std::unexpected(std::move(Attrs.error()));
                }
                std::vector<frontend::ast::DottedAsName> Targets;
                for (const auto& TA : TargetsF->Value.SequenceVal)
                {
                    if (TA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed DottedAsName"));
                    }
                    const auto* SegsF = findAstField(TA.RecordVal, "PathSegments");
                    const auto* PSpF = findAstField(TA.RecordVal, "PathSpan");
                    const auto* AliasF = findAstField(TA.RecordVal, "Alias");
                    const auto* TSpF = findAstField(TA.RecordVal, "Span");
                    if (!SegsF || !PSpF || !AliasF || !TSpF || SegsF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed DottedAsName fields"));
                    }
                    std::vector<core::Name> Segs;
                    for (const auto& SA : SegsF->Value.SequenceVal)
                    {
                        auto N = Ctx.decName(SA);
                        if (!N)
                        {
                            return std::unexpected(std::move(N.error()));
                        }
                        Segs.push_back(*N);
                    }
                    auto PSp = Ctx.decSpan(PSpF->Value);
                    auto Alias = Ctx.decName(AliasF->Value);
                    auto TSp = Ctx.decSpan(TSpF->Value);
                    if (!PSp || !Alias || !TSp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid DottedAsName"));
                    }
                    Targets.push_back({{AstCtx.copySpan(Segs), *PSp}, *Alias, *TSp});
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::DirectImportDecl>(*Attrs, AstCtx.copySpan(Targets), Span);
            }
            else if (K == "FromImportDecl")
            {
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* DepthF = findAstField(F, "RelativeDepth");
                const auto* RSpF = findAstField(F, "RelativePrefixSpan");
                const auto* SegsF = findAstField(F, "ModulePathSegments");
                const auto* MSpF = findAstField(F, "ModulePathSpan");
                const auto* WildF = findAstField(F, "IsWildcard");
                const auto* ItemsF = findAstField(F, "Items");
                if (!AttrsF || !DepthF || !RSpF || !SegsF || !MSpF || !WildF || !ItemsF || DepthF->Value.Tag != AtomTag::Unsigned || SegsF->Value.Tag != AtomTag::Sequence || WildF->Value.Tag != AtomTag::Bool || ItemsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed FromImportDecl"));
                }
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto RSp = Ctx.decSpan(RSpF->Value);
                auto MSp = Ctx.decSpan(MSpF->Value);
                if (!Attrs || !RSp || !MSp)
                {
                    return std::unexpected(makeAstError(Cb, "invalid FromImportDecl spans"));
                }
                std::vector<core::Name> Segs;
                for (const auto& SA : SegsF->Value.SequenceVal)
                {
                    auto N = Ctx.decName(SA);
                    if (!N)
                    {
                        return std::unexpected(std::move(N.error()));
                    }
                    Segs.push_back(*N);
                }
                std::vector<frontend::ast::ImportAsName> Items;
                for (const auto& IA : ItemsF->Value.SequenceVal)
                {
                    if (IA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ImportAsName"));
                    }
                    const auto* NF = findAstField(IA.RecordVal, "Name");
                    const auto* AF = findAstField(IA.RecordVal, "Alias");
                    const auto* SF = findAstField(IA.RecordVal, "Span");
                    auto N = NF ? Ctx.decName(NF->Value) : std::unexpected(makeAstError(Cb, "missing Name"));
                    auto A = AF ? Ctx.decName(AF->Value) : std::unexpected(makeAstError(Cb, "missing Alias"));
                    auto Sp = SF ? Ctx.decSpan(SF->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!N || !A || !Sp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid ImportAsName"));
                    }
                    Items.push_back({*N, *A, *Sp});
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::FromImportDecl>(*Attrs, static_cast<std::uint32_t>(DepthF->Value.UnsignedVal), *RSp, frontend::ast::DottedName{AstCtx.copySpan(Segs), *MSp}, WildF->Value.BoolVal, AstCtx.copySpan(Items), Span);
            }
            else if (K == "VarDecl")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* ModsF = findAstField(F, "Modifiers");
                const auto* MutF = findAstField(F, "Mutability");
                const auto* BindsF = findAstField(F, "Bindings");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !MutF || !BindsF || !IntroF || SlotF->Value.Tag != AtomTag::Enum || MutF->Value.Tag != AtomTag::Enum || BindsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed VarDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                const auto Mut = parseMutabilityWire(MutF->Value.EnumOrStringVal);
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Slot || !Mut || !Mods || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid VarDecl subfields"));
                }
                std::vector<frontend::ast::VarBinding> Bindings;
                for (const auto& BA : BindsF->Value.SequenceVal)
                {
                    if (BA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed VarBinding"));
                    }
                    const auto* TF = findAstField(BA.RecordVal, "Target");
                    const auto* TyF = findAstField(BA.RecordVal, "Type");
                    const auto* IF = findAstField(BA.RecordVal, "Init");
                    const auto* SF = findAstField(BA.RecordVal, "Span");
                    auto Target = TF ? Ctx.decBindingTarget(TF->Value) : std::unexpected(makeAstError(Cb, "missing Target"));
                    auto Type = TyF ? Ctx.getType(TyF->Value, true) : std::unexpected(makeAstError(Cb, "missing Type"));
                    auto Init = IF ? Ctx.getExpr(IF->Value, true) : std::unexpected(makeAstError(Cb, "missing Init"));
                    auto Sp = SF ? Ctx.decSpan(SF->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!Target || !Type || !Init || !Sp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid VarBinding"));
                    }
                    Bindings.push_back({*Target, *Type, *Init, *Sp});
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::VarDecl>(*Slot, *Mods, *Mut, AstCtx.copySpan(Bindings), *Intro, Span);
            }
            else if (K == "FuncDecl")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* ModsF = findAstField(F, "Modifiers");
                const auto* QualF = findAstField(F, "ExplicitInterfaceQualifier");
                const auto* NameF = findAstField(F, "Name");
                const auto* RecvF = findAstField(F, "Receiver");
                const auto* ParamsF = findAstField(F, "Params");
                const auto* RetF = findAstField(F, "ReturnType");
                const auto* BodyF = findAstField(F, "Body");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !QualF || !NameF || !RecvF || !ParamsF || !RetF || !BodyF || !IntroF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed FuncDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Qual = Ctx.getType(QualF->Value, true);
                auto Name = Ctx.decDeclName(NameF->Value);
                auto Params = Ctx.decParamList(ParamsF->Value);
                auto Ret = Ctx.getType(RetF->Value, true);
                auto Body = Ctx.getBlock(BodyF->Value, true);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Slot || !Mods || !Qual || !Name || !Params || !Ret || !Body || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid FuncDecl subfields"));
                }
                std::optional<frontend::ast::SelfParam> Recv;
                if (RecvF->Value.Tag == AtomTag::Record)
                {
                    const auto* RMF = findAstField(RecvF->Value.RecordVal, "Modifier");
                    const auto* RIF = findAstField(RecvF->Value.RecordVal, "IntroducerOrigin");
                    const auto* RSF = findAstField(RecvF->Value.RecordVal, "Span");
                    const auto RM = (RMF && RMF->Value.Tag == AtomTag::Enum) ? parseRefModifierWire(RMF->Value.EnumOrStringVal) : std::nullopt;
                    auto RI = RIF ? Ctx.decOrigin(RIF->Value, true) : std::unexpected(makeAstError(Cb, "missing SelfParam Introducer"));
                    auto RS = RSF ? Ctx.decSpan(RSF->Value) : std::unexpected(makeAstError(Cb, "missing SelfParam Span"));
                    if (!RM || !RI || !RS)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid SelfParam"));
                    }
                    Recv = frontend::ast::SelfParam{*RM, *RI, *RS};
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::FuncDecl>(*Slot, *Mods, *Qual, *Name, Recv, *Params, *Ret, *Body, *Intro, Span);
            }
            else if (K == "CompositeTypeDecl")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* ModsF = findAstField(F, "Modifiers");
                const auto* TKF = findAstField(F, "TypeKind");
                const auto* NameF = findAstField(F, "Name");
                const auto* BasesF = findAstField(F, "Bases");
                const auto* MembersF = findAstField(F, "Members");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !TKF || !NameF || !BasesF || !MembersF || !IntroF || SlotF->Value.Tag != AtomTag::Enum || TKF->Value.Tag != AtomTag::Enum || BasesF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed CompositeTypeDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                const auto TK = parseCompositeTypeWire(TKF->Value.EnumOrStringVal);
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Name = Ctx.decDeclName(NameF->Value);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Slot || !TK || !Mods || !Name || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid CompositeTypeDecl subfields"));
                }
                std::vector<frontend::ast::BaseItem> Bases;
                for (const auto& BA : BasesF->Value.SequenceVal)
                {
                    auto B = Ctx.decBaseItem(BA);
                    if (!B)
                    {
                        return std::unexpected(std::move(B.error()));
                    }
                    Bases.push_back(*B);
                }
                std::optional<std::span<const frontend::ast::Decl* const>> Members;
                if (MembersF->Value.Tag == AtomTag::Sequence)
                {
                    std::vector<const frontend::ast::Decl*> Vec;
                    for (const auto& MA : MembersF->Value.SequenceVal)
                    {
                        auto M = Ctx.getDecl(MA, false);
                        if (!M)
                        {
                            return std::unexpected(std::move(M.error()));
                        }
                        Vec.push_back(*M);
                    }
                    Members = AstCtx.copySpan(Vec);
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::CompositeTypeDecl>(*Slot, *Mods, *TK, *Name, AstCtx.copySpan(Bases), Members, *Intro, Span);
            }
            else if (K == "EnumCaseDecl")
            {
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* VarsF = findAstField(F, "Variants");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!AttrsF || !VarsF || !IntroF || VarsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed EnumCaseDecl"));
                }
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Attrs || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid EnumCaseDecl"));
                }
                std::vector<frontend::ast::EnumVariant> Vars;
                for (const auto& VA : VarsF->Value.SequenceVal)
                {
                    if (VA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed EnumVariant"));
                    }
                    const auto* NF = findAstField(VA.RecordVal, "Name");
                    const auto* DF = findAstField(VA.RecordVal, "Discriminant");
                    const auto* IF = findAstField(VA.RecordVal, "IntroducerOrigin");
                    const auto* SF = findAstField(VA.RecordVal, "Span");
                    auto N = NF ? Ctx.decDeclName(NF->Value) : std::unexpected(makeAstError(Cb, "missing Name"));
                    auto D = DF ? Ctx.getExpr(DF->Value, true) : std::unexpected(makeAstError(Cb, "missing Discriminant"));
                    auto VI = IF ? Ctx.decOrigin(IF->Value, true) : std::unexpected(makeAstError(Cb, "missing Introducer"));
                    auto VS = SF ? Ctx.decSpan(SF->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!N || !D || !VI || !VS)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid EnumVariant"));
                    }
                    Vars.push_back({*N, *D, *VI, *VS});
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::EnumCaseDecl>(*Attrs, AstCtx.copySpan(Vars), *Intro, Span);
            }
            else if (K == "InterfaceDecl")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* ModsF = findAstField(F, "Modifiers");
                const auto* NameF = findAstField(F, "Name");
                const auto* BasesF = findAstField(F, "Bases");
                const auto* MembersF = findAstField(F, "Members");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !NameF || !BasesF || !MembersF || !IntroF || SlotF->Value.Tag != AtomTag::Enum || BasesF->Value.Tag != AtomTag::Sequence || MembersF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed InterfaceDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Name = Ctx.decDeclName(NameF->Value);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Slot || !Mods || !Name || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid InterfaceDecl"));
                }
                std::vector<frontend::ast::BaseItem> Bases;
                for (const auto& BA : BasesF->Value.SequenceVal)
                {
                    auto B = Ctx.decBaseItem(BA);
                    if (!B)
                    {
                        return std::unexpected(std::move(B.error()));
                    }
                    Bases.push_back(*B);
                }
                std::vector<const frontend::ast::Decl*> Members;
                for (const auto& MA : MembersF->Value.SequenceVal)
                {
                    auto M = Ctx.getDecl(MA, false);
                    if (!M)
                    {
                        return std::unexpected(std::move(M.error()));
                    }
                    Members.push_back(*M);
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::InterfaceDecl>(*Slot, *Mods, *Name, AstCtx.copySpan(Bases), AstCtx.copySpan(Members), *Intro, Span);
            }
            else if (K == "TypeAliasDecl")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* ModsF = findAstField(F, "Modifiers");
                const auto* NameF = findAstField(F, "Name");
                const auto* ExprF = findAstField(F, "AliasedExpr");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !NameF || !ExprF || !IntroF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed TypeAliasDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Name = Ctx.decDeclName(NameF->Value);
                auto Expr = Ctx.getExpr(ExprF->Value, false);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Slot || !Mods || !Name || !Expr || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid TypeAliasDecl"));
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::TypeAliasDecl>(*Slot, *Mods, *Name, *Expr, *Intro, Span);
            }
            else if (K == "ExtendDecl")
            {
                const auto* ModsF = findAstField(F, "Modifiers");
                const auto* TargetF = findAstField(F, "TargetType");
                const auto* MembersF = findAstField(F, "Members");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!ModsF || !TargetF || !MembersF || !IntroF || MembersF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ExtendDecl"));
                }
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Target = Ctx.getType(TargetF->Value, false);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Mods || !Target || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ExtendDecl"));
                }
                std::vector<const frontend::ast::Decl*> Members;
                for (const auto& MA : MembersF->Value.SequenceVal)
                {
                    auto M = Ctx.getDecl(MA, false);
                    if (!M)
                    {
                        return std::unexpected(std::move(M.error()));
                    }
                    Members.push_back(*M);
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::ExtendDecl>(*Mods, *Target, AstCtx.copySpan(Members), *Intro, Span);
            }
            else if (K == "AttributeDecl" || K == "DecoratorDecl")
            {
                const bool IsAttr = (K == "AttributeDecl");
                const auto* ModsF = findAstField(F, "Modifiers");
                const auto* OptsF = findAstField(F, "Options");
                const auto* NameF = findAstField(F, "Name");
                const auto* ParamsF = findAstField(F, "Params");
                const auto* IntroF = findAstField(F, "IntroducerOrigin");
                if (!ModsF || !OptsF || !NameF || !ParamsF || !IntroF || OptsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Attribute/DecoratorDecl"));
                }
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Name = Ctx.decDeclName(NameF->Value);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Mods || !Name || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid Attribute/DecoratorDecl"));
                }
                std::vector<frontend::ast::MetaOption> Opts;
                for (const auto& OA : OptsF->Value.SequenceVal)
                {
                    if (OA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed MetaOption"));
                    }
                    const auto* KF = findAstField(OA.RecordVal, "Key");
                    const auto* KSF = findAstField(OA.RecordVal, "KeySpan");
                    const auto* VF = findAstField(OA.RecordVal, "Value");
                    const auto* SF = findAstField(OA.RecordVal, "Span");
                    auto Key = KF ? Ctx.decName(KF->Value) : std::unexpected(makeAstError(Cb, "missing Key"));
                    auto KSp = KSF ? Ctx.decSpan(KSF->Value) : std::unexpected(makeAstError(Cb, "missing KeySpan"));
                    auto Val = VF ? Ctx.getExpr(VF->Value, false) : std::unexpected(makeAstError(Cb, "missing Value"));
                    auto Sp = SF ? Ctx.decSpan(SF->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!Key || !KSp || !Val || !Sp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid MetaOption"));
                    }
                    Opts.push_back({*Key, *KSp, *Val, *Sp});
                }
                if (IsAttr)
                {
                    std::optional<frontend::ast::ParamList> Params;
                    if (ParamsF->Value.Tag != AtomTag::Null)
                    {
                        auto PL = Ctx.decParamList(ParamsF->Value);
                        if (!PL)
                        {
                            return std::unexpected(std::move(PL.error()));
                        }
                        Params = *PL;
                    }
                    Out.Decls[I] = AstCtx.make<frontend::ast::AttributeDecl>(*Mods, AstCtx.copySpan(Opts), *Name, Params, *Intro, Span);
                }
                else
                {
                    const auto* RetF = findAstField(F, "ReturnType");
                    const auto* BodyF = findAstField(F, "Body");
                    auto Params = Ctx.decParamList(ParamsF->Value);
                    auto Ret = RetF ? Ctx.getType(RetF->Value, true) : std::unexpected(makeAstError(Cb, "missing ReturnType"));
                    auto Body = BodyF ? Ctx.getBlock(BodyF->Value, true) : std::unexpected(makeAstError(Cb, "missing Body"));
                    if (!Params || !Ret || !Body)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid DecoratorDecl"));
                    }
                    Out.Decls[I] = AstCtx.make<frontend::ast::DecoratorDecl>(*Mods, AstCtx.copySpan(Opts), *Name, *Params, *Ret, *Body, *Intro, Span);
                }
            }
            else if (K == "ComptimeDeclIf")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* CF = findAstField(F, "Condition");
                const auto* ThenF = findAstField(F, "ThenBranch");
                const auto* ElifsF = findAstField(F, "ElifBranches");
                const auto* ElseF = findAstField(F, "ElseBranch");
                if (!SlotF || !AttrsF || !CF || !ThenF || !ElifsF || !ElseF || SlotF->Value.Tag != AtomTag::Enum || ElifsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeDeclIf"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto Cond = Ctx.getExpr(CF->Value, false);
                auto Then = Ctx.decDeclSpliceBranch(ThenF->Value);
                if (!Slot || !Attrs || !Cond || !Then)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeDeclIf"));
                }
                std::vector<frontend::ast::ComptimeDeclElifBranch> Elifs;
                for (const auto& EA : ElifsF->Value.SequenceVal)
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ComptimeDeclElifBranch"));
                    }
                    const auto* EC = findAstField(EA.RecordVal, "Condition");
                    const auto* EB = findAstField(EA.RecordVal, "Branch");
                    const auto* ES = findAstField(EA.RecordVal, "Span");
                    auto DecC = EC ? Ctx.getExpr(EC->Value, false) : std::unexpected(makeAstError(Cb, "missing Condition"));
                    auto DecB = EB ? Ctx.decDeclSpliceBranch(EB->Value) : std::unexpected(makeAstError(Cb, "missing Branch"));
                    auto DecS = ES ? Ctx.decSpan(ES->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!DecC || !DecB || !DecS)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid ComptimeDeclElifBranch"));
                    }
                    Elifs.push_back({*DecC, *DecB, *DecS});
                }
                std::optional<frontend::ast::DeclSpliceBranch> ElseBr;
                if (ElseF->Value.Tag != AtomTag::Null)
                {
                    auto EB = Ctx.decDeclSpliceBranch(ElseF->Value);
                    if (!EB)
                    {
                        return std::unexpected(std::move(EB.error()));
                    }
                    ElseBr = *EB;
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::ComptimeDeclIf>(*Slot, *Attrs, *Cond, *Then, AstCtx.copySpan(Elifs), ElseBr, Span);
            }
            else if (K == "ComptimeDeclFor")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* LF = findAstField(F, "Label");
                const auto* HF = findAstField(F, "Header");
                const auto* BF = findAstField(F, "Body");
                const auto* OrdF = findAstField(F, "ForTokenOrdinal");
                if (!SlotF || !AttrsF || !LF || !HF || !BF || !OrdF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeDeclFor"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto L = Ctx.decDeclName(LF->Value);
                auto H = Ctx.decForHeader(HF->Value);
                auto B = Ctx.decDeclSpliceBranch(BF->Value);
                if (!Slot || !Attrs || !L || !H || !B)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeDeclFor"));
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::ComptimeDeclFor>(*Slot, *Attrs, *L, *H, *B, Ctx.optOrdinal(OrdF->Value), Span);
            }
            else if (K == "ComptimeBlockDecl")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* BF = findAstField(F, "Body");
                if (!SlotF || !AttrsF || !BF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeBlockDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto B = Ctx.getBlock(BF->Value, false);
                if (!Slot || !Attrs || !B)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeBlockDecl"));
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::ComptimeBlockDecl>(*Slot, *Attrs, *B, Span);
            }
            else if (K == "ComptimeBreakDecl" || K == "ComptimeContinueDecl")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* LF = findAstField(F, "Label");
                if (!SlotF || !LF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeBreak/ContinueDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                auto L = Ctx.decDeclName(LF->Value);
                if (!Slot || !L)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeBreak/ContinueDecl"));
                }
                Out.Decls[I] = (K == "ComptimeBreakDecl") ? static_cast<const frontend::ast::Decl*>(AstCtx.make<frontend::ast::ComptimeBreakDecl>(*Slot, *L, Span)) : static_cast<const frontend::ast::Decl*>(AstCtx.make<frontend::ast::ComptimeContinueDecl>(*Slot, *L, Span));
            }
            else if (K == "SpliceDecl")
            {
                const auto* SlotF = findAstField(F, "Slot");
                const auto* AttrsF = findAstField(F, "Attributes");
                const auto* SpF = findAstField(F, "Splice");
                const auto* PackF = findAstField(F, "IsPackExpansion");
                const auto* EllF = findAstField(F, "EllipsisTokenOrdinal");
                if (!SlotF || !AttrsF || !SpF || !PackF || !EllF || SlotF->Value.Tag != AtomTag::Enum || PackF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed SpliceDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.EnumOrStringVal);
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto E = Ctx.getExpr(SpF->Value, false);
                if (!Slot || !Attrs || !E || !frontend::ast::isa<frontend::ast::SpliceExpr>(*E))
                {
                    return std::unexpected(makeAstError(Cb, "invalid SpliceDecl"));
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::SpliceDecl>(*Slot, *Attrs, frontend::ast::cast<frontend::ast::SpliceExpr>(*E), PackF->Value.BoolVal, Ctx.optOrdinal(EllF->Value), Span);
            }
            else if (K == "ErrorDecl")
            {
                Out.Decls[I] = AstCtx.make<frontend::ast::ErrorDecl>(Span);
            }
            else
            {
                return std::unexpected(makeAstError(Cb, "unknown AST node kind '" + Node.KindName + "'"));
            }
        }
        return Out;
    }
} // namespace ink::inkmeta::wire
