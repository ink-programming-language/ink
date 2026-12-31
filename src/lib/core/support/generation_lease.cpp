#include "ink/core/support/generation_lease.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/file_lock.h"
#include "ink/core/support/native_path.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>

namespace ink::core
{
    namespace
    {
        namespace fs = std::filesystem;

        std::atomic<std::uint64_t> GenerationLeaseNonce{1U};

        std::string toLeaseUtf8Path(const fs::path& Path)
        {
            return normalizeForwardSlashes(pathToUtf8(Path).value_or("<invalid path>"));
        }

        Diagnostic makeLeaseError(std::string_view Context, std::string_view Description)
        {
            return makeDiagnostic<DiagnosticKind::ToolManagerOperationFailed>({}, std::string(Context), std::string(Description));
        }
    } // namespace

    struct SysrootGenerationLease::State
    {
            std::string GenDir;
            std::string GenId;
            fs::path LeaseFile;
            ScopedFileLock LeaseLock;
            bool Active = false;
    };

    SysrootGenerationLease::~SysrootGenerationLease()
    {
        release();
    }

    SysrootGenerationLease::SysrootGenerationLease(SysrootGenerationLease&& Other) noexcept = default;

    SysrootGenerationLease& SysrootGenerationLease::operator=(SysrootGenerationLease&& Other) noexcept
    {
        if (this != &Other)
        {
            release();
            Impl = std::move(Other.Impl);
        }
        return *this;
    }

    std::expected<SysrootGenerationLease, Diagnostic> SysrootGenerationLease::acquireForDirectory(const fs::path& TargetDir)
    {
        const std::string TargetTriple = toLeaseUtf8Path(TargetDir.filename());
        auto Lock = ScopedFileLock::acquireExclusive(TargetDir / ".sysroot.lock");
        if (!Lock)
        {
            return std::unexpected(makeLeaseError(TargetTriple, "failed acquiring sysroot lock"));
        }
        const fs::path CurPtr = TargetDir / "current.generation";
        auto CurText = readFileText(CurPtr);
        if (!CurText)
        {
            return std::unexpected(makeLeaseError(TargetTriple, "no active target sysroot generation"));
        }
        std::string GenId = *CurText;
        if (const auto Nl = GenId.find('\n'); Nl != std::string::npos)
        {
            GenId.resize(Nl);
        }
        while (!GenId.empty() && (GenId.back() == '\r' || GenId.back() == '\n' || GenId.back() == ' '))
        {
            GenId.pop_back();
        }
        if (!GenId.starts_with("gen_") || GenId.find_first_not_of("0123456789abcdefgn_") != std::string::npos)
        {
            return std::unexpected(makeLeaseError(TargetTriple, "invalid active sysroot generation selector"));
        }
        const fs::path GenDir = TargetDir / ".generations" / validatedPath(GenId);
        std::error_code Ec;
        if (GenId.empty() || !fs::is_directory(GenDir, Ec))
        {
            return std::unexpected(makeLeaseError(TargetTriple, "active sysroot generation directory '" + GenId + "' is missing"));
        }
        const fs::path LeasesDir = GenDir / ".leases";
        fs::create_directories(LeasesDir, Ec);
        const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path LeaseFile = LeasesDir / ("lease_" + std::to_string(currentProcessId()) + "_" + std::to_string(Stamp) + "_" + std::to_string(GenerationLeaseNonce.fetch_add(1U)) + ".lock");
        auto LeaseLock = ScopedFileLock::acquireExclusive(LeaseFile);
        if (!LeaseLock)
        {
            return std::unexpected(makeLeaseError(TargetTriple, "cannot acquire sysroot lease lock"));
        }
        SysrootGenerationLease Lease;
        Lease.Impl = std::make_unique<State>(State{toLeaseUtf8Path(GenDir), std::move(GenId), LeaseFile, std::move(*LeaseLock), true});
        return Lease;
    }

    std::string_view SysrootGenerationLease::generationDir() const noexcept
    {
        return Impl != nullptr ? std::string_view(Impl->GenDir) : std::string_view{};
    }

    std::string_view SysrootGenerationLease::generationId() const noexcept
    {
        return Impl != nullptr ? std::string_view(Impl->GenId) : std::string_view{};
    }

    bool SysrootGenerationLease::isActive() const noexcept
    {
        return Impl != nullptr && Impl->Active;
    }

    void SysrootGenerationLease::release() noexcept
    {
        if (Impl != nullptr && Impl->Active)
        {
            Impl->LeaseLock.release();
            std::error_code Ec;
            fs::remove(Impl->LeaseFile, Ec);
            Impl->Active = false;
        }
    }
} // namespace ink::core
