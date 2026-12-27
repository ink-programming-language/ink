#include "ink/sema/expand/decl_expander.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/label_scope_stack.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ink::sema
{
    struct ComptimeForResumeState
    {
            std::size_t NextIterationIndex = 0;
            AttemptDiagnostics RetainedPrefixDiags;
            bool TrackPrefixSegments = false;
    };

    namespace
    {
        std::optional<hir::GenericArg> lookupBoundPackInScope(const SemaSession& Session, ScopeId Scope, core::Name Name) noexcept
        {
            for (ScopeId Cur = Scope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
            {
                const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                if (const auto It = Bound.find(Name); It != Bound.end())
                {
                    return It->second;
                }
            }
            return std::nullopt;
        }

        SemDeclKind methodDeclKind(const frontend::ast::FuncDecl& Fn)
        {
            INK_RETURN_IF(Fn.ExplicitInterfaceQualifier != nullptr, SemDeclKind::ExplicitInterfaceImplMethod);
            const auto Name = core::NamePool::instance().text(Fn.Name.identifier());
            INK_RETURN_IF(Name == protocolName(ProtocolMethod::Construct), SemDeclKind::Constructor);
            INK_RETURN_IF(Name == protocolName(ProtocolMethod::Init), SemDeclKind::InitHookMethod);
            INK_RETURN_IF(Name == protocolName(ProtocolMethod::Deinit), SemDeclKind::DeinitMethod);
            return SemDeclKind::Method;
        }

        struct BuiltinTopLevelBinding
        {
                std::string_view Name;
                WellKnownItemKind Kind;
        };

        inline constexpr BuiltinTopLevelBinding BuiltinTopLevelBindings[] = {
            {"slice", WellKnownItemKind::SliceType},
            {"mut_slice", WellKnownItemKind::MutSliceType},
            {"string", WellKnownItemKind::StringType},
            {"optional", WellKnownItemKind::OptionalType},
            {"CodeKind", WellKnownItemKind::CodeKindEnum},
            {"AttrRetention", WellKnownItemKind::AttrRetentionEnum},
            {"MetaTarget", WellKnownItemKind::MetaTargetEnum},
            {"DecoratorRole", WellKnownItemKind::DecoratorRoleEnum},
            {"DeclScope", WellKnownItemKind::DeclScopeEnum},
            {"TypeKind", WellKnownItemKind::TypeKindEnum},
            {"DiscriminantValue", WellKnownItemKind::DiscriminantValueStruct},
            {"AttrInfo", WellKnownItemKind::AttrInfoStruct},
            {"TemplateParamInfo", WellKnownItemKind::TemplateParamInfoStruct},
            {"ParamInfo", WellKnownItemKind::ParamInfoStruct},
            {"FieldInfo", WellKnownItemKind::FieldInfoStruct},
            {"MethodInfo", WellKnownItemKind::MethodInfoStruct},
            {"VariantInfo", WellKnownItemKind::VariantInfoStruct},
            {"TypeInfo", WellKnownItemKind::TypeInfoStruct},
            {"FuncInfo", WellKnownItemKind::FuncInfoStruct},
            {"ParamDeclInfo", WellKnownItemKind::ParamDeclInfoStruct},
            {"FieldDeclInfo", WellKnownItemKind::FieldDeclInfoStruct},
            {"VariantDeclInfo", WellKnownItemKind::VariantDeclInfoStruct},
            {"FuncDeclInfo", WellKnownItemKind::FuncDeclInfoStruct},
            {"VarDeclInfo", WellKnownItemKind::VarDeclInfoStruct},
            {"TypeDeclInfo", WellKnownItemKind::TypeDeclInfoStruct},
            {"WrapFuncInfo", WellKnownItemKind::WrapFuncInfoStruct},
            {"DeclInfo", WellKnownItemKind::DeclInfoStruct},
            {"TypeAugment", WellKnownItemKind::TypeAugmentStruct},
            {"InterfaceAugment", WellKnownItemKind::InterfaceAugmentStruct},
            {"FuncWrap", WellKnownItemKind::FuncWrapStruct},
            {"RuntimeTypeInfo", WellKnownItemKind::RuntimeTypeInfoStruct},
            {"RuntimeFieldInfo", WellKnownItemKind::RuntimeFieldInfoStruct},
            {"RuntimeMethodInfo", WellKnownItemKind::RuntimeMethodInfoStruct},
            {"RuntimeVariantInfo", WellKnownItemKind::RuntimeVariantInfoStruct},
            {"RuntimeTagInfo", WellKnownItemKind::RuntimeTagInfoStruct},
        };

        std::optional<WellKnownItemKind> findBuiltinTopLevelKind(std::string_view Name) noexcept
        {
            for (const auto& Entry : BuiltinTopLevelBindings)
            {
                if (Entry.Name == Name)
                {
                    return Entry.Kind;
                }
            }
            return std::nullopt;
        }
    } // namespace

    void DeclExpander::registerBuiltinPrimitives(SemaSession& Session, ModuleId BuiltinModId)
    {
        SourceModuleProvider* BuiltinMod = Session.getSourceModule(BuiltinModId);
        INK_RETURN_IF(BuiltinMod == nullptr);
        if (!BuiltinMod->rootScope().valid())
        {
            const ScopeId PreludeScope = Session.nameResolver().createScope({}, BuiltinModId, ScopeKind::Prelude);
            const ScopeId RootScope = Session.nameResolver().createScope(PreludeScope, BuiltinModId, ScopeKind::ModuleRoot, BuiltinMod->moduleDef());
            BuiltinMod->setRootScope(RootScope);
        }
        const ScopeId RootScope = BuiltinMod->rootScope();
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
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, NameText, "std.builtin");
                AllOk = false;
                continue;
            }
            if (!Items.bind(*Kind, Header.Def))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, NameText, "std.builtin");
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
            const ExpandedContainer* Cont = Session.findExpandedContainer(*HostDef, nullptr);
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
            const auto* Cont = Session.findExpandedContainer(*HostDef, nullptr);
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
            if (const ExpandedContainer* Cont = Session.findExpandedContainer(*AttrInfoDef, nullptr))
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
        for (const auto& Entry : BuiltinTopLevelBindings)
        {
            if (!Items.isBound(Entry.Kind))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, Entry.Name, "std.builtin");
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

        struct CoreBindingSpec
        {
                std::string_view Name;
                WellKnownItemKind Kind;
                SemDeclKind DeclKind;
                bool RequirePublic;
        };
        static constexpr CoreBindingSpec CoreSimpleSpecs[] = {
            {"Range", WellKnownItemKind::RangeType, SemDeclKind::Struct, true},
            {"RangeInclusive", WellKnownItemKind::RangeInclusiveType, SemDeclKind::Struct, true},
            {"RangeFrom", WellKnownItemKind::RangeFromType, SemDeclKind::Struct, true},
            {"RangeTo", WellKnownItemKind::RangeToType, SemDeclKind::Struct, true},
            {"RangeToInclusive", WellKnownItemKind::RangeToInclusiveType, SemDeclKind::Struct, true},
            {"RangeFull", WellKnownItemKind::RangeFullType, SemDeclKind::Struct, true},
            {"swap", WellKnownItemKind::SwapFunc, SemDeclKind::Function, true},
            {"freeArray", WellKnownItemKind::FreeArrayFunc, SemDeclKind::Function, true},
            {"__ink_index_unchecked", WellKnownItemKind::IndexUncheckedIntrinsic, SemDeclKind::Function, false},
            {"__ink_char_from_u32", WellKnownItemKind::CharFromU32Intrinsic, SemDeclKind::Function, false},
            {"__ink_swap", WellKnownItemKind::SwapIntrinsic, SemDeclKind::Function, false},
            {"__ink_default_init_element", WellKnownItemKind::DefaultInitElementIntrinsic, SemDeclKind::Function, false},
            {"__ink_copy_init_element", WellKnownItemKind::CopyInitElementIntrinsic, SemDeclKind::Function, false},
            {"__ink_float_to_string", WellKnownItemKind::FloatToStringIntrinsic, SemDeclKind::Function, false},
            {"__ink_raw_alloc_array", WellKnownItemKind::RawAllocArrayIntrinsic, SemDeclKind::Function, false},
            {"__ink_raw_free_array", WellKnownItemKind::RawFreeArrayIntrinsic, SemDeclKind::Function, false},
            {"__ink_ptr_byte_offset", WellKnownItemKind::PtrByteOffsetIntrinsic, SemDeclKind::Function, false},
            {"__ink_ptr_align_up", WellKnownItemKind::PtrAlignUpIntrinsic, SemDeclKind::Function, false},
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
                if (NameText == "allocArray" && Header.Kind == SemDeclKind::Function && Header.Visibility == frontend::ast::VisibilityKind::Public && Header.AstDecl != nullptr && Header.AstDecl->getKind() == frontend::ast::DeclKind::Func)
                {
                    const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(Header.AstDecl);
                    const std::size_t Arity = FnAst->Params.Params.size();
                    const std::optional<WellKnownItemKind> TargetKind = Arity == 1U ? std::optional{WellKnownItemKind::AllocArrayDefaultFunc} : (Arity == 2U ? std::optional{WellKnownItemKind::AllocArrayCopyFunc} : std::nullopt);
                    if (TargetKind.has_value())
                    {
                        if (const auto Existing = Items.tryGet(*TargetKind); Existing.has_value() && *Existing != Header.Def)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, "allocArray", "std.core");
                            AllOk = false;
                        }
                        else
                        {
                            static_cast<void>(Items.bind(*TargetKind, Header.Def));
                        }
                    }
                    continue;
                }
                for (const auto& Spec : CoreSimpleSpecs)
                {
                    if (NameText != Spec.Name || Header.Kind != Spec.DeclKind)
                    {
                        continue;
                    }
                    if (Spec.RequirePublic && Header.Visibility != frontend::ast::VisibilityKind::Public)
                    {
                        continue;
                    }
                    if (const auto Existing = Items.tryGet(Spec.Kind); Existing.has_value() && *Existing != Header.Def)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemDuplicate>(Header.Origin.Source, Header.Origin.Span, Spec.Name, "std.core");
                        AllOk = false;
                    }
                    else
                    {
                        static_cast<void>(Items.bind(Spec.Kind, Header.Def));
                    }
                    break;
                }
            }
        }

        if (Session.options().Mode == BootstrapMode::BuildingCore && Session.wellKnownItems().isBound(WellKnownItemKind::OptionalType))
        {
            for (const auto& Export : CorePreludeExports)
            {
                if (!Items.isBound(Export.Kind))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(FallbackSource, {}, "std.core prelude item", "std.core");
                    AllOk = false;
                }
            }
        }
        return AllOk;
    }

    namespace
    {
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

            const ExpandedContainer* Members = Session.findExpandedContainer(HandleHdr->Def, nullptr);
            if (Members == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(HandleHdr->Origin.Source, HandleHdr->Origin.Span, HandleName, "missing handle member container");
                return false;
            }

            hir::DefId FrameDef;
            hir::DefId DispatchDef;
            hir::DefId CtorDef;
            hir::DefId DeinitDef;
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
            if (NextKind.has_value())
            {
                if (!NextDef.valid())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(HandleHdr->Origin.Source, HandleHdr->Origin.Span, std::string(HandleName) + ".next", PackageLabel);
                    return false;
                }
                const SemDeclHeader* NextHdr = Session.findLoadedDeclHeader(NextDef);
                const auto* NextAst = NextHdr != nullptr && NextHdr->AstDecl != nullptr && NextHdr->AstDecl->getKind() == frontend::ast::DeclKind::Func ? frontend::ast::cast<frontend::ast::FuncDecl>(NextHdr->AstDecl) : nullptr;
                if (NextAst == nullptr || !NextAst->Receiver || NextAst->Receiver->Modifier != frontend::ast::RefModifierKind::Ref || !NextAst->Params.Params.empty() || NextAst->Body == nullptr || !NextAst->Body->Statements.empty())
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
            Session.storeNominalInfo(HandleNom, {.Type = HandleNom, .Fields = Fields, .LayerDeinit = {DeinitDef, nullptr}, .HasUserConstructor = true, .HasUserDeinit = true});
            return true;
        }
    } // namespace

    bool DeclExpander::bindTaskModuleDeclarations(SemaSession& Session, ModuleId TaskModule)
    {
        return bindCoroutineHandleDecl(Session, TaskModule, "std.task", "Task", WellKnownItemKind::TaskType, WellKnownItemKind::TaskCtor, std::nullopt, std::nullopt);
    }

    bool DeclExpander::bindIterModuleDeclarations(SemaSession& Session, ModuleId IterModule)
    {
        const bool GenOk = bindCoroutineHandleDecl(Session, IterModule, "std.iter", "Generator", WellKnownItemKind::GeneratorType, WellKnownItemKind::GeneratorCtor, std::nullopt, hir::GeneratorKind::Sync);
        const bool AsyncGenOk = bindCoroutineHandleDecl(Session, IterModule, "std.iter", "AsyncGenerator", WellKnownItemKind::AsyncGeneratorType, WellKnownItemKind::AsyncGeneratorCtor, WellKnownItemKind::AsyncGeneratorNext, hir::GeneratorKind::Async);
        return GenOk && AsyncGenOk;
    }

    bool expandSingleBaseType(SemaSession& Session, const SemaServices* Services, ExpandedContainer& Record, ScopeId EvalScope, const frontend::ast::BaseType& Base, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, core::SourceId Source)
    {
        const auto* Named = Base.Type != nullptr ? frontend::ast::dynCast<frontend::ast::NamedType>(Base.Type) : nullptr;
        const frontend::ast::SpliceExpr* Splice = (Named != nullptr && Named->Segments.size() == 1U) ? Named->Segments[0].splice() : nullptr;
        if (Splice == nullptr)
        {
            Record.ExpandedBases.push_back({&Base, BaseHygiene, Chain});
            return true;
        }
        std::optional<ComptimeValue> Val;
        QuoteSpliceEngine Engine(Session);
        if (Splice->Substitution.isBound())
        {
            if (const CodeSubstitutionSlot* Slot = Engine.lookupSubstitution(Splice->Substitution.Owner, Splice->Substitution.Index); Slot != nullptr && Slot->CapturedPayload.valid())
            {
                Val = Session.constValPool().get(Slot->CapturedPayload);
            }
        }
        else if (Services != nullptr && Splice->Inner != nullptr)
        {
            if (const auto ValId = Services->evaluateConstant(Splice->Inner, hir::TypeId{}, EvalScope, Source))
            {
                Val = Session.constValPool().get(*ValId);
            }
        }
        INK_RETURN_IF(!Val.has_value(), false);
        const ModuleId OwnerMod = Session.nameResolver().scope(Record.ContainerScope).OwnerModule;
        const auto AppendOneBaseValue = [&](const ComptimeValue& Elem, core::SourceRange Spn) -> bool
        {
            if (Elem.Kind == ComptimeValueKind::CodeFragment)
            {
                const CodeFragmentId FragId{Elem.BlobOrFragmentId};
                const CodeFragmentRecord* Frag = Engine.getFragment(FragId);
                if (Frag == nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceInvalidFragment>(Source, Spn, "Base", "code fragment not found");
                    return false;
                }
                if (Frag->SlotKind == frontend::ast::CodeSlotKind::Base)
                {
                    auto Spliced = Engine.spliceFragment(FragId, frontend::ast::CodeSlotKind::Base, BaseHygiene, OwnerMod, Splice->DollarTokenOrdinal, Source, Spn);
                    if (!Spliced)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                        return false;
                    }
                    for (const auto& SubBaseItem : Spliced->Slot.BaseItems)
                    {
                        if (const auto* SubBase = SubBaseItem.base())
                        {
                            const auto* Stored = Session.syntheticAstContext().make<frontend::ast::BaseType>(*SubBase);
                            Record.ExpandedBases.push_back({Stored, Spliced->AppliedHygiene, Chain});
                        }
                    }
                    return true;
                }
                if (Frag->SlotKind == frontend::ast::CodeSlotKind::Type)
                {
                    auto Spliced = Engine.spliceFragment(FragId, frontend::ast::CodeSlotKind::Type, BaseHygiene, OwnerMod, Splice->DollarTokenOrdinal, Source, Spn);
                    if (!Spliced)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                        return false;
                    }
                    const auto* Stored = Session.syntheticAstContext().make<frontend::ast::BaseType>(frontend::ast::BaseType{Spliced->Slot.Type, false, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Spn});
                    Record.ExpandedBases.push_back({Stored, Spliced->AppliedHygiene, Chain});
                    return true;
                }
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Spn, "Base", std::string(frontend::ast::codeSlotKindName(Frag->SlotKind)));
                return false;
            }
            if (Elem.Kind == ComptimeValueKind::MetaType)
            {
                const CodeFragmentId SynthFrag = Session.reserveCodeFragment(std::nullopt);
                CodeFragmentRecord SynthRec;
                SynthRec.Id = SynthFrag;
                SynthRec.SlotKind = frontend::ast::CodeSlotKind::Type;
                SynthRec.PrimarySubstitutionOwner = Session.substitutionOwner(SynthFrag);
                SynthRec.OriginModule = OwnerMod;
                SynthRec.Source = Source;
                SynthRec.Span = Spn;
                SynthRec.DefinitionHygiene = BaseHygiene;
                SynthRec.Substitutions.push_back(CodeSubstitutionSlot{0U, false, false, Elem.Type, Session.constValPool().intern(Elem)});
                static_cast<void>(Session.finishCodeFragment(SynthFrag, std::move(SynthRec)));
                const auto* BoundSplice = Session.syntheticAstContext().make<frontend::ast::SpliceExpr>(nullptr, Spn, Splice->DollarTokenOrdinal, frontend::ast::QuoteSubstitution{Session.substitutionOwner(SynthFrag), 0U});
                const frontend::ast::TypeSegment Seg{BoundSplice, {}, Spn};
                const auto* NamedTy = Session.syntheticAstContext().make<frontend::ast::NamedType>(Session.syntheticAstContext().copySpan(std::span(&Seg, 1U)), Spn);
                const auto* Stored = Session.syntheticAstContext().make<frontend::ast::BaseType>(frontend::ast::BaseType{NamedTy, false, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Spn});
                Record.ExpandedBases.push_back({Stored, BaseHygiene, Chain});
                return true;
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Spn, "Base", formatTypeName(Session, Elem.Type));
            return false;
        };

        if (Base.IsPackExpansion)
        {
            const auto& SeqTy = Session.typeTable().get(Val->Type);
            if ((SeqTy.Kind != hir::SemTypeKind::Array && SeqTy.Kind != hir::SemTypeKind::Slice && SeqTy.Kind != hir::SemTypeKind::Tuple) || Val->Kind != ComptimeValueKind::Aggregate)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Base.Span, "sequence of Base or type", formatTypeName(Session, Val->Type));
                return false;
            }
            bool AllOk = true;
            for (const ComptimeValue& Elem : Val->Elements)
            {
                AllOk &= AppendOneBaseValue(Elem, Base.Span);
            }
            return AllOk;
        }
        const auto& SingleTy = Session.typeTable().get(Val->Type);
        if (SingleTy.Kind == hir::SemTypeKind::Array || SingleTy.Kind == hir::SemTypeKind::Slice)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Base.Span, "Base", formatTypeName(Session, Val->Type));
            return false;
        }
        return AppendOneBaseValue(*Val, Base.Span);
    }

    bool DeclExpander::expandBaseItems(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::BaseItem> RawBases, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, core::SourceId Source)
    {
        bool Ok = true;
        for (const auto& Item : RawBases)
        {
            if (Item.base() != nullptr)
            {
                Ok &= expandSingleBaseType(Session, Services, Record, EvalScope, *Item.base(), BaseHygiene, Chain, Source);
                continue;
            }
            const auto* CIf = Item.comptimeIf();
            if (CIf == nullptr)
            {
                continue;
            }
            if (Services == nullptr)
            {
                Ok = false;
                continue;
            }
            const auto EvalCond = [&](const frontend::ast::Expr* CondExpr) -> std::optional<bool>
            {
                const auto Val = Services->evaluateConstant(CondExpr, Session.typeTable().builtinBool(), EvalScope, Source);
                INK_RETURN_IF(!Val, std::nullopt);
                const auto& CV = Session.constValPool().get(*Val);
                INK_RETURN_IF(CV.Kind != ComptimeValueKind::Bool, std::nullopt);
                return CV.boolValue();
            };
            const auto ExpandBranch = [&](const frontend::ast::ComptimeBaseBranch& Branch)
            {
                if (Branch.isSpliceBlock())
                {
                    return expandBaseItems(Record, EvalScope, Branch.items(), BaseHygiene, Chain, Source);
                }
                if (const auto* Single = Branch.singleBase())
                {
                    return expandSingleBaseType(Session, Services, Record, EvalScope, *Single, BaseHygiene, Chain, Source);
                }
                return true;
            };
            const auto First = EvalCond(CIf->Condition);
            if (!First)
            {
                Ok = false;
                continue;
            }
            if (*First)
            {
                Ok &= ExpandBranch(CIf->ThenBranch);
                continue;
            }
            bool Matched = false;
            for (const auto& Elif : CIf->ElifBranches)
            {
                const auto Next = EvalCond(Elif.Condition);
                if (!Next)
                {
                    Ok = false;
                    Matched = true;
                    break;
                }
                if (*Next)
                {
                    Ok &= ExpandBranch(Elif.Branch);
                    Matched = true;
                    break;
                }
            }
            if (!Matched && CIf->ElseBranch.has_value())
            {
                Ok &= ExpandBranch(*CIf->ElseBranch);
            }
        }
        return Ok;
    }

    ExpandDeclControlResult DeclExpander::expandDeclList(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, bool InsideTemplateDef, LabelScopeStack& LocalLabels, std::uint64_t& StepCounter, HygieneId CallSiteHygiene, ComptimeForResumeState* ForResume)
    {
        const ModuleId OwnerMod = Session.nameResolver().scope(Record.ContainerScope).OwnerModule;
        core::SourceId Source;
        if (const SourceModuleProvider* SrcMod = Session.getSourceModule(OwnerMod))
        {
            Source = SrcMod->sourceId();
        }
        else if (const SemDeclHeader* OwnerHdr = Session.findLoadedDeclHeader(Record.ContainerDef))
        {
            Source = OwnerHdr->Origin.Source;
        }
        const bool SelectTests = Record.Kind == DeclContainerKind::ModuleTopLevel && !Session.options().IsUnitTestBuild;
        const auto Aliases = SelectTests ? Imports.builtinAliases(OwnerMod) : BuiltinImportAliases{};
        const auto MaxSteps = Session.context().limits().ComptimeMaxSteps;
        auto& Names = Session.nameResolver();

        const auto RegisterGeneratedDecl = [&](SemDeclHeader Header, core::SourceRange NameSpan, ScopeBindingEntry Entry) -> bool
        {
            const std::string_view NameView = Header.Name != core::NAME_None ? core::NamePool::instance().text(Header.Name) : std::string_view{};
            const bool UseCallSite = CallSiteHygiene.valid() && (Header.Visibility == frontend::ast::VisibilityKind::Public || Record.Kind == DeclContainerKind::InterfaceBody || Header.Kind == SemDeclKind::EnumVariant || Header.Kind == SemDeclKind::Extend || isReservedProtocolName(NameView));
            const HygieneId EffectiveDeclHygiene = UseCallSite ? CallSiteHygiene : BaseHygiene;
            Header.OwnerDef = Record.ContainerDef;
            Header.LexicalScope = EvalScope;
            Header.Hygiene = EffectiveDeclHygiene;
            Header.BodyHygiene = BaseHygiene;
            Header.Origin.Source = Source;
            Header.Origin.KeywordOriginModule = OwnerMod;
            Header.Origin.ExpansionChain = Chain;
            const core::Name DeclName = Header.Name;
            const hir::DefId Def = Session.allocateDefId(OwnerMod, std::move(Header));
            Entry.Def = Def;
            Entry.Hygiene = EffectiveDeclHygiene;
            bool DeclOk = true;
            if (Session.findLoadedDeclHeader(Def)->Kind != SemDeclKind::ExplicitInterfaceImplMethod)
            {
                DeclOk = Names.declareSymbol(Record.ContainerScope, DeclName, Entry, Source, NameSpan);
            }
            Record.OrderedDecls.push_back(Def);
            Record.DeclarationPositions.emplace_back();
            return DeclOk;
        };

        const auto BindConstBinding = [&](ScopeId TargetScope, const frontend::ast::BindingTarget* Target, const ComptimeValue& Val, core::SourceRange Span) -> bool
        {
            if (Target == nullptr)
            {
                return false;
            }
            if (Target->isTuple())
            {
                const auto& ValTy = Session.typeTable().get(Val.Type);
                if (ValTy.Kind != hir::SemTypeKind::Tuple || Val.Kind != ComptimeValueKind::Aggregate)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, Span, "tuple binding requires a tuple element");
                    return false;
                }
                const auto Items = Target->elements();
                if (Items.size() != Val.Elements.size())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, Span, "tuple binding arity mismatch");
                    return false;
                }
                bool TupleOk = true;
                for (std::size_t I = 0U; I < Items.size(); ++I)
                {
                    if (Items[I].isRest() || Items[I].subTarget() == nullptr)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, Items[I].Span, "unsupported rest binding in declaration comptime for");
                        return false;
                    }
                    const auto* SubName = Items[I].subTarget()->name();
                    if (SubName == nullptr || SubName->isDiscard())
                    {
                        continue;
                    }
                    if (!SubName->isIdentifier())
                    {
                        return false;
                    }
                    const core::Name Name = SubName->identifier();
                    const hir::ConstValId ElemConst = Session.constValPool().intern(Val.Elements[I]);
                    SemDeclHeader VarHdr;
                    VarHdr.OwnerDef = Record.ContainerDef;
                    VarHdr.LexicalScope = TargetScope;
                    VarHdr.Kind = SemDeclKind::LocalVar;
                    VarHdr.Name = Name;
                    VarHdr.IsComptime = true;
                    VarHdr.Hygiene = BaseHygiene;
                    VarHdr.Origin.Source = Source;
                    VarHdr.Origin.Span = Items[I].Span;
                    const hir::DefId VarDef = Session.allocateDefId(OwnerMod, std::move(VarHdr));
                    SemVarDetail Det;
                    Det.Type = Val.Elements[I].Type;
                    Det.Mutability = frontend::ast::MutabilityKind::Const;
                    Det.HasInitializer = true;
                    Det.DefinitionScope = TargetScope;
                    Session.storeVarDetail(VarDef, std::move(Det));
                    Session.registerComptimeConstVal(VarDef, nullptr, ElemConst);
                    ScopeBindingEntry Entry;
                    Entry.Def = VarDef;
                    Entry.Hygiene = BaseHygiene;
                    Entry.IsValueBinding = true;
                    Entry.IsComptimeConst = true;
                    TupleOk &= Names.declareSymbol(TargetScope, Name, Entry, Source, SubName->Span);
                    if (Val.Elements[I].Kind == ComptimeValueKind::MetaType)
                    {
                        Names.scope(TargetScope).BoundTemplateArgs[Name] = hir::GenericArg::makeType(Val.Elements[I].metaTypeValue());
                    }
                }
                return TupleOk;
            }
            const auto* BName = Target->name();
            if (BName == nullptr || BName->isDiscard())
            {
                return true;
            }
            if (!BName->isIdentifier())
            {
                return false;
            }
            const core::Name Name = BName->identifier();
            if (Val.Kind == ComptimeValueKind::MetaType)
            {
                Names.scope(TargetScope).BoundTemplateArgs[Name] = hir::GenericArg::makeType(Val.metaTypeValue());
                return true;
            }
            const hir::ConstValId ConstId = Session.constValPool().intern(Val);
            SemDeclHeader VarHdr;
            VarHdr.OwnerDef = Record.ContainerDef;
            VarHdr.LexicalScope = TargetScope;
            VarHdr.Kind = SemDeclKind::LocalVar;
            VarHdr.Name = Name;
            VarHdr.IsComptime = true;
            VarHdr.Hygiene = BaseHygiene;
            VarHdr.Origin.Source = Source;
            VarHdr.Origin.Span = Span;
            const hir::DefId VarDef = Session.allocateDefId(OwnerMod, std::move(VarHdr));
            SemVarDetail Det;
            Det.Type = Val.Type;
            Det.Mutability = frontend::ast::MutabilityKind::Const;
            Det.HasInitializer = true;
            Det.DefinitionScope = TargetScope;
            Session.storeVarDetail(VarDef, std::move(Det));
            Session.registerComptimeConstVal(VarDef, nullptr, ConstId);
            ScopeBindingEntry Entry;
            Entry.Def = VarDef;
            Entry.Hygiene = BaseHygiene;
            Entry.IsValueBinding = true;
            Entry.IsComptimeConst = true;
            return Names.declareSymbol(TargetScope, Name, Entry, Source, BName->Span);
        };

        bool AnyError = false;
        for (const frontend::ast::Decl* DeclNode : RawDecls)
        {
            if (DeclNode == nullptr)
            {
                continue;
            }
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), ExpandDeclControlResult{ExpandControlFlow::Error});

            if (InsideTemplateDef)
            {
                if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeIf || DeclNode->getKind() == frontend::ast::DeclKind::ComptimeFor || DeclNode->getKind() == frontend::ast::DeclKind::ComptimeBlock || DeclNode->getKind() == frontend::ast::DeclKind::Splice)
                {
                    Record.DeferredPendingDecls.push_back(DeclNode);
                }
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeIf)
            {
                const auto* CIf = frontend::ast::cast<frontend::ast::ComptimeDeclIf>(DeclNode);
                std::uint64_t AllowMask = 0U;
                if (!CIf->Attributes.empty())
                {
                    const auto AttrSc = Record.Kind == DeclContainerKind::ModuleTopLevel ? AttributeScope::TopLevel : (Record.Kind == DeclContainerKind::LocalBlock ? AttributeScope::Local : AttributeScope::Member);
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, EvalScope, CIf->Attributes, MetaTargetBit::ControlSyntax, AttrSc, false);
                    AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                }
                const AllowScopeGuard LintGuard(Session.lintScopes(), AllowMask);
                if (Services == nullptr)
                {
                    AnyError = true;
                    continue;
                }
                const auto EvalCond = [&](const frontend::ast::Expr* CondExpr) -> std::optional<bool>
                {
                    const auto Val = Services->evaluateConstant(CondExpr, Session.typeTable().builtinBool(), EvalScope, Source);
                    INK_RETURN_IF(!Val, std::nullopt);
                    const auto& CV = Session.constValPool().get(*Val);
                    INK_RETURN_IF(CV.Kind != ComptimeValueKind::Bool, std::nullopt);
                    return CV.boolValue();
                };
                const auto RunBranch = [&](const frontend::ast::DeclSpliceBranch& Branch) -> ExpandDeclControlResult
                {
                    if (Branch.isSpliceDecl())
                    {
                        const frontend::ast::Decl* SplicePtr = Branch.spliceDecl();
                        return expandDeclList(Record, EvalScope, std::span(&SplicePtr, 1U), BaseHygiene, Chain, false, LocalLabels, StepCounter, CallSiteHygiene);
                    }
                    return expandDeclList(Record, EvalScope, Branch.decls(), BaseHygiene, Chain, false, LocalLabels, StepCounter, CallSiteHygiene);
                };
                const auto FirstCond = EvalCond(CIf->Condition);
                if (Session.queryEngine().hasPendingExpansionWait())
                {
                    return {ExpandControlFlow::Deferred};
                }
                if (!FirstCond)
                {
                    AnyError = true;
                    continue;
                }
                if (*FirstCond)
                {
                    const auto Ctrl = RunBranch(CIf->ThenBranch);
                    if (Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue || Ctrl.Flow == ExpandControlFlow::Deferred)
                    {
                        return Ctrl;
                    }
                    AnyError |= Ctrl.Flow == ExpandControlFlow::Error;
                    continue;
                }
                bool Matched = false;
                for (const auto& Elif : CIf->ElifBranches)
                {
                    const auto NextCond = EvalCond(Elif.Condition);
                    if (Session.queryEngine().hasPendingExpansionWait())
                    {
                        return {ExpandControlFlow::Deferred};
                    }
                    if (!NextCond)
                    {
                        AnyError = true;
                        Matched = true;
                        break;
                    }
                    if (*NextCond)
                    {
                        Matched = true;
                        const auto Ctrl = RunBranch(Elif.Branch);
                        if (Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue || Ctrl.Flow == ExpandControlFlow::Deferred)
                        {
                            return Ctrl;
                        }
                        AnyError |= Ctrl.Flow == ExpandControlFlow::Error;
                        break;
                    }
                }
                if (!Matched && CIf->ElseBranch.has_value())
                {
                    const auto Ctrl = RunBranch(*CIf->ElseBranch);
                    if (Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue || Ctrl.Flow == ExpandControlFlow::Deferred)
                    {
                        return Ctrl;
                    }
                    AnyError |= Ctrl.Flow == ExpandControlFlow::Error;
                }
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::Splice)
            {
                const auto* Splice = frontend::ast::cast<frontend::ast::SpliceDecl>(DeclNode);
                std::uint64_t AllowMask = 0U;
                if (!Splice->Attributes.empty())
                {
                    const auto AttrSc = Record.Kind == DeclContainerKind::ModuleTopLevel ? AttributeScope::TopLevel : (Record.Kind == DeclContainerKind::LocalBlock ? AttributeScope::Local : AttributeScope::Member);
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, EvalScope, Splice->Attributes, MetaTargetBit::ControlSyntax, AttrSc, false);
                    AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                }
                const AllowScopeGuard LintGuard(Session.lintScopes(), AllowMask);
                if (Services == nullptr || Splice->Splice == nullptr || Splice->Splice->Inner == nullptr)
                {
                    AnyError = true;
                    continue;
                }
                const frontend::ast::CodeSlotKind ExpectedSlot = Record.Kind == DeclContainerKind::InterfaceBody ? frontend::ast::CodeSlotKind::InterfaceMember : ((Record.Kind == DeclContainerKind::ModuleTopLevel || Record.Kind == DeclContainerKind::LocalBlock) ? frontend::ast::CodeSlotKind::Decl : frontend::ast::CodeSlotKind::TypeMember);
                QuoteSpliceEngine SpliceEngine(Session);
                std::optional<ComptimeValue> SpliceVal;
                if (Splice->Splice->Substitution.isBound())
                {
                    if (const CodeSubstitutionSlot* Slot = SpliceEngine.lookupSubstitution(Splice->Splice->Substitution.Owner, Splice->Splice->Substitution.Index); Slot != nullptr && Slot->CapturedPayload.valid())
                    {
                        SpliceVal = Session.constValPool().get(Slot->CapturedPayload);
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceInvalidFragment>(Source, Splice->getSourceRange(), frontend::ast::codeSlotKindName(ExpectedSlot), "substitution payload not found");
                        AnyError = true;
                        continue;
                    }
                }
                else
                {
                    const hir::TypeId ExpectedTy = Splice->IsPackExpansion ? hir::TypeId{} : Session.typeTable().builtinCodeFragment(ExpectedSlot);
                    const auto ValId = Services->evaluateConstant(Splice->Splice->Inner, ExpectedTy, EvalScope, Source);
                    if (Session.queryEngine().hasPendingExpansionWait())
                    {
                        return {ExpandControlFlow::Deferred};
                    }
                    if (!ValId)
                    {
                        AnyError = true;
                        continue;
                    }
                    SpliceVal = Session.constValPool().get(*ValId);
                }
                std::vector<CodeFragmentId> Frags;
                if (!Splice->IsPackExpansion)
                {
                    if (SpliceVal->Kind != ComptimeValueKind::CodeFragment)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Splice->getSourceRange(), frontend::ast::codeSlotKindName(ExpectedSlot), formatTypeName(Session, SpliceVal->Type));
                        AnyError = true;
                        continue;
                    }
                    Frags.push_back(CodeFragmentId{SpliceVal->BlobOrFragmentId});
                }
                else
                {
                    const auto& SeqTy = Session.typeTable().get(SpliceVal->Type);
                    if ((SeqTy.Kind != hir::SemTypeKind::Array && SeqTy.Kind != hir::SemTypeKind::Slice && SeqTy.Kind != hir::SemTypeKind::Tuple) || SpliceVal->Kind != ComptimeValueKind::Aggregate)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Splice->getSourceRange(), std::string("sequence of Code[") + std::string(frontend::ast::codeSlotKindName(ExpectedSlot)) + "]", formatTypeName(Session, SpliceVal->Type));
                        AnyError = true;
                        continue;
                    }
                    for (const auto& Elem : SpliceVal->Elements)
                    {
                        if (Elem.Kind != ComptimeValueKind::CodeFragment)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Splice->getSourceRange(), frontend::ast::codeSlotKindName(ExpectedSlot), formatTypeName(Session, Elem.Type));
                            AnyError = true;
                            break;
                        }
                        Frags.push_back(CodeFragmentId{Elem.BlobOrFragmentId});
                    }
                }
                const std::uint32_t SpliceTokOrdinal = Splice->Splice->DollarTokenOrdinal;
                for (std::size_t FragIdx = 0U; FragIdx < Frags.size(); ++FragIdx)
                {
                    auto Spliced = SpliceEngine.spliceFragment(Frags[FragIdx], ExpectedSlot, BaseHygiene, OwnerMod, SpliceTokOrdinal, Source, Splice->getSourceRange());
                    if (!Spliced)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                        AnyError = true;
                        continue;
                    }
                    std::vector<ExpansionPoint> SpliceChainVec(Chain.begin(), Chain.end());
                    SpliceChainVec.push_back(ExpansionPoint{ExpansionPointKind::Splice, OwnerMod, SpliceTokOrdinal, static_cast<std::uint32_t>(FragIdx)});
                    const auto SpliceChain = Session.hirArena().copySlice<ExpansionPoint>(SpliceChainVec);
                    const auto Ctrl = expandDeclList(Record, EvalScope, Spliced->Slot.Decls, Spliced->AppliedHygiene, SpliceChain, false, LocalLabels, StepCounter, Spliced->CallSiteHygiene);
                    if (Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue || Ctrl.Flow == ExpandControlFlow::Deferred)
                    {
                        return Ctrl;
                    }
                    AnyError |= Ctrl.Flow == ExpandControlFlow::Error;
                }
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeFor)
            {
                const auto* CFor = frontend::ast::cast<frontend::ast::ComptimeDeclFor>(DeclNode);
                std::uint64_t AllowMask = 0U;
                if (!CFor->Attributes.empty())
                {
                    const auto AttrSc = Record.Kind == DeclContainerKind::ModuleTopLevel ? AttributeScope::TopLevel : (Record.Kind == DeclContainerKind::LocalBlock ? AttributeScope::Local : AttributeScope::Member);
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, EvalScope, CFor->Attributes, MetaTargetBit::ControlSyntax, AttrSc, false);
                    AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                }
                const AllowScopeGuard LintGuard(Session.lintScopes(), AllowMask);
                if (Services == nullptr)
                {
                    AnyError = true;
                    continue;
                }
                const auto RunLoopBody = [&](ScopeId IterScope, std::span<const ExpansionPoint> IterChain) -> ExpandDeclControlResult
                {
                    if (CFor->Body.isSpliceDecl())
                    {
                        const frontend::ast::Decl* SplicePtr = CFor->Body.spliceDecl();
                        return expandDeclList(Record, IterScope, std::span(&SplicePtr, 1U), BaseHygiene, IterChain, false, LocalLabels, StepCounter, CallSiteHygiene);
                    }
                    return expandDeclList(Record, IterScope, CFor->Body.decls(), BaseHygiene, IterChain, false, LocalLabels, StepCounter, CallSiteHygiene);
                };
                const auto RunLoopBodyWithPrefixTracking = [&](std::size_t IterIdxVal, ScopeId IterScope, std::span<const ExpansionPoint> IterChain) -> ExpandDeclControlResult
                {
                    if (ForResume == nullptr || !ForResume->TrackPrefixSegments)
                    {
                        return RunLoopBody(IterScope, IterChain);
                    }
                    if (IterIdxVal < ForResume->NextIterationIndex)
                    {
                        return {ExpandControlFlow::Normal};
                    }
                    const std::size_t PrevDecls = Record.OrderedDecls.size();
                    const std::size_t PrevPositions = Record.DeclarationPositions.size();
                    const std::size_t PrevValidations = Record.ValidationItems.size();
                    const std::size_t PrevBases = Record.ExpandedBases.size();
                    const std::size_t PrevHeaders = Session.declHeaderCount(OwnerMod);
                    const std::size_t PrevExtends = Session.extendRegistry().ownedExtensionsOf(OwnerMod).size();

                    AttemptDiagnostics IterDiags;
                    AttemptScopeGuard IterGuard(Session.diagEmitter(), IterDiags);
                    const auto Ctrl = RunLoopBody(IterScope, IterChain);
                    if (Ctrl.Flow == ExpandControlFlow::Deferred || Session.queryEngine().hasPendingExpansionWait())
                    {
                        IterGuard.finish(AttemptDisposition::Discard);
                        for (std::size_t I = PrevDecls; I < Record.OrderedDecls.size(); ++I)
                        {
                            Session.nameResolver().removeDeclFromScope(Record.ContainerScope, Record.OrderedDecls[I]);
                        }
                        Record.OrderedDecls.resize(PrevDecls);
                        Record.DeclarationPositions.resize(PrevPositions);
                        Record.ValidationItems.resize(PrevValidations);
                        Record.ExpandedBases.resize(PrevBases);
                        Session.extendRegistry().rollbackOwnedExtensions(OwnerMod, PrevExtends);
                        Session.rollbackDeclHeaders(OwnerMod, PrevHeaders);
                        return {ExpandControlFlow::Deferred};
                    }
                    IterGuard.finish(AttemptDisposition::Retain);
                    ForResume->RetainedPrefixDiags.HardErrors += IterDiags.HardErrors;
                    ForResume->RetainedPrefixDiags.DeniedWarnings += IterDiags.DeniedWarnings;
                    for (core::Diagnostic& Entry : IterDiags.Entries)
                    {
                        ForResume->RetainedPrefixDiags.Entries.push_back(std::move(Entry));
                    }
                    if (Ctrl.Flow != ExpandControlFlow::Error)
                    {
                        ForResume->NextIterationIndex = IterIdxVal + 1U;
                    }
                    return Ctrl;
                };

                const core::Name LoopLabel = CFor->Label.isIdentifier() ? CFor->Label.identifier() : core::NAME_None;
                const auto PushLoopFrame = [&]() -> bool
                {
                    ActiveLabelFrame Frame;
                    Frame.Kind = LabelTargetKind::ComptimeForSplice;
                    Frame.Label = LoopLabel;
                    Frame.LabelHygiene = BaseHygiene;
                    Frame.Source = Source;
                    Frame.Span = CFor->Label.valid() ? CFor->Label.Span : CFor->getSourceRange();
                    return LocalLabels.pushTarget(Frame, Session.diagEmitter(), Session.hygieneTable());
                };

                if (const auto* Classic = CFor->Header.classic())
                {
                    const ScopeId HeaderScope = Names.createScope(EvalScope, OwnerMod, ScopeKind::ComptimeDeclForIter, Record.ContainerDef);
                    std::vector<std::pair<core::Name, hir::DefId>> LoopVars;
                    if (const auto* InitDecl = Classic->Init.decl())
                    {
                        if (InitDecl->getKind() != frontend::ast::DeclKind::Var)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, InitDecl->getSourceRange(), "classic comptime for init must be a variable declaration");
                            AnyError = true;
                            continue;
                        }
                        const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(InitDecl);
                        bool InitOk = true;
                        for (const auto& B : Var->Bindings)
                        {
                            const auto* BN = B.Target ? B.Target->name() : nullptr;
                            if (!BN || !BN->isIdentifier() || !B.Init)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, B.Span, "classic comptime for init requires initialized identifier");
                                InitOk = false;
                                break;
                            }
                            const auto ValId = Services->evaluateConstant(B.Init, hir::TypeId{}, HeaderScope, Source);
                            if (!ValId)
                            {
                                InitOk = false;
                                break;
                            }
                            const core::Name VarName = BN->identifier();
                            SemDeclHeader VH;
                            VH.OwnerDef = Record.ContainerDef;
                            VH.LexicalScope = HeaderScope;
                            VH.Kind = SemDeclKind::LocalVar;
                            VH.Name = VarName;
                            VH.IsComptime = true;
                            VH.Hygiene = BaseHygiene;
                            VH.Origin.Source = Source;
                            VH.Origin.Span = B.Span;
                            const hir::DefId VDef = Session.allocateDefId(OwnerMod, std::move(VH));
                            SemVarDetail VD;
                            VD.Type = Session.constValPool().get(*ValId).Type;
                            VD.Mutability = Var->Mutability;
                            VD.HasInitializer = true;
                            VD.DefinitionScope = HeaderScope;
                            Session.storeVarDetail(VDef, std::move(VD));
                            Session.registerComptimeConstVal(VDef, nullptr, *ValId);
                            ScopeBindingEntry Entry;
                            Entry.Def = VDef;
                            Entry.Hygiene = BaseHygiene;
                            Entry.IsValueBinding = true;
                            Entry.IsComptimeConst = true;
                            InitOk &= Names.declareSymbol(HeaderScope, VarName, Entry, Source, BN->Span);
                            LoopVars.emplace_back(VarName, VDef);
                        }
                        if (!InitOk)
                        {
                            AnyError = true;
                            continue;
                        }
                    }

                    if (!PushLoopFrame())
                    {
                        AnyError = true;
                        continue;
                    }
                    std::uint32_t IterIdx = 0U;
                    while (true)
                    {
                        if (++StepCounter > MaxSteps)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeStepLimitExceeded>(Source, CFor->getSourceRange(), MaxSteps);
                            AnyError = true;
                            break;
                        }
                        if (Classic->Condition != nullptr)
                        {
                            const auto CondVal = Services->evaluateConstant(Classic->Condition, Session.typeTable().builtinBool(), HeaderScope, Source);
                            if (!CondVal)
                            {
                                AnyError = true;
                                break;
                            }
                            if (!Session.constValPool().get(*CondVal).boolValue())
                            {
                                break;
                            }
                        }

                        // Freeze an independent per-iteration snapshot scope for declarations emitted in this iteration.
                        const ScopeId IterScope = Names.createScope(EvalScope, OwnerMod, ScopeKind::ComptimeDeclForIter, Record.ContainerDef);
                        for (const auto& [VName, HeaderVarDef] : LoopVars)
                        {
                            const auto CurVal = Session.findComptimeConstVal(HeaderVarDef, nullptr);
                            if (!CurVal)
                            {
                                continue;
                            }
                            SemDeclHeader SnapHdr;
                            SnapHdr.OwnerDef = Record.ContainerDef;
                            SnapHdr.LexicalScope = IterScope;
                            SnapHdr.Kind = SemDeclKind::LocalVar;
                            SnapHdr.Name = VName;
                            SnapHdr.IsComptime = true;
                            SnapHdr.Hygiene = BaseHygiene;
                            SnapHdr.Origin.Source = Source;
                            SnapHdr.Origin.Span = CFor->Header.Span;
                            const hir::DefId SnapDef = Session.allocateDefId(OwnerMod, std::move(SnapHdr));
                            SemVarDetail SnapDet;
                            SnapDet.Type = Session.constValPool().get(*CurVal).Type;
                            SnapDet.Mutability = frontend::ast::MutabilityKind::Const;
                            SnapDet.HasInitializer = true;
                            SnapDet.DefinitionScope = IterScope;
                            Session.storeVarDetail(SnapDef, std::move(SnapDet));
                            Session.registerComptimeConstVal(SnapDef, nullptr, *CurVal);
                            ScopeBindingEntry Entry;
                            Entry.Def = SnapDef;
                            Entry.Hygiene = BaseHygiene;
                            Entry.IsValueBinding = true;
                            Entry.IsComptimeConst = true;
                            static_cast<void>(Names.declareSymbol(IterScope, VName, Entry, Source, CFor->Header.Span));
                        }

                        std::vector<ExpansionPoint> IterChainVec(Chain.begin(), Chain.end());
                        const std::uint32_t CurIterIdx = IterIdx++;
                        IterChainVec.push_back(ExpansionPoint{ExpansionPointKind::ComptimeForIter, OwnerMod, CFor->ForTokenOrdinal, CurIterIdx});
                        const auto IterChain = Session.hirArena().copySlice<ExpansionPoint>(IterChainVec);

                        const auto Ctrl = RunLoopBodyWithPrefixTracking(CurIterIdx, IterScope, IterChain);
                        if (Ctrl.Flow == ExpandControlFlow::Deferred)
                        {
                            LocalLabels.pop();
                            return Ctrl;
                        }
                        if (Ctrl.Flow == ExpandControlFlow::Error)
                        {
                            AnyError = true;
                            break;
                        }
                        if (Ctrl.Flow == ExpandControlFlow::Break)
                        {
                            if (Ctrl.TargetLabel == core::NAME_None || Ctrl.TargetLabel == LoopLabel)
                            {
                                break;
                            }
                            LocalLabels.pop();
                            return Ctrl;
                        }
                        if (Ctrl.Flow == ExpandControlFlow::Continue && Ctrl.TargetLabel != core::NAME_None && Ctrl.TargetLabel != LoopLabel)
                        {
                            LocalLabels.pop();
                            return Ctrl;
                        }

                        // Execute step statements in HeaderScope.
                        bool StepOk = true;
                        for (const frontend::ast::Stmt* StepStmt : Classic->StepStmts)
                        {
                            const auto* Assign = frontend::ast::dynCast<frontend::ast::AssignStmt>(StepStmt);
                            const auto* TargetId = Assign ? frontend::ast::dynCast<frontend::ast::IdentifierExpr>(Assign->Target) : nullptr;
                            if (!Assign || !TargetId)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, StepStmt ? StepStmt->getSourceRange() : CFor->Header.Span, "unsupported step statement in declaration comptime for");
                                StepOk = false;
                                break;
                            }
                            hir::DefId TargetDef;
                            for (const auto& [VName, VDef] : LoopVars)
                            {
                                if (VName == TargetId->Name)
                                {
                                    TargetDef = VDef;
                                    break;
                                }
                            }
                            const auto* TargetVar = TargetDef.valid() ? Session.findVarDetail(TargetDef) : nullptr;
                            const auto CurVal = TargetDef.valid() ? Session.findComptimeConstVal(TargetDef, nullptr) : std::nullopt;
                            if (!TargetVar || !CurVal || TargetVar->Mutability != frontend::ast::MutabilityKind::Var)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, Assign->getSourceRange(), "step target must be a mutable loop variable");
                                StepOk = false;
                                break;
                            }
                            const auto RhsVal = Services->evaluateConstant(Assign->Value, TargetVar->Type, HeaderScope, Source);
                            if (!RhsVal)
                            {
                                StepOk = false;
                                break;
                            }
                            hir::ConstValId NextVal = *RhsVal;
                            if (Assign->Op != frontend::ast::AssignOpKind::Assign)
                            {
                                const auto& L = Session.constValPool().get(*CurVal);
                                const auto& R = Session.constValPool().get(*RhsVal);
                                const bool Signed = L.Kind == ComptimeValueKind::SignedInt;
                                std::optional<core::IntegerBits> Res;
                                if (Assign->Op == frontend::ast::AssignOpKind::PlusAssign)
                                {
                                    Res = L.intValue().wrappingAdd(R.intValue());
                                }
                                else if (Assign->Op == frontend::ast::AssignOpKind::MinusAssign)
                                {
                                    Res = L.intValue().wrappingSub(R.intValue());
                                }
                                else if (Assign->Op == frontend::ast::AssignOpKind::StarAssign)
                                {
                                    Res = L.intValue().wrappingMul(R.intValue());
                                }
                                if (!Res)
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, Assign->getSourceRange(), "unsupported compound assignment in declaration comptime for step");
                                    StepOk = false;
                                    break;
                                }
                                NextVal = Session.constValPool().intern(Signed ? ComptimeValue::makeSignedInt(TargetVar->Type, std::move(*Res)) : ComptimeValue::makeUnsignedInt(TargetVar->Type, std::move(*Res)));
                            }
                            Session.registerComptimeConstVal(TargetDef, nullptr, NextVal);
                        }
                        if (!StepOk)
                        {
                            AnyError = true;
                            break;
                        }
                    }
                    LocalLabels.pop();
                    continue;
                }

                if (const auto* ForIn = CFor->Header.forIn())
                {
                    if (ForIn->BindingMode == frontend::ast::ForInBindingMode::Ref)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, ForIn->Span, "mutable reference binding is not permitted on compile-time iteration source");
                        AnyError = true;
                        continue;
                    }

                    std::vector<ComptimeValue> Elements;
                    bool SourceResolved = false;

                    // Path A1: Template parameter pack identifier (`Ts` or `Ns`).
                    if (const auto* IterId = frontend::ast::dynCast<frontend::ast::IdentifierExpr>(ForIn->Iterable))
                    {
                        if (const auto BoundPack = lookupBoundPackInScope(Session, EvalScope, IterId->Name); BoundPack && BoundPack->isPack())
                        {
                            SourceResolved = true;
                            for (const auto& Elem : BoundPack->packElements())
                            {
                                if (Elem.isType())
                                {
                                    Elements.push_back(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), Elem.typeArg()));
                                }
                                else if (Elem.isValue())
                                {
                                    Elements.push_back(Session.constValPool().get(Elem.valueArg()));
                                }
                            }
                        }
                    }

                    // Path A2: Constant tuple / array expression.
                    if (!SourceResolved)
                    {
                        const auto IterConst = Services->evaluateConstant(ForIn->Iterable, hir::TypeId{}, EvalScope, Source);
                        if (Session.queryEngine().hasPendingExpansionWait())
                        {
                            return {ExpandControlFlow::Deferred};
                        }
                        if (!IterConst)
                        {
                            AnyError = true;
                            continue;
                        }
                        const auto& Val = Session.constValPool().get(*IterConst);
                        const auto& ValTy = Session.typeTable().get(Val.Type);
                        if (Val.Kind == ComptimeValueKind::Aggregate && (ValTy.Kind == hir::SemTypeKind::Tuple || ValTy.Kind == hir::SemTypeKind::Array))
                        {
                            Elements = Val.Elements;
                            SourceResolved = true;
                        }
                        else
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, ForIn->Iterable ? ForIn->Iterable->getSourceRange() : ForIn->Span, "iteration source must be a parameter pack, tuple, or constant array");
                            AnyError = true;
                            continue;
                        }
                    }

                    if (!PushLoopFrame())
                    {
                        AnyError = true;
                        continue;
                    }
                    for (std::size_t Idx = 0U; Idx < Elements.size(); ++Idx)
                    {
                        if (++StepCounter > MaxSteps)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeStepLimitExceeded>(Source, CFor->getSourceRange(), MaxSteps);
                            AnyError = true;
                            break;
                        }
                        const ScopeId IterScope = Names.createScope(EvalScope, OwnerMod, ScopeKind::ComptimeDeclForIter, Record.ContainerDef);
                        if (!BindConstBinding(IterScope, ForIn->Target, Elements[Idx], ForIn->Span))
                        {
                            AnyError = true;
                            break;
                        }
                        std::vector<ExpansionPoint> IterChainVec(Chain.begin(), Chain.end());
                        IterChainVec.push_back(ExpansionPoint{ExpansionPointKind::ComptimeForIter, OwnerMod, CFor->ForTokenOrdinal, static_cast<std::uint32_t>(Idx)});
                        const auto IterChain = Session.hirArena().copySlice<ExpansionPoint>(IterChainVec);

                        const auto Ctrl = RunLoopBodyWithPrefixTracking(Idx, IterScope, IterChain);
                        if (Ctrl.Flow == ExpandControlFlow::Deferred)
                        {
                            LocalLabels.pop();
                            return Ctrl;
                        }
                        if (Ctrl.Flow == ExpandControlFlow::Error)
                        {
                            AnyError = true;
                            break;
                        }
                        if (Ctrl.Flow == ExpandControlFlow::Break)
                        {
                            if (Ctrl.TargetLabel == core::NAME_None || Ctrl.TargetLabel == LoopLabel)
                            {
                                break;
                            }
                            LocalLabels.pop();
                            return Ctrl;
                        }
                        if (Ctrl.Flow == ExpandControlFlow::Continue && Ctrl.TargetLabel != core::NAME_None && Ctrl.TargetLabel != LoopLabel)
                        {
                            LocalLabels.pop();
                            return Ctrl;
                        }
                    }
                    LocalLabels.pop();
                }
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeBreak || DeclNode->getKind() == frontend::ast::DeclKind::ComptimeContinue)
            {
                const bool IsCont = DeclNode->getKind() == frontend::ast::DeclKind::ComptimeContinue;
                const auto& Label = IsCont ? frontend::ast::cast<frontend::ast::ComptimeContinueDecl>(DeclNode)->Label : frontend::ast::cast<frontend::ast::ComptimeBreakDecl>(DeclNode)->Label;
                const core::Name OptLabel = Label.isIdentifier() ? Label.identifier() : core::NAME_None;
                const auto Resolved = LocalLabels.resolveBreakOrContinue(true, IsCont, OptLabel, BaseHygiene, Source, DeclNode->getSourceRange(), Session.hygieneTable());
                if (!Resolved)
                {
                    Session.diagEmitter().emitErrorDiagnostic(Resolved.error());
                    return {ExpandControlFlow::Error};
                }
                return {IsCont ? ExpandControlFlow::Continue : ExpandControlFlow::Break, OptLabel, BaseHygiene};
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeBlock)
            {
                const auto* BlockDecl = frontend::ast::cast<frontend::ast::ComptimeBlockDecl>(DeclNode);
                std::uint64_t AllowMask = 0U;
                if (!BlockDecl->Attributes.empty())
                {
                    const auto AttrSc = Record.Kind == DeclContainerKind::ModuleTopLevel ? AttributeScope::TopLevel : (Record.Kind == DeclContainerKind::LocalBlock ? AttributeScope::Local : AttributeScope::Member);
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, EvalScope, BlockDecl->Attributes, MetaTargetBit::ControlSyntax, AttrSc, false);
                    AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                }
                const auto* Pos = Session.allocateDeclPosition({nullptr, static_cast<std::uint32_t>(Record.OrderedDecls.size() + Record.ValidationItems.size())});
                StaticValidationItem Item;
                Item.BlockAst = BlockDecl;
                Item.TargetDeclDef = Record.ContainerDef;
                Item.Position = Pos;
                Item.LexicalScope = EvalScope;
                Item.Hygiene = BaseHygiene;
                Item.InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask() | AllowMask;
                Item.ExpansionChain = Chain;
                Record.ValidationItems.push_back(Session.allocateValidationItem(std::move(Item)));
                continue;
            }

            const auto ResolveDynamicDeclName = [&](const frontend::ast::DynamicIdentExpr* DynExpr) -> std::optional<core::Name>
            {
                INK_RETURN_IF(DynExpr == nullptr, std::nullopt);
                QuoteSpliceEngine Engine(Session);
                std::optional<ComptimeValue> Val;
                if (DynExpr->Substitution.isBound())
                {
                    if (const CodeSubstitutionSlot* Slot = Engine.lookupSubstitution(DynExpr->Substitution.Owner, DynExpr->Substitution.Index); Slot != nullptr && Slot->CapturedPayload.valid())
                    {
                        Val = Session.constValPool().get(Slot->CapturedPayload);
                    }
                }
                else if (Services != nullptr && DynExpr->NameExpr != nullptr)
                {
                    if (const auto ValId = Services->evaluateConstant(DynExpr->NameExpr, Session.typeTable().builtinString(), EvalScope, Source))
                    {
                        Val = Session.constValPool().get(*ValId);
                    }
                }
                INK_RETURN_IF(!Val.has_value(), std::nullopt);
                auto Res = Engine.resolveDynamicIdentValue(*Val, false, CallSiteHygiene.valid() ? CallSiteHygiene : BaseHygiene, Source, DynExpr->getSourceRange());
                if (!Res)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Res.error()));
                    return std::nullopt;
                }
                return Res->Name;
            };

            const auto ApplyCallSiteIfDynamic = [&](bool IsDyn, core::Name Name, hir::DefId Def)
            {
                if (!IsDyn || !CallSiteHygiene.valid())
                {
                    return;
                }
                if (SemDeclHeader* MutableHdr = Session.getMutableDeclHeader(Def))
                {
                    MutableHdr->Hygiene = CallSiteHygiene;
                    MutableHdr->BodyHygiene = BaseHygiene;
                }
                auto& Syms = Names.scope(Record.ContainerScope).Symbols[Name];
                if (!Syms.empty() && Syms.back().Def == Def)
                {
                    Syms.back().Hygiene = CallSiteHygiene;
                }
            };

            // Ordinary declaration produced by comptime if / comptime for / splice / dynamic-name expansion.
            if (DeclNode->getKind() == frontend::ast::DeclKind::Func)
            {
                const auto* Fn = frontend::ast::cast<frontend::ast::FuncDecl>(DeclNode);
                if (SelectTests && AttrResolver.hasBuiltinAttribute(Record.ContainerScope, Fn->modifiers().Attributes, BuiltinAttrKind::Test, Aliases))
                {
                    continue;
                }
                core::Name ResolvedName = core::NAME_None;
                bool IsDyn = false;
                if (Fn->Name.isIdentifier())
                {
                    ResolvedName = Fn->Name.identifier();
                }
                else if (Fn->Name.isDynamicIdent())
                {
                    const auto Dyn = ResolveDynamicDeclName(Fn->Name.dynamicIdent());
                    if (Session.queryEngine().hasPendingExpansionWait())
                    {
                        return {ExpandControlFlow::Deferred};
                    }
                    if (!Dyn)
                    {
                        AnyError = true;
                        continue;
                    }
                    ResolvedName = *Dyn;
                    IsDyn = true;
                }
                else
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel || Record.Kind == DeclContainerKind::LocalBlock ? SemDeclKind::Function : methodDeclKind(*Fn);
                Header.Name = ResolvedName;
                Header.Visibility = Fn->modifiers().Visibility;
                if (Record.Kind == DeclContainerKind::InterfaceBody && Header.Visibility == frontend::ast::VisibilityKind::Default)
                {
                    if (const auto* Owner = Session.findLoadedDeclHeader(Record.ContainerDef))
                    {
                        Header.Visibility = Owner->Visibility;
                    }
                }
                Header.IsStatic = Fn->modifiers().IsStatic;
                Header.IsComptime = Fn->modifiers().IsComptime;
                Header.IsAsync = Fn->modifiers().IsAsync;
                Header.IsGenerator = Fn->modifiers().IsGenerator;
                Header.IsTemplate = Fn->modifiers().Template != nullptr;
                Header.Origin.Span = Fn->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = Fn->Introducer.PrePruneOrdinal;
                Header.AstDecl = Fn;
                AnyError |= !RegisterGeneratedDecl(std::move(Header), Fn->Name.Span, ScopeBindingEntry{});
                if (!Record.OrderedDecls.empty())
                {
                    ApplyCallSiteIfDynamic(IsDyn, ResolvedName, Record.OrderedDecls.back());
                }
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Var)
            {
                const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(DeclNode);
                std::uint32_t NextFieldOrd = static_cast<std::uint32_t>(Record.OrderedDecls.size());
                for (const auto& Binding : Var->Bindings)
                {
                    if (Binding.Target == nullptr || Binding.Target->isTuple())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Binding.Span, "top-level tuple binding");
                        AnyError = true;
                        continue;
                    }
                    const auto* BName = Binding.Target->name();
                    core::Name ResolvedVarName = core::NAME_None;
                    bool IsDyn = false;
                    if (BName != nullptr && BName->isIdentifier())
                    {
                        ResolvedVarName = BName->identifier();
                    }
                    else if (BName != nullptr && BName->isDynamicIdent())
                    {
                        const auto Dyn = ResolveDynamicDeclName(BName->dynamicIdent());
                        if (Session.queryEngine().hasPendingExpansionWait())
                        {
                            return {ExpandControlFlow::Deferred};
                        }
                        if (!Dyn)
                        {
                            AnyError = true;
                            continue;
                        }
                        ResolvedVarName = *Dyn;
                        IsDyn = true;
                    }
                    else
                    {
                        continue;
                    }
                    SemDeclHeader Header;
                    Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel ? SemDeclKind::GlobalVar : (Var->modifiers().IsStatic ? SemDeclKind::StaticField : SemDeclKind::Field);
                    Header.Name = ResolvedVarName;
                    Header.Visibility = Var->modifiers().Visibility;
                    Header.IsStatic = Var->modifiers().IsStatic;
                    Header.IsComptime = Var->modifiers().IsComptime;
                    Header.Origin.Span = Binding.Span;
                    Header.Origin.KeywordTokenOrdinal = Var->Introducer.PrePruneOrdinal;
                    Header.AstDecl = Var;

                    ScopeBindingEntry Entry;
                    Entry.IsValueBinding = true;
                    Entry.IsComptimeConst = Var->modifiers().IsComptime && Var->Mutability == frontend::ast::MutabilityKind::Const;
                    Entry.IsComptimeVar = Var->modifiers().IsComptime && Var->Mutability == frontend::ast::MutabilityKind::Var;
                    const bool RegOk = RegisterGeneratedDecl(std::move(Header), BName->Span, Entry);
                    AnyError |= !RegOk;
                    const hir::DefId Def = Record.OrderedDecls.back();
                    ApplyCallSiteIfDynamic(IsDyn, ResolvedVarName, Def);

                    SemVarDetail Detail;
                    if (Record.Kind != DeclContainerKind::ModuleTopLevel)
                    {
                        Detail.DirectFieldOrdinal = NextFieldOrd++;
                    }
                    Detail.Mutability = Var->Mutability;
                    Detail.HasInitializer = Binding.Init != nullptr;
                    Detail.TypeSyntax = Binding.Type;
                    Detail.DefaultExprAst = Binding.Init;
                    Detail.DefinitionScope = EvalScope;
                    Session.storeVarDetail(Def, std::move(Detail));
                }
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::TypeAlias)
            {
                const auto* Alias = frontend::ast::cast<frontend::ast::TypeAliasDecl>(DeclNode);
                if (!Alias->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.Kind = SemDeclKind::TypeAlias;
                Header.Name = Alias->Name.identifier();
                Header.Visibility = Alias->modifiers().Visibility;
                Header.IsTemplate = Alias->modifiers().Template != nullptr;
                Header.Origin.Span = Alias->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = Alias->Introducer.PrePruneOrdinal;
                Header.AstDecl = Alias;
                AnyError |= !RegisterGeneratedDecl(std::move(Header), Alias->Name.Span, ScopeBindingEntry{});
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::CompositeType)
            {
                const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(DeclNode);
                if (!Comp->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
                switch (Comp->TypeKind)
                {
                case frontend::ast::CompositeTypeKind::Struct:
                    Header.Kind = SemDeclKind::Struct;
                    break;
                case frontend::ast::CompositeTypeKind::Class:
                    Header.Kind = SemDeclKind::Class;
                    break;
                case frontend::ast::CompositeTypeKind::Union:
                    Header.Kind = SemDeclKind::Union;
                    break;
                case frontend::ast::CompositeTypeKind::Enum:
                    Header.Kind = SemDeclKind::Enum;
                    break;
                }
                Header.Name = Comp->Name.identifier();
                Header.Visibility = Comp->modifiers().Visibility;
                Header.IsTemplate = Comp->modifiers().Template != nullptr;
                Header.IsOpaqueFfi = !Comp->Members.has_value();
                Header.Origin.Span = Comp->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = Comp->Introducer.PrePruneOrdinal;
                Header.AstDecl = Comp;
                AnyError |= !RegisterGeneratedDecl(std::move(Header), Comp->Name.Span, ScopeBindingEntry{});
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Interface)
            {
                const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(DeclNode);
                if (!Iface->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.Kind = SemDeclKind::Interface;
                Header.Name = Iface->Name.identifier();
                Header.Visibility = Iface->modifiers().Visibility;
                Header.IsTemplate = Iface->modifiers().Template != nullptr;
                Header.Origin.Span = Iface->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = Iface->Introducer.PrePruneOrdinal;
                Header.AstDecl = Iface;
                AnyError |= !RegisterGeneratedDecl(std::move(Header), Iface->Name.Span, ScopeBindingEntry{});
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::EnumCase)
            {
                const auto* Case = frontend::ast::cast<frontend::ast::EnumCaseDecl>(DeclNode);
                if (Record.Kind != DeclContainerKind::EnumBody)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaEnumCaseOutsideEnum>(Source, Case->getSourceRange());
                    AnyError = true;
                    continue;
                }
                const auto* Owner = Session.findLoadedDeclHeader(Record.ContainerDef);
                hir::DefId PrevVar;
                for (auto It = Record.OrderedDecls.rbegin(); It != Record.OrderedDecls.rend(); ++It)
                {
                    if (const auto* H = Session.findLoadedDeclHeader(*It); H && H->Kind == SemDeclKind::EnumVariant)
                    {
                        PrevVar = *It;
                        break;
                    }
                }
                for (const auto& Variant : Case->Variants)
                {
                    if (!Variant.Name.isIdentifier())
                    {
                        continue;
                    }
                    SemDeclHeader Header;
                    Header.Kind = SemDeclKind::EnumVariant;
                    Header.Name = Variant.Name.identifier();
                    Header.Visibility = Owner ? Owner->Visibility : frontend::ast::VisibilityKind::Default;
                    Header.Origin.Span = Variant.Span;
                    Header.Origin.KeywordTokenOrdinal = Variant.Introducer.PrePruneOrdinal;
                    Header.AstDecl = Case;
                    AnyError |= !RegisterGeneratedDecl(std::move(Header), Variant.Name.Span, ScopeBindingEntry{});
                    const hir::DefId Def = Record.OrderedDecls.back();
                    Session.storeEnumVariantDetail(Def, SemEnumVariantDetail{.HasExplicitValue = Variant.Discriminant != nullptr, .DiscriminantExprAst = Variant.Discriminant, .PreviousVariant = PrevVar});
                    PrevVar = Def;
                }
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Attribute)
            {
                const auto* AttrAst = frontend::ast::cast<frontend::ast::AttributeDecl>(DeclNode);
                if (Record.Kind != DeclContainerKind::ModuleTopLevel)
                {
                    const std::string AName = AttrAst->Name.isIdentifier() ? std::string(core::NamePool::instance().text(AttrAst->Name.identifier())) : std::string("<attribute>");
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeDeclInvalidContext>(Source, AttrAst->getSourceRange(), AName, "attribute declarations are only allowed at module top level");
                    AnyError = true;
                    continue;
                }
                if (!AttrAst->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.Kind = SemDeclKind::Attribute;
                Header.Name = AttrAst->Name.identifier();
                Header.Visibility = AttrAst->modifiers().Visibility;
                Header.IsComptime = AttrAst->modifiers().IsComptime;
                Header.IsTemplate = AttrAst->modifiers().Template != nullptr;
                Header.Origin.Span = AttrAst->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = AttrAst->Introducer.PrePruneOrdinal;
                Header.AstDecl = AttrAst;
                AnyError |= !RegisterGeneratedDecl(std::move(Header), AttrAst->Name.Span, ScopeBindingEntry{});
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Decorator)
            {
                const auto* DecoAst = frontend::ast::cast<frontend::ast::DecoratorDecl>(DeclNode);
                if (Record.Kind != DeclContainerKind::ModuleTopLevel)
                {
                    const std::string DName = DecoAst->Name.isIdentifier() ? std::string(core::NamePool::instance().text(DecoAst->Name.identifier())) : std::string("<decorator>");
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, DecoAst->getSourceRange(), DName, "decorator", "decorator declarations are only allowed at module top level");
                    AnyError = true;
                    continue;
                }
                if (!DecoAst->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.Kind = SemDeclKind::Decorator;
                Header.Name = DecoAst->Name.identifier();
                Header.Visibility = DecoAst->modifiers().Visibility;
                Header.IsComptime = true;
                Header.IsTemplate = DecoAst->modifiers().Template != nullptr;
                Header.Origin.Span = DecoAst->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = DecoAst->Introducer.PrePruneOrdinal;
                Header.AstDecl = DecoAst;
                AnyError |= !RegisterGeneratedDecl(std::move(Header), DecoAst->Name.Span, ScopeBindingEntry{});
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Extend)
            {
                const auto* Ext = frontend::ast::cast<frontend::ast::ExtendDecl>(DeclNode);
                if (Record.Kind != DeclContainerKind::ModuleTopLevel)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Ext->getSourceRange(), "nested extend declaration");
                    AnyError = true;
                    continue;
                }
                if (Ext->modifiers().Template != nullptr)
                {
                    for (const auto& Param : Ext->modifiers().Template->Params)
                    {
                        if (const auto* Normal = Param.normal(); Normal != nullptr && Normal->DefaultValue != nullptr)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendDefaultTemplateParam>(Source, Param.Span);
                            AnyError = true;
                        }
                    }
                }
                SemDeclHeader Header;
                Header.OwnerDef = Record.ContainerDef;
                Header.LexicalScope = EvalScope;
                Header.Kind = SemDeclKind::Extend;
                Header.Name = core::NAME_None;
                Header.Visibility = Ext->modifiers().Visibility;
                Header.IsTemplate = Ext->modifiers().Template != nullptr;
                Header.Hygiene = BaseHygiene;
                Header.BodyHygiene = BaseHygiene;
                Header.Origin.Source = Source;
                Header.Origin.Span = Ext->getSourceRange();
                Header.Origin.KeywordOriginModule = OwnerMod;
                Header.Origin.KeywordTokenOrdinal = Ext->Introducer.PrePruneOrdinal;
                Header.Origin.ExpansionChain = Chain;
                Header.AstDecl = Ext;
                const hir::DefId Def = Session.allocateDefId(OwnerMod, std::move(Header));
                Record.OrderedDecls.push_back(Def);
                Record.DeclarationPositions.emplace_back();
                Session.extendRegistry().registerOwnedExtension(OwnerMod, Def);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, DeclNode->getSourceRange(), frontend::ast::declKindName(DeclNode->getKind()));
                AnyError = true;
            }
        }
        return {AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal};
    }

    namespace
    {
        void collectStaticNamesFromDecls(std::span<const frontend::ast::Decl* const> Decls, PendingExpansionMask& Mask)
        {
            for (const frontend::ast::Decl* D : Decls)
            {
                if (D == nullptr)
                {
                    continue;
                }
                switch (D->getKind())
                {
                case frontend::ast::DeclKind::Func:
                    {
                        const auto* Fn = frontend::ast::cast<frontend::ast::FuncDecl>(D);
                        if (Fn->Name.isIdentifier())
                        {
                            Mask.KnownStaticNames.insert(Fn->Name.identifier());
                        }
                        else if (Fn->Name.isDynamicIdent())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        break;
                    }
                case frontend::ast::DeclKind::Var:
                    {
                        const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(D);
                        for (const auto& B : Var->Bindings)
                        {
                            const auto* BN = B.Target ? B.Target->name() : nullptr;
                            if (BN && BN->isIdentifier())
                            {
                                Mask.KnownStaticNames.insert(BN->identifier());
                            }
                            else if (BN && BN->isDynamicIdent())
                            {
                                Mask.HasWildcardSpliceOrDynamic = true;
                            }
                        }
                        break;
                    }
                case frontend::ast::DeclKind::CompositeType:
                    {
                        const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(D);
                        if (Comp->Name.isIdentifier())
                        {
                            Mask.KnownStaticNames.insert(Comp->Name.identifier());
                        }
                        else if (Comp->Name.isDynamicIdent())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        break;
                    }
                case frontend::ast::DeclKind::Interface:
                    {
                        const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(D);
                        if (Iface->Name.isIdentifier())
                        {
                            Mask.KnownStaticNames.insert(Iface->Name.identifier());
                        }
                        else if (Iface->Name.isDynamicIdent())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        break;
                    }
                case frontend::ast::DeclKind::TypeAlias:
                    {
                        const auto* Alias = frontend::ast::cast<frontend::ast::TypeAliasDecl>(D);
                        if (Alias->Name.isIdentifier())
                        {
                            Mask.KnownStaticNames.insert(Alias->Name.identifier());
                        }
                        else if (Alias->Name.isDynamicIdent())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        break;
                    }
                case frontend::ast::DeclKind::EnumCase:
                    {
                        const auto* Case = frontend::ast::cast<frontend::ast::EnumCaseDecl>(D);
                        for (const auto& V : Case->Variants)
                        {
                            if (V.Name.isIdentifier())
                            {
                                Mask.KnownStaticNames.insert(V.Name.identifier());
                            }
                            else if (V.Name.isDynamicIdent())
                            {
                                Mask.HasWildcardSpliceOrDynamic = true;
                            }
                        }
                        break;
                    }
                case frontend::ast::DeclKind::ComptimeIf:
                    {
                        const auto* CIf = frontend::ast::cast<frontend::ast::ComptimeDeclIf>(D);
                        const auto VisitBranch = [&](const frontend::ast::DeclSpliceBranch& B)
                        {
                            if (B.isSpliceDecl())
                            {
                                Mask.HasWildcardSpliceOrDynamic = true;
                            }
                            else
                            {
                                collectStaticNamesFromDecls(B.decls(), Mask);
                            }
                        };
                        VisitBranch(CIf->ThenBranch);
                        for (const auto& Elif : CIf->ElifBranches)
                        {
                            VisitBranch(Elif.Branch);
                        }
                        if (CIf->ElseBranch.has_value())
                        {
                            VisitBranch(*CIf->ElseBranch);
                        }
                        break;
                    }
                case frontend::ast::DeclKind::ComptimeFor:
                    {
                        const auto* CFor = frontend::ast::cast<frontend::ast::ComptimeDeclFor>(D);
                        if (CFor->Body.isSpliceDecl())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        else
                        {
                            collectStaticNamesFromDecls(CFor->Body.decls(), Mask);
                        }
                        break;
                    }
                case frontend::ast::DeclKind::Splice:
                    Mask.HasWildcardSpliceOrDynamic = true;
                    break;
                case frontend::ast::DeclKind::ComptimeBlock:
                    break;
                default:
                    break;
                }
            }
        }
    } // namespace

    bool DeclExpander::expandWorkItemsToFixedPoint(std::span<PendingContainerEntry> Containers, std::span<const ModuleId> SccModules)
    {
        struct WorkItem
        {
                std::uint32_t ProducerIndex = 0;
                std::size_t ContainerIdx = 0;
                const frontend::ast::Decl* AstDecl = nullptr;
                ScopeId ContainerScope;
                core::SourceId Source;
                core::SourceRange Span;
                PendingExpansionMask Mask;
                ComptimeForResumeState Resume;
                ExpansionWaitRecord LastWait;
                bool Completed = false;
                bool Failed = false;
        };

        struct ContainerSnapshot
        {
                std::size_t OrderedDecls = 0;
                std::size_t DeclarationPositions = 0;
                std::size_t ValidationItems = 0;
                std::size_t ExpandedBases = 0;
                std::size_t DeclHeaders = 0;
                std::size_t OwnedExtends = 0;
        };

        std::vector<WorkItem> Items;
        for (std::size_t CIdx = 0U; CIdx < Containers.size(); ++CIdx)
        {
            PendingContainerEntry& Cont = Containers[CIdx];
            if (Cont.Record == nullptr || Cont.Record->DeferredPendingDecls.empty())
            {
                continue;
            }
            const core::SourceId Src = Cont.SrcMod != nullptr ? Cont.SrcMod->sourceId() : core::SourceId{};
            auto Deferred = std::move(Cont.Record->DeferredPendingDecls);
            Cont.Record->DeferredPendingDecls.clear();
            for (const frontend::ast::Decl* D : Deferred)
            {
                if (D == nullptr)
                {
                    continue;
                }
                WorkItem Item;
                Item.ProducerIndex = static_cast<std::uint32_t>(Items.size());
                Item.ContainerIdx = CIdx;
                Item.AstDecl = D;
                Item.ContainerScope = Cont.Record->ContainerScope;
                Item.Source = Src;
                Item.Span = D->getSourceRange();
                Item.Mask.ProducerIndex = Item.ProducerIndex;
                collectStaticNamesFromDecls(std::span(&D, 1U), Item.Mask);
                if (!Item.Mask.KnownStaticNames.empty() || Item.Mask.HasWildcardSpliceOrDynamic)
                {
                    Session.nameResolver().registerPendingExpansion(Item.ContainerScope, Item.Mask);
                }
                Items.push_back(std::move(Item));
            }
        }
        INK_RETURN_IF(Items.empty(), true);

        const auto SnapshotOf = [&](const PendingContainerEntry& Cont) -> ContainerSnapshot
        {
            return ContainerSnapshot{Cont.Record->OrderedDecls.size(), Cont.Record->DeclarationPositions.size(), Cont.Record->ValidationItems.size(), Cont.Record->ExpandedBases.size(), Session.declHeaderCount(Cont.ModId), Session.extendRegistry().ownedExtensionsOf(Cont.ModId).size()};
        };

        const auto RollbackTo = [&](PendingContainerEntry& Cont, const ContainerSnapshot& Snap)
        {
            for (std::size_t I = Snap.OrderedDecls; I < Cont.Record->OrderedDecls.size(); ++I)
            {
                Session.nameResolver().removeDeclFromScope(Cont.Record->ContainerScope, Cont.Record->OrderedDecls[I]);
            }
            Cont.Record->OrderedDecls.resize(Snap.OrderedDecls);
            Cont.Record->DeclarationPositions.resize(Snap.DeclarationPositions);
            Cont.Record->ValidationItems.resize(Snap.ValidationItems);
            Cont.Record->ExpandedBases.resize(Snap.ExpandedBases);
            Session.extendRegistry().rollbackOwnedExtensions(Cont.ModId, Snap.OwnedExtends);
            Session.rollbackDeclHeaders(Cont.ModId, Snap.DeclHeaders);
        };

        const auto NotifyAdded = [&](PendingContainerEntry& Cont, std::size_t PrevDeclCount) -> bool
        {
            bool Ok = evaluateDeclarationAttributes(*Cont.Record, PrevDeclCount);
            if (Cont.Record->OrderedDecls.size() > PrevDeclCount && Cont.Record->InstanceKey == nullptr)
            {
                if (Cont.Record->Kind == DeclContainerKind::ModuleTopLevel)
                {
                    std::unordered_set<core::Name> AddedNames;
                    for (std::size_t I = PrevDeclCount; I < Cont.Record->OrderedDecls.size(); ++I)
                    {
                        if (const auto* Hdr = Session.findLoadedDeclHeader(Cont.Record->OrderedDecls[I]); Hdr && Hdr->Name != core::NAME_None)
                        {
                            AddedNames.insert(Hdr->Name);
                        }
                    }
                    const auto& Syms = Session.nameResolver().scope(Cont.Record->ContainerScope).Symbols;
                    for (const core::Name Added : AddedNames)
                    {
                        std::vector<hir::DefId> ExistingOverloads;
                        if (const auto It = Syms.find(Added); It != Syms.end())
                        {
                            for (const auto& Entry : It->second)
                            {
                                ExistingOverloads.push_back(Entry.Def);
                            }
                        }
                        Session.queryEngine().invalidateQueriesForAddedName(Cont.ModId, Added, ExistingOverloads);
                    }
                }
                if (!SccModules.empty())
                {
                    static_cast<void>(Imports.rebindModuleSccImports(SccModules, false));
                }
            }
            return Ok;
        };

        const auto RunItemOnce = [&](WorkItem& Item, bool TrackPrefixSegments) -> ExpandDeclControlResult
        {
            PendingContainerEntry& Cont = Containers[Item.ContainerIdx];
            LabelScopeStack LocalLabels;
            std::uint64_t StepCounter = 0U;
            Item.Resume.TrackPrefixSegments = TrackPrefixSegments && Item.AstDecl->getKind() == frontend::ast::DeclKind::ComptimeFor;
            return expandDeclList(*Cont.Record, Cont.Record->ContainerScope, std::span(&Item.AstDecl, 1U), Cont.BaseHygiene, Cont.Chain, false, LocalLabels, StepCounter, {}, &Item.Resume);
        };

        if (!SccModules.empty())
        {
            static_cast<void>(Imports.rebindModuleSccImports(SccModules, false));
        }

        bool AllOk = true;
        while (true)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            bool MadeProgress = false;
            std::vector<std::size_t> Remaining;
            for (std::size_t I = 0U; I < Items.size(); ++I)
            {
                if (!Items[I].Completed && !Items[I].Failed)
                {
                    Remaining.push_back(I);
                }
            }
            if (Remaining.empty())
            {
                break;
            }

            // Phase A: normal fixed-point progress pass.
            for (const std::size_t Idx : Remaining)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                WorkItem& Item = Items[Idx];
                PendingContainerEntry& Cont = Containers[Item.ContainerIdx];
                const ContainerSnapshot Snap = SnapshotOf(Cont);
                const std::size_t PrevIterCount = Item.Resume.NextIterationIndex;

                ExpansionDeferTrap DeferTrap(Session.queryEngine());
                AttemptDiagnostics AttemptDiags;
                AttemptScopeGuard DiagGuard(Session.diagEmitter(), AttemptDiags);
                const ExpandDeclControlResult Ctrl = RunItemOnce(Item, true);

                if (Ctrl.Flow == ExpandControlFlow::Deferred || DeferTrap.hasPendingWait())
                {
                    DiagGuard.finish(AttemptDisposition::Discard);
                    if (Item.AstDecl->getKind() != frontend::ast::DeclKind::ComptimeFor || Item.Resume.NextIterationIndex == PrevIterCount)
                    {
                        RollbackTo(Cont, Snap);
                    }
                    Item.LastWait = DeferTrap.takeWaitRecord();
                    continue;
                }

                Session.nameResolver().removePendingExpansion(Item.ContainerScope, Item.ProducerIndex);
                DiagGuard.finish(AttemptDisposition::Retain);
                Session.diagEmitter().finishAttempt(Item.Resume.RetainedPrefixDiags, AttemptDisposition::Commit);
                Session.diagEmitter().finishAttempt(AttemptDiags, AttemptDisposition::Commit);
                const bool AttrOk = NotifyAdded(Cont, Snap.OrderedDecls);
                const bool Ok = Ctrl.Flow != ExpandControlFlow::Error && AttrOk;
                Item.Completed = Ok;
                Item.Failed = !Ok;
                AllOk &= Ok;
                MadeProgress = true;
            }

            if (MadeProgress)
            {
                continue;
            }

            // Phase B: zero-progress round with remaining blocked items -> Speculative Recheck (arch-sema-expansion-recheck).
            struct ProducedSymbol
            {
                    ModuleId OwnerMod;
                    ScopeId ContainerScope;
                    core::Name Name = core::NAME_None;
                    bool IsPublic = false;
                    bool IsExtend = false;
            };
            struct TrialResult
            {
                    bool Succeeded = false;
                    std::vector<SpeculativeLookupObservation> ObservedLookups;
                    std::vector<ProducedSymbol> Produced;
            };

            std::unordered_map<std::size_t, TrialResult> Trials;
            for (const std::size_t Idx : Remaining)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                WorkItem& Item = Items[Idx];
                PendingContainerEntry& Cont = Containers[Item.ContainerIdx];
                const ContainerSnapshot Snap = SnapshotOf(Cont);
                const std::size_t PrevIter = Item.Resume.NextIterationIndex;
                TrialResult Trial;
                {
                    SpeculativeTrialGuard TrialQueryGuard(Session.queryEngine());
                    SuspendPendingExpansionsGuard SuspendGuard(Session.nameResolver());
                    SpeculativeLookupObserverGuard ObsGuard(Session.nameResolver(), Trial.ObservedLookups);
                    CandidateDiagnostics TrialCand;
                    CandidateEffectScope CandGuard(Session.diagEmitter(), TrialCand);
                    AttemptDiagnostics TrialAttempt;
                    AttemptScopeGuard DiagGuard(Session.diagEmitter(), TrialAttempt);
                    const ExpandDeclControlResult Ctrl = RunItemOnce(Item, false);
                    Trial.Succeeded = Ctrl.Flow != ExpandControlFlow::Error && TrialAttempt.HardErrors == 0U;
                    for (std::size_t D = Snap.OrderedDecls; D < Cont.Record->OrderedDecls.size(); ++D)
                    {
                        if (const auto* Hdr = Session.findLoadedDeclHeader(Cont.Record->OrderedDecls[D]))
                        {
                            Trial.Produced.push_back(ProducedSymbol{Cont.ModId, Cont.Record->ContainerScope, Hdr->Name, Hdr->Visibility == frontend::ast::VisibilityKind::Public, Hdr->Kind == SemDeclKind::Extend});
                        }
                    }
                    DiagGuard.finish(AttemptDisposition::Discard);
                    Session.queryEngine().discardCandidateEffects(TrialCand);
                }
                RollbackTo(Cont, Snap);
                Item.Resume.NextIterationIndex = PrevIter;
                Trials.emplace(Idx, std::move(Trial));
            }

            const auto DoesTrialAffectLookup = [&](const TrialResult& Prod, const SpeculativeLookupObservation& Obs) -> bool
            {
                for (const ProducedSymbol& Sym : Prod.Produced)
                {
                    if (Sym.IsExtend)
                    {
                        return true;
                    }
                    if (Sym.Name == core::NAME_None || Sym.Name != Obs.Name)
                    {
                        continue;
                    }
                    if (Obs.QualifiedModule.has_value())
                    {
                        if (*Obs.QualifiedModule == Sym.OwnerMod)
                        {
                            return true;
                        }
                        continue;
                    }
                    if (Obs.UseScope.valid())
                    {
                        const ModuleId ObsMod = Session.nameResolver().scope(Obs.UseScope).OwnerModule;
                        if (Sym.ContainerScope == Obs.UseScope || ObsMod == Sym.OwnerMod || (Sym.IsPublic && !SccModules.empty()))
                        {
                            return true;
                        }
                    }
                }
                return false;
            };

            std::unordered_map<std::size_t, std::vector<std::size_t>> AffectedBy;
            std::vector<std::size_t> StableItems;
            std::vector<std::size_t> SucceededItems;
            for (const std::size_t Idx : Remaining)
            {
                const TrialResult& Trial = Trials[Idx];
                if (!Trial.Succeeded)
                {
                    continue;
                }
                SucceededItems.push_back(Idx);
                for (const std::size_t OtherIdx : Remaining)
                {
                    if (OtherIdx == Idx || !Trials[OtherIdx].Succeeded)
                    {
                        continue;
                    }
                    const bool Affected = std::ranges::any_of(Trial.ObservedLookups, [&](const SpeculativeLookupObservation& Obs)
                                                              {
                                                                  return DoesTrialAffectLookup(Trials[OtherIdx], Obs);
                                                              });
                    if (Affected)
                    {
                        AffectedBy[Idx].push_back(OtherIdx);
                    }
                }
                if (AffectedBy[Idx].empty())
                {
                    StableItems.push_back(Idx);
                }
            }

            // Case 1: Commit stable items (whose lookups are unaffected by any other pending item's products).
            if (!StableItems.empty())
            {
                for (const std::size_t Idx : StableItems)
                {
                    WorkItem& Item = Items[Idx];
                    PendingContainerEntry& Cont = Containers[Item.ContainerIdx];
                    const ContainerSnapshot Snap = SnapshotOf(Cont);
                    AttemptDiagnostics FinalAttempt;
                    {
                        SuspendPendingExpansionsGuard SuspendGuard(Session.nameResolver());
                        AttemptScopeGuard DiagGuard(Session.diagEmitter(), FinalAttempt);
                        const ExpandDeclControlResult Ctrl = RunItemOnce(Item, true);
                        DiagGuard.finish(AttemptDisposition::Retain);
                        Session.nameResolver().removePendingExpansion(Item.ContainerScope, Item.ProducerIndex);
                        Session.diagEmitter().finishAttempt(Item.Resume.RetainedPrefixDiags, AttemptDisposition::Commit);
                        Session.diagEmitter().finishAttempt(FinalAttempt, AttemptDisposition::Commit);
                        const bool AttrOk = NotifyAdded(Cont, Snap.OrderedDecls);
                        const bool Ok = Ctrl.Flow != ExpandControlFlow::Error && AttrOk;
                        Item.Completed = Ok;
                        Item.Failed = !Ok;
                        AllOk &= Ok;
                    }
                }
                continue;
            }

            // Case 2a: All succeeded trials mutually affect each other's lookup/overload choices -> real cycle INK-S0152.
            if (!SucceededItems.empty())
            {
                std::vector<std::size_t> Path;
                std::unordered_map<std::size_t, std::size_t> PosInPath;
                std::size_t Cur = SucceededItems.front();
                while (!PosInPath.contains(Cur))
                {
                    PosInPath[Cur] = Path.size();
                    Path.push_back(Cur);
                    Cur = AffectedBy[Cur].front();
                }
                const std::size_t CycleStart = PosInPath[Cur];
                std::vector<core::DiagnosticRelatedInformation> Notes;
                std::string CycleDesc;
                for (std::size_t P = CycleStart; P < Path.size(); ++P)
                {
                    const WorkItem& W = Items[Path[P]];
                    if (!CycleDesc.empty())
                    {
                        CycleDesc.append(" -> ");
                    }
                    const std::string Step = "expansion#" + std::to_string(W.ProducerIndex);
                    CycleDesc.append(Step);
                    Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::CycleEdge, W.Source, W.Span, {core::DiagnosticArgument{core::DiagnosticArgumentName::Description, Step}}});
                    Session.nameResolver().removePendingExpansion(W.ContainerScope, W.ProducerIndex);
                    Items[Path[P]].Failed = true;
                }
                CycleDesc.append(" -> expansion#").append(std::to_string(Items[Cur].ProducerIndex));
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaExpansionOrderCycle>(Items[Cur].Source, Items[Cur].Span, Notes, CycleDesc);
                AllOk = false;
                continue;
            }

            // Case 2b: Zero trials succeeded. Check whether KNOWN static declarations mutually wait on each other (INK-S0152),
            // without treating wildcard masks alone as proof of a cycle!
            std::unordered_map<std::size_t, std::vector<std::size_t>> KnownWaitEdges;
            for (const std::size_t Idx : Remaining)
            {
                const WorkItem& Waiter = Items[Idx];
                for (const ExpansionWaitSite& Site : Waiter.LastWait.Sites)
                {
                    for (const std::uint32_t ProdIdx : Site.Producers)
                    {
                        if (ProdIdx < Items.size() && !Items[ProdIdx].Completed && !Items[ProdIdx].Failed && Items[ProdIdx].Mask.KnownStaticNames.contains(Site.Name))
                        {
                            if (!std::ranges::contains(KnownWaitEdges[Idx], static_cast<std::size_t>(ProdIdx)))
                            {
                                KnownWaitEdges[Idx].push_back(static_cast<std::size_t>(ProdIdx));
                            }
                        }
                    }
                }
            }

            // DFS for a cycle in KnownWaitEdges.
            std::unordered_map<std::size_t, int> Color;
            std::vector<std::size_t> Stack;
            std::vector<std::size_t> FoundCycle;
            const auto DfsCycle = [&](auto& Self, std::size_t U) -> bool
            {
                Color[U] = 1;
                Stack.push_back(U);
                if (const auto It = KnownWaitEdges.find(U); It != KnownWaitEdges.end())
                {
                    for (const std::size_t V : It->second)
                    {
                        if (Color[V] == 1)
                        {
                            const auto Pos = std::ranges::find(Stack, V);
                            FoundCycle.assign(Pos, Stack.end());
                            return true;
                        }
                        if (Color[V] == 0 && Self(Self, V))
                        {
                            return true;
                        }
                    }
                }
                Stack.pop_back();
                Color[U] = 2;
                return false;
            };
            for (const std::size_t Idx : Remaining)
            {
                if (Color[Idx] == 0 && DfsCycle(DfsCycle, Idx))
                {
                    break;
                }
            }

            if (!FoundCycle.empty())
            {
                std::vector<core::DiagnosticRelatedInformation> Notes;
                std::string CycleDesc;
                for (const std::size_t Idx : FoundCycle)
                {
                    const WorkItem& W = Items[Idx];
                    if (!CycleDesc.empty())
                    {
                        CycleDesc.append(" -> ");
                    }
                    const std::string Step = "expansion#" + std::to_string(W.ProducerIndex);
                    CycleDesc.append(Step);
                    Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::CycleEdge, W.Source, W.Span, {core::DiagnosticArgument{core::DiagnosticArgumentName::Description, Step}}});
                    Session.nameResolver().removePendingExpansion(W.ContainerScope, W.ProducerIndex);
                    Items[Idx].Failed = true;
                }
                const WorkItem& First = Items[FoundCycle.front()];
                CycleDesc.append(" -> expansion#").append(std::to_string(First.ProducerIndex));
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaExpansionOrderCycle>(First.Source, First.Span, Notes, CycleDesc);
                AllOk = false;
                continue;
            }

            // No proven cycle: remove remaining wildcard masks and re-run to surface ordinary lookup/resolution errors at original use sites.
            for (const std::size_t Idx : Remaining)
            {
                Session.nameResolver().removePendingExpansion(Items[Idx].ContainerScope, Items[Idx].ProducerIndex);
            }
            for (const std::size_t Idx : Remaining)
            {
                WorkItem& Item = Items[Idx];
                AttemptDiagnostics FailAttempt;
                AttemptScopeGuard DiagGuard(Session.diagEmitter(), FailAttempt);
                static_cast<void>(RunItemOnce(Item, false));
                DiagGuard.finish(AttemptDisposition::Retain);
                Session.diagEmitter().finishAttempt(Item.Resume.RetainedPrefixDiags, AttemptDisposition::Commit);
                Session.diagEmitter().finishAttempt(FailAttempt, AttemptDisposition::Commit);
                Item.Failed = true;
                AllOk = false;
            }
            break;
        }

        // Clean up any leftover masks (defensive).
        for (const WorkItem& Item : Items)
        {
            Session.nameResolver().removePendingExpansion(Item.ContainerScope, Item.ProducerIndex);
        }
        return AllOk;
    }
} // namespace ink::sema
