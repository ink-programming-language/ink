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
                // A recovered tree must never certify a source-level semantic test.
                INK_RETURN_IF(!Tokenized.succeeded() || !Preprocessed.succeeded() || !Unit.Succeeded || !Unit.Root, std::nullopt);
                const frontend::ast::TranslationUnit* Root = Unit.Root;
                ParsedUnits.push_back(std::move(Unit));

                const auto ModId = Session->registerSourceModule(std::move(PackageName), std::move(CanonicalPath), std::move(VirtualFile), IsDirectory, *Added, Root);
                INK_RETURN_IF(!ModId.has_value(), std::nullopt);
                PackageModules.push_back(*ModId);
                return *ModId;
            }

            SemaCompileOutput compile()
            {
                auto Output = Driver->compilePackage(PackageModules);
                if (!PackageModules.empty())
                {
                    ink::test::detail::recordLayer("source");
                }
                return Output;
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

    inline std::optional<std::int64_t> evalIntFunction(SemaTestHarness& Harness, ModuleId Mod, std::string_view FuncName)
    {
        const auto Def = Harness.findDecl(Mod, FuncName);
        if (!Def)
        {
            ADD_FAILURE() << FuncName << " declaration was not found";
            return std::nullopt;
        }
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        if (!Body)
        {
            ADD_FAILURE() << FuncName << " body was not lowered";
            return std::nullopt;
        }
        auto Services = Harness.Driver->passes();
        const auto Res = Services.Evaluator.invokeFunction(Body, {}, Body->Source, Body->Span);
        if (!Res.has_value())
        {
            ADD_FAILURE() << FuncName << " evaluation failed";
            return std::nullopt;
        }
        const auto* Val = std::get_if<ComptimeValue>(&*Res);
        if (Val == nullptr || (Val->Kind != ComptimeValueKind::SignedInt && Val->Kind != ComptimeValueKind::UnsignedInt))
        {
            ADD_FAILURE() << FuncName << " expected an integer value";
            return std::nullopt;
        }
        return Val->intValue().tryGetInt64();
    }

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

} // namespace ink::sema::test

#endif
