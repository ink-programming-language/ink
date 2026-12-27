#ifndef INK_LIB_SEMA_DRIVER_PHASE_SERVICES_H
#define INK_LIB_SEMA_DRIVER_PHASE_SERVICES_H

#include "ink/sema/check/type_checker.h"
#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/expand/decorator_engine.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/generics/pack_expander.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/generics/template_phase1.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/reflect/comptime_reflect_builder.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/types/nominal_checker.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/types/type_resolver.h"

#include <deque>
#include <unordered_set>

namespace ink::sema
{
    struct MonomorphWorkItem
    {
            hir::DefId FuncDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::uint32_t BaseDepth = 0;
            const InstantiationTraceNode* BaseTrace = nullptr;
            core::SourceId UseSource;
            core::SourceRange UseSpan;
    };

    struct GenericStaticFieldWorkItem
    {
            hir::DefId FieldDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            core::SourceId UseSource;
            core::SourceRange UseSpan;
    };

    struct StaticValidationWorkItem
    {
            const StaticValidationItem* Item = nullptr;
            const hir::MonomorphKey* InstanceKey = nullptr;
    };

    struct InstanceOutputWorkItem
    {
            const hir::MonomorphKey* HostKey = nullptr;
            std::size_t Generation = 0;
            ModuleId RequestorModule;
    };

    struct InstanceOutputWorkKey
    {
            const hir::MonomorphKey* HostKey = nullptr;
            std::size_t Generation = 0;

            bool operator==(const InstanceOutputWorkKey&) const noexcept = default;
    };

    struct InstanceOutputWorkKeyHash
    {
            std::size_t operator()(const InstanceOutputWorkKey& Key) const noexcept
            {
                std::size_t H = std::hash<const void*>{}(Key.HostKey);
                H ^= std::hash<std::size_t>{}(Key.Generation) + 0x9E3779B97F4A7C15ULL + (H << 6U) + (H >> 2U);
                return H;
            }
    };

    struct Phase4ValidationKey
    {
            const StaticValidationItem* Item = nullptr;
            const hir::MonomorphKey* InstanceKey = nullptr;

            bool operator==(const Phase4ValidationKey&) const noexcept = default;
    };

    struct Phase4ValidationKeyHash
    {
            std::size_t operator()(const Phase4ValidationKey& Key) const noexcept
            {
                std::size_t H = std::hash<const void*>{}(Key.Item);
                H ^= std::hash<const void*>{}(Key.InstanceKey) + 0x9E3779B97F4A7C15ULL + (H << 6U) + (H >> 2U);
                return H;
            }
    };

    // One stable owner per driver. Only attribute arguments re-enter expression
    // checking, through a restricted evaluator bound after all services exist.
    struct PhaseServices final
    {
            explicit PhaseServices(SemaSession& Session)
                : Session(Session),
                  AttrResolver(Session, [this](const frontend::ast::Expr* Expr, hir::TypeId Expected, ScopeId Scope, core::SourceId Source)
                               {
                                   return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::AttributeArgument);
                               },
                               [this](const frontend::ast::Expr* Expr, ScopeId Scope)
                               {
                                   return Types.resolveTypeExpr(Expr, Scope, {}, TypePositionKind::GeneralTypeExpr);
                               })
            {
                Expander.setServices(&Services);
                Expander.setDecoratorEngine(&Decorators);

                DecoratorEngineHooks DecoHooks;
                DecoHooks.ResolveType = [this](const frontend::ast::TypeNode* TyNode, ScopeId LookupScope, bool Comptime)
                {
                    return Types.resolveTypeNode(TyNode, LookupScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, Comptime);
                };
                DecoHooks.EvalConstant = [this](const frontend::ast::Expr* Expr, std::optional<hir::TypeId> Expected, ScopeId Scope, core::SourceId Source)
                {
                    return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::General);
                };
                DecoHooks.LowerDecoratorBody = [this](hir::DefId DecoDef, const hir::MonomorphKey* DecoInst, core::SourceId Src, core::SourceRange Spn) -> const hir::HirFuncBody*
                {
                    CandidateSuspendGuard Suspend(this->Session.diagEmitter());
                    if (DecoInst != nullptr)
                    {
                        auto Inst = Instantiator.instantiateFunction(DecoDef, *DecoInst, ModuleId{DecoDef.ModuleIndex}, Instantiator.currentDepth(), Instantiator.currentTraceNode(), Src, Spn);
                        return Inst.has_value() ? *Inst : nullptr;
                    }
                    return Checker.checkAndLowerFunctionBody(DecoDef, nullptr, Src, Spn);
                };
                DecoHooks.InvokeDecoratorBody = [this](const hir::HirFuncBody* Body, std::span<const ComptimeValue> Args, core::SourceId Src, core::SourceRange Spn, ComptimeValue* OutResult) -> bool
                {
                    auto Res = Evaluator.invokeDecoratorFunction(Body, Args, Src, Spn);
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
                    DeductionResult Deduced;
                    if (Deco.Path.GenericArgs.has_value())
                    {
                        Deduced = Instantiator.deducer().deduceExplicitOnly(**LoadedSkel, *Deco.Path.GenericArgs, LookupScope, false, Src, Deco.Path.Span);
                    }
                    if (!Deduced.succeeded())
                    {
                        return nullptr;
                    }
                    return Instantiator.internMonomorphKey(nullptr, DecoDef, Deduced.CanonicalArgs);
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
                    ComptimeReflectBuilder Builder(this->Session);
                    const auto& Items = this->Session.wellKnownItems();
                    auto& TypeTbl = this->Session.typeTable();
                    const auto LookupWK = [&](WellKnownItemKind WK) -> hir::TypeId
                    {
                        const auto D = Items.tryGet(WK);
                        return D ? TypeTbl.findNominal(*D).value_or(TypeTbl.internNominal(*D, hir::TypeFlags::None)) : hir::TypeId{};
                    };
                    if (Role == DecoratorRoleKind::Wrap)
                    {
                        if (WrapFnAst == nullptr)
                        {
                            return false;
                        }
                        OutArg = Builder.buildWrapFuncInfo(TargetDecl, WrapOrigDef, ActiveHostInstance, *WrapFnAst);
                        return true;
                    }
                    if (FirstParamType == LookupWK(WellKnownItemKind::TypeDeclInfoStruct))
                    {
                        std::optional<hir::TypeId> ResTy;
                        if (!TargetHdr->IsTemplate || ActiveHostInstance != nullptr)
                        {
                            ResTy = TypeTbl.findNominal(TargetDecl, ActiveHostInstance);
                        }
                        OutArg = Builder.buildTypeDeclInfoFromView(*View, ResTy);
                        return true;
                    }
                    if (FirstParamType == LookupWK(WellKnownItemKind::FuncDeclInfoStruct))
                    {
                        OutArg = Builder.buildFuncDeclInfo(TargetDecl, ActiveHostInstance, ViewId);
                        return true;
                    }
                    if (FirstParamType == LookupWK(WellKnownItemKind::FieldDeclInfoStruct))
                    {
                        OutArg = Builder.buildFieldDeclInfo(TargetDecl, ActiveHostInstance, ViewId);
                        return true;
                    }
                    if (FirstParamType == LookupWK(WellKnownItemKind::VarDeclInfoStruct))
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
                    ComptimeReflectBuilder Builder(this->Session);
                    const auto& Items = this->Session.wellKnownItems();
                    auto& TypeTbl = this->Session.typeTable();
                    const auto LookupWK = [&](WellKnownItemKind WK) -> hir::TypeId
                    {
                        const auto D = Items.tryGet(WK);
                        return D ? TypeTbl.findNominal(*D).value_or(TypeTbl.internNominal(*D, hir::TypeFlags::None)) : hir::TypeId{};
                    };
                    if (FirstParamType == LookupWK(WellKnownItemKind::TypeInfoStruct))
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
                    if (FirstParamType == LookupWK(WellKnownItemKind::FuncInfoStruct))
                    {
                        OutArg = Builder.buildFuncInfo(TargetDecl, ActiveInstance);
                        return true;
                    }
                    if (FirstParamType == LookupWK(WellKnownItemKind::FieldInfoStruct))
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
                                                              std::erase_if(ExecutedValidations, [&](const Phase4ValidationKey& Key)
                                                                            {
                                                                                return Key.InstanceKey == HostKey;
                                                                            });
                                                          });
                InstantiatorHooks InstHooks;
                InstHooks.ExpandContainer = [this](hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey, ScopeId SubstScope, const TemplateSkeleton& Skeleton)
                {
                    const bool Ok = Expander.expandInstantiatedContainer(ContainerDef, InstanceKey, SubstScope, Skeleton);
                    if (Ok)
                    {
                        if (const ExpandedContainer* Cont = this->Session.findExpandedContainer(ContainerDef, InstanceKey))
                        {
                            for (const StaticValidationItem* ValItem : Cont->ValidationItems)
                            {
                                enqueueValidation(ValItem, InstanceKey);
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
                        if (const auto InstTy = this->Session.typeTable().findNominal(NominalDef, InstanceKey))
                        {
                            if (!hir::hasTypeFlag(this->Session.typeTable().get(*InstTy).Flags, hir::TypeFlags::IsComptimeOnly))
                            {
                                if (const auto* Info = this->Session.layoutTable().findNominalInfo(*InstTy))
                                {
                                    const auto EnqueueLifecycle = [&](hir::ResolvedMethodRef Method)
                                    {
                                        if (Method.valid() && Method.InstanceKey != nullptr)
                                        {
                                            const auto* MHdr = this->Session.findLoadedDeclHeader(Method.MethodDef);
                                            const core::SourceId Src = MHdr ? MHdr->Origin.Source : core::SourceId{};
                                            const core::SourceRange Spn = MHdr ? MHdr->Origin.Span : core::SourceRange{};
                                            enqueueFunction(Method.MethodDef, Method.InstanceKey, Instantiator.currentDepth(), Instantiator.currentTraceNode(), Src, Spn);
                                        }
                                    };
                                    EnqueueLifecycle(Info->LayerDeinit);
                                    EnqueueLifecycle(Info->DropInPlace);
                                    EnqueueLifecycle(Info->CopyCtor);
                                    EnqueueLifecycle(Info->CopyAssign);
                                    EnqueueLifecycle(Info->MoveAssign);
                                    for (const auto Hook : Info->CompleteInitHookChain)
                                    {
                                        EnqueueLifecycle(Hook);
                                    }
                                }
                            }
                        }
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
                InstHooks.EnqueueFunctionWork = [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace, core::SourceId Source, core::SourceRange Span)
                {
                    enqueueFunction(FuncDef, InstanceKey, BaseDepth, BaseTrace, Source, Span);
                };
                InstHooks.EnqueueStaticFieldWork = [this](hir::DefId FieldDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span)
                {
                    enqueueStaticField(FieldDef, InstanceKey, Source, Span);
                };
                Instantiator.setHooks(std::move(InstHooks));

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

                CustomAttrHelperCallbacks CustomAttrHelpers;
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
                CustomAttrHelpers.IsReferenceTypeSyntax = [this](const frontend::ast::TypeNode* TyNode, ScopeId LookupScope) -> bool
                {
                    const hir::TypeId Ty = Types.resolveTypeNode(TyNode, LookupScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
                    return Ty.valid() && Ty != this->Session.typeTable().builtinError() && this->Session.typeTable().get(Ty).Kind == hir::SemTypeKind::Reference;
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
                        if (Item.Args.has_value())
                        {
                            Views.reserve(Item.Args->size());
                            for (const auto& Arg : *Item.Args)
                            {
                                CallArgCandidateView View;
                                if (Arg.Label && Arg.Label->isIdentifier())
                                {
                                    View.Label = Arg.Label->identifier();
                                }
                                View.RawExpr = Arg.Value;
                                View.Span = Arg.Span;
                                const auto ProbedVal = Checker.evalConstantExpr(Arg.Value, std::nullopt, LookupScope, Src, true);
                                if (!ProbedVal)
                                {
                                    return std::nullopt;
                                }
                                View.Type = this->Session.constValPool().get(*ProbedVal).Type;
                                View.Category = hir::PlaceCategory::Rvalue;
                                Views.push_back(View);
                            }
                        }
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

                this->Session.queryEngine().setInstantiatorInvalidator([this](const QueryKey& Root)
                                                                       {
                                                                           Instantiator.invalidateInstanceCaches(Root);
                                                                       });

                ComptimeEvalHooks Hooks;
                Hooks.DemandFunctionBody = [this](hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span) -> const hir::HirFuncBody*
                {
                    CandidateSuspendGuard SuspendCandidate(this->Session.diagEmitter());
                    if (InstanceKey != nullptr)
                    {
                        auto Inst = Instantiator.instantiateFunction(FuncDef, *InstanceKey, ModuleId{FuncDef.ModuleIndex}, Instantiator.currentDepth(), Instantiator.currentTraceNode(), Source, Span);
                        return Inst.has_value() ? *Inst : nullptr;
                    }
                    return Checker.checkAndLowerFunctionBody(FuncDef, nullptr, Source, Span);
                };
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
                    return ComptimeReflectBuilder(this->Session).buildTypeInfo(TargetType, Source, Span);
                };
                Hooks.BuildDeclShape = [this](hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span) -> ExpansionResult<ComptimeValue>
                {
                    return ComptimeReflectBuilder(this->Session).buildDeclShape(TargetType, Source, Span);
                };
                Hooks.EvalQuote = [this](const hir::HirEvalQuoteExpr& Quote, const std::function<ExpansionResult<ComptimeValue>(std::size_t)>& EvalArg, const QuoteSliceReader& ReadSlice, core::SourceId Src, core::SourceRange Spn) -> ExpansionResult<ComptimeValue>
                {
                    QuoteSpliceEngine Engine(this->Session);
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
                Evaluator.setHooks(std::move(Hooks));
            }

            void enqueueFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace, core::SourceId Source, core::SourceRange Span)
            {
                if (InstanceKey == nullptr)
                {
                    return;
                }
                const InstantiatedDeclKey Key{FuncDef, InstanceKey};
                if (QueuedFunctions.insert(Key).second)
                {
                    FunctionWorklist.push_back({FuncDef, InstanceKey, BaseDepth, BaseTrace, Source, Span});
                }
            }

            void enqueueStaticField(hir::DefId FieldDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span)
            {
                if (InstanceKey == nullptr)
                {
                    return;
                }
                const InstantiatedDeclKey Key{FieldDef, InstanceKey};
                if (QueuedStaticFields.insert(Key).second)
                {
                    StaticFieldWorklist.push_back({FieldDef, InstanceKey, Source, Span});
                }
            }

            void enqueueValidation(const StaticValidationItem* Item, const hir::MonomorphKey* InstanceKey)
            {
                if (Item == nullptr)
                {
                    return;
                }
                const Phase4ValidationKey Key{Item, InstanceKey};
                if (QueuedValidations.insert(Key).second)
                {
                    ValidationWorklist.push_back({Item, InstanceKey});
                }
            }

            void enqueueInstanceOutput(const hir::MonomorphKey* HostKey, std::size_t Generation, ModuleId RequestorModule)
            {
                if (HostKey == nullptr || Generation == 0U)
                {
                    return;
                }
                const InstanceOutputWorkKey Key{HostKey, Generation};
                if (QueuedInstanceOutputs.insert(Key).second)
                {
                    InstanceOutputWorklist.push_back({HostKey, Generation, RequestorModule});
                }
            }

            hir::TypeId instantiateGenericTypeFromArgs(hir::DefId TargetDef, std::span<const frontend::ast::GenericArg> Args, ScopeId Scope, core::SourceId Source, core::SourceRange Span, bool IsSfinae)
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

            PhaseServices(const PhaseServices&) = delete;
            PhaseServices& operator=(const PhaseServices&) = delete;

            SemaSession& Session;
            BuiltinAttrDecoder AttrDecoder{Session};
            LayoutCalculator Layouts{Session};
            FfiValidator Ffi{Session};
            AttributeResolver AttrResolver;
            DecoratorEngine Decorators{Session};
            DeclExpander Expander{Session, AttrResolver, AttrDecoder};
            const SemaServices Services{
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
                    return QuoteSpliceEngine(this->Session).spliceFragment(FragId, Kind, SiteHyg, Mod, DollarOrd, Src, Spn);
                },
                [this](hir::ConstValId SeqValId, frontend::ast::CodeSlotKind Kind, HygieneId SiteHyg, ModuleId Mod, std::uint32_t DollarOrd, core::SourceId Src, core::SourceRange Spn) -> std::expected<std::vector<SplicedCodeSlot>, core::Diagnostic>
                {
                    return QuoteSpliceEngine(this->Session).spliceSequence(this->Session.constValPool().get(SeqValId), Kind, SiteHyg, Mod, DollarOrd, Src, Spn);
                },
                [this](hir::ConstValId ValId, bool AllowReflect, HygieneId SiteHyg, core::SourceId Src, core::SourceRange Spn) -> std::expected<ResolvedDynamicIdent, core::Diagnostic>
                {
                    return QuoteSpliceEngine(this->Session).resolveDynamicIdentValue(this->Session.constValPool().get(ValId), AllowReflect, SiteHyg, Src, Spn);
                },
            };
            TypeResolver Types{Session, Services, Ffi, Layouts};
            TemplatePhase1Checker Phase1{Session, Types, Services};
            TemplateInstantiator Instantiator{Session, Types, Layouts, Services};
            OverloadCoexistenceChecker OverloadChecker{Session};
            VisibilityChecker Visibility{Session};
            TypeKeyEncoder TypeKeys{Session};
            SymbolMangler Mangler{Session, TypeKeys};
            ComptimeEvaluator Evaluator{Session};
            TypeChecker Checker{Session, Types, Layouts, Ffi, AttrResolver, &Evaluator};
            std::deque<MonomorphWorkItem> FunctionWorklist;
            std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> QueuedFunctions;
            std::deque<GenericStaticFieldWorkItem> StaticFieldWorklist;
            std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> QueuedStaticFields;
            std::deque<StaticValidationWorkItem> ValidationWorklist;
            std::unordered_set<Phase4ValidationKey, Phase4ValidationKeyHash> QueuedValidations;
            std::unordered_set<Phase4ValidationKey, Phase4ValidationKeyHash> ExecutedValidations;
            std::deque<InstanceOutputWorkItem> InstanceOutputWorklist;
            std::unordered_set<InstanceOutputWorkKey, InstanceOutputWorkKeyHash> QueuedInstanceOutputs;
    };
} // namespace ink::sema

#endif
