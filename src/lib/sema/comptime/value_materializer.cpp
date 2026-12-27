#include "ink/sema/comptime/value_materializer.h"

#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/sema/comptime/comptime_alloc_table.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ink::sema
{
    namespace
    {
        using hir::SemTypeKind;
        using hir::TypeId;
        using Kind = ComptimeValueKind;

        struct Snapshot
        {
                const ValueMaterializer& Materializer;
                SemaSession& Session;
                const StaticSourceCheck& IsStaticSource;
                ComptimeAllocTable* Ledger = nullptr;
                core::SourceId Source;
                core::SourceRange Span;
                std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> CheckedBases;
                std::unordered_map<std::uint32_t, std::uint32_t> SealedStrings;
                std::vector<std::uint32_t> SealedDynamicAllocs;

                template <core::DiagnosticKind Error, typename... Args>
                bool reject(Args&&... Values) const
                {
                    Session.diagEmitter().reportError<Error>(Source, Span, std::forward<Args>(Values)...);
                    return false;
                }

                bool invalidValue(TypeId Type) const
                {
                    return reject<core::DiagnosticKind::SemaMaterializeTypeInadmissible>(formatTypeName(Session, Type), "constant does not match its static type");
                }

                bool invalidSource() const
                {
                    return reject<core::DiagnosticKind::SemaMaterializeNonStaticBorrow>();
                }

                // Register every live DynamicString first so views into those strings see the sealed identity regardless of member order.
                bool prescanDynamicStrings(const ComptimeValue& Value)
                {
                    if (Value.Kind == Kind::String && Value.IsDynamicStringHeap && Value.DynamicStringAllocId != ComptimeValue::InvalidIndex)
                    {
                        INK_RETURN_IF(!Ledger, invalidSource());
                        if (!SealedStrings.contains(Value.DynamicStringAllocId))
                        {
                            const auto Bytes = Ledger->readDynamicStringBytes(Value.DynamicStringAllocId);
                            INK_RETURN_IF(!Bytes, reject<core::DiagnosticKind::SemaComptimeDanglingBorrow>());
                            std::vector<std::uint8_t> Raw(Bytes->begin(), Bytes->end());
                            const auto BlobId = Session.constValPool().internReadonlyBytes(Raw);
                            ComptimeReadonlySlot Retained;
                            Retained.ElementType = Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned);
                            Retained.PackedElements = std::make_shared<const std::vector<std::uint8_t>>(std::move(Raw));
                            Retained.LogicalLength = Bytes->size();
                            static_cast<void>(Session.constValPool().retainStringBytes(Value.DynamicStringAllocId, std::move(Retained)));
                            SealedStrings.emplace(Value.DynamicStringAllocId, BlobId);
                            SealedDynamicAllocs.push_back(Value.DynamicStringAllocId);
                        }
                    }
                    if (Value.InlineClosureEnv)
                    {
                        INK_RETURN_IF(!prescanDynamicStrings(*Value.InlineClosureEnv), false);
                    }
                    for (const auto& Child : Value.Elements)
                    {
                        INK_RETURN_IF(!prescanDynamicStrings(Child), false);
                    }
                    return true;
                }

                bool checkReadonlyCopy(hir::DefId Def, const hir::MonomorphKey* Instance, TypeId Type)
                {
                    // Equal constants at different declarations have distinct
                    // runtime addresses. Intern their payloads, never their
                    // storage identities. A back edge just reads the symbol.
                    auto& Queries = Session.queryEngine();
                    const auto Key = QueryKey::makeDecl(QueryKind::GlobalInitValue, Def, Instance);
                    if (!CheckedBases.emplace(InstantiatedDeclKey{Def, Instance}).second)
                    {
                        Queries.recordDependency(Key, Source, Span);
                        return true;
                    }
                    QueryGuard Guard(Queries, Key, Source, Span);
                    INK_RETURN_IF(Guard.enterResult() == QueryEnterResult::CacheHitCompleted, Session.findMaterializedGlobalInit(Def, Instance).has_value());
                    INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, false);
                    const auto Constant = Session.findComptimeConstVal(Def, Instance);
                    Queries.recordDependency(QueryKey::makeDecl(QueryKind::ComptimeConstEval, Def, Instance), Source, Span, Constant.has_value());
                    INK_RETURN_IF(!Constant, invalidSource());
                    INK_RETURN_IF(!Materializer.checkTypeAdmissible(Type, MaterializeTargetKind::ReadonlyShared, Source, Span), false);
                    auto Copy = Session.constValPool().get(*Constant);
                    INK_RETURN_IF(!extract(Copy, Type), false);
                    Session.registerMaterializedGlobalInit(Def, Instance, Session.constValPool().intern(std::move(Copy)));
                    return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
                }

                bool isSubobject(TypeId Root, std::uint64_t Offset, TypeId Target) const
                {
                    const auto LayoutOf = [&](TypeId Type)
                    {
                        const auto* Layout = Session.findComputedLayout(Type);
                        Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::TypeLayoutCompute, Type), Source, Span, Layout != nullptr);
                        return Layout;
                    };
                    const auto* Goal = LayoutOf(Target);
                    const auto* Storage = LayoutOf(Root);
                    INK_RETURN_IF(!Goal || !Storage || !Goal->ByteAlign || Offset > Storage->ByteSize || Goal->ByteSize > Storage->ByteSize - Offset, false);
                    INK_RETURN_IF(Offset % Goal->ByteAlign || Storage->ByteAlign < Goal->ByteAlign, false);
                    using Projection = std::pair<TypeId, std::uint64_t>;
                    std::vector<Projection> Work{{Root, Offset}};
                    std::set<std::pair<std::uint32_t, std::uint64_t>> Seen;
                    while (!Work.empty())
                    {
                        const auto [Type, Pos] = Work.back();
                        Work.pop_back();
                        INK_RETURN_IF(Type == Target && Pos == 0U, true);
                        if (!Seen.emplace(Type.Index, Pos).second)
                        {
                            continue;
                        }
                        const auto& Value = Session.typeTable().get(Type);
                        if (Value.Kind == SemTypeKind::Array)
                        {
                            const auto* Element = LayoutOf(Value.ElementType);
                            if (Element && Element->ByteSize && Pos / Element->ByteSize < Value.ArrayCount)
                            {
                                Work.emplace_back(Value.ElementType, Pos % Element->ByteSize);
                            }
                            continue;
                        }
                        const auto* Layout = LayoutOf(Type);
                        if (!Layout || (Layout->IsPacked && Goal->ByteAlign > 1U))
                        {
                            continue;
                        }
                        for (const auto& Field : Layout->Fields)
                        {
                            if (!Field.IsRef && Pos >= Field.ByteOffset && Pos - Field.ByteOffset < Field.ByteSize)
                            {
                                Work.emplace_back(Field.FieldType, Pos - Field.ByteOffset);
                            }
                        }
                    }
                    return false;
                }

                bool validateStaticGlobalPointer(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance, std::uint64_t ByteOffset, const hir::SemType& T)
                {
                    const auto* Header = Session.findLoadedDeclHeader(GlobalDef);
                    INK_RETURN_IF(!Header || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField), invalidSource());
                    const auto* Var = Session.readGlobalDeclType(GlobalDef, Source, Span, HostInstance);
                    INK_RETURN_IF(!Var || !Var->Type.valid(), invalidSource());
                    if (ByteOffset != 0U || Var->Type != T.ElementType)
                    {
                        INK_RETURN_IF(!isSubobject(Var->Type, ByteOffset, T.ElementType), invalidSource());
                    }
                    INK_RETURN_IF(!Header->IsComptime, true);
                    INK_RETURN_IF(Var->Mutability != frontend::ast::MutabilityKind::Const, invalidSource());
                    return checkReadonlyCopy(GlobalDef, HostInstance, Var->Type);
                }

                bool pointer(ComptimeValue& Value, const hir::SemType& T)
                {
                    INK_RETURN_IF(Value.Kind == Kind::NullPtr, true);
                    if (Value.Kind == Kind::Pointer)
                    {
                        const auto& Ptr = Value.PtrPayload;
                        if (Ptr.isNull())
                        {
                            Value = ComptimeValue::makeNullPtr(Value.Type);
                            return true;
                        }
                        INK_RETURN_IF(!T.IsConstQual, reject<core::DiagnosticKind::SemaMaterializeMutablePtrForbidden>());
                        if (Ptr.Origin == PtrOriginKind::StaticGlobal || Ptr.Origin == PtrOriginKind::ComptimeReadonlyCopy)
                        {
                            INK_RETURN_IF(!Ptr.TargetSymbolDef.valid(), invalidSource());
                            INK_RETURN_IF(!validateStaticGlobalPointer(Ptr.TargetSymbolDef, Ptr.TargetInstance, Ptr.Position.ByteOffset, T), false);
                            Value = ComptimeValue::makeGlobalAddr(Value.Type, Ptr.TargetSymbolDef, Ptr.TargetInstance, Ptr.Position.ByteOffset);
                            return true;
                        }
                        if (Ptr.Origin == PtrOriginKind::StaticReadonlyBytes)
                        {
                            const auto Bytes = Session.constValPool().getReadonlyBytes(Ptr.AllocOrBlobId);
                            INK_RETURN_IF(T.ElementType != Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned) || Ptr.Position.ByteOffset >= Bytes.size(), invalidSource());
                            Value.PtrPayload.BorrowChain.clear();
                            Value.PtrPayload.IsReadonly = true;
                            return true;
                        }
                        return invalidSource();
                    }
                    INK_RETURN_IF(!T.IsConstQual, reject<core::DiagnosticKind::SemaMaterializeMutablePtrForbidden>());
                    INK_RETURN_IF(Value.Kind != Kind::StaticGlobalAddr, invalidSource());
                    const auto Addr = Value.globalAddrValue();
                    return validateStaticGlobalPointer(Addr.GlobalDef, Addr.HostInstance, Addr.ByteOffset, T);
                }

                bool validateStaticGlobalSlice(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance, std::uint64_t Offset, std::uint64_t Length, const hir::SemType& T)
                {
                    const auto* Header = Session.findLoadedDeclHeader(GlobalDef);
                    INK_RETURN_IF(!Header || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField), invalidSource());
                    const auto* Base = Session.readGlobalDeclType(GlobalDef, Source, Span, HostInstance);
                    INK_RETURN_IF(!Base || !Base->Type.valid() || Base->Mutability != frontend::ast::MutabilityKind::Const, invalidSource());
                    const auto& Array = Session.typeTable().get(Base->Type);
                    INK_RETURN_IF(Array.Kind != SemTypeKind::Array || Array.ElementType != T.ElementType || hir::hasTypeFlag(Array.Flags, hir::TypeFlags::HasInteriorMutability), invalidSource());
                    INK_RETURN_IF(Offset > Array.ArrayCount || Length > Array.ArrayCount - Offset, invalidSource());
                    INK_RETURN_IF(Header->IsComptime, checkReadonlyCopy(GlobalDef, HostInstance, Base->Type));
                    const auto* Attrs = Session.readDecodedHeaderAttrs(GlobalDef, Source, Span);
                    INK_RETURN_IF((Attrs && Attrs->IsLinkImport) || (!Attrs && Header->requiresAttributeDecode()), invalidSource());
                    const auto Key = QueryKey::makeDecl(QueryKind::GlobalInitValue, GlobalDef, HostInstance);
                    if (!Session.queryEngine().isActiveOnStack(Key))
                    {
                        Session.queryEngine().recordDependency(Key, Source, Span);
                    }
                    const bool Static = IsStaticSource ? IsStaticSource(GlobalDef, HostInstance) : Session.findMaterializedGlobalInit(GlobalDef, HostInstance).has_value();
                    return Static || invalidSource();
                }

                bool slice(ComptimeValue& Value, const hir::SemType& T)
                {
                    if (Value.Kind == Kind::SliceView)
                    {
                        if (Value.SliceLen == 0U)
                        {
                            Value = ComptimeValue::makeGlobalSlice(Value.Type, {}, nullptr, 0U);
                            return true;
                        }
                        INK_RETURN_IF(!T.IsConstQual, reject<core::DiagnosticKind::SemaMaterializeMutablePtrForbidden>());
                        const auto& Base = Value.PtrPayload;
                        if (Base.Origin == PtrOriginKind::StaticGlobal || Base.Origin == PtrOriginKind::ComptimeReadonlyCopy)
                        {
                            INK_RETURN_IF(!Base.TargetSymbolDef.valid(), invalidSource());
                            INK_RETURN_IF(!validateStaticGlobalSlice(Base.TargetSymbolDef, Base.TargetInstance, Base.Position.SlotIndex, Value.SliceLen, T), false);
                            Value = ComptimeValue::makeGlobalSlice(Value.Type, Base.TargetSymbolDef, Base.TargetInstance, Value.SliceLen, Base.Position.SlotIndex);
                            return true;
                        }
                        if (Base.Origin == PtrOriginKind::StaticReadonlyBytes)
                        {
                            const auto Bytes = Session.constValPool().getReadonlyBytes(Base.AllocOrBlobId);
                            INK_RETURN_IF(T.ElementType != Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned) || Base.Position.ByteOffset > Bytes.size() || Value.SliceLen > Bytes.size() - Base.Position.ByteOffset, invalidSource());
                            Value.PtrPayload.BorrowChain.clear();
                            Value.PtrPayload.IsReadonly = true;
                            return true;
                        }
                        // A slice viewing a DynamicString that was sealed in the same graph is allowed via StaticReadonlyBytes.
                        if (Base.Origin == PtrOriginKind::ComptimeHeap && Ledger)
                        {
                            if (const auto Err = Ledger->validateBorrowChain(Base, Source, Span))
                            {
                                static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(*Err));
                                return false;
                            }
                            if (const auto SealedIt = SealedStrings.find(Base.AllocOrBlobId); SealedIt != SealedStrings.end())
                            {
                                const auto Bytes = Session.constValPool().getReadonlyBytes(SealedIt->second);
                                INK_RETURN_IF(T.ElementType != Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned) || Base.Position.ByteOffset > Bytes.size() || Value.SliceLen > Bytes.size() - Base.Position.ByteOffset, invalidSource());
                                ConstPtrVal SealedPtr;
                                SealedPtr.Origin = PtrOriginKind::StaticReadonlyBytes;
                                SealedPtr.AllocOrBlobId = SealedIt->second;
                                SealedPtr.Position.ByteOffset = Base.Position.ByteOffset;
                                SealedPtr.Position.SlotIndex = Base.Position.SlotIndex;
                                SealedPtr.IsReadonly = true;
                                Value = ComptimeValue::makeSliceView(Value.Type, std::move(SealedPtr), Value.SliceLen);
                                return true;
                            }
                        }
                        return invalidSource();
                    }
                    INK_RETURN_IF(Value.Kind != Kind::StaticGlobalSlice, invalidSource());
                    const auto View = Value.globalSliceValue();
                    if (View.Length == 0U)
                    {
                        Value = ComptimeValue::makeGlobalSlice(Value.Type, {}, nullptr, 0U);
                        return true;
                    }
                    INK_RETURN_IF(!T.IsConstQual, reject<core::DiagnosticKind::SemaMaterializeMutablePtrForbidden>());
                    return validateStaticGlobalSlice(View.GlobalDef, View.HostInstance, View.Offset, View.Length, T);
                }

                bool integer(const ComptimeValue& Value, const hir::SemType& Storage) const
                {
                    const auto Expected = hir::isSignedIntegerType(Storage) ? Kind::SignedInt : Kind::UnsignedInt;
                    return (Value.Kind == Expected && Value.intValue().bitWidth() == hir::integerBitWidth(Storage, Session.target())) || invalidValue(Value.Type);
                }

                bool nominal(ComptimeValue& Value, const hir::SemType& T)
                {
                    if (Value.Kind == Kind::RuntimeTypeInfoVal)
                    {
                        const auto RttiDef = Session.wellKnownItems().tryGet(WellKnownItemKind::RuntimeTypeInfoStruct);
                        return (RttiDef && T.NominalDef == *RttiDef && Value.metaTypeValue().valid()) || invalidValue(Value.Type);
                    }
                    const auto* Info = Session.layoutTable().findNominalInfo(Value.Type);
                    INK_RETURN_IF(!Info, invalidValue(Value.Type));
                    if (Info->EnumTagType.valid())
                    {
                        INK_RETURN_IF(!integer(Value, Session.typeTable().get(Info->EnumTagType)), false);
                        const auto Bits = Value.intValue().tryGetUInt64();
                        return (Bits && std::ranges::contains(Info->EnumVariants, *Bits, &hir::EnumVariantMeta::DiscriminantBits)) || invalidValue(Value.Type);
                    }
                    const auto* Header = Session.findLoadedDeclHeader(T.NominalDef);
                    if (Header && Header->Kind == SemDeclKind::Union)
                    {
                        const auto Index = Value.ActiveUnionFieldIndex;
                        INK_RETURN_IF(Value.Kind != Kind::Union || Index >= Info->Fields.size() || Value.Elements.size() != 1U, reject<core::DiagnosticKind::SemaMaterializeInactiveUnion>(formatTypeName(Session, Value.Type)));
                        return extract(Value.Elements.front(), Info->Fields[Index].FieldType);
                    }
                    INK_RETURN_IF(Value.Kind != Kind::Aggregate || Value.Elements.size() != Info->Fields.size(), invalidValue(Value.Type));
                    for (std::size_t I = 0U; I < Value.Elements.size(); ++I)
                    {
                        INK_RETURN_IF(!extract(Value.Elements[I], Info->Fields[I].FieldType), false);
                    }
                    return true;
                }

                bool extract(ComptimeValue& Value, TypeId Type)
                {
                    INK_RETURN_IF(Value.Type != Type, invalidValue(Type));
                    const auto& T = Session.typeTable().get(Type);
                    INK_RETURN_IF(Value.IsArrayRepeat && T.Kind != SemTypeKind::Array, invalidValue(Type));
                    if (Value.Kind == Kind::Uninitialized && T.NominalDef.valid())
                    {
                        const auto* Header = Session.findLoadedDeclHeader(T.NominalDef);
                        INK_RETURN_IF(Header && Header->Kind == SemDeclKind::Union, reject<core::DiagnosticKind::SemaMaterializeInactiveUnion>(formatTypeName(Session, Type)));
                    }
                    INK_RETURN_IF(Value.Kind == Kind::Uninitialized, reject<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>());
                    switch (T.Kind)
                    {
                    case SemTypeKind::Bool:
                        return Value.Kind == Kind::Bool || invalidValue(Type);
                    case SemTypeKind::Char:
                        return (Value.Kind == Kind::Char && core::isUnicodeScalarValue(Value.charValue())) || invalidValue(Type);
                    case SemTypeKind::String:
                        INK_RETURN_IF(Value.Kind != Kind::String, invalidValue(Type));
                        if (Value.IsDynamicStringHeap && Value.DynamicStringAllocId != ComptimeValue::InvalidIndex)
                        {
                            const auto SealedIt = SealedStrings.find(Value.DynamicStringAllocId);
                            INK_RETURN_IF(SealedIt == SealedStrings.end(), invalidSource());
                            const auto Bytes = Session.constValPool().getReadonlyBytes(SealedIt->second);
                            Value = ComptimeValue::makeReadonlyBlobString(Type, SealedIt->second, std::string(reinterpret_cast<const char*>(Bytes.data()), Bytes.size()));
                        }
                        else
                        {
                            Value.IsReadonly = true;
                        }
                        return true;
                    case SemTypeKind::Int:
                    case SemTypeKind::UInt:
                    case SemTypeKind::ISize:
                    case SemTypeKind::USize:
                        return integer(Value, T);
                    case SemTypeKind::Float32:
                        INK_RETURN_IF(Value.Kind != Kind::Float32, invalidValue(Type));
                        if (std::isnan(Value.float32Value()))
                        {
                            Value = ComptimeValue::makeFloat32Bits(Type, 0x7FC00000U);
                        }
                        return true;
                    case SemTypeKind::Float64:
                        INK_RETURN_IF(Value.Kind != Kind::Float64, invalidValue(Type));
                        if (std::isnan(Value.float64Value()))
                        {
                            Value = ComptimeValue::makeFloat64Bits(Type, 0x7FF8000000000000ULL);
                        }
                        return true;
                    case SemTypeKind::Function:
                        {
                            INK_RETURN_IF(Value.Kind == Kind::NullPtr, true);
                            if (Value.Kind == Kind::Pointer || Value.Kind == Kind::FuncValue)
                            {
                                const auto& Entry = Value.PtrPayload;
                                if (Entry.isNull())
                                {
                                    Value = ComptimeValue::makeNullPtr(Type);
                                    return true;
                                }
                                if (Value.Kind == Kind::FuncValue && (!Value.ClosureEnvPtr.isNull() || Value.InlineClosureEnv))
                                {
                                    return invalidValue(Type);
                                }
                                if (Entry.Origin == PtrOriginKind::FunctionSym)
                                {
                                    if (Entry.ClosureEntry)
                                    {
                                        Value = ComptimeValue::makeClosureEntry(Type, Entry.ClosureEntry->ClosureType, Entry.ClosureEntry->TargetFuncType);
                                    }
                                    else
                                    {
                                        Value = ComptimeValue::makeFuncSym(Type, Entry.TargetSymbolDef, Entry.TargetInstance);
                                    }
                                }
                            }
                            if (Value.Kind == Kind::ClosureEntry)
                            {
                                const auto Entry = Value.closureEntryValue();
                                INK_RETURN_IF(!T.FuncSig || !hir::isSingleSlotFunction(*T.FuncSig) || Entry.TargetFuncType != Type, invalidValue(Type));
                                const auto& ClosureInfo = Session.typeTable().get(Entry.ClosureType);
                                return (ClosureInfo.Kind == SemTypeKind::Closure && ClosureInfo.ClosureCaptures.empty() && !ClosureInfo.IsComptimeLambda) || invalidValue(Type);
                            }
                            INK_RETURN_IF(Value.Kind != Kind::FuncSym, invalidValue(Type));
                            const auto Sym = Value.funcSymValue();
                            const auto* Header = Session.findLoadedDeclHeader(Sym.FuncDef);
                            const auto* Detail = Session.readFunctionSignature(Sym.FuncDef, Source, Span, Sym.InstanceKey);
                            INK_RETURN_IF(!Header || Header->IsComptime || !Detail || Detail->IsComptimeOnly || Detail->Signature.HasReceiver || !T.FuncSig, invalidValue(Type));
                            auto Signature = Detail->Signature.CanonicalSig;
                            Signature.Spelling = T.FuncSig->Spelling;
                            return Session.typeTable().internFunc(Signature) == Type || invalidValue(Type);
                        }
                    case SemTypeKind::Pointer:
                        return pointer(Value, T);
                    case SemTypeKind::Slice:
                        return slice(Value, T);
                    case SemTypeKind::Array:
                        INK_RETURN_IF(Value.Kind != Kind::Aggregate, invalidValue(Type));
                        if (Value.PackedElements)
                        {
                            return true;
                        }
                        INK_RETURN_IF(Value.IsArrayRepeat ? T.ArrayCount == 0U || Value.Elements.size() != 1U : T.ArrayCount != Value.Elements.size(), invalidValue(Type));
                        for (auto& Element : Value.Elements)
                        {
                            INK_RETURN_IF(!extract(Element, T.ElementType), false);
                        }
                        return true;
                    case SemTypeKind::Tuple:
                        INK_RETURN_IF(Value.Kind != Kind::Aggregate || Value.Elements.size() != T.TupleElements.size(), invalidValue(Type));
                        for (std::size_t I = 0U; I < Value.Elements.size(); ++I)
                        {
                            INK_RETURN_IF(!extract(Value.Elements[I], T.TupleElements[I]), false);
                        }
                        return true;
                    case SemTypeKind::Nominal:
                    case SemTypeKind::NominalInstance:
                        return nominal(Value, T);
                    case SemTypeKind::Closure:
                        return (Value.Kind == Kind::Aggregate && Value.Elements.empty() && T.ClosureCaptures.empty() && !T.IsComptimeLambda) || invalidValue(Type);
                    default:
                        return invalidValue(Type);
                    }
                }
        };
    } // namespace

    ValueMaterializer::ValueMaterializer(SemaSession& Session, StaticSourceCheck IsStaticSource)
        : Session(Session),
          IsStaticSource(std::move(IsStaticSource))
    {
    }

    std::optional<hir::ConstValId> ValueMaterializer::materializeToRuntimeConst(const ComptimeValue& Value, TypeId StaticType, MaterializeTargetKind Target, core::SourceId Source, core::SourceRange Span) const
    {
        return materializeToRuntimeConst(Value, StaticType, Target, nullptr, Source, Span);
    }

    std::optional<hir::ConstValId> ValueMaterializer::materializeToRuntimeConst(const ComptimeValue& Value, TypeId StaticType, MaterializeTargetKind Target, ComptimeAllocTable* Ledger, core::SourceId Source, core::SourceRange Span) const
    {
        INK_RETURN_IF(!checkTypeAdmissible(StaticType, Target, Source, Span), std::nullopt);
        ComptimeValue Result = Value;
        Snapshot State{*this, Session, IsStaticSource, Ledger, Source, Span, {}, {}, {}};
        INK_RETURN_IF(!State.prescanDynamicStrings(Result), std::nullopt);
        INK_RETURN_IF(!State.extract(Result, StaticType), std::nullopt);
        // Only deduct sealed dynamic string blocks from the heap ledger once the entire snapshot succeeds.
        if (Ledger)
        {
            for (const std::uint32_t SealedAlloc : State.SealedDynamicAllocs)
            {
                Ledger->releaseSealedStringAlloc(SealedAlloc);
            }
        }
        return Session.constValPool().intern(std::move(Result));
    }
} // namespace ink::sema
