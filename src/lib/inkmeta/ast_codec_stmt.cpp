#include "ast_codec_internal.h"

namespace ink::inkmeta::wire
{
    using namespace ast_detail;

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

    namespace ast_detail
    {
        std::expected<bool, MetaError> decodeAstStmtNode(AstDecoderContext& Ctx, std::string_view K, std::span<const WireField> F, core::SourceRange Span)
        {
            auto& AstCtx = Ctx.AstCtx;
            const auto& Cb = Ctx.Cb;
            auto& Out = Ctx.Out;
            const std::uint32_t I = Ctx.CurrentIdx;
            static_cast<void>(AstCtx);
            static_cast<void>(Cb);
            static_cast<void>(Out);
            static_cast<void>(I);
            if (K == "DeclStmt")
            {
                const auto* DF = findField(F, "Declaration");
                auto D = DF ? Ctx.getDecl(DF->Value, false) : std::unexpected(makeAstError(Cb, "missing Declaration"));
                if (!D)
                {
                    return std::unexpected(std::move(D.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::DeclStmt>(*D, Span);
            }
            else if (K == "BlockStmt" || K == "SpliceBlockStmt")
            {
                const auto* SF = findField(F, "Statements");
                if (!SF || SF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeAstError(Cb, "malformed Block/SpliceBlockStmt"));
                }
                std::vector<const frontend::ast::Stmt*> Vec;
                for (const auto& SA : SF->Value.asSequence())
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
                const auto* EF = findField(F, "Expression");
                auto E = EF ? Ctx.getExpr(EF->Value, false) : std::unexpected(makeAstError(Cb, "missing Expression"));
                if (!E)
                {
                    return std::unexpected(std::move(E.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::ExprStmt>(*E, Span);
            }
            else if (K == "AssignStmt")
            {
                const auto* TF = findField(F, "Target");
                const auto* OpF = findField(F, "Op");
                const auto* OpSpF = findField(F, "OpSpan");
                const auto* VF = findField(F, "Value");
                if (!TF || !OpF || !OpSpF || !VF || OpF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeAstError(Cb, "malformed AssignStmt"));
                }
                const auto Op = parseAssignOpWire(OpF->Value.asEnum());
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
                const auto* HF = findField(F, "Header");
                const auto* ThenF = findField(F, "ThenBlock");
                const auto* ElifsF = findField(F, "ElifBranches");
                const auto* ElseF = findField(F, "ElseBlock");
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
                for (const auto& EA : ElifsF->Value.asSequence())
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed IfStmtElifBranch"));
                    }
                    const auto* EH = findField(EA.asRecord(), "Header");
                    const auto* ET = findField(EA.asRecord(), "ThenBlock");
                    const auto* ES = findField(EA.asRecord(), "Span");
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
                const auto* CF = findField(F, "Condition");
                const auto* ThenF = findField(F, "ThenBranch");
                const auto* ElifsF = findField(F, "ElifBranches");
                const auto* ElseF = findField(F, "ElseBranch");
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
                for (const auto& EA : ElifsF->Value.asSequence())
                {
                    if (EA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed ComptimeStmtElifBranch"));
                    }
                    const auto* EC = findField(EA.asRecord(), "Condition");
                    const auto* EB = findField(EA.asRecord(), "Branch");
                    const auto* ES = findField(EA.asRecord(), "Span");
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
                const auto* HF = findField(F, "Header");
                const auto* ArmsF = findField(F, "Arms");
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
                for (const auto& AA : ArmsF->Value.asSequence())
                {
                    if (AA.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeAstError(Cb, "malformed SwitchArm"));
                    }
                    const auto* DefF = findField(AA.asRecord(), "IsDefault");
                    const auto* CasesF = findField(AA.asRecord(), "CaseItems");
                    const auto* BF = findField(AA.asRecord(), "Body");
                    const auto* SF = findField(AA.asRecord(), "Span");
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
                    for (const auto& CA : CasesF->Value.asSequence())
                    {
                        auto E = Ctx.getExpr(CA, false);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        Cases.push_back(*E);
                    }
                    Arms.push_back({DefF->Value.asBool(), AstCtx.copySpan(Cases), *B, *Sp});
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::SwitchStmt>(*H, AstCtx.copySpan(Arms), Span);
            }
            else if (K == "WhileStmt" || K == "DoWhileStmt")
            {
                const auto* CF = findField(F, "Condition");
                const auto* BF = findField(F, "Body");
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
                const auto* IsAwF = findField(F, "IsAwait");
                const auto* AwOrigF = findField(F, "AwaitKeywordOrigin");
                const auto* HF = findField(F, "Header");
                const auto* BF = findField(F, "Body");
                if (!IsAwF || !AwOrigF || !HF || !BF || IsAwF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeAstError(Cb, "malformed ForStmt"));
                }
                std::optional<frontend::ast::TokenOrigin> AwOrig;
                if (IsAwF->Value.asBool())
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
                const auto* HF = findField(F, "Header");
                const auto* BF = findField(F, "Body");
                const auto* OrdF = findField(F, "ForTokenOrdinal");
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
                const auto* LF = findField(F, "Label");
                const auto* BF = findField(F, "Body");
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
                const auto* AttrsF = findField(F, "Attributes");
                const auto* BF = findField(F, "Body");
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
                const auto* VF = findField(F, "Value");
                auto V = VF ? Ctx.getExpr(VF->Value, true) : std::unexpected(makeAstError(Cb, "missing Value"));
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::ReturnStmt>(*V, Span);
            }
            else if (K == "BreakStmt" || K == "ContinueStmt" || K == "ComptimeBreakStmt" || K == "ComptimeContinueStmt")
            {
                const auto* LF = findField(F, "Label");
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
                const auto* BF = findField(F, "Body");
                auto B = BF ? Ctx.getStmt(BF->Value, false) : std::unexpected(makeAstError(Cb, "missing Body"));
                if (!B)
                {
                    return std::unexpected(std::move(B.error()));
                }
                Out.Stmts[I] = AstCtx.make<frontend::ast::DeferStmt>(*B, Span);
            }
            else if (K == "YieldStmt")
            {
                const auto* VF = findField(F, "Value");
                const auto* KwF = findField(F, "YieldKeywordOrigin");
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
                const auto* SpF = findField(F, "Splice");
                const auto* EllF = findField(F, "EllipsisTokenOrdinal");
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
            else
            {
                return false;
            }
            return true;
        }
    } // namespace ast_detail
} // namespace ink::inkmeta::wire
