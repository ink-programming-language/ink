#include "sema_test_helpers.h"

#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/comptime/comptime_value.h"

#include <gtest/gtest.h>

namespace ink::sema::test
{
    namespace
    {
        // Verify statement-level comptime if with block vs inline splice flattening, short-circuiting, same-module/generic helper calls in conditions, and unselected branch skipping.
        TEST(Stage4ComptimeFlowTest, StatementComptimeIfBlockSpliceAndUnselectedBranchSkipping)
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"(
                comptime func isEven(n: i32) -> bool {
                    return n % 2 == 0;
                }

                template[T: type]
                comptime func isI32() -> bool {
                    return T == i32;
                }

                public func run() -> i32 {
                    var acc: i32 = 0;
                    comptime if (isEven(4) && isI32[i32]()) ${
                        const flatVal: i32 = 10;
                        acc += flatVal;
                    } else ${
                        acc += nonexistent_symbol_never_checked;
                    }
                    acc += flatVal;

                    comptime if (false) {
                        const bad: i32 = "never_checked";
                    } elif (isEven(6)) {
                        const scopedVal: i32 = 5;
                        acc += scopedVal;
                    } else {
                        acc += another_unselected_error;
                    }
                    return acc;
                }

                public comptime const Total: i32 = run();
            )");
            ASSERT_TRUE(Mod.has_value());
            const auto Output = Harness.compile();
            ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();

            const auto TotalDef = Harness.findDecl(*Mod, "Total");
            ASSERT_TRUE(TotalDef.has_value());
            const auto ValId = Harness.Session->findComptimeConstVal(*TotalDef, nullptr);
            ASSERT_TRUE(ValId.has_value());
            EXPECT_EQ(Harness.Session->constValPool().get(*ValId).intValue().tryGetInt64(), 25);
        }

        // Verify statement-level comptime for across classic counters, type packs, value packs, runtime value packs, runtime tuples, comptime break/continue, runtime break/continue with defer, and invalid jump/source/expansion-constant diagnostics.
        TEST(Stage4ComptimeFlowTest, StatementComptimeForPacksTuplesClassicZeroMultiAndJumps)
        {
            // 1. Positive execution: classic counter (zero & multi iterations), type pack, value pack, runtime value pack, runtime tuple, labeled comptime break/continue, and runtime break/continue with defer cleanup!
            {
                BuiltinSemaTestHarness Harness;
                const auto Mod = Harness.addSourceModule("app", R"(
                    template[Ts: type...]
                    comptime func countI32s() -> i32 {
                        var n: i32 = 0;
                        comptime for (T in Ts) {
                            comptime if (T == i32) {
                                n += 1;
                            }
                        }
                        return n;
                    }

                    template[Ns: i32...]
                    comptime func sumValuePack() -> i32 {
                        var s: i32 = 0;
                        comptime for (v in Ns) {
                            s += v;
                        }
                        return s;
                    }

                    template[Args: type...]
                    func sumRuntimePack(args: Args...) -> i64 {
                        var s: i64 = 0;
                        comptime for (x in args) {
                            s += x;
                        }
                        return s;
                    }

                    func classicAndDefer() -> tuple[i32, i32, i32, i32] {
                        var zero: i32 = 0;
                        comptime for (var k: i32 = 0; k < 0; k += 1) {
                            zero += 100;
                        }

                        var ctSum: i32 = 0;
                        outer: comptime for (var i: i32 = 0; i < 6; i += 1) {
                            comptime if (i == 2) {
                                comptime continue outer;
                            }
                            comptime if (i == 5) {
                                comptime break outer;
                            }
                            ctSum += i;
                        }

                        var rtSum: i32 = 0;
                        var drops: i32 = 0;
                        comptime for (var j: i32 = 0; j < 4; j += 1) {
                            defer { drops += 1; }
                            if (j == 2) {
                                break;
                            }
                            rtSum += j;
                        }

                        var tupSum: i32 = 0;
                        const p: tuple[i32, i32, i32] = (3, 4, 5);
                        comptime for (e in p) {
                            tupSum += e;
                        }

                        return (zero + ctSum, rtSum, drops, tupSum);
                    }

                    public comptime const TypePackCount: i32 = countI32s[i32, bool, i32, i64]();
                    public comptime const ValPackSum: i32 = sumValuePack[2, 5, 7]();
                    public comptime const RtPackSum: i64 = sumRuntimePack(10, 20, 30);
                    public comptime const Summary: tuple[i32, i32, i32, i32] = classicAndDefer();
                )");
                ASSERT_TRUE(Mod.has_value());
                const auto Output = Harness.compile();
                ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();

                const auto ReadI64 = [&](std::string_view Name) -> std::int64_t
                {
                    const auto Def = Harness.findDecl(*Mod, Name);
                    EXPECT_TRUE(Def.has_value());
                    const auto Val = Def ? Harness.Session->findComptimeConstVal(*Def, nullptr) : std::nullopt;
                    EXPECT_TRUE(Val.has_value());
                    return Val ? Harness.Session->constValPool().get(*Val).intValue().tryGetInt64().value_or(-1) : -1;
                };
                EXPECT_EQ(ReadI64("TypePackCount"), 2);
                EXPECT_EQ(ReadI64("ValPackSum"), 14);
                EXPECT_EQ(ReadI64("RtPackSum"), 60);

                const auto SumDef = Harness.findDecl(*Mod, "Summary");
                ASSERT_TRUE(SumDef.has_value());
                const auto SumValId = Harness.Session->findComptimeConstVal(*SumDef, nullptr);
                ASSERT_TRUE(SumValId.has_value());
                const auto& SumVal = Harness.Session->constValPool().get(*SumValId);
                ASSERT_EQ(SumVal.Elements.size(), 4U);
                // zero (0) + ctSum (0+1+3+4 = 8), rtSum (0+1 = 1), drops (3: iter 0, 1, 2), tupSum (3+4+5 = 12).
                EXPECT_EQ(SumVal.Elements[0].intValue().tryGetInt64(), 8);
                EXPECT_EQ(SumVal.Elements[1].intValue().tryGetInt64(), 1);
                EXPECT_EQ(SumVal.Elements[2].intValue().tryGetInt64(), 3);
                EXPECT_EQ(SumVal.Elements[3].intValue().tryGetInt64(), 12);
            }

            // 2. Illegal jump: comptime break crossing runtime branch -> INK-S0781.
            expectSourceDiagnostic(R"(
                func bad(flag: bool) -> void {
                    comptime for (var i: i32 = 0; i < 3; i += 1) {
                        if (flag) {
                            comptime break;
                        }
                    }
                }
            )",
                                   core::DiagnosticKind::SemaComptimeForInvalidJump);

            // 3. Illegal jump: runtime break targeting splice-body comptime for label -> INK-S0781.
            expectSourceDiagnostic(R"(
                func bad() -> void {
                    s: comptime for (var i: i32 = 0; i < 2; i += 1) ${
                        break s;
                    }
                }
            )",
                                   core::DiagnosticKind::SemaComptimeForInvalidJump);

            // 4. Invalid iteration source -> INK-S0780.
            expectSourceDiagnostic(R"(
                func bad() -> void {
                    comptime for (x in 42) {}
                }
            )",
                                   core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource);

            // 5. Expansion-constant condition depending on comptime func parameter -> INK-S0918.
            expectSourceDiagnostic(R"(
                comptime func bad(n: i32) -> i32 {
                    comptime if (n > 0) {
                        return 1;
                    }
                    return 0;
                }
            )",
                                   core::DiagnosticKind::SemaExpansionConstantRequiresParamFreeExpr);
        }

        // Verify typeof unevaluated typing (including return-type parameter/self refs and nested member types) vs actual comptime block execution.
        TEST(Stage4ComptimeFlowTest, TypeofUnevaluatedVsComptimeBlockExecutionAndReturnTypes)
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"(
                struct Wrapper {
                    using Inner = i64;
                    public var v: i32;

                    public func dup(&const self) -> (typeof(self)) {
                        return Wrapper(self.v);
                    }
                }

                func runtimeOnly() -> Wrapper {
                    return Wrapper(7);
                }

                func mirror(x: i32) -> (typeof(x)) {
                    return x + 1;
                }

                public func check() -> i32 {
                    const a: (typeof(runtimeOnly())).Inner = 42;
                    comptime var counter: i32 = 1;
                    comptime {
                        counter += 2;
                        if (counter != 3) {
                            compileError("comptime block did not mutate counter");
                        }
                    }
                    const w = Wrapper(10).dup();
                    return mirror(w.v) + counter + cast[i32](a);
                }

                public comptime const Result: i32 = check();
            )");
            ASSERT_TRUE(Mod.has_value());
            const auto Output = Harness.compile();
            ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();

            const auto ResDef = Harness.findDecl(*Mod, "Result");
            ASSERT_TRUE(ResDef.has_value());
            const auto ValId = Harness.Session->findComptimeConstVal(*ResDef, nullptr);
            ASSERT_TRUE(ValId.has_value());
            EXPECT_EQ(Harness.Session->constValPool().get(*ValId).intValue().tryGetInt64(), 56);

            // Failing comptime block statement reports compileError INK-S0970.
            expectSourceDiagnostic(R"(
                func f() -> void {
                    comptime {
                        compileError("boom");
                    }
                }
            )",
                                   core::DiagnosticKind::SemaUserCompileError);
        }

        // Verify declaration-level comptime if, comptime for (with independent iteration scopes & origins), ComptimeBaseIf, and Phase 4 static validation ordering and per-instance distinction.
        TEST(Stage4ComptimeFlowTest, DeclarationComptimeIfForAndPhase4StaticValidationOrder)
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"(
                public interface Marker {
                    func tag(&const self) -> i32;
                }

                public struct Tagged : comptime if (true) Marker {
                    public func tag(&const self) -> i32 {
                        return 99;
                    }
                }

                comptime const Flag: bool = true;
                comptime if (Flag) ${
                    public comptime const GeneratedVal: i32 = 123;
                } else ${
                    public comptime const BrokenVal: i32 = nonexistent_name;
                }

                comptime func helperAfterValidation() -> i32 {
                    return GeneratedVal + 7;
                }

                // Declaration-level comptime block must run in Phase 4 after functions & globals are ready.
                comptime {
                    if (helperAfterValidation() != 130) {
                        compileError("phase 4 order violated");
                    }
                }

                // Declaration-level comptime for produces independent per-iteration validation blocks with distinct bindings & origins.
                comptime for (var i: i32 = 0; i < 3; i += 1) ${
                    comptime {
                        if (i == 0) {
                            compileWarning("iter-0");
                        } elif (i == 1) {
                            compileWarning("iter-1");
                        } else {
                            compileWarning("iter-2");
                        }
                    }
                }

                template[T: type]
                public struct CheckedBox {
                    public var value: T;

                    comptime {
                        if (T == i64) {
                            compileWarning("box-i64");
                        }
                    }
                }

                public func useBoxes() -> i32 {
                    const b1 = CheckedBox[i32](1);
                    const b2 = CheckedBox[i64](2);
                    const t = Tagged();
                    const r: &const Marker = t;
                    return b1.value + cast[i32](b2.value) + r.tag();
                }

                public comptime const FinalVal: i32 = useBoxes();
            )");
            ASSERT_TRUE(Mod.has_value());
            const auto Output = Harness.compile();
            ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();

            const auto ValDef = Harness.findDecl(*Mod, "FinalVal");
            ASSERT_TRUE(ValDef.has_value());
            const auto ValId = Harness.Session->findComptimeConstVal(*ValDef, nullptr);
            ASSERT_TRUE(ValId.has_value());
            EXPECT_EQ(Harness.Session->constValPool().get(*ValId).intValue().tryGetInt64(), 102);

            // Exactly 4 compileWarning diagnostics: iter-0, iter-1, iter-2, and box-i64 (in deterministic order, zero duplicates!).
            std::vector<std::string> Warnings;
            for (const core::Diagnostic& Diag : Harness.Collector.diagnostics())
            {
                if (Diag.Kind == core::DiagnosticKind::SemaUserCompileWarning)
                {
                    Warnings.push_back(core::formatDiagnosticMessage(Diag).Message);
                }
            }
            ASSERT_EQ(Warnings.size(), 4U) << Harness.dumpDiagnostics();
            EXPECT_NE(Warnings[0].find("iter-0"), std::string::npos);
            EXPECT_NE(Warnings[1].find("iter-1"), std::string::npos);
            EXPECT_NE(Warnings[2].find("iter-2"), std::string::npos);
            EXPECT_NE(Warnings[3].find("box-i64"), std::string::npos);
        }
    } // namespace
} // namespace ink::sema::test
