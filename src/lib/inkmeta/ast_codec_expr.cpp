#include "ast_codec_internal.h"

namespace ink::inkmeta::wire
{
    using namespace ast_detail;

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

    namespace ast_detail
    {
        std::expected<bool, MetaError> decodeAstExprNode(AstDecoderContext& Ctx, std::string_view K, std::span<const WireField> F, core::SourceRange Span)
        {
            auto& AstCtx = Ctx.AstCtx;
            const auto& Cb = Ctx.Cb;
            auto& Out = Ctx.Out;
            const std::uint32_t I = Ctx.CurrentIdx;
            static_cast<void>(AstCtx);
            static_cast<void>(Cb);
            static_cast<void>(Out);
            static_cast<void>(I);
            if (K == "IntegerLiteralExpr")
            {
                const auto* BaseF = findField(F, "Base");
                const auto* RawF = findField(F, "RawText");
                const auto Base = (BaseF && BaseF->Value.Tag == AtomTag::Enum) ? parseNumericBase(BaseF->Value.asEnum()) : std::nullopt;
                auto Raw = RawF ? Ctx.decBlobStr(RawF->Value) : std::unexpected(makeAstError(Cb, "missing RawText"));
                if (!Base || !Raw)
                {
                    return std::unexpected(makeAstError(Cb, "malformed IntegerLiteralExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::IntegerLiteralExpr>(*Raw, *Base, Span);
            }
            else if (K == "FloatLiteralExpr")
            {
                const auto* RawF = findField(F, "RawText");
                auto Raw = RawF ? Ctx.decBlobStr(RawF->Value) : std::unexpected(makeAstError(Cb, "missing RawText"));
                if (!Raw)
                {
                    return std::unexpected(std::move(Raw.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::FloatLiteralExpr>(*Raw, Span);
            }
            else if (K == "CharLiteralExpr")
            {
                const auto* ValF = findField(F, "Value");
                const auto* RawF = findField(F, "Raw");
                if (!ValF || !RawF || ValF->Value.Tag != AtomTag::Unsigned || RawF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed CharLiteralExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::CharLiteralExpr>(static_cast<char32_t>(ValF->Value.asUnsigned()), RawF->Value.asBool(), Span);
            }
            else if (K == "StringLiteralExpr")
            {
                const auto* DecF = findField(F, "Decoded");
                const auto* ModeF = findField(F, "Mode");
                const auto Mode = (ModeF && ModeF->Value.Tag == AtomTag::Enum) ? parseStringMode(ModeF->Value.asEnum()) : std::nullopt;
                auto Dec = DecF ? Ctx.decBlobStr(DecF->Value) : std::unexpected(makeAstError(Cb, "missing Decoded"));
                if (!Mode || !Dec)
                {
                    return std::unexpected(makeAstError(Cb, "malformed StringLiteralExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::StringLiteralExpr>(*Dec, *Mode, Span);
            }
            else if (K == "BoolLiteralExpr")
            {
                const auto* ValF = findField(F, "Value");
                if (!ValF || ValF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed BoolLiteralExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::BoolLiteralExpr>(ValF->Value.asBool(), Span);
            }
            else if (K == "NullptrLiteralExpr")
            {
                Out.Exprs[I] = AstCtx.make<frontend::ast::NullptrLiteralExpr>(Span);
            }
            else if (K == "IdentifierExpr")
            {
                const auto* NF = findField(F, "Name");
                auto N = NF ? Ctx.decName(NF->Value) : std::unexpected(makeAstError(Cb, "missing Name"));
                if (!N)
                {
                    return std::unexpected(std::move(N.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::IdentifierExpr>(*N, Span);
            }
            else if (K == "DynamicIdentExpr")
            {
                const auto* NEF = findField(F, "NameExpr");
                const auto* OrdF = findField(F, "DollarTokenOrdinal");
                const auto* SubF = findField(F, "Substitution");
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
                const auto* MF = findField(F, "Member");
                auto M = MF ? Ctx.decDeclName(MF->Value) : std::unexpected(makeAstError(Cb, "missing Member"));
                if (!M)
                {
                    return std::unexpected(std::move(M.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::SuperMemberExpr>(*M, Span);
            }
            else if (K == "SuperCallExpr")
            {
                const auto* ArgsF = findField(F, "Args");
                if (!ArgsF || ArgsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed SuperCallExpr"));
                }
                std::vector<frontend::ast::Argument> Args;
                for (const auto& AA : ArgsF->Value.asSequence())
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
                const auto* PlaceF = findField(F, "Placement");
                const auto* TypeF = findField(F, "TargetType");
                const auto* ArgsF = findField(F, "Args");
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
                for (const auto& AA : ArgsF->Value.asSequence())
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
                const auto* InF = findField(F, "Inner");
                auto In = InF ? Ctx.getExpr(InF->Value, false) : std::unexpected(makeAstError(Cb, "missing Inner"));
                if (!In)
                {
                    return std::unexpected(std::move(In.error()));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::ParenExpr>(*In, Span);
            }
            else if (K == "TupleExpr" || K == "ArrayLiteralExpr")
            {
                const auto* ElemsF = findField(F, "Elements");
                if (!ElemsF || ElemsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Tuple/ArrayLiteralExpr"));
                }
                std::vector<frontend::ast::ExpandableExpr> Elems;
                for (const auto& EA : ElemsF->Value.asSequence())
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ExpandableExpr"));
                    }
                    const auto* VF = findField(EA.asRecord(), "Value");
                    const auto* PF = findField(EA.asRecord(), "IsPackExpansion");
                    const auto* EF = findField(EA.asRecord(), "EllipsisTokenOrdinal");
                    const auto* SF = findField(EA.asRecord(), "Span");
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
                    Elems.push_back({*V, PF->Value.asBool(), Ctx.optOrdinal(EF->Value), *Sp});
                }
                Out.Exprs[I] = (K == "TupleExpr") ? static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::TupleExpr>(AstCtx.copySpan(Elems), Span)) : static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::ArrayLiteralExpr>(AstCtx.copySpan(Elems), Span));
            }
            else if (K == "ArrayRepeatExpr")
            {
                const auto* VF = findField(F, "Value");
                const auto* CF = findField(F, "Count");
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
                const auto* EntF = findField(F, "Entries");
                if (!EntF || EntF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed MapLiteralExpr"));
                }
                std::vector<frontend::ast::MapEntry> Entries;
                for (const auto& EA : EntF->Value.asSequence())
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed MapEntry"));
                    }
                    const auto* IsSpF = findField(EA.asRecord(), "IsSpread");
                    const auto* VF = findField(EA.asRecord(), "Value");
                    const auto* SF = findField(EA.asRecord(), "Span");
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
                    if (IsSpF->Value.asBool())
                    {
                        const auto* EF = findField(EA.asRecord(), "EllipsisTokenOrdinal");
                        Entries.push_back(frontend::ast::MapEntry::makeSpread({*V, EF ? Ctx.optOrdinal(EF->Value) : frontend::tokenizer::Token::InvalidPrePruneOrdinal, *Sp}));
                    }
                    else
                    {
                        const auto* KF = findField(EA.asRecord(), "Key");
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
                const auto* SpF = findField(F, "Spreads");
                if (!SpF || SpF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed UnresolvedSpreadCollectionExpr"));
                }
                std::vector<frontend::ast::SpreadItem> Spreads;
                for (const auto& SA : SpF->Value.asSequence())
                {
                    if (SA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed SpreadItem"));
                    }
                    const auto* VF = findField(SA.asRecord(), "Value");
                    const auto* EF = findField(SA.asRecord(), "EllipsisTokenOrdinal");
                    const auto* SF = findField(SA.asRecord(), "Span");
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
                const auto* OpF = findField(F, "Op");
                const auto* OpSpF = findField(F, "OpSpan");
                const auto* OperandF = findField(F, "Operand");
                if (!OpF || !OpSpF || !OperandF || OpF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed UnaryExpr"));
                }
                const auto Op = parseUnaryOpWire(OpF->Value.asEnum());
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
                const auto* OpF = findField(F, "Operand");
                const auto* KwF = findField(F, "AwaitKeywordOrigin");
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
                const auto* OpF = findField(F, "Op");
                const auto* OpSpF = findField(F, "OpSpan");
                const auto* LF = findField(F, "Left");
                const auto* RF = findField(F, "Right");
                if (!OpF || !OpSpF || !LF || !RF || OpF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed BinaryExpr"));
                }
                const auto Op = parseBinaryOpWire(OpF->Value.asEnum());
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
                const auto* SF = findField(F, "Start");
                const auto* EF = findField(F, "End");
                const auto* IncF = findField(F, "Inclusive");
                const auto* OpSpF = findField(F, "OpSpan");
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
                Out.Exprs[I] = AstCtx.make<frontend::ast::RangeExpr>(*S, *E, IncF->Value.asBool(), *OpSp, Span);
            }
            else if (K == "TypeTestExpr")
            {
                const auto* VF = findField(F, "Value");
                const auto* TF = findField(F, "TargetType");
                const auto* NegF = findField(F, "Negated");
                const auto* OpSpF = findField(F, "OpSpan");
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
                Out.Exprs[I] = AstCtx.make<frontend::ast::TypeTestExpr>(*V, *T, NegF->Value.asBool(), *OpSp, Span);
            }
            else if (K == "CallExpr" || K == "SubscriptOrGenericExpr")
            {
                const bool IsCall = (K == "CallExpr");
                const auto* TargetF = findField(F, IsCall ? "Callee" : "Target");
                const auto* ArgsF = findField(F, "Args");
                const auto* OptF = findField(F, "IsOptional");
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
                for (const auto& AA : ArgsF->Value.asSequence())
                {
                    auto Arg = Ctx.decArg(AA);
                    if (!Arg)
                    {
                        return std::unexpected(std::move(Arg.error()));
                    }
                    Args.push_back(*Arg);
                }
                Out.Exprs[I] = IsCall ? static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::CallExpr>(*Target, AstCtx.copySpan(Args), OptF->Value.asBool(), Span)) : static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::SubscriptOrGenericExpr>(*Target, AstCtx.copySpan(Args), OptF->Value.asBool(), Span));
            }
            else if (K == "PackIndexExpr")
            {
                const auto* TF = findField(F, "Target");
                const auto* IF = findField(F, "Index");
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
                const auto* BF = findField(F, "Base");
                const auto* MF = findField(F, "Member");
                const auto* AKF = findField(F, "AccessKind");
                const auto* OpSpF = findField(F, "OperatorSpan");
                if (!BF || !MF || !AKF || !OpSpF || AKF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed MemberAccessExpr"));
                }
                const auto AK = parseMemberAccessWire(AKF->Value.asEnum());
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
                const auto* CtF = findField(F, "IsComptime");
                const auto* CF = findField(F, "Condition");
                const auto* TF = findField(F, "ThenExpr");
                const auto* ElifsF = findField(F, "ElifBranches");
                const auto* EF = findField(F, "ElseExpr");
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
                for (const auto& EA : ElifsF->Value.asSequence())
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed IfExprElifBranch"));
                    }
                    const auto* EC = findField(EA.asRecord(), "Condition");
                    const auto* ET = findField(EA.asRecord(), "ThenExpr");
                    const auto* ES = findField(EA.asRecord(), "Span");
                    auto DecC = EC ? Ctx.getExpr(EC->Value, false) : std::unexpected(makeAstError(Cb, "missing Condition"));
                    auto DecT = ET ? Ctx.getExpr(ET->Value, false) : std::unexpected(makeAstError(Cb, "missing ThenExpr"));
                    auto DecS = ES ? Ctx.decSpan(ES->Value) : std::unexpected(makeAstError(Cb, "missing Span"));
                    if (!DecC || !DecT || !DecS)
                    {
                        return std::unexpected(makeAstError(Cb, "invalid IfExprElifBranch"));
                    }
                    Elifs.push_back({*DecC, *DecT, *DecS});
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::IfExpr>(CtF->Value.asBool(), *Cond, *Then, AstCtx.copySpan(Elifs), *Else, Span);
            }
            else if (K == "FuncTypeExpr")
            {
                const auto* TF = findField(F, "Type");
                auto T = TF ? Ctx.getType(TF->Value, false) : std::unexpected(makeAstError(Cb, "missing Type"));
                if (!T || !frontend::ast::isa<frontend::ast::FuncType>(*T))
                {
                    return std::unexpected(makeAstError(Cb, "invalid FuncType in FuncTypeExpr"));
                }
                Out.Exprs[I] = AstCtx.make<frontend::ast::FuncTypeExpr>(frontend::ast::cast<frontend::ast::FuncType>(*T), Span);
            }
            else if (K == "LambdaExpr")
            {
                const auto* AttrsF = findField(F, "Attributes");
                const auto* CtF = findField(F, "IsComptime");
                const auto* AsyncF = findField(F, "IsAsync");
                const auto* ASpF = findField(F, "AsyncSpan");
                const auto* CapsF = findField(F, "Captures");
                const auto* ParamsF = findField(F, "Params");
                const auto* RetF = findField(F, "ReturnType");
                const auto* BodyBlkF = findField(F, "BodyIsBlock");
                const auto* BodyF = findField(F, "Body");
                const auto* IntroF = findField(F, "IntroducerOrigin");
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
                if (!AsyncF->Value.asBool() && ASpF->Value.Tag != AtomTag::Null)
                {
                    return std::unexpected(makeAstError(Cb, "non-null AsyncSpan on non-async LambdaExpr"));
                }
                std::optional<std::span<const frontend::ast::CaptureItem>> Captures;
                if (CapsF->Value.Tag == AtomTag::Sequence)
                {
                    std::vector<frontend::ast::CaptureItem> Caps;
                    for (const auto& CA : CapsF->Value.asSequence())
                    {
                        if (CA.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeAstError(Cb, "malformed CaptureItem"));
                        }
                        const auto* ModF = findField(CA.asRecord(), "Modifier");
                        const auto* SelfF = findField(CA.asRecord(), "IsSelf");
                        const auto* PackF = findField(CA.asRecord(), "IsPackExpansion");
                        const auto* NameF = findField(CA.asRecord(), "Name");
                        const auto* InitF = findField(CA.asRecord(), "Init");
                        const auto* CIntroF = findField(CA.asRecord(), "IntroducerOrigin");
                        const auto* EllF = findField(CA.asRecord(), "EllipsisTokenOrdinal");
                        const auto* CSpF = findField(CA.asRecord(), "Span");
                        const auto Mod = (ModF && ModF->Value.Tag == AtomTag::Enum) ? parseRefModifierWire(ModF->Value.asEnum()) : std::nullopt;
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
                        Caps.push_back({*Mod, SelfF->Value.asBool(), PackF->Value.asBool(), *DN, *Init, *CIntro, Ctx.optOrdinal(EllF->Value), *CSp});
                    }
                    Captures = AstCtx.copySpan(Caps);
                }
                std::vector<frontend::ast::LambdaParam> Params;
                for (const auto& PA : ParamsF->Value.asSequence())
                {
                    if (PA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed LambdaParam"));
                    }
                    const auto* IsSpF = findField(PA.asRecord(), "IsSplice");
                    const auto* PIntroF = findField(PA.asRecord(), "IntroducerOrigin");
                    const auto* PSpF = findField(PA.asRecord(), "Span");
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
                    if (IsSpF->Value.asBool())
                    {
                        const auto* SF = findField(PA.asRecord(), "Splice");
                        auto Sp = SF ? Ctx.decSpliceItem(SF->Value) : std::unexpected(makeAstError(Cb, "missing Splice"));
                        if (!Sp)
                        {
                            return std::unexpected(std::move(Sp.error()));
                        }
                        Params.push_back({*Sp, *PIntro, *PSp});
                    }
                    else
                    {
                        const auto* ModF = findField(PA.asRecord(), "Modifier");
                        const auto* PackF = findField(PA.asRecord(), "IsPack");
                        const auto* EllF = findField(PA.asRecord(), "EllipsisTokenOrdinal");
                        const auto* NameF = findField(PA.asRecord(), "Name");
                        const auto* TypeF = findField(PA.asRecord(), "Type");
                        const auto* DefF = findField(PA.asRecord(), "DefaultValue");
                        const auto Mod = (ModF && ModF->Value.Tag == AtomTag::Enum) ? parseRefModifierWire(ModF->Value.asEnum()) : std::nullopt;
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
                        Params.push_back({frontend::ast::NormalLambdaParam{*Mod, PackF->Value.asBool(), Ctx.optOrdinal(EllF->Value), *BN, *T, *Def}, *PIntro, *PSp});
                    }
                }
                frontend::ast::LambdaExpr::BodyType BodyVal;
                if (BodyBlkF->Value.asBool())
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
                Out.Exprs[I] = AstCtx.make<frontend::ast::LambdaExpr>(*Attrs, CtF->Value.asBool(), AsyncF->Value.asBool(), *ASp, Captures, AstCtx.copySpan(Params), *Ret, BodyVal, *Intro, Span);
            }
            else if (K == "ComptimeExpr" || K == "ForwardExpr")
            {
                const auto* InF = findField(F, "Inner");
                auto In = InF ? Ctx.getExpr(InF->Value, false) : std::unexpected(makeAstError(Cb, "missing Inner"));
                if (!In)
                {
                    return std::unexpected(std::move(In.error()));
                }
                Out.Exprs[I] = (K == "ComptimeExpr") ? static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::ComptimeExpr>(*In, Span)) : static_cast<const frontend::ast::Expr*>(AstCtx.make<frontend::ast::ForwardExpr>(*In, Span));
            }
            else if (K == "SpliceExpr")
            {
                const auto* InF = findField(F, "Inner");
                const auto* OrdF = findField(F, "DollarTokenOrdinal");
                const auto* SubF = findField(F, "Substitution");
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
                const auto* KEF = findField(F, "KindExpr");
                const auto* ToksF = findField(F, "Tokens");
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
                for (const auto& TA : ToksF->Value.asSequence())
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
            else
            {
                return false;
            }
            return true;
        }
    } // namespace ast_detail
} // namespace ink::inkmeta::wire
