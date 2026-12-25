#include "builtin_names.h"
#include "ink/sema/resolve/name_resolver.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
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
        if (Kind == ScopeKind::FuncParams)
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
            if (Node.Kind == ScopeKind::TemplateParams && Node.Symbols.contains(Name))
            {
                return true;
            }
        }
        return false;
    }

    bool NameResolver::isInsideSelfRestrictedScope(ScopeId FromScope) const noexcept
    {
        for (ScopeId Cursor = FromScope; Cursor.valid(); Cursor = Scopes[Cursor.Index].Parent)
        {
            if (Scopes[Cursor.Index].ForbidsSelfRedecl)
            {
                return true;
            }
        }
        return false;
    }

    bool NameResolver::declareSymbol(ScopeId Scope, core::Name Name, ScopeBindingEntry Entry, core::SourceId Source, core::SourceRange Span)
    {
        LexicalScopeNode& Node = scope(Scope);
        const std::string NameStr(core::NamePool::instance().text(Name));

        if (NameStr == "Self" && isInsideSelfRestrictedScope(Scope))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidSelfTypeUse>(Source, Span, {}, "type or extension scope"));
            return false;
        }

        if (isOuterTemplateParamName(Scope, Name))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTemplateParamShadowed>(Source, Span, {}, NameStr));
            return false;
        }

        if (Node.Kind == ScopeKind::ModuleRoot && isHardReservedTopLevelName(Name))
        {
            const bool AllowBuiltinSelf = Session.options().Mode == BootstrapMode::BuildingBuiltin;
            const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath);
            const bool ImportedFromBuiltin = Entry.IsImported && BuiltinMod.has_value() && Entry.Def.ModuleIndex == BuiltinMod->Index;
            if (!AllowBuiltinSelf && !ImportedFromBuiltin)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaHardReservedTopLevelName>(Source, Span, {}, NameStr));
                return false;
            }
        }

        auto& Bucket = Node.Symbols[Name];
        const SemDeclHeader* NewHeader = Session.findLoadedDeclHeader(Entry.Def);
        const bool NewIsFuncLike = NewHeader != nullptr && (NewHeader->Kind == SemDeclKind::Function || NewHeader->Kind == SemDeclKind::Method || NewHeader->Kind == SemDeclKind::Constructor);

        if (Node.Kind == ScopeKind::LexicalBlock)
        {
            // Local value bindings may shadow previous local value bindings; local non-value decls conflict in the same block.
            for (const ScopeBindingEntry& Existing : Bucket)
            {
                if (!Session.hygieneTable().sameExpansionContext(Existing.Hygiene, Entry.Hygiene))
                {
                    continue;
                }
                if (Entry.IsValueBinding && Existing.IsValueBinding)
                {
                    // Same-VarDecl multi-binding duplicate check: equal VisibleFromOrder means same statement.
                    if (Existing.VisibleFromOrder == Entry.VisibleFromOrder)
                    {
                        const SemDeclHeader* PrevHeader = Session.findLoadedDeclHeader(Existing.Def);
                        std::vector<core::DiagnosticRelatedInformation> Notes;
                        if (PrevHeader != nullptr)
                        {
                            Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, PrevHeader->Origin.Source, PrevHeader->Origin.Span, {}});
                        }
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Source, Span, Notes, NameStr));
                        return false;
                    }
                    continue;
                }
                const SemDeclHeader* PrevHeader = Session.findLoadedDeclHeader(Existing.Def);
                std::vector<core::DiagnosticRelatedInformation> Notes;
                if (PrevHeader != nullptr)
                {
                    Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, PrevHeader->Origin.Source, PrevHeader->Origin.Span, {}});
                }
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Source, Span, Notes, NameStr));
                return false;
            }
            Bucket.push_back(Entry);
            return true;
        }

        for (const ScopeBindingEntry& Existing : Bucket)
        {
            if (Existing.Def == Entry.Def)
            {
                return true;
            }
            if (!Session.hygieneTable().sameExpansionContext(Existing.Hygiene, Entry.Hygiene))
            {
                continue;
            }
            const SemDeclHeader* PrevHeader = Session.findLoadedDeclHeader(Existing.Def);
            const bool PrevIsFuncLike = PrevHeader != nullptr && (PrevHeader->Kind == SemDeclKind::Function || PrevHeader->Kind == SemDeclKind::Method || PrevHeader->Kind == SemDeclKind::Constructor);
            if (NewIsFuncLike && PrevIsFuncLike)
            {
                continue;
            }
            std::vector<core::DiagnosticRelatedInformation> Notes;
            if (PrevHeader != nullptr)
            {
                Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, PrevHeader->Origin.Source, PrevHeader->Origin.Span, {}});
            }
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Source, Span, Notes, NameStr));
            return false;
        }

        Bucket.push_back(Entry);
        return true;
    }

    void NameResolver::registerPendingExpansion(ScopeId Scope, PendingExpansionMask Mask)
    {
        scope(Scope).PendingExpansions.push_back(std::move(Mask));
    }

    void NameResolver::bindNamespacePath(ModuleId Importer, std::span<const core::Name> PathSegments, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span)
    {
        auto& Root = ModuleNamespaces[Importer];
        if (Root == nullptr)
        {
            Root = std::make_unique<NamespaceTreeNode>();
        }
        NamespaceTreeNode* Cursor = Root.get();
        for (std::size_t Index = 0; Index < PathSegments.size(); ++Index)
        {
            auto& Child = Cursor->Children[PathSegments[Index]];
            if (Child == nullptr)
            {
                Child = std::make_unique<NamespaceTreeNode>();
            }
            Cursor = Child.get();
        }
        Cursor->BoundModule = TargetModule;
        Cursor->BoundSource = Source;
        Cursor->BoundSpan = Span;
    }

    void NameResolver::bindModuleAlias(ModuleId Importer, core::Name Alias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span)
    {
        auto& Root = ModuleNamespaces[Importer];
        if (Root == nullptr)
        {
            Root = std::make_unique<NamespaceTreeNode>();
        }
        auto& Child = Root->Children[Alias];
        if (Child == nullptr)
        {
            Child = std::make_unique<NamespaceTreeNode>();
        }
        else if (!Child->Children.empty() || (Child->BoundModule.has_value() && *Child->BoundModule != TargetModule))
        {
            const std::string AliasText(core::NamePool::instance().text(Alias));
            const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, Child->BoundSource, Child->BoundSpan, {}}};
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Source, Span, Notes, AliasText));
            return;
        }
        Child->BoundModule = TargetModule;
        Child->IsAlias = true;
        Child->BoundSource = Source;
        Child->BoundSpan = Span;
    }

    void NameResolver::replaceImportBindings(ModuleId Importer, std::unordered_map<core::Name, std::vector<ScopeBindingEntry>> MergedRootSymbols, std::unique_ptr<NamespaceTreeNode> NewRoot)
    {
        if (SourceModuleProvider* Mod = Session.getSourceModule(Importer); Mod != nullptr && Mod->rootScope().valid())
        {
            scope(Mod->rootScope()).Symbols = std::move(MergedRootSymbols);
        }
        ModuleNamespaces[Importer] = std::move(NewRoot);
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
                            if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Entry.Def))
                            {
                                if (Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsInitHook)
                                {
                                    Result.Kind = LookupOutcomeKind::ForbiddenInitHookRef;
                                    Result.BlockedOrHintDecl = Entry.Def;
                                    return Result;
                                }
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
                        if (CrossedLocalValueBarrier && Entry.IsValueBinding && !Entry.IsComptimeConst)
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

        // Implicit Prelude fallback: std.builtin (and std.core whitelist when configured).
        if (const std::optional<ModuleId> BuiltinModId = Session.findModuleByPath(BuiltinModulePath))
        {
            if (*BuiltinModId != OwnerMod)
            {
                if (ModuleInterface* BuiltinMod = Session.getModule(*BuiltinModId))
                {
                    auto BuiltinLookup = BuiltinMod->lookupExportedDecls(Name);
                    if (!BuiltinLookup.has_value())
                    {
                        Session.recordModuleLoadFailure(BuiltinLookup.error());
                        return std::unexpected(BuiltinLookup.error());
                    }
                    if (!BuiltinLookup->empty())
                    {
                        Result.Kind = LookupOutcomeKind::Decls;
                        Result.Decls = std::move(*BuiltinLookup);
                        return Result;
                    }
                }
            }
        }

        return Result;
    }

    std::expected<QualifiedModuleLookupResult, ModuleLoadError> NameResolver::lookupQualifiedInModule(ModuleId TargetModule, core::Name MemberName, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        QualifiedModuleLookupResult Result;
        ModuleInterface* Mod = Session.getModule(TargetModule);
        if (Mod == nullptr)
        {
            return Result;
        }
        auto Exported = Mod->lookupExportedDecls(MemberName);
        if (!Exported.has_value())
        {
            Session.recordModuleLoadFailure(Exported.error());
            return std::unexpected(Exported.error());
        }
        if (!Exported->empty())
        {
            Result.Kind = LookupOutcomeKind::Decls;
            Result.Decls = std::move(*Exported);
            return Result;
        }

        // Same-module qualified lookup can access private declarations too.
        if (Access.FromModule == TargetModule)
        {
            auto RootLookup = Mod->lookupInModuleRootScope(MemberName);
            if (!RootLookup.has_value())
            {
                Session.recordModuleLoadFailure(RootLookup.error());
                return std::unexpected(RootLookup.error());
            }
            if (!RootLookup->Decls.empty())
            {
                Result.Kind = LookupOutcomeKind::Decls;
                Result.Decls = std::move(RootLookup->Decls);
                return Result;
            }
        }

        auto Hidden = Mod->probeHiddenDeclPresence(MemberName);
        if (!Hidden.has_value())
        {
            Session.recordModuleLoadFailure(Hidden.error());
            return std::unexpected(Hidden.error());
        }
        if (hasHiddenDeclFlag(*Hidden, HiddenDeclPresence::HasInitHook))
        {
            Result.WasInitHook = true;
            Result.Kind = LookupOutcomeKind::ForbiddenInitHookRef;
            return Result;
        }
        if (hasHiddenDeclFlag(*Hidden, HiddenDeclPresence::HasPrivateDecl))
        {
            Result.WasPrivate = true;
        }
        Session.queryEngine().recordNegativeNameProbe(TargetModule, MemberName, UseSource, UseSpan);
        return Result;
    }

    std::expected<QualifiedPathResult, ModuleLoadError> NameResolver::resolveQualifiedPath(ScopeId UseScope, std::span<const core::Name> Segments, HygieneId RefHygiene, std::uint32_t UseOrder, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        QualifiedPathResult Result;
        if (Segments.size() < 2U)
        {
            return Result;
        }

        const auto RootLookup = lookupUnqualified(UseScope, Segments[0], RefHygiene, UseOrder);
        if (!RootLookup.has_value())
        {
            return std::unexpected(RootLookup.error());
        }

        const ModuleId FromModule = scope(UseScope).OwnerModule;
        const auto LookupLeafInModule = [&](ModuleId TargetMod) -> std::expected<QualifiedPathResult, ModuleLoadError>
        {
            VisibilityAccessContext Access;
            Access.FromModule = FromModule;
            const auto Qual = lookupQualifiedInModule(TargetMod, Segments.back(), Access, UseSource, UseSpan);
            if (!Qual.has_value())
            {
                return std::unexpected(Qual.error());
            }
            Result.RootWasModuleNamespace = true;
            Result.TargetModule = TargetMod;
            Result.Kind = Qual->Kind;
            Result.Decls = std::move(Qual->Decls);
            Result.WasPrivate = Qual->WasPrivate;
            Result.WasInitHook = Qual->WasInitHook;
            Result.FailedSegmentIndex = Segments.size() - 1U;
            return Result;
        };

        if (RootLookup->Kind == LookupOutcomeKind::ModuleNamespace && RootLookup->ModuleNode != nullptr)
        {
            Result.RootWasModuleNamespace = true;
            const NamespaceTreeNode* Cursor = RootLookup->ModuleNode;
            for (std::size_t Idx = 1U; Idx + 1U < Segments.size(); ++Idx)
            {
                const auto Child = Cursor->Children.find(Segments[Idx]);
                if (Child == Cursor->Children.end())
                {
                    Result.FailedSegmentIndex = Idx;
                    return Result;
                }
                Cursor = Child->second.get();
            }
            if (Cursor->BoundModule.has_value())
            {
                return LookupLeafInModule(*Cursor->BoundModule);
            }
            Result.FailedSegmentIndex = Segments.size() - 1U;
            return Result;
        }

        // Implicit std.builtin prelude namespace when not shadowed by a lexical binding.
        const auto& Names = core::NamePool::instance();
        if (RootLookup->Kind == LookupOutcomeKind::NotFound && Names.text(Segments[0]) == BuiltinPackage)
        {
            if (Segments.size() >= 3U && Names.text(Segments[1]) == BuiltinModule)
            {
                if (const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath))
                {
                    Result.RootWasModuleNamespace = true;
                    Result.TargetModule = *BuiltinMod;
                    if (Segments.size() == 3U)
                    {
                        return LookupLeafInModule(*BuiltinMod);
                    }
                    Result.FailedSegmentIndex = 3U;
                    return Result;
                }
                Result.FailedSegmentIndex = 1U;
                return Result;
            }
            Result.FailedSegmentIndex = Segments.size() > 1U ? 1U : 0U;
            return Result;
        }

        Result.FailedSegmentIndex = 0U;
        return Result;
    }
} // namespace ink::sema
