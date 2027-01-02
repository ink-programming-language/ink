#include "ink/sema/expand/decl_expander.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::sema
{
    namespace
    {
        std::optional<WellKnownItemKind> findBuiltinTopLevelKind(std::string_view Name) noexcept
        {
            for (const auto& Entry : BuiltinSourceDecls)
            {
                if (Entry.Name == Name)
                {
                    return Entry.Kind;
                }
            }
            return std::nullopt;
        }

        bool bindCoroutineHandleDecl(SemaSession& Session, ModuleId OwnerMod, std::string_view PackageLabel, std::string_view HandleName, WellKnownItemKind TypeKind, WellKnownItemKind CtorKind, std::optional<WellKnownItemKind> NextKind, std::optional<hir::GeneratorKind> GenKind)
        {
            const SourceModuleProvider* SrcMod = Session.getSourceModule(OwnerMod);
            INK_RETURN_IF(SrcMod == nullptr, false);
            const core::SourceId ModSource = SrcMod->sourceId();
            const hir::DefId ModDef = SrcMod->moduleDef();
            auto& Items = Session.wellKnownItems();
            auto& Pool = core::NamePool::instance();
            auto& Types = Session.typeTable();

            const SemDeclHeader* HandleHdr = nullptr;
            for (const SemDeclHeader& Header : Session.declHeadersInModule(OwnerMod))
            {
                if (Header.OwnerDef == ModDef && Header.Kind == SemDeclKind::Struct && Header.Visibility == frontend::ast::VisibilityKind::Public && Header.IsTemplate && Header.Name != core::NAME_None && Pool.text(Header.Name) == HandleName)
                {
                    if (HandleHdr != nullptr)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, HandleName, PackageLabel);
                        return false;
                    }
                    HandleHdr = &Header;
                }
            }
            if (HandleHdr == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, HandleName, PackageLabel);
                return false;
            }

            const auto MembersRes = Session.unwrapModuleLoad(Session.getExpandedContainer(HandleHdr->Def, nullptr));
            const ExpandedContainer* Members = MembersRes ? *MembersRes : nullptr;
            if (Members == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(HandleHdr->Origin.Source, HandleHdr->Origin.Span, HandleName, "missing handle member container");
                return false;
            }

            hir::DefId FrameDef;
            hir::DefId DispatchDef;
            hir::DefId CtorDef;
            hir::DefId DeinitDef;
            hir::DefId MoveAssignDef;
            hir::DefId NextDef;
            std::vector<hir::DefId> FieldDefs;
            for (const hir::DefId MemberDef : Members->OrderedDecls)
            {
                const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MemberDef);
                if (MHdr == nullptr)
                {
                    continue;
                }
                const std::string_view MName = MHdr->Name != core::NAME_None ? Pool.text(MHdr->Name) : std::string_view{};
                if (MHdr->Kind == SemDeclKind::Field && !MHdr->IsStatic)
                {
                    FieldDefs.push_back(MemberDef);
                    if (MName == "frame" && MHdr->Visibility == frontend::ast::VisibilityKind::Private)
                    {
                        FrameDef = MemberDef;
                    }
                    else if (MName == "dispatch" && MHdr->Visibility == frontend::ast::VisibilityKind::Private)
                    {
                        DispatchDef = MemberDef;
                    }
                }
                else if (MHdr->Kind == SemDeclKind::Constructor && MHdr->Visibility == frontend::ast::VisibilityKind::Private && !CtorDef.valid())
                {
                    CtorDef = MemberDef;
                }
                else if (MHdr->Kind == SemDeclKind::DeinitMethod && !DeinitDef.valid())
                {
                    DeinitDef = MemberDef;
                }
                else if (MHdr->Kind == SemDeclKind::Method && MHdr->Visibility == frontend::ast::VisibilityKind::Public && !MHdr->IsStatic && !MHdr->IsAsync && !MHdr->IsGenerator && MName == "__move_assign__" && !MoveAssignDef.valid())
                {
                    MoveAssignDef = MemberDef;
                }
                else if (NextKind.has_value() && MHdr->Kind == SemDeclKind::Method && MHdr->Visibility == frontend::ast::VisibilityKind::Public && !MHdr->IsStatic && !MHdr->IsAsync && !MHdr->IsGenerator && MName == "next" && !NextDef.valid())
                {
                    NextDef = MemberDef;
                }
            }

            if (FieldDefs.size() != 2U || FieldDefs[0] != FrameDef || FieldDefs[1] != DispatchDef || !CtorDef.valid() || !DeinitDef.valid())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(HandleHdr->Origin.Source, HandleHdr->Origin.Span, HandleName, "expected private fields (frame: *u8, dispatch: *const u8), private __construct__, and __deinit__");
                return false;
            }
            const auto CheckRawBytePtrField = [&](hir::DefId FieldDef, bool ExpectConst) -> bool
            {
                const SemDeclHeader* FHdr = Session.findLoadedDeclHeader(FieldDef);
                const auto* VarAst = (FHdr != nullptr && FHdr->AstDecl != nullptr && FHdr->AstDecl->getKind() == frontend::ast::DeclKind::Var) ? frontend::ast::cast<frontend::ast::VarDecl>(FHdr->AstDecl) : nullptr;
                const auto* FieldType = (VarAst != nullptr && !VarAst->Bindings.empty()) ? VarAst->Bindings.front().Type : nullptr;
                if (FieldType == nullptr || FieldType->getKind() != frontend::ast::TypeKind::Pointer)
                {
                    return false;
                }
                const auto* PtrTy = frontend::ast::cast<frontend::ast::PointerType>(FieldType);
                if (PtrTy->IsConst != ExpectConst || PtrTy->Inner == nullptr || PtrTy->Inner->getKind() != frontend::ast::TypeKind::Named)
                {
                    return false;
                }
                const auto* Named = frontend::ast::cast<frontend::ast::NamedType>(PtrTy->Inner);
                return Named->Segments.size() == 1U && Named->Segments[0].Suffixes.empty() && Named->Segments[0].name() != nullptr && Named->Segments[0].name()->isIdentifier() && Pool.text(Named->Segments[0].name()->identifier()) == "u8";
            };
            if (!CheckRawBytePtrField(FrameDef, false) || !CheckRawBytePtrField(DispatchDef, true))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(HandleHdr->Origin.Source, HandleHdr->Origin.Span, HandleName, "expected private fields (frame: *u8, dispatch: *const u8)");
                return false;
            }
            if (NextKind.has_value())
            {
                if (!NextDef.valid())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(HandleHdr->Origin.Source, HandleHdr->Origin.Span, std::string(HandleName) + ".next", PackageLabel);
                    return false;
                }
                const SemDeclHeader* NextHdr = Session.findLoadedDeclHeader(NextDef);
                const auto* NextAst = NextHdr != nullptr && NextHdr->AstDecl != nullptr && NextHdr->AstDecl->getKind() == frontend::ast::DeclKind::Func ? frontend::ast::cast<frontend::ast::FuncDecl>(NextHdr->AstDecl) : nullptr;
                bool NextRetOk = false;
                if (NextAst != nullptr && NextAst->ReturnType != nullptr && NextAst->ReturnType->getKind() == frontend::ast::TypeKind::Named)
                {
                    const auto* RetNamed = frontend::ast::cast<frontend::ast::NamedType>(NextAst->ReturnType);
                    if (!RetNamed->Segments.empty() && RetNamed->Segments.back().name() != nullptr && RetNamed->Segments.back().name()->isIdentifier() && Pool.text(RetNamed->Segments.back().name()->identifier()) == "Task" && RetNamed->Segments.back().Suffixes.size() == 1U && RetNamed->Segments.back().Suffixes[0].genericArgs() != nullptr && RetNamed->Segments.back().Suffixes[0].genericArgs()->size() == 1U)
                    {
                        NextRetOk = true;
                    }
                }
                if (NextAst == nullptr || !NextAst->Receiver || NextAst->Receiver->Modifier != frontend::ast::RefModifierKind::Ref || !NextAst->Params.Params.empty() || NextAst->Body == nullptr || !NextAst->Body->Statements.empty() || !NextRetOk)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapMethodSignatureMismatch>(NextHdr ? NextHdr->Origin.Source : ModSource, NextHdr ? NextHdr->Origin.Span : core::SourceRange{}, "next", HandleName, "expected public func next(&self) -> Task[optional[T]] {}");
                    return false;
                }
            }

            if (!Items.bind(TypeKind, HandleHdr->Def) || !Items.bind(CtorKind, CtorDef))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(HandleHdr->Origin.Source, HandleHdr->Origin.Span, HandleName, PackageLabel);
                return false;
            }
            if (NextKind.has_value() && !Items.bind(*NextKind, NextDef))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(HandleHdr->Origin.Source, HandleHdr->Origin.Span, std::string(HandleName) + ".next", PackageLabel);
                return false;
            }

            if (GenKind.has_value())
            {
                Types.bindGeneratorTemplate(HandleHdr->Def, *GenKind);
            }
            else
            {
                Types.bindTaskTemplate(HandleHdr->Def);
            }

            const hir::TypeId HandleNom = Types.internNominal(HandleHdr->Def, hir::TypeFlags::None);
            const hir::TypeId U8 = Types.builtinInt(8U, hir::Signedness::Unsigned);
            const std::array Fields{
                hir::FieldMeta{.FieldDef = FrameDef, .OwnerType = HandleNom, .Name = Pool.intern("frame"), .FieldType = Types.internPointer(U8, hir::Qualifier::Mut)},
                hir::FieldMeta{.FieldDef = DispatchDef, .OwnerType = HandleNom, .Name = Pool.intern("dispatch"), .FieldType = Types.internPointer(U8, hir::Qualifier::Const)},
            };
            const hir::ResolvedMethodRef MoveAssignRef = MoveAssignDef.valid() ? hir::ResolvedMethodRef{MoveAssignDef, nullptr} : hir::ResolvedMethodRef{};
            Session.storeNominalInfo(HandleNom, {.Type = HandleNom, .Fields = Fields, .MoveAssign = MoveAssignRef, .LayerDeinit = {DeinitDef, nullptr}, .HasUserConstructor = true, .HasUserMoveAssign = MoveAssignDef.valid(), .HasUserDeinit = true});
            return true;
        }
        ScopeId ensureModuleRootScope(SemaSession& Session, ModuleId ModId)
        {
            SourceModuleProvider* Mod = Session.getSourceModule(ModId);
            INK_CHECK(Mod != nullptr);
            if (!Mod->rootScope().valid())
            {
                const ScopeId PreludeScope = Session.nameResolver().createScope({}, ModId, ScopeKind::Prelude);
                const ScopeId RootScope = Session.nameResolver().createScope(PreludeScope, ModId, ScopeKind::ModuleRoot, Mod->moduleDef());
                Mod->setRootScope(RootScope);
            }
            return Mod->rootScope();
        }

        bool bindUniqueWellKnown(SemaSession& Session, WellKnownItemKind Kind, const SemDeclHeader& Header, std::string_view ItemName, std::string_view PackageLabel)
        {
            auto& Items = Session.wellKnownItems();
            if (const auto Existing = Items.tryGet(Kind); Existing.has_value() && *Existing != Header.Def)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, ItemName, PackageLabel);
                return false;
            }
            if (!Items.bind(Kind, Header.Def))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, ItemName, PackageLabel);
                return false;
            }
            return true;
        }

        bool verifyEmptyIntrinsicBody(SemaSession& Session, const SemDeclHeader& Header, std::size_t ExpectedParams, bool ExpectTemplate, std::string_view PackageLabel)
        {
            const auto* FnAst = Header.AstDecl != nullptr && Header.AstDecl->getKind() == frontend::ast::DeclKind::Func ? frontend::ast::cast<frontend::ast::FuncDecl>(Header.AstDecl) : nullptr;
            if (FnAst == nullptr || Header.IsTemplate != ExpectTemplate || FnAst->Params.Params.size() != ExpectedParams || FnAst->Params.HasCVariadic || FnAst->Body == nullptr || !FnAst->Body->Statements.empty())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapMethodSignatureMismatch>(Header.Origin.Source, Header.Origin.Span, core::NamePool::instance().text(Header.Name), PackageLabel, "unexpected intrinsic signature or non-empty placeholder body");
                return false;
            }
            return true;
        }
    } // namespace

    void DeclExpander::registerBuiltinAttributes(SemaSession& Session, ModuleId BuiltinModule)
    {
        SourceModuleProvider* BuiltinMod = Session.getSourceModule(BuiltinModule);
        INK_CHECK(BuiltinMod != nullptr);
        const ScopeId RootScope = ensureModuleRootScope(Session, BuiltinModule);
        const HygieneId RootHygiene = Session.hygieneTable().rootHygieneForModule(BuiltinModule);

        for (const auto& AttrDesc : builtinAttributes())
        {
            const core::Name Name = core::NamePool::instance().intern(AttrDesc.Name);
            if (Session.nameResolver().scope(RootScope).Symbols.contains(Name))
            {
                continue;
            }
            SemDeclHeader Header;
            Header.OwnerDef = BuiltinMod->moduleDef();
            Header.LexicalScope = RootScope;
            Header.Kind = SemDeclKind::Attribute;
            Header.Name = Name;
            Header.Visibility = frontend::ast::VisibilityKind::Public;
            Header.Hygiene = RootHygiene;
            Header.Origin.KeywordOriginModule = BuiltinModule;
            const hir::DefId Def = Session.allocateDefId(BuiltinModule, std::move(Header));

            AttributeDef Attr;
            Attr.AttrDefId = Def;
            Attr.BuiltinKind = AttrDesc.Kind;
            Attr.TargetMaskByScope = AttrDesc.Masks;
            Attr.IsRepeatable = AttrDesc.Repeatable;
            Attr.RawIdentifierArgs = AttrDesc.Shape == BuiltinArgShape::LintNames;
            static_cast<void>(Session.registerCustomAttribute(Attr));

            ScopeBindingEntry Entry;
            Entry.Def = Def;
            Entry.Hygiene = RootHygiene;
            Session.nameResolver().scope(RootScope).Symbols[Name].push_back(Entry);
        }
    }

    void DeclExpander::registerBuiltinPrimitives(SemaSession& Session, ModuleId BuiltinModId)
    {
        SourceModuleProvider* BuiltinMod = Session.getSourceModule(BuiltinModId);
        INK_RETURN_IF(BuiltinMod == nullptr);
        const ScopeId RootScope = ensureModuleRootScope(Session, BuiltinModId);
        const HygieneId RootHygiene = Session.hygieneTable().rootHygieneForModule(BuiltinModId);
        auto& Pool = core::NamePool::instance();

        for (const auto& Form : SpecialForms)
        {
            if (Session.wellKnownItems().isBound(Form.Kind))
            {
                continue;
            }
            const core::Name Name = Pool.intern(Form.Name);
            if (Session.nameResolver().scope(RootScope).Symbols.contains(Name))
            {
                continue;
            }
            SemDeclHeader Header;
            Header.OwnerDef = BuiltinMod->moduleDef();
            Header.LexicalScope = RootScope;
            Header.Kind = SemDeclKind::BuiltinIntrinsic;
            Header.Name = Name;
            Header.Visibility = frontend::ast::VisibilityKind::Public;
            Header.Hygiene = RootHygiene;
            Header.Origin.KeywordOriginModule = BuiltinModId;
            const hir::DefId Def = Session.allocateDefId(BuiltinModId, std::move(Header));
            static_cast<void>(Session.wellKnownItems().bind(Form.Kind, Def));

            ScopeBindingEntry Entry;
            Entry.Def = Def;
            Entry.Hygiene = RootHygiene;
            Session.nameResolver().scope(RootScope).Symbols[Name].push_back(Entry);
        }
    }

    bool DeclExpander::bindBuiltinModuleDeclarations(SemaSession& Session, ModuleId BuiltinModId)
    {
        const SourceModuleProvider* BuiltinMod = Session.getSourceModule(BuiltinModId);
        INK_RETURN_IF(BuiltinMod == nullptr, false);
        const core::SourceId ModSource = BuiltinMod->sourceId();
        const hir::DefId ModDef = BuiltinMod->moduleDef();
        auto& Items = Session.wellKnownItems();
        auto& Pool = core::NamePool::instance();
        bool AllOk = true;

        for (const SemDeclHeader& Header : Session.declHeadersInModule(BuiltinModId))
        {
            if (Header.OwnerDef != ModDef || Header.Name == core::NAME_None)
            {
                continue;
            }
            const std::string_view NameText = Pool.text(Header.Name);
            const auto Kind = findBuiltinTopLevelKind(NameText);
            if (!Kind.has_value())
            {
                continue;
            }
            if (const auto Existing = Items.tryGet(*Kind); Existing.has_value() && *Existing != Header.Def)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, NameText, core::BuiltinModulePath);
                AllOk = false;
                continue;
            }
            if (!Items.bind(*Kind, Header.Def))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, NameText, core::BuiltinModulePath);
                AllOk = false;
            }
            else if (WellKnownItems::isComptimeOnlyBuiltinKind(*Kind))
            {
                const hir::TypeId Nom = Session.typeTable().internNominal(Header.Def, hir::TypeFlags::None);
                Session.typeTable().updateNominalFlags(Nom, hir::TypeFlags::IsComptimeOnly);
            }
            else if (WellKnownItems::isRuntimeReflectHandleKind(*Kind))
            {
                Session.typeTable().bindRuntimeReflectHandle(Header.Def);
                const hir::TypeId Nom = Session.typeTable().internNominal(Header.Def, hir::TypeFlags::None);
                Session.typeTable().updateNominalFlags(Nom, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
            }
        }

        if (const auto StrDef = Items.tryGet(WellKnownItemKind::StringType))
        {
            Session.typeTable().bindBuiltinStringDef(*StrDef);
        }
        const auto SliceDef = Items.tryGet(WellKnownItemKind::SliceType);
        const auto MutSliceDef = Items.tryGet(WellKnownItemKind::MutSliceType);
        if (SliceDef && MutSliceDef)
        {
            Session.typeTable().bindBuiltinSliceDefs(*SliceDef, *MutSliceDef);
        }

        const auto BindField = [&](std::optional<hir::DefId> HostDef, std::string_view FieldName, WellKnownItemKind FieldKind)
        {
            INK_RETURN_IF(!HostDef.has_value());
            const auto ContRes = Session.unwrapModuleLoad(Session.getExpandedContainer(*HostDef, nullptr));
            const ExpandedContainer* Cont = ContRes ? *ContRes : nullptr;
            INK_RETURN_IF(Cont == nullptr);
            for (const hir::DefId MDef : Cont->OrderedDecls)
            {
                const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                if (MHdr && MHdr->Kind == SemDeclKind::Field && Pool.text(MHdr->Name) == FieldName)
                {
                    static_cast<void>(Items.bind(FieldKind, MDef));
                    break;
                }
            }
        };
        BindField(SliceDef, "data", WellKnownItemKind::SliceDataField);
        BindField(SliceDef, "count", WellKnownItemKind::SliceCountField);
        BindField(MutSliceDef, "data", WellKnownItemKind::MutSliceDataField);
        BindField(MutSliceDef, "count", WellKnownItemKind::MutSliceCountField);
        BindField(Items.tryGet(WellKnownItemKind::StringType), "data", WellKnownItemKind::StringDataField);
        BindField(Items.tryGet(WellKnownItemKind::StringType), "taggedLen", WellKnownItemKind::StringTaggedLenField);

        // Bind SliceFromRawParts / MutSliceFromRawParts compiler intrinsics.
        const auto RegisterSliceRawParts = [&](std::optional<hir::DefId> HostDef, WellKnownItemKind IntrinsicKind)
        {
            INK_RETURN_IF(!HostDef.has_value() || Items.isBound(IntrinsicKind));
            const auto* HostHdr = Session.findLoadedDeclHeader(*HostDef);
            INK_RETURN_IF(HostHdr == nullptr);
            const auto ContRes = Session.unwrapModuleLoad(Session.getExpandedContainer(*HostDef, nullptr));
            const auto* Cont = ContRes ? *ContRes : nullptr;
            const ScopeId MemberScope = Cont != nullptr ? Cont->ContainerScope : HostHdr->LexicalScope;
            const core::Name Name = Pool.intern("fromRawParts");
            SemDeclHeader Hdr;
            Hdr.OwnerDef = *HostDef;
            Hdr.LexicalScope = MemberScope;
            Hdr.Kind = SemDeclKind::BuiltinIntrinsic;
            Hdr.Name = Name;
            Hdr.Visibility = frontend::ast::VisibilityKind::Public;
            Hdr.IsStatic = true;
            Hdr.Hygiene = HostHdr->Hygiene;
            Hdr.Origin.KeywordOriginModule = BuiltinModId;
            const hir::DefId Def = Session.allocateDefId(BuiltinModId, std::move(Hdr));
            static_cast<void>(Items.bind(IntrinsicKind, Def));
            ScopeBindingEntry Entry;
            Entry.Def = Def;
            Entry.Hygiene = HostHdr->Hygiene;
            Session.nameResolver().scope(MemberScope).Symbols[Name].push_back(Entry);
        };
        RegisterSliceRawParts(SliceDef, WellKnownItemKind::SliceFromRawParts);
        RegisterSliceRawParts(MutSliceDef, WellKnownItemKind::MutSliceFromRawParts);

        // Bind AttrInfo.asRecord -> AttrInfoAsRecordIntrinsic.
        if (const auto AttrInfoDef = Items.tryGet(WellKnownItemKind::AttrInfoStruct))
        {
            const auto ContRes = Session.unwrapModuleLoad(Session.getExpandedContainer(*AttrInfoDef, nullptr));
            if (const ExpandedContainer* Cont = ContRes ? *ContRes : nullptr)
            {
                for (const hir::DefId MDef : Cont->OrderedDecls)
                {
                    const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                    if (MHdr && MHdr->Kind == SemDeclKind::Method && Pool.text(MHdr->Name) == "asRecord")
                    {
                        static_cast<void>(Items.bind(WellKnownItemKind::AttrInfoAsRecordIntrinsic, MDef));
                        break;
                    }
                }
            }
        }

        // Report any missing top-level required bootstrap declarations right away.
        for (const auto& Entry : BuiltinSourceDecls)
        {
            if (!Items.isBound(Entry.Kind))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, Entry.Name, core::BuiltinModulePath);
                AllOk = false;
            }
        }
        return AllOk;
    }

    bool DeclExpander::bindCoreModuleDeclarations(SemaSession& Session, std::span<const ModuleId> CoreModules)
    {
        auto& Items = Session.wellKnownItems();
        auto& Pool = core::NamePool::instance();
        bool AllOk = true;
        core::SourceId FallbackSource;

        const bool RequireComplete = Session.options().Mode == BootstrapMode::BuildingCore && Items.isBound(WellKnownItemKind::OptionalType);
        const auto Bind = [&](const SemDeclHeader& Header, const CorePreludeDescriptor& Spec, bool IsPrivate)
        {
            if (Spec.Kind == WellKnownItemKind::AllocArrayCopyFunc || Spec.Kind == WellKnownItemKind::AllocArrayDefaultFunc)
            {
                const auto* Fn = frontend::ast::dynCast<frontend::ast::FuncDecl>(Header.AstDecl);
                INK_RETURN_IF(!Fn || Fn->Params.Params.size() != Spec.Signature.arity(), );
            }
            if (Header.Kind != Spec.DeclKind || (Header.Visibility == frontend::ast::VisibilityKind::Public) == IsPrivate || ((RequireComplete || IsPrivate) && !WellKnownItems::matchesBootstrapSignature(Header, Spec.Signature, IsPrivate)))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Header.Origin.Source, Header.Origin.Span, Spec.Name, "core declaration, visibility, signature or placeholder mismatch");
                AllOk = false;
                return;
            }
            if (!Items.bind(Spec.Kind, Header.Def))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, Spec.Name, core::CoreModulePath);
                AllOk = false;
            }
        };

        for (const ModuleId CoreModId : CoreModules)
        {
            const SourceModuleProvider* SrcMod = Session.getSourceModule(CoreModId);
            if (SrcMod == nullptr)
            {
                continue;
            }
            if (!FallbackSource.valid())
            {
                FallbackSource = SrcMod->sourceId();
            }
            const hir::DefId ModDef = SrcMod->moduleDef();
            for (const SemDeclHeader& Header : Session.declHeadersInModule(CoreModId))
            {
                if (Header.OwnerDef != ModDef || Header.Name == core::NAME_None)
                {
                    continue;
                }
                const std::string_view NameText = Pool.text(Header.Name);
                for (const auto& Spec : CorePreludeExports)
                {
                    if (NameText == Spec.Name)
                    {
                        Bind(Header, Spec, false);
                    }
                }
                for (const auto& Spec : CoreIntrinsics)
                {
                    if (NameText == Spec.Name)
                    {
                        Bind(Header, Spec, true);
                    }
                }
                for (const auto& Spec : OptionalCoreIntrinsics)
                {
                    if (NameText == Spec.Name)
                    {
                        Bind(Header, Spec, true);
                    }
                }
            }
        }

        if (RequireComplete)
        {
            const auto Require = [&](const CorePreludeDescriptor& Spec)
            {
                if (!Items.isBound(Spec.Kind))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(FallbackSource, {}, Spec.Name, core::CoreModulePath);
                    AllOk = false;
                }
            };
            for (const auto& Spec : CorePreludeExports)
            {
                Require(Spec);
            }
            for (const auto& Spec : CoreIntrinsics)
            {
                Require(Spec);
            }
            AllOk &= Items.verifyCoreModuleBindings(Session, CoreModules);
        }
        return AllOk;
    }

    bool DeclExpander::bindTaskModuleDeclarations(SemaSession& Session, ModuleId TaskModule)
    {
        return bindCoroutineHandleDecl(Session, TaskModule, core::TaskModulePath, "Task", WellKnownItemKind::TaskType, WellKnownItemKind::TaskCtor, std::nullopt, std::nullopt);
    }

    bool DeclExpander::bindIterModuleDeclarations(SemaSession& Session, ModuleId IterModule)
    {
        const bool GenOk = bindCoroutineHandleDecl(Session, IterModule, core::IterModulePath, "Generator", WellKnownItemKind::GeneratorType, WellKnownItemKind::GeneratorCtor, std::nullopt, hir::GeneratorKind::Sync);
        const bool AsyncGenOk = bindCoroutineHandleDecl(Session, IterModule, core::IterModulePath, "AsyncGenerator", WellKnownItemKind::AsyncGeneratorType, WellKnownItemKind::AsyncGeneratorCtor, WellKnownItemKind::AsyncGeneratorNext, hir::GeneratorKind::Async);
        return GenOk && AsyncGenOk;
    }

    bool DeclExpander::bindCollectionsModuleDeclarations(SemaSession& Session, ModuleId CollectionsModule)
    {
        const SourceModuleProvider* SrcMod = Session.getSourceModule(CollectionsModule);
        INK_RETURN_IF(SrcMod == nullptr, false);
        const hir::DefId ModDef = SrcMod->moduleDef();
        auto& Pool = core::NamePool::instance();
        const SemDeclHeader* Found = nullptr;
        for (const SemDeclHeader& Header : Session.declHeadersInModule(CollectionsModule))
        {
            if (Header.OwnerDef == ModDef && Header.Kind == SemDeclKind::Function && Header.Visibility == frontend::ast::VisibilityKind::Private && Header.Name != core::NAME_None && Pool.text(Header.Name) == "__ink_take_buffer_element")
            {
                if (Found != nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, "__ink_take_buffer_element", core::CollectionsModulePath);
                    return false;
                }
                Found = &Header;
            }
        }
        if (Found == nullptr)
        {
            return true;
        }
        if (!verifyEmptyIntrinsicBody(Session, *Found, 2U, true, core::CollectionsModulePath))
        {
            return false;
        }
        return bindUniqueWellKnown(Session, WellKnownItemKind::TakeBufferElementIntrinsic, *Found, "__ink_take_buffer_element", core::CollectionsModulePath);
    }

    bool DeclExpander::bindAtomicModuleDeclarations(SemaSession& Session, ModuleId AtomicModule)
    {
        const SourceModuleProvider* SrcMod = Session.getSourceModule(AtomicModule);
        INK_RETURN_IF(SrcMod == nullptr, false);
        const core::SourceId ModSource = SrcMod->sourceId();
        const hir::DefId ModDef = SrcMod->moduleDef();
        auto& Items = Session.wellKnownItems();
        auto& Pool = core::NamePool::instance();
        bool AllOk = true;
        const SemDeclHeader* MemoryOrderHdr = nullptr;

        struct AtomicIntrinsicSpec
        {
                std::string_view Name;
                WellKnownItemKind Kind;
                std::size_t Params;
                bool IsTemplate;
                bool Required;
        };
        static constexpr AtomicIntrinsicSpec AtomicIntrinsics[] = {
            {"__ink_atomic_load", WellKnownItemKind::AtomicLoadIntrinsic, 2U, true, true},
            {"__ink_atomic_store", WellKnownItemKind::AtomicStoreIntrinsic, 3U, true, true},
            {"__ink_atomic_exchange", WellKnownItemKind::AtomicExchangeIntrinsic, 3U, true, true},
            {"__ink_atomic_compare_exchange", WellKnownItemKind::AtomicCompareExchangeIntrinsic, 5U, true, true},
            {"__ink_atomic_compare_exchange_weak", WellKnownItemKind::AtomicCompareExchangeWeakIntrinsic, 5U, true, false},
            {"__ink_atomic_fetch_add", WellKnownItemKind::AtomicFetchAddIntrinsic, 3U, true, true},
            {"__ink_atomic_fetch_sub", WellKnownItemKind::AtomicFetchSubIntrinsic, 3U, true, true},
            {"__ink_atomic_fetch_and", WellKnownItemKind::AtomicFetchAndIntrinsic, 3U, true, true},
            {"__ink_atomic_fetch_or", WellKnownItemKind::AtomicFetchOrIntrinsic, 3U, true, true},
            {"__ink_atomic_fetch_xor", WellKnownItemKind::AtomicFetchXorIntrinsic, 3U, true, true},
            {"__ink_atomic_fetch_max", WellKnownItemKind::AtomicFetchMaxIntrinsic, 3U, true, false},
            {"__ink_atomic_fetch_min", WellKnownItemKind::AtomicFetchMinIntrinsic, 3U, true, false},
            {"__ink_atomic_fence", WellKnownItemKind::AtomicFenceIntrinsic, 1U, false, true},
        };

        for (const SemDeclHeader& Header : Session.declHeadersInModule(AtomicModule))
        {
            if (Header.OwnerDef != ModDef || Header.Name == core::NAME_None)
            {
                continue;
            }
            const std::string_view Name = Pool.text(Header.Name);
            if (Header.Kind == SemDeclKind::Enum && Header.Visibility == frontend::ast::VisibilityKind::Public && Name == "MemoryOrder")
            {
                MemoryOrderHdr = &Header;
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::MemoryOrderEnum, Header, "MemoryOrder", core::AtomicModulePath);
            }
            else if (Header.Kind == SemDeclKind::Struct && Header.Visibility == frontend::ast::VisibilityKind::Public && Header.IsTemplate && Name == "Atomic")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::AtomicType, Header, "Atomic", core::AtomicModulePath);
                const auto MembersRes = Session.unwrapModuleLoad(Session.getExpandedContainer(Header.Def, nullptr));
                if (const auto* Members = MembersRes ? *MembersRes : nullptr)
                {
                    for (const hir::DefId MDef : Members->OrderedDecls)
                    {
                        const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                        if (MHdr && MHdr->Kind == SemDeclKind::Method && MHdr->Name != core::NAME_None && Pool.text(MHdr->Name) == "compareExchange")
                        {
                            const auto* Fn = MHdr->AstDecl && MHdr->AstDecl->getKind() == frontend::ast::DeclKind::Func ? frontend::ast::cast<frontend::ast::FuncDecl>(MHdr->AstDecl) : nullptr;
                            if (Fn != nullptr && Fn->Params.Params.size() == 3U)
                            {
                                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::AtomicCompareExchangeOrder, *MHdr, "Atomic.compareExchange(3)", core::AtomicModulePath);
                            }
                            else if (Fn != nullptr && Fn->Params.Params.size() == 4U)
                            {
                                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::AtomicCompareExchangeOrders, *MHdr, "Atomic.compareExchange(4)", core::AtomicModulePath);
                            }
                        }
                    }
                }
            }
            else if (Header.Kind == SemDeclKind::Function && Header.Visibility == frontend::ast::VisibilityKind::Private)
            {
                for (const auto& Spec : AtomicIntrinsics)
                {
                    if (Name == Spec.Name)
                    {
                        if (verifyEmptyIntrinsicBody(Session, Header, Spec.Params, Spec.IsTemplate, core::AtomicModulePath))
                        {
                            AllOk &= bindUniqueWellKnown(Session, Spec.Kind, Header, Spec.Name, core::AtomicModulePath);
                        }
                        else
                        {
                            AllOk = false;
                        }
                        break;
                    }
                }
            }
        }

        if (MemoryOrderHdr == nullptr)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, "MemoryOrder", core::AtomicModulePath);
            AllOk = false;
        }
        else
        {
            const auto MembersRes = Session.unwrapModuleLoad(Session.getExpandedContainer(MemoryOrderHdr->Def, nullptr));
            if (const auto* Members = MembersRes ? *MembersRes : nullptr)
            {
                std::unordered_set<std::string_view> Variants;
                for (const hir::DefId MDef : Members->OrderedDecls)
                {
                    if (const auto* MHdr = Session.findLoadedDeclHeader(MDef); MHdr && MHdr->Kind == SemDeclKind::EnumVariant && MHdr->Name != core::NAME_None)
                    {
                        Variants.insert(Pool.text(MHdr->Name));
                    }
                }
                for (const std::string_view Req : {"Relaxed", "Consume", "Acquire", "Release", "AcqRel", "SeqCst"})
                {
                    if (!Variants.contains(Req))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(MemoryOrderHdr->Origin.Source, MemoryOrderHdr->Origin.Span, "MemoryOrder", "missing required variant '" + std::string(Req) + "'");
                        AllOk = false;
                    }
                }
            }
        }

        if (!Items.isBound(WellKnownItemKind::AtomicType))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, "Atomic", core::AtomicModulePath);
            AllOk = false;
        }
        for (const auto& Spec : AtomicIntrinsics)
        {
            if (Spec.Required && !Items.isBound(Spec.Kind))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, Spec.Name, core::AtomicModulePath);
                AllOk = false;
            }
        }
        return AllOk;
    }

    bool DeclExpander::bindConcurrencyModuleDeclarations(SemaSession& Session, ModuleId ConcurrencyModule)
    {
        const SourceModuleProvider* SrcMod = Session.getSourceModule(ConcurrencyModule);
        INK_RETURN_IF(SrcMod == nullptr, false);
        const core::SourceId ModSource = SrcMod->sourceId();
        const hir::DefId ModDef = SrcMod->moduleDef();
        auto& Items = Session.wellKnownItems();
        auto& Pool = core::NamePool::instance();
        bool AllOk = true;

        const auto BindMutexMethods = [&](const SemDeclHeader& HostHdr, std::string_view HostName, WellKnownItemKind LockKind, WellKnownItemKind TryLockKind)
        {
            const auto MembersRes = Session.unwrapModuleLoad(Session.getExpandedContainer(HostHdr.Def, nullptr));
            if (const auto* Members = MembersRes ? *MembersRes : nullptr)
            {
                for (const hir::DefId MDef : Members->OrderedDecls)
                {
                    const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                    if (MHdr && MHdr->Kind == SemDeclKind::Method && MHdr->Visibility == frontend::ast::VisibilityKind::Public && !MHdr->IsStatic && MHdr->Name != core::NAME_None)
                    {
                        const std::string_view MName = Pool.text(MHdr->Name);
                        if (MName == "lock")
                        {
                            AllOk &= bindUniqueWellKnown(Session, LockKind, *MHdr, std::string(HostName) + ".lock", core::ConcurrencyModulePath);
                        }
                        else if (MName == "tryLock")
                        {
                            AllOk &= bindUniqueWellKnown(Session, TryLockKind, *MHdr, std::string(HostName) + ".tryLock", core::ConcurrencyModulePath);
                        }
                    }
                }
            }
        };

        for (const SemDeclHeader& Header : Session.declHeadersInModule(ConcurrencyModule))
        {
            if (Header.OwnerDef != ModDef || Header.Name == core::NAME_None || Header.Visibility != frontend::ast::VisibilityKind::Public)
            {
                continue;
            }
            const std::string_view Name = Pool.text(Header.Name);
            if (Header.Kind == SemDeclKind::Struct && Name == "RawMutex")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RawMutexType, Header, "RawMutex", core::ConcurrencyModulePath);
                BindMutexMethods(Header, "RawMutex", WellKnownItemKind::RawMutexLock, WellKnownItemKind::RawMutexTryLock);
            }
            else if (Header.Kind == SemDeclKind::Struct && Name == "RawMutexGuard")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RawMutexGuardType, Header, "RawMutexGuard", core::ConcurrencyModulePath);
            }
            else if (Header.Kind == SemDeclKind::Struct && Name == "Mutex")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::MutexType, Header, "Mutex", core::ConcurrencyModulePath);
                BindMutexMethods(Header, "Mutex", WellKnownItemKind::MutexLock, WellKnownItemKind::MutexTryLock);
            }
            else if (Header.Kind == SemDeclKind::Struct && Name == "MutexGuard")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::MutexGuardType, Header, "MutexGuard", core::ConcurrencyModulePath);
            }
            else if (Header.Kind == SemDeclKind::Struct && Name == "RwLock")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RwLockType, Header, "RwLock", core::ConcurrencyModulePath);
                const auto MembersRes = Session.unwrapModuleLoad(Session.getExpandedContainer(Header.Def, nullptr));
                if (const auto* Members = MembersRes ? *MembersRes : nullptr)
                {
                    for (const hir::DefId MDef : Members->OrderedDecls)
                    {
                        const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                        if (MHdr && MHdr->Kind == SemDeclKind::Method && MHdr->Visibility == frontend::ast::VisibilityKind::Public && !MHdr->IsStatic && MHdr->Name != core::NAME_None)
                        {
                            const std::string_view MName = Pool.text(MHdr->Name);
                            if (MName == "read")
                            {
                                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RwLockRead, *MHdr, "RwLock.read", core::ConcurrencyModulePath);
                            }
                            else if (MName == "tryRead")
                            {
                                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RwLockTryRead, *MHdr, "RwLock.tryRead", core::ConcurrencyModulePath);
                            }
                            else if (MName == "write")
                            {
                                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RwLockWrite, *MHdr, "RwLock.write", core::ConcurrencyModulePath);
                            }
                            else if (MName == "tryWrite")
                            {
                                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RwLockTryWrite, *MHdr, "RwLock.tryWrite", core::ConcurrencyModulePath);
                            }
                        }
                    }
                }
            }
            else if (Header.Kind == SemDeclKind::Struct && Name == "RwLockReadGuard")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RwLockReadGuardType, Header, "RwLockReadGuard", core::ConcurrencyModulePath);
            }
            else if (Header.Kind == SemDeclKind::Struct && Name == "RwLockWriteGuard")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::RwLockWriteGuardType, Header, "RwLockWriteGuard", core::ConcurrencyModulePath);
            }
        }

        for (const auto& [Kind, Name] : std::array<std::pair<WellKnownItemKind, std::string_view>, 8U>{{
                 {WellKnownItemKind::RawMutexType, "RawMutex"},
                 {WellKnownItemKind::RawMutexGuardType, "RawMutexGuard"},
                 {WellKnownItemKind::RawMutexLock, "RawMutex.lock"},
                 {WellKnownItemKind::RawMutexTryLock, "RawMutex.tryLock"},
                 {WellKnownItemKind::MutexType, "Mutex"},
                 {WellKnownItemKind::MutexGuardType, "MutexGuard"},
                 {WellKnownItemKind::MutexLock, "Mutex.lock"},
                 {WellKnownItemKind::MutexTryLock, "Mutex.tryLock"},
             }})
        {
            if (!Items.isBound(Kind))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, Name, core::ConcurrencyModulePath);
                AllOk = false;
            }
        }
        return AllOk;
    }

    bool DeclExpander::bindDebugModuleDeclarations(SemaSession& Session, ModuleId DebugModule)
    {
        const SourceModuleProvider* SrcMod = Session.getSourceModule(DebugModule);
        INK_RETURN_IF(SrcMod == nullptr, false);
        const hir::DefId ModDef = SrcMod->moduleDef();
        auto& Pool = core::NamePool::instance();
        bool AllOk = true;
        for (const SemDeclHeader& Header : Session.declHeadersInModule(DebugModule))
        {
            if (Header.OwnerDef != ModDef || Header.Name == core::NAME_None || Header.Visibility != frontend::ast::VisibilityKind::Public)
            {
                continue;
            }
            if (Header.Kind == SemDeclKind::Function && Pool.text(Header.Name) == "isDebugBuild")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::IsDebugBuildFunc, Header, "isDebugBuild", core::DebugModulePath);
            }
        }
        return AllOk;
    }

    bool DeclExpander::bindTaskSyncModuleDeclarations(SemaSession& Session, ModuleId TaskSyncModule)
    {
        const SourceModuleProvider* SrcMod = Session.getSourceModule(TaskSyncModule);
        INK_RETURN_IF(SrcMod == nullptr, false);
        const hir::DefId ModDef = SrcMod->moduleDef();
        auto& Pool = core::NamePool::instance();
        bool AllOk = true;
        for (const SemDeclHeader& Header : Session.declHeadersInModule(TaskSyncModule))
        {
            if (Header.OwnerDef != ModDef || Header.Name == core::NAME_None || Header.Visibility != frontend::ast::VisibilityKind::Public)
            {
                continue;
            }
            const std::string_view Name = Pool.text(Header.Name);
            if (Header.Kind == SemDeclKind::Struct && Name == "AsyncMutex")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::AsyncMutexType, Header, "AsyncMutex", core::TaskSyncModulePath);
                const auto MembersRes = Session.unwrapModuleLoad(Session.getExpandedContainer(Header.Def, nullptr));
                if (const auto* Members = MembersRes ? *MembersRes : nullptr)
                {
                    for (const hir::DefId MDef : Members->OrderedDecls)
                    {
                        const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                        if (MHdr && MHdr->Kind == SemDeclKind::Method && MHdr->Visibility == frontend::ast::VisibilityKind::Public && !MHdr->IsStatic && MHdr->Name != core::NAME_None)
                        {
                            const std::string_view MName = Pool.text(MHdr->Name);
                            if (MName == "lock")
                            {
                                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::AsyncMutexLock, *MHdr, "AsyncMutex.lock", core::TaskSyncModulePath);
                            }
                            else if (MName == "tryLock")
                            {
                                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::AsyncMutexTryLock, *MHdr, "AsyncMutex.tryLock", core::TaskSyncModulePath);
                            }
                        }
                    }
                }
            }
            else if (Header.Kind == SemDeclKind::Struct && Name == "AsyncMutexGuard")
            {
                AllOk &= bindUniqueWellKnown(Session, WellKnownItemKind::AsyncMutexGuardType, Header, "AsyncMutexGuard", core::TaskSyncModulePath);
            }
        }
        return AllOk;
    }
} // namespace ink::sema
