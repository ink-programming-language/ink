#ifndef INK_SEMA_REFLECT_RUNTIME_REFLECT_PLAN_H
#define INK_SEMA_REFLECT_RUNTIME_REFLECT_PLAN_H

#include "ink/hir/types.h"

#include <vector>

namespace ink::sema
{
    // Phase 1 holds an empty RuntimeReflectPlan; Phase 2/3 will populate TypeDesc, RTTI, and Tag tables.
    class RuntimeReflectPlan final
    {
        public:
            RuntimeReflectPlan() = default;

            bool empty() const noexcept
            {
                return EmittedTypes.empty();
            }

            const std::vector<hir::TypeId>& emittedTypes() const noexcept
            {
                return EmittedTypes;
            }

            void addEmittedType(hir::TypeId Type)
            {
                EmittedTypes.push_back(Type);
            }

        private:
            std::vector<hir::TypeId> EmittedTypes;
    };
} // namespace ink::sema

#endif
