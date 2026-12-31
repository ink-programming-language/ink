#include "ink/sema/resolve/name_resolver.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/visibility_checker.h"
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
        else if (Kind == ScopeKind::TemplateParams)
        {
            if (OwnerDecl.valid())
            {
                if (const auto* OwnerHdr = Session.findLoadedDeclHeader(OwnerDecl))
                {
                    if (OwnerHdr->Kind == SemDeclKind::Struct || OwnerHdr->Kind == SemDeclKind::Class || OwnerHdr->Kind == SemDeclKind::Union || OwnerHdr->Kind == SemDeclKind::Enum || OwnerHdr->Kind == SemDeclKind::Interface || OwnerHdr->Kind == SemDeclKind::Extend)
                    {
                        Node.ForbidsSelfRedecl = true;
                    }
                }
            }
        }
        else if (Kind == ScopeKind::BaseClause)
        {
            Node.IsLocalValueBarrier = true;
            Node.AllowOuterComptimeConstOnly = true;
            Node.AllowOuterComptimeVarRead = true;
            Node.ForbidsSelfRedecl = true;
            if (OwnerDecl.valid())
            {
                if (const auto* OwnerHdr = Session.findLoadedDeclHeader(OwnerDecl); OwnerHdr && OwnerHdr->Kind == SemDeclKind::Interface)
                {
                    Node.ForbidsSelfUse = true;
                }
            }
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
            INK_RETURN_IF(Node.Kind == ScopeKind::TemplateParams && (Node.Symbols.contains(Name) || Node.BoundTemplateArgs.contains(Name)), true);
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
            const auto* OwnerModPtr = Session.getModule(Node.OwnerModule);
            const bool AllowBuiltinSelf = BuiltinMod == Node.OwnerModule && !Entry.IsImported && (Session.options().Mode == BootstrapMode::BuildingBuiltin || (OwnerModPtr != nullptr && OwnerModPtr->packageName() == BuiltinModulePath));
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

    void NameResolver::removeDeclFromScope(ScopeId Scope, hir::DefId Def)
    {
        INK_RETURN_IF(!Scope.valid() || !Def.valid());
        auto& Symbols = scope(Scope).Symbols;
        for (auto It = Symbols.begin(); It != Symbols.end();)
        {
            std::erase_if(It->second, [&](const ScopeBindingEntry& Entry)
                          {
                              return Entry.Def == Def;
                          });
            if (It->second.empty())
            {
                It = Symbols.erase(It);
            }
            else
            {
                ++It;
            }
        }
    }

    void NameResolver::registerPendingExpansion(ScopeId Scope, PendingExpansionMask Mask)
    {
        scope(Scope).PendingExpansions.push_back(std::move(Mask));
    }

    void NameResolver::removePendingExpansion(ScopeId Scope, std::uint32_t ProducerIndex)
    {
        INK_RETURN_IF(!Scope.valid());
        std::erase_if(scope(Scope).PendingExpansions, [&](const PendingExpansionMask& Mask)
                      {
                          return Mask.ProducerIndex.has_value() && *Mask.ProducerIndex == ProducerIndex;
                      });
    }

    void NameResolver::clearPendingExpansions(ScopeId Scope)
    {
        INK_RETURN_IF(!Scope.valid());
        scope(Scope).PendingExpansions.clear();
    }

    void NameResolver::setPendingImportLinks(ModuleId Importer, std::vector<ModulePendingImportLink> Links)
    {
        if (Links.empty())
        {
            PendingImportLinksByModule.erase(Importer.Index);
        }
        else
        {
            PendingImportLinksByModule[Importer.Index] = std::move(Links);
        }
    }

    void NameResolver::resetImportBindings(ModuleId Importer)
    {
        if (const SourceModuleProvider* SrcMod = Session.getSourceModule(Importer); SrcMod != nullptr && SrcMod->rootScope().valid())
        {
            auto& Symbols = scope(SrcMod->rootScope()).Symbols;
            for (auto It = Symbols.begin(); It != Symbols.end();)
            {
                std::erase_if(It->second, [](const ScopeBindingEntry& Entry)
                              {
                                  return Entry.IsImported && Entry.ImportSource.valid();
                              });
                if (It->second.empty())
                {
                    It = Symbols.erase(It);
                }
                else
                {
                    ++It;
                }
            }
        }
        ModuleNamespaces.erase(Importer);
        Session.extendRegistry().replaceActivatedSources(Importer, {});
        bindPreludeNamespace(Importer);
    }

    void NameResolver::collectMatchingPendingProducers(const LexicalScopeNode& Node, core::Name Name, HygieneId RefHygiene, std::uint32_t EffectiveOrder, std::vector<std::uint32_t>& OutProducers, bool& OutWaitForInstantiation, std::optional<std::uint32_t> MinOrderExclusive) const
    {
        INK_RETURN_IF(SuspendAllPendingMasks);
        const auto CollectFromScope = [&](const LexicalScopeNode& TargetNode, core::Name QueryName, bool CheckOrder)
        {
            for (const PendingExpansionMask& Mask : TargetNode.PendingExpansions)
            {
                if (Mask.ProducerIndex.has_value() && SuspendedPendingProducers.contains(*Mask.ProducerIndex))
                {
                    continue;
                }
                if (CheckOrder && TargetNode.Kind == ScopeKind::LexicalBlock)
                {
                    if (Mask.VisibleFromOrder > EffectiveOrder)
                    {
                        continue;
                    }
                    if (MinOrderExclusive.has_value() && Mask.VisibleFromOrder <= *MinOrderExclusive)
                    {
                        continue;
                    }
                }
                if (Mask.KnownHygiene.has_value() && RefHygiene.valid() && !Session.hygieneTable().isSubsetCompatible(*Mask.KnownHygiene, RefHygiene))
                {
                    continue;
                }
                if (!Mask.HasWildcardSpliceOrDynamic && !Mask.KnownStaticNames.contains(QueryName))
                {
                    continue;
                }
                if (Mask.WaitForInstantiation)
                {
                    OutWaitForInstantiation = true;
                }
                else if (Mask.ProducerIndex.has_value() && !std::ranges::contains(OutProducers, *Mask.ProducerIndex))
                {
                    OutProducers.push_back(*Mask.ProducerIndex);
                }
            }
        };

        CollectFromScope(Node, Name, true);

        if (Node.Kind == ScopeKind::ModuleRoot)
        {
            if (const auto LinkIt = PendingImportLinksByModule.find(Node.OwnerModule.Index); LinkIt != PendingImportLinksByModule.end())
            {
                for (const ModulePendingImportLink& Link : LinkIt->second)
                {
                    if (!Link.IsWildcard && Link.LocalName != Name)
                    {
                        continue;
                    }
                    const core::Name TargetQueryName = Link.IsWildcard ? Name : Link.ImportedName;
                    if (const SourceModuleProvider* TargetSrc = Session.getSourceModule(Link.TargetModule); TargetSrc != nullptr && TargetSrc->rootScope().valid())
                    {
                        CollectFromScope(scope(TargetSrc->rootScope()), TargetQueryName, false);
                    }
                }
            }
        }
        std::ranges::sort(OutProducers);
    }

    void NameResolver::bindPreludeNamespace(ModuleId OwnerModule)
    {
        if (const auto Builtin = Session.findModuleByPath(BuiltinModulePath))
        {
            bindNamespacePath(OwnerModule, builtinModuleSegments(), *Builtin, {}, {});
        }
        const auto Mode = Session.options().Mode;
        const auto Builtin = Session.findModuleByPath(BuiltinModulePath);
        const bool IsBuiltinOwner = Builtin.has_value() && *Builtin == OwnerModule;
        const bool IsCoreOwner = std::ranges::contains(Session.coreModules(), OwnerModule);
        if (Mode != BootstrapMode::NoCore && Mode != BootstrapMode::BuildingBuiltin && !IsBuiltinOwner && !Session.coreModules().empty())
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
                    if (Mode != BootstrapMode::BuildingCore && !IsCoreOwner && CoreModId != OwnerModule)
                    {
                        Session.extendRegistry().activateModuleExtensions(OwnerModule, CoreModId);
                    }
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

    void NameResolver::recordSelectedOverload(hir::DefId Selected, const hir::MonomorphKey* Instance)
    {
        if (SpeculativeObservers.empty())
        {
            return;
        }
        auto& Reads = *SpeculativeObservers.back();
        for (auto It = Reads.rbegin(); It != Reads.rend(); ++It)
        {
            if (!It->Selected.valid() && std::ranges::contains(It->Decls, Selected))
            {
                It->Selected = Selected;
                It->Instance = Instance;
                break;
            }
        }
    }

    std::expected<UnqualifiedLookupResult, ModuleLoadError> NameResolver::lookupUnqualified(ScopeId UseScope, core::Name Name, HygieneId RefHygiene, std::uint32_t UseOrder)
    {
        const auto FinishLookup = [&](UnqualifiedLookupResult Result) -> std::expected<UnqualifiedLookupResult, ModuleLoadError>
        {
            if (!SpeculativeObservers.empty())
            {
                SpeculativeObservers.back()->push_back(SpeculativeLookupObservation{UseScope, Name, RefHygiene, UseOrder, std::nullopt, Result.Kind, Result.Decls});
            }
            if (Session.queryEngine().currentQuery().has_value() && (Result.Kind == LookupOutcomeKind::NotFound || Result.Kind == LookupOutcomeKind::Decls))
            {
                const ModuleId ScopeMod = UseScope.valid() ? Scopes[UseScope.Index].OwnerModule : ModuleId{};
                const ModuleInterface* Mod = ScopeMod.valid() ? Session.getModule(ScopeMod) : nullptr;
                bool AllSealable = Mod != nullptr;
                std::vector<std::uint64_t> EntryHashes;
                EntryHashes.reserve(Result.Decls.size());
                for (const hir::DefId Def : Result.Decls)
                {
                    const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Def);
                    if (Hdr == nullptr || Hdr->Kind == SemDeclKind::LocalVar || Hdr->Kind == SemDeclKind::Param)
                    {
                        AllSealable = false;
                        break;
                    }
                    std::uint64_t Hash = 14695981039346656037ULL;
                    const auto MixByte = [&Hash](std::uint8_t Byte) noexcept
                    {
                        Hash ^= static_cast<std::uint64_t>(Byte);
                        Hash *= 1099511628211ULL;
                    };
                    const auto MixU64 = [&MixByte](std::uint64_t Val) noexcept
                    {
                        for (unsigned Shift = 0U; Shift < 64U; Shift += 8U)
                        {
                            MixByte(static_cast<std::uint8_t>((Val >> Shift) & 0xFFULL));
                        }
                    };
                    if (const ModuleInterface* OwnerM = Session.getModule(ModuleId{Def.ModuleIndex}))
                    {
                        for (const unsigned char Ch : OwnerM->canonicalPath())
                        {
                            MixByte(Ch);
                        }
                    }
                    MixByte(static_cast<std::uint8_t>(Hdr->Kind));
                    for (const unsigned char Ch : core::NamePool::instance().text(Hdr->Name))
                    {
                        MixByte(Ch);
                    }
                    MixU64(Hdr->ExpandedOrder);
                    MixU64(Hdr->StableDeclOrdinal);
                    if (!Hdr->ImportedStableDeclKey.empty())
                    {
                        for (const std::uint8_t Byte : Hdr->ImportedStableDeclKey)
                        {
                            MixByte(Byte);
                        }
                    }
                    else if (Hdr->AstDecl != nullptr)
                    {
                        if (const auto Buffer = Session.context().sourceManager().findSource(Hdr->Origin.Source))
                        {
                            const auto Text = core::sourceTextInRange(Buffer->text(), Hdr->AstDecl->getSourceRange());
                            for (const unsigned char Ch : Text)
                            {
                                MixByte(Ch);
                            }
                        }
                    }
                    EntryHashes.push_back(Hash);
                }
                if (AllSealable && (!Result.Decls.empty() || Result.Kind == LookupOutcomeKind::NotFound))
                {
                    std::ranges::sort(EntryHashes);
                    std::uint64_t Combined = 0ULL;
                    if (!EntryHashes.empty())
                    {
                        Combined = 14695981039346656037ULL;
                        for (const std::uint64_t H : EntryHashes)
                        {
                            for (unsigned Shift = 0U; Shift < 64U; Shift += 8U)
                            {
                                Combined ^= static_cast<std::uint64_t>((H >> Shift) & 0xFFULL);
                                Combined *= 1099511628211ULL;
                            }
                        }
                        if (Combined == 0ULL)
                        {
                            Combined = 1ULL;
                        }
                    }
                    LookupProbe Probe;
                    Probe.TargetModule = std::string(Mod->canonicalPath());
                    Probe.ProbedName = Name;
                    Probe.Kind = LookupProbeKind::Name;
                    Probe.Found = Result.Kind == LookupOutcomeKind::Decls;
                    Probe.ResultHash = Combined;
                    Session.queryEngine().recordLookupProbe(std::move(Probe));
                }
            }
            return Result;
        };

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
                    return FinishLookup(std::move(Result));
                }
                if (Node.BoundSelfType.valid())
                {
                    Result.Kind = LookupOutcomeKind::SelfType;
                    Result.SelfType = Node.BoundSelfType;
                    return FinishLookup(std::move(Result));
                }
            }
        }

        bool CrossedLocalValueBarrier = false;
        bool AllowComptimeVarReadAcrossBarrier = true;
        hir::DefId BlockedComptimeVarHint;
        hir::DefId HiddenInstance;
        ModuleId OwnerMod;
        for (ScopeId Cursor = UseScope; Cursor.valid(); Cursor = Scopes[Cursor.Index].Parent)
        {
            const LexicalScopeNode& Node = Scopes[Cursor.Index];
            OwnerMod = Node.OwnerModule;
            const std::uint32_t EffectiveOrder = Cursor == UseScope ? UseOrder : Node.CurrentOrder;
            const bool IsOrderIndependentContainer = Node.Kind == ScopeKind::ModuleRoot || Node.Kind == ScopeKind::NominalBody || Node.Kind == ScopeKind::InterfaceBody || Node.Kind == ScopeKind::ExtendBody || Node.Kind == ScopeKind::InstanceAuxiliary;

            // Check pending expansions in order-independent containers before returning or moving outward,
            // because a pending expansion in this scope may introduce a new binding or better overload.
            if (IsOrderIndependentContainer)
            {
                std::vector<std::uint32_t> PendingProducers;
                bool WaitInst = false;
                collectMatchingPendingProducers(Node, Name, RefHygiene, EffectiveOrder, PendingProducers, WaitInst);
                if (!PendingProducers.empty() || WaitInst)
                {
                    Result.Kind = LookupOutcomeKind::DependsOnPendingExpansion;
                    Result.PendingProducers = std::move(PendingProducers);
                    Result.WaitForInstantiation = WaitInst;
                    return FinishLookup(std::move(Result));
                }
            }

            if (const auto Found = Node.Symbols.find(Name); Found != Node.Symbols.end())
            {
                std::vector<ScopeBindingEntry> Compatible;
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
                        std::vector<std::uint32_t> PendingProducers;
                        bool WaitInst = false;
                        collectMatchingPendingProducers(Node, Name, RefHygiene, EffectiveOrder, PendingProducers, WaitInst, Best->VisibleFromOrder);
                        if (!PendingProducers.empty() || WaitInst)
                        {
                            Result.Kind = LookupOutcomeKind::DependsOnPendingExpansion;
                            Result.PendingProducers = std::move(PendingProducers);
                            Result.WaitForInstantiation = WaitInst;
                            return FinishLookup(std::move(Result));
                        }
                        if (CrossedLocalValueBarrier && Best->IsValueBinding && !Best->IsComptimeConst)
                        {
                            if (Best->IsComptimeVar)
                            {
                                if (!AllowComptimeVarReadAcrossBarrier)
                                {
                                    if (!BlockedComptimeVarHint.valid())
                                    {
                                        BlockedComptimeVarHint = Best->Def;
                                    }
                                    // Local functions skip blocked outer comptime vars and keep searching outer scopes/module/prelude.
                                    goto ContinueOuterScope;
                                }
                            }
                            else
                            {
                                Result.Kind = LookupOutcomeKind::BlockedOuterLocalCapture;
                                Result.BlockedOrHintDecl = Best->Def;
                                return FinishLookup(std::move(Result));
                            }
                        }
                        Result.Kind = LookupOutcomeKind::Decls;
                        Result.Decls.push_back(Best->Def);
                        Result.Local = Best->Local;
                        return FinishLookup(std::move(Result));
                    }

                    if (Node.Kind == ScopeKind::ModuleRoot)
                    {
                        for (const ScopeBindingEntry& Entry : Compatible)
                        {
                            if (const auto* Header = Session.findLoadedDeclHeader(Entry.Def); Header && Header->isInitHook())
                            {
                                Result.Kind = LookupOutcomeKind::ForbiddenInitHookRef;
                                Result.BlockedOrHintDecl = Entry.Def;
                                return FinishLookup(std::move(Result));
                            }
                            Result.Decls.push_back(Entry.Def);
                        }
                        if (const NamespaceTreeNode* Tree = moduleNamespaceTree(Node.OwnerModule))
                        {
                            if (const auto NsIt = Tree->Children.find(Name); NsIt != Tree->Children.end())
                            {
                                Result.Kind = LookupOutcomeKind::AmbiguousModuleAndSymbol;
                                Result.ModuleNode = NsIt->second.get();
                                return FinishLookup(std::move(Result));
                            }
                        }
                        Result.Kind = LookupOutcomeKind::Decls;
                        return FinishLookup(std::move(Result));
                    }

                    // Parameters, header init, template params, etc.
                    bool SkippedBlockedComptimeVar = false;
                    for (const ScopeBindingEntry& Entry : Compatible)
                    {
                        if (CrossedLocalValueBarrier && Entry.IsValueBinding && !Entry.IsComptimeConst && Node.Kind != ScopeKind::NominalBody)
                        {
                            if (Entry.IsComptimeVar)
                            {
                                if (!AllowComptimeVarReadAcrossBarrier)
                                {
                                    if (!BlockedComptimeVarHint.valid())
                                    {
                                        BlockedComptimeVarHint = Entry.Def;
                                    }
                                    SkippedBlockedComptimeVar = true;
                                    continue;
                                }
                            }
                            else
                            {
                                Result.Kind = LookupOutcomeKind::BlockedOuterLocalCapture;
                                Result.BlockedOrHintDecl = Entry.Def;
                                return FinishLookup(std::move(Result));
                            }
                        }
                        Result.Decls.push_back(Entry.Def);
                        Result.Local = Entry.Local;
                    }
                    if (!Result.Decls.empty())
                    {
                        Result.Kind = LookupOutcomeKind::Decls;
                        return FinishLookup(std::move(Result));
                    }
                    if (SkippedBlockedComptimeVar)
                    {
                        goto ContinueOuterScope;
                    }
                }
            }

            // Walk DirectBaseType chain for NominalBody and target type (plus its base chain) for ExtendBody.
            if ((Node.Kind == ScopeKind::NominalBody || Node.Kind == ScopeKind::ExtendBody) && Node.OwnerDecl.valid())
            {
                hir::TypeId WalkType;
                if (Node.Kind == ScopeKind::NominalBody)
                {
                    const hir::TypeId SelfTy = Node.BoundSelfType.valid() ? Node.BoundSelfType : Session.typeTable().findNominal(Node.OwnerDecl, Node.ActiveInstance).value_or(hir::TypeId{});
                    if (SelfTy.valid())
                    {
                        if (const auto* Info = Session.layoutTable().findNominalInfo(SelfTy))
                        {
                            WalkType = Info->DirectBaseType;
                        }
                    }
                }
                else if (const auto* ValidExt = Session.findValidatedExtend(Node.OwnerDecl); ValidExt && ValidExt->ConcreteTargetType.valid())
                {
                    WalkType = ValidExt->ConcreteTargetType;
                }
                const VisibilityChecker Visibility(Session);
                const VisibilityAccessContext BaseAccess{.FromModule = OwnerMod};
                std::unordered_set<hir::TypeId> SeenTypes;
                while (WalkType.valid() && SeenTypes.insert(WalkType).second)
                {
                    const auto& WalkVal = Session.typeTable().get(WalkType);
                    if (WalkVal.NominalDef.valid())
                    {
                        if (const auto* Cont = Session.findExpandedContainer(WalkVal.NominalDef, WalkVal.InstanceKey))
                        {
                            std::vector<hir::DefId> Matched;
                            for (const hir::DefId MDef : Cont->OrderedDecls)
                            {
                                const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                                if (!MHdr || MHdr->Name != Name)
                                {
                                    continue;
                                }
                                if (!Visibility.canAccess(MDef, BaseAccess))
                                {
                                    continue;
                                }
                                if (!MHdr->IsStatic && (MHdr->Kind == SemDeclKind::Field || MHdr->Kind == SemDeclKind::Method || MHdr->Kind == SemDeclKind::Constructor || MHdr->Kind == SemDeclKind::InitHookMethod || MHdr->Kind == SemDeclKind::DeinitMethod))
                                {
                                    if (!HiddenInstance.valid())
                                    {
                                        HiddenInstance = MDef;
                                    }
                                    continue;
                                }
                                Matched.push_back(MDef);
                            }
                            if (!Matched.empty())
                            {
                                Result.Kind = LookupOutcomeKind::Decls;
                                Result.Decls = std::move(Matched);
                                return FinishLookup(std::move(Result));
                            }
                        }
                    }
                    const auto* WalkInfo = Session.layoutTable().findNominalInfo(WalkType);
                    WalkType = WalkInfo ? WalkInfo->DirectBaseType : hir::TypeId{};
                }
            }

            if (Node.Kind == ScopeKind::LexicalBlock)
            {
                std::vector<std::uint32_t> PendingProducers;
                bool WaitInst = false;
                collectMatchingPendingProducers(Node, Name, RefHygiene, EffectiveOrder, PendingProducers, WaitInst);
                if (!PendingProducers.empty() || WaitInst)
                {
                    Result.Kind = LookupOutcomeKind::DependsOnPendingExpansion;
                    Result.PendingProducers = std::move(PendingProducers);
                    Result.WaitForInstantiation = WaitInst;
                    return FinishLookup(std::move(Result));
                }
            }

            if (Node.Kind == ScopeKind::ModuleRoot)
            {
                if (Session.getSourceModule(Node.OwnerModule) == nullptr)
                {
                    if (ModuleInterface* ExtMod = Session.getModule(Node.OwnerModule))
                    {
                        INK_TRY_ASSIGN(auto RootLookup, ExtMod->lookupInModuleRootScope(Name));
                        if (!RootLookup.Decls.empty())
                        {
                            for (const hir::DefId Def : RootLookup.Decls)
                            {
                                if (const auto* Header = Session.findLoadedDeclHeader(Def); Header && Header->isInitHook())
                                {
                                    Result.Kind = LookupOutcomeKind::ForbiddenInitHookRef;
                                    Result.BlockedOrHintDecl = Def;
                                    return FinishLookup(std::move(Result));
                                }
                                Result.Decls.push_back(Def);
                            }
                            if (const NamespaceTreeNode* Tree = moduleNamespaceTree(Node.OwnerModule))
                            {
                                if (const auto NsIt = Tree->Children.find(Name); NsIt != Tree->Children.end())
                                {
                                    Result.Kind = LookupOutcomeKind::AmbiguousModuleAndSymbol;
                                    Result.ModuleNode = NsIt->second.get();
                                    return FinishLookup(std::move(Result));
                                }
                            }
                            Result.Kind = LookupOutcomeKind::Decls;
                            return FinishLookup(std::move(Result));
                        }
                    }
                }
                if (const NamespaceTreeNode* Tree = moduleNamespaceTree(Node.OwnerModule))
                {
                    if (const auto NsIt = Tree->Children.find(Name); NsIt != Tree->Children.end())
                    {
                        Result.Kind = LookupOutcomeKind::ModuleNamespace;
                        Result.ModuleNode = NsIt->second.get();
                        return FinishLookup(std::move(Result));
                    }
                }
            }

        ContinueOuterScope:
            if (Node.IsLocalValueBarrier)
            {
                CrossedLocalValueBarrier = true;
                AllowComptimeVarReadAcrossBarrier = AllowComptimeVarReadAcrossBarrier && Node.AllowOuterComptimeVarRead;
            }
        }

        // DefinitionSite hygiene fallback (meta-quote-hygiene):
        // 1. Sibling CallSite declarations created by the same expansion mark.
        // 2. OriginModule root scope (and namespace tree) for cross-module quotes.
        if (RefHygiene.valid())
        {
            const HygieneEntry& RefEntry = Session.hygieneTable().get(RefHygiene);
            if (!RefEntry.IsCallSite && RefEntry.LastExpansionMark != 0U)
            {
                for (ScopeId Cursor = UseScope; Cursor.valid(); Cursor = Scopes[Cursor.Index].Parent)
                {
                    const LexicalScopeNode& Node = Scopes[Cursor.Index];
                    if (Node.Kind != ScopeKind::ModuleRoot && Node.Kind != ScopeKind::NominalBody && Node.Kind != ScopeKind::InterfaceBody && Node.Kind != ScopeKind::ExtendBody && Node.Kind != ScopeKind::InstanceAuxiliary)
                    {
                        continue;
                    }
                    if (const auto Found = Node.Symbols.find(Name); Found != Node.Symbols.end())
                    {
                        for (const ScopeBindingEntry& Entry : Found->second)
                        {
                            if (!Session.hygieneTable().sharesExpansionMark(Entry.Hygiene, RefHygiene))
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
                            Result.Decls.push_back(Entry.Def);
                        }
                        if (!Result.Decls.empty())
                        {
                            Result.Kind = LookupOutcomeKind::Decls;
                            return FinishLookup(std::move(Result));
                        }
                    }
                }

                if (RefEntry.OriginModule.valid() && RefEntry.OriginModule != OwnerMod)
                {
                    if (ModuleInterface* Origin = Session.getModule(RefEntry.OriginModule))
                    {
                        INK_TRY_ASSIGN(auto Root, Origin->lookupInModuleRootScope(Name));
                        const VisibilityAccessContext Access{.FromModule = OwnerMod, .DefinitionSiteOriginModule = RefEntry.OriginModule, .IsComptimeDefinitionSiteAccess = true};
                        const VisibilityChecker Visibility(Session);
                        for (const hir::DefId Def : Root.Decls)
                        {
                            INK_TRY_ASSIGN(const auto* Header, Session.getDeclHeader(Def));
                            if (Header->isInitHook())
                            {
                                Result.Kind = LookupOutcomeKind::ForbiddenInitHookRef;
                                Result.BlockedOrHintDecl = Def;
                                return FinishLookup(std::move(Result));
                            }
                            if (Visibility.canAccess(Def, Access))
                            {
                                Result.Decls.push_back(Def);
                            }
                        }
                        if (!Result.Decls.empty() || Root.NamespaceNode)
                        {
                            Result.ModuleNode = Root.NamespaceNode;
                            Result.Kind = Result.Decls.empty() ? LookupOutcomeKind::ModuleNamespace : Root.NamespaceNode ? LookupOutcomeKind::AmbiguousModuleAndSymbol
                                                                                                                         : LookupOutcomeKind::Decls;
                            return FinishLookup(std::move(Result));
                        }
                        if (!Root.Decls.empty())
                        {
                            Result.Kind = LookupOutcomeKind::PrivateCrossModuleOrigin;
                            Result.BlockedOrHintDecl = Root.Decls.front();
                            return FinishLookup(std::move(Result));
                        }
                    }
                }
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
                        return FinishLookup(std::move(Result));
                    }
                }
            }
        }

        const auto Mode = Session.options().Mode;
        const auto BuiltinForCore = Session.findModuleByPath(BuiltinModulePath);
        const bool IsBuiltinMod = BuiltinForCore.has_value() && *BuiltinForCore == OwnerMod;
        const bool IsCoreMod = std::ranges::contains(Session.coreModules(), OwnerMod);
        if (Mode != BootstrapMode::NoCore && !IsBuiltinMod && !IsCoreMod && !Session.coreModules().empty())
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
                return FinishLookup(std::move(Result));
            }
        }

        if (BlockedComptimeVarHint.valid())
        {
            Result.Kind = LookupOutcomeKind::BlockedOuterLocalCapture;
            Result.BlockedOrHintDecl = BlockedComptimeVarHint;
        }
        else if (HiddenInstance.valid())
        {
            Result.Kind = LookupOutcomeKind::HiddenInstanceMemberRequiresSelf;
            Result.BlockedOrHintDecl = HiddenInstance;
        }
        else if (OwnerMod.valid())
        {
            Session.queryEngine().recordNegativeNameProbe(OwnerMod, Name, {}, {});
        }
        return FinishLookup(std::move(Result));
    }

    std::expected<QualifiedModuleLookupResult, ModuleLoadError> NameResolver::lookupQualifiedInModule(ModuleId TargetModule, core::Name MemberName, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        const auto FinishQual = [&](QualifiedModuleLookupResult Result) -> std::expected<QualifiedModuleLookupResult, ModuleLoadError>
        {
            if (!SpeculativeObservers.empty())
            {
                SpeculativeObservers.back()->push_back(SpeculativeLookupObservation{{}, MemberName, {}, 0U, TargetModule, Result.Kind, Result.Decls});
            }
            if (Session.queryEngine().currentQuery().has_value() && (Result.Kind == LookupOutcomeKind::NotFound || Result.Kind == LookupOutcomeKind::Decls))
            {
                const ModuleInterface* TargetMod = Session.getModule(TargetModule);
                bool AllSealable = TargetMod != nullptr;
                std::vector<std::uint64_t> EntryHashes;
                EntryHashes.reserve(Result.Decls.size());
                for (const hir::DefId Def : Result.Decls)
                {
                    const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Def);
                    if (Hdr == nullptr || Hdr->Kind == SemDeclKind::LocalVar || Hdr->Kind == SemDeclKind::Param)
                    {
                        AllSealable = false;
                        break;
                    }
                    std::uint64_t Hash = 14695981039346656037ULL;
                    const auto MixByte = [&Hash](std::uint8_t Byte) noexcept
                    {
                        Hash ^= static_cast<std::uint64_t>(Byte);
                        Hash *= 1099511628211ULL;
                    };
                    const auto MixU64 = [&MixByte](std::uint64_t Val) noexcept
                    {
                        for (unsigned Shift = 0U; Shift < 64U; Shift += 8U)
                        {
                            MixByte(static_cast<std::uint8_t>((Val >> Shift) & 0xFFULL));
                        }
                    };
                    if (const ModuleInterface* OwnerM = Session.getModule(ModuleId{Def.ModuleIndex}))
                    {
                        for (const unsigned char Ch : OwnerM->canonicalPath())
                        {
                            MixByte(Ch);
                        }
                    }
                    MixByte(static_cast<std::uint8_t>(Hdr->Kind));
                    for (const unsigned char Ch : core::NamePool::instance().text(Hdr->Name))
                    {
                        MixByte(Ch);
                    }
                    MixU64(Hdr->ExpandedOrder);
                    MixU64(Hdr->StableDeclOrdinal);
                    if (!Hdr->ImportedStableDeclKey.empty())
                    {
                        for (const std::uint8_t Byte : Hdr->ImportedStableDeclKey)
                        {
                            MixByte(Byte);
                        }
                    }
                    else if (Hdr->AstDecl != nullptr)
                    {
                        if (const auto Buffer = Session.context().sourceManager().findSource(Hdr->Origin.Source))
                        {
                            const auto Text = core::sourceTextInRange(Buffer->text(), Hdr->AstDecl->getSourceRange());
                            for (const unsigned char Ch : Text)
                            {
                                MixByte(Ch);
                            }
                        }
                    }
                    EntryHashes.push_back(Hash);
                }
                if (AllSealable)
                {
                    std::ranges::sort(EntryHashes);
                    std::uint64_t Combined = 0ULL;
                    if (!EntryHashes.empty())
                    {
                        Combined = 14695981039346656037ULL;
                        for (const std::uint64_t H : EntryHashes)
                        {
                            for (unsigned Shift = 0U; Shift < 64U; Shift += 8U)
                            {
                                Combined ^= static_cast<std::uint64_t>((H >> Shift) & 0xFFULL);
                                Combined *= 1099511628211ULL;
                            }
                        }
                        if (Combined == 0ULL)
                        {
                            Combined = 1ULL;
                        }
                    }
                    LookupProbe Probe;
                    Probe.TargetModule = std::string(TargetMod->canonicalPath());
                    Probe.ProbedName = MemberName;
                    Probe.Kind = LookupProbeKind::ExportName;
                    Probe.Found = Result.Kind == LookupOutcomeKind::Decls;
                    Probe.ResultHash = Combined;
                    Session.queryEngine().recordLookupProbe(std::move(Probe));
                }
            }
            return Result;
        };

        QualifiedModuleLookupResult Result;
        ModuleInterface* Mod = Session.getModule(TargetModule);
        INK_RETURN_IF(Mod == nullptr, FinishQual(std::move(Result)));

        if (const SourceModuleProvider* TargetSrc = Session.getSourceModule(TargetModule); TargetSrc != nullptr && TargetSrc->rootScope().valid())
        {
            std::vector<std::uint32_t> PendingProducers;
            bool WaitInst = false;
            collectMatchingPendingProducers(scope(TargetSrc->rootScope()), MemberName, {}, 0U, PendingProducers, WaitInst);
            if (!PendingProducers.empty() || WaitInst)
            {
                Result.Kind = LookupOutcomeKind::DependsOnPendingExpansion;
                Result.PendingProducers = std::move(PendingProducers);
                return FinishQual(std::move(Result));
            }
        }

        INK_TRY_ASSIGN(auto Exported, Mod->lookupExportedDecls(MemberName));
        if (!Exported.empty())
        {
            Result.Kind = LookupOutcomeKind::Decls;
            Result.Decls = std::move(Exported);
            return FinishQual(std::move(Result));
        }

        // Same-module qualified lookup can access private declarations too, excluding imports and #[init] hooks.
        if (Access.FromModule == TargetModule)
        {
            INK_TRY_ASSIGN(auto RootLookup, Mod->lookupInModuleRootScope(MemberName, ModuleRootLookupMode::Qualified));
            if (!RootLookup.Decls.empty())
            {
                Result.Kind = LookupOutcomeKind::Decls;
                Result.Decls = std::move(RootLookup.Decls);
                return FinishQual(std::move(Result));
            }
        }

        INK_TRY_ASSIGN(const auto Hidden, Mod->probeHiddenDeclPresence(MemberName));
        if (hasHiddenDeclFlag(Hidden, HiddenDeclPresence::HasInitHook))
        {
            Result.WasInitHook = true;
            Result.Kind = LookupOutcomeKind::ForbiddenInitHookRef;
            return FinishQual(std::move(Result));
        }
        if (hasHiddenDeclFlag(Hidden, HiddenDeclPresence::HasPrivateDecl))
        {
            Result.WasPrivate = true;
        }
        Session.queryEngine().recordNegativeNameProbe(TargetModule, MemberName, UseSource, UseSpan);
        return FinishQual(std::move(Result));
    }

    std::expected<QualifiedPathResult, ModuleLoadError> NameResolver::resolveQualifiedPath(ScopeId UseScope, std::span<const core::Name> Segments, HygieneId RefHygiene, std::uint32_t UseOrder, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        QualifiedPathResult Result;
        INK_RETURN_IF(Segments.size() < 2U, Result);

        ModuleId FromModule = scope(UseScope).OwnerModule;
        UnqualifiedLookupResult RootLookup;
        bool UsedOriginNamespace = false;
        // Local/parameter/template-param bindings in UseScope shadow origin module namespaces even for DefinitionSite quotes.
        bool ShadowedByLocalInUseScope = false;
        for (ScopeId Cursor = UseScope; Cursor.valid(); Cursor = Scopes[Cursor.Index].Parent)
        {
            const LexicalScopeNode& Node = Scopes[Cursor.Index];
            if (Node.Kind == ScopeKind::ModuleRoot || Node.Kind == ScopeKind::Prelude)
            {
                break;
            }
            if (const auto Found = Node.Symbols.find(Segments[0]); Found != Node.Symbols.end())
            {
                for (const ScopeBindingEntry& Entry : Found->second)
                {
                    if ((Node.Kind != ScopeKind::LexicalBlock || Entry.VisibleFromOrder <= (Cursor == UseScope ? UseOrder : Node.CurrentOrder)) && Session.hygieneTable().isSubsetCompatible(Entry.Hygiene, RefHygiene))
                    {
                        ShadowedByLocalInUseScope = true;
                        break;
                    }
                }
                if (ShadowedByLocalInUseScope)
                {
                    break;
                }
            }
        }
        if (!ShadowedByLocalInUseScope && RefHygiene.valid())
        {
            const HygieneEntry& RefEntry = Session.hygieneTable().get(RefHygiene);
            if (!RefEntry.IsCallSite && RefEntry.LastExpansionMark != 0U && RefEntry.OriginModule.valid() && RefEntry.OriginModule != FromModule)
            {
                if (const NamespaceTreeNode* OriginTree = moduleNamespaceTree(RefEntry.OriginModule))
                {
                    if (const auto NsIt = OriginTree->Children.find(Segments[0]); NsIt != OriginTree->Children.end())
                    {
                        RootLookup.Kind = LookupOutcomeKind::ModuleNamespace;
                        RootLookup.ModuleNode = NsIt->second.get();
                        FromModule = RefEntry.OriginModule;
                        UsedOriginNamespace = true;
                    }
                }
                else if (ModuleInterface* OriginMod = Session.getModule(RefEntry.OriginModule))
                {
                    INK_TRY_ASSIGN(const auto OriginRoot, OriginMod->lookupInModuleRootScope(Segments[0]));
                    if (OriginRoot.NamespaceNode != nullptr)
                    {
                        RootLookup.Kind = LookupOutcomeKind::ModuleNamespace;
                        RootLookup.ModuleNode = OriginRoot.NamespaceNode;
                        FromModule = RefEntry.OriginModule;
                        UsedOriginNamespace = true;
                    }
                }
            }
        }
        if (!UsedOriginNamespace)
        {
            INK_TRY_ASSIGN(RootLookup, lookupUnqualified(UseScope, Segments[0], RefHygiene, UseOrder));
        }
        if (RootLookup.Kind == LookupOutcomeKind::DependsOnPendingExpansion)
        {
            Result.Kind = LookupOutcomeKind::DependsOnPendingExpansion;
            Result.PendingProducers = RootLookup.PendingProducers;
            return Result;
        }

        const auto LookupInModuleAt = [&](ModuleId TargetMod, std::size_t MemberIdx) -> std::expected<QualifiedPathResult, ModuleLoadError>
        {
            VisibilityAccessContext Access;
            Access.FromModule = FromModule;
            INK_TRY_ASSIGN(auto Qual, lookupQualifiedInModule(TargetMod, Segments[MemberIdx], Access, UseSource, UseSpan));
            Result.RootWasModuleNamespace = true;
            Result.TargetModule = TargetMod;
            Result.Kind = Qual.Kind;
            Result.PendingProducers = std::move(Qual.PendingProducers);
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
                    if (DeclCheck.Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                    {
                        Result.TargetModule = *Cursor->BoundModule;
                        Result.Kind = LookupOutcomeKind::DependsOnPendingExpansion;
                        Result.PendingProducers = DeclCheck.PendingProducers;
                        Result.FailedSegmentIndex = Idx;
                        return Result;
                    }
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
