#ifndef INK_TESTCASE_SEMA_COROUTINE_TEST_HELPERS_H
#define INK_TESTCASE_SEMA_COROUTINE_TEST_HELPERS_H

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_session.h"

#include <array>

namespace ink::sema::test
{
    // The test module starts with the same name bindings and declaration
    // identities a consumer obtains after importing std.task and std.iter.
    // Bodies, concrete types and coroutine plans all come from normal Sema.
    inline bool bindCoroutineTemplates(SemaSession& Session, ModuleId Module, bool BindConstructors = true)
    {
        auto* Source = Session.getSourceModule(Module);
        INK_RETURN_IF(!Source, false);
        auto& Names = Session.nameResolver();
        if (!Source->rootScope().valid())
        {
            const auto Prelude = Names.createScope({}, Module, ScopeKind::Prelude);
            Source->setRootScope(Names.createScope(Prelude, Module, ScopeKind::ModuleRoot, Source->moduleDef()));
        }
        const auto Root = Source->rootScope();
        // These declarations have no token ordinal. Mark them as synthesized so
        // stable declaration keys use the nominal host, name and kind.
        const auto Bind = [&](std::string_view Text, WellKnownItemKind Kind, WellKnownItemKind Constructor)
        {
            const auto Name = core::NamePool::instance().intern(Text);
            const auto Def = Session.allocateDefId(Module, {.OwnerDef = Source->moduleDef(), .LexicalScope = Root, .Kind = SemDeclKind::Struct, .Name = Name, .Visibility = frontend::ast::VisibilityKind::Public, .IsTemplate = true, .IsSynthesized = true, .Origin = {.Source = Source->sourceId()}});
            const auto Ctor = Session.allocateDefId(Module, {.OwnerDef = Def, .LexicalScope = Root, .Kind = SemDeclKind::Constructor, .Name = core::NamePool::instance().intern("__construct__"), .Visibility = frontend::ast::VisibilityKind::Private, .IsTemplate = true, .IsSynthesized = true, .Origin = {.Source = Source->sourceId()}});
            const auto Drop = Session.allocateDefId(Module, {.OwnerDef = Def, .LexicalScope = Root, .Kind = SemDeclKind::DeinitMethod, .Name = core::NamePool::instance().intern("__deinit__"), .Visibility = frontend::ast::VisibilityKind::Public, .IsTemplate = true, .IsSynthesized = true, .Origin = {.Source = Source->sourceId()}});
            INK_RETURN_IF(!Names.declareSymbol(Root, Name, {.Def = Def, .IsImported = true}, Source->sourceId(), {}), false);
            auto& Items = Session.wellKnownItems();
            INK_RETURN_IF(!Items.bind(Kind, Def) || (BindConstructors && !Items.bind(Constructor, Ctor)), false);
            auto& Types = Session.typeTable();
            const auto Handle = Types.internNominal(Def, hir::TypeFlags::None);
            const auto Field = [&](std::string_view Spelling, hir::Qualifier Qual)
            {
                const auto Id = core::NamePool::instance().intern(Spelling);
                const auto Member = Session.allocateDefId(Module, {.OwnerDef = Def, .LexicalScope = Root, .Kind = SemDeclKind::Field, .Name = Id, .Visibility = frontend::ast::VisibilityKind::Private, .IsTemplate = true, .IsSynthesized = true, .Origin = {.Source = Source->sourceId()}});
                return hir::FieldMeta{.FieldDef = Member, .OwnerType = Handle, .Name = Id, .FieldType = Types.internPointer(Types.builtinInt(8U, hir::Signedness::Unsigned), Qual)};
            };
            const std::array Fields{Field("frame", hir::Qualifier::Mut), Field("dispatch", hir::Qualifier::Const)};
            Session.storeNominalInfo(Handle, {.Type = Handle, .Fields = Fields, .LayerDeinit = {Drop}, .HasUserConstructor = true, .HasUserDeinit = true});
            if (Kind == WellKnownItemKind::TaskType)
            {
                Session.typeTable().bindTaskTemplate(Def);
            }
            else
            {
                Session.typeTable().bindGeneratorTemplate(Def, Kind == WellKnownItemKind::GeneratorType ? hir::GeneratorKind::Sync : hir::GeneratorKind::Async);
            }
            return true;
        };
        using enum WellKnownItemKind;
        return Bind("Task", TaskType, TaskCtor) && Bind("Generator", GeneratorType, GeneratorCtor) && Bind("AsyncGenerator", AsyncGeneratorType, AsyncGeneratorCtor);
    }
} // namespace ink::sema::test

#endif
