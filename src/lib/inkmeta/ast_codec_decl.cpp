#include "ast_codec_internal.h"

namespace ink::inkmeta::wire
{
    using namespace ast_detail;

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

    namespace ast_detail
    {
        std::expected<bool, MetaError> decodeAstDeclNode(AstDecoderContext& Ctx, std::string_view K, std::span<const WireField> F, core::SourceRange Span)
        {
            auto& AstCtx = Ctx.AstCtx;
            const auto& Cb = Ctx.Cb;
            auto& Out = Ctx.Out;
            const std::uint32_t I = Ctx.CurrentIdx;
            static_cast<void>(AstCtx);
            static_cast<void>(Cb);
            static_cast<void>(Out);
            static_cast<void>(I);
            if (K == "DirectImportDecl")
            {
                const auto* AttrsF = findField(F, "Attributes");
                const auto* TargetsF = findField(F, "Targets");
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
                for (const auto& TA : TargetsF->Value.asSequence())
                {
                    if (TA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed DottedAsName"));
                    }
                    const auto* SegsF = findField(TA.asRecord(), "PathSegments");
                    const auto* PSpF = findField(TA.asRecord(), "PathSpan");
                    const auto* AliasF = findField(TA.asRecord(), "Alias");
                    const auto* TSpF = findField(TA.asRecord(), "Span");
                    if (!SegsF || !PSpF || !AliasF || !TSpF || SegsF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed DottedAsName fields"));
                    }
                    std::vector<core::Name> Segs;
                    for (const auto& SA : SegsF->Value.asSequence())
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
                const auto* AttrsF = findField(F, "Attributes");
                const auto* DepthF = findField(F, "RelativeDepth");
                const auto* RSpF = findField(F, "RelativePrefixSpan");
                const auto* SegsF = findField(F, "ModulePathSegments");
                const auto* MSpF = findField(F, "ModulePathSpan");
                const auto* WildF = findField(F, "IsWildcard");
                const auto* ItemsF = findField(F, "Items");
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
                for (const auto& SA : SegsF->Value.asSequence())
                {
                    auto N = Ctx.decName(SA);
                    if (!N)
                    {
                        return std::unexpected(std::move(N.error()));
                    }
                    Segs.push_back(*N);
                }
                std::vector<frontend::ast::ImportAsName> Items;
                for (const auto& IA : ItemsF->Value.asSequence())
                {
                    if (IA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ImportAsName"));
                    }
                    const auto* NF = findField(IA.asRecord(), "Name");
                    const auto* AF = findField(IA.asRecord(), "Alias");
                    const auto* SF = findField(IA.asRecord(), "Span");
                    auto N = NF ? Ctx.decName(NF->Value) : std::unexpected(makeAstError(Cb, "missing Name"));
                    auto A = AF ? Ctx.decName(AF->Value) : std::unexpected(makeAstError(Cb, "missing Alias"));
                    auto Sp = SF ? Ctx.decSpan(SF->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!N || !A || !Sp)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid ImportAsName"));
                    }
                    Items.push_back({*N, *A, *Sp});
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::FromImportDecl>(*Attrs, static_cast<std::uint32_t>(DepthF->Value.asUnsigned()), *RSp, frontend::ast::DottedName{AstCtx.copySpan(Segs), *MSp}, WildF->Value.asBool(), AstCtx.copySpan(Items), Span);
            }
            else if (K == "VarDecl")
            {
                const auto* SlotF = findField(F, "Slot");
                const auto* ModsF = findField(F, "Modifiers");
                const auto* MutF = findField(F, "Mutability");
                const auto* BindsF = findField(F, "Bindings");
                const auto* IntroF = findField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !MutF || !BindsF || !IntroF || SlotF->Value.Tag != AtomTag::Enum || MutF->Value.Tag != AtomTag::Enum || BindsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed VarDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
                const auto Mut = parseMutabilityWire(MutF->Value.asEnum());
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Slot || !Mut || !Mods || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid VarDecl subfields"));
                }
                std::vector<frontend::ast::VarBinding> Bindings;
                for (const auto& BA : BindsF->Value.asSequence())
                {
                    if (BA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed VarBinding"));
                    }
                    const auto* TF = findField(BA.asRecord(), "Target");
                    const auto* TyF = findField(BA.asRecord(), "Type");
                    const auto* IF = findField(BA.asRecord(), "Init");
                    const auto* SF = findField(BA.asRecord(), "Span");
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
                const auto* SlotF = findField(F, "Slot");
                const auto* ModsF = findField(F, "Modifiers");
                const auto* QualF = findField(F, "ExplicitInterfaceQualifier");
                const auto* NameF = findField(F, "Name");
                const auto* RecvF = findField(F, "Receiver");
                const auto* ParamsF = findField(F, "Params");
                const auto* RetF = findField(F, "ReturnType");
                const auto* BodyF = findField(F, "Body");
                const auto* IntroF = findField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !QualF || !NameF || !RecvF || !ParamsF || !RetF || !BodyF || !IntroF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed FuncDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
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
                    const auto* RMF = findField(RecvF->Value.asRecord(), "Modifier");
                    const auto* RIF = findField(RecvF->Value.asRecord(), "IntroducerOrigin");
                    const auto* RSF = findField(RecvF->Value.asRecord(), "Span");
                    const auto RM = (RMF && RMF->Value.Tag == AtomTag::Enum) ? parseRefModifierWire(RMF->Value.asEnum()) : std::nullopt;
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
                const auto* SlotF = findField(F, "Slot");
                const auto* ModsF = findField(F, "Modifiers");
                const auto* TKF = findField(F, "TypeKind");
                const auto* NameF = findField(F, "Name");
                const auto* BasesF = findField(F, "Bases");
                const auto* MembersF = findField(F, "Members");
                const auto* IntroF = findField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !TKF || !NameF || !BasesF || !MembersF || !IntroF || SlotF->Value.Tag != AtomTag::Enum || TKF->Value.Tag != AtomTag::Enum || BasesF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed CompositeTypeDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
                const auto TK = parseCompositeTypeWire(TKF->Value.asEnum());
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Name = Ctx.decDeclName(NameF->Value);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Slot || !TK || !Mods || !Name || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid CompositeTypeDecl subfields"));
                }
                std::vector<frontend::ast::BaseItem> Bases;
                for (const auto& BA : BasesF->Value.asSequence())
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
                    for (const auto& MA : MembersF->Value.asSequence())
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
                const auto* AttrsF = findField(F, "Attributes");
                const auto* VarsF = findField(F, "Variants");
                const auto* IntroF = findField(F, "IntroducerOrigin");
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
                for (const auto& VA : VarsF->Value.asSequence())
                {
                    if (VA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed EnumVariant"));
                    }
                    const auto* NF = findField(VA.asRecord(), "Name");
                    const auto* DF = findField(VA.asRecord(), "Discriminant");
                    const auto* IF = findField(VA.asRecord(), "IntroducerOrigin");
                    const auto* SF = findField(VA.asRecord(), "Span");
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
                const auto* SlotF = findField(F, "Slot");
                const auto* ModsF = findField(F, "Modifiers");
                const auto* NameF = findField(F, "Name");
                const auto* BasesF = findField(F, "Bases");
                const auto* MembersF = findField(F, "Members");
                const auto* IntroF = findField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !NameF || !BasesF || !MembersF || !IntroF || SlotF->Value.Tag != AtomTag::Enum || BasesF->Value.Tag != AtomTag::Sequence || MembersF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed InterfaceDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
                auto Mods = Ctx.decModifiers(ModsF->Value);
                auto Name = Ctx.decDeclName(NameF->Value);
                auto Intro = Ctx.decOrigin(IntroF->Value, true);
                if (!Slot || !Mods || !Name || !Intro)
                {
                    return std::unexpected(makeAstError(Cb, "invalid InterfaceDecl"));
                }
                std::vector<frontend::ast::BaseItem> Bases;
                for (const auto& BA : BasesF->Value.asSequence())
                {
                    auto B = Ctx.decBaseItem(BA);
                    if (!B)
                    {
                        return std::unexpected(std::move(B.error()));
                    }
                    Bases.push_back(*B);
                }
                std::vector<const frontend::ast::Decl*> Members;
                for (const auto& MA : MembersF->Value.asSequence())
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
                const auto* SlotF = findField(F, "Slot");
                const auto* ModsF = findField(F, "Modifiers");
                const auto* NameF = findField(F, "Name");
                const auto* ExprF = findField(F, "AliasedExpr");
                const auto* IntroF = findField(F, "IntroducerOrigin");
                if (!SlotF || !ModsF || !NameF || !ExprF || !IntroF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed TypeAliasDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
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
                const auto* ModsF = findField(F, "Modifiers");
                const auto* TargetF = findField(F, "TargetType");
                const auto* MembersF = findField(F, "Members");
                const auto* IntroF = findField(F, "IntroducerOrigin");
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
                for (const auto& MA : MembersF->Value.asSequence())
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
                const auto* ModsF = findField(F, "Modifiers");
                const auto* OptsF = findField(F, "Options");
                const auto* NameF = findField(F, "Name");
                const auto* ParamsF = findField(F, "Params");
                const auto* IntroF = findField(F, "IntroducerOrigin");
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
                for (const auto& OA : OptsF->Value.asSequence())
                {
                    if (OA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed MetaOption"));
                    }
                    const auto* KF = findField(OA.asRecord(), "Key");
                    const auto* KSF = findField(OA.asRecord(), "KeySpan");
                    const auto* VF = findField(OA.asRecord(), "Value");
                    const auto* SF = findField(OA.asRecord(), "Span");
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
                    const auto* RetF = findField(F, "ReturnType");
                    const auto* BodyF = findField(F, "Body");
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
                const auto* SlotF = findField(F, "Slot");
                const auto* AttrsF = findField(F, "Attributes");
                const auto* CF = findField(F, "Condition");
                const auto* ThenF = findField(F, "ThenBranch");
                const auto* ElifsF = findField(F, "ElifBranches");
                const auto* ElseF = findField(F, "ElseBranch");
                if (!SlotF || !AttrsF || !CF || !ThenF || !ElifsF || !ElseF || SlotF->Value.Tag != AtomTag::Enum || ElifsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeDeclIf"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto Cond = Ctx.getExpr(CF->Value, false);
                auto Then = Ctx.decDeclSpliceBranch(ThenF->Value);
                if (!Slot || !Attrs || !Cond || !Then)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeDeclIf"));
                }
                std::vector<frontend::ast::ComptimeDeclElifBranch> Elifs;
                for (const auto& EA : ElifsF->Value.asSequence())
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ComptimeDeclElifBranch"));
                    }
                    const auto* EC = findField(EA.asRecord(), "Condition");
                    const auto* EB = findField(EA.asRecord(), "Branch");
                    const auto* ES = findField(EA.asRecord(), "Span");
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
                const auto* SlotF = findField(F, "Slot");
                const auto* AttrsF = findField(F, "Attributes");
                const auto* LF = findField(F, "Label");
                const auto* HF = findField(F, "Header");
                const auto* BF = findField(F, "Body");
                const auto* OrdF = findField(F, "ForTokenOrdinal");
                if (!SlotF || !AttrsF || !LF || !HF || !BF || !OrdF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeDeclFor"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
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
                const auto* SlotF = findField(F, "Slot");
                const auto* AttrsF = findField(F, "Attributes");
                const auto* BF = findField(F, "Body");
                if (!SlotF || !AttrsF || !BF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeBlockDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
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
                const auto* SlotF = findField(F, "Slot");
                const auto* LF = findField(F, "Label");
                if (!SlotF || !LF || SlotF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ComptimeBreak/ContinueDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
                auto L = Ctx.decDeclName(LF->Value);
                if (!Slot || !L)
                {
                    return std::unexpected(makeAstError(Cb, "invalid ComptimeBreak/ContinueDecl"));
                }
                Out.Decls[I] = (K == "ComptimeBreakDecl") ? static_cast<const frontend::ast::Decl*>(AstCtx.make<frontend::ast::ComptimeBreakDecl>(*Slot, *L, Span)) : static_cast<const frontend::ast::Decl*>(AstCtx.make<frontend::ast::ComptimeContinueDecl>(*Slot, *L, Span));
            }
            else if (K == "SpliceDecl")
            {
                const auto* SlotF = findField(F, "Slot");
                const auto* AttrsF = findField(F, "Attributes");
                const auto* SpF = findField(F, "Splice");
                const auto* PackF = findField(F, "IsPackExpansion");
                const auto* EllF = findField(F, "EllipsisTokenOrdinal");
                if (!SlotF || !AttrsF || !SpF || !PackF || !EllF || SlotF->Value.Tag != AtomTag::Enum || PackF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed SpliceDecl"));
                }
                const auto Slot = parseDeclSlotWire(SlotF->Value.asEnum());
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                auto E = Ctx.getExpr(SpF->Value, false);
                if (!Slot || !Attrs || !E || !frontend::ast::isa<frontend::ast::SpliceExpr>(*E))
                {
                    return std::unexpected(makeAstError(Cb, "invalid SpliceDecl"));
                }
                Out.Decls[I] = AstCtx.make<frontend::ast::SpliceDecl>(*Slot, *Attrs, frontend::ast::cast<frontend::ast::SpliceExpr>(*E), PackF->Value.asBool(), Ctx.optOrdinal(EllF->Value), Span);
            }
            else if (K == "ErrorDecl")
            {
                Out.Decls[I] = AstCtx.make<frontend::ast::ErrorDecl>(Span);
            }
            else
            {
                return false;
            }
            return true;
        }
    } // namespace ast_detail
} // namespace ink::inkmeta::wire
