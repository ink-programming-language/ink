#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/layout.h"
#include "ink/hir/target_helpers.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/resolve/name_resolver.h"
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

    std::expected<std::optional<ResolvedGlobalAllocator>, core::Diagnostic> GlobalAllocatorValidator::validatePackageAllocator(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules) const
    {
        std::optional<ResolvedGlobalAllocator> Found;
        const std::string PkgName = Session.options().CurrentPackageName;

        for (const ModuleId DepId : Session.loadedDependencyModules())
        {
            if (ModuleInterface* DepMod = Session.getModule(DepId); DepMod != nullptr && DepMod->isConcreteModule())
            {
                const auto Alloc = Session.unwrapModuleLoad(DepMod->globalAllocator());
                INK_RETURN_IF(!Alloc, std::optional<ResolvedGlobalAllocator>{});
                if (Alloc->has_value())
                {
                    INK_RETURN_UNEXPECTED_IF(Found.has_value(), core::makeDiagnostic<core::DiagnosticKind::SemaMultipleGlobalAllocators>({}, PkgName));
                    Found = ResolvedGlobalAllocator{(*Alloc)->DeclDef, (*Alloc)->InstanceKey, false};
                }
            }
        }

        const SemDeclHeader* LocalHeader = nullptr;
        for (const ModuleId ModId : PackageModules)
        {
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.DecodedAttrs == nullptr || !Header.DecodedAttrs->IsGlobalAllocator)
                {
                    continue;
                }
                INK_RETURN_UNEXPECTED_IF(Found.has_value(), core::makeDiagnosticBuilder<core::DiagnosticKind::SemaMultipleGlobalAllocators>(Header.Origin.Span, PkgName).source(Header.Origin.Source).build());
                Found = ResolvedGlobalAllocator{Header.Def, nullptr, true};
                LocalHeader = &Header;
            }
        }

        if (!Found || !Found->DefinedInCurrentPackage || LocalHeader == nullptr)
        {
            return Found;
        }

        const std::string DeclName = LocalHeader->Name != core::NAME_None ? std::string(core::NamePool::instance().text(LocalHeader->Name)) : std::string("<allocator>");
        const auto InvalidAlloc = [&](std::string Reason)
        {
            return core::makeDiagnosticBuilder<core::DiagnosticKind::SemaInvalidGlobalAllocator>(LocalHeader->Origin.Span, DeclName, std::move(Reason)).source(LocalHeader->Origin.Source).build();
        };

        // 1. Verify static initialization qualification (INK-S0966).
        for (const hir::HirModule* Mod : HirModules)
        {
            if (Mod == nullptr)
            {
                continue;
            }
            for (const hir::HirGlobalVar& Global : Mod->globals())
            {
                if (Global.GlobalDef == LocalHeader->Def && Global.HostInstanceKey == nullptr)
                {
                    INK_RETURN_UNEXPECTED_IF(Global.InitKind != hir::GlobalInitKind::StaticMaterialized, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGlobalAllocatorNotStaticInit>(LocalHeader->Origin.Span, DeclName).source(LocalHeader->Origin.Source).build());
                }
            }
        }

        // 2. Verify concrete host type kind: struct, enum, or union (mem-new-delete).
        const SemVarDetail* Var = Session.findVarDetail(LocalHeader->Def);
        INK_RETURN_UNEXPECTED_IF(Var == nullptr || !Var->Type.valid() || Var->Mutability != frontend::ast::MutabilityKind::Const, InvalidAlloc("#[globalAllocator] must be a static-initialized runtime 'const' variable"));
        const hir::SemType& AllocType = Session.typeTable().get(Var->Type);
        const bool IsNominal = AllocType.Kind == hir::SemTypeKind::Nominal || AllocType.Kind == hir::SemTypeKind::NominalInstance;
        const SemDeclHeader* TypeHeader = IsNominal ? Session.findLoadedDeclHeader(AllocType.NominalDef) : nullptr;
        const bool AllowedHostKind = TypeHeader != nullptr && (TypeHeader->Kind == SemDeclKind::Struct || TypeHeader->Kind == SemDeclKind::Enum || TypeHeader->Kind == SemDeclKind::Union) && !TypeHeader->IsOpaqueFfi && !hir::hasTypeFlag(AllocType.Flags, hir::TypeFlags::IsComptimeOnly);
        INK_RETURN_UNEXPECTED_IF(!AllowedHostKind, InvalidAlloc("global allocator type must be a concrete non-opaque runtime 'struct', 'enum', or 'union'"));

        const auto LoadedPrimaryBody = Session.unwrapModuleLoad(Session.getExpandedContainer(TypeHeader->Def, AllocType.InstanceKey));
        INK_RETURN_UNEXPECTED_IF(!LoadedPrimaryBody || *LoadedPrimaryBody == nullptr, InvalidAlloc("global allocator type must provide a primary definition"));
        const ExpandedContainer* PrimaryBody = *LoadedPrimaryBody;

        // 3. Validate original declarations of primary-definition `alloc` and `free` methods.
        const hir::TypeId U8Ptr = Session.typeTable().internPointer(hir::TypeTable::builtin(hir::BuiltinType::U8), hir::Qualifier::Mut);
        const hir::TypeId USize = hir::TypeTable::builtin(hir::BuiltinType::USize);
        const hir::TypeId Void = hir::TypeTable::builtin(hir::BuiltinType::Void);
        const auto FindMethod = [&](std::string_view MethodName, bool IsFree) -> std::expected<hir::ResolvedMethodRef, core::Diagnostic>
        {
            const core::Name TargetName = core::NamePool::instance().intern(MethodName);
            std::vector<hir::DefId> Candidates;
            for (const hir::DefId MDef : PrimaryBody->OrderedDecls)
            {
                const auto LoadedHdr = Session.unwrapModuleLoad(Session.getDeclHeader(MDef));
                if (LoadedHdr && *LoadedHdr && (*LoadedHdr)->Name == TargetName)
                {
                    Candidates.push_back(MDef);
                }
            }
            INK_RETURN_UNEXPECTED_IF(Candidates.empty(), InvalidAlloc("missing required public method '" + std::string(MethodName) + "' in primary definition"));
            std::optional<hir::DefId> Matched;
            bool SawNoReturnFree = false;
            bool SawPrivate = false;
            for (const hir::DefId CandDef : Candidates)
            {
                const SemDeclHeader* Member = Session.findLoadedDeclHeader(CandDef);
                if (Member == nullptr || Member->Kind != SemDeclKind::Method || Member->IsStatic || Member->IsTemplate || Member->IsComptime || Member->IsAsync || Member->IsGenerator)
                {
                    continue;
                }
                const auto LoadedFn = Session.unwrapModuleLoad(Session.getFunctionDetail(CandDef, AllocType.InstanceKey));
                const SemFunctionDetail* Fn = LoadedFn ? *LoadedFn : nullptr;
                if (Fn == nullptr || !Fn->HasBody)
                {
                    continue;
                }
                const auto& Sig = Fn->Signature;
                const bool ValidReceiver = Sig.HasReceiver && Sig.ReceiverIsConstRef;
                const bool ValidAbi = Sig.CanonicalSig.Abi == hir::AbiKind::Ink && !Sig.CanonicalSig.IsCVariadic;
                bool ValidParams = false;
                if (!IsFree)
                {
                    ValidParams = Sig.Params.size() == 2U && Sig.CanonicalSig.Params.size() == 2U && !Sig.Params[0].IsForward && !Sig.Params[0].IsPack && !Sig.Params[1].IsForward && !Sig.Params[1].IsPack && Sig.CanonicalSig.Params[0].Type == USize && Sig.CanonicalSig.Params[1].Type == USize && Sig.CanonicalSig.ReturnType == U8Ptr;
                }
                else
                {
                    ValidParams = Sig.Params.size() == 3U && Sig.CanonicalSig.Params.size() == 3U && !Sig.Params[0].IsForward && !Sig.Params[0].IsPack && !Sig.Params[1].IsForward && !Sig.Params[1].IsPack && !Sig.Params[2].IsForward && !Sig.Params[2].IsPack && Sig.CanonicalSig.Params[0].Type == U8Ptr && Sig.CanonicalSig.Params[1].Type == USize && Sig.CanonicalSig.Params[2].Type == USize && Sig.CanonicalSig.ReturnType == Void;
                }
                if (!ValidReceiver || !ValidAbi || !ValidParams)
                {
                    continue;
                }
                if (Member->Visibility != frontend::ast::VisibilityKind::Public)
                {
                    SawPrivate = true;
                    continue;
                }
                const auto* EffAttrs = Session.effectiveDecodedAttrs(CandDef, AllocType.InstanceKey);
                if (IsFree && (Fn->IsNoReturn || (EffAttrs != nullptr && EffAttrs->IsNoReturn)))
                {
                    SawNoReturnFree = true;
                    continue;
                }
                INK_RETURN_UNEXPECTED_IF(Matched.has_value(), InvalidAlloc("ambiguous '" + std::string(MethodName) + "' method on global allocator"));
                Matched = CandDef;
            }
            INK_RETURN_UNEXPECTED_IF(SawNoReturnFree, InvalidAlloc("global allocator 'free' method must not be marked '#[noreturn]'"));
            INK_RETURN_UNEXPECTED_IF(!Matched && SawPrivate, InvalidAlloc("global allocator method '" + std::string(MethodName) + "' must be 'public'"));
            INK_RETURN_UNEXPECTED_IF(!Matched, InvalidAlloc(IsFree ? "expected 'public func free(&const self, ptr: *u8, size: usize, align: usize) -> void' in primary definition" : "expected 'public func alloc(&const self, size: usize, align: usize) -> *u8' in primary definition"));
            return hir::ResolvedMethodRef{*Matched, AllocType.InstanceKey};
        };

        INK_TRY_ASSIGN(Found->AllocMethod, FindMethod("alloc", false));
        INK_TRY_ASSIGN(Found->FreeMethod, FindMethod("free", true));
        return Found;
    }

    FfiSymbolConflictChecker::FfiSymbolConflictChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    std::optional<std::pair<FfiConflictKind, std::size_t>> FfiSymbolConflictChecker::checkGroup(std::span<const FfiSymbolSignature> Group)
    {
        INK_RETURN_IF(Group.size() <= 1U, std::nullopt);
        const FfiSymbolSignature& First = Group[0];
        for (std::size_t I = 1U; I < Group.size(); ++I)
        {
            const FfiSymbolSignature& Cur = Group[I];
            INK_RETURN_IF(First.IsExport && Cur.IsExport, std::make_pair(FfiConflictKind::DuplicateExport, I));
            INK_RETURN_IF(First.IsExport != Cur.IsExport, std::make_pair(FfiConflictKind::ImportExport, I));
            // Both are imports: symbol kind (IsReadonly.has_value()), readonlyness, and TypeKey must match!
            INK_RETURN_IF(First.IsReadonly != Cur.IsReadonly || !std::ranges::equal(First.TypeKey, Cur.TypeKey), std::make_pair(FfiConflictKind::IncompatibleImports, I));
        }
        return std::nullopt;
    }

    std::optional<std::vector<ExplicitLinkSymbol>> FfiSymbolConflictChecker::validatePackageFfiSymbols(std::span<const ModuleId> PackageModules, const TypeKeyEncoder& TypeKeys, const DecoratedFunctions& Preflight) const
    {
        struct DeclProjection
        {
                hir::DefId Def;
                hir::TypeId Type;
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
                    INK_RETURN_IF(!Checked, std::nullopt);
                    Decorated = Mangler.mangleFfiFunction(*Checked).Name;
                }
                if (Decorated.empty())
                {
                    const std::string DeclName = Header.Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header.Name)) : std::string("<symbol>");
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidExternalSymbolName>(Header.Origin.Source, Header.Origin.Span, DeclName);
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
                        IsReadonly = Var->Mutability == frontend::ast::MutabilityKind::Const;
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
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, Decorated, "cannot export a symbol with a reserved runtime entry name");
                        AllOk = false;
                        continue;
                    }
                    if (IsData)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, Decorated, "cannot import a reserved runtime function entry as data");
                        AllOk = false;
                        continue;
                    }
                    const auto* Detail = Session.findFunctionDetail(Header.Def);
                    const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                    const auto Physical = Detail ? Classifier.classifyFunctionSignature(Detail->Signature.CanonicalSig, false) : std::nullopt;
                    if (!Physical || !Runtime->Signature.matches(*Physical, Session.target()))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, Decorated, "runtime import has an incompatible signature or calling convention");
                        AllOk = false;
                        continue;
                    }
                }

                DeclProjection Proj;
                Proj.Def = Header.Def;
                Proj.Type = DeclType;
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

        std::vector<ExplicitLinkSymbol> Symbols;
        Symbols.reserve(Groups.size());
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
                    Session.diagEmitter().emitError<core::DiagnosticKind::SemaLinkImportExportConflict>(Offender.Source, Offender.Span, Notes, SymbolName);
                    break;
                case FfiConflictKind::DuplicateExport:
                    Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateLinkExportSymbol>(Offender.Source, Offender.Span, Notes, SymbolName);
                    break;
                case FfiConflictKind::IncompatibleImports:
                    Session.diagEmitter().emitError<core::DiagnosticKind::SemaIncompatibleLinkImportSymbol>(Offender.Source, Offender.Span, Notes, SymbolName);
                    break;
                }
                AllOk = false;
                continue;
            }
            const DeclProjection& Representative = Entries.front();
            Symbols.push_back({SymbolName, Representative.Def, Representative.Type, Representative.IsExport, Representative.IsReadonly});
        }

        INK_RETURN_IF(!AllOk, std::nullopt);
        return Symbols;
    }
} // namespace ink::sema
