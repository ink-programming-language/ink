#ifndef INK_CORE_SUPPORT_SUBPROCESS_H
#define INK_CORE_SUPPORT_SUBPROCESS_H

#include "ink/core/config.h"
#include "ink/core/support/cancellation.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::core
{
    struct SubprocessOptions
    {
            std::filesystem::path Executable;
            std::vector<std::string> Args;
            std::optional<std::filesystem::path> WorkingDirectory;
            std::vector<std::pair<std::string, std::optional<std::string>>> EnvOverrides;
            bool ResolveInPath = false;
            bool CaptureStdout = false;
            bool CaptureStderr = false;
            bool MergeStderrIntoStdout = false;
            bool NoWindow = false;
            bool CaptureExtraPipe = false;
            std::string ExtraPipeEnvVar;
            std::uint64_t TimeoutMillis = 0U; // 0 = no timeout on all platforms.
            CancellationToken Cancel;
    };

    struct SubprocessResult
    {
            bool SpawnFailed = false;
            bool TimedOut = false;
            bool Cancelled = false;
            bool TerminatedBySignal = false;
            int TerminationSignal = 0;
            int ExitCode = -1;
            std::string Stdout;
            std::string Stderr;
            std::vector<std::uint8_t> ExtraPipeBytes;
            std::string ErrorMessage;
    };

    SubprocessResult runSubprocess(const SubprocessOptions& Options);
    bool isPathInDirtyGitWorktree(const std::filesystem::path& TargetPath);
    // Batches `git status --porcelain` per enclosing repository root; returns the first dirty (or uncheckable) path.
    std::optional<std::filesystem::path> findDirtyPathInGitWorktrees(std::span<const std::filesystem::path> TargetPaths);
} // namespace ink::core

#endif
