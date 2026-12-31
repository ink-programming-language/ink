#include "ink/toolchain/ide/vfs.h"

#include "ink/core/support/file_io.h"
#include "ink/core/support/native_path.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace ink::toolchain::ide
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string toUtf8Path(const fs::path& Path)
        {
            return core::normalizeForwardSlashes(core::pathToUtf8(Path).value_or("<invalid path>"));
        }
    } // namespace

    std::string VirtualFileSystem::normalizePath(std::string_view RawPath)
    {
        if (RawPath.empty())
        {
            return {};
        }
        std::error_code Ec;
        const auto Native = core::pathFromUtf8(RawPath);
        if (!Native)
        {
            return {};
        }
        const auto& Raw = *Native;
        const fs::path Weak = fs::weakly_canonical(Raw, Ec);
        std::string Out = Ec ? toUtf8Path(Raw.lexically_normal()) : toUtf8Path(Weak);
#if defined(_WIN32)
        if (Out.size() >= 2U && Out[1] == ':' && Out[0] >= 'a' && Out[0] <= 'z')
        {
            Out[0] = static_cast<char>(Out[0] - ('a' - 'A'));
        }
#endif
        return Out;
    }

    std::expected<DocumentSnapshot, std::error_code> VirtualFileSystem::capture(std::string_view CanonicalPath) const
    {
        const std::string Key = normalizePath(CanonicalPath);
        if (Key.empty())
        {
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        }
        {
            std::shared_lock<std::shared_mutex> Lock(Mutex);
            if (const auto It = Overlays.find(Key); It != Overlays.end())
            {
                DocumentSnapshot Snap;
                Snap.Utf8Text = It->second.Text;
                Snap.FileRevision = It->second.Revision;
                Snap.DocumentVersion = It->second.DocumentVersion;
                return Snap;
            }
        }

        auto TextRes = readFile(Key);
        if (!TextRes)
        {
            return std::unexpected(TextRes.error());
        }
        const auto Digest = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(TextRes->data()), TextRes->size()));
        std::uint64_t FileRev = 0U;
        {
            std::shared_lock<std::shared_mutex> Lock(Mutex);
            if (const auto It = DiskRevisions.find(Key); It != DiskRevisions.end() && It->second.Digest == Digest)
            {
                FileRev = It->second.Revision;
            }
        }
        if (FileRev == 0U)
        {
            std::unique_lock<std::shared_mutex> Lock(Mutex);
            auto& Entry = DiskRevisions[Key];
            if (Entry.Revision == 0U || Entry.Digest != Digest)
            {
                Entry.Digest = Digest;
                Entry.Revision = ++RevisionCounter;
            }
            FileRev = Entry.Revision;
        }
        DocumentSnapshot Snap;
        Snap.Utf8Text = std::make_shared<const std::string>(std::move(*TextRes));
        Snap.FileRevision = FileRev;
        Snap.DocumentVersion = std::nullopt;
        return Snap;
    }

    std::optional<std::uint64_t> VirtualFileSystem::currentFileRevision(std::string_view CanonicalPath) const
    {
        const std::string Key = normalizePath(CanonicalPath);
        if (Key.empty())
        {
            return std::nullopt;
        }
        {
            std::shared_lock<std::shared_mutex> Lock(Mutex);
            if (const auto It = Overlays.find(Key); It != Overlays.end())
            {
                return It->second.Revision;
            }
        }
        auto Snap = capture(Key);
        if (!Snap)
        {
            return std::nullopt;
        }
        return Snap->FileRevision;
    }

    void VirtualFileSystem::setOverlay(std::string CanonicalPath, std::int64_t DocumentVersion, std::string Utf8Text)
    {
        const std::string Key = normalizePath(CanonicalPath);
        if (Key.empty())
        {
            return;
        }
        std::unique_lock<std::shared_mutex> Lock(Mutex);
        const std::uint64_t Rev = ++RevisionCounter;
        Overlays[Key] = OverlayEntry{std::make_shared<const std::string>(std::move(Utf8Text)), Rev, DocumentVersion};
    }

    void VirtualFileSystem::removeOverlay(std::string_view CanonicalPath)
    {
        const std::string Key = normalizePath(CanonicalPath);
        if (Key.empty())
        {
            return;
        }
        std::unique_lock<std::shared_mutex> Lock(Mutex);
        if (Overlays.erase(Key) > 0U)
        {
            ++RevisionCounter;
        }
    }

    std::expected<std::string, std::error_code> VirtualFileSystem::readFile(std::string_view CanonicalPath) const
    {
        const std::string Key = normalizePath(CanonicalPath);
        if (Key.empty())
        {
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        }
        {
            std::shared_lock<std::shared_mutex> Lock(Mutex);
            if (const auto It = Overlays.find(Key); It != Overlays.end() && It->second.Text != nullptr)
            {
                return *It->second.Text;
            }
        }

        const fs::path Path = core::validatedPath(Key);
        return core::readFileText(Path);
    }

    bool VirtualFileSystem::hasOverlay(std::string_view CanonicalPath) const noexcept
    {
        const std::string Key = normalizePath(CanonicalPath);
        std::shared_lock<std::shared_mutex> Lock(Mutex);
        return Overlays.contains(Key);
    }

    std::uint64_t VirtualFileSystem::globalRevision() const noexcept
    {
        std::shared_lock<std::shared_mutex> Lock(Mutex);
        return RevisionCounter;
    }
} // namespace ink::toolchain::ide
