#ifndef INK_TESTCASE_SEMA_BUILTIN_FIXTURE_H
#define INK_TESTCASE_SEMA_BUILTIN_FIXTURE_H

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"

namespace ink::sema
{
    inline void bindTestBuiltins(SemaSession& Session)
    {
        const auto Mod = Session.registerSourceModule("std", "std.builtin", "", false, {}, nullptr);
        if (!Mod.has_value())
        {
            INK_PANIC("failed to register the test builtin module");
        }
        DeclExpander::registerBuiltinAttributes(Session, *Mod);
        SourceModuleProvider* BuiltinMod = Session.getSourceModule(*Mod);
        const ScopeId RootScope = BuiltinMod->rootScope();
        const HygieneId RootHygiene = Session.hygieneTable().rootHygieneForModule(*Mod);
        auto Bind = [&](WellKnownItemKind Kind, std::string_view Name) -> hir::DefId
        {
            const core::Name Interned = core::NamePool::instance().intern(Name);
            SemDeclHeader Header;
            Header.OwnerDef = BuiltinMod->moduleDef();
            Header.LexicalScope = RootScope;
            Header.Name = Interned;
            Header.Kind = (Kind == WellKnownItemKind::StringType || Kind == WellKnownItemKind::SliceType || Kind == WellKnownItemKind::MutSliceType) ? SemDeclKind::Struct : SemDeclKind::BuiltinIntrinsic;
            Header.Visibility = frontend::ast::VisibilityKind::Public;
            Header.Hygiene = RootHygiene;
            Header.Origin.KeywordOriginModule = *Mod;
            const auto Def = Session.allocateDefId(*Mod, std::move(Header));
            if (!Session.wellKnownItems().bind(Kind, Def))
            {
                INK_PANIC("failed to bind test builtin");
            }
            ScopeBindingEntry Entry;
            Entry.Def = Def;
            Entry.Hygiene = RootHygiene;
            Session.nameResolver().scope(RootScope).Symbols[Interned].push_back(Entry);
            return Def;
        };
        const hir::DefId StringDef = Bind(WellKnownItemKind::StringType, "string");
        Session.typeTable().bindBuiltinStringDef(StringDef);
        const hir::DefId SliceDef = Bind(WellKnownItemKind::SliceType, "slice");
        const hir::DefId MutSliceDef = Bind(WellKnownItemKind::MutSliceType, "mut_slice");
        Session.typeTable().bindBuiltinSliceDefs(SliceDef, MutSliceDef);
        for (const auto& Form : SpecialForms)
        {
            static_cast<void>(Bind(Form.Kind, Form.Name));
        }
    }
} // namespace ink::sema
#endif
