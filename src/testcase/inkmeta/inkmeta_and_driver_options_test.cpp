#include "../diagnostic_coverage.h"
#include "../process.h"
#include "ink/codegen/codegen_options.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/inkmeta/build_types.h"
#include "ink/toolchain/driver/driver_options.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace ink::test::standalone
{
    int verifyCodegenOptionsHeaderStandalone() noexcept;
    std::size_t verifyBuildTypesHeaderStandalone();
    bool verifyDriverOptionsHeaderStandalone() noexcept;
    bool verifyNativeProviderHeaderStandalone() noexcept;
} // namespace ink::test::standalone

namespace ink::inkmeta::test
{
    // Verify BackendBuildKey produces deterministic 32-byte SHA-256 digests and changes when any codegen or feature parameter changes.
    TEST(InkMetaBuildTypesTest, BackendBuildKeyDeterministicDigestAndSensitivity)
    {
        EXPECT_GT(ink::test::standalone::verifyCodegenOptionsHeaderStandalone(), 0);
        EXPECT_EQ(ink::test::standalone::verifyBuildTypesHeaderStandalone(), 32U);
        EXPECT_TRUE(ink::test::standalone::verifyDriverOptionsHeaderStandalone());
        EXPECT_TRUE(ink::test::standalone::verifyNativeProviderHeaderStandalone());

        BackendBuildKey KeyA;
        KeyA.CompilerVersion = "0.1.0";
        KeyA.LlvmVersion = "22.1.8";
        KeyA.TargetTriple = "x86_64-pc-windows-msvc";
        KeyA.Cpu = "x86-64";
        KeyA.MachineFeatures = {"+sse2"};
        KeyA.OptLevel = codegen::CodeGenOptLevel::O2;

        BackendBuildKey KeySame = KeyA;
        EXPECT_EQ(KeyA.canonicalDigest(), KeySame.canonicalDigest());
        // Independent SHA-256 vectors for the canonical v3 encoding (wire names + sorted NativeProviders).
        EXPECT_EQ(KeyA.canonicalDigestHex(), "f35a8ce2d154ed2aedfa72387d1d091eaa2d98afeb5223557308776199e2554b");
        BackendBuildKey WithProvider = KeyA;
        WithProvider.NativeProviders.push_back({"f", target::NativeProviderKind::Dylib, "lib"});
        EXPECT_EQ(WithProvider.canonicalDigestHex(), "d921d1b1f1a02850c1a3cf7529c73846600cd4301b8a5949e67ff048ce6dc803");
        EXPECT_NE(WithProvider, KeyA);
        BackendBuildKey ReorderedProviders = WithProvider;
        ReorderedProviders.NativeProviders.push_back({"a", target::NativeProviderKind::Static, "lib0"});
        BackendBuildKey CanonicalProviders = KeyA;
        CanonicalProviders.NativeProviders.push_back({"a", target::NativeProviderKind::Static, "lib0"});
        CanonicalProviders.NativeProviders.push_back({"f", target::NativeProviderKind::Dylib, "lib"});
        EXPECT_EQ(ReorderedProviders.canonicalDigest(), CanonicalProviders.canonicalDigest());
        EXPECT_EQ(ReorderedProviders, CanonicalProviders);
        BackendBuildKey DuplicateProviders = CanonicalProviders;
        DuplicateProviders.NativeProviders.push_back({"a", target::NativeProviderKind::Static, "lib0"});
        EXPECT_EQ(DuplicateProviders, CanonicalProviders);
        EXPECT_EQ(DuplicateProviders.canonicalDigest(), CanonicalProviders.canonicalDigest());
        BackendBuildKey StaticProvider = WithProvider;
        StaticProvider.NativeProviders.front().ProviderKind = target::NativeProviderKind::Static;
        EXPECT_NE(WithProvider.canonicalDigest(), StaticProvider.canonicalDigest());

        BackendBuildKey KeyDiffOpt = KeyA;
        KeyDiffOpt.OptLevel = codegen::CodeGenOptLevel::O0;
        EXPECT_NE(KeyA.canonicalDigest(), KeyDiffOpt.canonicalDigest());

        BackendBuildKey KeyDiffFeat = KeyA;
        KeyDiffFeat.MachineFeatures = {"+sse2", "+avx2"};
        EXPECT_NE(KeyA.canonicalDigest(), KeyDiffFeat.canonicalDigest());

        CompilerSupportRef Ref{"memcpy", "msvcrt", CompilerSupportAbi::C, {}};
        EXPECT_EQ(Ref.HelperName, "memcpy");
        EXPECT_EQ(Ref.LibraryName, "msvcrt");
    }

    // Verify TargetSpecResolver normalizes triples across targets and reports INK-D0004 on conflicting ABI environment or malformed features.
    TEST(DriverOptionsTest, TargetSpecResolverNormalizationAndConflicts)
    {
        using namespace ink::toolchain::driver;

        // Host default resolves cleanly.
        const auto HostRes = TargetSpecResolver::resolve(TargetSpecInput{});
        ASSERT_TRUE(HostRes.has_value());
        EXPECT_FALSE(HostRes->NormalizedTriple.empty());

        // Cross-target Linux x86_64 gnu resolves cleanly.
        TargetSpecInput LinuxIn;
        LinuxIn.Triple = "x86_64-unknown-linux-gnu";
        LinuxIn.MachineFeatures = {"+avx2", "-sse4a"};
        const auto LinuxRes = TargetSpecResolver::resolve(LinuxIn);
        ASSERT_TRUE(LinuxRes.has_value());
        EXPECT_EQ(LinuxRes->Target.arch(), target::TargetArch::X86_64);
        EXPECT_EQ(LinuxRes->Target.os(), target::TargetOS::Linux);
        EXPECT_EQ(LinuxRes->Target.abiEnvironment(), "gnu");
        EXPECT_EQ(LinuxRes->ObjectFileExtension, ".o");

        LinuxIn.MachineFeatures = {"+AVX2,-avx2", "+avx2"};
        const auto Overridden = TargetSpecResolver::resolve(LinuxIn);
        ASSERT_TRUE(Overridden);
        EXPECT_EQ(Overridden->Target, LinuxRes->Target);
        EXPECT_TRUE(std::ranges::contains(Overridden->Target.enabledFeatures(), "avx"));
        EXPECT_TRUE(std::ranges::contains(Overridden->Target.enabledFeatures(), "avx2"));
        for (const auto& Invalid : {"-avx,+avx2", "+avx2,-avx", "+avx,,+avx2", "+not-a-real-feature"})
        {
            LinuxIn.MachineFeatures = {Invalid};
            const auto Rejected = TargetSpecResolver::resolve(LinuxIn);
            ASSERT_FALSE(Rejected);
            ink::test::expectDiagnostic(Rejected.error(), core::DiagnosticKind::DriverInvalidTargetSpec);
        }
        LinuxIn.MachineFeatures = {"-avx"};
        LinuxIn.Cpu = "skylake";
        const auto Skylake = TargetSpecResolver::resolve(LinuxIn);
        ASSERT_TRUE(Skylake);
        EXPECT_FALSE(std::ranges::contains(Skylake->Target.enabledFeatures(), "avx2"));
        EXPECT_TRUE(std::ranges::contains(Skylake->Target.enabledFeatures(), "aes"));
        LinuxIn.Cpu = "not-a-real-cpu";
        EXPECT_FALSE(TargetSpecResolver::resolve(LinuxIn));

        // Explicit --abi-env musl on an environment-less Linux triple succeeds and updates the normalized triple.
        TargetSpecInput MuslIn;
        MuslIn.Triple = "x86_64-unknown-linux";
        MuslIn.AbiEnvironment = "musl";
        const auto MuslRes = TargetSpecResolver::resolve(MuslIn);
        ASSERT_TRUE(MuslRes.has_value());
        EXPECT_EQ(MuslRes->Target.abiEnvironment(), "musl");
        EXPECT_TRUE(MuslRes->NormalizedTriple.contains("musl"));

        // Non-AOT target backend request must be rejected cleanly with INK-D0004.
        TargetSpecInput NonAotIn;
        NonAotIn.IsAot = false;
        const auto NonAotRes = TargetSpecResolver::resolve(NonAotIn);
        ASSERT_FALSE(NonAotRes.has_value());
        ink::test::expectDiagnostic(NonAotRes.error(), core::DiagnosticKind::DriverInvalidTargetSpec);

        // Conflicting --abi-env against triple environment -> INK-D0004.
        TargetSpecInput ConflictEnv;
        ConflictEnv.Triple = "x86_64-unknown-linux-gnu";
        ConflictEnv.AbiEnvironment = "musl";
        const auto ConflictEnvRes = TargetSpecResolver::resolve(ConflictEnv);
        ASSERT_FALSE(ConflictEnvRes.has_value());
        ink::test::expectDiagnostic(ConflictEnvRes.error(), core::DiagnosticKind::DriverInvalidTargetSpec);

        // Any --abi-flag override is rejected in Stage 1 with INK-D0004.
        TargetSpecInput UnsupportedAbiFlag;
        UnsupportedAbiFlag.Triple = "x86_64-unknown-linux-gnu";
        UnsupportedAbiFlag.AbiFlags = {"soft-float"};
        const auto UnsupportedAbiFlagRes = TargetSpecResolver::resolve(UnsupportedAbiFlag);
        ASSERT_FALSE(UnsupportedAbiFlagRes.has_value());
        ink::test::expectDiagnostic(UnsupportedAbiFlagRes.error(), core::DiagnosticKind::DriverInvalidTargetSpec);
        EXPECT_NE(core::formatDiagnosticMessage(UnsupportedAbiFlagRes.error()).Message.find("unsupported ABI override"), std::string::npos);

        // Malformed machine feature missing +/- prefix -> INK-D0004.
        TargetSpecInput BadFeat;
        BadFeat.Triple = "x86_64-pc-windows-msvc";
        BadFeat.MachineFeatures = {"avx2"};
        const auto BadFeatRes = TargetSpecResolver::resolve(BadFeat);
        ASSERT_FALSE(BadFeatRes.has_value());
        ink::test::expectDiagnostic(BadFeatRes.error(), core::DiagnosticKind::DriverInvalidTargetSpec);
    }

    // Verify SysrootLocator, ConfigLimitOverrides, and ResponseFileExpander handle valid inputs, missing files, and cycles accurately.
    TEST(DriverOptionsTest, SysrootConfigOverridesAndResponseFiles)
    {
        using namespace ink::toolchain::driver;

        ink::test::TemporaryDirectory Temp;
        const auto& TempDir = Temp.path();
        ASSERT_FALSE(TempDir.empty());

        // Explicit nonexistent sysroot -> INK-D0005.
        SysrootLocateOptions MissingOpts;
        MissingOpts.ExplicitSysroot = TempDir / "missing";
        const auto MissingRes = SysrootLocator::locate(MissingOpts);
        ASSERT_FALSE(MissingRes.has_value());
        ink::test::expectDiagnostic(MissingRes.error(), core::DiagnosticKind::DriverSysrootNotFound);

        // ConfigLimitOverrides validates unknown keys -> INK-D0008, and invalid manifest overrides -> INK-W0002.
        ConfigLimitOverrides Overrides;
        const auto BadKey = Overrides.parseAndAddOverride("NotARealLimit=10");
        ASSERT_FALSE(BadKey.has_value());
        ink::test::expectDiagnostic(BadKey.error(), core::DiagnosticKind::DriverInvalidConfigOverride);

        core::RequestLimitOverrides BadManifest;
        BadManifest.ParserMaxRecursionDepth = "not_a_number";
        const auto ManifestRes = core::resolveRequestConfig(core::ConfigEnvironmentSnapshot{}, BadManifest, core::RequestLimitOverrides{}, "ink.toml");
        ASSERT_FALSE(ManifestRes.has_value());
        ink::test::expectDiagnostic(ManifestRes.error().toDiagnostic(), core::DiagnosticKind::WorkspaceManifestParseFailed);

        // ResponseFileExpander expands nested quoted arguments and detects cycles -> INK-D0003.
        const std::filesystem::path RspA = TempDir / "a.rsp";
        const std::filesystem::path RspB = TempDir / "b with spaces.rsp";
        {
            std::ofstream OutA(RspA, std::ios::binary);
            OutA << "--emit=tokens \"hello world\" @\"b with spaces.rsp\"\n";
            std::ofstream OutB(RspB, std::ios::binary);
            OutB << "-O2\n";
        }
        const std::vector<std::string> RawArgs = {"inkc", "@" + ink::test::pathString(RspA)};
        const auto Expanded = ResponseFileExpander::expand(RawArgs);
        ASSERT_TRUE(Expanded.has_value());
        ASSERT_EQ(Expanded->size(), 4U);
        EXPECT_EQ((*Expanded)[1], "--emit=tokens");
        EXPECT_EQ((*Expanded)[2], "hello world");
        EXPECT_EQ((*Expanded)[3], "-O2");

        // Nonexistent INK_SYSROOT directory -> INK-D0005 consistently with ExplicitSysroot.
        SysrootLocateOptions MissingEnvOpts;
        MissingEnvOpts.EnvInkSysroot = ink::test::pathString(TempDir / "missing_env_sysroot");
        const auto MissingEnvRes = SysrootLocator::locate(MissingEnvOpts);
        ASSERT_FALSE(MissingEnvRes.has_value());
        ink::test::expectDiagnostic(MissingEnvRes.error(), core::DiagnosticKind::DriverSysrootNotFound);

        // ResponseFileExpander resolves relative @file.rsp against WorkingDir and preserves @args after '--'.
        const std::vector<std::string> RelWithPassthrough = {"@a.rsp", "--", "@not_a_response.rsp"};
        const auto RelExpanded = ResponseFileExpander::expand(RelWithPassthrough, ResponseFileExpander::DefaultMaxDepth, TempDir);
        ASSERT_TRUE(RelExpanded.has_value());
        EXPECT_EQ(*RelExpanded, (std::vector<std::string>{"--emit=tokens", "hello world", "-O2", "--", "@not_a_response.rsp"}));

        // Cyclic response file inclusion -> INK-D0003.
        {
            std::ofstream OutB(RspB, std::ios::binary);
            OutB << "@a.rsp\n";
        }
        const auto Cyclic = ResponseFileExpander::expand(RawArgs);
        ASSERT_FALSE(Cyclic.has_value());
        ink::test::expectDiagnostic(Cyclic.error(), core::DiagnosticKind::DriverResponseFileFailed);
    }

    // macOS maps to the supported platform while Apple mobile and wearable triples are rejected.
    TEST(DriverOptionsTest, RestrictsDarwinTargetsToMacOS)
    {
        using namespace ink::toolchain::driver;
        TargetSpecInput Input;
        Input.Triple = "aarch64-apple-macosx";
        const auto Mac = TargetSpecResolver::resolve(Input);
        ASSERT_TRUE(Mac);
        EXPECT_EQ(Mac->DynamicLibExtension, ".dylib");
        for (const auto* Triple : {"aarch64-apple-ios", "aarch64-apple-watchos", "aarch64-apple-tvos"})
        {
            Input.Triple = Triple;
            const auto Rejected = TargetSpecResolver::resolve(Input);
            ASSERT_FALSE(Rejected) << Triple;
            ink::test::expectDiagnostic(Rejected.error(), core::DiagnosticKind::DriverInvalidTargetSpec);
        }
    }

    // Installation defaults use the prefix, while explicit and environment roots append the target exactly once.
    TEST(DriverOptionsTest, ResolvesSysrootPrecedenceAndTargetDirectory)
    {
        using namespace ink::toolchain::driver;
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        std::error_code Error;
        const auto Prefix = std::filesystem::canonical(Temp.path(), Error);
        ASSERT_FALSE(Error);
        SysrootLocateOptions Options;
        Options.ExecutablePath = Prefix / "bin" / "inkc";
        Options.NormalizedTriple = "x86_64-unknown-linux-gnu";
        Options.EnvInkSysroot = "";
        Options.RequireTargetLibDir = true;
        const auto InstalledRoot = Prefix / "lib" / "ink" / "sysroot";
        const auto EnvironmentRoot = Prefix / "env";
        for (const auto& Root : {InstalledRoot, EnvironmentRoot, Prefix})
        {
            const bool Created = std::filesystem::create_directories(Root / Options.NormalizedTriple, Error);
            ASSERT_FALSE(Error);
            ASSERT_TRUE(Created);
            const auto Located = SysrootLocator::locate(Options);
            ASSERT_TRUE(Located);
            EXPECT_EQ(Located->RootDir, Root);
            EXPECT_EQ(Located->TargetLibDir, Root / Options.NormalizedTriple);
            if (Root == InstalledRoot)
            {
                Options.EnvInkSysroot = ink::test::pathString(EnvironmentRoot);
            }
            else
            {
                Options.ExplicitSysroot = Prefix;
            }
        }
        Options.NormalizedTriple = "../outside";
        EXPECT_FALSE(SysrootLocator::locate(Options));
    }

    // A response file uses only ASCII separators and double-quote escapes, including empty arguments and literal apostrophes.
    TEST(DriverOptionsTest, ResponseFileTokenBoundariesAndInvalidInput)
    {
        using namespace ink::toolchain::driver;
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Path = Temp.path() / "options.rsp";
        const std::vector<std::string> Raw = {"@" + ink::test::pathString(Path)};
        {
            std::ofstream File(Path, std::ios::binary);
            File << R"("" "x y" pre"fix" "a\"b" "C:\bin\\f" 'single quotes' a b)" << " x\vy";
        }
        const auto Expanded = ResponseFileExpander::expand(Raw);
        ASSERT_TRUE(Expanded);
        EXPECT_EQ(*Expanded, (std::vector<std::string>{"", "x y", "prefix", "a\"b", "C:\\bin\\f", "'single", "quotes'", "a b", "x\vy"}));
        for (const auto* Bad : {"--emit \"ast", "ok \xFF"})
        {
            std::ofstream(Path, std::ios::binary) << Bad;
            const auto Failed = ResponseFileExpander::expand(Raw);
            ASSERT_FALSE(Failed);
            ink::test::expectDiagnostic(Failed.error(), core::DiagnosticKind::DriverResponseFileFailed);
        }
    }

    // Nesting depth counts the outer file, resets for sibling expansions and stops before file seventeen.
    TEST(DriverOptionsTest, ResponseFileDepthAndActiveStack)
    {
        using namespace ink::toolchain::driver;
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Directory = Temp.path() / "options with spaces";
        std::error_code Error;
        const bool Created = std::filesystem::create_directory(Directory, Error);
        ASSERT_FALSE(Error);
        ASSERT_TRUE(Created);
        const auto Path = [&](unsigned I)
        {
            return Directory / (std::to_string(I) + ".rsp");
        };
        for (unsigned I = 1; I < 16; ++I)
        {
            std::ofstream(Path(I), std::ios::binary) << "@" << I + 1 << ".rsp";
        }
        std::ofstream(Path(16), std::ios::binary) << "ok";
        const auto First = "@" + ink::test::pathString(Path(1));
        const std::vector<std::string> Raw{First, First};
        const auto Expanded = ResponseFileExpander::expand(Raw);
        ASSERT_TRUE(Expanded);
        EXPECT_EQ(*Expanded, (std::vector<std::string>{"ok", "ok"}));
        std::ofstream(Path(16), std::ios::binary) << "@17.rsp";
        std::ofstream(Path(17), std::ios::binary) << "too deep";
        const auto Failed = ResponseFileExpander::expand(Raw);
        ASSERT_FALSE(Failed);
        ink::test::expectDiagnostic(Failed.error(), core::DiagnosticKind::DriverResponseFileFailed);
    }

    // Verify implicit and explicit default ABI environments normalize to identical triples and BackendBuildKey digests, invalid triples are rejected, and AArch64/RISC-V CPUs and features resolve cleanly.
    TEST(DriverOptionsTest, DefaultAbiNormalizationInvalidTriplesAndArmRiscVFeatures)
    {
        using namespace ink::toolchain::driver;

        auto BuildKeyFor = [](const ResolvedTargetSpec& Spec)
        {
            BackendBuildKey Key;
            Key.CompilerVersion = "0.1.0";
            Key.LlvmVersion = "22.1.8";
            Key.TargetTriple = Spec.NormalizedTriple;
            Key.Cpu = std::string(Spec.Target.cpu());
            const auto Features = Spec.Target.machineFeatures();
            Key.MachineFeatures.assign(Features.begin(), Features.end());
            return Key;
        };

        // Omitted vs explicit --abi-env on Linux and Windows must yield identical normalized triples and build keys.
        const auto LinuxImplicit = TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux"});
        const auto LinuxExplicit = TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux", .AbiEnvironment = "gnu"});
        ASSERT_TRUE(LinuxImplicit);
        ASSERT_TRUE(LinuxExplicit);
        EXPECT_EQ(LinuxImplicit->NormalizedTriple, "x86_64-unknown-linux-gnu");
        EXPECT_EQ(LinuxImplicit->NormalizedTriple, LinuxExplicit->NormalizedTriple);
        EXPECT_EQ(LinuxImplicit->Target, LinuxExplicit->Target);
        EXPECT_EQ(BuildKeyFor(*LinuxImplicit).canonicalDigest(), BuildKeyFor(*LinuxExplicit).canonicalDigest());

        const auto WinImplicit = TargetSpecResolver::resolve({.Triple = "x86_64-pc-windows"});
        const auto WinExplicit = TargetSpecResolver::resolve({.Triple = "x86_64-pc-windows", .AbiEnvironment = "msvc"});
        ASSERT_TRUE(WinImplicit);
        ASSERT_TRUE(WinExplicit);
        EXPECT_EQ(WinImplicit->NormalizedTriple, "x86_64-pc-windows-msvc");
        EXPECT_EQ(WinImplicit->NormalizedTriple, WinExplicit->NormalizedTriple);
        EXPECT_EQ(WinImplicit->Target, WinExplicit->Target);
        EXPECT_EQ(BuildKeyFor(*WinImplicit).canonicalDigest(), BuildKeyFor(*WinExplicit).canonicalDigest());

        // Bare-metal none stays environment-less.
        const auto BareMetal = TargetSpecResolver::resolve({.Triple = "x86_64-unknown-none"});
        ASSERT_TRUE(BareMetal);
        EXPECT_EQ(BareMetal->Target.os(), target::TargetOS::None);
        EXPECT_TRUE(BareMetal->Target.abiEnvironment().empty());

        // Unsupported OS, RISC-V desktop, and big-endian desktop triples must be rejected.
        for (const auto* BadTriple : {"x86_64-unknown-foobar", "riscv64-pc-windows-msvc", "aarch64_be-apple-macosx"})
        {
            const auto Rejected = TargetSpecResolver::resolve({.Triple = BadTriple});
            ASSERT_FALSE(Rejected) << BadTriple;
            ink::test::expectDiagnostic(Rejected.error(), core::DiagnosticKind::DriverInvalidTargetSpec);
        }

        // AArch64 and RISC-V feature resolution and normalization work cleanly.
        const auto ArmRes = TargetSpecResolver::resolve({.Triple = "aarch64-unknown-linux-gnu", .Cpu = "generic", .MachineFeatures = {"+crc"}});
        ASSERT_TRUE(ArmRes);
        EXPECT_EQ(ArmRes->Target.arch(), target::TargetArch::AArch64);
        EXPECT_TRUE(std::ranges::contains(ArmRes->Target.enabledFeatures(), "crc"));

        const auto RiscVRes = TargetSpecResolver::resolve({.Triple = "riscv64-unknown-linux-gnu", .Cpu = "generic-rv64", .MachineFeatures = {"+c"}});
        ASSERT_TRUE(RiscVRes);
        EXPECT_EQ(RiscVRes->Target.arch(), target::TargetArch::RiscV64);
        EXPECT_TRUE(std::ranges::contains(RiscVRes->Target.enabledFeatures(), "c"));

        // ResponseFileExpander passthrough boundary overload protects value arguments like `-o @out.obj` while still expanding normal @response files.
        const std::filesystem::path TempDir = std::filesystem::temp_directory_path() / "ink_rsp_boundary_test";
        std::filesystem::create_directories(TempDir);
        const std::filesystem::path RspFile = TempDir / "args.rsp";
        {
            std::ofstream Out(RspFile, std::ios::binary);
            Out << "--emit=hir input.ink\n";
        }
        const std::vector<std::string> Raw = {"-o", "@out.obj", "@" + RspFile.filename().string()};
        const auto Expanded = ResponseFileExpander::expand(
            Raw,
            [](std::string_view Arg)
            {
                return Arg == "-o" || Arg == "--output";
            },
            ResponseFileExpander::DefaultMaxDepth, TempDir);
        std::error_code CleanErr;
        std::filesystem::remove_all(TempDir, CleanErr);
        ASSERT_TRUE(Expanded.has_value());
        ASSERT_EQ(Expanded->size(), 4U);
        EXPECT_EQ((*Expanded)[0], "-o");
        EXPECT_EQ((*Expanded)[1], "@out.obj");
        EXPECT_EQ((*Expanded)[2], "--emit=hir");
        EXPECT_EQ((*Expanded)[3], "input.ink");
    }
} // namespace ink::inkmeta::test
