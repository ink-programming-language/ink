#include "ink/sema/session/well_known_items.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"

#include <algorithm>
#include "ink/sema/session/sema_session.h"

namespace ink::sema
{
    bool WellKnownItems::bind(WellKnownItemKind Kind, hir::DefId Def) noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        if (Index >= Bindings.size() || !Def.valid())
        {
            return false;
        }
        if (Bindings[Index].valid() && Bindings[Index] != Def)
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
        if (Index >= Bindings.size() || !Bindings[Index].valid())
        {
            return std::nullopt;
        }
        return Bindings[Index];
    }

    std::optional<WellKnownItemKind> WellKnownItems::identify(hir::DefId Def) const noexcept
    {
        if (!Def.valid())
        {
            return std::nullopt;
        }
        for (std::size_t Index = 0; Index < Bindings.size(); ++Index)
        {
            if (Bindings[Index] == Def)
            {
                return static_cast<WellKnownItemKind>(Index);
            }
        }
        return std::nullopt;
    }

    bool WellKnownItems::verifyBuiltinModuleBindings(SemaSession& Session, ModuleId BuiltinModule) const
    {
        const auto Matches = [&](WellKnownItemKind Kind, std::string_view Name, SemDeclKind DeclKind)
        {
            const auto Def = tryGet(Kind);
            if (!Def || Def->ModuleIndex != BuiltinModule.Index)
            {
                return false;
            }
            const auto* Header = Session.findLoadedDeclHeader(*Def);
            return Header != nullptr && Header->Kind == DeclKind && Header->Visibility == frontend::ast::VisibilityKind::Public && core::NamePool::instance().text(Header->Name) == Name;
        };
        if (!Matches(WellKnownItemKind::StringType, "string", SemDeclKind::Struct))
        {
            return false;
        }
        for (const auto& Form : SpecialForms)
        {
            if (!Matches(Form.Kind, Form.Name, SemDeclKind::BuiltinIntrinsic))
            {
                return false;
            }
        }
        return true;
    }

    bool WellKnownItems::verifyCoreModuleBindings(SemaSession& Session, std::span<const ModuleId> CoreModules) const
    {
        for (std::size_t I = 0; I < Bindings.size(); ++I)
        {
            const auto Kind = static_cast<WellKnownItemKind>(I);
            if (!isCorePreludeExport(Kind))
            {
                continue;
            }
            const auto Def = Bindings[I];
            if (!Def.valid() || std::ranges::find(CoreModules, ModuleId{Def.ModuleIndex}) == CoreModules.end() || identify(Def) != Kind)
            {
                return false;
            }
            const auto* Header = Session.findLoadedDeclHeader(Def);
            const auto ExpectedKind = Kind >= WellKnownItemKind::RangeType && Kind <= WellKnownItemKind::RangeFullType ? SemDeclKind::Struct : SemDeclKind::Function;
            if (Header == nullptr || Header->Kind != ExpectedKind || Header->Visibility != frontend::ast::VisibilityKind::Public)
            {
                return false;
            }
        }
        return true;
    }
} // namespace ink::sema
