#ifndef INK_TOOLCHAIN_MANAGER_PATHS_H
#define INK_TOOLCHAIN_MANAGER_PATHS_H

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include <algorithm>
#include <filesystem>

namespace ink::toolchain::manager
{
    std::expected<void, core::Diagnostic> atomicWriteText(const std::filesystem::path& Target, std::string_view Content, std::string_view Context);

    inline std::string toUtf8Path(const std::filesystem::path& Path)
    {
        const auto U8 = Path.u8string();
        std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
        std::replace(S.begin(), S.end(), '\\', '/');
        return S;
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

    inline std::expected<std::filesystem::path, core::Diagnostic> installDirectory(const ToolchainRegistry& Registry, std::string_view Toolchain)
    {
        INK_TRY_ASSIGN(const auto Home, managerPath(Registry.inkHomeDir()));
        INK_TRY_ASSIGN(const auto Name, managerPath(Toolchain, true));
        return Home / "toolchains" / Name;
    }

    inline std::expected<std::filesystem::path, core::Diagnostic> sysrootDirectory(const ToolchainRegistry& Registry, std::string_view Toolchain, std::string_view TargetTriple)
    {
        INK_TRY_ASSIGN(const auto Dir, installDirectory(Registry, Toolchain));
        INK_TRY_ASSIGN(const auto Triple, managerPath(TargetTriple, true));
        return Dir / "lib" / "ink" / "sysroot" / Triple;
    }
} // namespace ink::toolchain::manager

#endif
