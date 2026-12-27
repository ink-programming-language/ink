#include "sema_test_helpers.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/sema/comptime/comptime_value.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>

namespace ink::sema::test
{
    namespace
    {
        std::string readRealStdBuiltinSource()
        {
            const std::filesystem::path BuiltinPath = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
            std::ifstream In(BuiltinPath, std::ios::binary);
            INK_PANIC_IF(!In.is_open(), "failed to open real src/std/builtin.ink");
            std::ostringstream Buffer;
            Buffer << In.rdbuf();
            return Buffer.str();
        }

        struct RealBuiltinSemaHarness final : SemaTestHarness
        {
                explicit RealBuiltinSemaHarness(SemaSessionOptions Opts = {})
                    : SemaTestHarness(makeTestTarget(), withNoCore(std::move(Opts)))
                {
                    const auto BuiltinMod = addSourceModule("std.builtin", readRealStdBuiltinSource(), "std.builtin");
                    INK_CHECK(BuiltinMod.has_value());
                }

                static SemaSessionOptions withNoCore(SemaSessionOptions Opts)
                {
                    Opts.Mode = BootstrapMode::BuildingBuiltin;
                    return Opts;
                }
        };

        std::optional<std::int64_t> readComptimeI32(const SemaTestHarness& Harness, ModuleId Mod, std::string_view Name)
        {
            const auto Def = Harness.findDecl(Mod, Name);
            if (!Def)
            {
                return std::nullopt;
            }
            const auto Val = Harness.Session->findComptimeConstVal(*Def, nullptr);
            if (!Val)
            {
                return std::nullopt;
            }
            const auto& CV = Harness.Session->constValPool().get(*Val);
            if (CV.Kind != ComptimeValueKind::SignedInt)
            {
                return std::nullopt;
            }
            return CV.intValue().tryGetInt64();
        }
    } // namespace

    // Verify Stage 5.1 speculative recheck with wildcard splices: a splice generating only byteAt and an unrelated splice blocked by wildcard masks both resolve and commit once, with contiguous 0-based ExpandedOrder invariant under source-order swap.
    TEST(Stage5ExpansionRecheckTest, OnlyGeneratesByteAtAndUnrelatedWildcardSplicesWithOrderSwap)
    {
        const std::string SharedHelpers = R"ink(
comptime func baseValue() -> i32 { return 7; }
comptime func makeByteAt() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public func byteAt(i: i32) -> i32 { return i; }
    };
}
comptime func makeOther() -> Code[CodeKind.Decl] {
    comptime const x: i32 = baseValue();
    return quote[CodeKind.Decl] {
        public comptime const OTHER_VAL: i32 = 11;
    };
}
)ink";

        const std::string OrderAB = SharedHelpers + "\n$(makeByteAt());\n$(makeOther());\npublic comptime const CHECK_VAL: i32 = OTHER_VAL + baseValue();\n";
        const std::string OrderBA = SharedHelpers + "\n$(makeOther());\n$(makeByteAt());\npublic comptime const CHECK_VAL: i32 = OTHER_VAL + baseValue();\n";

        for (const std::string& Src : {OrderAB, OrderBA})
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Src);
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.findDecl(*Mod, "byteAt").has_value());
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "OTHER_VAL"), 11);
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "CHECK_VAL"), 18);

            const auto* SrcMod = Harness.Session->getSourceModule(*Mod);
            ASSERT_NE(SrcMod, nullptr);
            const auto* Cont = Harness.Session->findExpandedContainer(SrcMod->moduleDef(), nullptr);
            ASSERT_NE(Cont, nullptr);
            ASSERT_EQ(Cont->OrderedDecls.size(), Cont->DeclarationPositions.size());
            for (std::uint32_t I = 0U; I < Cont->OrderedDecls.size(); ++I)
            {
                const auto* Hdr = Harness.Session->findLoadedDeclHeader(Cont->OrderedDecls[I]);
                ASSERT_NE(Hdr, nullptr);
                EXPECT_EQ(Hdr->ExpandedOrder, I);
            }
        }
    }

    // Verify Stage 5.1 overload recheck and rollback: a splice generating a better same-name overload invalidates the speculative choice of an earlier item and forces recomputation, yielding identical results under both source orders.
    TEST(Stage5ExpansionRecheckTest, BetterSameNameOverloadTriggersRecheckAndOrderInvariance)
    {
        const std::string Preamble = R"ink(
template[T]
public comptime func pick(x: T) -> i32 { return 10; }
comptime func makeBetterPick() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime func pick(x: i32) -> i32 { return 20; }
    };
}
comptime func usePick() -> Code[CodeKind.Decl] {
    const v: i32 = 1;
    if (pick(v) == 20) {
        return quote[CodeKind.Decl] {
            public comptime const CHOSEN: i32 = 20;
        };
    }
    return quote[CodeKind.Decl] {
        public comptime const CHOSEN: i32 = 10;
    };
}
)ink";

        const std::string OrderUseFirst = Preamble + "\n$(usePick());\n$(makeBetterPick());\n";
        const std::string OrderGenFirst = Preamble + "\n$(makeBetterPick());\n$(usePick());\n";

        for (const std::string& Src : {OrderUseFirst, OrderGenFirst})
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Src);
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "CHOSEN"), 20);
        }
    }

    // Verify Stage 5.1 cross-item dependency: an expansion item calling a function generated by another expansion item waits and succeeds regardless of source order.
    TEST(Stage5ExpansionRecheckTest, CallsFunctionGeneratedByAnotherItemAndOrderSwap)
    {
        const std::string Preamble = R"ink(
comptime func makeProvider() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime func producedValue() -> i32 { return 42; }
    };
}
)ink";
        const std::string Consumer = "comptime if (producedValue() == 42) ${\n    public comptime const RESULT: i32 = 42;\n}\n";
        const std::string Producer = "$(makeProvider());\n";

        for (const std::string& Src : {Preamble + Consumer + Producer, Preamble + Producer + Consumer})
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Src);
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "RESULT"), 42);
        }
    }

    // Verify Stage 5.1 cyclic SCC expansion and atomic same-SCC import rebinding across two mutually importing modules.
    TEST(Stage5ExpansionRecheckTest, CyclicSccCrossModuleExpansionAndAtomicImportRebind)
    {
        RealBuiltinSemaHarness Harness;
        const auto ModA = Harness.addSourceModule("app.a", R"ink(
from app.b import *;
comptime func genA() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime func fromA() -> i32 { return 7; }
    };
}
$(genA());
comptime if (fromB() == 35) ${
    public comptime const SUM_A: i32 = fromA() + fromB();
}
)ink");
        const auto ModB = Harness.addSourceModule("app.b", R"ink(
from app.a import *;
comptime func genB() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime func fromB() -> i32 { return 35; }
    };
}
comptime if (fromA() == 7) ${
    public comptime const SUM_B: i32 = fromA() + fromB();
}
$(genB());
)ink");
        ASSERT_TRUE(ModA);
        ASSERT_TRUE(ModB);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *ModA, "SUM_A"), 42);
        EXPECT_EQ(readComptimeI32(Harness, *ModB, "SUM_B"), 42);
    }

    // Verify Stage 5.1 distinguishes real expansion cycles (INK-S0152 for both known mutual wait and mutual overload-changing cycle) from ordinary missing symbols blocked only by wildcard masks (INK-S0201).
    TEST(Stage5ExpansionRecheckTest, DistinguishesRealExpansionCycleFromOrdinaryUndefinedSymbol)
    {
        // Case A: Known static declarations mutually waiting on each other -> INK-S0152.
        {
            RealBuiltinSemaHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
comptime if (b() > 0) ${
    comptime func a() -> i32 { return 1; }
}
comptime if (a() > 0) ${
    comptime func b() -> i32 { return 1; }
}
)ink"));
            const auto Out = Harness.compile();
            ASSERT_FALSE(Out.Succeeded);
            EXPECT_GE(Harness.countDiagnostic(core::DiagnosticKind::SemaExpansionOrderCycle), 1U) << Harness.dumpDiagnostics();
        }

        // Case B: Mutual choice-changing overload cycle between two splices -> INK-S0152.
        {
            RealBuiltinSemaHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public comptime func fa(x: i64) -> i32 { return 1; }
public comptime func fb(x: i64) -> i32 { return 1; }
comptime func makeFa() -> Code[CodeKind.Decl] {
    const _ = fb(1);
    return quote[CodeKind.Decl] {
        public comptime func fa(x: i32) -> i32 { return 2; }
    };
}
comptime func makeFb() -> Code[CodeKind.Decl] {
    const _ = fa(1);
    return quote[CodeKind.Decl] {
        public comptime func fb(x: i32) -> i32 { return 2; }
    };
}
$(makeFa());
$(makeFb());
)ink"));
            const auto Out = Harness.compile();
            ASSERT_FALSE(Out.Succeeded);
            EXPECT_GE(Harness.countDiagnostic(core::DiagnosticKind::SemaExpansionOrderCycle), 1U) << Harness.dumpDiagnostics();
        }

        // Case C: Missing symbol with no actual producer alongside a wildcard splice -> ordinary INK-S0201, NOT INK-S0152.
        {
            RealBuiltinSemaHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
comptime func makeByteAt() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public func byteAt(i: i32) -> i32 { return i; }
    };
}
comptime if (totallyMissingFunc() == 1) ${
    public comptime const X: i32 = 1;
}
$(makeByteAt());
)ink"));
            const auto Out = Harness.compile();
            ASSERT_FALSE(Out.Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaExpansionOrderCycle), 0U) << Harness.dumpDiagnostics();
            EXPECT_GE(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Harness.dumpDiagnostics();
        }
    }

    // Verify Stage 5.1 prefix retention and recomputed suffix discard: identical-text compileWarning in prefix and recomputed suffix delivers exactly 2 warnings on success and exactly 2 error-severity diagnostics when denied.
    TEST(Stage5ExpansionRecheckTest, PrefixAndRecomputedSuffixIdenticalCompileWarningAndDenyUpgrade)
    {
        const std::string Source = R"ink(
comptime func warnPrefix() -> bool {
    compileWarning("identical-expansion-warning");
    return true;
}
comptime func warnSuffix() -> bool {
    compileWarning("identical-expansion-warning");
    return generatedFlag();
}
comptime func makeFlag() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime func generatedFlag() -> bool { return true; }
    };
}
comptime for (const i in (0, 1)) ${
    comptime if (i == 0) ${
        comptime if (warnPrefix()) ${
            public comptime const P_OK: i32 = 1;
        }
    } else ${
        comptime if (warnSuffix()) ${
            public comptime const S_OK: i32 = 2;
        }
    }
}
$(makeFlag());
)ink";

        // Run 1: default warning level -> succeeds with exactly 2 INK-S9015 warnings.
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "P_OK"), 1);
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "S_OK"), 2);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 2U) << Harness.dumpDiagnostics();
        }

        // Run 2: -D compile_warning -> fails with exactly 2 error-severity diagnostics.
        {
            SemaSessionOptions Opts;
            Opts.LintOverrides.push_back(LintOverrideEntry{"compile_warning", LintOverrideLevel::Deny});
            RealBuiltinSemaHarness Harness(std::move(Opts));
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_FALSE(Out.Succeeded);
            std::size_t DeniedErrorCount = 0U;
            for (const core::Diagnostic& D : Harness.Collector.diagnostics())
            {
                if (D.Kind == core::DiagnosticKind::SemaUserCompileWarning && D.effectiveSeverity() == core::DiagnosticSeverity::Error)
                {
                    ++DeniedErrorCount;
                }
            }
            EXPECT_EQ(DeniedErrorCount, 2U) << Harness.dumpDiagnostics();
        }
    }

    // Verify Stage 5.1 pending lookup vs SFINAE: a generic constraint referencing a symbol still pending from an unexpanded splice suspends instead of triggering SFINAE elimination in favor of a fallback overload.
    TEST(Stage5ExpansionRecheckTest, PendingLookupDoesNotCauseSfinaeElimination)
    {
        const std::string Preamble = R"ink(
comptime func makeTag() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime const TAG_OK: i32 = 42;
    };
}
template[T: type] where (TAG_OK == 42)
comptime func selectImpl(x: T) -> i32 {
    return 100;
}
template[Ts: type...]
comptime func selectImpl(args: Ts...) -> i32 {
    return 1;
}
comptime func buildSelection() -> Code[CodeKind.Decl] {
    if (selectImpl(7) == 100) {
        return quote[CodeKind.Decl] {
            public comptime const SELECTED: i32 = 100;
        };
    }
    return quote[CodeKind.Decl] {
        public comptime const SELECTED: i32 = 1;
    };
}
)ink";

        const std::string OrderUseFirst = Preamble + "\n$(buildSelection());\n$(makeTag());\n";
        const std::string OrderTagFirst = Preamble + "\n$(makeTag());\n$(buildSelection());\n";

        for (const std::string& Src : {OrderUseFirst, OrderTagFirst})
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Src);
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "SELECTED"), 100);
        }
    }
} // namespace ink::sema::test
