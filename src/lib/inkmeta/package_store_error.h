#ifndef INK_LIB_INKMETA_PACKAGE_STORE_ERROR_H
#define INK_LIB_INKMETA_PACKAGE_STORE_ERROR_H

#include "ink/inkmeta/meta_format.h"

#include <utility>

namespace ink::inkmeta
{
    inline MetaError makeStoreError(MetaErrorKind Kind, std::string_view ArtifactPath, std::string Message, MetaSectionKind Section = MetaSectionKind::None, std::uint32_t RecordIndex = 0xFFFF'FFFFU, std::uint64_t ByteOffset = 0ULL)
    {
        MetaError Err;
        Err.Kind = Kind;
        Err.ArtifactPath = std::string(ArtifactPath);
        Err.Message = std::move(Message);
        Err.Section = Section;
        Err.RecordIndex = RecordIndex;
        Err.ByteOffset = ByteOffset;
        return Err;
    }
    template <typename SetT, typename KeyT>
    class ScopedSetGuard final
    {
        public:
            ScopedSetGuard(SetT& Target, KeyT Key) noexcept
                : Target(Target),
                  Key(Key)
            {
            }

            ~ScopedSetGuard() noexcept
            {
                Target.erase(Key);
            }

            ScopedSetGuard(const ScopedSetGuard&) = delete;
            ScopedSetGuard& operator=(const ScopedSetGuard&) = delete;

        private:
            SetT& Target;
            KeyT Key;
    };
} // namespace ink::inkmeta

#endif
