#ifndef INK_LIB_CORE_SOURCE_REGISTRATION_H
#define INK_LIB_CORE_SOURCE_REGISTRATION_H

#include "ink/core/source/source_manager.h"

#include <utility>

namespace ink::core::detail
{
    // Keep allocation and ID assignment behind the same gate for real and synthetic byte lengths.
    [[nodiscard]] std::expected<SourceId, SourceRegistrationError> registerSourceText(std::size_t ByteLength, auto&& Register)
    {
        if (auto Check = SourceManager::checkSourceLength(ByteLength); !Check)
        {
            return std::unexpected(std::move(Check.error()));
        }
        return Register();
    }
} // namespace ink::core::detail

#endif
