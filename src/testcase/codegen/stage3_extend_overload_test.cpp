#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"

#include <string>

namespace ink::codegen::test
{
    // extend-methods / call-overload-viable: verifies multi-module non-generic extensions on classes (derived-to-base layering), structs, final class by-value self, builtin i32, slice[i32], and pointer builtin vs extension fallback at O0 and O2.
    TEST(Stage3ExtendOverloadTest, MultiModuleExtensionsAndLayeredOverloadNativeAtO0AndO2)
    {
        const std::vector<std::pair<std::string, std::string>> Modules = {
            {"app.types", R"ink(
public class Base
{
    public var v: i32 = 10;
    public func choose(&const self, x: i32) -> i32 { return self.v + x; }
}

public class Derived : Base
{
    public var extra: i32 = 5;
}

#[final]
public class Sealed
{
    public var n: i32 = 7;
}
)ink"},
            {"app.ext_base", R"ink(
import app.types;

extend app.types.Base
{
    public static comptime const BaseTag: i32 = 100;
    public using Scalar = i32;
    public func choose(&const self, flag: bool) -> i32 { return if (flag) 900 else 800; }
    public func choose(&const self, b: u8) -> i32 { return self.v + cast[i32](b) + BaseTag; }
    public static func makeSum(a: i32, b: i32) -> i32 { return a + b; }
}
)ink"},
            {"app.ext_derived", R"ink(
import app.types;

extend app.types.Derived
{
    public func choose(&const self, flag: bool) -> i32 { return if (flag) self.v + self.extra + 50 else 0; }
    public func bump(&self, delta: i32) -> void { self.extra += delta; }
}

extend app.types.Sealed
{
    public func consume(self) -> i32 { return self.n * 3; }
}

extend i32
{
    public static comptime const Bias: i32 = 4;
    public using Word = i32;
    public func doubled(&const self) -> i32 { return self * 2 + Bias; }
    public static func addBias(x: i32) -> i32 { return x + Bias; }
}

extend slice[i32]
{
    public func sumThree(&const self) -> i32
    {
        return self[0] + self[1] + self[2];
    }
}

extend *i32
{
    public func addr(&const self, offset: i32) -> i32 { return (*self) + offset; }
    public func readPlus(&const self, k: i32) -> i32 { return (*self) + k; }
}
)ink"},
            {"app", R"ink(
import app.types;
import app.ext_base;
import app.ext_derived;

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    var d = app.types.Derived();
    // Primary wins: Base.choose(i32) -> 10 + 3 = 13
    const rPrimary: app.types.Base.Scalar = d.choose(cast[i32](3));
    // Primary 0 viable -> Derived extend wins (stops before Base extend): 10 + 5 + 50 = 65
    const rDerivedExt = d.choose(true);
    // Primary 0 viable -> Derived extend 0 viable -> Base extend wins: 10 + 2 + 100 = 112
    const rBaseExt = d.choose(cast[u8](2));
    // Mutating &self extend method: extra becomes 5 + 4 = 9 -> rDerivedExt2 = 10 + 9 + 50 = 69
    d.bump(4);
    const rDerivedExt2 = d.choose(true);
    // Qualified static extend call on Derived finding Base extend static method: 2 + 3 = 5
    const rStatic = app.types.Derived.makeSum(2, 3);
    // Final class by-value self extend: 7 * 3 = 21
    const s = app.types.Sealed();
    const rSealed = move(s).consume();
    // Builtin i32 extend (instance + static + const + using): 6*2+4=16, 1+4=5, Bias=4 -> 25
    const w: i32.Word = 6;
    const rI32 = w.doubled() + i32.addBias(1) + i32.Bias;
    // slice[i32] extend (explicit slice type): 1 + 2 + 3 = 6
    const arr: array[i32, 3] = [1, 2, 3];
    const sl: slice[i32] = arr;
    const rSlice = sl.sumThree();
    // Pointer builtin addr() (primary) vs extend *i32 addr(i32) (fallback) + readPlus:
    var cell: i32 = 40;
    const ptr: *i32 = &cell;
    const nonZeroAddr: i32 = if (ptr.addr() != 0) 1 else 0;
    const rPtr = nonZeroAddr + ptr.addr(cast[i32](7)) + ptr.readPlus(3); // 1 + 47 + 43 = 91
    // Total = 13 + 65 + 112 + 69 + 5 + 21 + 25 + 6 + 91 + (a - b) = 407 + (a - b)
    return rPrimary + rDerivedExt + rBaseExt + rDerivedExt2 + rStatic + rSealed + rI32 + rSlice + rPtr + (a - b);
}
)ink"},
        };

        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Suffix = Opt == CodeGenOptLevel::O0 ? "extend_o0" : "extend_o2";
            SCOPED_TRACE(Suffix);
            SourceCodegenFixture Fixture(HostSpec);
            const auto ObjPath = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
            const auto ExePath = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
            BackendOutputPaths Paths{.ObjectFilePath = ObjPath};
            INK_ASSERT_OK_AND_ASSIGN(const auto EmitRes, Fixture.compileModulesAndEmitPackage(Modules, Opt, Paths));
            EXPECT_TRUE(EmitRes.Succeeded);
            expectEmittedObject(ObjPath);
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, INK_TEST_HOST_STAGE3_DRIVER_OBJ, ExePath));
            // host_stage3_driver calls ink_sub(9, 4) -> a - b = 5 -> expected = 407 + 5 = 412!
            expectHostStatus(ExePath, {"value", "412"}, InkHostSuccess);
#endif
        }
    }
} // namespace ink::codegen::test
