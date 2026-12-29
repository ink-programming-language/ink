#ifndef INK_TOOLCHAIN_WORKSPACE_WORKSPACE_PATH_H
#define INK_TOOLCHAIN_WORKSPACE_WORKSPACE_PATH_H

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/driver/driver_options.h"

#include <algorithm>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

namespace ink::toolchain::workspace
{
    inline std::string toForwardSlashes(std::string Text)
    {
        std::replace(Text.begin(), Text.end(), '\\', '/');
        return Text;
    }

    inline std::string utf8Path(const std::filesystem::path& Path)
    {
        return toForwardSlashes(driver::pathToUtf8(Path));
    }

    // Validate paths from manifests, lockfiles, registry responses and caller options before touching the filesystem.
    template <core::DiagnosticKind Failure = core::DiagnosticKind::WorkspaceSourceDiscoveryFailed>
    std::expected<std::filesystem::path, core::Diagnostic> workspacePath(std::string_view Text, std::string_view Subject = "<invalid path>")
    {
        auto Native = core::pathFromUtf8(Text);
        INK_RETURN_UNEXPECTED_IF(!Native, core::makeDiagnostic<Failure>({}, std::string(Subject), "expected a UTF-8 path without embedded NUL"));
        return std::move(*Native);
    }

    inline std::expected<std::filesystem::path, core::Diagnostic> packageSourceRoot(std::string_view RootDir, std::string_view SourceRootRelPath)
    {
        INK_TRY_ASSIGN(auto Root, workspacePath(RootDir));
        if (SourceRootRelPath != ".")
        {
            INK_TRY_ASSIGN(const auto Relative, workspacePath(SourceRootRelPath));
            Root /= Relative;
        }
        return Root;
    }
} // namespace ink::toolchain::workspace

#endif
