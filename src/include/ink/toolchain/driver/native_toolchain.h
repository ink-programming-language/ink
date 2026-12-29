#ifndef INK_TOOLCHAIN_DRIVER_NATIVE_TOOLCHAIN_H
#define INK_TOOLCHAIN_DRIVER_NATIVE_TOOLCHAIN_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/toolchain/driver/driver_options.h"

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::toolchain::driver
{
    enum class NativeToolchainUse
    {
        BuildRuntime,
        LinkExecutable,
        LinkDynamicLibrary,
        Run,
    };

    struct ResolvedNativeToolchain
    {
            ResolvedTargetSpec Target;
            NativeToolchainUse Use = NativeToolchainUse::LinkExecutable;
            std::string Source;
            std::vector<std::pair<std::string, std::string>> ToolVersions;
            std::string SdkRoot;
            std::string CCompiler;
            std::vector<std::string> CArgs;
            std::string Archiver;
            std::optional<std::string> ArchiveIndexer;
            bool RequiresPic = false;
            std::string Linker;
            std::string LinkerFlavor; // "coff" | "elf" | "darwin" | "cc"
            std::vector<std::string> LinkArgs;
            std::vector<std::string> LibrarySearchDirs;
            std::vector<std::string> CrtBefore;
            std::vector<std::string> CrtAfter;
            std::optional<std::string> Dsymutil;
            std::optional<std::string> Runner;
    };

    class NativeToolchainResolver final
    {
        public:
            static std::expected<ResolvedNativeToolchain, core::Diagnostic> resolve(const ResolvedTargetSpec& Target, const std::optional<std::string>& NativeToolchainPath, NativeToolchainUse Use, std::string_view LinkerChoice = "lld", const std::optional<std::filesystem::path>& ExecutablePath = std::nullopt);
            static std::expected<std::filesystem::path, core::Diagnostic> locateLldWorker(const std::optional<std::filesystem::path>& ExecutablePath = std::nullopt);
    };
} // namespace ink::toolchain::driver

#endif
