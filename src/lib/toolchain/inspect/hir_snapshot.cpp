#include "ink/toolchain/inspect/hir_snapshot.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <iomanip>
#include <locale>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::inspect
{
    namespace
    {
        template <typename... Fs>
        struct Overloaded : Fs...
        {
                using Fs::operator()...;
        };

        std::ostringstream makeClassicStream()
        {
            std::ostringstream Out;
            Out.imbue(std::locale::classic());
            return Out;
        }

        class SnapshotBuilder final
        {
            public:
                SnapshotBuilder(const sema::SemaSession& Session, const HirSnapshotOptions& Options)
                    : Session(Session),
                      Options(Options),
                      Encoder(Session)
                {
                    if (Options.IncludeOrigins && !Options.NormalizeSource)
                    {
                        for (std::uint32_t I = 0; I < Session.moduleCount(); ++I)
                        {
                            if (const auto* Mod = Session.getSourceModule(sema::ModuleId{I}))
                            {
                                SourceOrigins.emplace(Mod->sourceId(), moduleSource(*Mod));
                            }
                        }
                    }
                }

                std::string stableDeclKey(hir::DefId Def, const hir::MonomorphKey* Instance)
                {
                    if (!Def.valid())
                    {
                        return "<none>";
                    }
                    if (Options.ResolveDeclKey)
                    {
                        auto Key = Options.ResolveDeclKey(Def, Instance);
                        if (Key.empty())
                        {
                            fail("missing resolved declaration key");
                        }
                        return Key;
                    }
                    const auto Bytes = Encoder.encodeStableDeclKey(Def);
                    if (Bytes.empty())
                    {
                        const auto* Header = Session.findLoadedDeclHeader(Def);
                        fail(Header ? "missing stable declaration key for " + std::string(core::NamePool::instance().text(Header->Name)) + " (kind " + std::to_string(static_cast<int>(Header->Kind)) + ")" : "missing declaration header");
                        return {};
                    }
                    std::string Key = core::toLowerHex(Bytes);
                    if (Instance)
                    {
                        const auto Arguments = Encoder.encodeInstanceKey(Instance);
                        if (Arguments.empty())
                        {
                            fail("missing instance key");
                        }
                        Key += "/" + core::toLowerHex(Arguments);
                    }
                    return Key;
                }

                std::string Error;

                void fail(std::string_view Message)
                {
                    if (Error.empty())
                    {
                        Error = Message;
                    }
                }

                std::string stableSignature(const hir::SemFuncSig& Sig)
                {
                    auto Out = makeClassicStream();
                    Out << "abi=" << hir::describeAbi(Sig.Abi).DisplayName << " spelling=" << static_cast<int>(Sig.Spelling) << " vararg=" << Sig.IsCVariadic << " recv=" << stableTypeKey(Sig.ReceiverType) << "(";
                    for (const auto& Param : Sig.Params)
                    {
                        Out << stableTypeKey(Param.Type) << ",";
                    }
                    Out << ")->" << stableTypeKey(Sig.ReturnType);
                    return Out.str();
                }

                std::string stableTypeKey(hir::TypeId Type)
                {
                    if (!Type.valid())
                    {
                        return "<invalid>";
                    }
                    const auto Encoded = Encoder.encodeType(Type);
                    if (Encoded.Bytes.empty())
                    {
                        if (Session.typeTable().contains(Type))
                        {
                            const auto& Info = Session.typeTable().get(Type);
                            const auto* Header = Info.NominalDef.valid() ? Session.findLoadedDeclHeader(Info.NominalDef) : nullptr;
                            fail("missing type key for kind " + std::to_string(static_cast<int>(Info.Kind)) + (Header ? " " + std::string(core::NamePool::instance().text(Header->Name)) : ""));
                        }
                        else
                        {
                            fail("missing semantic type");
                        }
                    }
                    return core::toLowerHex(Encoded.Bytes);
                }

                static std::string moduleSource(const sema::ModuleInterface& Module)
                {
                    std::string_view Path = Module.canonicalPath();
                    const auto Package = Module.packageName();
                    if (Path.starts_with(Package))
                    {
                        Path.remove_prefix(Package.size());
                        if (Path.starts_with('.'))
                        {
                            Path.remove_prefix(1);
                        }
                    }
                    std::string Relative(Path);
                    std::ranges::replace(Relative, '.', '/');
                    if (Relative.empty() || Module.isDirectoryModule())
                    {
                        Relative += Relative.empty() ? "mod.ink" : "/mod.ink";
                    }
                    else
                    {
                        Relative += ".ink";
                    }
                    return std::string(Package) + "/" + Relative;
                }

                std::string stableOrigin(core::SourceId Source, core::SourceRange Span, hir::HirOriginId OrigId)
                {
                    INK_RETURN_IF(!Options.IncludeOrigins, {});
                    auto Out = makeClassicStream();
                    const auto Location = [&](core::SourceId Id, core::SourceRange Range, sema::ModuleId Owner)
                    {
                        std::string Path;
                        if (Id.valid())
                        {
                            if (Options.NormalizeSource)
                            {
                                Path = Options.NormalizeSource(Id);
                            }
                            else if (const auto It = SourceOrigins.find(Id); It != SourceOrigins.end())
                            {
                                Path = It->second;
                            }
                            else if (const auto* Module = Session.getModule(Owner))
                            {
                                Path = moduleSource(*Module);
                            }
                            if (Path.empty())
                            {
                                fail("missing source origin");
                            }
                        }
                        Out << " @" << std::quoted(Path) << "[" << (Range.getBegin().isValid() ? Range.getBegin().getByteOffset() : 0U) << ".." << (Range.getEnd().isValid() ? Range.getEnd().getByteOffset() : 0U) << "]";
                    };
                    const auto* Orig = Session.findHirOrigin(OrigId);
                    Location(Source, Span, Orig ? Orig->OriginModule : sema::ModuleId{});
                    std::unordered_set<const sema::HirSourceOrigin*> Visited;
                    while (OrigId.Index != 0U)
                    {
                        if (!Orig || !Visited.insert(Orig).second)
                        {
                            fail("missing or cyclic HIR origin");
                            break;
                        }
                        if (Orig->ExpansionKind)
                        {
                            const auto* Mod = Session.getModule(Orig->OriginModule);
                            if (!Mod)
                            {
                                fail("missing expansion module");
                                break;
                            }
                            Out << "#exp(" << Mod->packageName() << "/" << Mod->canonicalPath() << ":" << static_cast<int>(*Orig->ExpansionKind) << ":" << Orig->PrePruneTokenOrdinal << ":" << Orig->OutputOrdinal;
                            Location(Orig->Source, Orig->Span, Orig->OriginModule);
                            Out << ")";
                        }
                        if (!Orig->Parent)
                        {
                            break;
                        }
                        OrigId = *Orig->Parent;
                        Orig = Session.findHirOrigin(OrigId);
                    }
                    return Out.str();
                }

                std::string stableConstVal(hir::ConstValId Id)
                {
                    if (!Id.valid())
                    {
                        return "<invalid_const>";
                    }
                    const auto& Val = Session.constValPool().get(Id);
                    return stableComptimeValue(Val);
                }

                std::string stableComptimeValue(const sema::ComptimeValue& Val)
                {
                    auto Out = makeClassicStream();
                    Out << stableTypeKey(Val.Type) << ":";
                    switch (Val.Kind)
                    {
                    case sema::ComptimeValueKind::Void:
                        Out << "void";
                        break;
                    case sema::ComptimeValueKind::Bool:
                        Out << (Val.boolValue() ? "true" : "false");
                        break;
                    case sema::ComptimeValueKind::Char:
                        Out << "char(" << static_cast<std::uint32_t>(Val.charValue()) << ")";
                        break;
                    case sema::ComptimeValueKind::SignedInt:
                        Out << Val.intValue().toDecimalString(true);
                        break;
                    case sema::ComptimeValueKind::UnsignedInt:
                        Out << Val.intValue().toDecimalString(false);
                        break;
                    case sema::ComptimeValueKind::Float32:
                        Out << "f32bits(0x" << std::hex << Val.float32Bits() << std::dec << ")";
                        break;
                    case sema::ComptimeValueKind::Float64:
                        Out << "f64bits(0x" << std::hex << Val.float64Bits() << std::dec << ")";
                        break;
                    case sema::ComptimeValueKind::String:
                        Out << std::quoted(Val.stringValue());
                        break;
                    case sema::ComptimeValueKind::NullPtr:
                        Out << "nullptr";
                        break;
                    case sema::ComptimeValueKind::MetaType:
                        Out << "type(" << stableTypeKey(Val.metaTypeValue()) << ")";
                        break;
                    case sema::ComptimeValueKind::RuntimeTypeInfoVal:
                        Out << "rt_type(" << stableTypeKey(Val.metaTypeValue()) << ")";
                        break;
                    case sema::ComptimeValueKind::FuncSym:
                        {
                            const auto Sym = Val.funcSymValue();
                            Out << "fn(" << stableDeclKey(Sym.FuncDef, Sym.InstanceKey) << ")";
                            break;
                        }
                    case sema::ComptimeValueKind::StaticGlobalSlice:
                        {
                            const auto G = Val.globalSliceValue();
                            Out << "global_slice(" << stableDeclKey(G.GlobalDef, G.HostInstance) << "," << G.Offset << "," << G.Length << ")";
                            break;
                        }
                    case sema::ComptimeValueKind::ClosureEntry:
                        Out << "closure_entry(" << stableTypeKey(Val.closureEntryValue().ClosureType) << "," << stableTypeKey(Val.closureEntryValue().TargetFuncType) << ")";
                        break;
                    case sema::ComptimeValueKind::UntypedFloatLiteral:
                        Out << "float_literal(" << Val.stringValue() << ")";
                        break;
                    case sema::ComptimeValueKind::CodeFragment:
                        if (const auto* Frag = Session.findCodeFragment(sema::CodeFragmentId{Val.BlobOrFragmentId}))
                        {
                            const auto [Slot, First] = FragmentRemap.emplace(Val.BlobOrFragmentId, FragmentRemap.size());
                            Out << "fragment#" << Slot->second;
                            if (!First)
                            {
                                break;
                            }
                            Out << "code(" << static_cast<int>(Frag->SlotKind) << "," << static_cast<int>(Frag->SpecialKind) << "," << stableDeclKey(Frag->BoundWrapTargetDef, nullptr) << "," << Frag->WrapParamIndex << "," << std::quoted(quoteText(Frag->Source, Frag->Span)) << ")";
                            Out << " forward=" << Frag->WrapParamIsForward << " where=" << Frag->IsWherePackExpansion << "/" << Frag->WherePackTokenOrdinal;
                            if (Frag->DefinitionHygiene.valid())
                            {
                                const auto Entry = Session.hygieneIdentity(Frag->DefinitionHygiene);
                                if (const auto* Mod = Session.getModule(Entry.OriginModule))
                                {
                                    Out << " origin=" << Mod->packageName() << "/" << Mod->canonicalPath();
                                }
                                Out << " callsite=" << Entry.IsCallSite;
                                for (const auto Mark : Entry.Marks)
                                {
                                    auto& Marks = Mark.IsExpansionMark ? ExpansionRemap : LexicalRemap;
                                    Out << (Mark.IsExpansionMark ? " exp#" : " scope#") << Marks.emplace(Mark.MarkValue, Marks.size()).first->second;
                                }
                                if (Entry.LastExpansionMark)
                                {
                                    Out << " last#" << ExpansionRemap.emplace(Entry.LastExpansionMark, ExpansionRemap.size()).first->second;
                                }
                            }
                            for (const auto& Sub : Frag->Substitutions)
                            {
                                Out << " sub=" << Sub.SlotIndex << "/" << Sub.IsDynamicIdent << "/" << Sub.IsPackSequence << "/" << stableTypeKey(Sub.PayloadType) << "=" << stableConstVal(Sub.CapturedPayload);
                            }
                        }
                        else
                        {
                            fail("missing code fragment");
                        }
                        break;
                    case sema::ComptimeValueKind::StaticGlobalAddr:
                        {
                            const auto G = Val.globalAddrValue();
                            Out << "global(" << stableDeclKey(G.GlobalDef, G.HostInstance) << "+" << G.ByteOffset << ")";
                            break;
                        }
                    case sema::ComptimeValueKind::Aggregate:
                        {
                            Out << (Val.IsArrayRepeat ? "repeat{" : "{");
                            for (std::size_t I = 0U; I < Val.Elements.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out << ",";
                                }
                                Out << stableComptimeValue(Val.Elements[I]);
                            }
                            Out << "}";
                            break;
                        }
                    case sema::ComptimeValueKind::Union:
                        {
                            Out << "union#" << Val.ActiveUnionFieldIndex << "{";
                            if (!Val.Elements.empty())
                            {
                                Out << stableComptimeValue(Val.Elements.front());
                            }
                            Out << "}";
                            break;
                        }
                    case sema::ComptimeValueKind::Pointer:
                    case sema::ComptimeValueKind::SliceView:
                    case sema::ComptimeValueKind::FuncValue:
                        Out << static_cast<int>(Val.Kind) << ":" << stablePointer(Val.PtrPayload) << " len=" << Val.SliceLen;
                        if (Val.Kind == sema::ComptimeValueKind::FuncValue)
                        {
                            Out << " env=" << stablePointer(Val.ClosureEnvPtr);
                        }
                        break;
                    default:
                        Out << "kind#" << static_cast<int>(Val.Kind);
                        break;
                    }
                    if (Val.PackedElements)
                    {
                        Out << "packed=" << core::toLowerHex(*Val.PackedElements);
                    }
                    if (Val.HiddenAttrRecordSlotId != sema::ComptimeValue::InvalidIndex)
                    {
                        Out << "[" << stableAttr(Val.HiddenAttrRecordSlotId) << "]";
                    }
                    if (Val.HiddenStageViewIndex)
                    {
                        const auto Id = *Val.HiddenStageViewIndex;
                        const auto [It, First] = ViewRemap.emplace(Id, ViewRemap.size());
                        Out << " view#" << It->second;
                        if (const auto* View = Session.findStageView(sema::StageViewId{Id}); !View)
                        {
                            fail("missing stage view");
                        }
                        else if (First)
                        {
                            Out << " target=" << stableDeclKey(View->TargetDecl, View->InstanceKey) << " frozen=" << View->IsFrozen;
                            for (const auto* Decls : {&View->SnapshotFields, &View->SnapshotMethods, &View->SnapshotVariants})
                            {
                                Out << " [";
                                for (const auto Def : *Decls)
                                {
                                    Out << stableDeclKey(Def, nullptr) << ",";
                                }
                                Out << "]";
                            }
                            for (const auto& Attr : View->SnapshotAttrs)
                            {
                                Out << " attr=" << stableDeclKey(Attr.AttrDefId, Attr.AttrInstanceKey) << "/" << Attr.MountOrdinal << "/" << Attr.IsEvaluated;
                                for (const auto Arg : Attr.EvaluatedArgs)
                                {
                                    Out << ":" << stableConstVal(Arg);
                                }
                            }
                        }
                    }
                    if (Val.HiddenBoundMemberDef.valid())
                    {
                        Out << " member=" << stableDeclKey(Val.HiddenBoundMemberDef, Val.HiddenBoundMemberInstance) << " owner=" << stableTypeKey(Val.HiddenBoundOwnerType);
                    }
                    return Out.str();
                }

                std::string quoteText(core::SourceId Source, core::SourceRange Span) const
                {
                    if (const auto Buf = Session.context().sourceManager().findSource(Source))
                    {
                        return std::string(core::sourceTextInRange(Buf->text(), Span));
                    }
                    return {};
                }

                std::string stableAttr(std::uint32_t Id)
                {
                    const auto [It, First] = AttrSlotRemap.emplace(Id, AttrSlotRemap.size());
                    std::string Key = "attr_slot#" + std::to_string(It->second);
                    if (First)
                    {
                        Key += "=" + stableComptimeValue(Session.constValPool().getAttrRecordSlot(Id));
                    }
                    return Key;
                }

                std::string stablePointer(const sema::ConstPtrVal& P)
                {
                    auto Out = makeClassicStream();
                    Out << "ptr(" << static_cast<int>(P.Origin) << "," << P.IsNull << "," << P.IsReadonly << "," << stableDeclKey(P.TargetSymbolDef, P.TargetInstance);
                    if (P.ClosureEntry)
                    {
                        Out << " closure=" << stableTypeKey(P.ClosureEntry->ClosureType) << "/" << stableTypeKey(P.ClosureEntry->TargetFuncType);
                    }
                    const auto& Pos = P.Position;
                    Out << " offset=" << Pos.ByteOffset << "/" << Pos.UsesLogicalSlot << "/" << Pos.SlotIndex << "/" << Pos.InnerByteOffset << "/" << Pos.IsRawOffset;
                    for (const auto Part : Pos.SubobjectPath)
                    {
                        Out << "." << Part;
                    }
                    Out << " view=" << stableTypeKey(P.TargetInterfaceType) << "," << stableTypeKey(P.InterfaceImplType) << "," << stableTypeKey(P.StaticClassViewType);
                    if (P.Origin == sema::PtrOriginKind::AttrRecordSlot)
                    {
                        Out << stableAttr(P.AllocOrBlobId);
                    }
                    else if (P.Origin == sema::PtrOriginKind::ReadonlySequence || P.Origin == sema::PtrOriginKind::ComptimeReadonlyCopy)
                    {
                        const auto [It, First] = ReadonlySlotRemap.emplace(P.AllocOrBlobId, ReadonlySlotRemap.size());
                        Out << "ro_slot#" << It->second;
                        if (First)
                        {
                            const auto& Slot = Session.constValPool().getReadonlySlot(P.AllocOrBlobId);
                            Out << " type=" << stableTypeKey(Slot.ElementType) << " len=" << Slot.LogicalLength;
                            if (Slot.PackedElements)
                            {
                                Out << core::toLowerHex(*Slot.PackedElements);
                            }
                            for (const auto& Item : Slot.Elements)
                            {
                                Out << "," << stableComptimeValue(Item);
                            }
                        }
                    }
                    else if (P.Origin == sema::PtrOriginKind::StaticReadonlyBytes)
                    {
                        Out << " bytes=" << core::toLowerHex(Session.constValPool().getReadonlyBytes(P.AllocOrBlobId));
                    }
                    return Out.str() + ")";
                }

                HirFunctionSnapshot captureFunctionBody(const hir::HirFuncBody& Body)
                {
                    SlotRemap.clear();
                    ScopeRemap.clear();
                    FlagRemap.clear();
                    SuspendRemap.clear();
                    TargetRemap.clear();
                    ExprLinkRemap.clear();

                    HirFunctionSnapshot Snap;
                    Snap.CanonicalKey = stableDeclKey(Body.OwnerDef, Body.InstanceKey);
                    if (const auto* Header = Session.findLoadedDeclHeader(Body.OwnerDef); Header && Header->Name != core::NAME_None)
                    {
                        Snap.CanonicalKey += "/" + std::string(core::NamePool::instance().text(Header->Name));
                    }
                    Snap.WrapLayerDepth = Body.WrapLayerDepth;
                    Snap.SynthTag = Body.SynthTag;

                    auto Header = makeClassicStream();
                    Header << "func " << Snap.CanonicalKey << " wrap=" << Body.WrapLayerDepth << " synth=" << hir::synthLifecycleTagName(Body.SynthTag) << " abi=" << hir::describeAbi(Body.Signature.Abi).DisplayName << " noreturn=" << (Body.IsNoReturn ? "1" : "0") << " ret=" << stableTypeKey(Body.Signature.ReturnType);
                    Header << " signature=" << stableSignature(Body.Signature) << " env=" << Body.HasClosureEnvParam << " comptime=" << Body.IsComptimeOnly << " delegating=" << Body.IsDelegatingConstructor << " flags=" << Body.DropFlagCount << " finalized=" << Body.IsFinalized;
                    if (Body.Signature.ReceiverType.valid())
                    {
                        Header << " recv=" << stableTypeKey(Body.Signature.ReceiverType);
                    }
                    if (Body.ParamCleanupScope.valid())
                    {
                        Header << " param_scope=" << remapScope(Body.ParamCleanupScope);
                    }
                    Header << stableOrigin(Body.Source, Body.Span, Body.Origin);
                    Snap.Lines.push_back(Header.str());

                    for (const auto& Slot : Body.LocalSlots)
                    {
                        auto L = makeClassicStream();
                        L << "slot " << remapSlot(Slot.Id) << " kind=" << hir::slotKindName(Slot.Kind) << " mut=" << (Slot.IsMutable ? "1" : "0") << " type=" << stableTypeKey(Slot.Type);
                        L << " ref=" << Slot.IsReferenceBinding << " scope=" << remapScope(Slot.DeclarationScope);
                        if (Slot.DropFlag.valid())
                        {
                            L << " flag=" << remapFlag(Slot.DropFlag);
                        }
                        L << stableOrigin(Slot.Source, Slot.Span, Slot.Origin);
                        Snap.Lines.push_back(L.str());
                    }

                    for (const auto& Scope : Body.CleanupScopes)
                    {
                        auto L = makeClassicStream();
                        L << "scope " << remapScope(Scope.Id);
                        if (Scope.Parent.valid())
                        {
                            L << " parent=" << remapScope(Scope.Parent);
                        }
                        L << " loop=" << (Scope.IsLoopBodyScope ? "1" : "0") << " defer_boundary=" << (Scope.IsDeferBoundary ? "1" : "0") << " actions=" << Scope.Actions.size();
                        Snap.Lines.push_back(L.str());
                        for (std::size_t I = 0U; I < Scope.Actions.size(); ++I)
                        {
                            const auto& Act = Scope.Actions[I];
                            auto A = makeClassicStream();
                            A << "  action#" << I << " ";
                            switch (Act.Kind)
                            {
                            case hir::CleanupActionKind::DropSlotUnconditional:
                                A << "drop " << remapSlot(Act.TargetSlot);
                                break;
                            case hir::CleanupActionKind::DropSlotIfFlagged:
                                A << "drop_if " << remapFlag(Act.ConditionFlag) << " " << remapSlot(Act.TargetSlot);
                                break;
                            case hir::CleanupActionKind::DropSlotWithPartialExclusion:
                                A << "drop_partial " << remapSlot(Act.TargetSlot) << " excl=" << exclusions(Act.PartialMoveExclusions);
                                break;
                            case hir::CleanupActionKind::DeferStmtBlock:
                                A << "defer";
                                break;
                            case hir::CleanupActionKind::Inactive:
                                A << "inactive";
                                break;
                            }
                            A << stableOrigin(Act.Source, Act.Span, Act.Origin);
                            Snap.Lines.push_back(A.str());
                            if (Act.Kind == hir::CleanupActionKind::DeferStmtBlock && Act.DeferBody != nullptr)
                            {
                                emitStmt(Act.DeferBody, "    ", Snap.Lines);
                            }
                        }
                    }

                    if (Body.CoroutinePlan != nullptr)
                    {
                        const auto& Coro = *Body.CoroutinePlan;
                        auto C = makeClassicStream();
                        C << "coro kind=" << static_cast<int>(Coro.Kind) << " result=" << stableTypeKey(Coro.BodyResultType) << " elem=" << stableTypeKey(Coro.ElementType) << " handle_ctor=" << stableDeclKey(Coro.HandleCtor.MethodDef, Coro.HandleCtor.InstanceKey) << " suspends=" << Coro.SuspendPoints.size();
                        Snap.Lines.push_back(C.str());
                        for (const auto& Reservation : Coro.Reservations)
                        {
                            auto R = makeClassicStream();
                            R << "  reserve " << static_cast<int>(Reservation.Kind) << ":" << (Reservation.EvalIndex ? std::to_string(*Reservation.EvalIndex) : "-") << "=" << remapSlot(Reservation.Slot) << " owner=" << formatExpr(Reservation.Owner);
                            Snap.Lines.push_back(R.str());
                        }
                        for (std::size_t SpIdx = 0U; SpIdx < Coro.SuspendPoints.size(); ++SpIdx)
                        {
                            const auto& Sp = Coro.SuspendPoints[SpIdx];
                            auto S = makeClassicStream();
                            S << "  suspend " << remapSuspend(static_cast<std::uint32_t>(SpIdx)) << " reachable=" << (Sp.IsReachable ? "1" : "0") << " live=" << Sp.LiveSlots.size() << " cleanups=" << Sp.Cleanup.size();
                            for (const auto Slot : Sp.LiveSlots)
                            {
                                S << " live=" << remapSlot(Slot);
                            }
                            for (const auto Flag : Sp.LiveFlags)
                            {
                                S << " flag=" << remapFlag(Flag);
                            }
                            for (const auto Slot : Sp.PendingArgs)
                            {
                                S << " pending=" << remapSlot(Slot);
                            }
                            S << " saved=" << exprList(Sp.SavedPlaces);
                            for (const auto& Action : Sp.Cleanup)
                            {
                                S << " cleanup=" << static_cast<int>(Action.Kind) << ":" << remapScope(Action.Scope) << ":" << Action.DeferEnd << ":" << temporaries({&Action.Value, 1U}) << partialPath(Action.Part.Steps);
                            }
                            Snap.Lines.push_back(S.str());
                        }
                    }

                    if (Body.RootBlock != nullptr)
                    {
                        emitStmt(Body.RootBlock, "", Snap.Lines);
                    }
                    return Snap;
                }

            private:
                std::string remapSlot(hir::LocalSlotId Id)
                {
                    if (!Id.valid())
                    {
                        return "%_";
                    }
                    const auto N = SlotRemap.emplace(Id.Index, SlotRemap.size()).first->second;
                    return "%" + std::to_string(N);
                }

                std::string remapScope(hir::CleanupScopeId Id)
                {
                    if (!Id.valid())
                    {
                        return "s_";
                    }
                    const auto N = ScopeRemap.emplace(Id.Index, ScopeRemap.size()).first->second;
                    return "s" + std::to_string(N);
                }

                std::string remapFlag(hir::DropFlagId Id)
                {
                    if (!Id.valid())
                    {
                        return "f_";
                    }
                    const auto N = FlagRemap.emplace(Id.Index, FlagRemap.size()).first->second;
                    return "f" + std::to_string(N);
                }

                std::string remapSuspend(std::uint32_t Id)
                {
                    const auto N = SuspendRemap.emplace(Id, SuspendRemap.size()).first->second;
                    return "sp" + std::to_string(N);
                }

                std::string remapTarget(std::uint32_t Id)
                {
                    if (Id == 0U)
                    {
                        return "t0";
                    }
                    const auto N = TargetRemap.emplace(Id, TargetRemap.size() + 1U).first->second;
                    return "t" + std::to_string(N);
                }

                std::string method(const hir::ResolvedMethodRef& Ref)
                {
                    return stableDeclKey(Ref.MethodDef, Ref.InstanceKey);
                }

                std::string partialPath(std::span<const hir::PartialMoveStep> Steps)
                {
                    auto Out = makeClassicStream();
                    Out << "[";
                    for (const auto& Step : Steps)
                    {
                        Out << static_cast<int>(Step.Kind) << ":" << Step.FieldOrTupleOrdinal << ":" << Step.ConstArrayIndex << ":" << remapSlot(Step.DynamicIndexSlot) << ",";
                    }
                    return Out.str() + "]";
                }

                std::string exclusions(std::span<const hir::PartialMovePath> Paths)
                {
                    std::string Text;
                    for (const auto& Path : Paths)
                    {
                        Text += partialPath(Path.Steps);
                    }
                    return Text;
                }

                std::string temporaries(std::span<const hir::StmtTemporaryCleanup> Temps)
                {
                    std::string Text = "[";
                    for (const auto& Temp : Temps)
                    {
                        Text += remapSlot(Temp.Slot) + "?" + remapFlag(Temp.ConditionFlag) + exclusions(Temp.PartialMoveExclusions) + ",";
                    }
                    return Text + "]";
                }

                std::string updatePlan(const hir::AssignmentUpdate& Update)
                {
                    std::string Text = std::to_string(static_cast<int>(Update.Kind)) + "(" + method(Update.Method);
                    for (const auto& Element : Update.Elements)
                    {
                        Text += "," + updatePlan(Element);
                    }
                    return Text + ")";
                }

                std::string destination(const hir::HirDestination& Dest)
                {
                    return Dest.isSlot() ? remapSlot(Dest.slotId()) : formatExpr(Dest.placeExpr());
                }

                std::string exprList(std::span<const hir::HirExpr* const> Args)
                {
                    std::string Text = "[";
                    for (const auto* Arg : Args)
                    {
                        Text += formatExpr(Arg) + ",";
                    }
                    return Text + "]";
                }

                std::string indexList(std::span<const std::uint32_t> Indices)
                {
                    std::string Text = "[";
                    for (const auto Index : Indices)
                    {
                        Text += std::to_string(Index) + ",";
                    }
                    return Text + "]";
                }

                template <typename T>
                std::string construction(const T& Expr)
                {
                    const auto& Plan = Expr.Plan;
                    auto Out = makeClassicStream();
                    Out << "ty=" << stableTypeKey(Plan.ConstructedType) << " target=" << static_cast<int>(Plan.TargetKind) << " init=" << static_cast<int>(Plan.InitKind) << " ctor=" << method(Plan.SelectedCtorOrCopy) << " union=" << Plan.ActiveUnionFieldIndex << " vptr=" << Plan.InstallTargetVptr;
                    for (const auto& Hook : Plan.InitHooksToRun)
                    {
                        Out << " init_hook=" << method(Hook);
                    }
                    Out << " args=" << exprList(Expr.OrderedEvalArgs) << " map=" << indexList(Expr.ParamToEvalOrderMap);
                    return Out.str();
                }

                std::string formatExpr(const hir::HirExpr* Expr)
                {
                    if (Expr == nullptr)
                    {
                        return "<null>";
                    }
                    auto Out = makeClassicStream();
                    const auto [It, First] = ExprLinkRemap.emplace(Expr, ExprLinkRemap.size());
                    Out << "e" << It->second;
                    if (!First)
                    {
                        return Out.str();
                    }
                    Out << "=";
                    hir::visitHir(*Expr, Overloaded{
                                             [&](const hir::HirConstValExpr& N)
                                             {
                                                 Out << "const(" << stableConstVal(N.Value) << ")";
                                             },
                                             [&](const hir::HirSlotRefExpr& N)
                                             {
                                                 Out << remapSlot(N.Slot);
                                             },
                                             [&](const hir::HirGlobalRefExpr& G)
                                             {
                                                 Out << "global(" << stableDeclKey(G.GlobalDef, G.HostInstance) << ")";
                                             },
                                             [&](const hir::HirFuncRefExpr& F)
                                             {
                                                 Out << "func(" << stableDeclKey(F.FuncDef, F.InstanceKey) << ")";
                                             },
                                             [&](const hir::HirFieldAccessExpr& F)
                                             {
                                                 Out << "field(" << formatExpr(F.Base) << ", #" << F.FieldIndex << ")";
                                             },
                                             [&](const hir::HirTupleElementExpr& T)
                                             {
                                                 Out << "tuple(" << formatExpr(T.Base) << ", #" << T.ElementIndex << ")";
                                             },
                                             [&](const hir::HirArrayOrSliceIndexExpr& A)
                                             {
                                                 Out << "index(" << formatExpr(A.Base) << ", " << formatExpr(A.IndexExpr) << ", unchecked=" << (A.Unchecked ? "1" : "0") << ")";
                                             },
                                             [&](const hir::HirSliceRangeExpr& S)
                                             {
                                                 Out << "slice(" << formatExpr(S.Base) << ", " << formatExpr(S.StartExpr) << ", " << formatExpr(S.EndExpr) << ", incl=" << (S.Inclusive ? "1" : "0") << ")";
                                             },
                                             [&](const hir::HirDerefExpr& D)
                                             {
                                                 Out << "deref(" << formatExpr(D.PtrExpr) << ")";
                                             },
                                             [&](const hir::HirBindRefExpr& B)
                                             {
                                                 Out << (B.IsConstRef ? "ref_const(" : "ref_mut(") << formatExpr(B.TargetPlace) << ")";
                                             },
                                             [&](const hir::HirAddressOfExpr& A)
                                             {
                                                 Out << "addr(" << formatExpr(A.PlaceExpr) << ", union=" << (A.IsDirectUnionFieldAddr ? "1" : "0") << ")";
                                             },
                                             [&](const hir::HirMoveSlotExpr& M)
                                             {
                                                 Out << "move_slot(" << remapSlot(M.Slot) << partialPath(M.PartialMovePath) << ")";
                                             },
                                             [&](const hir::HirMovePlaceExpr& M)
                                             {
                                                 Out << "move_place(" << formatExpr(M.PlaceExpr) << ")";
                                             },
                                             [&](const hir::HirExplicitDeinitExpr& D)
                                             {
                                                 Out << "deinit(" << formatExpr(D.PlaceExpr) << ")";
                                             },
                                             [&](const hir::HirUnaryArithExpr& U)
                                             {
                                                 Out << "unary(" << hir::unaryOpName(U.Op) << ", " << formatExpr(U.Operand) << ")";
                                             },
                                             [&](const hir::HirBinaryArithExpr& B)
                                             {
                                                 Out << "binary(" << hir::binaryOpName(B.Op) << ", " << formatExpr(B.Lhs) << ", " << formatExpr(B.Rhs) << ")";
                                             },
                                             [&](const hir::HirShortCircuitLogicalExpr& L)
                                             {
                                                 Out << (L.Op == hir::HirLogicalOpKind::And ? "and(" : "or(") << formatExpr(L.Lhs) << ", " << formatExpr(L.Rhs) << ")";
                                             },
                                             [&](const hir::HirCastExpr& C)
                                             {
                                                 Out << "cast(" << hir::castKindName(C.CastKind) << ", " << formatExpr(C.Operand) << " -> " << stableTypeKey(C.type()) << " tested=" << stableTypeKey(C.TestedTargetType) << ")";
                                             },
                                             [&](const hir::HirCheckCastExpr& C)
                                             {
                                                 Out << "check_cast(" << formatExpr(C.Operand) << " -> " << stableTypeKey(C.type()) << ")";
                                             },
                                             [&](const hir::HirCallExpr& C)
                                             {
                                                 Out << "call(";
                                                 if (const auto* Direct = C.directTarget())
                                                 {
                                                     Out << "direct:" << stableDeclKey(Direct->Callee, Direct->Instance);
                                                     if (Direct->Receiver != nullptr)
                                                     {
                                                         Out << " recv=" << formatExpr(Direct->Receiver);
                                                     }
                                                 }
                                                 else if (const auto* Virt = C.virtualTarget())
                                                 {
                                                     Out << "virt:" << Virt->SlotIndex;
                                                     if (Virt->InterfaceType)
                                                     {
                                                         Out << " iface=" << stableTypeKey(*Virt->InterfaceType);
                                                     }
                                                     Out << " recv=" << formatExpr(Virt->Receiver);
                                                 }
                                                 else if (const auto* Ind = C.indirectTarget())
                                                 {
                                                     Out << "indirect:" << static_cast<int>(Ind->Kind) << " " << formatExpr(Ind->Callee);
                                                 }
                                                 else if (const auto* Intr = C.intrinsicTarget())
                                                 {
                                                     Out << "intrinsic:" << hir::intrinsicKindName(Intr->Kind) << "#" << Intr->rawSubOp() << " ty=" << stableTypeKey(Intr->TargetType) << " element_init=" << formatExpr(Intr->ElementInit);
                                                     if (Intr->DirectCallee.valid())
                                                     {
                                                         Out << " callee=" << stableDeclKey(Intr->DirectCallee, Intr->CalleeInstance);
                                                     }
                                                 }
                                                 Out << " args=" << exprList(C.OrderedEvalArgs) << " map=" << indexList(C.ParamToEvalOrderMap) << " variadic=" << indexList(C.VariadicEvalIndices) << " sret=" << destination(C.SretDestination) << " target=" << static_cast<int>(C.SretTargetKind) << " noreturn=" << C.IsNoReturn << ")";
                                             },
                                             [&](const hir::HirConstructExpr& C)
                                             {
                                                 Out << "construct(" << construction(C) << " dest=" << destination(C.Destination) << " array=" << static_cast<int>(C.ArrayMode);
                                                 for (const auto& Proj : C.ArrayProjections)
                                                 {
                                                     Out << " projection=" << Proj.FirstElement << ":" << Proj.Length << ":" << Proj.IsSpread << ":" << (Proj.ElementCast ? static_cast<int>(*Proj.ElementCast) : -1);
                                                 }
                                                 Out << ")";
                                             },
                                             [&](const hir::HirHeapNewExpr& N)
                                             {
                                                 Out << "new(" << construction(N) << ")";
                                             },
                                             [&](const hir::HirPlacementNewExpr& N)
                                             {
                                                 Out << "placement_new(addr=" << formatExpr(N.PlacementAddress) << " union=" << N.IsDirectUnionFieldAddr << " " << construction(N) << ")";
                                             },
                                             [&](const hir::HirHeapDeleteExpr& D)
                                             {
                                                 Out << "delete(" << formatExpr(D.PtrExpr) << ")";
                                             },
                                             [&](const hir::HirConditionalExpr& C)
                                             {
                                                 Out << "cond(" << formatExpr(C.Cond) << " ? " << formatExpr(C.ThenExpr) << " : " << formatExpr(C.ElseExpr) << ")";
                                             },
                                             [&](const hir::HirAwaitExpr& A)
                                             {
                                                 Out << "await(" << remapSuspend(A.SuspendId) << ", " << remapSlot(A.TaskSlot) << ", " << formatExpr(A.Operand) << ")";
                                             },
                                             [&](const hir::HirGeneratorNextExpr& G)
                                             {
                                                 Out << "gen_next(" << remapSlot(G.SelfSlot) << ", " << method(G.TaskCtor) << "," << method(G.EmptyCtor) << "," << method(G.ValueCtor) << ")";
                                             },
                                             [&](const hir::HirTrapExpr& T)
                                             {
                                                 Out << "trap(" << hir::trapKindName(T.TrapKind) << ")";
                                             },
                                             [&](const hir::HirMakeClosureExpr& C)
                                             {
                                                 Out << "closure(" << destination(C.Destination) << "," << exprList(C.CaptureInits) << ")";
                                             },
                                             [&](const hir::HirDynamicReflectQueryExpr& Q)
                                             {
                                                 Out << "dynamic(" << static_cast<int>(Q.QueryKind) << "," << formatExpr(Q.Operand) << ")";
                                             },
                                             [&](const hir::HirEvalQuoteExpr& Q)
                                             {
                                                 Out << "quote(" << static_cast<int>(Q.SlotKind);
                                                 if (const auto* Template = Session.findQuoteTemplate(Q.QuoteTemplateId))
                                                 {
                                                     Out << "," << std::quoted(quoteText(Template->Source, Template->Span));
                                                 }
                                                 for (const auto& Arg : Q.OrderedArgs)
                                                 {
                                                     Out << "," << Arg.IsDynamicIdent << ":" << formatExpr(Arg.Expr);
                                                 }
                                                 Out << ")";
                                             },
                                             [&](const hir::HirConstructMetaTypeExpr& M)
                                             {
                                                 Out << "meta(" << static_cast<int>(M.ConstructKind) << "," << static_cast<int>(M.Qual) << "," << M.IsCVariadic << "," << stableDeclKey(M.TemplateDef, nullptr) << "," << formatExpr(M.ParentMetaTypeExpr) << "," << static_cast<int>(M.FuncAbi) << "," << static_cast<int>(M.FuncSpelling) << "," << exprList(M.TypeOrValueOperands) << "," << indexList(M.ParamIndexMap) << ")";
                                             },
                                             [&](const hir::HirMetaTypeIsExpr& M)
                                             {
                                                 Out << "is(" << formatExpr(M.LhsTypeExpr) << "," << formatExpr(M.RhsTypeExpr) << ")";
                                             },
                                             [&](const hir::HirComptimeTypeQueryExpr& Q)
                                             {
                                                 Out << "query(" << static_cast<int>(Q.QueryKind) << "," << formatExpr(Q.TypeExpr);
                                                 if (const auto* Mod = Session.getModule(sema::ModuleId{Q.QueryingModuleIndex}))
                                                 {
                                                     Out << "," << Mod->canonicalPath();
                                                 }
                                                 if (Q.TemplateDefModuleIndex)
                                                 {
                                                     if (const auto* Mod = Session.getModule(sema::ModuleId{*Q.TemplateDefModuleIndex}))
                                                     {
                                                         Out << "," << Mod->canonicalPath();
                                                     }
                                                 }
                                                 Out << ")";
                                             },
                                             [&](const hir::HirCompileDiagExpr& D)
                                             {
                                                 Out << "diag(" << D.IsWarning << "," << formatExpr(D.MessageExpr) << ")";
                                             },
                                             [&](const hir::HirStmtExpr& E)
                                             {
                                                 std::vector<std::string> Lines;
                                                 emitStmt(E.Block, "", Lines);
                                                 Out << "stmt(";
                                                 for (const auto& Line : Lines)
                                                 {
                                                     Out << std::quoted(Line);
                                                 }
                                                 Out << "," << formatExpr(E.ResultExpr) << ")";
                                             },
                                         });
                    Out << ":" << stableTypeKey(Expr->type()) << "/" << static_cast<int>(Expr->category()) << "/" << Expr->isUnalignedPacked();
                    Out << stableOrigin(Expr->source(), Expr->span(), Expr->origin());
                    return Out.str();
                }

                void emitStmt(const hir::HirStmt* Stmt, const std::string& Indent, std::vector<std::string>& Out)
                {
                    if (Stmt == nullptr)
                    {
                        return;
                    }
                    const std::string Orig = stableOrigin(Stmt->source(), Stmt->span(), Stmt->origin());
                    hir::visitHir(*Stmt, Overloaded{
                                             [&](const hir::HirBlockStmt& B)
                                             {
                                                 Out.push_back(Indent + "block " + remapScope(B.Scope) + " target=" + remapTarget(B.BreakTargetId) + Orig);
                                                 for (const auto* Child : B.Statements)
                                                 {
                                                     emitStmt(Child, Indent + "  ", Out);
                                                 }
                                             },
                                             [&](const hir::HirSlotInitStmt& S)
                                             {
                                                 Out.push_back(Indent + "slot_init " + remapSlot(S.Slot) + " = " + formatExpr(S.InitValue) + " retain=" + std::to_string(S.RetainDirectBorrow) + " temps=" + temporaries(S.StmtTemporaries) + Orig);
                                             },
                                             [&](const hir::HirAssignStmt& S)
                                             {
                                                 auto Line = makeClassicStream();
                                                 Line << Indent << "assign mode=" << hir::assignmentModeName(S.Mode) << " target=" << formatExpr(S.Target) << " value=" << formatExpr(S.Value) << " init=" << static_cast<int>(S.Plan.Init) << " copy=" << method(S.Plan.CopyCtorMethod) << " update=" << updatePlan(S.Plan.Update) << " owned=" << remapSlot(S.Plan.OwnedSourceSlot) << " flag=" << remapFlag(S.Plan.TargetDropFlag) << " src=" << stableTypeKey(S.OriginalSourceType) << "/" << static_cast<int>(S.OriginalSourceCategory) << " borrow=" << S.BorrowsOwnedSubobject;
                                                 if (S.CompoundOp.has_value())
                                                 {
                                                     Line << " compound=" << hir::binaryOpName(*S.CompoundOp);
                                                 }
                                                 Line << " temps=" << temporaries(S.StmtTemporaries) << Orig;
                                                 Out.push_back(Line.str());
                                             },
                                             [&](const hir::HirExprStmt& S)
                                             {
                                                 Out.push_back(Indent + "expr " + formatExpr(S.Expr) + " temps=" + temporaries(S.StmtTemporaries) + Orig);
                                             },
                                             [&](const hir::HirSetDropFlagStmt& S)
                                             {
                                                 Out.push_back(Indent + "set_flag " + remapFlag(S.Flag) + " = " + (S.Value ? "1" : "0"));
                                             },
                                             [&](const hir::HirIfStmt& S)
                                             {
                                                 Out.push_back(Indent + "if " + formatExpr(S.Cond) + " temps=" + temporaries(S.CondTemporaries) + Orig);
                                                 emitStmt(S.ThenBlock, Indent + "  ", Out);
                                                 if (S.ElseBlock != nullptr)
                                                 {
                                                     Out.push_back(Indent + "else");
                                                     emitStmt(S.ElseBlock, Indent + "  ", Out);
                                                 }
                                             },
                                             [&](const hir::HirWhileStmt& S)
                                             {
                                                 Out.push_back(Indent + "while " + remapTarget(S.LoopTargetId) + " outer=" + remapScope(S.OuterScope) + " true=" + std::to_string(S.CondIsLiteralTrue) + " cond=" + formatExpr(S.Cond) + " temps=" + temporaries(S.CondTemporaries) + Orig);
                                                 emitStmt(S.BodyBlock, Indent + "  ", Out);
                                             },
                                             [&](const hir::HirDoWhileStmt& S)
                                             {
                                                 Out.push_back(Indent + "do_while " + remapTarget(S.LoopTargetId) + " outer=" + remapScope(S.OuterScope) + " true=" + std::to_string(S.CondIsLiteralTrue) + " cond=" + formatExpr(S.Cond) + " temps=" + temporaries(S.CondTemporaries) + Orig);
                                                 emitStmt(S.BodyBlock, Indent + "  ", Out);
                                             },
                                             [&](const hir::HirForClassicStmt& S)
                                             {
                                                 Out.push_back(Indent + "for " + remapTarget(S.LoopTargetId) + " scope=" + remapScope(S.InitScope) + " true=" + std::to_string(S.CondIsLiteralTrue) + " cond=" + formatExpr(S.Cond) + " temps=" + temporaries(S.CondTemporaries) + Orig);
                                                 for (const auto* Init : S.InitStmts)
                                                 {
                                                     emitStmt(Init, Indent + "  init ", Out);
                                                 }
                                                 emitStmt(S.BodyBlock, Indent + "  ", Out);
                                                 if (S.StepBlock != nullptr)
                                                 {
                                                     emitStmt(S.StepBlock, Indent + "  step ", Out);
                                                 }
                                             },
                                             [&](const hir::HirSwitchStmt& S)
                                             {
                                                 Out.push_back(Indent + "switch " + remapTarget(S.SwitchTargetId) + " " + formatExpr(S.Scrutinee) + " init=" + remapScope(S.InitScope) + " scope=" + remapScope(S.ScrutineeScope) + " string=" + std::to_string(S.IsStringSwitch) + " full=" + std::to_string(S.CasesCoverFullDomain) + Orig);
                                                 for (const auto* Init : S.InitStmts)
                                                 {
                                                     emitStmt(Init, Indent + "  init ", Out);
                                                 }
                                                 for (const auto& Arm : S.Arms)
                                                 {
                                                     Out.push_back(Indent + "  arm pats=" + std::to_string(Arm.Patterns.size()));
                                                     for (const auto& Pattern : Arm.Patterns)
                                                     {
                                                         Out.push_back(Indent + "    pattern=" + std::to_string(static_cast<int>(Pattern.Kind)) + ":" + stableConstVal(Pattern.LowOrSingle) + ".." + stableConstVal(Pattern.HighBound));
                                                     }
                                                     emitStmt(Arm.Body, Indent + "    ", Out);
                                                 }
                                                 if (S.DefaultBlock != nullptr)
                                                 {
                                                     Out.push_back(Indent + "  default");
                                                     emitStmt(S.DefaultBlock, Indent + "    ", Out);
                                                 }
                                             },
                                             [&](const hir::HirReturnStmt& S)
                                             {
                                                 Out.push_back(Indent + "return from=" + remapScope(S.FromScope) + " " + formatExpr(S.Value) + " transfer=" + std::to_string(static_cast<int>(S.TransferKind)) + " ctor=" + method(S.CopyCtorMethod) + " temps=" + temporaries(S.StmtTemporaries) + Orig);
                                             },
                                             [&](const hir::HirJumpStmt& S)
                                             {
                                                 Out.push_back(Indent + std::string(S.kind() == hir::HirStmtKind::Break ? "break " : "continue ") + remapScope(S.FromScope) + "->" + remapScope(S.TargetScope) + " " + remapTarget(S.TargetLoopOrSwitchId) + Orig);
                                             },
                                             [&](const hir::HirDeferRegStmt& S)
                                             {
                                                 Out.push_back(Indent + "defer_reg " + remapScope(S.Scope) + " action#" + std::to_string(S.ActionIndex));
                                             },
                                             [&](const hir::HirYieldStmt& S)
                                             {
                                                 Out.push_back(Indent + "yield " + remapSuspend(S.SuspendId) + " " + formatExpr(S.Value) + " temps=" + temporaries(S.StmtTemporaries) + Orig);
                                             },
                                             [&](const hir::HirRollbackClassVptrStmt& S)
                                             {
                                                 Out.push_back(Indent + "rollback_vptr " + remapSlot(S.SelfSlot) + " " + stableTypeKey(S.TargetBaseClass));
                                             },
                                             [&](const hir::HirUnreachableStmt&)
                                             {
                                                 Out.push_back(Indent + "unreachable" + Orig);
                                             },
                                         });
                }

                const sema::SemaSession& Session;
                const HirSnapshotOptions& Options;
                const sema::TypeKeyEncoder Encoder;
                std::unordered_map<core::SourceId, std::string> SourceOrigins;
                std::unordered_map<std::uint32_t, std::size_t> ExpansionRemap;
                std::unordered_map<std::uint32_t, std::size_t> LexicalRemap;
                std::unordered_map<std::uint32_t, std::size_t> FragmentRemap;
                std::unordered_map<std::uint32_t, std::size_t> ViewRemap;
                std::unordered_map<std::uint32_t, std::size_t> SlotRemap;
                std::unordered_map<std::uint32_t, std::size_t> ScopeRemap;
                std::unordered_map<std::uint32_t, std::size_t> FlagRemap;
                std::unordered_map<std::uint32_t, std::size_t> SuspendRemap;
                std::unordered_map<std::uint32_t, std::size_t> TargetRemap;
                std::unordered_map<const hir::HirExpr*, std::size_t> ExprLinkRemap;
                std::unordered_map<std::uint32_t, std::size_t> AttrSlotRemap;
                std::unordered_map<std::uint32_t, std::size_t> ReadonlySlotRemap;
        };
    } // namespace

    HirCanonicalSnapshot HirSnapshotComparer::captureModule(const sema::SemaSession& Session, const hir::HirModule& Module, const HirSnapshotOptions& Options)
    {
        SnapshotBuilder Builder(Session, Options);
        HirCanonicalSnapshot Snap;
        Snap.PackageName = Session.options().CurrentPackageName;
        Snap.ModulePath = std::string(Module.canonicalPath());

        Snap.Functions.reserve(Module.functions().size());
        for (const hir::HirFuncBody* Body : Module.functions())
        {
            if (Body != nullptr)
            {
                Snap.Functions.push_back(Builder.captureFunctionBody(*Body));
            }
        }
        std::sort(Snap.Functions.begin(), Snap.Functions.end(), [](const HirFunctionSnapshot& A, const HirFunctionSnapshot& B)
                  {
                      if (A.CanonicalKey != B.CanonicalKey)
                      {
                          return A.CanonicalKey < B.CanonicalKey;
                      }
                      if (A.WrapLayerDepth != B.WrapLayerDepth)
                      {
                          return A.WrapLayerDepth < B.WrapLayerDepth;
                      }
                      return static_cast<std::uint8_t>(A.SynthTag) < static_cast<std::uint8_t>(B.SynthTag);
                  });

        for (const auto& G : Module.globals())
        {
            auto Line = makeClassicStream();
            Line << "global " << Builder.stableDeclKey(G.GlobalDef, G.HostInstanceKey) << " kind=" << static_cast<int>(G.InitKind);
            Line << " type=" << Builder.stableTypeKey(G.Type) << " align=" << G.ExplicitAlign << " const=" << G.IsConst << " mutable=" << G.HasInteriorMutability << " link=" << G.IsLinkImport << G.IsLinkExport << "/" << static_cast<int>(G.LinkAbi) << " exit=" << G.NeedsExitDestructor;
            if (G.DynamicInitBody != nullptr)
            {
                const auto Init = Builder.captureFunctionBody(*G.DynamicInitBody);
                for (const auto& Step : Init.Lines)
                {
                    Line << " init=" << std::quoted(Step);
                }
            }
            if (G.MaterializedInit.valid())
            {
                Line << " val=" << Builder.stableConstVal(G.MaterializedInit);
            }
            Snap.GlobalInitLines.push_back(Line.str());
        }
        std::sort(Snap.GlobalInitLines.begin(), Snap.GlobalInitLines.end());

        for (const auto& Entry : Module.dynamicInitEntries())
        {
            Snap.GlobalInitLines.push_back("dynamic " + Builder.stableDeclKey(Entry.TargetDecl, Entry.InstanceKey) + " order=" + std::to_string(Entry.ExpandedOrder));
        }
        for (const auto& Hook : Module.initHooks())
        {
            auto Line = makeClassicStream();
            Line << "init_hook " << Builder.stableDeclKey(Hook.HookFuncDef, nullptr) << " prio=" << Hook.Priority << " order=" << Hook.ExpandedOrder;
            Snap.InitHookLines.push_back(Line.str());
        }
        Snap.CaptureError = std::move(Builder.Error);
        return Snap;
    }

    HirCanonicalSnapshot HirSnapshotComparer::captureFunction(const sema::SemaSession& Session, const hir::HirFuncBody& Body, const HirSnapshotOptions& Options)
    {
        SnapshotBuilder Builder(Session, Options);
        HirCanonicalSnapshot Snap;
        Snap.PackageName = Session.options().CurrentPackageName;
        Snap.Functions.push_back(Builder.captureFunctionBody(Body));
        Snap.CaptureError = std::move(Builder.Error);
        return Snap;
    }

    HirSnapshotDiff HirSnapshotComparer::compare(const HirCanonicalSnapshot& Left, const HirCanonicalSnapshot& Right)
    {
        if (!Left.CaptureError.empty() || !Right.CaptureError.empty())
        {
            return HirSnapshotDiff{false, "<module>", "capture", Left.CaptureError, Right.CaptureError};
        }
        const auto CompareLines = [](std::string_view Function, std::string_view Node, const std::vector<std::string>& A, const std::vector<std::string>& B)
        {
            const auto Mismatch = std::ranges::mismatch(A, B);
            if (Mismatch.in1 == A.end() && Mismatch.in2 == B.end())
            {
                return HirSnapshotDiff{};
            }
            const auto Index = static_cast<std::size_t>(Mismatch.in1 - A.begin());
            return HirSnapshotDiff{false, std::string(Function), std::string(Node) + "[" + std::to_string(Index) + "]", Mismatch.in1 == A.end() ? "<eof>" : *Mismatch.in1, Mismatch.in2 == B.end() ? "<eof>" : *Mismatch.in2};
        };
        if (Left.PackageName != Right.PackageName || Left.ModulePath != Right.ModulePath)
        {
            return HirSnapshotDiff{false, "<module>", "module.identity", Left.PackageName + "::" + Left.ModulePath, Right.PackageName + "::" + Right.ModulePath};
        }
        const std::size_t FnCount = std::min(Left.Functions.size(), Right.Functions.size());
        for (std::size_t I = 0U; I < FnCount; ++I)
        {
            const auto& LF = Left.Functions[I];
            const auto& RF = Right.Functions[I];
            if (LF.CanonicalKey != RF.CanonicalKey || LF.WrapLayerDepth != RF.WrapLayerDepth || LF.SynthTag != RF.SynthTag)
            {
                const auto Describe = [](const HirFunctionSnapshot& F)
                {
                    return F.CanonicalKey + " wrap=" + std::to_string(F.WrapLayerDepth) + " synth=" + std::string(hir::synthLifecycleTagName(F.SynthTag));
                };
                return HirSnapshotDiff{false, LF.CanonicalKey, "function[" + std::to_string(I) + "].header", Describe(LF), Describe(RF)};
            }
            if (auto Diff = CompareLines(LF.CanonicalKey, "line", LF.Lines, RF.Lines); !Diff.Equal)
            {
                return Diff;
            }
        }
        if (Left.Functions.size() != Right.Functions.size())
        {
            return HirSnapshotDiff{false, "<module>", "functions.size", std::to_string(Left.Functions.size()), std::to_string(Right.Functions.size())};
        }
        if (auto Diff = CompareLines("<module>", "globals", Left.GlobalInitLines, Right.GlobalInitLines); !Diff.Equal)
        {
            return Diff;
        }
        return CompareLines("<module>", "init_hooks", Left.InitHookLines, Right.InitHookLines);
    }
} // namespace ink::toolchain::inspect
