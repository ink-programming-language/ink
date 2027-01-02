#include "phase_services.h"

#include "ink/core/support/hash.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/generics/pack_expander.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/reflect/comptime_reflect_builder.h"
#include "ink/sema/resolve/name_resolver.h"

#include <algorithm>
#include <array>
#include <utility>

namespace ink::sema
{
    std::size_t InstanceOutputWorkKeyHash::operator()(const InstanceOutputWorkKey& Key) const noexcept
    {
        return core::hashCombine(std::hash<const void*>{}(Key.HostKey), std::hash<std::size_t>{}(Key.Generation));
    }

    std::size_t Phase4ValidationKeyHash::operator()(const Phase4ValidationKey& Key) const noexcept
    {
        return core::hashCombine(std::hash<const void*>{}(Key.Item), std::hash<const void*>{}(Key.InstanceKey));
    }

    PhaseServices::PhaseServices(SemaSession& Session)
        : Session(Session),
          AttrResolver(Session, [this](const frontend::ast::Expr* Expr, hir::TypeId Expected, ScopeId Scope, core::SourceId Source)
                       {
                           return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::AttributeArgument);
                       },
                       [this](const frontend::ast::Expr* Expr, ScopeId Scope)
                       {
                           return Types.resolveTypeExpr(Expr, Scope, {}, TypePositionKind::GeneralTypeExpr);
                       }),
          Services{
              Expander,
              [this](const frontend::ast::Expr* Expr, std::optional<hir::TypeId> Expected, ScopeId Scope, core::SourceId Source, bool* Overflow)
              {
                  return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::General, Overflow);
              },
              [this](hir::DefId TargetDef, std::span<const frontend::ast::GenericArg> Args, ScopeId Scope, core::SourceId Source, core::SourceRange Span, bool IsSfinae)
              {
                  return instantiateGenericTypeFromArgs(TargetDef, Args, Scope, Source, Span, IsSfinae);
              },
              [this](const frontend::ast::Expr* Expr, ScopeId Scope, std::vector<core::Name>& OutNames, std::size_t& OutLen, core::SourceId Source, core::SourceRange Span)
              {
                  const PackLengthMap Known = PackExpander::buildPackLengthMap(this->Session, Scope);
                  return PackExpander(this->Session).collectParticipatingPacks(Expr, Known, OutNames, OutLen, Source, Span);
              },
              [this](const frontend::ast::TypeNode* TypeNode, ScopeId Scope, std::vector<core::Name>& OutNames, std::size_t& OutLen, core::SourceId Source, core::SourceRange Span)
              {
                  const PackLengthMap Known = PackExpander::buildPackLengthMap(this->Session, Scope);
                  return PackExpander(this->Session).collectParticipatingPacks(TypeNode, Known, OutNames, OutLen, Source, Span);
              },
              [this](const frontend::ast::Param& ParamNode, ScopeId Scope, std::vector<core::Name>& OutNames, std::size_t& OutLen, core::SourceId Source, core::SourceRange Span)
              {
                  const PackLengthMap Known = PackExpander::buildPackLengthMap(this->Session, Scope);
                  return PackExpander(this->Session).collectParticipatingPacks(ParamNode, Known, OutNames, OutLen, Source, Span);
              },
              [this](std::size_t Len, std::uint64_t Index, core::SourceId Source, core::SourceRange Span) -> std::optional<std::size_t>
              {
                  return this->Session.diagEmitter().unwrapOrEmitError(PackExpander(this->Session).checkPackIndex(Len, Index, Source, Span));
              },
              [this](hir::TypeId Type, core::SourceId Source, core::SourceRange Span) -> bool
              {
                  return ValueMaterializer(this->Session).checkTypeAdmissible(Type, MaterializeTargetKind::ReadonlyShared, Source, Span);
              },
              [this](CodeFragmentId FragId, frontend::ast::CodeSlotKind Kind, HygieneId SiteHyg, ModuleId Mod, std::uint32_t DollarOrd, core::SourceId Src, core::SourceRange Spn) -> std::expected<SplicedCodeSlot, core::Diagnostic>
              {
                  return QuoteSpliceEngine(this->Session, &Evaluator).spliceFragment(FragId, Kind, SiteHyg, Mod, DollarOrd, Src, Spn);
              },
              [this](hir::ConstValId SeqValId, frontend::ast::CodeSlotKind Kind, HygieneId SiteHyg, ModuleId Mod, std::uint32_t DollarOrd, core::SourceId Src, core::SourceRange Spn) -> std::expected<std::vector<SplicedCodeSlot>, core::Diagnostic>
              {
                  return QuoteSpliceEngine(this->Session, &Evaluator).spliceSequence(this->Session.constValPool().get(SeqValId), Kind, SiteHyg, Mod, DollarOrd, Src, Spn);
              },
              [this](hir::ConstValId ValId, bool AllowReflect, HygieneId SiteHyg, core::SourceId Src, core::SourceRange Spn) -> std::expected<ResolvedDynamicIdent, core::Diagnostic>
              {
                  return QuoteSpliceEngine(this->Session).resolveDynamicIdentValue(this->Session.constValPool().get(ValId), AllowReflect, SiteHyg, Src, Spn);
              },
              [this](const frontend::ast::ForHeader& Header, ScopeId Parent, HygieneId Hygiene, core::SourceId Source, const std::function<bool(ScopeId)>& Visit)
              {
                  return Checker.expandDeclarationFor(Header, Parent, Hygiene, Source, Visit);
              },
              [this](const frontend::ast::Expr* Expr, ScopeId Scope, core::SourceId Source, hir::TypeId Expected)
              {
                  return Checker.checkDefinitionExpression(Expr, Scope, Source, Expected);
              },
              [this](hir::DefId ExtDef, const ValidatedExtend& Valid, hir::TypeId Type, ModuleId Module, core::SourceId Source, core::SourceRange Span) -> const ExpandedContainer*
              {
                  INK_RETURN_IF(!Valid.Template || !Valid.TargetPattern, nullptr);
                  CandidateDiagnostics Diagnostics;
                  CandidateEffectScope Effect(this->Session.diagEmitter(), Diagnostics);
                  SfinaeDiagTrap Trap(this->Session.diagEmitter());
                  const auto Match = Instantiator.deducer().matchTypePattern(*Valid.Template, Valid.TargetPattern, Type, Valid.Template->DefinitionScope, true, Source, Span);
                  INK_RETURN_IF(Trap.encounteredHardError() || !Match.succeeded(), nullptr);
                  const auto* Key = Instantiator.internMonomorphKey(nullptr, ExtDef, Match.CanonicalArgs);
                  const auto Result = Instantiator.instantiateExtend(ExtDef, *Key, Type, Module, Source, Span, true);
                  return Result && !Trap.encounteredHardError() ? *Result : nullptr;
              },
          }
    {
        this->Session.Drivers.push_back(&Callbacks);
        Expander.setServices(&Services);
        Expander.setDecoratorEngine(&Decorators);

        const auto DemandLoweredBody = [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span) -> const hir::HirFuncBody*
        {
            const BodyLookupKey LookupKey = this->Session.functionBodyKey(FuncDef, InstanceKey);
            if (const auto Loaded = this->Session.unwrapModuleLoad(this->Session.getLoweredBody(LookupKey)); Loaded && *Loaded != nullptr)
            {
                return *Loaded;
            }
            CandidateSuspendGuard SuspendCandidate(this->Session.diagEmitter());
            if (InstanceKey != nullptr)
            {
                auto Inst = Instantiator.instantiateFunction(FuncDef, *InstanceKey, ModuleId{FuncDef.ModuleIndex}, Instantiator.currentDepth(), Instantiator.currentTraceNode(), Source, Span);
                return Inst.has_value() ? *Inst : nullptr;
            }
            return Checker.checkAndLowerFunctionBody(FuncDef, nullptr, Source, Span);
        };

        DecoratorEngineHooks DecoHooks;
        DecoHooks.ResolveType = [this](const frontend::ast::TypeNode* TyNode, ScopeId LookupScope, bool Comptime)
        {
            return Types.resolveTypeNode(TyNode, LookupScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, Comptime);
        };
        DecoHooks.EvalConstant = [this](const frontend::ast::Expr* Expr, std::optional<hir::TypeId> Expected, ScopeId Scope, core::SourceId Source)
        {
            return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::General);
        };
        DecoHooks.LowerDecoratorBody = DemandLoweredBody;
        DecoHooks.InvokeDecoratorBody = [this](const hir::HirFuncBody* Body, std::span<const ComptimeValue> Args, core::SourceId Src, core::SourceRange Spn, ComptimeValue* OutResult) -> bool
        {
            Evaluator.beginExpansionBudgetScope();
            if (auto Error = Evaluator.consumeExpansionStep(Src, Spn))
            {
                Evaluator.endExpansionBudgetScope();
                this->Session.diagEmitter().emitErrorDiagnostic(std::move(*Error));
                return false;
            }
            auto Res = Evaluator.invokeDecoratorFunction(Body, Args, Src, Spn);
            Evaluator.endExpansionBudgetScope();
            if (!Res)
            {
                return false;
            }
            if (OutResult != nullptr)
            {
                *OutResult = std::move(*Res);
            }
            return true;
        };
        DecoHooks.DeduceGenericDecorator = [this](hir::DefId DecoDef, const frontend::ast::Decorator& Deco, ScopeId LookupScope, core::SourceId Src) -> const hir::MonomorphKey*
        {
            const auto LoadedSkel = this->Session.unwrapModuleLoad(this->Session.getTemplateSkeleton(DecoDef));
            if (!LoadedSkel || *LoadedSkel == nullptr)
            {
                return nullptr;
            }
            const auto Args = Deco.Path.GenericArgs.value_or(std::span<const frontend::ast::GenericArg>{});
            std::vector<CallArgCandidateView> Views;
            if (!probeMetaArguments(Deco.Args, LookupScope, Src, Views))
            {
                return nullptr;
            }
            auto Deduced = Instantiator.deducer().deduceForCall(**LoadedSkel, Deco.Path.GenericArgs.has_value(), Args, Views, LookupScope, false, false, Src, Deco.Span);
            INK_RETURN_IF(!Deduced.succeeded(), nullptr);
            const auto* Key = Instantiator.internMonomorphKey(nullptr, DecoDef, Deduced.CanonicalArgs);
            if (!this->Session.findFunctionDetail(DecoDef, Key))
            {
                const auto Scope = Instantiator.createSubstitutionScope(**LoadedSkel, *Key);
                INK_RETURN_IF(!Types.resolveFuncSignature(DecoDef, Key, Scope), nullptr);
            }
            return Key;
        };
        DecoHooks.ExpandGeneratedMembers = [this](ExpandedContainer& Cont, ScopeId EvalScope, std::span<const frontend::ast::Decl* const> Decls, HygieneId BatchHyg, std::span<const ExpansionPoint> Chain)
        {
            return Expander.expandGeneratedDecls(Cont, EvalScope, Decls, BatchHyg, Chain);
        };
        DecoHooks.EnqueueInstanceOutput = [this](const hir::MonomorphKey* HostKey, std::size_t Gen, ModuleId ReqMod)
        {
            enqueueInstanceOutput(HostKey, Gen, ReqMod);
        };
        DecoHooks.BuildExpansionFirstArg = [this](hir::DefId TargetDecl, const hir::MonomorphKey* ActiveHostInstance, StageViewId ViewId, const StageViewRecord* View, DecoratorRoleKind Role, hir::DefId WrapOrigDef, const frontend::ast::FuncDecl* WrapFnAst, hir::TypeId FirstParamType, core::SourceId Src, core::SourceRange Spn, ComptimeValue& OutArg) -> bool
        {
            const SemDeclHeader* TargetHdr = this->Session.findLoadedDeclHeader(TargetDecl);
            if (TargetHdr == nullptr)
            {
                return false;
            }
            const auto PrepareSignature = [&](const SemDeclHeader& Header)
            {
                const auto* Function = frontend::ast::dynCast<frontend::ast::FuncDecl>(Header.AstDecl);
                INK_RETURN_IF(!Function, true);
                if (Header.IsTemplate)
                {
                    const auto Skeleton = this->Session.unwrapModuleLoad(this->Session.getTemplateSkeleton(Header.Def));
                    return Skeleton && *Skeleton;
                }
                const ExpandedSignatureSyntax* Syntax = nullptr;
                INK_RETURN_IF(!Types.expandParameterSyntax(Header, ActiveHostInstance, Header.LexicalScope, Syntax), false);
                if (Syntax && Header.Origin.HostInstanceKey == ActiveHostInstance)
                {
                    this->Session.getMutableDeclHeader(Header.Def)->SignatureSyntax = Syntax;
                }
                return true;
            };
            INK_RETURN_IF(!PrepareSignature(*TargetHdr), false);
            if (View)
            {
                for (const auto Method : View->SnapshotMethods)
                {
                    if (const auto* Header = this->Session.findLoadedDeclHeader(Method))
                    {
                        INK_RETURN_IF(!PrepareSignature(*Header), false);
                    }
                }
            }
            ComptimeReflectBuilder Builder(this->Session, this->Types);
            auto& TypeTbl = this->Session.typeTable();
            if (Role == DecoratorRoleKind::Wrap)
            {
                if (WrapFnAst == nullptr)
                {
                    return false;
                }
                OutArg = Builder.buildWrapFuncInfo(TargetDecl, WrapOrigDef, ActiveHostInstance, *WrapFnAst);
                return true;
            }
            if (FirstParamType == this->Session.wellKnownNominalType(WellKnownItemKind::TypeDeclInfoStruct))
            {
                std::optional<hir::TypeId> ResTy;
                if (!TargetHdr->IsTemplate || ActiveHostInstance != nullptr)
                {
                    ResTy = TypeTbl.findNominal(TargetDecl, ActiveHostInstance);
                }
                OutArg = Builder.buildTypeDeclInfoFromView(*View, ResTy);
                return true;
            }
            if (FirstParamType == this->Session.wellKnownNominalType(WellKnownItemKind::FuncDeclInfoStruct))
            {
                OutArg = Builder.buildFuncDeclInfo(TargetDecl, ActiveHostInstance, ViewId);
                return true;
            }
            if (FirstParamType == this->Session.wellKnownNominalType(WellKnownItemKind::FieldDeclInfoStruct))
            {
                OutArg = Builder.buildFieldDeclInfo(TargetDecl, ActiveHostInstance, ViewId);
                return true;
            }
            if (FirstParamType == this->Session.wellKnownNominalType(WellKnownItemKind::VarDeclInfoStruct))
            {
                OutArg = Builder.buildVarDeclInfo(TargetDecl, ActiveHostInstance, ViewId);
                return true;
            }
            auto InfoRes = Builder.buildDeclInfo(TargetDecl, ActiveHostInstance, View, false, Src, Spn);
            if (!InfoRes)
            {
                if (auto* D = std::get_if<core::Diagnostic>(&InfoRes.error()))
                {
                    static_cast<void>(this->Session.diagEmitter().emitErrorDiagnostic(std::move(*D)));
                }
                return false;
            }
            OutArg = std::move(*InfoRes);
            return true;
        };
        DecoHooks.BuildValidationFirstArg = [this](hir::DefId TargetDecl, const hir::MonomorphKey* ActiveInstance, hir::TypeId FirstParamType, core::SourceId Src, core::SourceRange Spn, ComptimeValue& OutArg) -> bool
        {
            const SemDeclHeader* TargetHdr = this->Session.findLoadedDeclHeader(TargetDecl);
            if (TargetHdr == nullptr)
            {
                return false;
            }
            ComptimeReflectBuilder Builder(this->Session, this->Types);
            auto& TypeTbl = this->Session.typeTable();
            if (FirstParamType == this->Session.wellKnownNominalType(WellKnownItemKind::TypeInfoStruct))
            {
                const auto TargetTy = TypeTbl.findNominal(TargetDecl, ActiveInstance);
                if (!TargetTy)
                {
                    return false;
                }
                auto TI = Builder.buildTypeInfo(*TargetTy, Src, Spn);
                if (!TI)
                {
                    if (auto* D = std::get_if<core::Diagnostic>(&TI.error()))
                    {
                        static_cast<void>(this->Session.diagEmitter().emitErrorDiagnostic(std::move(*D)));
                    }
                    return false;
                }
                OutArg = std::move(*TI);
                return true;
            }
            if (FirstParamType == this->Session.wellKnownNominalType(WellKnownItemKind::FuncInfoStruct))
            {
                OutArg = Builder.buildFuncInfo(TargetDecl, ActiveInstance);
                return true;
            }
            if (FirstParamType == this->Session.wellKnownNominalType(WellKnownItemKind::FieldInfoStruct))
            {
                const auto OwnerTy = TargetHdr->OwnerDef.valid() ? TypeTbl.findNominal(TargetHdr->OwnerDef, ActiveInstance) : std::nullopt;
                if (!OwnerTy)
                {
                    return false;
                }
                std::optional<std::uint64_t> Offset;
                if (const auto* Layout = this->Session.findComputedLayout(*OwnerTy))
                {
                    for (const auto& F : Layout->Fields)
                    {
                        if (F.FieldDef == TargetDecl)
                        {
                            Offset = F.ByteOffset;
                            break;
                        }
                    }
                }
                OutArg = Builder.buildFieldInfo(TargetDecl, *OwnerTy, *OwnerTy, Offset);
                return true;
            }
            auto DI = Builder.buildDeclInfo(TargetDecl, ActiveInstance, nullptr, true, Src, Spn);
            if (!DI)
            {
                if (auto* D = std::get_if<core::Diagnostic>(&DI.error()))
                {
                    static_cast<void>(this->Session.diagEmitter().emitErrorDiagnostic(std::move(*D)));
                }
                return false;
            }
            OutArg = std::move(*DI);
            return true;
        };
        // Custom attribute arguments follow ordinary constant-expression
        // rules. Only builtin decoders supply their own argument diagnostics.
        CustomAttrHelperCallbacks CustomAttrHelpers;
        CustomAttrHelpers.EvaluateArgument = DecoHooks.EvalConstant;
        Decorators.setHooks(std::move(DecoHooks));

        this->Session.setOnDemandDecoratorRegistrar([this](hir::DefId DecoDef) -> const DecoratorDef*
                                                    {
                                                        if (const DecoratorDef* Existing = this->Session.findDecoratorDef(DecoDef))
                                                        {
                                                            return Existing;
                                                        }
                                                        const SemDeclHeader* Hdr = this->Session.findLoadedDeclHeader(DecoDef);
                                                        if (Hdr == nullptr || Hdr->Kind != SemDeclKind::Decorator || Hdr->AstDecl == nullptr || Hdr->AstDecl->getKind() != frontend::ast::DeclKind::Decorator)
                                                        {
                                                            return nullptr;
                                                        }
                                                        static_cast<void>(Decorators.registerDecoratorDecl(Hdr->Def, *frontend::ast::cast<frontend::ast::DecoratorDecl>(Hdr->AstDecl), Hdr->LexicalScope));
                                                        return this->Session.findDecoratorDef(DecoDef);
                                                    });

        this->Session.setPlanInvalidationCallback([this](const hir::MonomorphKey* HostKey, std::size_t Gen)
                                                  {
                                                      QueuedInstanceOutputs.erase(InstanceOutputWorkKey{HostKey, Gen});
                                                      std::erase_if(InstanceOutputWorklist, [&](const InstanceOutputWorkItem& Item)
                                                                    {
                                                                        return Item.HostKey == HostKey && Item.Generation == Gen;
                                                                    });
                                                      const auto SameInstance = [HostKey](const auto& Item)
                                                      {
                                                          return Item.InstanceKey == HostKey;
                                                      };
                                                      const auto SameKey = [HostKey](const InstantiatedDeclKey& Key)
                                                      {
                                                          return Key.Instance == HostKey;
                                                      };
                                                      std::erase_if(ExecutedValidations, SameInstance);
                                                      std::erase_if(QueuedValidations, SameInstance);
                                                      std::erase_if(ValidationWorklist, SameInstance);
                                                      std::erase_if(QueuedFunctions, SameKey);
                                                      std::erase_if(FunctionWorklist, SameInstance);
                                                      std::erase_if(QueuedStaticFields, SameKey);
                                                      std::erase_if(StaticFieldWorklist, SameInstance);
                                                  });
        InstantiatorHooks InstHooks;
        InstHooks.ExpandContainer = [this](hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey, ScopeId SubstScope, const TemplateSkeleton& Skeleton)
        {
            const bool Ok = Expander.expandInstantiatedContainer(ContainerDef, InstanceKey, SubstScope, Skeleton);
            if (Ok)
            {
                if (const ExpandedContainer* Cont = this->Session.findExpandedContainer(ContainerDef, InstanceKey))
                {
                    enqueueTemplateValidations(ContainerDef, InstanceKey);
                    for (const auto* Item : Cont->ValidationItems)
                    {
                        const auto* Target = Item->DecoratorAst ? this->Session.findLoadedDeclHeader(Item->TargetDeclDef) : nullptr;
                        if (!Target || !Target->IsTemplate)
                        {
                            enqueueValidation(Item, InstanceKey);
                        }
                    }
                }
            }
            return Ok;
        };
        InstHooks.CheckNominalInstance = [this](hir::DefId NominalDef, const hir::MonomorphKey* InstanceKey)
        {
            NominalChecker Nominals(this->Session, Types);
            const bool Ok = Nominals.checkNominalInstance(NominalDef, InstanceKey);
            if (Ok)
            {
                if (const ExpandedContainer* Cont = this->Session.findExpandedContainer(NominalDef, InstanceKey))
                {
                    for (const hir::DefId MDef : Cont->OrderedDecls)
                    {
                        const auto* MHdr = this->Session.findLoadedDeclHeader(MDef);
                        if (MHdr != nullptr && MHdr->Kind == SemDeclKind::StaticField && !MHdr->IsComptime)
                        {
                            enqueueStaticField(MDef, InstanceKey, MHdr->Origin.Source, MHdr->Origin.Span);
                        }
                    }
                }
                enqueueRequiredMethods(NominalDef, InstanceKey);
            }
            return Ok;
        };
        InstHooks.ResolveFuncSignature = [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey)
        {
            return Types.resolveFuncSignature(FuncDef, InstanceKey);
        };
        InstHooks.LowerFunctionBody = [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span)
        {
            return Checker.checkAndLowerFunctionBody(FuncDef, InstanceKey, Source, Span);
        };
        Instantiator.setHooks(std::move(InstHooks));

        Checker.setLocalFunctionHandler([this](hir::DefId Owner, const frontend::ast::FuncDecl& Function, ScopeId Scope, HygieneId Hygiene)
                                        {
                                            ExpandedContainer Local;
                                            Local.ContainerDef = Owner;
                                            Local.ContainerScope = Scope;
                                            INK_RETURN_IF(!Expander.expandLocalFunction(Local, Function, Hygiene), false);
                                            const auto Def = Local.OrderedDecls.front();
                                            const auto* Header = this->Session.findLoadedDeclHeader(Def);
                                            if (!Header->IsTemplate)
                                            {
                                                const auto Schedule = [&](hir::DefId FunctionDef)
                                                {
                                                    INK_RETURN_IF(!Types.resolveFuncSignature(FunctionDef, nullptr, Scope), false);
                                                    FunctionWorklist.push_back({FunctionDef, nullptr, 0U, nullptr, Header->Origin.Source, Header->Origin.Span});
                                                    return true;
                                                };
                                                for (const auto Original : this->Session.findLoweredOriginalImplChain(Def))
                                                {
                                                    INK_RETURN_IF(!Schedule(Original), false);
                                                }
                                                INK_RETURN_IF(!Schedule(Def), false);
                                            }
                                            for (const auto* Item : Local.ValidationItems)
                                            {
                                                enqueueValidation(Item, nullptr);
                                            }
                                            return true;
                                        });
        Checker.setLocalDeclHandler([this](hir::DefId Owner, const frontend::ast::Decl& Decl, ScopeId Scope, HygieneId Hygiene, const hir::MonomorphKey* HostInstance) -> bool
                                    {
                                        ExpandedContainer Local;
                                        Local.ContainerDef = Owner;
                                        Local.ContainerScope = Scope;
                                        Local.InstanceKey = HostInstance;
                                        INK_RETURN_IF(!Expander.expandLocalDecl(Local, Decl, Hygiene, HostInstance) || Local.OrderedDecls.empty(), false);
                                        const auto Def = Local.OrderedDecls.front();
                                        const auto* Header = this->Session.findLoadedDeclHeader(Def);
                                        INK_RETURN_IF(!Header, false);
                                        if (Header->IsTemplate)
                                        {
                                            return true;
                                        }
                                        if (Header->Kind == SemDeclKind::TypeAlias)
                                        {
                                            const hir::TypeId Resolved = Types.resolveTypeAlias(Def, HostInstance, Header->Origin.Source, Header->Origin.Span);
                                            return Resolved != this->Session.typeTable().builtinError();
                                        }
                                        if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
                                        {
                                            NominalChecker Nominals(this->Session, Types);
                                            const std::array<const SemDeclHeader*, 1> Single{Header};
                                            INK_RETURN_IF(!Nominals.checkDeclarations(Single), false);
                                            const auto NomTy = this->Session.typeTable().findNominal(Def, HostInstance);
                                            INK_RETURN_IF(!NomTy.has_value(), false);
                                            if (Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
                                            {
                                                if (const auto* Cont = this->Session.findExpandedContainer(Def, HostInstance))
                                                {
                                                    for (const hir::DefId MDef : Cont->OrderedDecls)
                                                    {
                                                        const auto* MHdr = this->Session.findLoadedDeclHeader(MDef);
                                                        if (!MHdr || MHdr->IsTemplate)
                                                        {
                                                            continue;
                                                        }
                                                        if (MHdr->Kind == SemDeclKind::Method || MHdr->Kind == SemDeclKind::Constructor || MHdr->Kind == SemDeclKind::InitHookMethod || MHdr->Kind == SemDeclKind::DeinitMethod || MHdr->Kind == SemDeclKind::ExplicitInterfaceImplMethod)
                                                        {
                                                            INK_RETURN_IF(!Types.resolveFuncSignature(MDef, HostInstance, Cont->ContainerScope), false);
                                                            if (const auto* FnDet = this->Session.findFunctionDetail(MDef, HostInstance); FnDet && FnDet->HasBody)
                                                            {
                                                                FunctionWorklist.push_back({MDef, HostInstance, 0U, nullptr, MHdr->Origin.Source, MHdr->Origin.Span});
                                                            }
                                                        }
                                                        else if (MHdr->Kind == SemDeclKind::StaticField)
                                                        {
                                                            INK_RETURN_IF(!Types.resolveGlobalDeclType(MDef, HostInstance, Cont->ContainerScope), false);
                                                            if (!MHdr->IsComptime)
                                                            {
                                                                StaticFieldWorklist.push_back({MDef, HostInstance, MHdr->Origin.Source, MHdr->Origin.Span});
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                            INK_RETURN_IF(!Nominals.checkHierarchies(Single), false);
                                            if (this->Session.typeTable().requiresTargetLayout(*NomTy))
                                            {
                                                INK_RETURN_IF(Layouts.computeLayout(*NomTy, Header->Origin.Source, Header->Origin.Span) == nullptr, false);
                                            }
                                            return true;
                                        }
                                        return false;
                                    });
        Checker.setInstantiator(&Instantiator, [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span)
                                {
                                    enqueueFunction(FuncDef, InstanceKey, Instantiator.currentDepth(), Instantiator.currentTraceNode(), Source, Span);
                                });

        this->Session.setOnDemandAttributeRegistrar([this](hir::DefId AttrDef) -> const AttributeDef*
                                                    {
                                                        if (const AttributeDef* Existing = this->Session.findAttributeDef(AttrDef))
                                                        {
                                                            return Existing;
                                                        }
                                                        const SemDeclHeader* Hdr = this->Session.findLoadedDeclHeader(AttrDef);
                                                        if (Hdr == nullptr || Hdr->Kind != SemDeclKind::Attribute || Hdr->AstDecl == nullptr || Hdr->AstDecl->getKind() != frontend::ast::DeclKind::Attribute)
                                                        {
                                                            return nullptr;
                                                        }
                                                        static_cast<void>(AttrResolver.parseCustomAttributeDecl(Hdr->Def, *frontend::ast::cast<frontend::ast::AttributeDecl>(Hdr->AstDecl), Hdr->LexicalScope));
                                                        return this->Session.findAttributeDef(AttrDef);
                                                    });

        CustomAttrHelpers.EnsureNominalAndLayout = [this](hir::TypeId RecTy, core::SourceId Src, core::SourceRange Spn) -> bool
        {
            const auto& TInfo = this->Session.typeTable().get(RecTy);
            if (TInfo.NominalDef.valid() && this->Session.layoutTable().findNominalInfo(RecTy) == nullptr)
            {
                if (TInfo.InstanceKey != nullptr)
                {
                    NominalChecker Nominals(this->Session, Types);
                    if (!Nominals.checkNominalInstance(TInfo.NominalDef, TInfo.InstanceKey))
                    {
                        return false;
                    }
                }
                else if (const SemDeclHeader* CompHdr = this->Session.findLoadedDeclHeader(TInfo.NominalDef))
                {
                    NominalChecker Nominals(this->Session, Types);
                    const std::array<const SemDeclHeader*, 1> Single{CompHdr};
                    if (!Nominals.checkDeclarations(Single))
                    {
                        return false;
                    }
                }
            }
            if (this->Session.typeTable().requiresTargetLayout(RecTy) && !this->Session.findComputedLayout(RecTy))
            {
                return Layouts.validateLayout(RecTy, Src, Spn);
            }
            return true;
        };
        CustomAttrHelpers.ResolveParameterType = [this](const frontend::ast::TypeNode* TyNode, ScopeId LookupScope)
        {
            return Types.resolveTypeNode(TyNode, LookupScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
        };
        CustomAttrHelpers.ResolveGenericAttrRecord = [this](hir::DefId AttrDefId, const frontend::ast::AttrItem& Item, ScopeId LookupScope, core::SourceId Src, bool DeferValueArgs) -> std::optional<std::pair<hir::TypeId, const hir::MonomorphKey*>>
        {
            const AttributeDef* ADef = this->Session.findAttributeDef(AttrDefId);
            if (ADef == nullptr || !ADef->CompanionRecordStructDef.valid())
            {
                return std::nullopt;
            }
            const auto LoadedSkel = this->Session.unwrapModuleLoad(this->Session.getTemplateSkeleton(ADef->CompanionRecordStructDef));
            if (!LoadedSkel || *LoadedSkel == nullptr)
            {
                return std::nullopt;
            }
            DeductionResult Deduced;
            if (Item.Path.GenericArgs.has_value())
            {
                Deduced = Instantiator.deducer().deduceExplicitOnly(**LoadedSkel, *Item.Path.GenericArgs, LookupScope, false, Src, Item.Path.Span);
            }
            else if (!DeferValueArgs)
            {
                std::vector<CallArgCandidateView> Views;
                INK_RETURN_IF(!probeMetaArguments(Item.Args, LookupScope, Src, Views), std::nullopt);
                Deduced = Instantiator.deducer().deduceOuterTypeArgs(**LoadedSkel, core::NAME_None, false, {}, Views, LookupScope, std::nullopt, Src, Item.Span);
            }
            if (!Deduced.succeeded())
            {
                return std::nullopt;
            }
            const auto* Key = Instantiator.internMonomorphKey(nullptr, ADef->CompanionRecordStructDef, Deduced.CanonicalArgs);
            const ModuleId ReqMod = this->Session.nameResolver().scope(LookupScope).OwnerModule;
            const auto Inst = Instantiator.instantiateNominalType(ADef->CompanionRecordStructDef, *Key, ReqMod, Src, Item.Span, false);
            if (!Inst.has_value())
            {
                return std::nullopt;
            }
            return std::pair{*Inst, Key};
        };
        CustomAttrHelpers.MaterializeRuntimeTag = [this](const ComptimeValue& RecordVal, hir::TypeId RecordType, core::SourceId Src, core::SourceRange Spn) -> std::optional<hir::ConstValId>
        {
            const ValueMaterializer Materializer(this->Session);
            if (!Materializer.checkTypeAdmissible(RecordType, MaterializeTargetKind::ReadonlyShared, Src, Spn))
            {
                return std::nullopt;
            }
            return Materializer.materializeToRuntimeConst(RecordVal, RecordType, MaterializeTargetKind::ReadonlyShared, Src, Spn);
        };
        CustomAttrHelpers.CheckReadonlySharedTypeAdmissible = [this](hir::TypeId Type, core::SourceId Src, core::SourceRange Spn) -> bool
        {
            return ValueMaterializer(this->Session).checkTypeAdmissible(Type, MaterializeTargetKind::ReadonlyShared, Src, Spn);
        };
        AttrResolver.setCustomAttrHelpers(std::move(CustomAttrHelpers));

        this->Session.setOnDemandTemplateSkeletonBuilder([this](hir::DefId TemplateDef) -> const TemplateSkeleton*
                                                         {
                                                             const auto EnsureOne = [this](auto&& Self, hir::DefId Def) -> const TemplateSkeleton*
                                                             {
                                                                 if (const TemplateSkeleton* Existing = this->Session.findTemplateSkeleton(Def))
                                                                 {
                                                                     return Existing;
                                                                 }
                                                                 const SemDeclHeader* Hdr = this->Session.findLoadedDeclHeader(Def);
                                                                 if (Hdr == nullptr || !Hdr->IsTemplate || Hdr->AstDecl == nullptr)
                                                                 {
                                                                     return nullptr;
                                                                 }
                                                                 if (Hdr->OwnerDef.valid() && Hdr->OwnerDef != Def)
                                                                 {
                                                                     const SemDeclHeader* OwnerHdr = this->Session.findLoadedDeclHeader(Hdr->OwnerDef);
                                                                     if (OwnerHdr != nullptr && OwnerHdr->IsTemplate)
                                                                     {
                                                                         static_cast<void>(Self(Self, Hdr->OwnerDef));
                                                                     }
                                                                 }
                                                                 return Phase1.checkTemplateDefinition(Hdr->Def, Hdr->AstDecl, Hdr->LexicalScope);
                                                             };
                                                             return EnsureOne(EnsureOne, TemplateDef);
                                                         });

        this->Session.setOnDemandNominalInstantiator([this](hir::TypeId Type, core::SourceId UseSource, core::SourceRange UseSpan)
                                                     {
                                                         if (!Type.valid() || !this->Session.typeTable().contains(Type))
                                                         {
                                                             return;
                                                         }
                                                         auto& TypeTbl = this->Session.typeTable();
                                                         if (TypeTbl.isTaskInstance(Type) || TypeTbl.isGeneratorInstance(Type, hir::GeneratorKind::Sync) || TypeTbl.isGeneratorInstance(Type, hir::GeneratorKind::Async))
                                                         {
                                                             return;
                                                         }
                                                         const auto& Info = TypeTbl.get(Type);
                                                         if (Info.Kind != hir::SemTypeKind::NominalInstance || !Info.NominalDef.valid() || Info.InstanceKey == nullptr)
                                                         {
                                                             return;
                                                         }
                                                         if (this->Session.layoutTable().findNominalInfo(Type) != nullptr && this->Session.findExpandedContainer(Info.NominalDef, Info.InstanceKey) != nullptr)
                                                         {
                                                             return;
                                                         }
                                                         const auto* NomHdr = this->Session.findLoadedDeclHeader(Info.NominalDef);
                                                         if (NomHdr == nullptr)
                                                         {
                                                             if (const auto Loaded = this->Session.unwrapModuleLoad(this->Session.getDeclHeader(Info.NominalDef)); Loaded && *Loaded != nullptr)
                                                             {
                                                                 NomHdr = *Loaded;
                                                             }
                                                         }
                                                         if (NomHdr != nullptr && NomHdr->IsTemplate && (NomHdr->AstDecl != nullptr || this->Session.getSourceModule(ModuleId{NomHdr->Def.ModuleIndex}) == nullptr || this->Session.findTemplateSkeleton(NomHdr->Def) != nullptr))
                                                         {
                                                             static_cast<void>(this->Instantiator.instantiateNominalType(Info.NominalDef, *Info.InstanceKey, ModuleId{NomHdr->Def.ModuleIndex}, UseSource, UseSpan, this->Session.diagEmitter().inSfinaeTrap()));
                                                         }
                                                     });

        this->Session.setOnDemandHostInstanceResolver([this](hir::DefId HostDeclDef, const hir::MonomorphKey* HostInstanceKey, ModuleId OwnerModule, std::span<const std::uint8_t> StableDeclKey) -> std::optional<hir::DefId>
                                                      {
                                                          if (!HostDeclDef.valid() || HostInstanceKey == nullptr || !OwnerModule.valid() || StableDeclKey.empty())
                                                          {
                                                              return std::nullopt;
                                                          }
                                                          const auto IndexAndLookup = [&]() -> std::optional<hir::DefId>
                                                          {
                                                              if (const auto Existing = this->Session.findInstantiatedDeclByStableKey(OwnerModule, StableDeclKey))
                                                              {
                                                                  return Existing;
                                                              }
                                                              static_cast<void>(TypeKeys.prepareInstantiatedStableDeclKeys(OwnerModule, HostInstanceKey));
                                                              std::optional<hir::DefId> Match;
                                                              for (const SemDeclHeader& Candidate : this->Session.declHeadersInModule(OwnerModule))
                                                              {
                                                                  if (Candidate.Origin.HostInstanceKey != HostInstanceKey)
                                                                  {
                                                                      continue;
                                                                  }
                                                                  const std::vector<std::uint8_t> KeyBytes = TypeKeys.encodeStableDeclKey(Candidate.Def);
                                                                  if (!KeyBytes.empty())
                                                                  {
                                                                      this->Session.registerInstantiatedDeclStableKey(OwnerModule, KeyBytes, Candidate.Def);
                                                                      if (!Match && std::ranges::equal(KeyBytes, StableDeclKey))
                                                                      {
                                                                          Match = Candidate.Def;
                                                                      }
                                                                  }
                                                              }
                                                              return Match;
                                                          };

                                                          if (const auto AlreadyExpanded = IndexAndLookup())
                                                          {
                                                              return AlreadyExpanded;
                                                          }

                                                          const auto LoadHeader = [this](hir::DefId Def) -> const SemDeclHeader*
                                                          {
                                                              if (const SemDeclHeader* Existing = this->Session.findLoadedDeclHeader(Def))
                                                              {
                                                                  return Existing;
                                                              }
                                                              const auto Loaded = this->Session.unwrapModuleLoad(this->Session.getDeclHeader(Def));
                                                              return Loaded ? *Loaded : nullptr;
                                                          };

                                                          const SemDeclHeader* HostHdr = LoadHeader(HostDeclDef);
                                                          if (HostHdr == nullptr)
                                                          {
                                                              return std::nullopt;
                                                          }

                                                          SfinaeSuspendGuard SuspendSfinae(this->Session.diagEmitter());
                                                          CandidateSuspendGuard SuspendCandidate(this->Session.diagEmitter());

                                                          const auto EnsureContainerInstance = [&](hir::DefId ContainerDef, const hir::MonomorphKey* ContainerKey)
                                                          {
                                                              const SemDeclHeader* ContainerHdr = LoadHeader(ContainerDef);
                                                              if (ContainerHdr == nullptr || !ContainerHdr->IsTemplate)
                                                              {
                                                                  return;
                                                              }
                                                              if (ContainerHdr->Kind == SemDeclKind::Struct || ContainerHdr->Kind == SemDeclKind::Class || ContainerHdr->Kind == SemDeclKind::Union || ContainerHdr->Kind == SemDeclKind::Enum || ContainerHdr->Kind == SemDeclKind::Interface || ContainerHdr->Kind == SemDeclKind::Attribute)
                                                              {
                                                                  static_cast<void>(this->Instantiator.instantiateNominalType(ContainerDef, *ContainerKey, ModuleId{ContainerDef.ModuleIndex}, ContainerHdr->Origin.Source, ContainerHdr->Origin.Span, false));
                                                              }
                                                              else if (ContainerHdr->Kind == SemDeclKind::Extend)
                                                              {
                                                                  static_cast<void>(this->Instantiator.instantiateExtend(ContainerDef, *ContainerKey, hir::TypeId{}, ModuleId{ContainerDef.ModuleIndex}, ContainerHdr->Origin.Source, ContainerHdr->Origin.Span, false));
                                                              }
                                                          };

                                                          std::vector<const hir::MonomorphKey*> ParentChain;
                                                          for (const hir::MonomorphKey* Cur = HostInstanceKey->ParentInstance; Cur != nullptr; Cur = Cur->ParentInstance)
                                                          {
                                                              ParentChain.push_back(Cur);
                                                          }
                                                          std::reverse(ParentChain.begin(), ParentChain.end());
                                                          for (const hir::MonomorphKey* ParentKey : ParentChain)
                                                          {
                                                              EnsureContainerInstance(ParentKey->TemplateDef, ParentKey);
                                                          }

                                                          switch (HostHdr->Kind)
                                                          {
                                                          case SemDeclKind::Struct:
                                                          case SemDeclKind::Class:
                                                          case SemDeclKind::Union:
                                                          case SemDeclKind::Enum:
                                                          case SemDeclKind::Interface:
                                                          case SemDeclKind::Attribute:
                                                              static_cast<void>(this->Instantiator.instantiateNominalType(HostDeclDef, *HostInstanceKey, ModuleId{HostDeclDef.ModuleIndex}, HostHdr->Origin.Source, HostHdr->Origin.Span, false));
                                                              break;
                                                          case SemDeclKind::Extend:
                                                              static_cast<void>(this->Instantiator.instantiateExtend(HostDeclDef, *HostInstanceKey, hir::TypeId{}, ModuleId{HostDeclDef.ModuleIndex}, HostHdr->Origin.Source, HostHdr->Origin.Span, false));
                                                              break;
                                                          case SemDeclKind::Function:
                                                          case SemDeclKind::Method:
                                                          case SemDeclKind::ExplicitInterfaceImplMethod:
                                                          case SemDeclKind::Constructor:
                                                          case SemDeclKind::InitHookMethod:
                                                          case SemDeclKind::DeinitMethod:
                                                          case SemDeclKind::Closure:
                                                              if (HostInstanceKey->TemplateDef != HostDeclDef)
                                                              {
                                                                  EnsureContainerInstance(HostInstanceKey->TemplateDef, HostInstanceKey);
                                                              }
                                                              static_cast<void>(this->Instantiator.instantiateFunction(HostDeclDef, *HostInstanceKey, ModuleId{HostDeclDef.ModuleIndex}, this->Instantiator.currentDepth(), this->Instantiator.currentTraceNode(), HostHdr->Origin.Source, HostHdr->Origin.Span));
                                                              break;
                                                          default:
                                                              break;
                                                          }

                                                          if (auto* Plan = this->Session.instanceOutputRegistry().findMutablePlan(HostInstanceKey); Plan != nullptr && !Plan->Invalidated && Plan->ExpandedBatches < Plan->OrderedBatches.size())
                                                          {
                                                              static_cast<void>(Expander.expandInstanceAuxiliaryPlan(*Plan));
                                                          }

                                                          return IndexAndLookup();
                                                      });

        this->Session.queryEngine().setInstantiatorInvalidator([this](const QueryKey& Root)
                                                               {
                                                                   Instantiator.invalidateInstanceCaches(Root);
                                                               });
        this->Session.queryEngine().setCandidateTasksHandler([this](const CandidateDiagnostics* Candidate, bool Selected)
                                                             {
                                                                 finishCandidateTasks(Candidate, Selected);
                                                             });

        ComptimeEvalHooks Hooks;
        Hooks.DemandFunctionBody = DemandLoweredBody;
        Hooks.DemandComptimeConst = [this](hir::DefId ConstDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span) -> std::optional<hir::ConstValId>
        {
            if (!this->Session.findComptimeConstVal(ConstDef, InstanceKey))
            {
                static_cast<void>(Checker.evalComptimeConstDecl(ConstDef, Source, Span, InstanceKey));
            }
            return this->Session.findComptimeConstVal(ConstDef, InstanceKey);
        };
        Hooks.IsStaticGlobalSource = [this](hir::DefId Def, const hir::MonomorphKey* Instance)
        {
            return Checker.isStaticGlobalSource(Def, Instance);
        };
        Hooks.QueryProtocol = [this](ProtocolOpKind Op, hir::TypeId Type, ModuleId From, ModuleId TemplateDef, core::SourceId Source, core::SourceRange Span)
        {
            return Checker.queryProtocol(Op, Type, From, TemplateDef, Source, Span);
        };
        Hooks.BuildReflectTypeInfo = [this](hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span) -> ExpansionResult<ComptimeValue>
        {
            if (this->Session.typeTable().requiresTargetLayout(TargetType) && !this->Session.findComputedLayout(TargetType))
            {
                static_cast<void>(Layouts.computeLayout(TargetType, Source, Span));
            }
            return ComptimeReflectBuilder(this->Session, this->Types).buildTypeInfo(TargetType, Source, Span);
        };
        Hooks.BuildDeclShape = [this](hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span) -> ExpansionResult<ComptimeValue>
        {
            return ComptimeReflectBuilder(this->Session, this->Types).buildDeclShape(TargetType, Source, Span);
        };
        Hooks.EvalQuote = [this](const hir::HirEvalQuoteExpr& Quote, const std::function<ExpansionResult<ComptimeValue>(std::size_t)>& EvalArg, const QuoteSliceReader& ReadSlice, core::SourceId Src, core::SourceRange Spn) -> ExpansionResult<ComptimeValue>
        {
            QuoteSpliceEngine Engine(this->Session, &Evaluator);
            std::vector<CodeSubstitutionSlot> Slots = Engine.prepareQuoteSlots(Quote.QuoteTemplateId);
            if (Slots.size() != Quote.OrderedArgs.size())
            {
                Slots.resize(Quote.OrderedArgs.size());
                for (std::size_t I = 0U; I < Quote.OrderedArgs.size(); ++I)
                {
                    Slots[I].SlotIndex = static_cast<std::uint32_t>(I);
                    Slots[I].IsDynamicIdent = Quote.OrderedArgs[I].IsDynamicIdent;
                }
            }
            for (std::size_t I = 0U; I < Quote.OrderedArgs.size(); ++I)
            {
                auto Val = EvalArg(I);
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                auto Cap = Engine.captureQuoteArg(Slots[I], *Val, ReadSlice, Src, Spn);
                if (!Cap)
                {
                    return std::unexpected(std::move(Cap.error()));
                }
            }
            auto FragId = Engine.evaluateQuoteTemplate(Quote.QuoteTemplateId, Slots, Src, Spn);
            if (!FragId)
            {
                return std::unexpected(std::move(FragId.error()));
            }
            return ComptimeValue::makeCodeFragment(Quote.type(), FragId->Index);
        };
        Hooks.ConstructMetaType = [this](const hir::HirConstructMetaTypeExpr& Meta, std::span<const ComptimeValue> Operands, core::SourceId Src, core::SourceRange Spn) -> ExpansionResult<hir::TypeId>
        {
            auto& Table = this->Session.typeTable();
            const auto FailOp = [&](std::string_view Msg) -> ExpansionResult<hir::TypeId>
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Spn, std::string(Msg)).source(Src).build());
            };
            switch (Meta.ConstructKind)
            {
            case hir::MetaTypeConstructKind::Pointer:
                {
                    if (Operands.size() != 1U || Operands[0].Kind != ComptimeValueKind::MetaType)
                    {
                        return FailOp("pointer meta-type requires one type operand");
                    }
                    const hir::TypeId Elem = Operands[0].metaTypeValue();
                    if (Table.get(Elem).Kind == hir::SemTypeKind::Reference || Table.get(Elem).Kind == hir::SemTypeKind::Void)
                    {
                        return FailOp("cannot form pointer to void or reference type");
                    }
                    return Table.internPointer(Elem, Meta.Qual);
                }
            case hir::MetaTypeConstructKind::Reference:
                {
                    if (Operands.size() != 1U || Operands[0].Kind != ComptimeValueKind::MetaType)
                    {
                        return FailOp("reference meta-type requires one type operand");
                    }
                    const hir::TypeId Elem = Operands[0].metaTypeValue();
                    if (Table.get(Elem).Kind == hir::SemTypeKind::Reference || Table.get(Elem).Kind == hir::SemTypeKind::Void)
                    {
                        return FailOp("cannot form reference to void or reference type");
                    }
                    return Table.internReference(Elem, Meta.Qual);
                }
            case hir::MetaTypeConstructKind::Slice:
                {
                    if (Operands.size() != 1U || Operands[0].Kind != ComptimeValueKind::MetaType)
                    {
                        return FailOp("slice meta-type requires one type operand");
                    }
                    const hir::TypeId Elem = Operands[0].metaTypeValue();
                    if (Table.get(Elem).Kind == hir::SemTypeKind::Reference || Table.get(Elem).Kind == hir::SemTypeKind::Void || hir::hasTypeFlag(Table.get(Elem).Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi))
                    {
                        return FailOp("invalid slice element type");
                    }
                    return Table.internSlice(Elem, Meta.Qual);
                }
            case hir::MetaTypeConstructKind::Array:
                {
                    if (Operands.size() != 2U || Operands[0].Kind != ComptimeValueKind::MetaType || (Operands[1].Kind != ComptimeValueKind::UnsignedInt && Operands[1].Kind != ComptimeValueKind::SignedInt))
                    {
                        return FailOp("array meta-type requires (type, length)");
                    }
                    const hir::TypeId Elem = Operands[0].metaTypeValue();
                    if (Table.get(Elem).Kind == hir::SemTypeKind::Reference || Table.get(Elem).Kind == hir::SemTypeKind::Void || hir::hasTypeFlag(Table.get(Elem).Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi))
                    {
                        return FailOp("invalid array element type");
                    }
                    if (Operands[1].Kind == ComptimeValueKind::SignedInt && Operands[1].intValue().isNegative())
                    {
                        return FailOp("array length cannot be negative");
                    }
                    const auto Count = Operands[1].intValue().tryGetUInt64();
                    if (!Count.has_value())
                    {
                        return FailOp("array length exceeds host limit");
                    }
                    return Table.internArray(Elem, *Count);
                }
            case hir::MetaTypeConstructKind::Tuple:
                {
                    std::vector<hir::TypeId> Elems;
                    Elems.reserve(Operands.size());
                    for (const auto& Op : Operands)
                    {
                        if (Op.Kind != ComptimeValueKind::MetaType)
                        {
                            return FailOp("tuple meta-type operands must be types");
                        }
                        const hir::TypeId Elem = Op.metaTypeValue();
                        if (Table.get(Elem).Kind == hir::SemTypeKind::Void || hir::hasTypeFlag(Table.get(Elem).Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi))
                        {
                            return FailOp("invalid tuple element type");
                        }
                        Elems.push_back(Elem);
                    }
                    return Table.internTuple(Elems);
                }
            case hir::MetaTypeConstructKind::Function:
                {
                    if (Operands.empty())
                    {
                        return FailOp("function meta-type requires return type operand");
                    }
                    std::vector<hir::SemFuncParam> Params;
                    Params.reserve(Operands.size() - 1U);
                    for (std::size_t I = 0U; I + 1U < Operands.size(); ++I)
                    {
                        if (Operands[I].Kind != ComptimeValueKind::MetaType)
                        {
                            return FailOp("function parameter meta-type must be a type");
                        }
                        Params.push_back(hir::SemFuncParam{Operands[I].metaTypeValue()});
                    }
                    if (Operands.back().Kind != ComptimeValueKind::MetaType)
                    {
                        return FailOp("function return meta-type must be a type");
                    }
                    hir::SemFuncSig Sig;
                    Sig.Abi = Meta.FuncAbi;
                    Sig.Spelling = Meta.FuncSpelling;
                    Sig.IsCVariadic = Meta.IsCVariadic;
                    Sig.Params = Params;
                    Sig.ReturnType = Operands.back().metaTypeValue();
                    return Table.internFunc(Sig);
                }
            case hir::MetaTypeConstructKind::CodeFragment:
                return Table.builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);
            case hir::MetaTypeConstructKind::NominalOrAliasInstance:
                {
                    const SemDeclHeader* Hdr = this->Session.findLoadedDeclHeader(Meta.TemplateDef);
                    const auto LoadedSkel = this->Session.unwrapModuleLoad(this->Session.getTemplateSkeleton(Meta.TemplateDef));
                    if (!Hdr || !LoadedSkel || !*LoadedSkel)
                    {
                        return FailOp("missing template declaration for meta-type construction");
                    }
                    std::vector<hir::GenericArg> CanonArgs;
                    CanonArgs.reserve(Operands.size());
                    for (const auto& Op : Operands)
                    {
                        if (Op.Kind == ComptimeValueKind::MetaType)
                        {
                            CanonArgs.push_back(hir::GenericArg::makeType(Op.metaTypeValue()));
                        }
                        else
                        {
                            const auto Interned = this->Session.constValPool().internValueArgument(Table, Op);
                            if (!Interned.has_value())
                            {
                                return FailOp("invalid generic value argument for meta-type construction");
                            }
                            CanonArgs.push_back(*Interned);
                        }
                    }
                    const auto* Key = Instantiator.internMonomorphKey(nullptr, Meta.TemplateDef, CanonArgs);
                    const ModuleId ReqMod{Meta.TemplateDef.ModuleIndex};
                    auto Inst = Hdr->Kind == SemDeclKind::TypeAlias ? Instantiator.instantiateTypeAlias(Meta.TemplateDef, *Key, ReqMod, Src, Spn, false) : Instantiator.instantiateNominalType(Meta.TemplateDef, *Key, ReqMod, Src, Spn, false);
                    if (!Inst.has_value())
                    {
                        return std::unexpected(std::move(Inst.error()));
                    }
                    return *Inst;
                }
            }
            return FailOp("unsupported meta-type construction");
        };
        Evaluator.setHooks(std::move(Hooks));
    }

    PhaseServices::~PhaseServices()
    {
        std::erase(Session.Drivers, &Callbacks);
    }

    bool PhaseServices::probeMetaArguments(const std::optional<std::span<const frontend::ast::Argument>>& Args, ScopeId LookupScope, core::SourceId Source, std::vector<CallArgCandidateView>& Views)
    {
        INK_RETURN_IF(!Args, true);
        Views.reserve(Args->size());
        for (const auto& Arg : *Args)
        {
            CallArgCandidateView View;
            if (Arg.Label && Arg.Label->isIdentifier())
            {
                View.Label = Arg.Label->identifier();
            }
            View.RawExpr = Arg.Value;
            View.Span = Arg.Span;
            // Deduction needs only the type. Evaluate each argument
            // once after binding it to the concrete parameter.
            INK_RETURN_IF(!Arg.Value, false);
            View.Type = Checker.checkDefinitionExpression(Arg.Value, LookupScope, Source, {});
            INK_RETURN_IF(!View.Type.valid() || View.Type == Session.typeTable().builtinError(), false);
            Views.push_back(View);
        }
        return true;
    }

    void PhaseServices::enqueueRequiredMethods(hir::DefId NominalDef, const hir::MonomorphKey* InstanceKey)
    {
        const auto InstTy = Session.typeTable().findNominal(NominalDef, InstanceKey);
        INK_RETURN_IF(!InstTy || hir::hasTypeFlag(Session.typeTable().get(*InstTy).Flags, hir::TypeFlags::IsComptimeOnly | hir::TypeFlags::IsInterface));
        if (const auto* Info = Session.layoutTable().findNominalInfo(*InstTy))
        {
            const auto EnqueueMethod = [&](hir::ResolvedMethodRef Method)
            {
                if (Method.valid() && Method.InstanceKey != nullptr)
                {
                    const auto* MHdr = Session.findLoadedDeclHeader(Method.MethodDef);
                    const core::SourceId Src = MHdr ? MHdr->Origin.Source : core::SourceId{};
                    const core::SourceRange Spn = MHdr ? MHdr->Origin.Span : core::SourceRange{};
                    enqueueFunction(Method.MethodDef, Method.InstanceKey, Instantiator.currentDepth(), Instantiator.currentTraceNode(), Src, Spn);
                }
            };
            EnqueueMethod(Info->LayerDeinit);
            EnqueueMethod(Info->DropInPlace);
            EnqueueMethod(Info->CopyCtor);
            EnqueueMethod(Info->CopyAssign);
            EnqueueMethod(Info->MoveAssign);
            for (const auto Hook : Info->CompleteInitHookChain)
            {
                EnqueueMethod(Hook);
            }
            if (const auto* Hierarchy = Session.findNominalHierarchy(*InstTy))
            {
                for (const auto Method : Hierarchy->MethodSlots)
                {
                    EnqueueMethod(Method);
                }
                for (const auto Interface : Hierarchy->AllInterfaces)
                {
                    const auto It = Hierarchy->InterfaceBindings.find(Interface);
                    if (It != Hierarchy->InterfaceBindings.end())
                    {
                        for (const auto& Binding : It->second)
                        {
                            EnqueueMethod(Binding.BoundImpl);
                        }
                    }
                }
            }
        }
    }

    void PhaseServices::enqueueFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace, core::SourceId Source, core::SourceRange Span)
    {
        if (InstanceKey == nullptr)
        {
            return;
        }
        if (const auto* Cand = Session.diagEmitter().currentCandidate())
        {
            CandidateTasks[Cand].Functions.push_back({FuncDef, InstanceKey, BaseDepth, BaseTrace, Source, Span});
            return;
        }
        const InstantiatedDeclKey Key{FuncDef, InstanceKey};
        if (QueuedFunctions.insert(Key).second)
        {
            enqueueTemplateValidations(FuncDef, InstanceKey);
            FunctionWorklist.push_back({FuncDef, InstanceKey, BaseDepth, BaseTrace, Source, Span});
        }
    }

    void PhaseServices::enqueueStaticField(hir::DefId FieldDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span)
    {
        if (InstanceKey == nullptr)
        {
            return;
        }
        if (const auto* Cand = Session.diagEmitter().currentCandidate())
        {
            CandidateTasks[Cand].StaticFields.push_back({FieldDef, InstanceKey, Source, Span});
            return;
        }
        const InstantiatedDeclKey Key{FieldDef, InstanceKey};
        if (QueuedStaticFields.insert(Key).second)
        {
            StaticFieldWorklist.push_back({FieldDef, InstanceKey, Source, Span});
        }
    }

    void PhaseServices::enqueueTemplateValidations(hir::DefId Def, const hir::MonomorphKey* InstanceKey)
    {
        if (const auto* Header = Session.findLoadedDeclHeader(Def); Header && InstanceKey)
        {
            for (const auto* Item : Header->TemplateValidations)
            {
                enqueueValidation(Item, InstanceKey);
            }
        }
    }

    void PhaseServices::enqueueValidation(const StaticValidationItem* Item, const hir::MonomorphKey* InstanceKey)
    {
        if (Item == nullptr)
        {
            return;
        }
        if (const auto* Cand = Session.diagEmitter().currentCandidate())
        {
            CandidateTasks[Cand].Validations.push_back({Item, InstanceKey});
            return;
        }
        const Phase4ValidationKey Key{Item, InstanceKey};
        if (QueuedValidations.insert(Key).second)
        {
            ValidationWorklist.push_back({Item, InstanceKey});
        }
    }

    void PhaseServices::enqueueInstanceOutput(const hir::MonomorphKey* HostKey, std::size_t Generation, ModuleId RequestorModule)
    {
        if (HostKey == nullptr || Generation == 0U)
        {
            return;
        }
        if (const auto* Cand = Session.diagEmitter().currentCandidate())
        {
            CandidateTasks[Cand].InstanceOutputs.push_back({HostKey, Generation, RequestorModule});
            return;
        }
        const InstanceOutputWorkKey Key{HostKey, Generation};
        if (QueuedInstanceOutputs.insert(Key).second)
        {
            InstanceOutputWorklist.push_back({HostKey, Generation, RequestorModule});
        }
    }

    void PhaseServices::finishCandidateTasks(const CandidateDiagnostics* Candidate, bool Selected)
    {
        const auto Node = CandidateTasks.extract(Candidate);
        if (Node.empty() || !Selected)
        {
            return;
        }
        const auto& Staged = Node.mapped();
        for (const auto& Item : Staged.Functions)
        {
            enqueueFunction(Item.FuncDef, Item.InstanceKey, Item.BaseDepth, Item.BaseTrace, Item.UseSource, Item.UseSpan);
        }
        for (const auto& Item : Staged.StaticFields)
        {
            enqueueStaticField(Item.FieldDef, Item.InstanceKey, Item.UseSource, Item.UseSpan);
        }
        for (const auto& Item : Staged.Validations)
        {
            enqueueValidation(Item.Item, Item.InstanceKey);
        }
        for (const auto& Item : Staged.InstanceOutputs)
        {
            enqueueInstanceOutput(Item.HostKey, Item.Generation, Item.RequestorModule);
        }
    }

    hir::TypeId PhaseServices::instantiateGenericTypeFromArgs(hir::DefId TargetDef, std::span<const frontend::ast::GenericArg> Args, ScopeId Scope, core::SourceId Source, core::SourceRange Span, bool IsSfinae)
    {
        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(TargetDef);
        const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(TargetDef));
        if (!Hdr || !LoadedSkel || !*LoadedSkel)
        {
            return Session.typeTable().builtinError();
        }
        auto Deduced = Instantiator.deducer().deduceExplicitOnly(**LoadedSkel, Args, Scope, IsSfinae, Source, Span);
        if (!Deduced.succeeded())
        {
            return Session.typeTable().builtinError();
        }
        const auto* Key = Instantiator.internMonomorphKey(nullptr, TargetDef, Deduced.CanonicalArgs);
        const ModuleId ReqMod = Session.nameResolver().scope(Scope).OwnerModule;
        const auto Inst = Hdr->Kind == SemDeclKind::TypeAlias ? Instantiator.instantiateTypeAlias(TargetDef, *Key, ReqMod, Source, Span, IsSfinae) : Instantiator.instantiateNominalType(TargetDef, *Key, ReqMod, Source, Span, IsSfinae);
        return Inst.has_value() ? *Inst : Session.typeTable().builtinError();
    }
} // namespace ink::sema
