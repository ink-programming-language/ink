#ifndef INK_LIB_CORE_SOURCE_SOURCE_REGISTRATION_H
#define INK_LIB_CORE_SOURCE_SOURCE_REGISTRATION_H

#include "ink/core/source/source_manager.h"

namespace ink::core::detail
{
    // Keep the registration boundary testable without allocating a multi-gigabyte source.
    template <typename RegisterFn>
    std::expected<SourceId, SourceRegistrationError> registerSourceIfRepresentable(std::size_t ByteLength, RegisterFn Register)
    {
        if (const auto Check = SourceManager::checkSourceLength(ByteLength); !Check)
        {
            return std::unexpected(Check.error());
        }
        return Register();
    }
} // namespace ink::core::detail

#endif
