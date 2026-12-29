#ifndef INK_SEMA_COMPTIME_SANDBOX_FILE_READER_H
#define INK_SEMA_COMPTIME_SANDBOX_FILE_READER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_session.h"

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    enum class FileReadKind : std::uint8_t
    {
        Utf8Text,
        RawBytes,
    };

    struct ExternalFileDepEntry
    {
            core::SourceId CallSource;
            ModuleId BaseModule;
            ModuleId ConsumingModule;
            std::string SourcePackage;
            std::string ExecutingPackage;
            PackageFilePermission SourceAccess;
            PackageFilePermission ExecutionAccess;
            FileReadKind ReadKind = FileReadKind::Utf8Text;
            std::string RawPath;
            // Lexical path relative to the source package resource root, before resolving symlinks.
            std::string BaseDirectory;
            std::string ResolvedCanonicalPath;
            bool ReadSucceeded = false;
            std::uint64_t ContentSize = 0;
            std::array<std::uint8_t, 32> ContentSha256{};
    };

    class SandboxFileReader final
    {
        public:
            explicit SandboxFileReader(SemaSession& Session);

            std::expected<std::optional<std::string>, core::Diagnostic> readUtf8File(std::string_view RawPath, ModuleId BaseModule, ModuleId ConsumingModule, core::SourceId CallSource, core::SourceRange CallSpan);
            std::expected<std::optional<std::uint32_t>, core::Diagnostic> readRawBytesBlob(std::string_view RawPath, ModuleId BaseModule, ModuleId ConsumingModule, core::SourceId CallSource, core::SourceRange CallSpan);
            bool replayDependency(const ExternalFileDepEntry& Old);
            bool dependencyUnchanged(ModuleId ConsumingModule, std::size_t Index);
            std::span<const ExternalFileDepEntry> recordedDeps(ModuleId ConsumingModule) const noexcept;

        private:
            struct ResolvedFileAccess
            {
                    ExternalFileDepEntry Entry;
                    std::filesystem::path TargetPath;
            };

            std::expected<ResolvedFileAccess, core::Diagnostic> resolveAndCheckAccess(std::string_view RawPath, FileReadKind Kind, ModuleId BaseModule, ModuleId ConsumingModule, core::SourceId CallSource, core::SourceRange CallSpan);
            std::expected<ResolvedFileAccess, core::Diagnostic> resolvePath(ExternalFileDepEntry Entry, std::optional<std::string_view> SourceFile, core::SourceRange CallSpan);
            bool matchesObservation(ResolvedFileAccess& Access, const ExternalFileDepEntry& Old);
            std::expected<std::optional<std::vector<std::uint8_t>>, core::Diagnostic> performRead(ResolvedFileAccess& Access, bool Record = true);
            void recordDep(ExternalFileDepEntry Entry);

            SemaSession& Session;
            std::unordered_map<std::uint32_t, std::vector<ExternalFileDepEntry>> DepsByModule;
    };
} // namespace ink::sema

#endif
