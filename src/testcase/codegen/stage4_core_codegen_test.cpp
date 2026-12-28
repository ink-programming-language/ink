#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <vector>

namespace ink::codegen::test
{
    namespace
    {
        std::string readRepoStdFile(const std::filesystem::path& RelPath)
        {
            const std::filesystem::path Path = std::filesystem::path(INK_REPO_SOURCE_DIR) / RelPath;
            std::ifstream In(Path, std::ios::binary);
            std::ostringstream Buf;
            Buf << In.rdbuf();
            return Buf.str();
        }

        // Verify Stage 4.7 real std.builtin + std.core (mod.ink + util.ink) native execution at O0 and O2: runtime for-in on ranges/arrays/slices, all 6 range subscripts, swap, allocArray/freeArray with reverse-order non-trivial drops, getUnchecked, pointer byteOffset/alignUp, and containment.
        TEST(Stage4CoreCodegenTest, RealStdCoreRangesIterationSubscriptsSwapAndAllocArrayAtO0AndO2)
        {
            const std::string BuiltinSrc = readRepoStdFile("src/std/builtin.ink");
            const std::string CoreUtilSrc = readRepoStdFile("src/std/core/util.ink");
            const std::string CoreModSrc = readRepoStdFile("src/std/core/mod.ink");
            ASSERT_FALSE(BuiltinSrc.empty());
            ASSERT_FALSE(CoreUtilSrc.empty());
            ASSERT_FALSE(CoreModSrc.empty());

            const std::string AppSrc = R"ink(
                public var DropOrderLog: i32 = 0;
                public comptime const Shortest: string = cast[f32](1234567936.0).toString();

                func checkFormat(f: f32, d: f64) -> bool {
                    return f.toString() == "1234568000.0" && d.toString() == "0.1"
                        && cast[f32](0.1).toString() == "0.1" && cast[f64](-0.0).toString() == "-0.0"
                        && cast[f64](0.00001).toString() == "1e-5" && cast[f64](1e16).toString() == "1e16";
                }

                public struct LoggedElem {
                    public var tag: i32;

                    public func __construct__(&self) -> void {
                        self.tag = 0;
                    }

                    public func __construct__(&self, tag: i32) -> void {
                        self.tag = tag;
                    }

                    public func __copy__(&const self) -> Self {
                        return Self(self.tag);
                    }

                    public func __deinit__(&self) -> void {
                        if (self.tag > 0) {
                            DropOrderLog = DropOrderLog * 10 + self.tag;
                        }
                    }
                }

                #[abi("C")]
                #[linkExport("ink_sub")]
                public func entry() -> i32 {
                    if (Shortest != "1234568000.0" || !checkFormat(cast[f32](1234567936.0), 0.1)) { return 16; }

                    // 1. Runtime for-in over 0..5 (0+1+2+3+4 = 10) and inclusive 1..=3 (1+2+3 = 6).
                    var sum: i32 = 0;
                    for (i: i32 in 0..5) {
                        sum += i;
                    }
                    if (sum != 10) { return 1; }
                    var incSum: i32 = 0;
                    for (i: i32 in 1..=3) {
                        incSum += i;
                    }
                    if (incSum != 6) { return 2; }

                    // 2. All 6 range subscripts on array + mutable slice getUnchecked + containment.
                    var arr: array[i32, 4] = [10, 20, 30, 40];
                    if (arr[1..3].len() != 2 || arr[1..3][0] != 20 || arr[1..3][1] != 30) { return 3; }
                    if (arr[1..=2].len() != 2 || arr[2..].len() != 2 || arr[..2].len() != 2 || arr[..=1].len() != 2 || arr[..].len() != 4) { return 4; }
                    arr.getUnchecked(2) = 35;
                    if (!(35 in arr) || (99 in arr)) { return 5; }
                    if (!(3 in (1..5)) || (5 in (1..5)) || !(5 in (1..=5))) { return 6; }

                    // 3. swap + pointer byteOffset / alignUp.
                    var a: i32 = 7;
                    var b: i32 = 9;
                    swap(a, b);
                    if (a != 9 || b != 7) { return 7; }
                    const basePtr: *const i32 = &arr[0];
                    const nextPtr = basePtr.byteOffset(4);
                    if (*nextPtr != 20) { return 8; }
                    if (basePtr.alignUp(4).addr() != basePtr.addr()) { return 9; }

                    if (basePtr.byteOffset(1).alignUp(4).addr() != nextPtr.addr()) { return 13; }
                    if (basePtr.byteOffset(3).alignUp(4).addr() != nextPtr.addr()) { return 14; }
                    if (basePtr.byteOffset(15).alignUp(4).addr() != basePtr.byteOffset(16).addr()) { return 17; }

                    // Unrolled block bodies bind distinct break and continue targets and run deferred actions on both exits.
                    var unrolled: i64 = 0;
                    var exits: i32 = 0;
                    comptime for (n: i64 in [1, 2, 3, 4]) {
                        defer exits += 1;
                        if (n == 2) { continue; }
                        if (n == 4) { break; }
                        unrolled += n;
                    }
                    if (unrolled != 4 || exits != 4) { return 15; }

                    // 4. allocArray default & copy + freeArray reverse-order drops (3 -> 2 -> 1 => log = 321).
                    DropOrderLog = 0;
                    const empty = allocArray[LoggedElem](0);
                    freeArray(empty);
                    if (DropOrderLog != 0) { return 17; }
                    const dyn = allocArray[LoggedElem](3);
                    dyn[0].tag = 1;
                    dyn[1].tag = 2;
                    dyn[2].tag = 3;
                    freeArray(dyn);
                    if (DropOrderLog != 321) { return 10; }

                    const copied = allocArray[i32](3, 11);
                    var cpSum: i32 = 0;
                    for (&const v in copied) {
                        cpSum += v;
                    }
                    freeArray(copied);
                    if (cpSum != 33) { return 11; }

                    // 5. char.fromU32 runtime validation.
                    const chOk = char.fromU32(65);
                    const chBad = char.fromU32(0xD800);
                    if (!chOk.hasValue() || chOk.value() != 'A' || chBad.hasValue()) { return 12; }

                    return 0;
                }
            )ink";

            INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            const std::vector<std::pair<std::string, std::string>> Modules = {
                {"std.builtin", BuiltinSrc},
                {"std.core.util", CoreUtilSrc},
                {"std.core", CoreModSrc},
                {"app", AppSrc},
            };

#if INK_LLVM_HAS_X86
            // Isolate the alignment function. Other routines also use byteOffset, which alone must not satisfy the GEP check.
            for (const auto* Triple : {"i686-pc-windows-msvc", "x86_64-pc-windows-msvc"})
            {
                SCOPED_TRACE(Triple);
                toolchain::driver::TargetSpecInput Input;
                Input.Triple = Triple;
                INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve(Input));
                sema::SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = sema::BootstrapMode::Normal;
                SourceCodegenFixture Fix(Spec, Opts, false);
                auto Probe = Modules;
                Probe.back().second = R"ink(#[abi("C")] #[linkExport("ink_align_probe")] public func adjust(p: *const i32, n: usize) -> *const i32 { return p.alignUp(n); })ink";
                INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileModulesAndEmitObj(Probe));
                // The C export forwards to a specialized method. Follow SSA operands, independent of target symbol decoration.
                const std::string_view Ir = Output.PreOptIr;
                constexpr std::string_view Conversion = " = ptrtoint ptr ";
                const auto Cast = Ir.find(Conversion);
                ASSERT_NE(Cast, std::string_view::npos);
                const auto End = Ir.find('}', Cast);
                ASSERT_NE(End, std::string_view::npos);
                const auto Body = Ir.substr(Cast, End - Cast);
                const auto PointerEnd = Body.find(" to i", Conversion.size());
                ASSERT_NE(PointerEnd, std::string_view::npos);
                const std::string Base(Body.substr(Conversion.size(), PointerEnd - Conversion.size()));
                const std::string Width = std::string_view(Triple).starts_with("i686") ? "i32" : "i64";
                const auto Mask = Body.find(" = and " + Width + " ");
                ASSERT_NE(Mask, std::string_view::npos) << Body;
                const auto DeltaStart = Body.rfind('%', Mask);
                ASSERT_NE(DeltaStart, std::string_view::npos);
                const std::string Delta(Body.substr(DeltaStart, Mask - DeltaStart));
                EXPECT_TRUE(Body.contains("getelementptr i8, ptr " + Base + ", " + Width + " " + Delta)) << Body;
                EXPECT_FALSE(Body.contains("inttoptr")) << Body;
            }
#endif

            for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const std::string Suffix = Opt == CodeGenOptLevel::O0 ? "core_o0" : "core_o2";
                SCOPED_TRACE(Suffix);
                sema::SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Opts.Mode = sema::BootstrapMode::Normal;
                SourceCodegenFixture Fix(HostSpec, Opts, false);
                const auto ObjPath = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
                const auto ExePath = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
                INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Fix.compileModulesAndEmitObj(Modules, Opt, ObjPath, "app"));
                EXPECT_TRUE(Emitted.PreOptIr.contains("getelementptr i8, ptr")) << Emitted.PreOptIr;
                EXPECT_TRUE(Emitted.PreOptIr.contains("__ink_heap_free")) << Emitted.PreOptIr;
                expectEmittedObject(ObjPath);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(ObjPath, INK_TEST_HOST_STAGE3_DRIVER_OBJ, ExePath));
                expectHostStatus(ExePath, {"status"}, InkHostSuccess);
#endif
            }
        }

        void checkCoreProgram(const std::vector<std::pair<std::string, std::string>>& Modules, const std::string& Name, const std::string& Expected)
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const std::string Suffix = Name + (Opt == CodeGenOptLevel::O0 ? "_o0" : "_o2");
                SCOPED_TRACE(Suffix);
                sema::SemaSessionOptions Options;
                Options.CurrentPackageName = "app";
                SourceCodegenFixture Fixture(HostSpec, Options, false);
                const auto Obj = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
                INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Fixture.compileModulesAndEmitObj(Modules, Opt, Obj, "app"));
                ASSERT_FALSE(Emitted.PreOptIr.empty());
                expectEmittedObject(Obj);
#if INK_TEST_CAN_RUN_HOST
                const auto Exe = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_STAGE3_DRIVER_OBJ, Exe));
                expectHostStatus(Exe, {"value", Expected}, InkHostSuccess);
#endif
            }
        }

        // The same inputs run in the interpreter and natively. Also check primary overload priority and private base field shadowing.
        TEST(Stage4CoreCodegenTest, AssignmentConstructionAndMemberSelectionAtO0AndO2)
        {
            const std::vector<std::pair<std::string, std::string>> Modules = {
                {"std.builtin", readRepoStdFile("src/std/builtin.ink")},
                {"std.core.util", readRepoStdFile("src/std/core/util.ink")},
                {"std.core", readRepoStdFile("src/std/core/mod.ink")},
                {"app.assignment", readRepoStdFile("src/testcase/std/assignment.ink")},
                {"app.construction", readRepoStdFile("src/testcase/std/construction.ink")},
                {"app.utf8", readRepoStdFile("src/testcase/std/utf8.ink")},
                {"app.sub", R"ink(
import app;
public class D: app.B { public var x: i32 = 2; }
)ink"},
                {"app", R"ink(
import app.sub;
import app.assignment;
import app.construction;
import app.utf8;
public class B { private var x: i32 = 1; }
func read(d: &const app.sub.D) -> i32 { return d.x; }
struct S { public static func f(s: &const S, x: i32) -> i32 { return 3; } }
extend S { public func f(&const self, x: i64) -> i32 { return 4; } }
func selected() -> i32 {
    const d = app.sub.D();
    const s = S();
    return 10 * S.f(s, 1) + read(d);
}
comptime { if (selected() != 32) { compileError("wrong overload or field"); } }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    if (!app.assignment.verify()) { return -1; }
    if (!app.construction.verify()) { return -2; }
    if (!app.utf8.verify()) { return -3; }
    return selected();
}
)ink"},
            };
            checkCoreProgram(Modules, "values", "32");
        }

        // A wrapped original must be reachable under its final layer number, from a method as well as a top-level direct call.
        TEST(Stage5WrapCodegenTest, EmitsOriginalCallsUnderFinalLayerKeys)
        {
            const std::vector<std::pair<std::string, std::string>> Modules = {
                {"std.builtin", readRepoStdFile("src/std/builtin.ink")},
                {"std.core.util", readRepoStdFile("src/std/core/util.ink")},
                {"std.core", readRepoStdFile("src/std/core/mod.ink")},
                {"app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
inc(w: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] { return $(w.originalCall) + 1; };
}
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
twice(w: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] { return $(w.original)() * 2; };
}
@twice @inc public func compute() -> i32 { return 2; }
public struct Plain {
    @inc public static func value() -> i32 { return 3; }
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return compute() * a + Plain.value() * b;
}
)ink"},
            };
            checkCoreProgram(Modules, "wrapped", "70");
        }
    } // namespace
} // namespace ink::codegen::test
