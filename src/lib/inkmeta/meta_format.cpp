#include "ink/inkmeta/meta_format.h"

#include "ink/core/config.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/unicode.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>

#if INK_PLATFORM_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ink::inkmeta
{
    namespace
    {
        std::atomic<std::uint64_t> TempCounter{1U};

        MetaError makeIoError(MetaIoStage Stage, std::string_view Path, std::string Message, std::error_code NativeError = {})
        {
            MetaError Error;
            Error.Kind = MetaErrorKind::Io;
            Error.IoStage = Stage;
            Error.ArtifactPath = std::string(Path);
            Error.Message = std::move(Message);
            Error.NativeError = NativeError;
            return Error;
        }

        MetaError makeCapacityError(std::string_view Path, std::string Message)
        {
            MetaError Error;
            Error.Kind = MetaErrorKind::CapacityExceeded;
            Error.ArtifactPath = std::string(Path);
            Error.Message = std::move(Message);
            return Error;
        }

        class MemoryFrozenBytes final : public FrozenBytes
        {
            public:
                explicit MemoryFrozenBytes(std::shared_ptr<const std::vector<std::uint8_t>> Storage) noexcept
                    : Storage(std::move(Storage))
                {
                }

                std::uint64_t size() const noexcept override
                {
                    return Storage ? static_cast<std::uint64_t>(Storage->size()) : 0ULL;
                }

                std::expected<void, MetaError> read(std::uint64_t Offset, std::span<std::uint8_t> Destination) const override
                {
                    const std::uint64_t Total = size();
                    if (Offset > Total || Destination.size() > Total - Offset)
                    {
                        return std::unexpected(makeIoError(MetaIoStage::Read, {}, "out-of-bounds read on frozen memory buffer"));
                    }
                    if (!Destination.empty())
                    {
                        std::memcpy(Destination.data(), Storage->data() + static_cast<std::size_t>(Offset), Destination.size());
                    }
                    return {};
                }

            private:
                std::shared_ptr<const std::vector<std::uint8_t>> Storage;
        };

        class SegmentedFrozenBytes final : public FrozenBytes
        {
            public:
                explicit SegmentedFrozenBytes(std::vector<FrozenByteView> Parts)
                {
                    Segments.reserve(Parts.size());
                    Offsets.reserve(Parts.size());
                    std::uint64_t Running = 0ULL;
                    for (auto& Part : Parts)
                    {
                        if (!Part || Part->size() == 0ULL)
                        {
                            continue;
                        }
                        Offsets.push_back(Running);
                        Running += Part->size();
                        Segments.push_back(std::move(Part));
                    }
                    TotalSize = Running;
                }

                std::uint64_t size() const noexcept override
                {
                    return TotalSize;
                }

                std::expected<void, MetaError> read(std::uint64_t Offset, std::span<std::uint8_t> Destination) const override
                {
                    if (Offset > TotalSize || Destination.size() > TotalSize - Offset)
                    {
                        return std::unexpected(makeIoError(MetaIoStage::Read, {}, "out-of-bounds read on segmented frozen buffer"));
                    }
                    if (Destination.empty())
                    {
                        return {};
                    }
                    const auto Upper = std::upper_bound(Offsets.begin(), Offsets.end(), Offset);
                    std::size_t SegIndex = static_cast<std::size_t>(std::distance(Offsets.begin(), Upper)) - 1U;
                    std::uint64_t Cursor = Offset;
                    std::size_t Written = 0U;
                    while (Written < Destination.size())
                    {
                        const std::uint64_t SegStart = Offsets[SegIndex];
                        const std::uint64_t SegSize = Segments[SegIndex]->size();
                        const std::uint64_t LocalOffset = Cursor - SegStart;
                        const std::uint64_t Available = SegSize - LocalOffset;
                        const std::size_t Chunk = static_cast<std::size_t>(std::min<std::uint64_t>(Available, Destination.size() - Written));
                        auto Status = Segments[SegIndex]->read(LocalOffset, Destination.subspan(Written, Chunk));
                        if (!Status)
                        {
                            return Status;
                        }
                        Written += Chunk;
                        Cursor += Chunk;
                        ++SegIndex;
                    }
                    return {};
                }

            private:
                std::vector<FrozenByteView> Segments;
                std::vector<std::uint64_t> Offsets;
                std::uint64_t TotalSize = 0ULL;
        };

        class SubrangeFrozenBytes final : public FrozenBytes
        {
            public:
                SubrangeFrozenBytes(FrozenByteView Base, std::uint64_t StartOffset, std::uint64_t Length) noexcept
                    : Base(std::move(Base)),
                      StartOffset(StartOffset),
                      Length(Length)
                {
                }

                std::uint64_t size() const noexcept override
                {
                    return Length;
                }

                std::expected<void, MetaError> read(std::uint64_t Offset, std::span<std::uint8_t> Destination) const override
                {
                    if (!Base || Offset > Length || Destination.size() > Length - Offset)
                    {
                        return std::unexpected(makeIoError(MetaIoStage::Read, {}, "out-of-bounds read on frozen subrange"));
                    }
                    if (Destination.empty())
                    {
                        return {};
                    }
                    return Base->read(StartOffset + Offset, Destination);
                }

            private:
                FrozenByteView Base;
                std::uint64_t StartOffset = 0ULL;
                std::uint64_t Length = 0ULL;
        };

#if INK_PLATFORM_WINDOWS
        class WindowsFileFrozenBytes final : public FrozenBytes
        {
            public:
                WindowsFileFrozenBytes(HANDLE Handle, std::uint64_t FileSize, std::string Path) noexcept
                    : FileHandle(Handle),
                      FileSize(FileSize),
                      Path(std::move(Path))
                {
                }

                ~WindowsFileFrozenBytes() override
                {
                    if (FileHandle != INVALID_HANDLE_VALUE)
                    {
                        CloseHandle(FileHandle);
                    }
                }

                std::uint64_t size() const noexcept override
                {
                    return FileSize;
                }

                std::expected<void, MetaError> read(std::uint64_t Offset, std::span<std::uint8_t> Destination) const override
                {
                    if (Offset > FileSize || Destination.size() > FileSize - Offset)
                    {
                        return std::unexpected(makeIoError(MetaIoStage::Read, Path, "out-of-bounds file read"));
                    }
                    if (Destination.empty())
                    {
                        return {};
                    }
                    std::lock_guard<std::mutex> Lock(IoMutex);
                    LARGE_INTEGER Position{};
                    Position.QuadPart = static_cast<LONGLONG>(Offset);
                    if (!SetFilePointerEx(FileHandle, Position, nullptr, FILE_BEGIN))
                    {
                        const DWORD LastErr = GetLastError();
                        return std::unexpected(makeIoError(MetaIoStage::Read, Path, "failed to seek in '.inkmeta' file", std::error_code(static_cast<int>(LastErr), std::system_category())));
                    }
                    std::size_t TotalRead = 0U;
                    while (TotalRead < Destination.size())
                    {
                        const std::size_t Remaining = Destination.size() - TotalRead;
                        const DWORD Request = static_cast<DWORD>(std::min<std::size_t>(Remaining, 16U * 1024U * 1024U));
                        DWORD Got = 0U;
                        if (!ReadFile(FileHandle, Destination.data() + TotalRead, Request, &Got, nullptr))
                        {
                            const DWORD LastErr = GetLastError();
                            return std::unexpected(makeIoError(MetaIoStage::Read, Path, "failed to read '.inkmeta' file", std::error_code(static_cast<int>(LastErr), std::system_category())));
                        }
                        if (Got == 0U)
                        {
                            return std::unexpected(makeIoError(MetaIoStage::Read, Path, "unexpected EOF while reading '.inkmeta' file"));
                        }
                        TotalRead += Got;
                    }
                    return {};
                }

            private:
                HANDLE FileHandle = INVALID_HANDLE_VALUE;
                std::uint64_t FileSize = 0ULL;
                std::string Path;
                mutable std::mutex IoMutex;
        };
#else
        class PosixFileFrozenBytes final : public FrozenBytes
        {
            public:
                PosixFileFrozenBytes(int Fd, std::uint64_t FileSize, std::string Path) noexcept
                    : FileDescriptor(Fd),
                      FileSize(FileSize),
                      Path(std::move(Path))
                {
                }

                ~PosixFileFrozenBytes() override
                {
                    if (FileDescriptor >= 0)
                    {
                        ::close(FileDescriptor);
                    }
                }

                std::uint64_t size() const noexcept override
                {
                    return FileSize;
                }

                std::expected<void, MetaError> read(std::uint64_t Offset, std::span<std::uint8_t> Destination) const override
                {
                    if (Offset > FileSize || Destination.size() > FileSize - Offset)
                    {
                        return std::unexpected(makeIoError(MetaIoStage::Read, Path, "out-of-bounds file read"));
                    }
                    std::size_t TotalRead = 0U;
                    while (TotalRead < Destination.size())
                    {
                        const ssize_t Got = ::pread(FileDescriptor, Destination.data() + TotalRead, Destination.size() - TotalRead, static_cast<off_t>(Offset + TotalRead));
                        if (Got < 0)
                        {
                            if (errno == EINTR)
                            {
                                continue;
                            }
                            return std::unexpected(makeIoError(MetaIoStage::Read, Path, "failed to read '.inkmeta' file", std::error_code(errno, std::generic_category())));
                        }
                        if (Got == 0)
                        {
                            return std::unexpected(makeIoError(MetaIoStage::Read, Path, "unexpected EOF while reading '.inkmeta' file"));
                        }
                        TotalRead += static_cast<std::size_t>(Got);
                    }
                    return {};
                }

            private:
                int FileDescriptor = -1;
                std::uint64_t FileSize = 0ULL;
                std::string Path;
        };
#endif

        std::expected<std::filesystem::path, MetaError> utf8ToPath(std::string_view Text, MetaIoStage Stage)
        {
            auto Parsed = core::pathFromUtf8(Text);
            if (!Parsed)
            {
                return std::unexpected(makeIoError(Stage, Text, "invalid UTF-8 file path"));
            }
            return std::move(*Parsed);
        }

        std::string pathToUtf8(const std::filesystem::path& Path)
        {
            return core::pathToUtf8(Path).value_or("<invalid path>");
        }
    } // namespace

    FrozenByteView makeMemoryFrozenBytes(std::vector<std::uint8_t> Bytes)
    {
        return std::make_shared<MemoryFrozenBytes>(std::make_shared<std::vector<std::uint8_t>>(std::move(Bytes)));
    }

    FrozenByteView makeMemoryFrozenBytes(std::shared_ptr<const std::vector<std::uint8_t>> Bytes)
    {
        return std::make_shared<MemoryFrozenBytes>(std::move(Bytes));
    }

    FrozenByteView makeSegmentedFrozenBytes(std::vector<FrozenByteView> Segments)
    {
        return std::make_shared<SegmentedFrozenBytes>(std::move(Segments));
    }

    FrozenByteView makeSubrangeFrozenBytes(FrozenByteView Base, std::uint64_t Offset, std::uint64_t Length)
    {
        return std::make_shared<SubrangeFrozenBytes>(std::move(Base), Offset, Length);
    }

    std::expected<FrozenByteView, MetaError> openFileFrozenBytes(std::string_view FilePath)
    {
        auto NativePathRes = utf8ToPath(FilePath, MetaIoStage::OpenInput);
        if (!NativePathRes)
        {
            return std::unexpected(std::move(NativePathRes.error()));
        }
        const std::filesystem::path& NativePath = *NativePathRes;
#if INK_PLATFORM_WINDOWS
        const std::wstring WidePath = NativePath.native();
        HANDLE Handle = CreateFileW(WidePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (Handle == INVALID_HANDLE_VALUE)
        {
            const DWORD LastErr = GetLastError();
            return std::unexpected(makeIoError(MetaIoStage::OpenInput, FilePath, "failed to open file", std::error_code(static_cast<int>(LastErr), std::system_category())));
        }
        LARGE_INTEGER FileSize{};
        if (!GetFileSizeEx(Handle, &FileSize) || FileSize.QuadPart < 0)
        {
            const DWORD LastErr = GetLastError();
            CloseHandle(Handle);
            return std::unexpected(makeIoError(MetaIoStage::OpenInput, FilePath, "failed to query file size", std::error_code(static_cast<int>(LastErr), std::system_category())));
        }
        return std::make_shared<WindowsFileFrozenBytes>(Handle, static_cast<std::uint64_t>(FileSize.QuadPart), std::string(FilePath));
#else
        const int Fd = ::open(NativePath.c_str(), O_RDONLY);
        if (Fd < 0)
        {
            return std::unexpected(makeIoError(MetaIoStage::OpenInput, FilePath, "failed to open file", std::error_code(errno, std::generic_category())));
        }
        struct stat StatBuf{};
        if (::fstat(Fd, &StatBuf) != 0 || StatBuf.st_size < 0)
        {
            const int SavedErr = errno;
            ::close(Fd);
            return std::unexpected(makeIoError(MetaIoStage::OpenInput, FilePath, "failed to stat file", std::error_code(SavedErr, std::generic_category())));
        }
        return std::make_shared<PosixFileFrozenBytes>(Fd, static_cast<std::uint64_t>(StatBuf.st_size), std::string(FilePath));
#endif
    }

    std::expected<std::vector<std::uint8_t>, MetaError> readAllFrozenBytes(const FrozenBytes& View, std::size_t MaxBytes)
    {
        const std::uint64_t Total = View.size();
        if (Total > static_cast<std::uint64_t>(MaxBytes) || Total > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
        {
            return std::unexpected(makeIoError(MetaIoStage::Read, {}, "frozen byte view exceeds host contiguous read capacity (" + std::to_string(Total) + " > " + std::to_string(MaxBytes) + ")"));
        }
        std::vector<std::uint8_t> Out(static_cast<std::size_t>(Total));
        if (!Out.empty())
        {
            auto Status = View.read(0ULL, Out);
            if (!Status)
            {
                return std::unexpected(std::move(Status.error()));
            }
        }
        return Out;
    }

    std::expected<core::Sha256Digest, MetaError> hashFrozenBytes(const FrozenBytes& View)
    {
        core::Sha256Hasher Hasher;
        std::array<std::uint8_t, 65536U> Window{};
        std::uint64_t Offset = 0ULL;
        const std::uint64_t Total = View.size();
        while (Offset < Total)
        {
            const std::size_t Chunk = static_cast<std::size_t>(std::min<std::uint64_t>(Window.size(), Total - Offset));
            auto Status = View.read(Offset, std::span<std::uint8_t>(Window.data(), Chunk));
            if (!Status)
            {
                return std::unexpected(std::move(Status.error()));
            }
            Hasher.update(std::span<const std::uint8_t>(Window.data(), Chunk));
            Offset += Chunk;
        }
        return Hasher.finalize();
    }

    std::expected<void, MetaError> writeFrozenBytesAtomically(const FrozenBytes& View, std::string_view FinalPath)
    {
        auto DestPathRes = utf8ToPath(FinalPath, MetaIoStage::ReserveOutput);
        if (!DestPathRes)
        {
            return std::unexpected(std::move(DestPathRes.error()));
        }
        const std::filesystem::path& DestPath = *DestPathRes;
        const std::filesystem::path ParentDir = DestPath.has_parent_path() ? DestPath.parent_path() : std::filesystem::path(".");
        std::error_code DirEc;
        std::filesystem::create_directories(ParentDir, DirEc);
        if (DirEc)
        {
            return std::unexpected(makeIoError(MetaIoStage::ReserveOutput, FinalPath, "failed to create parent directory: " + DirEc.message(), DirEc));
        }

        const std::uint64_t Seq = TempCounter.fetch_add(1U, std::memory_order_relaxed);
        const std::uint64_t Pid = static_cast<std::uint64_t>(core::currentProcessId());
        auto TempLeaf = utf8ToPath(pathToUtf8(DestPath.filename()) + ".tmp." + std::to_string(Pid) + "." + std::to_string(Seq), MetaIoStage::ReserveOutput);
        if (!TempLeaf)
        {
            return std::unexpected(std::move(TempLeaf.error()));
        }
        const std::filesystem::path TempPath = ParentDir / *TempLeaf;
        const std::string TempUtf8 = pathToUtf8(TempPath);

        const auto CleanupTemp = [&]() noexcept
        {
            std::error_code Ignored;
            std::filesystem::remove(TempPath, Ignored);
        };

#if INK_PLATFORM_WINDOWS
        HANDLE Handle = CreateFileW(TempPath.native().c_str(), GENERIC_WRITE, 0U, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (Handle == INVALID_HANDLE_VALUE)
        {
            const DWORD LastErr = GetLastError();
            return std::unexpected(makeIoError(MetaIoStage::ReserveOutput, TempUtf8, "failed to create temporary file", std::error_code(static_cast<int>(LastErr), std::system_category())));
        }
        std::array<std::uint8_t, 65536U> Window{};
        std::uint64_t Offset = 0ULL;
        const std::uint64_t Total = View.size();
        while (Offset < Total)
        {
            const std::size_t Chunk = static_cast<std::size_t>(std::min<std::uint64_t>(Window.size(), Total - Offset));
            auto ReadStatus = View.read(Offset, std::span<std::uint8_t>(Window.data(), Chunk));
            if (!ReadStatus)
            {
                CloseHandle(Handle);
                CleanupTemp();
                return ReadStatus;
            }
            std::size_t WrittenTotal = 0U;
            while (WrittenTotal < Chunk)
            {
                DWORD Written = 0U;
                if (!WriteFile(Handle, Window.data() + WrittenTotal, static_cast<DWORD>(Chunk - WrittenTotal), &Written, nullptr))
                {
                    const DWORD LastErr = GetLastError();
                    CloseHandle(Handle);
                    CleanupTemp();
                    return std::unexpected(makeIoError(MetaIoStage::Write, TempUtf8, "failed to write temporary file", std::error_code(static_cast<int>(LastErr), std::system_category())));
                }
                WrittenTotal += Written;
            }
            Offset += Chunk;
        }
        if (!FlushFileBuffers(Handle))
        {
            const DWORD LastErr = GetLastError();
            CloseHandle(Handle);
            CleanupTemp();
            return std::unexpected(makeIoError(MetaIoStage::Flush, TempUtf8, "failed to flush temporary file", std::error_code(static_cast<int>(LastErr), std::system_category())));
        }
        CloseHandle(Handle);

        std::error_code ReplaceEc;
        if (!core::atomicReplaceFile(TempPath, DestPath, ReplaceEc))
        {
            CleanupTemp();
            return std::unexpected(makeIoError(MetaIoStage::Replace, FinalPath, "failed to atomically replace output file", ReplaceEc));
        }
        return {};
#else
        const int Fd = ::open(TempPath.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (Fd < 0)
        {
            return std::unexpected(makeIoError(MetaIoStage::ReserveOutput, TempUtf8, "failed to create temporary file", std::error_code(errno, std::generic_category())));
        }
        std::array<std::uint8_t, 65536U> Window{};
        std::uint64_t Offset = 0ULL;
        const std::uint64_t Total = View.size();
        while (Offset < Total)
        {
            const std::size_t Chunk = static_cast<std::size_t>(std::min<std::uint64_t>(Window.size(), Total - Offset));
            auto ReadStatus = View.read(Offset, std::span<std::uint8_t>(Window.data(), Chunk));
            if (!ReadStatus)
            {
                ::close(Fd);
                CleanupTemp();
                return ReadStatus;
            }
            std::size_t WrittenTotal = 0U;
            while (WrittenTotal < Chunk)
            {
                const ssize_t Written = ::write(Fd, Window.data() + WrittenTotal, Chunk - WrittenTotal);
                if (Written < 0)
                {
                    if (errno == EINTR)
                    {
                        continue;
                    }
                    const int SavedErr = errno;
                    ::close(Fd);
                    CleanupTemp();
                    return std::unexpected(makeIoError(MetaIoStage::Write, TempUtf8, "failed to write temporary file", std::error_code(SavedErr, std::generic_category())));
                }
                WrittenTotal += static_cast<std::size_t>(Written);
            }
            Offset += Chunk;
        }
        if (::fsync(Fd) != 0)
        {
            const int SavedErr = errno;
            ::close(Fd);
            CleanupTemp();
            return std::unexpected(makeIoError(MetaIoStage::Flush, TempUtf8, "failed to flush temporary file", std::error_code(SavedErr, std::generic_category())));
        }
        ::close(Fd);
        if (::rename(TempPath.c_str(), DestPath.c_str()) != 0)
        {
            const int SavedErr = errno;
            CleanupTemp();
            return std::unexpected(makeIoError(MetaIoStage::Replace, FinalPath, "failed to atomically replace output file", std::error_code(SavedErr, std::generic_category())));
        }
        return {};
#endif
    }

    bool isValidUtf8Bytes(std::span<const std::uint8_t> Data) noexcept
    {
        const std::string_view Text(reinterpret_cast<const char*>(Data.data()), Data.size());
        std::size_t Offset = 0U;
        while (Offset < Text.size())
        {
            const auto Decoded = core::decodeUtf8(Text, Offset);
            INK_RETURN_IF(!Decoded.Valid || Decoded.Length == 0U, false);
            Offset += Decoded.Length;
        }
        return true;
    }

    core::Diagnostic metaErrorToDiagnostic(const MetaError& Error, std::string_view PackageContext, MetaIoDeliveryContext IoContext)
    {
        const std::string Target = Error.ArtifactPath.empty() ? std::string(PackageContext) : Error.ArtifactPath;
        const std::string PkgOrTarget = PackageContext.empty() ? Target : std::string(PackageContext);
        switch (Error.Kind)
        {
        case MetaErrorKind::Io:
            {
                if (IoContext == MetaIoDeliveryContext::WorkspaceCache)
                {
                    return core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, Target, Error.Message);
                }
                const bool IsWriteStage = Error.IoStage.has_value() && (*Error.IoStage == MetaIoStage::Write || *Error.IoStage == MetaIoStage::Flush || *Error.IoStage == MetaIoStage::Replace || *Error.IoStage == MetaIoStage::ReserveOutput || *Error.IoStage == MetaIoStage::AcquirePublicationLock || *Error.IoStage == MetaIoStage::Reclaim);
                if (IoContext == MetaIoDeliveryContext::Publication || IsWriteStage)
                {
                    return core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Target, Error.Message);
                }
                return core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, Target, Error.Message);
            }
        case MetaErrorKind::ContainerCorrupted:
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Target, Error.Message);
        case MetaErrorKind::InvalidRecordPayload:
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, PkgOrTarget, Error.Message);
        case MetaErrorKind::IncompatibleDependency:
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgOrTarget, Error.Message);
        case MetaErrorKind::CapacityExceeded:
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaCapacityExceeded>({}, Target, Error.Message);
        }
        return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Target, Error.Message);
    }

    std::size_t encodedUleb128Size(std::uint64_t Value) noexcept
    {
        std::size_t Count = 1U;
        while (Value >= 0x80ULL)
        {
            Value >>= 7U;
            ++Count;
        }
        return Count;
    }

    std::size_t encodedSleb128Size(std::int64_t Value) noexcept
    {
        std::size_t Count = 0U;
        bool More = true;
        while (More)
        {
            const std::uint8_t Byte = static_cast<std::uint8_t>(Value & 0x7F);
            Value >>= 7;
            const bool SignBitSet = (Byte & 0x40U) != 0U;
            if ((Value == 0 && !SignBitSet) || (Value == -1 && SignBitSet))
            {
                More = false;
            }
            ++Count;
        }
        return Count;
    }

    void RecordPayloadWriter::writeBool(bool Value)
    {
        Buffer.push_back(Value ? 1U : 0U);
    }

    void RecordPayloadWriter::writeU8(std::uint8_t Value)
    {
        Buffer.push_back(Value);
    }

    void RecordPayloadWriter::writeU16LE(std::uint16_t Value)
    {
        const auto Bytes = core::littleEndianBytes(Value);
        Buffer.insert(Buffer.end(), Bytes.begin(), Bytes.end());
    }

    void RecordPayloadWriter::writeU32LE(std::uint32_t Value)
    {
        const auto Bytes = core::littleEndianBytes(Value);
        Buffer.insert(Buffer.end(), Bytes.begin(), Bytes.end());
    }

    void RecordPayloadWriter::writeU64LE(std::uint64_t Value)
    {
        const auto Bytes = core::littleEndianBytes(Value);
        Buffer.insert(Buffer.end(), Bytes.begin(), Bytes.end());
    }

    void RecordPayloadWriter::writeULEB128(std::uint64_t Value)
    {
        core::appendLeb128(Buffer, Value);
    }

    void RecordPayloadWriter::writeULEB32(std::uint32_t Value)
    {
        core::appendLeb128(Buffer, Value);
    }

    void RecordPayloadWriter::writeSLEB128(std::int64_t Value)
    {
        bool More = true;
        while (More)
        {
            std::uint8_t Byte = static_cast<std::uint8_t>(Value & 0x7F);
            Value >>= 7;
            const bool SignBitSet = (Byte & 0x40U) != 0U;
            if ((Value == 0 && !SignBitSet) || (Value == -1 && SignBitSet))
            {
                More = false;
            }
            else
            {
                Byte |= 0x80U;
            }
            Buffer.push_back(Byte);
        }
    }

    void RecordPayloadWriter::writeLocalRef(LocalRef Ref)
    {
        writeU16LE(static_cast<std::uint16_t>(Ref.SectionKind));
        writeU32LE(Ref.RecordIndex);
    }

    void RecordPayloadWriter::writeUuid(std::span<const std::uint8_t, 16> Uuid)
    {
        Buffer.insert(Buffer.end(), Uuid.begin(), Uuid.end());
    }

    void RecordPayloadWriter::writeSha256(const core::Sha256Digest& Digest)
    {
        Buffer.insert(Buffer.end(), Digest.begin(), Digest.end());
    }

    void RecordPayloadWriter::writeBytes(std::span<const std::uint8_t> Data)
    {
        Buffer.insert(Buffer.end(), Data.begin(), Data.end());
    }

    void RecordPayloadWriter::writeFramedBytes(std::span<const std::uint8_t> Data)
    {
        writeULEB128(Data.size());
        writeBytes(Data);
    }

    void RecordPayloadWriter::writeFramedString(std::string_view Text)
    {
        writeULEB128(Text.size());
        Buffer.insert(Buffer.end(), reinterpret_cast<const std::uint8_t*>(Text.data()), reinterpret_cast<const std::uint8_t*>(Text.data()) + Text.size());
    }

    std::span<const std::uint8_t> RecordPayloadWriter::bytes() const noexcept
    {
        return Buffer;
    }

    std::vector<std::uint8_t> RecordPayloadWriter::takeBytes() noexcept
    {
        return std::move(Buffer);
    }

    void RecordPayloadWriter::clear() noexcept
    {
        Buffer.clear();
    }

    RecordPayloadReader::RecordPayloadReader(std::span<const std::uint8_t> Slice) noexcept
        : Data(Slice)
    {
    }

    RecordPayloadReader::RecordPayloadReader(std::shared_ptr<const std::vector<std::uint8_t>> Owned) noexcept
        : Owner(std::move(Owned)),
          Data(Owner ? std::span<const std::uint8_t>(*Owner) : std::span<const std::uint8_t>{})
    {
    }

    bool RecordPayloadReader::readBool(bool& OutValue) noexcept
    {
        std::uint8_t Byte = 0U;
        INK_RETURN_IF(!readU8(Byte) || Byte > 1U, false);
        OutValue = Byte == 1U;
        return true;
    }

    bool RecordPayloadReader::readU8(std::uint8_t& OutValue) noexcept
    {
        INK_RETURN_IF(Cursor >= Data.size(), false);
        OutValue = Data[Cursor++];
        return true;
    }

    bool RecordPayloadReader::readU16LE(std::uint16_t& OutValue) noexcept
    {
        INK_RETURN_IF(Data.size() - Cursor < 2U, false);
        OutValue = static_cast<std::uint16_t>(Data[Cursor]) | (static_cast<std::uint16_t>(Data[Cursor + 1U]) << 8U);
        Cursor += 2U;
        return true;
    }

    bool RecordPayloadReader::readU32LE(std::uint32_t& OutValue) noexcept
    {
        INK_RETURN_IF(Data.size() - Cursor < 4U, false);
        OutValue = static_cast<std::uint32_t>(Data[Cursor]) | (static_cast<std::uint32_t>(Data[Cursor + 1U]) << 8U) | (static_cast<std::uint32_t>(Data[Cursor + 2U]) << 16U) | (static_cast<std::uint32_t>(Data[Cursor + 3U]) << 24U);
        Cursor += 4U;
        return true;
    }

    bool RecordPayloadReader::readU64LE(std::uint64_t& OutValue) noexcept
    {
        INK_RETURN_IF(Data.size() - Cursor < 8U, false);
        std::uint64_t Value = 0ULL;
        for (std::size_t I = 0U; I < 8U; ++I)
        {
            Value |= static_cast<std::uint64_t>(Data[Cursor + I]) << (I * 8U);
        }
        Cursor += 8U;
        OutValue = Value;
        return true;
    }

    bool RecordPayloadReader::readULEB128(std::uint64_t& OutValue) noexcept
    {
        core::ByteReader Reader(Data.subspan(Cursor));
        const auto Value = Reader.readLeb128();
        INK_RETURN_IF(!Value, false);
        OutValue = *Value;
        Cursor += Reader.offset();
        return true;
    }

    bool RecordPayloadReader::readULEB32(std::uint32_t& OutValue) noexcept
    {
        std::uint64_t Value = 0ULL;
        INK_RETURN_IF(!readULEB128(Value) || Value > std::numeric_limits<std::uint32_t>::max(), false);
        OutValue = static_cast<std::uint32_t>(Value);
        return true;
    }

    bool RecordPayloadReader::readBoundedCount(std::uint32_t& OutCount, std::size_t MinBytesPerElement) noexcept
    {
        std::uint32_t Count = 0U;
        INK_RETURN_IF(!readULEB32(Count), false);
        const std::size_t MinElem = MinBytesPerElement == 0U ? 1U : MinBytesPerElement;
        INK_RETURN_IF(static_cast<std::size_t>(Count) > remaining() / MinElem, false);
        OutCount = Count;
        return true;
    }

    bool RecordPayloadReader::readSLEB128(std::int64_t& OutValue) noexcept
    {
        std::uint64_t Result = 0ULL;
        unsigned Shift = 0U;
        std::uint8_t PrevByte = 0U;
        for (std::size_t Index = 0U; Index < 10U; ++Index)
        {
            std::uint8_t Byte = 0U;
            INK_RETURN_IF(!readU8(Byte), false);
            if (Index == 9U)
            {
                // 10th byte contributes bit 63 only; must be minimal sign extension (0x00 or 0x7F) with continuation 0.
                INK_RETURN_IF((Byte & 0x80U) != 0U, false);
                if (Byte == 0x00U)
                {
                    INK_RETURN_IF((PrevByte & 0x40U) == 0U, false);
                }
                else if (Byte == 0x7FU)
                {
                    INK_RETURN_IF((PrevByte & 0x40U) != 0U, false);
                }
                else
                {
                    return false;
                }
                Result |= static_cast<std::uint64_t>(Byte & 0x01U) << 63U;
                OutValue = static_cast<std::int64_t>(Result);
                return true;
            }
            Result |= static_cast<std::uint64_t>(Byte & 0x7FU) << Shift;
            Shift += 7U;
            if ((Byte & 0x80U) == 0U)
            {
                if (Index > 0U)
                {
                    const bool PrevSign = (PrevByte & 0x40U) != 0U;
                    if ((Byte == 0x00U && !PrevSign) || (Byte == 0x7FU && PrevSign))
                    {
                        return false;
                    }
                }
                if ((Byte & 0x40U) != 0U)
                {
                    Result |= (~std::uint64_t{0ULL}) << Shift;
                }
                OutValue = static_cast<std::int64_t>(Result);
                return true;
            }
            PrevByte = Byte;
        }
        return false;
    }

    bool RecordPayloadReader::readLocalRef(LocalRef& OutRef) noexcept
    {
        std::uint16_t Section = 0U;
        std::uint32_t Index = 0U;
        INK_RETURN_IF(!readU16LE(Section) || !readU32LE(Index), false);
        const LocalRef Ref{static_cast<MetaSectionKind>(Section), Index};
        INK_RETURN_IF(!Ref.isWellFormed(), false);
        OutRef = Ref;
        return true;
    }

    bool RecordPayloadReader::readUuid(std::array<std::uint8_t, 16>& OutUuid) noexcept
    {
        std::span<const std::uint8_t> Slice;
        INK_RETURN_IF(!readBytes(OutUuid.size(), Slice), false);
        std::memcpy(OutUuid.data(), Slice.data(), OutUuid.size());
        return true;
    }

    bool RecordPayloadReader::readSha256(core::Sha256Digest& OutDigest) noexcept
    {
        std::span<const std::uint8_t> Slice;
        INK_RETURN_IF(!readBytes(OutDigest.size(), Slice), false);
        std::memcpy(OutDigest.data(), Slice.data(), OutDigest.size());
        return true;
    }

    bool RecordPayloadReader::readBytes(std::size_t Count, std::span<const std::uint8_t>& OutSlice) noexcept
    {
        INK_RETURN_IF(Count > Data.size() - Cursor, false);
        OutSlice = Data.subspan(Cursor, Count);
        Cursor += Count;
        return true;
    }

    bool RecordPayloadReader::readFramedBytes(std::span<const std::uint8_t>& OutSlice) noexcept
    {
        std::uint32_t Count = 0U;
        INK_RETURN_IF(!readULEB32(Count), false);
        return readBytes(static_cast<std::size_t>(Count), OutSlice);
    }

    bool RecordPayloadReader::readFramedString(std::string& OutText)
    {
        std::span<const std::uint8_t> Slice;
        INK_RETURN_IF(!readFramedBytes(Slice) || !isValidUtf8Bytes(Slice), false);
        OutText.assign(reinterpret_cast<const char*>(Slice.data()), Slice.size());
        return true;
    }

    std::size_t RecordPayloadReader::cursor() const noexcept
    {
        return Cursor;
    }

    std::size_t RecordPayloadReader::remaining() const noexcept
    {
        return Data.size() - Cursor;
    }

    bool RecordPayloadReader::atEnd() const noexcept
    {
        return Cursor == Data.size();
    }

    std::expected<BlobSplitPlan, MetaError> planBlobStorage(std::uint64_t ByteLength, std::string_view ArtifactPath)
    {
        if (ByteLength <= MaxRawByteBlobSize)
        {
            return BlobSplitPlan{false, 1ULL, ByteLength};
        }
        const std::uint64_t FullChunks = ByteLength / MaxRawByteBlobSize;
        const std::uint64_t Remainder = ByteLength % MaxRawByteBlobSize;
        const std::uint64_t TotalChunks = FullChunks + (Remainder == 0ULL ? 0ULL : 1ULL);
        const std::uint64_t LastChunk = Remainder == 0ULL ? MaxRawByteBlobSize : Remainder;
        // ChunkedByteBlob payload = ULEB128(ByteLength) + ULEB32(TotalChunks) + TotalChunks * LocalRefByteSize (6B), must fit in u32 RecordEntry.Size.
        if (TotalChunks > std::numeric_limits<std::uint32_t>::max())
        {
            return std::unexpected(makeCapacityError(ArtifactPath, "chunked blob chunk count exceeds u32 capacity (" + std::to_string(TotalChunks) + ")"));
        }
        const auto RefBytes = checkedMulU64(TotalChunks, LocalRefByteSize, "ChunkedByteBlob.Chunks", ArtifactPath);
        if (!RefBytes)
        {
            return std::unexpected(RefBytes.error());
        }
        const std::uint64_t PrefixBytes = encodedUleb128Size(ByteLength) + encodedUleb128Size(TotalChunks);
        const auto RecordSize = checkedAddU64(PrefixBytes, *RefBytes, "ChunkedByteBlob record size", ArtifactPath);
        if (!RecordSize)
        {
            return std::unexpected(RecordSize.error());
        }
        if (*RecordSize > std::numeric_limits<std::uint32_t>::max())
        {
            return std::unexpected(makeCapacityError(ArtifactPath, "ChunkedByteBlob reference table size (" + std::to_string(*RecordSize) + ") exceeds u32 record limit"));
        }
        return BlobSplitPlan{true, TotalChunks, LastChunk};
    }

    std::expected<std::uint64_t, MetaError> checkedAddU64(std::uint64_t Left, std::uint64_t Right, std::string_view Context, std::string_view ArtifactPath)
    {
        if (Right > std::numeric_limits<std::uint64_t>::max() - Left)
        {
            return std::unexpected(makeCapacityError(ArtifactPath, "64-bit integer overflow while computing " + std::string(Context)));
        }
        return Left + Right;
    }

    std::expected<std::uint64_t, MetaError> checkedMulU64(std::uint64_t Left, std::uint64_t Right, std::string_view Context, std::string_view ArtifactPath)
    {
        if (Left != 0ULL && Right > std::numeric_limits<std::uint64_t>::max() / Left)
        {
            return std::unexpected(makeCapacityError(ArtifactPath, "64-bit integer multiplication overflow while computing " + std::string(Context)));
        }
        return Left * Right;
    }
} // namespace ink::inkmeta
