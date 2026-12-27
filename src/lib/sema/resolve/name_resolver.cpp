#include "ink/sema/resolve/name_resolver.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>

namespace ink::sema
{
    NameResolver::NameResolver(SemaSession& Session)
        : Session(Session)
    {
        for (const auto& Type : hir::BuiltinTypes)
        {
            if (Type.Visible)
            {
                HardReservedNames.insert(core::NamePool::instance().intern(Type.Name));
            }
        }
        HardReservedNames.insert(core::NamePool::instance().intern(BuiltinPackage));
        for (const auto& Constructor : BuiltinConstructors)
        {
            HardReservedNames.insert(core::NamePool::instance().intern(Constructor.Name));
        }
        for (const auto& Attr : builtinAttributes())
        {
            if (Attr.Reserved)
            {
                HardReservedNames.insert(core::NamePool::instance().intern(Attr.Name));
            }
        }
    }

    ScopeId NameResolver::createScope(ScopeId Parent, ModuleId OwnerModule, ScopeKind Kind, hir::DefId OwnerDecl)
    {
        const ScopeId Id{static_cast<std::uint32_t>(Scopes.size())};
        LexicalScopeNode Node;
        Node.Id = Id;
        Node.Parent = Parent;
        Node.OwnerModule = OwnerModule;
        Node.Kind = Kind;
        Node.OwnerDecl = OwnerDecl;
        if (Kind == ScopeKind::ModuleRoot)
        {
            bindPreludeNamespace(OwnerModule);
        }
        else if (Kind == ScopeKind::FuncParams)
        {
            Node.IsLocalValueBarrier = true;
            Node.AllowOuterComptimeConstOnly = true;
            Node.AllowOuterComptimeVarRead = false;
        }
        else if (Kind == ScopeKind::LambdaParams)
        {
            Node.IsLocalValueBarrier = true;
            Node.AllowOuterComptimeConstOnly = true;
            Node.AllowOuterComptimeVarRead = true;
        }
        else if (Kind == ScopeKind::NominalBody)
        {
            Node.IsLocalValueBarrier = true;
            Node.AllowOuterComptimeConstOnly = true;
            Node.AllowOuterComptimeVarRead = true;
            Node.ForbidsSelfRedecl = true;
        }
        else if (Kind == ScopeKind::InterfaceBody)
        {
            Node.IsLocalValueBarrier = true;
            Node.AllowOuterComptimeConstOnly = true;
            Node.AllowOuterComptimeVarRead = true;
            Node.ForbidsSelfUse = true;
            Node.ForbidsSelfRedecl = true;
        }
        else if (Kind == ScopeKind::ExtendBody)
        {
            Node.IsLocalValueBarrier = true;
            Node.AllowOuterComptimeConstOnly = true;
            Node.AllowOuterComptimeVarRead = true;
            Node.ForbidsSelfRedecl = true;
        }
        Scopes.push_back(std::move(Node));
        return Id;
    }

    LexicalScopeNode& NameResolver::scope(ScopeId Id) noexcept
    {
        INK_CHECK(Id.valid() && Id.Index < Scopes.size());
        return Scopes[Id.Index];
    }

    const LexicalScopeNode& NameResolver::scope(ScopeId Id) const noexcept
    {
        INK_CHECK(Id.valid() && Id.Index < Scopes.size());
        return Scopes[Id.Index];
    }

    bool NameResolver::isHardReservedTopLevelName(core::Name Name) const noexcept
    {
        return HardReservedNames.contains(Name);
    }

    bool NameResolver::isOuterTemplateParamName(ScopeId FromScope, core::Name Name) const noexcept
    {
        for (ScopeId Cursor = FromScope; Cursor.valid(); Cursor = Scopes[Cursor.Index].Parent)
        {
            const LexicalScopeNode& Node = Scopes[Cursor.Index];
            INK_RETURN_IF(Node.Kind == ScopeKind::TemplateParams && Node.Symbols.contains(Name), true);
        }
        return false;
    }

    bool NameResolver::isInsideSelfRestrictedScope(ScopeId FromScope) const noexcept
    {
        for (ScopeId Cursor = FromScope; Cursor.valid(); Cursor = Scopes[Cursor.Index].Parent)
        {
            INK_RETURN_IF(Scopes[Cursor.Index].ForbidsSelfRedecl, true);
        }
        return false;
    }

    bool NameResolver::validateProtocolName(core::Name Name, SemDeclKind Kind, core::SourceId Source, core::SourceRange Span) const
    {
        const auto Spelling = core::NamePool::instance().text(Name);
        INK_RETURN_IF(!isReservedProtocolName(Spelling), true);
        if (!isKnownProtocolName(Spelling))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnknownReservedDunderName>(Source, Span, Spelling);
            return false;
        }
        switch (Kind)
        {
        case SemDeclKind::Method:
        case SemDeclKind::ExplicitInterfaceImplMethod:
        case SemDeclKind::Constructor:
        case SemDeclKind::InitHookMethod:
        case SemDeclKind::DeinitMethod:
            return true;
        default:
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaProtocolSignatureInvalid>(Source, Span, Spelling, "a protocol name requires a member method");
            return false;
        }
    }

    bool NameResolver::diagnoseConflict(core::Name Name, core::SourceId Source, core::SourceRange Span, core::SourceId PreviousSource, core::SourceRange PreviousSpan) const
    {
        std::vector<core::DiagnosticRelatedInformation> Notes;
        if (PreviousSource.valid())
        {
            Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, PreviousSource, PreviousSpan, {}});
        }
        Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Source, Span, Notes, core::NamePool::instance().text(Name));
        return false;
    }

    bool NameResolver::declareSymbol(ScopeId Scope, core::Name Name, ScopeBindingEntry Entry, core::SourceId Source, core::SourceRange Span)
    {
        LexicalScopeNode& Node = scope(Scope);
        const auto* NewHeader = Session.findLoadedDeclHeader(Entry.Def);
        INK_RETURN_IF(!validateProtocolName(Name, NewHeader != nullptr ? NewHeader->Kind : SemDeclKind::Module, Source, Span), false);

        const std::string NameStr(core::NamePool::instance().text(Name));
        if (NameStr == "Self" && isInsideSelfRestrictedScope(Scope))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidSelfTypeUse>(Source, Span, "type or extension scope");
            return false;
        }

        if (isOuterTemplateParamName(Scope, Name))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateParamShadowed>(Source, Span, NameStr);
            return false;
        }

        if (Node.Kind == ScopeKind::ModuleRoot && isHardReservedTopLevelName(Name))
        {
            const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath);
            const bool AllowBuiltinSelf = Session.options().Mode == BootstrapMode::BuildingBuiltin && BuiltinMod == Node.OwnerModule && !Entry.IsImported;
            const bool ImportedFromBuiltin = Entry.IsImported && BuiltinMod && Entry.Def.ModuleIndex == BuiltinMod->Index && NewHeader != nullptr && NewHeader->Name == Name;
            if (!AllowBuiltinSelf && !ImportedFromBuiltin)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaHardReservedTopLevelName>(Source, Span, NameStr);
                return false;
            }
        }

        if (Node.Kind == ScopeKind::ModuleRoot)
        {
            if (const auto* Tree = moduleNamespaceTree(Node.OwnerModule))
            {
                if (const auto Found = Tree->Children.find(Name); Found != Tree->Children.end())
                {
                    return diagnoseConflict(Name, Source, Span, Found->second->BoundSource, Found->second->BoundSpan);
                }
            }
        }

        const auto IsFunction = [](const SemDeclHeader* Header)
        {
            return Header != nullptr && (Header->Kind == SemDeclKind::Function || Header->Kind == SemDeclKind::Method || Header->Kind == SemDeclKind::Constructor);
        };
        const auto IsField = [](const SemDeclHeader* Header)
        {
            return Header && (Header->Kind == SemDeclKind::Field || Header->Kind == SemDeclKind::StaticField);
        };
        const bool MemberScope = Node.Kind == ScopeKind::NominalBody || Node.Kind == ScopeKind::InterfaceBody || Node.Kind == ScopeKind::ExtendBody;
        auto& Bucket = Node.Symbols[Name];
        for (const auto& Existing : Bucket)
        {
            INK_RETURN_IF(Existing.Def == Entry.Def, true);
            // Hygiene limits lookup, but all direct members share a single
            // namespace, including members introduced by distinct expansions.
            if (!MemberScope && !Session.hygieneTable().sameExpansionContext(Existing.Hygiene, Entry.Hygiene))
            {
                continue;
            }
            const auto* Previous = Session.findLoadedDeclHeader(Existing.Def);
            if (Node.Kind == ScopeKind::NominalBody && IsField(Previous) && IsField(NewHeader))
            {
                const auto* Owner = Session.findLoadedDeclHeader(Node.OwnerDecl);
                const auto OwnerName = Owner ? core::NamePool::instance().text(Owner->Name) : std::string_view("<type>");
                std::vector<core::DiagnosticRelatedInformation> Notes;
                if (Previous->Origin.Source.valid())
                {
                    Notes.push_back({core::DiagnosticRelatedKind::PreviousDeclaration, Previous->Origin.Source, Previous->Origin.Span, {}});
                }
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateFieldName>(Source, Span, Notes, NameStr, OwnerName);
                return false;
            }
            if (Node.Kind == ScopeKind::LexicalBlock)
            {
                // Only a later statement may shadow an earlier value binding.
                if (Entry.IsValueBinding && Existing.IsValueBinding && Existing.VisibleFromOrder != Entry.VisibleFromOrder)
                {
                    continue;
                }
            }
            else if (IsFunction(NewHeader) && IsFunction(Previous))
            {
                continue;
            }
            INK_RETURN_IF(Existing.IsImported || Previous == nullptr, diagnoseConflict(Name, Source, Span, Existing.ImportSource, Existing.ImportSpan));
            return diagnoseConflict(Name, Source, Span, Previous->Origin.Source, Previous->Origin.Span);
        }

        Bucket.push_back(Entry);
        return true;
    }

    void NameResolver::registerPendingExpansion(ScopeId Scope, PendingExpansionMask Mask)
    {
        scope(Scope).PendingExpansions.push_back(std::move(Mask));
    }

    void NameResolver::bindPreludeNamespace(ModuleId OwnerModule)
    {
        if (const auto Builtin = Session.findModuleByPath(BuiltinModulePath))
        {
            bindNamespacePath(OwnerModule, builtinModuleSegments(), *Builtin, {}, {});
        }
        const auto Mode = Session.options().Mode;
        if (Mode == BootstrapMode::Normal || Mode == BootstrapMode::BuildingStdConcurrency)
        {
            auto& Names = core::NamePool::instance();
            for (const ModuleId CoreModId : Session.coreModules())
            {
                const ModuleInterface* CoreMod = Session.getModule(CoreModId);
                if (CoreMod == nullptr)
                {
                    continue;
                }
                const std::string_view PathView = CoreMod->canonicalPath();
                std::vector<core::Name> Segs;
                std::size_t Start = 0U;
                while (Start <= PathView.size())
                {
                    const std::size_t Dot = PathView.find('.', Start);
                    const std::string_view Part = Dot == std::string_view::npos ? PathView.substr(Start) : PathView.substr(Start, Dot - Start);
                    if (!Part.empty())
                    {
                        Segs.push_back(Names.intern(Part));
                    }
                    if (Dot == std::string_view::npos)
                    {
                        break;
                    }
                    Start = Dot + 1U;
                }
                if (!Segs.empty())
                {
                    bindNamespacePath(OwnerModule, Segs, CoreModId, {}, {});
                    Session.extendRegistry().activateModuleExtensions(OwnerModule, CoreModId);
                }
            }
        }
    }

    bool NameResolver::bindNamespacePath(ModuleId Importer, std::span<const core::Name> PathSegments, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span)
    {
        return bindModulePath(Importer, PathSegments, false, TargetModule, Source, Span);
    }

    bool NameResolver::bindModuleAlias(ModuleId Importer, core::Name Alias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span)
    {
        return bindModulePath(Importer, std::span(&Alias, 1U), true, TargetModule, Source, Span);
    }

    bool NameResolver::bindModulePath(ModuleId Importer, std::span<const core::Name> Path, bool IsAlias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span)
    {
        INK_RETURN_IF(Path.empty() || !validateProtocolName(Path.front(), SemDeclKind::Module, Source, Span), false);
        const auto Name = Path.front();
        const auto Spelling = core::NamePool::instance().text(Name);
        if (isHardReservedTopLevelName(Name) && (IsAlias || Spelling != BuiltinPackage))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaHardReservedTopLevelName>(Source, Span, Spelling);
            return false;
        }
        if (const auto* Mod = Session.getSourceModule(Importer); Mod != nullptr && Mod->rootScope().valid())
        {
            const auto& Symbols = scope(Mod->rootScope()).Symbols;
            if (const auto Found = Symbols.find(Name); Found != Symbols.end() && !Found->second.empty())
            {
                const auto& Entry = Found->second.front();
                const auto* Previous = Session.findLoadedDeclHeader(Entry.Def);
                INK_RETURN_IF(Entry.IsImported || Previous == nullptr, diagnoseConflict(Name, Source, Span, Entry.ImportSource, Entry.ImportSpan));
                return diagnoseConflict(Name, Source, Span, Previous->Origin.Source, Previous->Origin.Span);
            }
        }

        auto& Root = ModuleNamespaces[Importer];
        if (Root == nullptr)
        {
            Root = std::make_unique<NamespaceTreeNode>();
        }
        auto* Cursor = Root.get();
        for (const auto Segment : Path)
        {
            auto& Child = Cursor->Children[Segment];
            if (Child == nullptr)
            {
                Child = std::make_unique<NamespaceTreeNode>();
                Child->BoundSource = Source;
                Child->BoundSpan = Span;
            }
            else if ((IsAlias && !Child->Children.empty()) || (Child->IsAlias && Path.size() > 1U))
            {
                return diagnoseConflict(Name, Source, Span, Child->BoundSource, Child->BoundSpan);
            }
            Cursor = Child.get();
        }
        INK_RETURN_IF(Cursor->BoundModule && (*Cursor->BoundModule != TargetModule || Cursor->IsAlias != IsAlias), diagnoseConflict(Name, Source, Span, Cursor->BoundSource, Cursor->BoundSpan));
        Cursor->BoundModule = TargetModule;
        Cursor->IsAlias = IsAlias;
        Cursor->BoundSource = Source;
        Cursor->BoundSpan = Span;
        return true;
    }

    const std::deque<LexicalScopeNode>& NameResolver::scopes() const noexcept
    {
        return Scopes;
    }

    const NamespaceTreeNode* NameResolver::moduleNamespaceTree(ModuleId Module) const noexcept
    {
        const auto Found = ModuleNamespaces.find(Module);
        return Found != ModuleNamespaces.end() ? Found->second.get() : nullptr;
    }

    std::expected<UnqualifiedLookupResult, ModuleLoadError> NameResolver::lookupUnqualified(ScopeId UseScope, core::Name Name, HygieneId RefHygiene, std::uint32_t UseOrder)
    {
        UnqualifiedLookupResult Result;
        const std::string_view NameText = core::NamePool::instance().text(Name);

        if (NameText == "Self")
        {
            for (ScopeId Cursor = UseScope; Cursor.valid(); Cursor = Scopes[Cursor.Index].Parent)
            {
                const LexicalScopeNode& Node = Scopes[Cursor.Index];
                if (Node.ForbidsSelfUse)
                {
                    Result.Kind = LookupOutcomeKind::ForbiddenSelfInInterface;
                    return Result;
                }
                if (Node.BoundSelfType.valid())
                {
                    Result.Kind = LookupOutcomeKind::SelfType;
                    Result.SelfType = Node.BoundSelfType;
                    return Result;
                }
            }
        }

        bool CrossedLocalValueBarrier = false;
        hir::DefId HiddenInstance;
        ModuleId OwnerMod;
        for (ScopeId Cursor = UseScope; Cursor.valid(); Cursor = Scopes[Cursor.Index].Parent)
        {
            const LexicalScopeNode& Node = Scopes[Cursor.Index];
            OwnerMod = Node.OwnerModule;

            if (const auto Found = Node.Symbols.find(Name); Found != Node.Symbols.end())
            {
                std::vector<ScopeBindingEntry> Compatible;
                const std::uint32_t EffectiveOrder = Cursor == UseScope ? UseOrder : Node.CurrentOrder;
                for (const ScopeBindingEntry& Entry : Found->second)
                {
                    if (Node.Kind == ScopeKind::LexicalBlock && Entry.VisibleFromOrder > EffectiveOrder)
                    {
                        continue;
                    }
                    if (!Session.hygieneTable().isSubsetCompatible(Entry.Hygiene, RefHygiene))
                    {
                        continue;
                    }
                    if (Node.Kind == ScopeKind::NominalBody || Node.Kind == ScopeKind::ExtendBody || Node.Kind == ScopeKind::InterfaceBody)
                    {
                        const auto* Header = Session.findLoadedDeclHeader(Entry.Def);
                        if (Header && !Header->IsStatic && (Header->Kind == SemDeclKind::Field || Header->Kind == SemDeclKind::Method || Header->Kind == SemDeclKind::Constructor || Header->Kind == SemDeclKind::InitHookMethod || Header->Kind == SemDeclKind::DeinitMethod))
                        {
                            if (!HiddenInstance.valid())
                            {
                                HiddenInstance = Entry.Def;
                            }
                            continue;
                        }
                    }
                    Compatible.push_back(Entry);
                }

                if (!Compatible.empty())
                {
                    if (Node.Kind == ScopeKind::LexicalBlock)
                    {
                        // Pick the most specific / latest declaration in this block.
                        const ScopeBindingEntry* Best = &Compatible.front();
                        for (const ScopeBindingEntry& Cand : Compatible)
                        {
                            const std::size_t CandSpec = Session.hygieneTable().specificityScore(Cand.Hygiene);
                            const std::size_t BestSpec = Session.hygieneTable().specificityScore(Best->Hygiene);
                            if (CandSpec > BestSpec || (CandSpec == BestSpec && Cand.VisibleFromOrder >= Best->VisibleFromOrder))
                            {
                                Best = &Cand;
                            }
                        }
                        if (CrossedLocalValueBarrier && Best->IsValueBinding && !Best->IsComptimeConst)
                        {
                            Result.Kind = LookupOutcomeKind::BlockedOuterLocalCapture;
                            Result.BlockedOrHintDecl = Best->Def;
                            return Result;
                        }
                        Result.Kind = LookupOutcomeKind::Decls;
                        Result.Decls.push_back(Best->Def);
                        return Result;
                    }

                    if (Node.Kind == ScopeKind::ModuleRoot)
                    {
                        for (const ScopeBindingEntry& Entry : Compatible)
                        {
                            if (const auto* Header = Session.findLoadedDeclHeader(Entry.Def); Header && Header->isInitHook())
                            {
                                Result.Kind = LookupOutcomeKind::ForbiddenInitHookRef;
                                Result.BlockedOrHintDecl = Entry.Def;
                                return Result;
                            }
                            Result.Decls.push_back(Entry.Def);
                        }
                        if (const NamespaceTreeNode* Tree = moduleNamespaceTree(Node.OwnerModule))
                        {
                            if (const auto NsIt = Tree->Children.find(Name); NsIt != Tree->Children.end())
                            {
                                Result.Kind = LookupOutcomeKind::AmbiguousModuleAndSymbol;
                                Result.ModuleNode = NsIt->second.get();
                                return Result;
                            }
                        }
                        Result.Kind = LookupOutcomeKind::Decls;
                        return Result;
                    }

                    // Parameters, header init, template params, etc.
                    for (const ScopeBindingEntry& Entry : Compatible)
                    {
                        if (CrossedLocalValueBarrier && Entry.IsValueBinding && !Entry.IsComptimeConst && Node.Kind != ScopeKind::NominalBody)
                        {
                            Result.Kind = LookupOutcomeKind::BlockedOuterLocalCapture;
                            Result.BlockedOrHintDecl = Entry.Def;
                            return Result;
                        }
                        Result.Decls.push_back(Entry.Def);
                    }
                    Result.Kind = LookupOutcomeKind::Decls;
                    return Result;
                }
            }

            if (Node.Kind == ScopeKind::ModuleRoot)
            {
                if (const NamespaceTreeNode* Tree = moduleNamespaceTree(Node.OwnerModule))
                {
                    if (const auto NsIt = Tree->Children.find(Name); NsIt != Tree->Children.end())
                    {
                        Result.Kind = LookupOutcomeKind::ModuleNamespace;
                        Result.ModuleNode = NsIt->second.get();
                        return Result;
                    }
                }
            }

            if (Node.IsLocalValueBarrier)
            {
                CrossedLocalValueBarrier = true;
            }
        }

        // Implicit Prelude fallback: std.builtin and std.core 10-item whitelist.
        if (const std::optional<ModuleId> BuiltinModId = Session.findModuleByPath(BuiltinModulePath))
        {
            if (*BuiltinModId != OwnerMod)
            {
                if (ModuleInterface* BuiltinMod = Session.getModule(*BuiltinModId))
                {
                    INK_TRY_ASSIGN(auto BuiltinLookup, BuiltinMod->lookupExportedDecls(Name));
                    if (!BuiltinLookup.empty())
                    {
                        Result.Kind = LookupOutcomeKind::Decls;
                        Result.Decls = std::move(BuiltinLookup);
                        return Result;
                    }
                }
            }
        }

        const auto Mode = Session.options().Mode;
        if (Mode == BootstrapMode::Normal || Mode == BootstrapMode::BuildingStdConcurrency)
        {
            std::vector<hir::DefId> CoreMatches;
            for (const auto& Export : CorePreludeExports)
            {
                const auto Def = Session.wellKnownItems().tryGet(Export.Kind);
                if (!Def || Def->ModuleIndex == OwnerMod.Index)
                {
                    continue;
                }
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(*Def);
                if (Header != nullptr && Header->Name == Name && Header->Visibility == frontend::ast::VisibilityKind::Public)
                {
                    CoreMatches.push_back(*Def);
                }
            }
            if (!CoreMatches.empty())
            {
                Result.Kind = LookupOutcomeKind::Decls;
                Result.Decls = std::move(CoreMatches);
                return Result;
            }
        }

        if (HiddenInstance.valid())
        {
            Result.Kind = LookupOutcomeKind::HiddenInstanceMemberRequiresSelf;
            Result.BlockedOrHintDecl = HiddenInstance;
        }
        return Result;
    }

    std::expected<QualifiedModuleLookupResult, ModuleLoadError> NameResolver::lookupQualifiedInModule(ModuleId TargetModule, core::Name MemberName, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        QualifiedModuleLookupResult Result;
        ModuleInterface* Mod = Session.getModule(TargetModule);
        INK_RETURN_IF(Mod == nullptr, Result);
        INK_TRY_ASSIGN(auto Exported, Mod->lookupExportedDecls(MemberName));
        if (!Exported.empty())
        {
            Result.Kind = LookupOutcomeKind::Decls;
            Result.Decls = std::move(Exported);
            return Result;
        }

        // Same-module qualified lookup can access private declarations too, excluding imports and #[init] hooks.
        if (Access.FromModule == TargetModule)
        {
            INK_TRY_ASSIGN(auto RootLookup, Mod->lookupInModuleRootScope(MemberName));
            const auto IsInitHook = [&](hir::DefId Def)
            {
                const auto* Header = Session.findLoadedDeclHeader(Def);
                return Header && Header->isInitHook();
            };
            std::erase_if(RootLookup.Decls, IsInitHook);
            if (!RootLookup.Decls.empty())
            {
                Result.Kind = LookupOutcomeKind::Decls;
                Result.Decls = std::move(RootLookup.Decls);
                return Result;
            }
        }

        INK_TRY_ASSIGN(const auto Hidden, Mod->probeHiddenDeclPresence(MemberName));
        if (hasHiddenDeclFlag(Hidden, HiddenDeclPresence::HasInitHook))
        {
            Result.WasInitHook = true;
            Result.Kind = LookupOutcomeKind::ForbiddenInitHookRef;
            return Result;
        }
        if (hasHiddenDeclFlag(Hidden, HiddenDeclPresence::HasPrivateDecl))
        {
            Result.WasPrivate = true;
        }
        Session.queryEngine().recordNegativeNameProbe(TargetModule, MemberName, UseSource, UseSpan);
        return Result;
    }

    std::expected<QualifiedPathResult, ModuleLoadError> NameResolver::resolveQualifiedPath(ScopeId UseScope, std::span<const core::Name> Segments, HygieneId RefHygiene, std::uint32_t UseOrder, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        QualifiedPathResult Result;
        INK_RETURN_IF(Segments.size() < 2U, Result);

        INK_TRY_ASSIGN(const auto RootLookup, lookupUnqualified(UseScope, Segments[0], RefHygiene, UseOrder));

        const ModuleId FromModule = scope(UseScope).OwnerModule;
        const auto LookupInModuleAt = [&](ModuleId TargetMod, std::size_t MemberIdx) -> std::expected<QualifiedPathResult, ModuleLoadError>
        {
            VisibilityAccessContext Access;
            Access.FromModule = FromModule;
            INK_TRY_ASSIGN(auto Qual, lookupQualifiedInModule(TargetMod, Segments[MemberIdx], Access, UseSource, UseSpan));
            Result.RootWasModuleNamespace = true;
            Result.TargetModule = TargetMod;
            Result.Kind = Qual.Kind;
            Result.Decls = std::move(Qual.Decls);
            Result.WasPrivate = Qual.WasPrivate;
            Result.WasInitHook = Qual.WasInitHook;
            Result.ConsumedSegments = Result.Kind == LookupOutcomeKind::Decls ? MemberIdx + 1U : 0U;
            Result.FailedSegmentIndex = MemberIdx;
            return Result;
        };

        if (RootLookup.Kind == LookupOutcomeKind::ModuleNamespace && RootLookup.ModuleNode != nullptr)
        {
            Result.RootWasModuleNamespace = true;
            const NamespaceTreeNode* Cursor = RootLookup.ModuleNode;
            for (std::size_t Idx = 1U; Idx + 1U < Segments.size(); ++Idx)
            {
                const auto Child = Cursor->Children.find(Segments[Idx]);
                if (Child == Cursor->Children.end())
                {
                    if (Cursor->BoundModule.has_value())
                    {
                        return LookupInModuleAt(*Cursor->BoundModule, Idx);
                    }
                    Result.WasUnimportedModule = true;
                    Result.FailedSegmentIndex = Idx - 1U;
                    return Result;
                }
                if (Cursor->BoundModule.has_value())
                {
                    VisibilityAccessContext Access;
                    Access.FromModule = FromModule;
                    INK_TRY_ASSIGN(const auto DeclCheck, lookupQualifiedInModule(*Cursor->BoundModule, Segments[Idx], Access, UseSource, UseSpan));
                    if (DeclCheck.Kind == LookupOutcomeKind::Decls && !DeclCheck.Decls.empty())
                    {
                        Result.TargetModule = *Cursor->BoundModule;
                        Result.Kind = LookupOutcomeKind::AmbiguousModuleAndSymbol;
                        Result.FailedSegmentIndex = Idx;
                        return Result;
                    }
                }
                Cursor = Child->second.get();
            }
            if (Cursor->BoundModule.has_value())
            {
                INK_TRY_ASSIGN(auto LeafRes, LookupInModuleAt(*Cursor->BoundModule, Segments.size() - 1U));
                if (LeafRes.Kind == LookupOutcomeKind::Decls && !LeafRes.Decls.empty() && Cursor->Children.contains(Segments.back()))
                {
                    LeafRes.Kind = LookupOutcomeKind::AmbiguousModuleAndSymbol;
                    LeafRes.Decls.clear();
                }
                return LeafRes;
            }
            if (const auto Child = Cursor->Children.find(Segments.back()); Child != Cursor->Children.end() && !Child->second->BoundModule.has_value())
            {
                Result.WasUnimportedModule = true;
                Result.FailedSegmentIndex = Segments.size() - 1U;
                return Result;
            }
            Result.WasUnimportedModule = true;
            Result.FailedSegmentIndex = Segments.size() - 2U;
            return Result;
        }

        Result.FailedSegmentIndex = 0U;
        return Result;
    }
} // namespace ink::sema
