#include "../../diagnostic_coverage.h"
#include "../../expected_assertions.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <spdlog/spdlog.h>
#include <cstdlib>
#include <memory>
#include <set>
#include <type_traits>
#include <utility>

namespace ink::core::test
{
    namespace
    {
        class SuppressingConsumer final : public DiagnosticConsumer
        {
            public:
                void consume(const Diagnostic&) override
                {
                    std::_Exit(0);
                }
        };

        bool hasUnexpandedPlaceholder(std::string_view Message) noexcept
        {
            for (std::size_t Pos = 0; Pos < Message.size(); ++Pos)
            {
                if (Message[Pos] != '{' || Pos + 2 >= Message.size())
                {
                    continue;
                }
                const char First = Message[Pos + 1];
                if (!((First >= 'A' && First <= 'Z') || (First >= 'a' && First <= 'z') || First == '_'))
                {
                    continue;
                }
                std::size_t End = Pos + 2;
                while (End < Message.size() && ((Message[End] >= 'A' && Message[End] <= 'Z') || (Message[End] >= 'a' && Message[End] <= 'z') || (Message[End] >= '0' && Message[End] <= '9') || Message[End] == '_'))
                {
                    ++End;
                }
                INK_RETURN_IF(End < Message.size() && Message[End] == '}', true);
            }
            return false;
        }
    } // namespace

    using SemaIceArguments = DiagnosticArgumentSchema<DiagnosticArgumentSpecification<DiagnosticArgumentName::Context, DiagnosticArgumentType::String>, DiagnosticArgumentSpecification<DiagnosticArgumentName::Description, DiagnosticArgumentType::String>>;
    static_assert(static_cast<std::uint8_t>(DiagnosticDomain::Semantic) == 0x03U);
    static_assert(static_cast<std::uint8_t>(DiagnosticDomain::Preprocessor) == 0x05U);
    static_assert(std::is_same_v<DiagnosticTraits<DiagnosticKind::SemaIcePhaseInvariantViolation>::Arguments, SemaIceArguments>);
    static_assert(DiagnosticTraits<DiagnosticKind::SemaIcePhaseInvariantViolation>::Classification == DiagnosticClass::InternalCompilerError);
    static_assert(!detail::IsDiagnosticInteger<bool>);
    static_assert(!detail::IsDiagnosticInteger<char>);
    static_assert(!detail::IsDiagnosticInteger<char8_t>);
    static_assert(!detail::IsDiagnosticInteger<char16_t>);
    static_assert(!detail::IsDiagnosticInteger<char32_t>);
    static_assert(!detail::IsDiagnosticInteger<wchar_t>);
    static_assert(detail::IsDiagnosticInteger<std::int32_t>);
    static_assert(detail::IsDiagnosticInteger<std::uint64_t>);

    // panic flushes its message and call-site location before terminating, even when normal logging is disabled.
    TEST(DiagnosticDeathTest, PanicWritesBeforeTerminating)
    {
        const auto Fail = []()
        {
            spdlog::set_level(spdlog::level::off);
            INK_PANIC("fatal {message}");
        };
        EXPECT_DEATH(Fail(), "fatal \\{message\\}");
        EXPECT_DEATH(INK_PANIC("fatal"), "panic at .*diagnostic_test.cpp:");
    }

    // An ICE is printed and aborts even without a diagnostic consumer.
    TEST(DiagnosticDeathTest, PrintsParameterizedICEWithoutConsumers)
    {
        DiagnosticEngine Engine;
        EXPECT_DEATH(Engine.report<DiagnosticKind::ConfigNotFound>({}, 300U), "internal compiler error\\[INK-C0001\\]: configuration key 300 is not registered");
    }

    // Explicit fatal reporting preserves parameter formatting without requiring a source or consumer.
    TEST(DiagnosticDeathTest, ExplicitICEEntryPrintsParameterizedDiagnostic)
    {
        DiagnosticEngine Engine;
        EXPECT_DEATH(Engine.reportICE<DiagnosticKind::ConfigNotFound>({}, 300U), "internal compiler error\\[INK-C0001\\]: configuration key 300 is not registered");
    }

    // Semantic invariant ICE reports its stable code and both context fields before terminating in every build mode.
    TEST(DiagnosticDeathTest, ExplicitICEEntryPrintsSemanticInvariantContextAndDescription)
    {
        DiagnosticEngine Engine;
        EXPECT_DEATH(Engine.reportICE<DiagnosticKind::SemaIcePhaseInvariantViolation>({}, "phase 3 layout", "field offset overflow"), "internal compiler error\\[INK-S9901\\]: semantic phase invariant violated in phase 3 layout: field offset overflow");
    }

    // Explicit fatal reporting retains the selected source and excerpt and bypasses a suppressing consumer.
    TEST(DiagnosticDeathTest, ExplicitICEEntryPreservesSourceAndBypassesConsumers)
    {
        SourceManager Sources;
        ASSERT_TRUE(Sources.tryAddSource("unrelated.ink", "unrelated source").has_value());
        INK_ASSERT_OK_AND_ASSIGN(const SourceId Source, Sources.tryAddSource("fatal.ink", "ok\n!"));
        DiagnosticEngine Engine(Sources);
        SuppressingConsumer Consumer;
        Engine.addConsumer(Consumer);
        EXPECT_DEATH(Engine.reportICE<DiagnosticKind::ConfigNotFound>(Source, SourceRange::fromByteOffsets(3, 4), 300U), ::testing::AllOf(::testing::HasSubstr("fatal.ink:2:1: internal compiler error[INK-C0001]: configuration key 300 is not registered"), ::testing::HasSubstr("[bytes 3, 4)"), ::testing::HasSubstr("2 | !"), ::testing::HasSubstr("^"), ::testing::Not(::testing::HasSubstr("\n\npanic at "))));
    }

    // A consumer cannot intercept or suppress an ICE before the engine prints and panics.
    TEST(DiagnosticDeathTest, PanicsBeforeDispatchingToConsumers)
    {
        DiagnosticEngine Engine;
        SuppressingConsumer Consumer;
        Engine.addConsumer(Consumer);
        EXPECT_DEATH(Engine.report<DiagnosticKind::SourceTooLarge>({}), "internal compiler error\\[INK-T0022\\]");
    }

    // The effective classification controls termination, including an explicitly promoted user diagnostic.
    TEST(DiagnosticDeathTest, HonorsExplicitICEClassificationAndFormattingFallback)
    {
        DiagnosticEngine Engine;
        auto Promoted = makeDiagnosticBuilder<DiagnosticKind::PreprocessorInvalidCondition>({}, "unexpected token").promoteToICE().build();
        EXPECT_DEATH(Engine.report(Promoted), "internal compiler error\\[INK-PP0004\\]: invalid preprocessor condition: unexpected token");
        auto Malformed = makeDiagnostic<DiagnosticKind::ConfigNotFound>({}, 300U);
        Malformed.Arguments.clear();
        EXPECT_DEATH(Engine.report(Malformed), "internal compiler error\\[INK-C0001\\]: configuration key is not registered");
    }

    // Neither clearing the promotion bit nor overriding severity can demote a registered ICE.
    TEST(DiagnosticDeathTest, RegisteredICEAlwaysRemainsFatal)
    {
        DiagnosticEngine Engine;
        auto Entry = makeDiagnosticBuilder<DiagnosticKind::SourceTooLarge>({}).severityOverride(DiagnosticSeverity::Warning).build();
        EXPECT_FALSE(Entry.SeverityOverride.has_value());
        Entry.PromotedToICE = false;
        Entry.SeverityOverride = DiagnosticSeverity::Note;
        EXPECT_EQ(Entry.classification(), DiagnosticClass::InternalCompilerError);
        EXPECT_EQ(Entry.effectiveSeverity(), DiagnosticSeverity::Error);
        EXPECT_DEATH(Engine.report(Entry), "internal compiler error\\[INK-T0022\\]");
    }

    // The two definition files stay disjoint, retain unique stable identities and enforce their declared classifications.
    TEST(DiagnosticTest, DefinitionTablesHaveDistinctClassesAndIdentities)
    {
        constexpr DiagnosticKind UserKinds[] = {
#define INK_DIAGNOSTIC(Name, Number, Domain, Code, Class, DefaultSeverity, ExitClass, DefaultMessage, FormatPattern, Schema) DiagnosticKind::Name,
#include "ink/core/diagnostic/diagnostic_user.def"
#undef INK_DIAGNOSTIC
        };
        constexpr DiagnosticKind ICEKinds[] = {
#define INK_DIAGNOSTIC(Name, Number, Domain, Code, Class, DefaultSeverity, ExitClass, DefaultMessage, FormatPattern, Schema) DiagnosticKind::Name,
#include "ink/core/diagnostic/diagnostic_ice.def"
#undef INK_DIAGNOSTIC
        };
        std::set<std::uint32_t> Numbers;
        std::set<std::string> Codes;
        const auto Check = [&](const auto& Kinds, DiagnosticClass Class)
        {
            for (DiagnosticKind Kind : Kinds)
            {
                SCOPED_TRACE(diagnosticKindName(Kind));
                EXPECT_EQ(diagnosticClass(Kind), Class);
                if (Class == DiagnosticClass::InternalCompilerError)
                {
                    EXPECT_EQ(diagnosticDefaultSeverity(Kind), DiagnosticSeverity::Error);
                }
                else
                {
                    EXPECT_NE(diagnosticDefaultSeverity(Kind), DiagnosticSeverity::Unknown);
                }
                EXPECT_TRUE(Numbers.insert(diagnosticNumber(Kind)).second);
                EXPECT_TRUE(Codes.insert(diagnosticCode(Kind)).second);
                EXPECT_EQ(findDiagnosticKindByCode(diagnosticCode(Kind)), Kind);
                EXPECT_NE(diagnosticNumber(Kind), 0U);
                EXPECT_NE(diagnosticNumber(Kind) >> 24, 0x04U);
                EXPECT_EQ(diagnosticNumber(Kind) >> 24, static_cast<std::uint32_t>(diagnosticDomain(Kind)));
                EXPECT_FALSE(std::string_view(diagnosticDefaultMessage(Kind)).empty());
            }
        };
        Check(UserKinds, DiagnosticClass::User);
        Check(ICEKinds, DiagnosticClass::InternalCompilerError);
        EXPECT_EQ(diagnosticClass(DiagnosticKind::Unknown), DiagnosticClass::Unknown);
        EXPECT_STREQ(diagnosticCode(DiagnosticKind::Unknown), "INK-0000");
    }

    // Unregistered numbers fall back to Unknown, whose own code is excluded from reverse lookup.
    TEST(DiagnosticTest, UnknownNumbersAndCodesKeepTheirFallbacks)
    {
        EXPECT_EQ(diagnosticMetadata(static_cast<DiagnosticKind>(0x04000001U)).Kind, DiagnosticKind::Unknown);
        EXPECT_EQ(diagnosticMetadata(static_cast<DiagnosticKind>(0xFFFFFFFFU)).Kind, DiagnosticKind::Unknown);
        EXPECT_STREQ(diagnosticArgumentName(static_cast<DiagnosticArgumentName>(0xFFU)), "Unknown");
        EXPECT_FALSE(findDiagnosticKindByCode(""));
        EXPECT_FALSE(findDiagnosticKindByCode("INK-0000"));
        EXPECT_FALSE(findDiagnosticKindByCode("INK-T0001-extra"));
    }

    // Reclassifying resource limits must preserve existing diagnostic numbers and displayed codes.
    TEST(DiagnosticTest, ResourceLimitsAreICEWithoutRenumbering)
    {
        EXPECT_EQ(diagnosticClass(DiagnosticKind::SourceTooLarge), DiagnosticClass::InternalCompilerError);
        EXPECT_EQ(diagnosticNumber(DiagnosticKind::SourceTooLarge), 0x01000016U);
        EXPECT_STREQ(diagnosticCode(DiagnosticKind::SourceTooLarge), "INK-T0022");
        EXPECT_EQ(diagnosticClass(DiagnosticKind::InvalidUtf8), DiagnosticClass::User);
        EXPECT_EQ(diagnosticClass(DiagnosticKind::ParserInvalidSyntax), DiagnosticClass::User);
    }

    // Parser syntax diagnostics retain their stable domain, context, description, and source position.
    TEST(DiagnosticTest, RegistersParserSyntaxMetadataAndFormatsDescription)
    {
        const auto Entry = makeDiagnostic<DiagnosticKind::ParserInvalidSyntax>(SourceRange::fromByteOffsets(12, 12), "statement", "unknown construct");
        EXPECT_EQ(Entry.number(), 0x02000003U);
        EXPECT_STREQ(Entry.code(), "INK-P0003");
        EXPECT_EQ(diagnosticDomain(Entry.Kind), DiagnosticDomain::Parser);
        EXPECT_EQ(Entry.classification(), DiagnosticClass::User);
        EXPECT_EQ(diagnosticDefaultSeverity(Entry.Kind), DiagnosticSeverity::Error);
        EXPECT_EQ(Entry.Span, SourceRange::fromByteOffsets(12, 12));
        EXPECT_EQ(formatDiagnosticMessage(Entry).Message, "invalid syntax in statement: unknown construct");
    }

    // InkMeta container corruption diagnostics use a stable user-recoverable InkMeta domain code and format both path and description.
    TEST(DiagnosticTest, RegistersInkMetaCorruptedMetadataAndFormatsPath)
    {
        constexpr DiagnosticKind Kind = DiagnosticKind::InkMetaContainerCorrupted;
        const auto Entry = makeDiagnostic<Kind>({}, "std.core.inkmeta", "section header truncated at offset 64");
        EXPECT_EQ(Entry.number(), 0x06000001U);
        EXPECT_STREQ(Entry.code(), "INK-M0001");
        EXPECT_EQ(diagnosticDomain(Entry.Kind), DiagnosticDomain::InkMeta);
        EXPECT_EQ(Entry.classification(), DiagnosticClass::User);
        EXPECT_EQ(diagnosticDefaultSeverity(Entry.Kind), DiagnosticSeverity::Error);
        EXPECT_FALSE(Entry.Span.isValid());
        EXPECT_EQ(formatDiagnosticMessage(Entry).Message, "corrupted or unsupported '.inkmeta' container 'std.core.inkmeta': section header truncated at offset 64");
    }

    // Semantic phase invariant violation has a stable Semantic ICE identity and owns both string arguments in schema order.
    TEST(DiagnosticTest, RegistersSemanticInvariantMetadataAndCopiesTypedArguments)
    {
        constexpr DiagnosticKind Kind = DiagnosticKind::SemaIcePhaseInvariantViolation;
        EXPECT_EQ(diagnosticNumber(Kind), 0x030026ADU);
        EXPECT_STREQ(diagnosticCode(Kind), "INK-S9901");
        EXPECT_STREQ(diagnosticKindName(Kind), "SemaIcePhaseInvariantViolation");
        EXPECT_EQ(diagnosticDomain(Kind), DiagnosticDomain::Semantic);
        EXPECT_EQ(diagnosticClass(Kind), DiagnosticClass::InternalCompilerError);
        EXPECT_EQ(diagnosticDefaultSeverity(Kind), DiagnosticSeverity::Error);
        EXPECT_STREQ(diagnosticDefaultMessage(Kind), "semantic phase invariant violated");
        EXPECT_STREQ(diagnosticFormatPattern(Kind), "semantic phase invariant violated in {Context}: {Description}");
        std::string Context = "phase 3 layout";
        std::string Description = "field offset overflow";
        const Diagnostic Entry = makeDiagnostic<Kind>({}, Context, Description);
        Context.clear();
        Description.clear();
        EXPECT_EQ(Entry.number(), 0x030026ADU);
        EXPECT_STREQ(Entry.code(), "INK-S9901");
        EXPECT_EQ(Entry.classification(), DiagnosticClass::InternalCompilerError);
        ASSERT_EQ(Entry.Arguments.size(), 2U);
        EXPECT_EQ(Entry.Arguments[0].Name, DiagnosticArgumentName::Context);
        EXPECT_EQ(std::get<std::string>(Entry.Arguments[0].Value), "phase 3 layout");
        EXPECT_EQ(Entry.Arguments[1].Name, DiagnosticArgumentName::Description);
        EXPECT_EQ(std::get<std::string>(Entry.Arguments[1].Value), "field offset overflow");
        const FormattedDiagnostic Formatted = formatDiagnosticMessage(Entry);
        EXPECT_EQ(Formatted.Severity, DiagnosticSeverity::Error);
        EXPECT_EQ(Formatted.Message, "semantic phase invariant violated in phase 3 layout: field offset overflow");
    }

    // User errors return to their caller, while ICE values can be inspected and formatted before reporting.
    TEST(DiagnosticTest, EngineDeliversUserErrorsAndParameterizedICE)
    {
        DiagnosticEngine Engine;
        CollectingDiagnosticConsumer Consumer;
        Engine.addConsumer(Consumer);
        Engine.report<DiagnosticKind::PreprocessorInvalidCondition>(SourceRange::fromByteOffsets(2, 2), "unexpected token");
        Engine.removeConsumer(Consumer);
        ASSERT_EQ(Consumer.diagnostics().size(), 1U);
        const auto& User = Consumer.diagnostics()[0];
        EXPECT_EQ(User.classification(), DiagnosticClass::User);
        EXPECT_EQ(formatDiagnosticMessage(User).Message, "invalid preprocessor condition: unexpected token");
        const auto MissingConfig = makeDiagnostic<DiagnosticKind::ConfigNotFound>({}, 300U);
        EXPECT_EQ(MissingConfig.classification(), DiagnosticClass::InternalCompilerError);
        EXPECT_TRUE(MissingConfig.Span.isInvalid());
        EXPECT_EQ(formatDiagnosticMessage(MissingConfig).Severity, DiagnosticSeverity::Error);
        EXPECT_EQ(formatDiagnosticMessage(MissingConfig).Message, "configuration key 300 is not registered");
        ASSERT_EQ(MissingConfig.Arguments.size(), 1U);
        EXPECT_EQ(MissingConfig.Arguments[0].Name, DiagnosticArgumentName::ActualValue);
        EXPECT_EQ(std::get<std::uint64_t>(MissingConfig.Arguments[0].Value), 300U);
    }

    // Source-aware reporting preserves each source and span for both argument-free and parameterized diagnostics.
    TEST(DiagnosticTest, EngineReportsSourceIdentityAndSpan)
    {
        DiagnosticEngine Engine;
        CollectingDiagnosticConsumer Consumer;
        Engine.addConsumer(Consumer);
        const SourceId FirstSource(17);
        const SourceId SecondSource(23);
        const SourceRange FirstSpan = SourceRange::fromByteOffsets(2, 8);
        const SourceRange SecondSpan = SourceRange::fromByteOffsets(11, 11);
        std::string Description = "unexpected token";
        Engine.report<DiagnosticKind::InvalidUtf8>(FirstSource, FirstSpan);
        Engine.report<DiagnosticKind::PreprocessorInvalidCondition>(SecondSource, SecondSpan, Description);
        Description = "other";
        ASSERT_EQ(Consumer.diagnostics().size(), 2U);
        const auto& First = Consumer.diagnostics()[0];
        EXPECT_EQ(First.Kind, DiagnosticKind::InvalidUtf8);
        EXPECT_EQ(First.Source, FirstSource);
        EXPECT_EQ(First.Span, FirstSpan);
        EXPECT_TRUE(First.Arguments.empty());
        const auto& Second = Consumer.diagnostics()[1];
        EXPECT_EQ(Second.Kind, DiagnosticKind::PreprocessorInvalidCondition);
        EXPECT_EQ(Second.Source, SecondSource);
        EXPECT_EQ(Second.Span, SecondSpan);
        EXPECT_EQ(formatDiagnosticMessage(Second).Message, "invalid preprocessor condition: unexpected token");
    }

    // Replaying an entry from a full consumer must preserve its arguments for later callbacks after reallocation.
    TEST(DiagnosticTest, ReplaysFromCollectingConsumerAcrossReallocation)
    {
        CollectingDiagnosticConsumer First;
        CollectingDiagnosticConsumer Last;
        DiagnosticEngine Engine;
        Engine.addConsumer(First);
        const auto Expected = makeDiagnostic<DiagnosticKind::ParserInvalidSyntax>(SourceRange::fromByteOffsets(1, 4), "statement", "a diagnostic message longer than the inline string buffer");
        do
        {
            Engine.report(Expected);
        } while (First.diagnostics().size() < First.diagnostics().capacity());
        const auto PreviousCapacity = First.diagnostics().capacity();
        Engine.addConsumer(Last);
        Engine.report(First.diagnostics().front());
        EXPECT_GT(First.diagnostics().capacity(), PreviousCapacity);
        ASSERT_EQ(Last.diagnostics().size(), 1U);
        EXPECT_EQ(Last.diagnostics().front(), Expected);
    }

    // Nested delivery skips a removed consumer even when its storage has already been released.
    TEST(DiagnosticTest, ReentrantDeliveryObservesRemovalsAndDefersNewConsumers)
    {
        class ReentrantConsumer final : public DiagnosticConsumer
        {
            public:
                explicit ReentrantConsumer(DiagnosticEngine& Engine)
                    : Engine(Engine)
                {
                }

                void consume(const Diagnostic&) override
                {
                    ++Calls;
                    Engine.removeConsumer(*this);
                    Engine.removeConsumer(*Removed);
                    Removed.reset();
                    Engine.addConsumer(Added);
                    Engine.addConsumer(Added);
                    Engine.report<DiagnosticKind::InvalidUtf8>({});
                }

                DiagnosticEngine& Engine;
                std::unique_ptr<CollectingDiagnosticConsumer> Removed = std::make_unique<CollectingDiagnosticConsumer>();
                CollectingDiagnosticConsumer Added;
                std::size_t Calls = 0;
        };
        DiagnosticEngine Engine;
        ReentrantConsumer First(Engine);
        CollectingDiagnosticConsumer Last;
        Engine.addConsumer(First);
        Engine.addConsumer(*First.Removed);
        Engine.addConsumer(Last);
        Engine.report<DiagnosticKind::InvalidCharacter>({});
        ASSERT_EQ(Last.diagnostics().size(), 2U);
        EXPECT_EQ(Last.diagnostics()[0].Kind, DiagnosticKind::InvalidUtf8);
        EXPECT_EQ(Last.diagnostics()[1].Kind, DiagnosticKind::InvalidCharacter);
        ASSERT_EQ(First.Added.diagnostics().size(), 1U);
        EXPECT_EQ(First.Added.diagnostics()[0].Kind, DiagnosticKind::InvalidUtf8);
        Engine.report<DiagnosticKind::UnexpectedBom>({});
        EXPECT_EQ(First.Calls, 1U);
        ASSERT_EQ(First.Added.diagnostics().size(), 2U);
        EXPECT_EQ(First.Added.diagnostics().back().Kind, DiagnosticKind::UnexpectedBom);
    }

    // Every registered user and ICE diagnostic formats cleanly against its argument schema without falling back or crashing.
    TEST(DiagnosticTest, AllRegisteredDiagnosticsFormatWithRegisteredSchemas)
    {
        const auto MakeArg = [](DiagnosticArgumentName Name, DiagnosticArgumentType Type, std::vector<std::string>& Expected) -> DiagnosticArgument
        {
            const auto UniqueNumber = 71000U + static_cast<unsigned>(Name);
            switch (Type)
            {
            case DiagnosticArgumentType::Boolean:
                Expected.emplace_back("true");
                return {Name, true};
            case DiagnosticArgumentType::SignedInteger:
                Expected.push_back("-" + std::to_string(UniqueNumber));
                return {Name, -static_cast<std::int64_t>(UniqueNumber)};
            case DiagnosticArgumentType::UnsignedInteger:
                Expected.push_back(std::to_string(UniqueNumber));
                return {Name, std::uint64_t{UniqueNumber}};
            case DiagnosticArgumentType::Character:
                Expected.emplace_back("U+0061");
                return {Name, U'a'};
            case DiagnosticArgumentType::String:
                Expected.push_back(std::string("<") + diagnosticArgumentName(Name) + ">");
                return {Name, Expected.back()};
            }
            return {Name, std::string("sample")};
        };

        const auto VerifySchema = [&]<typename... Specs>(DiagnosticKind Kind, DiagnosticArgumentSchema<Specs...>)
        {
            Diagnostic Entry;
            Entry.Kind = Kind;
            std::vector<std::string> Expected;
            Entry.Arguments = {MakeArg(Specs::Name, Specs::Type, Expected)...};
            const FormattedDiagnostic Formatted = formatDiagnosticMessage(Entry);
            EXPECT_FALSE(Formatted.Message.empty()) << diagnosticCode(Kind);
            for (const std::string& Value : Expected)
            {
                EXPECT_NE(Formatted.Message.find(Value), std::string::npos) << diagnosticCode(Kind) << ": missing " << Value << " in " << Formatted.Message;
            }
            EXPECT_FALSE(hasUnexpandedPlaceholder(Formatted.Message)) << diagnosticCode(Kind) << ": " << Formatted.Message;
        };

        const auto VerifyEntry = [&]<DiagnosticKind Kind>()
        {
            VerifySchema(Kind, typename DiagnosticTraits<Kind>::Arguments{});
        };

#define INK_DIAGNOSTIC(Name, Number, Domain, Code, Class, DefaultSeverity, ExitClass, DefaultMessage, FormatPattern, Schema) VerifyEntry.template operator()<DiagnosticKind::Name>();
#include "ink/core/diagnostic/diagnostic_user.def"
#include "ink/core/diagnostic/diagnostic_ice.def"
#undef INK_DIAGNOSTIC
    }

    // Named arguments may arrive in any order. Missing, extra, duplicated, unrecognized or mistyped fields use the registered fallback.
    TEST(DiagnosticTest, ValidatesArgumentNamesAndTypesBeforeFormatting)
    {
        const auto Valid = makeDiagnostic<DiagnosticKind::ParserInvalidSyntax>({}, "expression", "expected {value}");
        ASSERT_EQ(Valid.Arguments.size(), 2U);
        auto Reordered = Valid;
        std::swap(Reordered.Arguments[0], Reordered.Arguments[1]);
        EXPECT_EQ(formatDiagnosticMessage(Reordered).Message, "invalid syntax in expression: expected {value}");

        auto Duplicate = Valid;
        Duplicate.Arguments[1].Name = DiagnosticArgumentName::Context;
        auto Unknown = Valid;
        Unknown.Arguments[1].Name = DiagnosticArgumentName::Unknown;
        auto WrongType = Valid;
        WrongType.Arguments[1].Value = std::uint64_t{42};
        auto Missing = Valid;
        Missing.Arguments.pop_back();
        auto Extra = Valid;
        Extra.Arguments.push_back({DiagnosticArgumentName::SymbolName, std::string("x")});
        for (const auto* Malformed : {&Duplicate, &Unknown, &WrongType, &Missing, &Extra})
        {
            SCOPED_TRACE(::testing::PrintToString(Malformed->Arguments));
            const auto Formatted = formatDiagnosticMessage(*Malformed);
            EXPECT_EQ(Formatted.Message, "invalid syntax");
            EXPECT_EQ(Formatted.Severity, DiagnosticSeverity::Error);
        }
    }

    // Severity overrides take precedence over default severities in equality, error counting, and formatted output.
    TEST(DiagnosticTest, EffectiveSeverityControlsEqualityCountingAndFormatting)
    {
        const Diagnostic DefaultWarning = makeDiagnostic<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(0, 1), "x");
        EXPECT_EQ(DefaultWarning.effectiveSeverity(), DiagnosticSeverity::Warning);

        const Diagnostic PromotedError = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(0, 1), "x").severityOverride(DiagnosticSeverity::Error).build();
        EXPECT_EQ(PromotedError.effectiveSeverity(), DiagnosticSeverity::Error);
        EXPECT_EQ(PromotedError.SeverityOverride, DiagnosticSeverity::Error);
        EXPECT_NE(DefaultWarning, PromotedError);

        const Diagnostic ExplicitSameAsDefault = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(0, 1), "x").severityOverride(DiagnosticSeverity::Warning).build();
        EXPECT_FALSE(ExplicitSameAsDefault.SeverityOverride.has_value());
        EXPECT_EQ(DefaultWarning, ExplicitSameAsDefault);

        const Diagnostic RejectedUnknownOverride = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(0, 1), "x").severityOverride(DiagnosticSeverity::Unknown).build();
        EXPECT_FALSE(RejectedUnknownOverride.SeverityOverride.has_value());
        EXPECT_EQ(RejectedUnknownOverride.effectiveSeverity(), DiagnosticSeverity::Warning);

        DiagnosticEngine Engine;
        CollectingDiagnosticConsumer Consumer;
        Engine.addConsumer(Consumer);
        Engine.report(DefaultWarning);
        EXPECT_EQ(Consumer.warningCount(), 1U);
        EXPECT_EQ(Consumer.errorCount(), 0U);
        EXPECT_FALSE(Consumer.hasErrors());

        Engine.report(PromotedError);
        EXPECT_EQ(Consumer.warningCount(), 1U);
        EXPECT_EQ(Consumer.errorCount(), 1U);
        EXPECT_TRUE(Consumer.hasErrors());

        EXPECT_EQ(formatDiagnosticMessage(DefaultWarning).Severity, DiagnosticSeverity::Warning);
        EXPECT_EQ(formatDiagnosticMessage(PromotedError).Severity, DiagnosticSeverity::Error);
    }

    // A nested subscription preserves the outer registration, and leaving the last scope detaches the consumer.
    TEST(DiagnosticEngineTest, ScopedConsumerLifetime)
    {
        DiagnosticEngine Engine;
        CollectingDiagnosticConsumer Consumer;
        {
            ScopedDiagnosticConsumer Outer(Engine, Consumer);
            {
                ScopedDiagnosticConsumer Inner(Engine, Consumer);
                Engine.report<DiagnosticKind::MissingBaseDigits>({});
            }
            Engine.report<DiagnosticKind::MissingBaseDigits>({});
        }
        Engine.report<DiagnosticKind::MissingBaseDigits>({});
        EXPECT_EQ(Consumer.errorCount(), 2U);
    }
} // namespace ink::core::test
