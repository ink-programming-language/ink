#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"

#include <string>

namespace ink::codegen::test
{
    // Stage 4.2-4.3 codegen: verifies generic functions, generic structs, generic static fields, generic extensions, forward params, packs, linkonce_odr linkage, comptime-only exclusion, and native execution at O0 and O2.
    TEST(Stage4GenericsCodegenTest, GenericSpecializationsLinkOnceOdrAndNativeExecutionAtO0AndO2)
    {
        const std::vector<std::pair<std::string, std::string>> Modules = {
            {"app", R"ink(
template[T: type]
struct Box
{
    static const Bias: T = 5;
    var val: T;
    func get(&const self) -> T { return self.val; }
}

template[T: type]
extend Box[T]
{
    func scaled(&const self, k: T) -> T { return self.val * k; }
}

template[T: type]
func addPair(a: T, b: T) -> T
{
    return a + b;
}

template[T: type]
func relayAdd(forward x: T, y: T) -> T
{
    return x + y;
}

template[Ts: type...]
func countTuple(xs: Ts...) -> i32
{
    const t: tuple[Ts...] = (xs...);
    _ = t;
    return cast[i32](packLen(Ts));
}

template[T: type]
comptime func ctOnlyTriple(x: T) -> T
{
    return x * 3;
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    var box = Box[i32](10);
    const s = box.get() + box.scaled(2) + Box[i32].Bias;
    const p = addPair(a, b);
    var v: i32 = 4;
    const r = relayAdd(v, cast[i32](6)) + relayAdd(cast[i32](3), cast[i32](2));
    const n = countTuple(cast[i32](1), true, cast[i32](9));
    comptime const ct = ctOnlyTriple(cast[i32](7));
    // s = 10 + 20 + 5 = 35; p = 9 + 4 = 13; r = 10 + 5 = 15; n = 3; ct = 21 -> total = 87!
    return s + p + r + n + ct;
}
)ink"},
        };

        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Suffix = Opt == CodeGenOptLevel::O0 ? "generics_o0" : "generics_o2";
            SCOPED_TRACE(Suffix);
            SourceCodegenFixture Fixture(HostSpec);
            const auto ObjPath = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
            const auto ExePath = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
            INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Fixture.compileSourceAndEmitObj(Modules.front().second, Opt, ObjPath));
            // Generic runtime specializations must be emitted with linkonce_odr linkage in pre-opt IR, and comptime-only generic functions must NOT appear in pre-opt or post-opt runtime LLVM IR!
            EXPECT_TRUE(Emitted.PreOptIr.contains("linkonce_odr")) << Emitted.PreOptIr;
            EXPECT_FALSE(Emitted.PreOptIr.contains("ctOnlyTriple")) << Emitted.PreOptIr;
            EXPECT_FALSE(Emitted.PostOptIr.contains("ctOnlyTriple")) << Emitted.PostOptIr;
            expectEmittedObject(ObjPath);
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, INK_TEST_HOST_STAGE3_DRIVER_OBJ, ExePath));
            // host_stage3_driver calls ink_sub(9, 4) -> expected = 87!
            expectHostStatus(ExePath, {"value", "87"}, InkHostSuccess);
#endif
        }
    }
} // namespace ink::codegen::test
