#include "ink/core/source/line_index.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "source_registration.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>

namespace ink::core
{
    namespace
    {
        std::atomic<std::uint64_t> NextSourceId{1};
    } // namespace

    std::vector<std::size_t> computeLineStarts(std::string_view Text)
    {
        std::vector<std::size_t> LineStarts;
        LineStarts.push_back(0);
        for (std::size_t Index = 0; Index < Text.size(); ++Index)
        {
            if (Text[Index] == '\r')
            {
                if (Index + 1 < Text.size() && Text[Index + 1] == '\n')
                {
                    ++Index;
                }
                LineStarts.push_back(Index + 1);
            }
            else if (Text[Index] == '\n')
            {
                LineStarts.push_back(Index + 1);
            }
        }
        return LineStarts;
    }

    SourceBuffer::SourceBuffer(SourceId Id, std::string Name, std::string Text)
        : Id(Id),
          Name(std::move(Name)),
          Text(std::move(Text)),
          ByteLength(this->Text.size()),
          HasSourceText(true),
          LineStarts(computeLineStarts(this->Text))
    {
    }

    SourceBuffer::SourceBuffer(SourceId Id, std::string DisplayPath, std::size_t ByteLength, std::vector<std::size_t> LineStartByteOffsets)
        : Id(Id),
          Name(std::move(DisplayPath)),
          ByteLength(ByteLength),
          HasSourceText(false),
          LineStarts(std::move(LineStartByteOffsets))
    {
    }

    std::optional<std::size_t> SourceBuffer::byteOffset(std::size_t Line, std::size_t ByteColumn) const noexcept
    {
        INK_RETURN_IF(!HasSourceText || Line == 0 || Line > LineStarts.size() || ByteColumn == 0, std::nullopt);
        const auto Start = LineStarts[Line - 1];
        INK_RETURN_IF(ByteColumn - 1 > ByteLength - Start, std::nullopt);
        const auto Offset = Start + (ByteColumn - 1);
        const bool IsMidCrlf = Offset > 0 && Offset < ByteLength && Text[Offset] == '\n' && Text[Offset - 1] == '\r';
        INK_RETURN_IF(byteColumn(Line, Offset) != ByteColumn || IsMidCrlf || (Offset < ByteLength && isUtf8ContinuationByte(static_cast<unsigned char>(Text[Offset]))), std::nullopt);
        return Offset;
    }

    std::size_t SourceBuffer::lineNumber(std::size_t ByteOffset) const noexcept
    {
        INK_RETURN_IF(LineStarts.empty(), 1);
        const std::size_t ClampedOffset = std::min(ByteOffset, ByteLength);
        return static_cast<std::size_t>(std::upper_bound(LineStarts.begin(), LineStarts.end(), ClampedOffset) - LineStarts.begin());
    }

    std::size_t SourceBuffer::byteColumn(std::size_t Line, std::size_t ByteOffset) const noexcept
    {
        INK_RETURN_IF(Line == 0 || Line > LineStarts.size(), 1);
        const std::size_t LineStart = LineStarts[Line - 1];
        const std::size_t LastOffset = Line < LineStarts.size() ? LineStarts[Line] - 1 : ByteLength;
        return std::clamp(ByteOffset, LineStart, LastOffset) - LineStart + 1;
    }

    std::expected<void, SourceRegistrationError> SourceManager::checkSourceLength(std::size_t ByteLength)
    {
        INK_RETURN_UNEXPECTED_IF(!isRepresentableSourceLength(ByteLength), SourceRegistrationError{SourceRegistrationErrorKind::SourceTooLarge, ByteLength, SourceLocation::MaxByteOffset, "source byte length exceeds SourceLocation::MaxByteOffset"});
        return {};
    }

    std::expected<SourceId, SourceRegistrationError> SourceManager::tryAddSource(std::string Name, std::string Text)
    {
        return detail::registerSourceText(Text.size(), [&]()
                                          {
                                              const SourceId Id(NextSourceId.fetch_add(1, std::memory_order_relaxed));
                                              std::shared_ptr<const SourceBuffer> Source(new SourceBuffer(Id, std::move(Name), std::move(Text)));
                                              const std::unique_lock<std::shared_mutex> Lock(Mutex);
                                              Sources.emplace(Id, std::move(Source));
                                              return Id;
                                          });
    }

    std::expected<SourceId, SourceRegistrationError> SourceManager::addSourcelessLineTableBuffer(std::string DisplayPath, std::size_t ByteLength, std::vector<std::size_t> LineStartByteOffsets)
    {
        INK_TRY(checkSourceLength(ByteLength));
        const auto InvalidLineTable = [ByteLength](std::string Message)
        {
            return SourceRegistrationError{SourceRegistrationErrorKind::InvalidLineTable, ByteLength, SourceLocation::MaxByteOffset, std::move(Message)};
        };
        INK_RETURN_UNEXPECTED_IF(LineStartByteOffsets.empty() || LineStartByteOffsets.front() != 0, InvalidLineTable("line table must be non-empty and begin at byte offset 0"));
        for (std::size_t Index = 0; Index < LineStartByteOffsets.size(); ++Index)
        {
            INK_RETURN_UNEXPECTED_IF(LineStartByteOffsets[Index] > ByteLength, InvalidLineTable("line start offset exceeds buffer byte length"));
            INK_RETURN_UNEXPECTED_IF(Index > 0 && LineStartByteOffsets[Index] <= LineStartByteOffsets[Index - 1], InvalidLineTable("line start offsets must be strictly increasing"));
        }
        const SourceId Id(NextSourceId.fetch_add(1, std::memory_order_relaxed));
        std::shared_ptr<const SourceBuffer> Source(new SourceBuffer(Id, std::move(DisplayPath), ByteLength, std::move(LineStartByteOffsets)));
        const std::unique_lock<std::shared_mutex> Lock(Mutex);
        Sources.emplace(Id, std::move(Source));
        return Id;
    }

    std::shared_ptr<const SourceBuffer> SourceManager::findSource(SourceId Id) const noexcept
    {
        INK_RETURN_IF(!Id.valid(), {});
        const std::shared_lock<std::shared_mutex> Lock(Mutex);
        const auto Iterator = Sources.find(Id);
        return Iterator == Sources.end() ? std::shared_ptr<const SourceBuffer>{} : Iterator->second;
    }

    std::size_t SourceManager::sourceCount() const noexcept
    {
        const std::shared_lock<std::shared_mutex> Lock(Mutex);
        return Sources.size();
    }
} // namespace ink::core
