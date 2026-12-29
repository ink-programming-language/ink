#include "ink/toolchain/ide/vfs.h"

#include "ink/core/support/native_path.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace ink::toolchain::ide
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string toUtf8Path(const fs::path& Path)
        {
            const auto U8 = Path.u8string();
            std::string Text(reinterpret_cast<const char*>(U8.data()), U8.size());
            std::replace(Text.begin(), Text.end(), '\\', '/');
            return Text;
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
        DocumentSnapshot Snap;
        Snap.Utf8Text = std::make_shared<const std::string>(std::move(*TextRes));
        Snap.FileRevision = 0U;
        Snap.DocumentVersion = std::nullopt;
        return Snap;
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
        std::error_code Ec;
        const auto Size = fs::file_size(Path, Ec);
        if (Ec)
        {
            return std::unexpected(Ec);
        }
        std::ifstream In(Path, std::ios::binary);
        if (!In.is_open())
        {
            return std::unexpected(std::make_error_code(std::errc::no_such_file_or_directory));
        }
        std::string Buffer(static_cast<std::size_t>(Size), '\0');
        if (Size > 0U)
        {
            In.read(Buffer.data(), static_cast<std::streamsize>(Size));
            if (!In.good() || static_cast<std::uintmax_t>(In.gcount()) != Size)
            {
                return std::unexpected(std::make_error_code(std::errc::io_error));
            }
        }
        return Buffer;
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
