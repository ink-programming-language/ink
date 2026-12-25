#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/diagnostic/diagnostic_builder.h"

#include <cstdlib>
#include <system_error>

namespace ink::toolchain::driver
{
    std::optional<std::string> readSysrootEnvironment()
    {
#if defined(_WIN32)
        wchar_t* Value = nullptr;
        std::size_t Len = 0U;
        if (_wdupenv_s(&Value, &Len, L"INK_SYSROOT") != 0 || Value == nullptr)
        {
            return std::nullopt;
        }
        auto Out = core::wideToUtf8(Value);
        std::free(Value);
        if (!Out || Out->empty())
        {
            return std::nullopt;
        }
        return std::move(*Out);
#else
        if (const char* Value = std::getenv("INK_SYSROOT"); Value != nullptr && *Value != '\0')
        {
            return std::string(Value);
        }
        return std::nullopt;
#endif
    }

    std::expected<ResolvedSysroot, core::Diagnostic> SysrootLocator::locate(const SysrootLocateOptions& Options)
    {
        std::filesystem::path Candidate;
        if (Options.ExplicitSysroot.has_value())
        {
            Candidate = *Options.ExplicitSysroot;
        }
        else if (Options.EnvInkSysroot.has_value() && !Options.EnvInkSysroot->empty())
        {
            Candidate = pathFromUtf8(*Options.EnvInkSysroot).value_or(std::filesystem::path{});
        }
        else if (Options.ExecutablePath.has_value() && !Options.ExecutablePath->empty())
        {
            const std::filesystem::path ExeDir = Options.ExecutablePath->parent_path();
            if (ExeDir.filename() == "bin")
            {
                Candidate = ExeDir.parent_path();
            }
            else
            {
                Candidate = ExeDir;
            }
            Candidate /= "lib/ink/sysroot";
        }
        else
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverSysrootNotFound>({}, "<sysroot>", "neither --sysroot, INK_SYSROOT, nor executable path was provided").build());
        }

        const auto Triple = pathFromUtf8(Options.NormalizedTriple.empty() ? TargetSpecResolver::hostDefaultTriple() : Options.NormalizedTriple);
        if (Candidate.empty() || !Triple || Triple->empty() || Triple->has_parent_path() || *Triple == "." || *Triple == ".." || Options.NormalizedTriple.find_first_of("/\\:") != std::string::npos)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverSysrootNotFound>({}, "<sysroot>", "invalid sysroot path or target triple").build());
        }
        std::error_code Ec;
        Candidate = std::filesystem::weakly_canonical(Candidate, Ec);
        if (Ec)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, "<sysroot>", "unable to normalize sysroot path"));
        }
        const bool RootExists = std::filesystem::exists(Candidate, Ec) && !Ec && std::filesystem::is_directory(Candidate, Ec) && !Ec;
        if ((Options.ExplicitSysroot.has_value() || (Options.EnvInkSysroot.has_value() && !Options.EnvInkSysroot->empty())) && !RootExists)
        {
            const char* Message = Options.ExplicitSysroot.has_value() ? "explicit --sysroot directory does not exist" : "INK_SYSROOT directory does not exist";
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverSysrootNotFound>({}, pathToUtf8(Candidate), Message).build());
        }

        const std::filesystem::path TargetLibDir = Candidate / *Triple;
        Ec.clear();
        const bool TargetLibExists = std::filesystem::exists(TargetLibDir, Ec) && !Ec && std::filesystem::is_directory(TargetLibDir, Ec) && !Ec;
        if (Options.RequireTargetLibDir && !TargetLibExists)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverSysrootNotFound>({}, pathToUtf8(TargetLibDir), "target sysroot library directory not found").build());
        }

        ResolvedSysroot Result;
        Result.RootDir = Candidate;
        Result.TargetLibDir = TargetLibDir;
        Result.Exists = RootExists;
        return Result;
    }
} // namespace ink::toolchain::driver
