#ifndef INK_SEMA_CHECK_PROTOCOL_CAPABILITY_H
#define INK_SEMA_CHECK_PROTOCOL_CAPABILITY_H

#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <optional>

namespace ink::sema
{
    struct ProtocolCapability
    {
            ProtocolOpKind Op;
            WellKnownItemKind Form;
            std::optional<ProtocolMethod> Comparison;
    };

    // The index is part of a query key. Never renumber existing operations.
    inline constexpr ProtocolCapability ProtocolCapabilities[] = {
        {ProtocolOpKind::CopyConstructible, WellKnownItemKind::IsCopyConstructibleSpecialForm, std::nullopt},
        {ProtocolOpKind::CopyAssignable, WellKnownItemKind::IsCopyAssignableSpecialForm, std::nullopt},
        {ProtocolOpKind::HasEq, WellKnownItemKind::HasEqSpecialForm, ProtocolMethod::Equal},
        {ProtocolOpKind::HasLt, WellKnownItemKind::HasLtSpecialForm, ProtocolMethod::Less},
        {ProtocolOpKind::HasLe, WellKnownItemKind::HasLeSpecialForm, ProtocolMethod::LessEqual},
        {ProtocolOpKind::HasGt, WellKnownItemKind::HasGtSpecialForm, ProtocolMethod::Greater},
        {ProtocolOpKind::HasGe, WellKnownItemKind::HasGeSpecialForm, ProtocolMethod::GreaterEqual},
        {ProtocolOpKind::MoveAssignable, WellKnownItemKind::IsMoveAssignableSpecialForm, std::nullopt},
    };

    constexpr bool validProtocolCapabilities()
    {
        for (std::size_t I = 0; I < std::size(ProtocolCapabilities); ++I)
        {
            const auto& Entry = ProtocolCapabilities[I];
            if (static_cast<std::size_t>(Entry.Op) != I || std::ranges::count(ProtocolCapabilities, Entry.Form, &ProtocolCapability::Form) != 1 || std::ranges::count(SpecialForms, Entry.Form, &SpecialFormDescriptor::Kind) != 1)
            {
                return false;
            }
            if (Entry.Comparison && (protocolFamily(*Entry.Comparison) != ProtocolFamily::Predicate || std::ranges::count(ProtocolCapabilities, Entry.Comparison, &ProtocolCapability::Comparison) != 1))
            {
                return false;
            }
        }
        return std::size(ProtocolCapabilities) == static_cast<std::size_t>(ProtocolOpKind::Count);
    }

    static_assert(validProtocolCapabilities());

    constexpr std::optional<ProtocolOpKind> protocolForForm(WellKnownItemKind Kind)
    {
        const auto It = std::ranges::find(ProtocolCapabilities, Kind, &ProtocolCapability::Form);
        return It == std::end(ProtocolCapabilities) ? std::nullopt : std::optional(It->Op);
    }
} // namespace ink::sema

#endif
