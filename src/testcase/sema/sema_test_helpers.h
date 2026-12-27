#ifndef INK_TESTCASE_SEMA_SEMA_TEST_HELPERS_H
#define INK_TESTCASE_SEMA_SEMA_TEST_HELPERS_H

#include "../diagnostic_coverage.h"
#include "../expected_assertions.h"
#include "builtin_fixture.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/sema/check/type_checker.h"
#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/generics/pack_expander.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/generics/template_phase1.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/nominal_checker.h"
#include "ink/sema/types/type_resolver.h"
#include "ink/target/target_context.h"

#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace ink::sema::test
{
    inline target::TargetContext makeTestTarget(target::TargetArch Arch = target::TargetArch::X86_64, target::TargetOS OS = target::TargetOS::Windows, std::string AbiEnv = "msvc")
    {
        target::TargetContextMetadata Metadata;
        Metadata.AbiEnvironment = std::move(AbiEnv);
        auto Expected = target::TargetContext::tryCreate(Arch, OS, target::ByteOrder::LittleEndian, true, std::move(Metadata));
        // A harness cannot run on a substitute target when its fixed ABI is invalid.
        INK_PANIC_IF(!Expected, "invalid sema test target, validation error " + ::testing::PrintToString(Expected.error()));
        return std::move(*Expected);
    }

    struct SemaTestHarness
    {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics;
            core::ScopedDiagnosticConsumer Subscription;
            frontend::FrontendContext Frontend;
            target::TargetContext Target;
            SemaContext Context;
            // ParsedUnits owns AST arenas referenced by Session and Driver, so declare it before them.
            std::vector<frontend::parser::ParsedUnit> ParsedUnits;
            std::vector<ModuleId> PackageModules;
            std::unique_ptr<SemaSession> Session;
            std::unique_ptr<SemaDriver> Driver;

            explicit SemaTestHarness(target::TargetContext TargetValue = makeTestTarget(), SemaSessionOptions Options = {}, core::SemaConfigLimits Limits = {})
                : Diagnostics(Sources),
                  Subscription(Diagnostics, Collector),
                  Frontend(Sources, Diagnostics),
                  Target(std::move(TargetValue)),
                  Context(Frontend, Limits)
            {
                if (Options.CurrentPackageName.empty())
                {
                    Options.CurrentPackageName = "app";
                }
                Session = std::make_unique<SemaSession>(Context, Target, std::move(Options));
                Driver = std::make_unique<SemaDriver>(*Session);
            }

            std::optional<ModuleId> addSourceModule(std::string CanonicalPath, std::string SourceText, std::string PackageName = "app", std::optional<std::string> DirectoryFile = std::nullopt)
            {
                const bool IsDirectory = DirectoryFile.has_value();
                std::string VirtualFile = IsDirectory ? std::move(*DirectoryFile) : CanonicalPath + ".ink";
                const auto Added = Sources.tryAddSource(VirtualFile, std::move(SourceText));
                INK_RETURN_IF(!Added.has_value(), std::nullopt);
                const auto Tokenized = frontend::tokenizer::tokenizeSource(Frontend, *Added);
                frontend::preprocessor::PreprocessorStandardOptions PreprocOpts;
                PreprocOpts.Target = Target;
                const auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PreprocOpts);
                INK_RETURN_IF(!Env.has_value(), std::nullopt);
                const auto Preprocessed = frontend::preprocessor::preprocess(Frontend, Tokenized, *Env);
                frontend::parser::ParsedUnit Unit = frontend::parser::parse(Frontend, Preprocessed);
                // Directory fixtures require a valid root. Ordinary diagnostic tests also exercise recovered syntax.
                INK_RETURN_IF(IsDirectory && !Unit.Succeeded, std::nullopt);
                const frontend::ast::TranslationUnit* Root = Unit.Root;
                ParsedUnits.push_back(std::move(Unit));

                const auto ModId = Session->registerSourceModule(std::move(PackageName), std::move(CanonicalPath), std::move(VirtualFile), IsDirectory, *Added, Root);
                INK_RETURN_IF(!ModId.has_value(), std::nullopt);
                PackageModules.push_back(*ModId);
                return *ModId;
            }

            SemaCompileOutput compile()
            {
                return Driver->compilePackage(PackageModules);
            }

            bool hasDiagnostic(core::DiagnosticKind Kind) const noexcept
            {
                return countDiagnostic(Kind) > 0U;
            }

            std::size_t countDiagnostic(core::DiagnosticKind Kind) const noexcept
            {
                return findDiagnostics(Kind).Count;
            }

            // The match borrows the collector's storage until the next diagnostic or clear.
            std::expected<const core::Diagnostic*, std::string> findUniqueDiagnostic(core::DiagnosticKind Kind) const
            {
                const auto Matches = findDiagnostics(Kind);
                INK_RETURN_UNEXPECTED_IF(Matches.Count != 1U, std::string("expected exactly one ") + core::diagnosticCode(Kind) + " diagnostic, got " + std::to_string(Matches.Count) + "\n" + dumpDiagnostics());
                return Matches.Last;
            }

            std::string dumpDiagnostics() const
            {
                std::string Out;
                for (const core::Diagnostic& Diag : Collector.diagnostics())
                {
                    const auto Formatted = core::formatDiagnosticMessage(Diag);
                    Out.append(Diag.code());
                    Out.append(": ");
                    Out.append(Formatted.Message);
                    if (Diag.Source.valid() && Diag.Span.isValid())
                    {
                        if (const auto Buf = Sources.findSource(Diag.Source))
                        {
                            const auto Snippet = core::sourceTextInRange(Buf->text(), Diag.Span);
                            if (!Snippet.empty())
                            {
                                Out.append(" [");
                                Out.append(Snippet);
                                Out.push_back(']');
                            }
                        }
                    }
                    Out.push_back('\n');
                }
                return Out;
            }

            std::optional<hir::DefId> findDecl(ModuleId Mod, std::string_view NameText) const noexcept
            {
                const core::Name TargetName = core::NamePool::instance().intern(NameText);
                for (const SemDeclHeader& Header : Session->declHeadersInModule(Mod))
                {
                    INK_RETURN_IF(Header.Name == TargetName, Header.Def);
                }
                return std::nullopt;
            }

        private:
            struct DiagnosticMatches
            {
                    std::size_t Count = 0U;
                    const core::Diagnostic* Last = nullptr;
            };

            DiagnosticMatches findDiagnostics(core::DiagnosticKind Kind) const noexcept
            {
                DiagnosticMatches Matches;
                for (const core::Diagnostic& Diag : Collector.diagnostics())
                {
                    if (Diag.Kind == Kind)
                    {
                        ink::test::expectDiagnostic(Diag, Kind);
                        ++Matches.Count;
                        Matches.Last = &Diag;
                    }
                }
                return Matches;
            }
    };

    struct BuiltinSemaTestHarness final : SemaTestHarness
    {
            explicit BuiltinSemaTestHarness(core::SemaConfigLimits Limits = {})
                : SemaTestHarness(makeTestTarget(), {}, Limits)
            {
                bindTestBuiltins(*Session);
            }

            explicit BuiltinSemaTestHarness(SemaSessionOptions Options, core::SemaConfigLimits Limits = {})
                : SemaTestHarness(makeTestTarget(), std::move(Options), Limits)
            {
                bindTestBuiltins(*Session);
            }
    };

    inline void expectSourceDiagnostic(std::string Source, core::DiagnosticKind Kind)
    {
        SCOPED_TRACE(Source);
        SCOPED_TRACE(core::diagnosticCode(Kind));
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", std::move(Source))) << Harness.dumpDiagnostics();
        const auto Result = Harness.compile();
        const bool IsWarning = core::diagnosticDefaultSeverity(Kind) == core::DiagnosticSeverity::Warning;
        EXPECT_EQ(Result.Succeeded, IsWarning) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.hasDiagnostic(Kind)) << Harness.dumpDiagnostics();
    }

    // Public-header-only service bundle for unit tests that exercise individual Sema passes directly.
    struct TestSemaServices final
    {
            explicit TestSemaServices(SemaSession& Session)
                : Session(Session),
                  AttrResolver(Session, [this](const frontend::ast::Expr* Expr, hir::TypeId Expected, ScopeId Scope, core::SourceId Source)
                               {
                                   return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::AttributeArgument);
                               },
                               [this](const frontend::ast::Expr* Expr, ScopeId Scope)
                               {
                                   return Types.resolveTypeExpr(Expr, Scope, {}, TypePositionKind::GeneralTypeExpr);
                               })
            {
                ComptimeEvalHooks Hooks;
                Hooks.DemandFunctionBody = [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span)
                {
                    return Checker.checkAndLowerFunctionBody(FuncDef, InstanceKey, Source, Span);
                };
                Hooks.DemandComptimeConst = [this](hir::DefId ConstDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span) -> std::optional<hir::ConstValId>
                {
                    if (!InstanceKey && !this->Session.findComptimeConstVal(ConstDef, nullptr))
                    {
                        static_cast<void>(Checker.evalComptimeConstDecl(ConstDef, Source, Span));
                    }
                    return this->Session.findComptimeConstVal(ConstDef, InstanceKey);
                };
                Hooks.IsStaticGlobalSource = [this](hir::DefId Def, const hir::MonomorphKey* Instance)
                {
                    return Checker.isStaticGlobalSource(Def, Instance);
                };
                Hooks.QueryProtocol = [this](ProtocolOpKind Op, hir::TypeId Type, ModuleId From, ModuleId TemplateDef, core::SourceId Source, core::SourceRange Span)
                {
                    return Checker.queryProtocol(Op, Type, From, TemplateDef, Source, Span);
                };
                Hooks.EvalQuote = [this](const hir::HirEvalQuoteExpr& Quote, const std::function<ExpansionResult<ComptimeValue>(std::size_t)>& EvalArg, const QuoteSliceReader& ReadSlice, core::SourceId Src, core::SourceRange Spn) -> ExpansionResult<ComptimeValue>
                {
                    QuoteSpliceEngine Engine(this->Session);
                    std::vector<CodeSubstitutionSlot> Slots = Engine.prepareQuoteSlots(Quote.QuoteTemplateId);
                    if (Slots.size() != Quote.OrderedArgs.size())
                    {
                        Slots.resize(Quote.OrderedArgs.size());
                        for (std::size_t I = 0U; I < Quote.OrderedArgs.size(); ++I)
                        {
                            Slots[I].SlotIndex = static_cast<std::uint32_t>(I);
                            Slots[I].IsDynamicIdent = Quote.OrderedArgs[I].IsDynamicIdent;
                        }
                    }
                    for (std::size_t I = 0U; I < Quote.OrderedArgs.size(); ++I)
                    {
                        auto Val = EvalArg(I);
                        if (!Val)
                        {
                            return std::unexpected(std::move(Val.error()));
                        }
                        auto Cap = Engine.captureQuoteArg(Slots[I], *Val, ReadSlice, Src, Spn);
                        if (!Cap)
                        {
                            return std::unexpected(std::move(Cap.error()));
                        }
                    }
                    auto FragId = Engine.evaluateQuoteTemplate(Quote.QuoteTemplateId, Slots, Src, Spn);
                    if (!FragId)
                    {
                        return std::unexpected(std::move(FragId.error()));
                    }
                    return ComptimeValue::makeCodeFragment(Quote.type(), FragId->Index);
                };
                Evaluator.setHooks(std::move(Hooks));
                CustomAttrHelperCallbacks AttrHelpers;
                AttrHelpers.MaterializeRuntimeTag = [this](const ComptimeValue& RecordVal, hir::TypeId RecordType, core::SourceId Src, core::SourceRange Spn) -> std::optional<hir::ConstValId>
                {
                    const ValueMaterializer Materializer(this->Session);
                    if (!Materializer.checkTypeAdmissible(RecordType, MaterializeTargetKind::ReadonlyShared, Src, Spn))
                    {
                        return std::nullopt;
                    }
                    return Materializer.materializeToRuntimeConst(RecordVal, RecordType, MaterializeTargetKind::ReadonlyShared, Src, Spn);
                };
                AttrResolver.setCustomAttrHelpers(std::move(AttrHelpers));
                Expander.setServices(&Services);

                InstantiatorHooks InstHooks;
                InstHooks.ExpandContainer = [this](hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey, ScopeId SubstScope, const TemplateSkeleton& Skeleton)
                {
                    return Expander.expandInstantiatedContainer(ContainerDef, InstanceKey, SubstScope, Skeleton);
                };
                InstHooks.CheckNominalInstance = [this](hir::DefId NominalDef, const hir::MonomorphKey* InstanceKey)
                {
                    NominalChecker Nominals(this->Session, Types);
                    return Nominals.checkNominalInstance(NominalDef, InstanceKey);
                };
                InstHooks.ResolveFuncSignature = [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey)
                {
                    return Types.resolveFuncSignature(FuncDef, InstanceKey);
                };
                InstHooks.LowerFunctionBody = [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span)
                {
                    return Checker.checkAndLowerFunctionBody(FuncDef, InstanceKey, Source, Span);
                };
                Instantiator.setHooks(std::move(InstHooks));
                Checker.setInstantiator(&Instantiator);
            }

            hir::TypeId instantiateGenericTypeFromArgs(hir::DefId TargetDef, std::span<const frontend::ast::GenericArg> Args, ScopeId Scope, core::SourceId Source, core::SourceRange Span, bool IsSfinae)
            {
                const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(TargetDef);
                const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(TargetDef));
                if (!Hdr || !LoadedSkel || !*LoadedSkel)
                {
                    return Session.typeTable().builtinError();
                }
                auto Deduced = Instantiator.deducer().deduceExplicitOnly(**LoadedSkel, Args, Scope, IsSfinae, Source, Span);
                if (!Deduced.succeeded())
                {
                    return Session.typeTable().builtinError();
                }
                const auto* Key = Instantiator.internMonomorphKey(nullptr, TargetDef, Deduced.CanonicalArgs);
                const ModuleId ReqMod = Session.nameResolver().scope(Scope).OwnerModule;
                const auto Inst = Hdr->Kind == SemDeclKind::TypeAlias ? Instantiator.instantiateTypeAlias(TargetDef, *Key, ReqMod, Source, Span, IsSfinae) : Instantiator.instantiateNominalType(TargetDef, *Key, ReqMod, Source, Span, IsSfinae);
                return Inst.has_value() ? *Inst : Session.typeTable().builtinError();
            }

            TestSemaServices(const TestSemaServices&) = delete;
            TestSemaServices& operator=(const TestSemaServices&) = delete;

            SemaSession& Session;
            BuiltinAttrDecoder AttrDecoder{Session};
            LayoutCalculator Layouts{Session};
            FfiValidator Ffi{Session};
            AttributeResolver AttrResolver;
            DeclExpander Expander{Session, AttrResolver, AttrDecoder};
            const SemaServices Services{
                Expander,
                [this](const frontend::ast::Expr* Expr, std::optional<hir::TypeId> Expected, ScopeId Scope, core::SourceId Source, bool* Overflow)
                {
                    return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::General, Overflow);
                },
                [this](hir::DefId TargetDef, std::span<const frontend::ast::GenericArg> Args, ScopeId Scope, core::SourceId Source, core::SourceRange Span, bool IsSfinae)
                {
                    return instantiateGenericTypeFromArgs(TargetDef, Args, Scope, Source, Span, IsSfinae);
                },
                [this](const frontend::ast::Expr* Expr, ScopeId Scope, std::vector<core::Name>& OutNames, std::size_t& OutLen, core::SourceId Source, core::SourceRange Span)
                {
                    const PackLengthMap Known = PackExpander::buildPackLengthMap(this->Session, Scope);
                    return PackExpander(this->Session).collectParticipatingPacks(Expr, Known, OutNames, OutLen, Source, Span);
                },
                [this](const frontend::ast::TypeNode* TypeNode, ScopeId Scope, std::vector<core::Name>& OutNames, std::size_t& OutLen, core::SourceId Source, core::SourceRange Span)
                {
                    const PackLengthMap Known = PackExpander::buildPackLengthMap(this->Session, Scope);
                    return PackExpander(this->Session).collectParticipatingPacks(TypeNode, Known, OutNames, OutLen, Source, Span);
                },
                [this](const frontend::ast::Param& ParamNode, ScopeId Scope, std::vector<core::Name>& OutNames, std::size_t& OutLen, core::SourceId Source, core::SourceRange Span)
                {
                    const PackLengthMap Known = PackExpander::buildPackLengthMap(this->Session, Scope);
                    return PackExpander(this->Session).collectParticipatingPacks(ParamNode, Known, OutNames, OutLen, Source, Span);
                },
                [this](std::size_t Len, std::uint64_t Index, core::SourceId Source, core::SourceRange Span) -> std::optional<std::size_t>
                {
                    return this->Session.diagEmitter().unwrapOrEmitError(PackExpander(this->Session).checkPackIndex(Len, Index, Source, Span));
                },
                [this](hir::TypeId Type, core::SourceId Source, core::SourceRange Span) -> bool
                {
                    return ValueMaterializer(this->Session).checkTypeAdmissible(Type, MaterializeTargetKind::ReadonlyShared, Source, Span);
                },
                [this](CodeFragmentId FragId, frontend::ast::CodeSlotKind Kind, HygieneId SiteHyg, ModuleId Mod, std::uint32_t DollarOrd, core::SourceId Src, core::SourceRange Spn) -> std::expected<SplicedCodeSlot, core::Diagnostic>
                {
                    return QuoteSpliceEngine(this->Session).spliceFragment(FragId, Kind, SiteHyg, Mod, DollarOrd, Src, Spn);
                },
                [this](hir::ConstValId SeqValId, frontend::ast::CodeSlotKind Kind, HygieneId SiteHyg, ModuleId Mod, std::uint32_t DollarOrd, core::SourceId Src, core::SourceRange Spn) -> std::expected<std::vector<SplicedCodeSlot>, core::Diagnostic>
                {
                    return QuoteSpliceEngine(this->Session).spliceSequence(this->Session.constValPool().get(SeqValId), Kind, SiteHyg, Mod, DollarOrd, Src, Spn);
                },
                [this](hir::ConstValId ValId, bool AllowReflect, HygieneId SiteHyg, core::SourceId Src, core::SourceRange Spn) -> std::expected<ResolvedDynamicIdent, core::Diagnostic>
                {
                    return QuoteSpliceEngine(this->Session).resolveDynamicIdentValue(this->Session.constValPool().get(ValId), AllowReflect, SiteHyg, Src, Spn);
                },
            };
            TypeResolver Types{Session, Services, Ffi, Layouts};
            TemplatePhase1Checker Phase1{Session, Types, Services};
            TemplateInstantiator Instantiator{Session, Types, Layouts, Services};
            ComptimeEvaluator Evaluator{Session};
            TypeChecker Checker{Session, Types, Layouts, Ffi, AttrResolver, &Evaluator};
    };
} // namespace ink::sema::test

#endif
