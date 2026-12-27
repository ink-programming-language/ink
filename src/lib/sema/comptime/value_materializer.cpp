#include "ink/sema/comptime/value_materializer.h"

#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <set>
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
                core::SourceId Source;
                core::SourceRange Span;
                std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> CheckedBases;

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

                // A relocation supplied by a producer other than the expression
                // folder must still identify a legal typed subobject. Padding
                // and the address space reserved for a zero-length array are
                // not elements. Packed access remains packed even at offset 0.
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

                // A static address does not require a static initializer. Even
                // an imported object has a stable address without a local value.
                bool pointer(const ComptimeValue& Value, const hir::SemType& T)
                {
                    INK_RETURN_IF(Value.Kind == Kind::NullPtr, true);
                    INK_RETURN_IF(!T.IsConstQual, reject<core::DiagnosticKind::SemaMaterializeMutablePtrForbidden>());
                    INK_RETURN_IF(Value.Kind != Kind::StaticGlobalAddr, invalidSource());
                    const auto Addr = Value.globalAddrValue();
                    const auto* Header = Session.findLoadedDeclHeader(Addr.GlobalDef);
                    INK_RETURN_IF(!Header || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField), invalidSource());
                    const auto* Var = Session.readGlobalDeclType(Addr.GlobalDef, Source, Span, Addr.HostInstance);
                    INK_RETURN_IF(!Var || !Var->Type.valid(), invalidSource());
                    if (Addr.ByteOffset != 0U || Var->Type != T.ElementType)
                    {
                        INK_RETURN_IF(!isSubobject(Var->Type, Addr.ByteOffset, T.ElementType), invalidSource());
                    }
                    INK_RETURN_IF(!Header->IsComptime, true);
                    INK_RETURN_IF(Var->Mutability != frontend::ast::MutabilityKind::Const, invalidSource());
                    return checkReadonlyCopy(Addr.GlobalDef, Addr.HostInstance, Var->Type);
                }

                bool slice(ComptimeValue& Value, const hir::SemType& T)
                {
                    INK_RETURN_IF(Value.Kind != Kind::StaticGlobalSlice, invalidSource());
                    const auto View = Value.globalSliceValue();
                    if (View.Length == 0U)
                    {
                        Value = ComptimeValue::makeGlobalSlice(Value.Type, {}, nullptr, 0U);
                        return true;
                    }
                    INK_RETURN_IF(!T.IsConstQual, reject<core::DiagnosticKind::SemaMaterializeMutablePtrForbidden>());
                    const auto* Header = Session.findLoadedDeclHeader(View.GlobalDef);
                    INK_RETURN_IF(!Header || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField), invalidSource());
                    const auto* Base = Session.readGlobalDeclType(View.GlobalDef, Source, Span, View.HostInstance);
                    INK_RETURN_IF(!Base || !Base->Type.valid() || Base->Mutability != frontend::ast::MutabilityKind::Const, invalidSource());
                    const auto& Array = Session.typeTable().get(Base->Type);
                    INK_RETURN_IF(Array.Kind != SemTypeKind::Array || Array.ElementType != T.ElementType || hir::hasTypeFlag(Array.Flags, hir::TypeFlags::HasInteriorMutability), invalidSource());
                    INK_RETURN_IF(View.Offset > Array.ArrayCount || View.Length > Array.ArrayCount - View.Offset, invalidSource());
                    INK_RETURN_IF(Header->IsComptime, checkReadonlyCopy(View.GlobalDef, View.HostInstance, Base->Type));
                    const auto* Attrs = Session.readDecodedHeaderAttrs(View.GlobalDef, Source, Span);
                    INK_RETURN_IF((Attrs && Attrs->IsLinkImport) || (!Attrs && Header->requiresAttributeDecode()), invalidSource());
                    const auto Key = QueryKey::makeDecl(QueryKind::GlobalInitValue, View.GlobalDef, View.HostInstance);
                    if (!Session.queryEngine().isActiveOnStack(Key))
                    {
                        Session.queryEngine().recordDependency(Key, Source, Span);
                    }
                    const bool Static = IsStaticSource ? IsStaticSource(View.GlobalDef, View.HostInstance) : Session.findMaterializedGlobalInit(View.GlobalDef, View.HostInstance).has_value();
                    return Static || invalidSource();
                }

                bool integer(const ComptimeValue& Value, const hir::SemType& Storage) const
                {
                    const auto Expected = hir::isSignedIntegerType(Storage) ? Kind::SignedInt : Kind::UnsignedInt;
                    return (Value.Kind == Expected && Value.intValue().bitWidth() == hir::integerBitWidth(Storage, Session.target())) || invalidValue(Value.Type);
                }

                bool nominal(ComptimeValue& Value, const hir::SemType& T)
                {
                    const auto* Info = Session.layoutTable().findNominalInfo(Value.Type);
                    INK_RETURN_IF(!Info, invalidValue(Value.Type));
                    if (Info->EnumTagType.valid())
                    {
                        // Enum payloads use the logical tag, even when storage
                        // is narrower. A value must name an actual variant.
                        // In particular, an explicitly tagged empty enum still
                        // has no valid bit pattern.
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
                        return Value.Kind == Kind::String || invalidValue(Type);
                    case SemTypeKind::Int:
                    case SemTypeKind::UInt:
                    case SemTypeKind::ISize:
                    case SemTypeKind::USize:
                        return integer(Value, T);
                    case SemTypeKind::Float32:
                        INK_RETURN_IF(Value.Kind != Kind::Float32, invalidValue(Type));
                        if (std::isnan(Value.float32Value()))
                        {
                            Value = ComptimeValue::makeFloat32(Type, std::bit_cast<float>(std::uint32_t{0x7FC00000U}));
                        }
                        return true;
                    case SemTypeKind::Float64:
                        INK_RETURN_IF(Value.Kind != Kind::Float64, invalidValue(Type));
                        if (std::isnan(Value.float64Value()))
                        {
                            Value = ComptimeValue::makeFloat64(Type, std::bit_cast<double>(std::uint64_t{0x7FF8000000000000ULL}));
                        }
                        return true;
                    case SemTypeKind::Function:
                        {
                            INK_RETURN_IF(Value.Kind == Kind::NullPtr, true);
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
                            // A static entry may be named through func_ptr. Only
                            // that spelling differs from the declaration. Use
                            // canonical type identity for all signature data.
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
        INK_RETURN_IF(!checkTypeAdmissible(StaticType, Target, Source, Span), std::nullopt);
        // Canonicalization is confined to the detached snapshot. A failed
        // projection must never mutate a compile-time value or publish a prefix.
        ComptimeValue Result = Value;
        Snapshot State{*this, Session, IsStaticSource, Source, Span, {}};
        INK_RETURN_IF(!State.extract(Result, StaticType), std::nullopt);
        return Session.constValPool().intern(std::move(Result));
    }
} // namespace ink::sema
