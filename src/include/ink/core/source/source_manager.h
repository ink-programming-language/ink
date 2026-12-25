#ifndef INK_CORE_SOURCE_MANAGER_H
#define INK_CORE_SOURCE_MANAGER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_location.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::core
{
    enum class SourceRegistrationErrorKind : std::uint8_t
    {
        SourceTooLarge,
        InvalidLineTable,
    };

    struct SourceRegistrationError
    {
            SourceRegistrationErrorKind Kind = SourceRegistrationErrorKind::SourceTooLarge;
            std::size_t ByteLength = 0;
            std::size_t MaxByteLength = SourceLocation::MaxByteOffset;
            std::string Message;
    };

    class SourceBuffer final
    {
        public:
            SourceId id() const noexcept
            {
                return Id;
            }

            const std::string& name() const noexcept
            {
                return Name;
            }

            // Returns empty text when hasSourceText() is false (sourceless line-table buffers).
            const std::string& text() const noexcept
            {
                return Text;
            }

            std::optional<std::string_view> tryText() const noexcept
            {
                return HasSourceText ? std::optional<std::string_view>(Text) : std::nullopt;
            }

            bool hasSourceText() const noexcept
            {
                return HasSourceText;
            }

            std::size_t byteLength() const noexcept
            {
                return ByteLength;
            }

            const std::vector<std::size_t>& lineStarts() const noexcept
            {
                return LineStarts;
            }

            // Invert one-based byte columns at UTF-8 boundaries. Requires text and accepts EOF.
            std::optional<std::size_t> byteOffset(std::size_t Line, std::size_t ByteColumn) const noexcept;
            std::size_t lineNumber(std::size_t ByteOffset) const noexcept;
            // Clamp to the requested line's byte offsets, including its newline or EOF.
            // Lines and columns are one-based. An invalid line returns column 1.
            std::size_t byteColumn(std::size_t Line, std::size_t ByteOffset) const noexcept;

        private:
            SourceBuffer(SourceId Id, std::string Name, std::string Text);
            SourceBuffer(SourceId Id, std::string DisplayPath, std::size_t ByteLength, std::vector<std::size_t> LineStartByteOffsets);

            SourceId Id;
            std::string Name;
            std::string Text;
            std::size_t ByteLength = 0;
            bool HasSourceText = true;
            std::vector<std::size_t> LineStarts;

            friend class SourceManager;
    };

    class SourceManager final
    {
        public:
            SourceManager() = default;
            SourceManager(const SourceManager&) = delete;
            SourceManager& operator=(const SourceManager&) = delete;
            SourceManager(SourceManager&&) = delete;
            SourceManager& operator=(SourceManager&&) = delete;

            // Validate un-narrowed byte length before registering a source buffer so EOF is always representable.
            static constexpr bool isRepresentableSourceLength(std::size_t ByteLength) noexcept
            {
                return ByteLength <= SourceLocation::MaxByteOffset;
            }

            [[nodiscard]] static std::expected<void, SourceRegistrationError> checkSourceLength(std::size_t ByteLength);

            [[nodiscard]] std::expected<SourceId, SourceRegistrationError> tryAddSource(std::string Name, std::string Text);
            [[nodiscard]] std::expected<SourceId, SourceRegistrationError> addSourcelessLineTableBuffer(std::string DisplayPath, std::size_t ByteLength, std::vector<std::size_t> LineStartByteOffsets);
            std::shared_ptr<const SourceBuffer> findSource(SourceId Id) const noexcept;
            std::size_t sourceCount() const noexcept;

        private:
            mutable std::shared_mutex Mutex;
            std::unordered_map<SourceId, std::shared_ptr<const SourceBuffer>> Sources;
    };
} // namespace ink::core

#endif
