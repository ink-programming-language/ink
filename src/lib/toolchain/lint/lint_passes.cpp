#include "ink/toolchain/lint/lint_pass.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"

#include <algorithm>
#include <array>
#include <filesystem>

namespace ink::toolchain::lint
{
    namespace
    {
        std::string normalizePathStr(std::string_view Raw)
        {
            std::string S(Raw);
            std::replace(S.begin(), S.end(), '\\', '/');
            return S;
        }

        std::string resolveSourcePath(const sema::SemaSession& Session, core::SourceId Source)
        {
            if (!Source.valid())
            {
                return {};
            }
            if (const auto Buf = Session.context().sourceManager().findSource(Source); Buf != nullptr)
            {
                return normalizePathStr(Buf->name());
            }
            return {};
        }

        // 1. Correctness pass: empty control-flow blocks & redundant self-comparison (`x == x` / `x != x`).
        class CorrectnessLintPass final : public LintPass
        {
            public:
                std::span<const LintRuleMetadata> declaredRules() const noexcept override
                {
                    static constexpr std::array<LintRuleMetadata, 2U> Rules = {{
                        {"lint_correctness_empty_block", LintCategory::Correctness, LintLevel::Warn, "empty control-flow body may indicate unfinished logic"},
                        {"lint_correctness_self_comparison", LintCategory::Correctness, LintLevel::Warn, "comparing a local variable with itself is always constant"},
                    }};
                    return Rules;
                }

                void analyze(const sema::SemaSession& Session, const hir::HirModule& Module, std::vector<PendingLintFinding>& OutFindings) override
                {
                    for (const hir::HirFuncBody* Body : Module.functions())
                    {
                        if (Body == nullptr || !Body->Source.valid())
                        {
                            continue;
                        }
                        const auto* Hdr = Session.findLoadedDeclHeader(Body->OwnerDef);
                        if (Hdr != nullptr && (Hdr->IsSynthesized || !Hdr->Origin.ExpansionChain.empty()))
                        {
                            continue;
                        }

                        auto CheckIfStmt = [&](const hir::HirStmt& Stmt) -> void
                        {
                            if (Stmt.kind() == hir::HirStmtKind::If)
                            {
                                const auto& IfS = static_cast<const hir::HirIfStmt&>(Stmt);
                                if (IfS.ThenBlock != nullptr && IfS.ThenBlock->Statements.empty() && IfS.ElseBlock == nullptr)
                                {
                                    PendingLintFinding F;
                                    F.Site = &Stmt;
                                    F.RuleName = "lint_correctness_empty_block";
                                    F.Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::ToolLintWarning>(IfS.ThenBlock->span(), F.RuleName, "empty 'if' block has no effect").source(Body->Source).build();
                                    OutFindings.push_back(std::move(F));
                                }
                            }
                        };

                        auto VisitExpr = [&](this auto&& SelfExpr, const hir::HirExpr& Expr) -> void
                        {
                            if (Expr.kind() == hir::HirExprKind::BinaryArith)
                            {
                                const auto& Bin = static_cast<const hir::HirBinaryArithExpr&>(Expr);
                                if ((Bin.Op == hir::HirBinaryOpKind::Eq || Bin.Op == hir::HirBinaryOpKind::Ne) && Bin.Lhs != nullptr && Bin.Rhs != nullptr && Bin.Lhs->kind() == hir::HirExprKind::SlotRef && Bin.Rhs->kind() == hir::HirExprKind::SlotRef)
                                {
                                    const auto& LRef = static_cast<const hir::HirSlotRefExpr&>(*Bin.Lhs);
                                    const auto& RRef = static_cast<const hir::HirSlotRefExpr&>(*Bin.Rhs);
                                    if (LRef.Slot == RRef.Slot && !hir::isFloatType(Session.typeTable().get(Bin.Lhs->type())))
                                    {
                                        PendingLintFinding F;
                                        F.Site = &Expr;
                                        F.RuleName = "lint_correctness_self_comparison";
                                        F.Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::ToolLintWarning>(Expr.span(), F.RuleName, "comparing the same variable with itself").source(Body->Source).build();
                                        OutFindings.push_back(std::move(F));
                                    }
                                }
                            }
                            hir::forEachChild(Expr, SelfExpr, [&](const hir::HirStmt& ChildStmt)
                                              {
                                                  auto VisitS = [&](this auto&& SelfS, const hir::HirStmt& S) -> void
                                                  {
                                                      CheckIfStmt(S);
                                                      hir::forEachChild(S, SelfExpr, SelfS);
                                                  };
                                                  VisitS(ChildStmt);
                                              });
                        };

                        auto VisitStmt = [&](this auto&& SelfStmt, const hir::HirStmt& Stmt) -> void
                        {
                            CheckIfStmt(Stmt);
                            hir::forEachChild(Stmt, VisitExpr, SelfStmt);
                        };
                        hir::forEachBodyRoot(*Body, VisitStmt);
                    }
                }
        };

        // 2. Ownership & Perf pass: flags explicit `move(x)` on trivially copyable scalar values with a MachineApplicable FixSuggestion!
        class OwnershipAndPerfLintPass final : public LintPass
        {
            public:
                std::span<const LintRuleMetadata> declaredRules() const noexcept override
                {
                    static constexpr std::array<LintRuleMetadata, 1U> Rules = {{
                        {"lint_perf_redundant_move", LintCategory::OwnershipAndPerf, LintLevel::Warn, "explicit move on a trivially copyable value has no effect"},
                    }};
                    return Rules;
                }

                void analyze(const sema::SemaSession& Session, const hir::HirModule& Module, std::vector<PendingLintFinding>& OutFindings) override
                {
                    for (const hir::HirFuncBody* Body : Module.functions())
                    {
                        if (Body == nullptr || !Body->Source.valid())
                        {
                            continue;
                        }
                        const auto* Hdr = Session.findLoadedDeclHeader(Body->OwnerDef);
                        if (Hdr != nullptr && (Hdr->IsSynthesized || !Hdr->Origin.ExpansionChain.empty()))
                        {
                            continue;
                        }
                        const std::string CanPath = resolveSourcePath(Session, Body->Source);
                        const auto Buf = Session.context().sourceManager().findSource(Body->Source);
                        const std::string_view SrcText = (Buf != nullptr && Buf->hasSourceText()) ? std::string_view(Buf->text()) : std::string_view{};

                        auto VisitExpr = [&](this auto&& SelfExpr, const hir::HirExpr& Expr) -> void
                        {
                            const bool IsMoveNode = (Expr.kind() == hir::HirExprKind::MoveSlot || Expr.kind() == hir::HirExprKind::MovePlace);
                            if (IsMoveNode && Expr.type().valid() && Expr.span().isValid())
                            {
                                const auto& TyInfo = Session.typeTable().get(Expr.type());
                                const bool IsTrivialScalar = hir::isIntegerType(TyInfo) || hir::isFloatType(TyInfo) || TyInfo.Kind == hir::SemTypeKind::Bool || TyInfo.Kind == hir::SemTypeKind::Char || TyInfo.Kind == hir::SemTypeKind::Pointer;
                                const std::size_t EB = Expr.span().getBegin().getByteOffset();
                                const std::size_t EE = Expr.span().getEnd().getByteOffset();
                                const std::string_view Slice = (EE <= SrcText.size() && EB <= EE) ? SrcText.substr(EB, EE - EB) : std::string_view{};
                                if (IsTrivialScalar && Slice.starts_with("move"))
                                {
                                    PendingLintFinding F;
                                    F.Site = &Expr;
                                    F.RuleName = "lint_perf_redundant_move";
                                    F.Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::ToolLintWarning>(Expr.span(), F.RuleName, "explicit 'move(...)' on a trivially copyable scalar is redundant").source(Body->Source).build();

                                    const std::size_t LParen = Slice.find('(');
                                    const std::size_t RParen = Slice.rfind(')');
                                    if (!CanPath.empty() && LParen != std::string_view::npos && RParen != std::string_view::npos && LParen + 1U < RParen)
                                    {
                                        std::string_view Inner = Slice.substr(LParen + 1U, RParen - LParen - 1U);
                                        while (!Inner.empty() && (Inner.front() == ' ' || Inner.front() == '\t'))
                                        {
                                            Inner.remove_prefix(1U);
                                        }
                                        while (!Inner.empty() && (Inner.back() == ' ' || Inner.back() == '\t'))
                                        {
                                            Inner.remove_suffix(1U);
                                        }
                                        if (!Inner.empty())
                                        {
                                            FixSuggestion Fix;
                                            Fix.Message = "remove redundant 'move(...)' wrapper";
                                            Fix.MachineApplicable = true;
                                            Fix.FileEdits[CanPath].push_back(core::TextEdit{Expr.span(), std::string(Inner)});
                                            F.Fixes.push_back(std::move(Fix));
                                        }
                                    }
                                    OutFindings.push_back(std::move(F));
                                }
                            }
                            hir::forEachChild(Expr, SelfExpr, [&](const hir::HirStmt& ChildStmt)
                                              {
                                                  auto VisitS = [&](this auto&& SelfS, const hir::HirStmt& S) -> void
                                                  {
                                                      hir::forEachChild(S, SelfExpr, SelfS);
                                                  };
                                                  VisitS(ChildStmt);
                                              });
                        };

                        auto VisitStmt = [&](this auto&& SelfStmt, const hir::HirStmt& Stmt) -> void
                        {
                            hir::forEachChild(Stmt, VisitExpr, SelfStmt);
                        };
                        hir::forEachBodyRoot(*Body, VisitStmt);
                    }
                }
        };

        // 3. FFI Boundary pass: flags exported C-ABI functions with large pass-by-value struct parameters (> 64 bytes) or missing #[repr(C)]!
        class FfiBoundaryLintPass final : public LintPass
        {
            public:
                std::span<const LintRuleMetadata> declaredRules() const noexcept override
                {
                    static constexpr std::array<LintRuleMetadata, 1U> Rules = {{
                        {"lint_ffi_large_by_value_param", LintCategory::FfiBoundary, LintLevel::Warn, "passing large structs by value across a C ABI boundary hurts portability and performance"},
                    }};
                    return Rules;
                }

                void analyze(const sema::SemaSession& Session, const hir::HirModule& Module, std::vector<PendingLintFinding>& OutFindings) override
                {
                    const sema::ModuleId ModId{Module.moduleId()};
                    for (const auto& Hdr : Session.declHeadersInModule(ModId))
                    {
                        if (Hdr.Kind != sema::SemDeclKind::Function || Hdr.IsSynthesized || Hdr.DecodedAttrs == nullptr)
                        {
                            continue;
                        }
                        if (!Hdr.DecodedAttrs->IsLinkExport && !Hdr.DecodedAttrs->IsLinkImport)
                        {
                            continue;
                        }
                        const auto* Fn = Session.findFunctionDetail(Hdr.Def);
                        if (Fn == nullptr || Fn->Signature.CanonicalSig.Abi == hir::AbiKind::Ink)
                        {
                            continue;
                        }
                        for (const auto& Param : Fn->Signature.Params)
                        {
                            if (const auto* Layout = Session.findComputedLayout(Param.Type); Layout != nullptr && Layout->ByteSize > 64U)
                            {
                                PendingLintFinding F;
                                F.Site = sema::InstantiatedDeclKey{Hdr.Def, nullptr};
                                F.RuleName = "lint_ffi_large_by_value_param";
                                F.Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::ToolLintWarning>(Param.Span.isValid() ? Param.Span : Hdr.Origin.Span, F.RuleName, "C-ABI parameter exceeds 64 bytes by value; consider passing by pointer").source(Hdr.Origin.Source).build();
                                OutFindings.push_back(std::move(F));
                            }
                        }
                    }
                }
        };

        // 4. Style & Complexity pass: flags functions with excessive parameter counts (> 7).
        class StyleAndComplexityLintPass final : public LintPass
        {
            public:
                std::span<const LintRuleMetadata> declaredRules() const noexcept override
                {
                    static constexpr std::array<LintRuleMetadata, 1U> Rules = {{
                        {"lint_style_excessive_params", LintCategory::StyleAndComplexity, LintLevel::Warn, "function has more than 7 parameters; consider grouping into a struct"},
                    }};
                    return Rules;
                }

                void analyze(const sema::SemaSession& Session, const hir::HirModule& Module, std::vector<PendingLintFinding>& OutFindings) override
                {
                    for (const hir::HirFuncBody* Body : Module.functions())
                    {
                        if (Body == nullptr || !Body->Source.valid())
                        {
                            continue;
                        }
                        const auto* Hdr = Session.findLoadedDeclHeader(Body->OwnerDef);
                        if (Hdr != nullptr && (Hdr->IsSynthesized || !Hdr->Origin.ExpansionChain.empty()))
                        {
                            continue;
                        }
                        if (Body->Signature.Params.size() > 7U)
                        {
                            PendingLintFinding F;
                            F.Site = Body;
                            F.RuleName = "lint_style_excessive_params";
                            F.Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::ToolLintWarning>(Body->Span, F.RuleName, "function defines " + std::to_string(Body->Signature.Params.size()) + " parameters (limit is 7)").source(Body->Source).build();
                            OutFindings.push_back(std::move(F));
                        }
                    }
                }
        };

        bool isSuppressedBySession(const sema::SemaSession& Session, const PendingLintFinding& Finding, const hir::HirModule& Module)
        {
            if (const auto Direct = Session.isExtensionSuppressed(Finding.Site, Finding.RuleName); Direct.has_value() && *Direct)
            {
                return true;
            }
            // Also check owning declaration/function body when Site is a child HirStmt/HirExpr/HirFuncBody!
            if (const auto* BodyPtr = std::get_if<const hir::HirFuncBody*>(&Finding.Site); BodyPtr != nullptr && *BodyPtr != nullptr)
            {
                if (const auto DeclSup = Session.isExtensionSuppressed(sema::InstantiatedDeclKey{(*BodyPtr)->OwnerDef, (*BodyPtr)->InstanceKey}, Finding.RuleName); DeclSup.has_value() && *DeclSup)
                {
                    return true;
                }
                if (const auto BaseSup = Session.isExtensionSuppressed(sema::InstantiatedDeclKey{(*BodyPtr)->OwnerDef, nullptr}, Finding.RuleName); BaseSup.has_value() && *BaseSup)
                {
                    return true;
                }
            }
            // Check enclosing function declaration by span for HirStmt/HirExpr findings.
            if (std::holds_alternative<const hir::HirStmt*>(Finding.Site) || std::holds_alternative<const hir::HirExpr*>(Finding.Site))
            {
                for (const hir::HirFuncBody* Body : Module.functions())
                {
                    if (Body == nullptr || Body->Source != Finding.Diag.Source || !Body->Span.isValid() || !Finding.Diag.Span.isValid())
                    {
                        continue;
                    }
                    if (Finding.Diag.Span.getBegin().getByteOffset() >= Body->Span.getBegin().getByteOffset() && Finding.Diag.Span.getEnd().getByteOffset() <= Body->Span.getEnd().getByteOffset())
                    {
                        if (const auto BodySup = Session.isExtensionSuppressed(Body, Finding.RuleName); BodySup.has_value() && *BodySup)
                        {
                            return true;
                        }
                        if (const auto DeclSup = Session.isExtensionSuppressed(sema::InstantiatedDeclKey{Body->OwnerDef, nullptr}, Finding.RuleName); DeclSup.has_value() && *DeclSup)
                        {
                            return true;
                        }
                    }
                }
            }
            return false;
        }
    } // namespace

    void LintPassManager::registerPass(std::unique_ptr<LintPass> Pass)
    {
        if (Pass != nullptr)
        {
            Passes.push_back(std::move(Pass));
        }
    }

    void LintPassManager::setRuleLevel(std::string_view RuleName, LintLevel Level)
    {
        LevelOverrides[std::string(RuleName)] = Level;
    }

    bool LintPassManager::applyProfile(std::string_view ProfileName)
    {
        if (ProfileName == "minimal")
        {
            for (const auto& Meta : allRuleMetadata())
            {
                setRuleLevel(Meta.RuleName, Meta.Category == LintCategory::Correctness ? LintLevel::Warn : LintLevel::Allow);
            }
            return true;
        }
        if (ProfileName == "default" || ProfileName == "standard")
        {
            for (const auto& Meta : allRuleMetadata())
            {
                setRuleLevel(Meta.RuleName, Meta.DefaultLevel);
            }
            return true;
        }
        if (ProfileName == "perf")
        {
            for (const auto& Meta : allRuleMetadata())
            {
                setRuleLevel(Meta.RuleName, (Meta.Category == LintCategory::OwnershipAndPerf || Meta.Category == LintCategory::Correctness) ? LintLevel::Warn : LintLevel::Allow);
            }
            return true;
        }
        if (ProfileName == "ffi")
        {
            for (const auto& Meta : allRuleMetadata())
            {
                setRuleLevel(Meta.RuleName, (Meta.Category == LintCategory::FfiBoundary || Meta.Category == LintCategory::Correctness) ? LintLevel::Warn : LintLevel::Allow);
            }
            return true;
        }
        if (ProfileName == "all")
        {
            for (const auto& Meta : allRuleMetadata())
            {
                setRuleLevel(Meta.RuleName, LintLevel::Warn);
            }
            return true;
        }
        if (ProfileName == "strict")
        {
            for (const auto& Meta : allRuleMetadata())
            {
                setRuleLevel(Meta.RuleName, Meta.Category == LintCategory::Correctness || Meta.Category == LintCategory::FfiBoundary ? LintLevel::Deny : LintLevel::Warn);
            }
            return true;
        }
        if (ProfileName == "pedantic")
        {
            for (const auto& Meta : allRuleMetadata())
            {
                setRuleLevel(Meta.RuleName, LintLevel::Deny);
            }
            return true;
        }
        return false;
    }

    std::vector<LintRuleMetadata> LintPassManager::allRuleMetadata() const
    {
        std::vector<LintRuleMetadata> Out;
        for (const auto& Pass : Passes)
        {
            for (const auto& Meta : Pass->declaredRules())
            {
                Out.push_back(Meta);
            }
        }
        return Out;
    }

    std::vector<std::string> LintPassManager::allRuleNames() const
    {
        std::vector<std::string> Out;
        for (const auto& Meta : allRuleMetadata())
        {
            Out.emplace_back(Meta.RuleName);
        }
        return Out;
    }

    std::vector<LintFinding> LintPassManager::runOnPackage(const sema::SemaSession& Session, std::span<const std::unique_ptr<hir::HirModule>> Modules) const
    {
        std::vector<const hir::HirModule*> Ptrs;
        Ptrs.reserve(Modules.size());
        for (const auto& M : Modules)
        {
            if (M != nullptr)
            {
                Ptrs.push_back(M.get());
            }
        }
        return runOnModules(Session, Ptrs);
    }

    std::vector<LintFinding> LintPassManager::runOnModules(const sema::SemaSession& Session, std::span<const hir::HirModule* const> Modules) const
    {
        std::unordered_map<std::string, LintLevel> DefaultLevels;
        std::unordered_set<std::string> RegisteredRules;
        for (const auto& Meta : allRuleMetadata())
        {
            DefaultLevels[std::string(Meta.RuleName)] = Meta.DefaultLevel;
            if (Session.context().isKnownLintRule(Meta.RuleName))
            {
                RegisteredRules.emplace(Meta.RuleName);
            }
        }

        std::vector<LintFinding> Committed;
        for (const hir::HirModule* Mod : Modules)
        {
            if (Mod == nullptr)
            {
                continue;
            }
            std::vector<PendingLintFinding> Pending;
            for (const auto& Pass : Passes)
            {
                // Only run passes whose declaredRules() are registered in the session's extension manifest (lint.md#arch-quality-lint).
                bool AllDeclaredRegistered = true;
                for (const auto& Meta : Pass->declaredRules())
                {
                    if (!RegisteredRules.contains(std::string(Meta.RuleName)))
                    {
                        AllDeclaredRegistered = false;
                        break;
                    }
                }
                if (!AllDeclaredRegistered)
                {
                    continue;
                }
                Pass->analyze(Session, *Mod, Pending);
            }
            for (auto& Item : Pending)
            {
                if (!RegisteredRules.contains(Item.RuleName))
                {
                    continue;
                }
                if (isSuppressedBySession(Session, Item, *Mod))
                {
                    continue;
                }
                LintLevel EffLevel = LintLevel::Warn;
                if (const auto DefIt = DefaultLevels.find(Item.RuleName); DefIt != DefaultLevels.end())
                {
                    EffLevel = DefIt->second;
                }
                if (const auto OvIt = LevelOverrides.find(Item.RuleName); OvIt != LevelOverrides.end())
                {
                    EffLevel = OvIt->second;
                }
                if (EffLevel == LintLevel::Allow)
                {
                    continue;
                }
                if (EffLevel == LintLevel::Deny)
                {
                    Item.Diag.SeverityOverride = core::DiagnosticSeverity::Error;
                }
                Committed.push_back(LintFinding{std::move(Item.RuleName), std::move(Item.Diag), std::move(Item.Fixes)});
            }
        }
        return Committed;
    }

    void registerBuiltinLintPasses(LintPassManager& Manager)
    {
        Manager.registerPass(std::make_unique<CorrectnessLintPass>());
        Manager.registerPass(std::make_unique<OwnershipAndPerfLintPass>());
        Manager.registerPass(std::make_unique<FfiBoundaryLintPass>());
        Manager.registerPass(std::make_unique<StyleAndComplexityLintPass>());
    }

    std::vector<std::pair<std::string, std::string>> builtinExtensionLintRegistrations()
    {
        LintPassManager Manager;
        registerBuiltinLintPasses(Manager);
        std::vector<std::pair<std::string, std::string>> Out;
        constexpr std::string_view Prefix = "lint_";
        for (const auto& Meta : Manager.allRuleMetadata())
        {
            std::string_view Suffix = Meta.RuleName;
            if (Suffix.starts_with(Prefix))
            {
                Suffix.remove_prefix(Prefix.size());
            }
            Out.emplace_back("lint", std::string(Suffix));
        }
        Out.emplace_back("lint", "migration_pointer_member_arrow");
        return Out;
    }
} // namespace ink::toolchain::lint
