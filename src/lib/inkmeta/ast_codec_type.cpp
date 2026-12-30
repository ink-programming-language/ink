#include "ast_codec_internal.h"

namespace ink::inkmeta::wire
{
    using namespace ast_detail;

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

    namespace ast_detail
    {
        std::expected<bool, MetaError> decodeAstTypeNode(AstDecoderContext& Ctx, std::string_view K, std::span<const WireField> F, core::SourceRange Span)
        {
            auto& AstCtx = Ctx.AstCtx;
            const auto& Cb = Ctx.Cb;
            auto& Out = Ctx.Out;
            const std::uint32_t I = Ctx.CurrentIdx;
            static_cast<void>(AstCtx);
            static_cast<void>(Cb);
            static_cast<void>(Out);
            static_cast<void>(I);
            if (K == "PointerType" || K == "ReferenceType")
            {
                const auto* InnerF = findField(F, "Inner");
                const auto* ConstF = findField(F, "IsConst");
                const auto* PrefF = findField(F, "PrefixSpan");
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
                Out.Types[I] = (K == "PointerType") ? static_cast<const frontend::ast::TypeNode*>(AstCtx.make<frontend::ast::PointerType>(*Inner, ConstF->Value.asBool(), *Pref, Span)) : static_cast<const frontend::ast::TypeNode*>(AstCtx.make<frontend::ast::ReferenceType>(*Inner, ConstF->Value.asBool(), *Pref, Span));
            }
            else if (K == "NamedType")
            {
                const auto* SegsF = findField(F, "Segments");
                auto Segs = SegsF ? Ctx.decTypeSegments(SegsF->Value) : std::unexpected(makeAstError(Cb, "malformed NamedType"));
                if (!Segs)
                {
                    return std::unexpected(std::move(Segs.error()));
                }
                Out.Types[I] = AstCtx.make<frontend::ast::NamedType>(*Segs, Span);
            }
            else if (K == "FuncType")
            {
                const auto* AttrsF = findField(F, "Attributes");
                const auto* SpellF = findField(F, "Spelling");
                const auto* ParamsF = findField(F, "Params");
                const auto* VarF = findField(F, "HasCVariadic");
                const auto* VSpF = findField(F, "VariadicSpan");
                const auto* RetF = findField(F, "ReturnType");
                if (!AttrsF || !SpellF || !ParamsF || !VarF || !VSpF || !RetF || SpellF->Value.Tag != AtomTag::Enum || ParamsF->Value.Tag != AtomTag::Sequence || VarF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed FuncType"));
                }
                auto Attrs = Ctx.decAttrs(AttrsF->Value);
                const auto Spell = parseFuncTypeSpelling(SpellF->Value.asEnum());
                auto VSp = Ctx.decSpan(VSpF->Value);
                auto Ret = Ctx.getType(RetF->Value, true);
                if (!Attrs || !Spell || !VSp || !Ret)
                {
                    return std::unexpected(makeAstError(Cb, "invalid FuncType subfields"));
                }
                std::vector<frontend::ast::FuncTypeParam> Params;
                for (const auto& PA : ParamsF->Value.asSequence())
                {
                    auto BT = Ctx.decBaseType(PA);
                    if (!BT)
                    {
                        return std::unexpected(std::move(BT.error()));
                    }
                    Params.push_back(*BT);
                }
                Out.Types[I] = AstCtx.make<frontend::ast::FuncType>(*Attrs, *Spell, AstCtx.copySpan(Params), VarF->Value.asBool(), *VSp, *Ret, Span);
            }
            else if (K == "ParenType")
            {
                const auto* InnerF = findField(F, "Inner");
                const auto* SufF = findField(F, "Suffixes");
                const auto* TailF = findField(F, "TailSegments");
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
            else
            {
                return false;
            }
            return true;
        }
    } // namespace ast_detail
} // namespace ink::inkmeta::wire
