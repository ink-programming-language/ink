#ifndef INK_DRIVER_SOURCE_READER_H
#define INK_DRIVER_SOURCE_READER_H

#include "ink/core/source/source_manager.h"
#include "ink/core/support/expected.h"
#include "ink/toolchain/driver/arguments.h"

#include <cstdint>
#include <expected>
#include <istream>
#include <string>
#include <string_view>
#include <utility>

namespace ink::toolchain::driver
{
    struct SourceInput
    {
            std::filesystem::path PhysicalPath;
            std::string PhysicalKey;
            std::string ModuleName;
            bool IsDirectoryMod = false;
            core::SourceId Source;
    };

    struct PackageInputs
    {
            std::string PackageName;
            std::filesystem::path Root;
            std::vector<SourceInput> Files;
    };

    std::expected<PackageInputs, core::Diagnostic> planSourceInputs(const DriverCompileRequest& Request);
    std::expected<core::SourceId, core::Diagnostic> readSourceStream(core::SourceManager& Sources, std::istream& Input, std::uintmax_t Size, const std::filesystem::path& ReportedPath);
    std::expected<core::SourceId, core::Diagnostic> readSourceFile(core::SourceManager& Sources, const std::filesystem::path& PhysicalPath, const std::filesystem::path& DisplayPath = {});

    inline bool fitsSourceBuffer(std::uintmax_t Size) noexcept
    {
        return std::in_range<std::size_t>(Size) && std::in_range<std::streamsize>(Size) && Size <= std::string{}.max_size() && core::SourceManager::checkSourceLength(static_cast<std::size_t>(Size));
    }

    inline std::expected<std::string, std::string_view> readSourceText(std::istream& Input, std::uintmax_t Size)
    {
        INK_RETURN_UNEXPECTED_IF(!fitsSourceBuffer(Size), "source byte length exceeds the source or stream limit");
        INK_RETURN_UNEXPECTED_IF(!Input.good(), "unable to open input file");
        std::string Text(static_cast<std::size_t>(Size), '\0');
        if (Size)
        {
            const auto Count = static_cast<std::streamsize>(Size);
            Input.read(Text.data(), Count);
            INK_RETURN_UNEXPECTED_IF(!Input.good() || Input.gcount() != Count, "incomplete source file read");
        }
        INK_RETURN_UNEXPECTED_IF(Input.peek() != std::istream::traits_type::eof(), "source file grew during read");
        return Text;
    }
} // namespace ink::toolchain::driver
#endif
