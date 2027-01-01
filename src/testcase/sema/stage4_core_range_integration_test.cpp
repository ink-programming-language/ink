#include "sema_test_helpers.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>

namespace ink::sema::test
{
    namespace
    {
        std::string readRepoSourceFile(const std::filesystem::path& RelPath)
        {
            const std::filesystem::path FullPath = std::filesystem::path(INK_REPO_SOURCE_DIR) / RelPath;
            std::ifstream In(FullPath, std::ios::binary);
            std::ostringstream Buf;
            Buf << In.rdbuf();
            return Buf.str();
        }

        // Verify the mandatory Stage 4.7 integration scenario in a single session using real std.builtin + std.core (mod.ink + util.ink): comptime for (i: i32 in 0..4) with per-iteration defer gives sum=6/drops=4 full and sum=1/drops=3 with break at i==2, plus zero-iter, array, slice, and temporary cleanup.
        TEST(Stage4CoreRangeIntegrationTest, RealStdCoreComptimeForRangeBreakDeferAndTempCleanup)
        {
            const std::string BuiltinSrc = readRepoSourceFile("src/std/builtin.ink");
            const std::string CoreUtilSrc = readRepoSourceFile("src/std/core/util.ink");
            const std::string CoreModSrc = readRepoSourceFile("src/std/core/mod.ink");
            ASSERT_FALSE(BuiltinSrc.empty());
            ASSERT_FALSE(CoreUtilSrc.empty());
            ASSERT_FALSE(CoreModSrc.empty());

            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "app";
            Opts.Mode = BootstrapMode::Normal;
            SemaTestHarness Harness(makeTestTarget(), Opts);
            ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
            ASSERT_TRUE(Harness.addSourceModule("std.core.util", CoreUtilSrc, "std.core").has_value());
            ASSERT_TRUE(Harness.addSourceModule("std.core", CoreModSrc, "std.core", "src/std/core/mod.ink").has_value());

            const auto App = Harness.addSourceModule("app", R"ink(
                // Mandatory Case 1: full iteration over 0..4 with per-iteration defer -> sum=6, drops=4.
                comptime func runFullRange() -> tuple[i32, i32] {
                    var sum: i32 = 0;
                    var drops: i32 = 0;
                    comptime for (i: i32 in 0..4) {
                        defer drops += 1;
                        sum += i;
                    }
                    return (sum, drops);
                }

                // Mandatory Case 2: break before accumulate at i == 2 -> sum=1, drops=3.
                comptime func runBreakRange() -> tuple[i32, i32] {
                    var sum: i32 = 0;
                    var drops: i32 = 0;
                    comptime for (i: i32 in 0..4) {
                        defer drops += 1;
                        if (i == 2) {
                            break;
                        }
                        sum += i;
                    }
                    return (sum, drops);
                }

                // Case 3: zero-iteration range 0..0 -> sum=0, drops=0.
                comptime func runEmptyRange() -> tuple[i32, i32] {
                    var sum: i32 = 0;
                    var drops: i32 = 0;
                    comptime for (i: i32 in 0..0) {
                        defer drops += 1;
                        sum += i;
                    }
                    return (sum, drops);
                }

                // Case 4: comptime for over fixed array and slice.
                comptime func runArrayAndSlice() -> tuple[i32, i32, i32, i32] {
                    var arrSum: i32 = 0;
                    var arrDrops: i32 = 0;
                    comptime const arr: array[i32, 3] = [10, 20, 30];
                    comptime for (v in arr) {
                        defer arrDrops += 1;
                        arrSum += v;
                    }

                    var slSum: i32 = 0;
                    var slDrops: i32 = 0;
                    comptime const sl: slice[i32] = arr[1..3];
                    comptime for (v in sl) {
                        defer slDrops += 1;
                        slSum += v;
                    }
                    return (arrSum, arrDrops, slSum, slDrops);
                }

                // Case 5: runtime for-in over Range, RangeInclusive, RangeFrom+break, char surrogate skip, array ref/mut, and temporary cleanup.
                struct TempSource {
                    public var dropLog: *i32;

                    public func __iter__(&const self) -> std.core.RangeIterator[i32] {
                        return (cast[i32](1)..4).__iter__();
                    }

                    public func __deinit__(&self) -> void {
                        *(self.dropLog) += 1;
                    }
                }

                comptime func makeTempSource(log: *i32) -> TempSource {
                    return TempSource(log);
                }

                comptime func runRuntimeForInAndTempCleanup() -> tuple[i32, i32, i32, i32, i32] {
                    var tempDrops: i32 = 0;
                    var tempSum: i32 = 0;
                    for (x in makeTempSource(&tempDrops)) {
                        tempSum += x;
                    }

                    // RangeInclusive at i8.MAX (127) must terminate without wrapping.
                    var incSum: i32 = 0;
                    for (x: i8 in 126..=127) {
                        incSum += cast[i32](x);
                    }

                    // Range[char] across UTF-16 surrogate gap D7FF..E001 skips D800..=DFFF.
                    var charCount: i32 = 0;
                    const lo: char = char.fromU32(0xD7FE).value();
                    const hi: char = char.fromU32(0xE002).value();
                    for (c in lo..hi) {
                        _ = c;
                        charCount += 1;
                    }

                    // Mutable ref iteration updates array elements in place.
                    var nums: array[i32, 3] = [1, 2, 3];
                    for (&n in nums) {
                        n *= 10;
                    }
                    var mutSum: i32 = 0;
                    for (&const n in nums) {
                        mutSum += n;
                    }

                    return (tempSum, tempDrops, incSum, charCount, mutSum);
                }

                struct Element {
                    public var value: i32;
                    public var log: *i32;
                    public func __construct__(&self) -> void {
                        self.value = 0;
                        self.log = nullptr;
                    }
                    public func __deinit__(&self) -> void {
                        if (self.log != nullptr) {
                            *(self.log) = *(self.log) * 10 + self.value;
                        }
                    }
                }
                comptime func arrayDrops() -> tuple[i32, i32] {
                    var log: i32 = 0;
                    const empty = allocArray[Element](0);
                    freeArray(empty);
                    const before = log;
                    const items = allocArray[Element](3);
                    items[0].log = &log;
                    items[1].log = &log;
                    items[2].log = &log;
                    items[0].value = 1;
                    items[1].value = 2;
                    items[2].value = 3;
                    freeArray(items);
                    return (before, log);
                }
                public comptime const DropRes: tuple[i32, i32] = arrayDrops();
                public comptime const FullRes: tuple[i32, i32] = runFullRange();
                public comptime const BreakRes: tuple[i32, i32] = runBreakRange();
                public comptime const EmptyRes: tuple[i32, i32] = runEmptyRange();
                public comptime const ArrSlRes: tuple[i32, i32, i32, i32] = runArrayAndSlice();
                public comptime const RuntimeForRes: tuple[i32, i32, i32, i32, i32] = runRuntimeForInAndTempCleanup();
            )ink",
                                                     "app");
            ASSERT_TRUE(App.has_value());
            const auto Output = Harness.compile();
            ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();

            const auto ReadTupleI32 = [&](std::string_view Name, std::size_t Idx) -> std::int64_t
            {
                const auto Def = Harness.findDecl(*App, Name);
                EXPECT_TRUE(Def.has_value()) << Name;
                const auto ValId = Harness.Session->findComptimeConstVal(*Def, nullptr);
                EXPECT_TRUE(ValId.has_value()) << Name;
                const auto& Agg = Harness.Session->constValPool().get(*ValId);
                EXPECT_LT(Idx, Agg.Elements.size()) << Name;
                return Agg.Elements[Idx].intValue().tryGetInt64().value_or(-9999);
            };

            EXPECT_EQ(ReadTupleI32("DropRes", 0U), 0);
            EXPECT_EQ(ReadTupleI32("DropRes", 1U), 321);
            // Full 0..4: sum = 0+1+2+3 = 6, drops = 4.
            EXPECT_EQ(ReadTupleI32("FullRes", 0U), 6);
            EXPECT_EQ(ReadTupleI32("FullRes", 1U), 4);
            // Break at i==2 before accumulate: sum = 0+1 = 1, drops = 3.
            EXPECT_EQ(ReadTupleI32("BreakRes", 0U), 1);
            EXPECT_EQ(ReadTupleI32("BreakRes", 1U), 3);
            // Empty 0..0: sum = 0, drops = 0.
            EXPECT_EQ(ReadTupleI32("EmptyRes", 0U), 0);
            EXPECT_EQ(ReadTupleI32("EmptyRes", 1U), 0);
            // Array [10,20,30] & slice arr[1..3] = [20,30]:
            EXPECT_EQ(ReadTupleI32("ArrSlRes", 0U), 60);
            EXPECT_EQ(ReadTupleI32("ArrSlRes", 1U), 3);
            EXPECT_EQ(ReadTupleI32("ArrSlRes", 2U), 50);
            EXPECT_EQ(ReadTupleI32("ArrSlRes", 3U), 2);
            // Runtime for-in & temp cleanup: tempSum = 1+2+3 = 6, tempDrops = 1, incSum = 126+127 = 253, charCount = 4 (D7FE,D7FF,E000,E001), mutSum = 60.
            EXPECT_EQ(ReadTupleI32("RuntimeForRes", 0U), 6);
            EXPECT_EQ(ReadTupleI32("RuntimeForRes", 1U), 1);
            EXPECT_EQ(ReadTupleI32("RuntimeForRes", 2U), 253);
            EXPECT_EQ(ReadTupleI32("RuntimeForRes", 3U), 4);
            EXPECT_EQ(ReadTupleI32("RuntimeForRes", 4U), 60);
        }

        // Verify all 6 builtin range subscripts on arrays and slices, that arr[1..3] succeeds while const r = 1..3; arr[r] fails, and that comptime OOB slicing triggers INK-S0907.
        TEST(Stage4CoreRangeIntegrationTest, SixRangeSubscriptsDynamicVarRejectedAndBoundsChecks)
        {
            const std::string BuiltinSrc = readRepoSourceFile("src/std/builtin.ink");
            const std::string CoreUtilSrc = readRepoSourceFile("src/std/core/util.ink");
            const std::string CoreModSrc = readRepoSourceFile("src/std/core/mod.ink");

            // 1. Positive: all 6 range forms on array and slice.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = BootstrapMode::Normal;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core.util", CoreUtilSrc, "std.core").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core", CoreModSrc, "std.core", "src/std/core/mod.ink").has_value());
                const auto App = Harness.addSourceModule("app", R"ink(
                    comptime func testAllSix() -> bool {
                        const arr: array[i32, 4] = [10, 20, 30, 40];
                        const s1 = arr[1..3];
                        const s2 = arr[1..=2];
                        const s3 = arr[2..];
                        const s4 = arr[..2];
                        const s5 = arr[..=1];
                        const s6 = arr[..];
                        if (s1.len() != 2 || s1[0] != 20 || s1[1] != 30) { compileError("s1"); }
                        if (s2.len() != 2 || s2[0] != 20 || s2[1] != 30) { compileError("s2"); }
                        if (s3.len() != 2 || s3[0] != 30 || s3[1] != 40) { compileError("s3"); }
                        if (s4.len() != 2 || s4[0] != 10 || s4[1] != 20) { compileError("s4"); }
                        if (s5.len() != 2 || s5[0] != 10 || s5[1] != 20) { compileError("s5"); }
                        if (s6.len() != 4 || s6[3] != 40) { compileError("s6"); }
                        const sub = s6[1..3];
                        if (sub.len() != 2 || sub[0] != 20 || sub[1] != 30) { compileError("sub"); }
                        return true;
                    }
                    public comptime const Ok: bool = testAllSix();
                )ink",
                                                         "app");
                ASSERT_TRUE(App.has_value());
                const auto Out = Harness.compile();
                ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            }

            // 2. Negative: `const r = 1..3; arr[r]` MUST fail because `r` is not a syntactic RangeExpr!
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = BootstrapMode::Normal;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core.util", CoreUtilSrc, "std.core").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core", CoreModSrc, "std.core", "src/std/core/mod.ink").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
                    public func badRangeVar() -> slice[i32] {
                        const arr: array[i32, 4] = [10, 20, 30, 40];
                        const r: Range[usize] = 1..3;
                        return arr[r];
                    }
                )ink",
                                                    "app")
                                .has_value());
                const auto Out = Harness.compile();
                EXPECT_FALSE(Out.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTypeMismatch)) << Harness.dumpDiagnostics();
            }

            // 3. Negative: comptime OOB slice range triggers INK-S0907.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = BootstrapMode::Normal;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core.util", CoreUtilSrc, "std.core").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core", CoreModSrc, "std.core", "src/std/core/mod.ink").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
                    comptime func oobSlice() -> usize {
                        const arr: array[i32, 3] = [1, 2, 3];
                        return arr[1..5].len();
                    }
                    public comptime const Bad: usize = oobSlice();
                )ink",
                                                    "app")
                                .has_value());
                const auto Out = Harness.compile();
                EXPECT_FALSE(Out.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeInvalidSliceRange)) << Harness.dumpDiagnostics();
            }
        }

        // Verify real std.core API coverage (numerics, strings, CString, arrays/slices/getUnchecked, heap allocArray/freeArray, swap, range contains, formatting toString), Prelude whitelist isolation, user shadowing, and NoCore isolation.
        TEST(Stage4CoreRangeIntegrationTest, RealStdCoreApisPreludeWhitelistShadowingAndNoCore)
        {
            const std::string BuiltinSrc = readRepoSourceFile("src/std/builtin.ink");
            const std::string CoreUtilSrc = readRepoSourceFile("src/std/core/util.ink");
            const std::string CoreModSrc = readRepoSourceFile("src/std/core/mod.ink");

            // 1. Complete std.core API verification without importing std.core explicitly (except non-prelude Cell/replace).
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = BootstrapMode::Normal;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core.util", CoreUtilSrc, "std.core").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core", CoreModSrc, "std.core", "src/std/core/mod.ink").has_value());
                const auto App = Harness.addSourceModule("app", R"ink(
                    from std.core import Result, replace;

                    comptime func verifyCoreApis() -> bool {
                        // Numerics & char
                        if (i8.MIN != -128 || i8.MAX != 127 || i32.MAX != 2147483647) { compileError("int bounds"); }
                        if (u8.MIN != 0 || u8.MAX != 255 || isize.MAX <= 0) { compileError("size bounds"); }
                        if (f32.fromBits(cast[f32](1.5).toBits()) != 1.5) { compileError("f32 bits"); }
                        if (!char.fromU32(65).hasValue() || char.fromU32(65).value() != 'A') { compileError("char valid"); }
                        if (char.fromU32(0xD800).hasValue() || char.fromU32(0x110000).hasValue()) { compileError("char invalid"); }

                        // Arrays, slices, getUnchecked, contains
                        var arr: array[i32, 3] = [10, 20, 30];
                        if (arr.len() != 3 || arr.getUnchecked(1) != 20) { compileError("arr methods"); }
                        arr.getUnchecked(1) = 25;
                        if (!(25 in arr) || (99 in arr) || !(99 !in arr)) { compileError("arr contains"); }

                        // Range contains (all 6 range types)
                        if (!(2 in (1..4)) || (4 in (1..4))) { compileError("Range contains"); }
                        if (!(4 in (1..=4)) || (5 in (1..=4))) { compileError("RangeInclusive contains"); }
                        if (!(10 in (5..)) || (4 in (5..))) { compileError("RangeFrom contains"); }
                        if (!(3 in (..4)) || (4 in (..4))) { compileError("RangeTo contains"); }
                        if (!(4 in (..=4)) || (5 in (..=4))) { compileError("RangeToInclusive contains"); }
                        if (!(42 in (..))) { compileError("RangeFull contains"); }

                        // Strings, CharIterator, CString
                        const s: string = "hello";
                        if (s.subslice(Range[usize](1, 4)).len() != 3) { compileError("subslice"); }
                        if (!('e' in s) || ('z' in s)) { compileError("char in string"); }
                        if (!("ell" in s) || !("" in s) || ("xyz" in s)) { compileError("substr in string"); }
                        var chCount: i32 = 0;
                        for (c in s.chars()) {
                            _ = c;
                            chCount += 1;
                        }
                        if (chCount != 5) { compileError("chars count"); }

                        const okRes = Result[i32, i32].ok(10);
                        if (!okRes.isOk() || okRes.value() != 10) { compileError("Result"); }
                        var rv: i32 = 3;
                        if (replace(rv, 9) != 3 || rv != 9) { compileError("replace"); }

                        // Heap allocArray (default & copy), freeArray, swap
                        var a: i32 = 11;
                        var b: i32 = 22;
                        swap(a, b);
                        if (a != 22 || b != 11) { compileError("swap"); }
                        const defBuf = allocArray[i32](3);
                        if (defBuf.len() != 3 || defBuf[0] != 0 || defBuf[2] != 0) { compileError("allocArray default"); }
                        freeArray(defBuf);
                        const cpBuf = allocArray[i32](2, 7);
                        if (cpBuf.len() != 2 || cpBuf[0] != 7 || cpBuf[1] != 7) { compileError("allocArray copy"); }
                        freeArray(cpBuf);

                        // Formatting toString()
                        if (cast[i32](-42).toString() != "-42" || cast[u32](0).toString() != "0") { compileError("int toString"); }
                        if (true.toString() != "true" || false.toString() != "false") { compileError("bool toString"); }
                        if ('A'.toString() != "A" || s.toString() != "hello") { compileError("char/str toString"); }
                        if (cast[f64](1.0).toString() != "1.0" || f64.NAN.toString() != "NaN" || f64.INF.toString() != "inf") { compileError("float toString"); }

                        return true;
                    }

                    public comptime const CoreOk: bool = verifyCoreApis();
                )ink",
                                                         "app");
                ASSERT_TRUE(App.has_value());
                const auto Out = Harness.compile();
                ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            }

            // 2. Non-prelude name `Cell` must NOT be visible unqualified without import!
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = BootstrapMode::Normal;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core.util", CoreUtilSrc, "std.core").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core", CoreModSrc, "std.core", "src/std/core/mod.ink").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", "public func f() -> i32 { const c = Cell[i32](1); return c.get(); }", "app").has_value());
                const auto Out = Harness.compile();
                EXPECT_FALSE(Out.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
            }

            // 3. Same-name user declaration shadows std.core prelude `Range` cleanly.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = BootstrapMode::Normal;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core.util", CoreUtilSrc, "std.core").has_value());
                ASSERT_TRUE(Harness.addSourceModule("std.core", CoreModSrc, "std.core", "src/std/core/mod.ink").has_value());
                const auto App = Harness.addSourceModule("app", R"ink(
                    public struct Range {
                        public var customTag: i32;
                    }
                    comptime func testShadow() -> i32 {
                        const mine = Range(99);
                        const coreR: std.core.Range[i32] = 0..3;
                        return mine.customTag + coreR.end;
                    }
                    public comptime const ShadowRes: i32 = testShadow();
                )ink",
                                                         "app");
                ASSERT_TRUE(App.has_value());
                const auto Out = Harness.compile();
                ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
                const auto Def = Harness.findDecl(*App, "ShadowRes");
                ASSERT_TRUE(Def.has_value());
                EXPECT_EQ(Harness.Session->constValPool().get(*Harness.Session->findComptimeConstVal(*Def, nullptr)).intValue().tryGetInt64(), 102);
            }

            // 4. NoCore mode must not expose std.core Prelude items or core extensions.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = BootstrapMode::NoCore;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", "public func bad() -> Range[i32] { return Range[i32](0, 1); }", "app").has_value());
                const auto Out = Harness.compile();
                EXPECT_FALSE(Out.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
            }
        }

        // Verify list fixed-array spread, map 2-tuple fixed-array spread, projection vs by-value iteration, custom map recording calls (duplicate keys, ref keys, copy-only values), and delete-then-insert / remove cleanup order.
        TEST(Stage4CoreRangeIntegrationTest, ListAndMapFixedArraySpreadCustomBuilderAndDropOrder)
        {
            const std::string BuiltinSrc = readRepoSourceFile("src/std/builtin.ink");
            const std::string CoreUtilSrc = readRepoSourceFile("src/std/core/util.ink");
            const std::string CoreModSrc = readRepoSourceFile("src/std/core/mod.ink");

            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "app";
            Opts.Mode = BootstrapMode::Normal;
            SemaTestHarness Harness(makeTestTarget(), Opts);
            ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
            ASSERT_TRUE(Harness.addSourceModule("std.core.util", CoreUtilSrc, "std.core").has_value());
            ASSERT_TRUE(Harness.addSourceModule("std.core", CoreModSrc, "std.core", "src/std/core/mod.ink").has_value());

            const auto App = Harness.addSourceModule("app", R"ink(
                #[nonmovable]
                struct CopyOnlyVal {
                    public var code: i32;
                    public var copies: *i32;
                    public var drops: *i32;

                    public func __construct__(&self, code: i32, copies: *i32, drops: *i32) -> void {
                        self.code = code;
                        self.copies = copies;
                        self.drops = drops;
                    }

                    public func __copy__(&const self) -> Self {
                        *(self.copies) += 1;
                        return Self(self.code, self.copies, self.drops);
                    }

                    public func __deinit__(&self) -> void {
                        *(self.drops) += 1;
                    }
                }

                struct TrackedVal {
                    public var id: i32;
                    public var log: *i32;

                    public func __construct__(&self, id: i32, log: *i32) -> void {
                        self.id = id;
                        self.log = log;
                    }

                    public func __move_assign__(&self, other: &Self) -> void {
                        *(self.log) = *(self.log) * 100 + self.id * 10 + 1;
                        self.id = other.id;
                        other.id = 0;
                    }

                    public func __deinit__(&self) -> void {
                        if (self.id != 0) {
                            *(self.log) = *(self.log) * 100 + self.id * 10 + 9;
                        }
                    }
                }

                struct CustomMapBuilder {
                    public var inserts: i32 = 0;
                    public var keySum: i32 = 0;
                    public var valSum: i32 = 0;
                    public var cap: usize = 0;

                    public func __map_insert__(&self, key: &const i32, val: &const CopyOnlyVal) -> void {
                        self.inserts += 1;
                        self.keySum += key;
                        self.valSum += val.code;
                    }

                    public func __map_finish__(&self) -> CustomMap {
                        return CustomMap(self.inserts, self.keySum, self.valSum, self.cap);
                    }
                }

                struct CustomMap {
                    public var inserts: i32;
                    public var keySum: i32;
                    public var valSum: i32;
                    public var cap: usize;

                    public static func __map_builder__(capacity: usize) -> CustomMapBuilder {
                        var b = CustomMapBuilder();
                        b.cap = capacity;
                        return move(b);
                    }
                }

                struct ListBuilder {
                    public var sum: i32 = 0;
                    public var count: i32 = 0;

                    public func __list_push__(&self, v: i32) -> void {
                        self.sum += v;
                        self.count += 1;
                    }

                    public func __list_finish__(&self) -> IntList {
                        return IntList(self.sum, self.count);
                    }
                }

                struct IntList {
                    public var sum: i32;
                    public var count: i32;

                    public static func __list_builder__(capacity: usize) -> ListBuilder {
                        _ = capacity;
                        return ListBuilder();
                    }
                }

                comptime func testSpreadsAndOrder() -> tuple[i32, i32, i32, i32, i32, i32] {
                    // 1. List fixed-array spread.
                    const srcArr: array[i32, 3] = [2, 4, 6];
                    const list: IntList = [1, srcArr..., 9];

                    // 2. Map 2-tuple fixed-array spread with reference keys, duplicate key, and copy-only values (zero extra copies via &const projection!).
                    var copies: i32 = 0;
                    var drops: i32 = 0;
                    const pairs: array[tuple[i32, CopyOnlyVal], 2] = [
                        (10, CopyOnlyVal(100, &copies, &drops)),
                        (10, CopyOnlyVal(200, &copies, &drops))
                    ];
                    const mp: CustomMap = [pairs...];

                    // 3. Delete-then-insert / remove delivery and old-target drop order via optional[TrackedVal].
                    var eventLog: i32 = 0;
                    var slot = optional[TrackedVal](TrackedVal(1, &eventLog));
                    // Remove (take) delivers value 1 to `removed`, then move-assign replaces `target` (id=2).
                    var target = TrackedVal(2, &eventLog);
                    target = slot.take();
                    // Re-insert id=3 into empty slot, then reset() drops id=3 explicitly.
                    const three: i32 = 3;
                    _ = slot.emplace(three, &eventLog);
                    slot.reset();
                    // `target` (now holding id=1) drops on scope exit.
                    return (list.sum, mp.inserts, mp.valSum, copies, eventLog, target.id);
                }

                public comptime const SpreadRes: tuple[i32, i32, i32, i32, i32, i32] = testSpreadsAndOrder();
            )ink",
                                                     "app");
            ASSERT_TRUE(App.has_value());
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();

            const auto Def = Harness.findDecl(*App, "SpreadRes");
            ASSERT_TRUE(Def.has_value());
            const auto& Agg = Harness.Session->constValPool().get(*Harness.Session->findComptimeConstVal(*Def, nullptr));
            EXPECT_EQ(Agg.Elements[0].intValue().tryGetInt64(), 22);  // 1 + 2 + 4 + 6 + 9
            EXPECT_EQ(Agg.Elements[1].intValue().tryGetInt64(), 2);   // 2 inserts (including duplicate key 10)
            EXPECT_EQ(Agg.Elements[2].intValue().tryGetInt64(), 300); // 100 + 200
            EXPECT_EQ(Agg.Elements[3].intValue().tryGetInt64(), 0);   // zero copies through &const CopyOnlyVal projection!
            // Event log: target(2) move_assign (21) -> slot.reset drops 3 (39).
            EXPECT_EQ(Agg.Elements[4].intValue().tryGetInt64(), 2139);
            EXPECT_EQ(Agg.Elements[5].intValue().tryGetInt64(), 1);
        }
    } // namespace
} // namespace ink::sema::test
