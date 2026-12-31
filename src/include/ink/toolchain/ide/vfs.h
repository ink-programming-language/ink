#ifndef INK_TOOLCHAIN_IDE_VFS_H
#define INK_TOOLCHAIN_IDE_VFS_H

#include "ink/core/support/sha256.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>

namespace ink::toolchain::ide
{
    struct DocumentSnapshot
    {
            std::shared_ptr<const std::string> Utf8Text;
            std::uint64_t FileRevision = 0;
            std::optional<std::int64_t> DocumentVersion;
    };

    class VirtualFileSystem final
    {
        public:
            std::expected<DocumentSnapshot, std::error_code> capture(std::string_view CanonicalPath) const;
            std::optional<std::uint64_t> currentFileRevision(std::string_view CanonicalPath) const;
            void setOverlay(std::string CanonicalPath, std::int64_t DocumentVersion, std::string Utf8Text);
            void removeOverlay(std::string_view CanonicalPath);
            std::expected<std::string, std::error_code> readFile(std::string_view CanonicalPath) const;
            bool hasOverlay(std::string_view CanonicalPath) const noexcept;
            std::uint64_t globalRevision() const noexcept;

            static std::string normalizePath(std::string_view RawPath);

        private:
            struct OverlayEntry
            {
                    std::shared_ptr<const std::string> Text;
                    std::uint64_t Revision = 0;
                    std::int64_t DocumentVersion = 0;
            };

            struct DiskRevisionEntry
            {
                    core::Sha256Digest Digest{};
                    std::uint64_t Revision = 0;
            };

            mutable std::shared_mutex Mutex;
            std::unordered_map<std::string, OverlayEntry> Overlays;
            mutable std::unordered_map<std::string, DiskRevisionEntry> DiskRevisions;
            mutable std::uint64_t RevisionCounter = 0;
    };
} // namespace ink::toolchain::ide

#endif
