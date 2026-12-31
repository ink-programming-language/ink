#ifndef INK_TOOLCHAIN_MANAGER_PATHS_H
#define INK_TOOLCHAIN_MANAGER_PATHS_H

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace ink::toolchain::manager
{
    std::expected<void, core::Diagnostic> atomicWriteText(const std::filesystem::path& Target, std::string_view Content, std::string_view Context);

    inline std::string toUtf8Path(const std::filesystem::path& Path)
    {
        return core::normalizeForwardSlashes(core::pathToUtf8(Path).value_or("<invalid path>"));
    }

    inline core::Diagnostic makeMgrErr(std::string_view Context, std::string_view Desc)
    {
        return core::makeDiagnostic<core::DiagnosticKind::ToolManagerOperationFailed>({}, std::string(Context), std::string(Desc));
    }

    inline std::expected<std::filesystem::path, core::Diagnostic> managerPath(std::string_view Text, bool OneComponent = false)
    {
        auto Native = core::pathFromUtf8(Text);
        if (!Native || Native->empty() || (OneComponent && (Native->has_parent_path() || *Native == "." || *Native == ".." || Text.find_first_of("/\\:") != std::string_view::npos)))
        {
            return std::unexpected(makeMgrErr(Text, OneComponent ? "expected one nonempty directory name" : "invalid UTF-8 path"));
        }
        return std::move(*Native);
    }

    inline std::string canonicalToolchainDirName(std::string_view Toolchain)
    {
        const std::string HostSuffix = "-" + ToolchainRegistry::hostDefaultTriple();
        if (Toolchain.ends_with(HostSuffix))
        {
            return std::string(Toolchain);
        }
        return std::string(Toolchain) + HostSuffix;
    }

    inline std::expected<std::filesystem::path, core::Diagnostic> canonicalInstallDirectory(const ToolchainRegistry& Registry, std::string_view Toolchain)
    {
        INK_TRY_ASSIGN(const auto Home, managerPath(Registry.inkHomeDir()));
        INK_TRY_ASSIGN(const auto Name, managerPath(Toolchain, true));
        static_cast<void>(Name);
        INK_TRY_ASSIGN(const auto CanonName, managerPath(canonicalToolchainDirName(Toolchain), true));
        return Home / "toolchains" / CanonName;
    }

    inline std::expected<std::filesystem::path, core::Diagnostic> installDirectory(const ToolchainRegistry& Registry, std::string_view Toolchain)
    {
        INK_TRY_ASSIGN(const auto Home, managerPath(Registry.inkHomeDir()));
        INK_TRY_ASSIGN(const auto Name, managerPath(Toolchain, true));
        const std::filesystem::path Direct = Home / "toolchains" / Name;
        std::error_code Ec;
        if (std::filesystem::is_directory(Direct, Ec) && !Ec)
        {
            return Direct;
        }
        INK_TRY_ASSIGN(const auto CanonName, managerPath(canonicalToolchainDirName(Toolchain), true));
        const std::filesystem::path HostSuffixed = Home / "toolchains" / CanonName;
        Ec.clear();
        if (std::filesystem::is_directory(HostSuffixed, Ec) && !Ec)
        {
            return HostSuffixed;
        }
        return HostSuffixed;
    }

    inline std::expected<std::filesystem::path, core::Diagnostic> sysrootDirectory(const ToolchainRegistry& Registry, std::string_view Toolchain, std::string_view TargetTriple)
    {
        INK_TRY_ASSIGN(const auto Dir, installDirectory(Registry, Toolchain));
        INK_TRY_ASSIGN(const auto Triple, managerPath(TargetTriple, true));
        return Dir / "lib" / "ink" / "sysroot" / Triple;
    }

    inline std::vector<std::string> collectInstalledTargetTriples(const std::filesystem::path& ToolchainDir, bool IncludeDirectSysrootLayout)
    {
        namespace fs = std::filesystem;
        std::vector<std::string> Out;
        const fs::path SysrootRoot = ToolchainDir / "lib" / "ink" / "sysroot";
        std::error_code Ec;
        if (!fs::is_directory(SysrootRoot, Ec))
        {
            return Out;
        }
        for (const auto& Entry : fs::directory_iterator(SysrootRoot, Ec))
        {
            if (Ec || !Entry.is_directory())
            {
                continue;
            }
            const bool HasGeneration = fs::is_regular_file(Entry.path() / "current.generation", Ec);
            const bool HasDirectLayout = IncludeDirectSysrootLayout && (fs::exists(Entry.path() / "meta" / "std.builtin.inkmeta", Ec) || fs::exists(Entry.path() / "std.builtin.inkmeta", Ec));
            if (HasGeneration || HasDirectLayout)
            {
                Out.push_back(toUtf8Path(Entry.path().filename()));
            }
        }
        std::sort(Out.begin(), Out.end());
        return Out;
    }
} // namespace ink::toolchain::manager

#endif
