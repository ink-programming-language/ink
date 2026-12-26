#include "ink/sema/session/well_known_items.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>

namespace ink::sema
{
    bool WellKnownItems::bind(WellKnownItemKind Kind, hir::DefId Def)
    {
        const auto Index = static_cast<std::size_t>(Kind);
        INK_RETURN_IF(Index >= Bindings.size() || !Def.valid(), false);
        INK_RETURN_IF(Bindings[Index].valid() && Bindings[Index] != Def, false);
        if (const auto [Entry, Inserted] = ReverseBindings.try_emplace(Def, Kind); !Inserted && Entry->second != Kind)
        {
            return false;
        }
        Bindings[Index] = Def;
        return true;
    }

    bool WellKnownItems::isBound(WellKnownItemKind Kind) const noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < Bindings.size() && Bindings[Index].valid();
    }

    hir::DefId WellKnownItems::require(WellKnownItemKind Kind) const noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        INK_CHECK(Index < Bindings.size() && Bindings[Index].valid());
        return Bindings[Index];
    }

    std::optional<hir::DefId> WellKnownItems::tryGet(WellKnownItemKind Kind) const noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        INK_RETURN_IF(Index >= Bindings.size() || !Bindings[Index].valid(), std::nullopt);
        return Bindings[Index];
    }

    std::optional<WellKnownItemKind> WellKnownItems::identify(hir::DefId Def) const noexcept
    {
        INK_RETURN_IF(!Def.valid(), std::nullopt);
        const auto Found = ReverseBindings.find(Def);
        INK_RETURN_IF(Found == ReverseBindings.end(), std::nullopt);
        return Found->second;
    }

    bool WellKnownItems::verifyBuiltinModuleBindings(SemaSession& Session, ModuleId BuiltinModule) const
    {
        const auto Matches = [&](WellKnownItemKind Kind, std::string_view Name, SemDeclKind DeclKind)
        {
            const auto Def = tryGet(Kind);
            INK_RETURN_IF(!Def || Def->ModuleIndex != BuiltinModule.Index, false);
            const auto* Header = Session.findLoadedDeclHeader(*Def);
            return Header != nullptr && Header->Kind == DeclKind && Header->Visibility == frontend::ast::VisibilityKind::Public && core::NamePool::instance().text(Header->Name) == Name;
        };
        INK_RETURN_IF(!Matches(WellKnownItemKind::StringType, hir::describeBuiltin(hir::BuiltinType::String).Name, SemDeclKind::Struct), false);
        INK_RETURN_IF(!Matches(WellKnownItemKind::SliceType, builtinConstructorName(BuiltinTypeConstructor::Slice), SemDeclKind::Struct), false);
        INK_RETURN_IF(!Matches(WellKnownItemKind::MutSliceType, builtinConstructorName(BuiltinTypeConstructor::MutSlice), SemDeclKind::Struct), false);
        for (const auto& Form : SpecialForms)
        {
            INK_RETURN_IF(!Matches(Form.Kind, Form.Name, SemDeclKind::BuiltinIntrinsic), false);
        }
        return true;
    }

    bool WellKnownItems::verifyCoreModuleBindings(SemaSession& Session, std::span<const ModuleId> CoreModules) const
    {
        for (const auto& Export : CorePreludeExports)
        {
            const auto Def = tryGet(Export.Kind);
            INK_RETURN_IF(!Def || !std::ranges::contains(CoreModules, ModuleId{Def->ModuleIndex}) || identify(*Def) != Export.Kind, false);
            const auto* Header = Session.findLoadedDeclHeader(*Def);
            INK_RETURN_IF(Header == nullptr || Header->Kind != Export.DeclKind || Header->Visibility != frontend::ast::VisibilityKind::Public, false);
        }
        return true;
    }
} // namespace ink::sema
