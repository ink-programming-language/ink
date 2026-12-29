#include "../diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/sha256.h"
#include "ink/toolchain/manager/sysroot_installer.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace mgr = ink::toolchain::manager;

    std::atomic<std::uint64_t> TempCounter{0U};

    struct ScopedTempDir
    {
            fs::path Root;

            ScopedTempDir()
            {
                std::error_code Ec;
                const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
                Root = fs::temp_directory_path(Ec) / ("ink_mgr_client_test_" + std::to_string(Stamp) + "_" + std::to_string(TempCounter.fetch_add(1U)));
                fs::create_directories(Root, Ec);
            }

            ~ScopedTempDir()
            {
                std::error_code Ec;
                fs::remove_all(Root, Ec);
            }
    };

    std::string utf8Path(const fs::path& P)
    {
        const auto U8 = P.u8string();
        std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
        std::replace(S.begin(), S.end(), '\\', '/');
        return S;
    }

    void writeText(const fs::path& P, std::string_view Content)
    {
        std::error_code Ec;
        fs::create_directories(P.parent_path(), Ec);
        std::ofstream Out(P, std::ios::binary | std::ios::trunc);
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
    }

    std::array<std::uint8_t, 32> computeDirSha256(const fs::path& Dir)
    {
        std::vector<std::string> Rels;
        std::error_code Ec;
        for (const auto& E : fs::recursive_directory_iterator(Dir, Ec))
        {
            if (E.is_regular_file())
            {
                Rels.push_back(utf8Path(fs::relative(E.path(), Dir, Ec)));
            }
        }
        std::sort(Rels.begin(), Rels.end());
        ink::core::Sha256Hasher H;
        const std::string_view Sep("\0", 1U);
        for (const std::string& Rel : Rels)
        {
            H.update(Rel);
            H.update(Sep);
            std::ifstream In(Dir / Rel, std::ios::binary);
            const std::string Bytes((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
            H.update(Bytes);
            H.update(Sep);
        }
        return H.finalize();
    }

    // Verifies ToolchainRegistry resolution precedence (env INK_TOOLCHAIN > nearest directory override > global default), strict first-hit failure without silent fallback, component add/remove/list, and tool binary lookup inside the selected toolchain only.
    TEST(ToolchainMgrClientTest, PrecedenceOverridesComponentsAndNoSilentFallback)
    {
        ScopedTempDir Tmp;
        const fs::path InkHome = Tmp.Root / "ink_home";
        const fs::path SrcV2 = Tmp.Root / "dist_v2";
        const fs::path SrcV3 = Tmp.Root / "dist_v3";
        const std::string ExeSuffix =
#if defined(_WIN32)
            ".exe";
#else
            "";
#endif
        writeText(SrcV2 / "toolchain-manifest.toml", "version = \"0.2.0\"\n");
        writeText(SrcV2 / "bin" / ("inkc" + ExeSuffix), "v2-inkc");
        writeText(SrcV3 / "toolchain-manifest.toml", "version = \"0.3.0\"\n");
        writeText(SrcV3 / "bin" / ("inkc" + ExeSuffix), "v3-inkc");
        writeText(SrcV3 / "bin" / ("ink-lsp" + ExeSuffix), "v3-lsp");

        mgr::ToolchainRegistry Reg(utf8Path(InkHome));
        const std::string ManV2 = "version = \"0.2.0\"\n";
        const auto ManV2Sha = ink::core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(ManV2.data()), ManV2.size()));
        ASSERT_TRUE(Reg.installToolchainFromDir("v2", utf8Path(SrcV2), std::span<const std::uint8_t, 32>(ManV2Sha)).has_value());
        ASSERT_TRUE(Reg.installToolchainFromDir("v3", utf8Path(SrcV3)).has_value());

        // Mismatched manifest SHA-256 fails with INK-L0010.
        std::array<std::uint8_t, 32> BadSha{};
        auto BadInst = Reg.installToolchainFromDir("v_bad", utf8Path(SrcV2), std::span<const std::uint8_t, 32>(BadSha));
        ASSERT_FALSE(BadInst.has_value());
        ink::test::expectDiagnostic(BadInst.error(), ink::core::DiagnosticKind::ToolManagerOperationFailed);

        ASSERT_TRUE(Reg.setDefault("v3").has_value());
        const fs::path ParentDir = Tmp.Root / "proj";
        const fs::path ChildDir = ParentDir / "sub";
        std::error_code Ec;
        fs::create_directories(ChildDir, Ec);

        // Parent overrides to installed v2; child overrides to missing v1.
        ASSERT_TRUE(Reg.setDirectoryOverride(utf8Path(ParentDir), "v2").has_value());
        ASSERT_TRUE(Reg.setDirectoryOverride(utf8Path(ChildDir), "v1").has_value());

        const auto Quoted = utf8Path(ParentDir / "a=b#c");
        ASSERT_TRUE(Reg.setDirectoryOverride(Quoted, "v3").has_value());
        ASSERT_TRUE(Reg.setDirectoryOverride(utf8Path(ChildDir), "v1").has_value());
        auto Selected = Reg.resolveActiveToolchain(Quoted, std::string_view(""));
        ASSERT_TRUE(Selected);
        EXPECT_EQ(Selected->ActiveToolchainName, "v3");
        ASSERT_TRUE(Reg.removeDirectoryOverride(Quoted));

        // 1. Explicit env selects v3 even from ChildDir!
        {
            auto Sel = Reg.resolveActiveToolchain(utf8Path(ChildDir), std::string_view("v3"));
            ASSERT_TRUE(Sel.has_value());
            EXPECT_EQ(Sel->ActiveToolchainName, "v3");
            EXPECT_EQ(Sel->Reason, "env:INK_TOOLCHAIN");
        }

        // 2. Without env, ChildDir hits missing v1 -> MUST fail with INK-L0010 without falling back to ParentDir's v2 or default v3!
        {
            auto Sel = Reg.resolveActiveToolchain(utf8Path(ChildDir), std::string_view(""));
            ASSERT_FALSE(Sel.has_value());
            EXPECT_EQ(Sel.error().Kind, ink::core::DiagnosticKind::ToolManagerOperationFailed);
        }

        // 3. Remove ChildDir override -> inherits ParentDir's v2!
        ASSERT_TRUE(Reg.removeDirectoryOverride(utf8Path(ChildDir)).has_value());
        {
            auto Sel = Reg.resolveActiveToolchain(utf8Path(ChildDir), std::string_view(""));
            ASSERT_TRUE(Sel.has_value());
            EXPECT_EQ(Sel->ActiveToolchainName, "v2");
            EXPECT_TRUE(Sel->Reason.starts_with("override:"));

            // v2 has inkc but NOT ink-lsp -> resolveToolBinary("ink-lsp") MUST fail (never fall back to v3!).
            EXPECT_TRUE(Reg.resolveToolBinary(utf8Path(ChildDir), "inkc", std::string_view("")).has_value());
            auto MissingLsp = Reg.resolveToolBinary(utf8Path(ChildDir), "ink-lsp", std::string_view(""));
            ASSERT_FALSE(MissingLsp.has_value());
            EXPECT_EQ(MissingLsp.error().Kind, ink::core::DiagnosticKind::ToolManagerOperationFailed);
        }

        // 4. Remove ParentDir override -> falls back to global default v3!
        ASSERT_TRUE(Reg.removeDirectoryOverride(utf8Path(ParentDir)).has_value());
        {
            auto Sel = Reg.resolveActiveToolchain(utf8Path(ChildDir), std::string_view(""));
            ASSERT_TRUE(Sel.has_value());
            EXPECT_EQ(Sel->ActiveToolchainName, "v3");
            EXPECT_EQ(Sel->Reason, "default");
            EXPECT_TRUE(Reg.resolveToolBinary(utf8Path(ChildDir), "ink-lsp", std::string_view("")).has_value());
        }

        // 5. Component add/list/remove on v2.
        EXPECT_FALSE(Reg.addComponent("v2", "ink-fmt").has_value());
        ASSERT_TRUE(Reg.addComponent("v2", "ink-fmt", utf8Path(SrcV3 / "bin" / ("ink-lsp" + ExeSuffix))).has_value());
        EXPECT_TRUE(Reg.resolveToolBinary(utf8Path(ChildDir), "ink-fmt", std::string_view("v2")).has_value());
        auto Comps = Reg.listComponents("v2");
        ASSERT_TRUE(Comps.has_value());
        EXPECT_TRUE(std::ranges::contains(*Comps, "ink-fmt"));
        ASSERT_TRUE(Reg.removeComponent("v2", "ink-fmt").has_value());
        Comps = Reg.listComponents("v2");
        ASSERT_TRUE(Comps.has_value());
        EXPECT_FALSE(std::ranges::contains(*Comps, "ink-fmt"));
    }

    // Parsing a damaged registry must fail before any override is written.
    TEST(ToolchainMgrClientTest, InvalidTomlIsNeverReplaced)
    {
        ScopedTempDir Tmp;
        const auto Path = Tmp.Root / "overrides.toml";
        constexpr std::string_view Broken = "[overrides]\n\"unfinished = 42";
        writeText(Path, std::string(Broken));
        mgr::ToolchainRegistry Reg(utf8Path(Tmp.Root));
        EXPECT_FALSE(Reg.setDirectoryOverride(utf8Path(Tmp.Root), "v2"));
        EXPECT_FALSE(Reg.listDirectoryOverrides());
        std::ifstream In(Path, std::ios::binary);
        const std::string Actual((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        EXPECT_EQ(Actual, Broken);
    }

    // Verifies SysrootInstaller SHA-256 verification, atomic generation switching, active SysrootGenerationLease pinning across concurrent update/removal, and GC reclaiming old generations only after the last reader lease releases.
    TEST(ToolchainMgrClientTest, SysrootInstallerVerificationGenerationSwitchAndLeasePinning)
    {
        ScopedTempDir Tmp;
        const fs::path InkHome = Tmp.Root / "ink_home";
        const fs::path TcSrc = Tmp.Root / "tc_src";
        writeText(TcSrc / "toolchain-manifest.toml", "version = \"0.1.0\"\n");

        mgr::ToolchainRegistry Reg(utf8Path(InkHome));
        ASSERT_TRUE(Reg.installToolchainFromDir("v1", utf8Path(TcSrc)).has_value());
        mgr::SysrootInstaller Installer(Reg);

        const fs::path SysGen1 = Tmp.Root / "sys_gen1";
        writeText(SysGen1 / "std.builtin.inkmeta", "meta-gen1");
        writeText(SysGen1 / "lib" / "libink_runtime.a", "rt-gen1");
        const auto Sha1 = computeDirSha256(SysGen1);

        // Wrong SHA-256 fails cleanly with INK-L0010.
        std::array<std::uint8_t, 32> WrongSha = Sha1;
        WrongSha[0] ^= 0xFFU;
        auto Bad = Installer.installTargetSysroot("v1", "riscv64-unknown-linux-gnu", utf8Path(SysGen1), WrongSha);
        ASSERT_FALSE(Bad.has_value());
        EXPECT_EQ(Bad.error().Kind, ink::core::DiagnosticKind::ToolManagerOperationFailed);

        // Valid install of Gen 1 succeeds.
        ASSERT_TRUE(Installer.installTargetSysroot("v1", "riscv64-unknown-linux-gnu", utf8Path(SysGen1), Sha1).has_value());
        auto Targets = Installer.listInstalledTargets("v1");
        ASSERT_TRUE(Targets.has_value());
        ASSERT_EQ(Targets->size(), 1U);
        EXPECT_EQ(Targets->front(), "riscv64-unknown-linux-gnu");

        // Acquire reader lease on Gen 1!
        auto Lease1 = mgr::SysrootGenerationLease::acquire(Reg, "v1", "riscv64-unknown-linux-gnu");
        ASSERT_TRUE(Lease1.has_value());
        const fs::path Gen1Dir = fs::path(std::string(Lease1->generationDir()));
        EXPECT_TRUE(fs::is_regular_file(Gen1Dir / "lib" / "libink_runtime.a"));

        // Install Gen 2 while Lease1 is active -> new readers get Gen 2, Gen 1 stays pinned!
        const fs::path SysGen2 = Tmp.Root / "sys_gen2";
        writeText(SysGen2 / "std.builtin.inkmeta", "meta-gen2");
        writeText(SysGen2 / "lib" / "libink_runtime.a", "rt-gen2");
        const auto Sha2 = computeDirSha256(SysGen2);
        ASSERT_TRUE(Installer.installTargetSysroot("v1", "riscv64-unknown-linux-gnu", utf8Path(SysGen2), Sha2).has_value());

        auto Lease2 = mgr::SysrootGenerationLease::acquire(Reg, "v1", "riscv64-unknown-linux-gnu");
        ASSERT_TRUE(Lease2.has_value());
        EXPECT_NE(Lease1->generationId(), Lease2->generationId());

        // GC while Lease1 is active must NOT delete Gen1Dir!
        auto Gc1 = Installer.gcUnreferencedGenerations("v1", "riscv64-unknown-linux-gnu");
        ASSERT_TRUE(Gc1.has_value());
        EXPECT_EQ(*Gc1, 0U);
        EXPECT_TRUE(fs::is_regular_file(Gen1Dir / "lib" / "libink_runtime.a"));

        // Release Lease1 -> GC reclaims Gen1Dir while Gen2 stays intact!
        Lease1->release();
        auto Gc2 = Installer.gcUnreferencedGenerations("v1", "riscv64-unknown-linux-gnu");
        ASSERT_TRUE(Gc2.has_value());
        EXPECT_EQ(*Gc2, 1U);
        EXPECT_FALSE(fs::exists(Gen1Dir));

        // Remove target while Lease2 is active -> new acquire fails, Lease2's Gen2 remains readable until released!
        const fs::path Gen2Dir = fs::path(std::string(Lease2->generationDir()));
        ASSERT_TRUE(Installer.removeTargetSysroot("v1", "riscv64-unknown-linux-gnu").has_value());
        EXPECT_FALSE(mgr::SysrootGenerationLease::acquire(Reg, "v1", "riscv64-unknown-linux-gnu").has_value());
        EXPECT_TRUE(fs::is_regular_file(Gen2Dir / "lib" / "libink_runtime.a"));

        Lease2->release();
        auto Gc3 = Installer.gcUnreferencedGenerations("v1", "riscv64-unknown-linux-gnu");
        ASSERT_TRUE(Gc3.has_value());
        EXPECT_EQ(*Gc3, 1U);
        EXPECT_FALSE(fs::exists(Gen2Dir));
    }
} // namespace
