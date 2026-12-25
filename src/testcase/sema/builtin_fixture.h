#ifndef INK_TESTCASE_SEMA_BUILTIN_FIXTURE_H
#define INK_TESTCASE_SEMA_BUILTIN_FIXTURE_H

#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"

namespace ink::sema
{
    inline void bindTestBuiltins(SemaSession& Session)
    {
        const auto Mod = Session.registerSourceModule("std", "std.builtin", "", false, {}, nullptr);
        if (!Mod.has_value())
        {
            INK_PANIC("failed to register the test builtin module");
        }
        Session.registerBuiltinAttributes(*Mod);
        auto Bind = [&](WellKnownItemKind Kind, std::string_view Name)
        {
            SemDeclHeader Header;
            Header.Name = core::NamePool::instance().intern(Name);
            Header.Kind = Kind == WellKnownItemKind::StringType ? SemDeclKind::Struct : SemDeclKind::BuiltinIntrinsic;
            Header.Visibility = frontend::ast::VisibilityKind::Public;
            Header.Origin.KeywordOriginModule = *Mod;
            const auto Def = Session.allocateDefId(*Mod, std::move(Header));
            if (!Session.wellKnownItems().bind(Kind, Def))
            {
                INK_PANIC("failed to bind test builtin");
            }
        };
        Bind(WellKnownItemKind::StringType, "string");
        for (const auto& Form : SpecialForms)
        {
            Bind(Form.Kind, Form.Name);
        }
    }
} // namespace ink::sema
#endif
