#ifndef INK_SEMA_COMPTIME_VALUE_MATERIALIZER_H
#define INK_SEMA_COMPTIME_VALUE_MATERIALIZER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/sema/comptime/comptime_value.h"

#include <functional>
#include <optional>

namespace ink::sema
{
    class ComptimeAllocTable;
    class SemaSession;

    enum class MaterializeTargetKind : std::uint8_t
    {
        ReadonlyShared,
        OwnedTargetSlot,
    };

    // During global classification a proven static source may belong to the
    // current group and have no published initializer yet. Only ask for the
    // classification, never for the array's elements.
    using StaticSourceCheck = std::function<bool(hir::DefId, const hir::MonomorphKey*)>;

    class ValueMaterializer final
    {
        public:
            explicit ValueMaterializer(SemaSession& Session, StaticSourceCheck IsStaticSource = {});

            void setStaticSourceCheck(StaticSourceCheck Check)
            {
                IsStaticSource = std::move(Check);
            }

            bool isTypeAdmissible(hir::TypeId Type, MaterializeTargetKind Target, core::SourceId Source = {}, core::SourceRange Span = {}) const;
            bool checkTypeAdmissible(hir::TypeId Type, MaterializeTargetKind Target, core::SourceId Source, core::SourceRange Span) const;
            std::optional<hir::ConstValId> materializeToRuntimeConst(const ComptimeValue& Value, hir::TypeId StaticType, MaterializeTargetKind Target, core::SourceId Source, core::SourceRange Span) const;
            std::optional<hir::ConstValId> materializeToRuntimeConst(const ComptimeValue& Value, hir::TypeId StaticType, MaterializeTargetKind Target, ComptimeAllocTable* Ledger, core::SourceId Source, core::SourceRange Span) const;

        private:
            SemaSession& Session;
            StaticSourceCheck IsStaticSource;
    };
} // namespace ink::sema

#endif
