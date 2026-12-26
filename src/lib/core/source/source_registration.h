#ifndef INK_LIB_CORE_SOURCE_REGISTRATION_H
#define INK_LIB_CORE_SOURCE_REGISTRATION_H

#include "ink/core/source/source_manager.h"
#include "ink/core/support/expected.h"

#include <utility>

namespace ink::core::detail
{
    // Keep allocation and ID assignment behind the same gate for real and synthetic byte lengths.
    [[nodiscard]] std::expected<SourceId, SourceRegistrationError> registerSourceText(std::size_t ByteLength, auto&& Register)
    {
        INK_TRY(SourceManager::checkSourceLength(ByteLength));
        return Register();
    }
} // namespace ink::core::detail

#endif
