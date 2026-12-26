#ifndef INK_DRIVER_SOURCE_READER_H
#define INK_DRIVER_SOURCE_READER_H

#include "ink/core/source/source_manager.h"
#include "ink/toolchain/driver/arguments.h"

#include <cstdint>
#include <expected>
#include <istream>
#include <limits>
#include <string>
#include <string_view>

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

    inline std::expected<std::string, std::string_view> readSourceText(std::istream& Input, std::uintmax_t Size)
    {
        if (Size > std::numeric_limits<std::size_t>::max() || !core::SourceManager::checkSourceLength(static_cast<std::size_t>(Size)) || Size > static_cast<std::uintmax_t>(std::numeric_limits<std::streamsize>::max()) || Size > std::string{}.max_size())
        {
            return std::unexpected("source byte length exceeds the source or stream limit");
        }
        if (!Input.good())
        {
            return std::unexpected("unable to open input file");
        }
        std::string Text(static_cast<std::size_t>(Size), '\0');
        if (Size)
        {
            const auto Count = static_cast<std::streamsize>(Size);
            Input.read(Text.data(), Count);
            if (!Input.good() || Input.gcount() != Count)
            {
                return std::unexpected("incomplete source file read");
            }
        }
        if (Input.peek() != std::istream::traits_type::eof())
        {
            return std::unexpected("source file grew during read");
        }
        return Text;
    }
} // namespace ink::toolchain::driver
#endif
