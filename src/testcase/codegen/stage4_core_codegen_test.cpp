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

                    // 4. allocArray default & copy + freeArray reverse-order drops (3 -> 2 -> 1 => log = 321).
                    DropOrderLog = 0;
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

                    return 100;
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
                EXPECT_TRUE(Emitted.PreOptIr.contains("freearray.drop")) << Emitted.PreOptIr;
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(ObjPath, INK_TEST_HOST_STAGE3_DRIVER_OBJ, ExePath));
                expectHostStatus(ExePath, {"value", "100"}, InkHostSuccess);
#endif
            }
        }
    } // namespace
} // namespace ink::codegen::test
