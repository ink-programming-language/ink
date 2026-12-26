#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/hir/layout.h"
#include "ink/hir/target_helpers.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <vector>

namespace ink::sema
{
    GlobalAllocatorValidator::GlobalAllocatorValidator(SemaSession& Session)
        : Session(Session)
    {
    }

    std::expected<std::optional<ResolvedGlobalAllocator>, core::Diagnostic> GlobalAllocatorValidator::validatePackageAllocator(std::span<const ModuleId> PackageModules) const
    {
        std::optional<ResolvedGlobalAllocator> Found;
        const std::string PkgName = Session.options().CurrentPackageName;

        for (const ModuleId DepId : Session.loadedDependencyModules())
        {
            if (ModuleInterface* DepMod = Session.getModule(DepId))
            {
                auto Alloc = DepMod->globalAllocator();
                if (!Alloc)
                {
                    if (Session.firstModuleLoadFailure() == nullptr)
                    {
                        Session.recordModuleLoadFailure(std::move(Alloc.error()));
                    }
                    return std::optional<ResolvedGlobalAllocator>{};
                }
                if (Alloc->has_value())
                {
                    if (Found.has_value())
                    {
                        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaMultipleGlobalAllocators>({}, PkgName).build());
                    }
                    Found = ResolvedGlobalAllocator{(*Alloc)->DeclDef, (*Alloc)->InstanceKey, false};
                }
            }
        }

        for (const ModuleId ModId : PackageModules)
        {
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.DecodedAttrs == nullptr || !Header.DecodedAttrs->IsGlobalAllocator)
                {
                    continue;
                }
                if (Found.has_value())
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaMultipleGlobalAllocators>(Header.Origin.Span, PkgName).source(Header.Origin.Source).build());
                }
                Found = ResolvedGlobalAllocator{Header.Def, nullptr, true};
            }
        }

        return Found;
    }

    FfiSymbolConflictChecker::FfiSymbolConflictChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    std::optional<std::pair<FfiConflictKind, std::size_t>> FfiSymbolConflictChecker::checkGroup(std::span<const FfiSymbolSignature> Group)
    {
        if (Group.size() <= 1U)
        {
            return std::nullopt;
        }
        const FfiSymbolSignature& First = Group[0];
        for (std::size_t I = 1U; I < Group.size(); ++I)
        {
            const FfiSymbolSignature& Cur = Group[I];
            if (First.IsExport && Cur.IsExport)
            {
                return std::make_pair(FfiConflictKind::DuplicateExport, I);
            }
            if (First.IsExport != Cur.IsExport)
            {
                return std::make_pair(FfiConflictKind::ImportExport, I);
            }
            // Both are imports: symbol kind (IsReadonly.has_value()), readonlyness, and TypeKey must match!
            if (First.IsReadonly != Cur.IsReadonly || !std::equal(First.TypeKey.begin(), First.TypeKey.end(), Cur.TypeKey.begin(), Cur.TypeKey.end()))
            {
                return std::make_pair(FfiConflictKind::IncompatibleImports, I);
            }
        }
        return std::nullopt;
    }

    bool FfiSymbolConflictChecker::validatePackageFfiSymbols(std::span<const ModuleId> PackageModules, const TypeKeyEncoder& TypeKeys, const DecoratedFunctions& Preflight) const
    {
        struct DeclProjection
        {
                hir::DefId Def;
                std::string ModulePath;
                std::uint32_t ExpandedOrder = 0;
                bool IsExport = false;
                std::vector<std::uint8_t> TypeKeyBytes;
                std::optional<bool> IsReadonly;
                core::SourceId Source;
                core::SourceRange Span;
        };

        const SymbolMangler Mangler(Session, TypeKeys);
        std::map<std::string, std::vector<DeclProjection>> Groups;
        bool AllOk = true;

        for (const ModuleId ModId : PackageModules)
        {
            const ModuleInterface* Mod = Session.getModule(ModId);
            const std::string ModPath = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string{};

            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.Kind != SemDeclKind::Function && Header.Kind != SemDeclKind::GlobalVar)
                {
                    continue;
                }
                const bool IsData = Header.Kind == SemDeclKind::GlobalVar;
                const bool IsExplicitFfi = IsData ? Mangler.isExplicitFfiGlobalVar(Header.Def, nullptr) : Mangler.isExplicitFfiFunction(Header.Def, nullptr);
                if (!IsExplicitFfi)
                {
                    continue;
                }
                std::string Decorated;
                if (IsData)
                {
                    Decorated = Mangler.mangleGlobalVar(Header.Def, nullptr);
                }
                else if (const auto It = Preflight.find(Header.Def); It != Preflight.end())
                {
                    Decorated = It->second;
                }
                else
                {
                    // Standalone validation has no driver preflight to reuse.
                    const auto Checked = Mangler.checkFfiFunctionDecoration(Header.Def, nullptr);
                    if (!Checked)
                    {
                        return false;
                    }
                    Decorated = Mangler.mangleFfiFunction(*Checked).Name;
                }
                if (Decorated.empty())
                {
                    const std::string DeclName = Header.Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header.Name)) : std::string("<symbol>");
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidExternalSymbolName>(Header.Origin.Source, Header.Origin.Span, {}, DeclName));
                    AllOk = false;
                    continue;
                }
                hir::TypeId DeclType;
                std::optional<bool> IsReadonly;

                if (IsData)
                {
                    if (const SemVarDetail* Var = Session.findVarDetail(Header.Def))
                    {
                        DeclType = Var->Type;
                        IsReadonly = Var->IsConst;
                    }
                }
                else
                {
                    if (const SemFunctionDetail* Fn = Session.findFunctionDetail(Header.Def))
                    {
                        hir::SemFuncSig SigCopy = Fn->Signature.CanonicalSig;
                        SigCopy.Spelling = frontend::ast::FuncTypeSpelling::Func;
                        DeclType = Session.typeTable().internFunc(SigCopy);
                    }
                }

                // Check conflict with reserved runtime entries (INK-S0969).
                if (const auto* Runtime = hir::runtime::findEntry(Session.target(), Decorated))
                {
                    if (Header.DecodedAttrs->IsLinkExport)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, {}, Decorated, "cannot export a symbol with a reserved runtime entry name"));
                        AllOk = false;
                        continue;
                    }
                    if (IsData)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, {}, Decorated, "cannot import a reserved runtime function entry as data"));
                        AllOk = false;
                        continue;
                    }
                    const auto* Detail = Session.findFunctionDetail(Header.Def);
                    const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                    const auto Physical = Detail ? Classifier.classifyFunctionSignature(Detail->Signature.CanonicalSig, false) : std::nullopt;
                    if (!Physical || !Runtime->Signature.matches(*Physical, Session.target()))
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, {}, Decorated, "runtime import has an incompatible signature or calling convention"));
                        AllOk = false;
                        continue;
                    }
                }

                DeclProjection Proj;
                Proj.Def = Header.Def;
                Proj.ModulePath = ModPath;
                Proj.ExpandedOrder = Header.ExpandedOrder;
                Proj.IsExport = Header.DecodedAttrs->IsLinkExport;
                Proj.TypeKeyBytes = DeclType.valid() ? TypeKeys.encodeType(DeclType).Bytes : std::vector<std::uint8_t>{};
                Proj.IsReadonly = IsReadonly;
                Proj.Source = Header.Origin.Source;
                Proj.Span = Header.Origin.Span;
                Groups[Decorated].push_back(std::move(Proj));
            }
        }

        for (auto& [SymbolName, Entries] : Groups)
        {
            std::sort(Entries.begin(), Entries.end(), [](const DeclProjection& Left, const DeclProjection& Right)
                      {
                          if (const int Cmp = InitHookScheduler::compareCanonicalModuleSegments(Left.ModulePath, Right.ModulePath); Cmp != 0)
                          {
                              return Cmp < 0;
                          }
                          return Left.ExpandedOrder < Right.ExpandedOrder;
                      });

            std::vector<FfiSymbolSignature> Sigs;
            Sigs.reserve(Entries.size());
            for (const DeclProjection& Entry : Entries)
            {
                Sigs.push_back(FfiSymbolSignature{Entry.IsExport, Entry.TypeKeyBytes, Entry.IsReadonly});
            }

            if (const auto Conflict = checkGroup(Sigs); Conflict.has_value())
            {
                const DeclProjection& First = Entries[0];
                const DeclProjection& Offender = Entries[Conflict->second];
                const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, First.Source, First.Span, {}}};
                switch (Conflict->first)
                {
                case FfiConflictKind::ImportExport:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaLinkImportExportConflict>(Offender.Source, Offender.Span, Notes, SymbolName));
                    break;
                case FfiConflictKind::DuplicateExport:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateLinkExportSymbol>(Offender.Source, Offender.Span, Notes, SymbolName));
                    break;
                case FfiConflictKind::IncompatibleImports:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIncompatibleLinkImportSymbol>(Offender.Source, Offender.Span, Notes, SymbolName));
                    break;
                }
                AllOk = false;
            }
        }

        return AllOk;
    }
} // namespace ink::sema
