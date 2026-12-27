#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ink::sema
{
    namespace
    {
        using hir::SemTypeKind;
        using hir::TypeFlags;
        using hir::TypeId;

        struct LayoutRequest
        {
                TypeId Type;
                core::SourceId Source;
                core::SourceRange Span;
        };

        LayoutRequest requestForField(const SemaSession& Session, const hir::FieldMeta& Field, LayoutRequest Parent)
        {
            const auto* Header = Field.FieldDef.valid() ? Session.findLoadedDeclHeader(Field.FieldDef) : nullptr;
            return {Field.FieldType, Header ? Header->Origin.Source : Parent.Source, Header ? Header->Origin.Span : Parent.Span};
        }

        TypeId enumStorageType(const hir::TypeTable& Types, const hir::NominalTypeInfo& Info, const DeclAttrSummary* Attrs)
        {
            INK_RETURN_IF(Attrs && (Attrs->IsReprC || Attrs->ExplicitEnumTagType.valid()), Info.EnumTagType);
            INK_RETURN_IF(Info.EnumVariants.empty(), TypeId{});

            // The implicit semantic tag is always i64. Only the physical storage
            // may be narrowed, and a negative value makes the entire range signed.
            std::int64_t Min = 0;
            std::int64_t Max = 0;
            for (const auto& Variant : Info.EnumVariants)
            {
                const auto Value = std::bit_cast<std::int64_t>(Variant.DiscriminantBits);
                Min = std::min(Min, Value);
                Max = std::max(Max, Value);
            }
            const auto Sign = Min < 0 ? hir::Signedness::Signed : hir::Signedness::Unsigned;
            for (std::uint16_t Bits = 8U; Bits < 64U; Bits *= 2U)
            {
                const auto Limit = std::int64_t{1} << (Bits - (Min < 0 ? 1U : 0U));
                INK_RETURN_IF(Min >= -Limit && Max < Limit, Types.builtinInt(Bits, Sign));
            }
            return Types.builtinInt(64U, Sign);
        }

        bool checkFieldRepresentation(SemaSession& Session, LayoutRequest Owner, const hir::NominalTypeInfo& Info, const hir::TypeLayout& Layout)
        {
            const auto& Types = Session.typeTable();
            if (Layout.IsUnion && Layout.IsReprC && !hir::hasTypeFlag(Types.get(Owner.Type).Flags, TypeFlags::IsPlainUnion))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaReprCUnionNotPlain>(Owner.Source, Owner.Span, formatTypeName(Session, Owner.Type));
                return false;
            }
            INK_RETURN_IF(!Layout.IsPacked && !Layout.IsReprC, true);

            // Walk inline values only. A pointer, borrow or slice terminates this
            // search regardless of the representation of the referenced object.
            std::unordered_set<TypeId> Seen;
            std::vector<TypeId> Work;
            for (const auto& Field : Info.Fields)
            {
                Work.push_back(Field.FieldType);
                while (!Work.empty())
                {
                    const auto Type = Work.back();
                    Work.pop_back();
                    if (!Seen.insert(Type).second)
                    {
                        continue;
                    }
                    const auto& Value = Types.get(Type);
                    const auto* Inner = Session.layoutTable().findNominalInfo(Type);
                    if (Layout.IsReprC && Inner && Inner->EnumTagType.valid() && Inner->EnumVariants.empty())
                    {
                        const auto Request = requestForField(Session, Field, Owner);
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaFfiUnsafeType>(Request.Source, Request.Span, formatTypeName(Session, Type), hir::describeAbi(hir::AbiKind::C).DisplayName, "empty enum in a C representation");
                        return false;
                    }
                    if (Layout.IsPacked)
                    {
                        const bool HasConstructor = Inner && (Inner->HasUserConstructor || Inner->HasUserCopyCtor || !Inner->CompleteInitHookChain.empty());
                        if (HasConstructor || hir::hasTypeFlag(Value.Flags, TypeFlags::IsClass | TypeFlags::IsNonMovable) || !hir::hasTypeFlag(Value.Flags, TypeFlags::HasTrivialDrop))
                        {
                            const auto Request = requestForField(Session, Field, Owner);
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackedForbiddenField>(Request.Source, Request.Span, formatTypeName(Session, Owner.Type), core::NamePool::instance().text(Field.Name), formatTypeName(Session, Field.FieldType), "inline value requires aligned construction, copying or destruction");
                            return false;
                        }
                    }
                    if (Value.Kind == SemTypeKind::Array)
                    {
                        Work.push_back(Value.ElementType);
                    }
                    else if (Value.Kind == SemTypeKind::Tuple)
                    {
                        Work.insert(Work.end(), Value.TupleElements.begin(), Value.TupleElements.end());
                    }
                    else if (Inner)
                    {
                        for (const auto& Nested : Inner->Fields)
                        {
                            Work.push_back(Nested.FieldType);
                        }
                    }
                }
            }
            return true;
        }

        struct LayoutFrame
        {
                LayoutFrame(SemaSession& Session, LayoutRequest Input)
                    : Input(Input),
                      Guard(Session.queryEngine(), QueryKey::makeType(QueryKind::TypeLayoutCompute, Input.Type), Input.Source, Input.Span)
                {
                    Layout.Type = Input.Type;
                }

                LayoutRequest Input;
                QueryGuard Guard;
                hir::TypeLayout Layout;
                const hir::NominalTypeInfo* Nominal = nullptr;
                std::vector<LayoutRequest> Children;
                std::size_t Index = 0U;

                bool unavailable(SemaSession& Session) const
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnavailableTypeLayout>(Input.Source, Input.Span, formatTypeName(Session, Input.Type));
                    return false;
                }

                bool prepare(SemaSession& Session)
                {
                    auto& Types = Session.typeTable();
                    const auto& Value = Types.get(Input.Type);
                    switch (Value.Kind)
                    {
                    case SemTypeKind::Array:
                        Children.push_back({Value.ElementType, Input.Source, Input.Span});
                        break;
                    case SemTypeKind::Tuple:
                        for (TypeId Elem : Value.TupleElements)
                        {
                            Children.push_back({Elem, Input.Source, Input.Span});
                        }
                        break;
                    case SemTypeKind::Closure:
                        for (const hir::FieldMeta& Capture : Value.ClosureCaptures)
                        {
                            Children.push_back({Capture.FieldType, Input.Source, Input.Span});
                        }
                        break;
                    case SemTypeKind::String:
                    case SemTypeKind::Slice:
                        Nominal = Session.layoutTable().findNominalInfo(Input.Type);
                        if (Nominal == nullptr && Value.Kind == SemTypeKind::Slice && Value.NominalDef.valid())
                        {
                            if (const auto* SliceCont = Session.findExpandedContainer(Value.NominalDef, nullptr))
                            {
                                hir::NominalTypeInfo SliceInfo;
                                SliceInfo.Type = Input.Type;
                                std::vector<hir::FieldMeta> SliceFields;
                                const auto PtrTy = Types.internPointer(Value.ElementType, Value.IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut);
                                const auto USizeTy = Types.builtinSizeInt(hir::Signedness::Unsigned);
                                for (const hir::DefId MDef : SliceCont->OrderedDecls)
                                {
                                    const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                                    if (MHdr && MHdr->Kind == SemDeclKind::Field)
                                    {
                                        const std::string_view FName = core::NamePool::instance().text(MHdr->Name);
                                        const hir::TypeId FTy = FName == "data" ? PtrTy : USizeTy;
                                        SliceFields.push_back({MDef, Input.Type, MHdr->Name, FTy, 0U, false, false, false});
                                    }
                                }
                                if (SliceFields.size() == 2U)
                                {
                                    SliceInfo.Fields = SliceFields;
                                    Session.storeNominalInfo(Input.Type, SliceInfo);
                                    Nominal = Session.layoutTable().findNominalInfo(Input.Type);
                                }
                            }
                        }
                        break;
                    case SemTypeKind::Nominal:
                    case SemTypeKind::NominalInstance:
                        {
                            INK_RETURN_IF(hir::hasTypeFlag(Value.Flags, TypeFlags::IsOpaqueFfi | TypeFlags::IsInterface), true);
                            if (const auto WK = Session.wellKnownItems().identify(Value.NominalDef); WK.has_value() && WellKnownItems::isRuntimeReflectHandleKind(*WK))
                            {
                                break;
                            }
                            INK_RETURN_IF(!Session.layoutTable().findNominalInfo(Input.Type) && (Types.isTaskInstance(Input.Type) || Types.isGeneratorInstance(Input.Type, hir::GeneratorKind::Sync) || Types.isGeneratorInstance(Input.Type, hir::GeneratorKind::Async)), true);
                            Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Input.Type), Input.Source, Input.Span);
                            Nominal = Session.layoutTable().findNominalInfo(Input.Type);
                            INK_RETURN_IF(!Nominal, unavailable(Session));
                            const auto* Header = Session.findLoadedDeclHeader(Value.NominalDef);
                            const auto* Attrs = Session.readDecodedHeaderAttrs(Value.NominalDef, Input.Source, Input.Span);
                            INK_RETURN_IF(Header && Header->requiresAttributeDecode() && !Attrs, false);
                            Layout.IsUnion = Header && Header->Kind == SemDeclKind::Union;
                            Layout.IsPacked = Attrs && Attrs->IsPacked;
                            Layout.IsReprC = Attrs && Attrs->IsReprC;
                            if (Attrs && Attrs->ExplicitAlign != 0U)
                            {
                                Layout.ByteAlign = Attrs->ExplicitAlign;
                                Layout.RequiredAlign = Attrs->ExplicitAlign;
                            }
                            if (Nominal->EnumTagType.valid())
                            {
                                Layout.EnumStorageType = enumStorageType(Types, *Nominal, Attrs);
                                if (Layout.EnumStorageType.valid())
                                {
                                    Children.push_back({Layout.EnumStorageType, Input.Source, Input.Span});
                                }
                                break;
                            }
                            if (Nominal->DirectBaseType.valid())
                            {
                                Children.push_back({Nominal->DirectBaseType, Input.Source, Input.Span});
                            }
                            const std::size_t StartIdx = Nominal->DirectBaseType.valid() ? static_cast<std::size_t>(Nominal->DirectFieldStartIndex) : 0U;
                            for (std::size_t I = StartIdx; I < Nominal->Fields.size(); ++I)
                            {
                                Children.push_back(requestForField(Session, Nominal->Fields[I], Input));
                            }
                            break;
                        }
                    default:
                        break;
                    }
                    return true;
                }

                bool finish(SemaSession& Session)
                {
                    const auto& Types = Session.typeTable();
                    const auto& Value = Types.get(Input.Type);
                    const auto& Target = Session.target();
                    const auto PtrSize = static_cast<std::uint64_t>(Target.pointerByteWidth());
                    const auto PtrAlign = Target.pointerAlignment();
                    const auto SizeLimit = Target.maximumPointerSizeValue() >> 1U;
                    const auto TooLarge = [&]()
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaObjectSizeExceedsIsizeMax>(Input.Source, Input.Span, ">" + std::to_string(SizeLimit), formatTypeName(Session, Input.Type));
                        return false;
                    };
                    const auto Align = [SizeLimit](std::uint64_t& Offset, std::uint64_t Alignment)
                    {
                        INK_RETURN_IF(Alignment == 0U || Alignment > SizeLimit || Offset > SizeLimit, false);
                        const auto Padding = (Alignment - Offset % Alignment) % Alignment;
                        INK_RETURN_IF(Padding > SizeLimit - Offset, false);
                        Offset += Padding;
                        return true;
                    };

                    INK_RETURN_IF(Nominal && !checkFieldRepresentation(Session, Input, *Nominal, Layout), false);
                    // Indirect types inherit compile-time eligibility without a by-value
                    // child layout. Track the source flags even when there is no layout.
                    if (Value.Kind == SemTypeKind::Pointer || Value.Kind == SemTypeKind::Reference || Value.Kind == SemTypeKind::Slice || Value.Kind == SemTypeKind::Function)
                    {
                        for (const auto Type : Session.nominalFlagInputs(Input.Type))
                        {
                            Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Type), Input.Source, Input.Span);
                        }
                    }
                    INK_RETURN_IF(!Types.requiresTargetLayout(Input.Type), true);

                    std::vector<hir::FieldLayout> Fields;
                    if (const auto PrimSize = hir::primitiveByteSize(Value, Target))
                    {
                        Layout.ByteSize = *PrimSize;
                        switch (Value.Kind)
                        {
                        case SemTypeKind::Bool:
                            break;
                        case SemTypeKind::Char:
                        case SemTypeKind::Int:
                        case SemTypeKind::UInt:
                            Layout.ByteAlign = Target.integerAlignment(Value.BitWidth);
                            break;
                        case SemTypeKind::Float32:
                        case SemTypeKind::Float64:
                            Layout.ByteAlign = Target.floatAlignment(Value.BitWidth);
                            break;
                        case SemTypeKind::Function:
                            Layout.ByteAlign = Target.functionPointerAlignment();
                            break;
                        case SemTypeKind::Pointer:
                        case SemTypeKind::Reference:
                            if (hir::hasTypeFlag(Types.get(Value.ElementType).Flags, TypeFlags::IsInterface))
                            {
                                Layout.ByteSize = PtrSize * 2U;
                            }
                            [[fallthrough]];
                        default:
                            Layout.ByteAlign = PtrAlign;
                            break;
                        }
                    }
                    else if (Value.Kind == SemTypeKind::Array)
                    {
                        const auto* Elem = Session.findComputedLayout(Value.ElementType);
                        INK_RETURN_IF(!Elem, unavailable(Session));
                        Layout.ByteAlign = Elem->ByteAlign;
                        Layout.RequiredAlign = Elem->RequiredAlign;
                        INK_RETURN_IF(Value.ArrayCount != 0U && Elem->ByteSize > SizeLimit / Value.ArrayCount, TooLarge());
                        Layout.ByteSize = Elem->ByteSize * Value.ArrayCount;
                    }
                    else if (Layout.EnumStorageType.valid())
                    {
                        const auto* Storage = Session.findComputedLayout(Layout.EnumStorageType);
                        INK_RETURN_IF(!Storage, unavailable(Session));
                        Layout.ByteSize = Storage->ByteSize;
                        Layout.ByteAlign = Storage->ByteAlign;
                    }
                    else if ((Value.Kind == SemTypeKind::Nominal || Value.Kind == SemTypeKind::NominalInstance) && Session.wellKnownItems().identify(Value.NominalDef).has_value() && WellKnownItems::isRuntimeReflectHandleKind(*Session.wellKnownItems().identify(Value.NominalDef)))
                    {
                        Layout.ByteSize = PtrSize;
                        Layout.ByteAlign = PtrAlign;
                        Layout.RequiredAlign = PtrAlign;
                    }
                    else if (Value.Kind == SemTypeKind::String || Value.Kind == SemTypeKind::Slice)
                    {
                        Layout.ByteSize = PtrSize * 2U;
                        Layout.ByteAlign = PtrAlign;
                        if (Nominal != nullptr && Nominal->Fields.size() == 2U)
                        {
                            const auto& F0 = Nominal->Fields[0];
                            const auto& F1 = Nominal->Fields[1];
                            Fields.push_back({F0.FieldDef, F0.OwnerType, F0.Name, F0.FieldType, 0U, PtrSize, PtrAlign, F0.IsConst, F0.IsRef, F0.IsMutableAttr});
                            Fields.push_back({F1.FieldDef, F1.OwnerType, F1.Name, F1.FieldType, PtrSize, PtrSize, PtrAlign, F1.IsConst, F1.IsRef, F1.IsMutableAttr});
                            Layout.Fields = Fields;
                        }
                    }
                    else if (Value.Kind == SemTypeKind::Tuple || Value.Kind == SemTypeKind::Closure || Nominal)
                    {
                        const bool IsClass = Nominal != nullptr && hir::hasTypeFlag(Value.Flags, TypeFlags::IsClass);
                        std::size_t ChildStart = 0U;
                        std::size_t FieldStart = 0U;
                        if (IsClass)
                        {
                            Layout.ByteAlign = std::max(Layout.ByteAlign, PtrAlign);
                            Layout.RequiredAlign = std::max(Layout.RequiredAlign, PtrAlign);
                            if (Nominal->DirectBaseType.valid())
                            {
                                const auto* BaseLayout = Session.findComputedLayout(Nominal->DirectBaseType);
                                INK_RETURN_IF(!BaseLayout, unavailable(Session));
                                Layout.ByteSize = BaseLayout->ByteSize;
                                Layout.ByteAlign = std::max(Layout.ByteAlign, BaseLayout->ByteAlign);
                                Layout.RequiredAlign = std::max(Layout.RequiredAlign, BaseLayout->RequiredAlign);
                                Fields.assign(BaseLayout->Fields.begin(), BaseLayout->Fields.end());
                                ChildStart = 1U;
                                FieldStart = Nominal->DirectFieldStartIndex;
                            }
                            else
                            {
                                // Root class begins with the hidden vptr slot at offset 0.
                                Layout.ByteSize = PtrSize;
                            }
                        }
                        Fields.reserve(Fields.size() + (Children.size() - ChildStart));
                        for (std::size_t I = ChildStart; I < Children.size(); ++I)
                        {
                            const auto Type = Children[I].Type;
                            const auto* Elem = Session.findComputedLayout(Type);
                            INK_RETURN_IF(!Elem, unavailable(Session));
                            const auto Field = Nominal ? Nominal->Fields[FieldStart + (I - ChildStart)] : (Value.Kind == SemTypeKind::Closure ? Value.ClosureCaptures[I] : hir::FieldMeta{.OwnerType = Input.Type, .FieldType = Type, .IsRef = Types.get(Type).Kind == SemTypeKind::Reference});
                            const auto Effective = Layout.IsPacked ? std::uint64_t{1} : std::max(Elem->ByteAlign, Field.ExplicitAlign);
                            Layout.ByteAlign = std::max(Layout.ByteAlign, Effective);
                            Layout.RequiredAlign = std::max({Layout.RequiredAlign, Elem->RequiredAlign, Field.ExplicitAlign});
                            std::uint64_t Offset = Layout.IsUnion ? 0U : Layout.ByteSize;
                            INK_RETURN_IF(!Align(Offset, Effective) || Elem->ByteSize > SizeLimit - Offset, TooLarge());
                            Fields.push_back({Field.FieldDef, Field.OwnerType, Field.Name, Type, Offset, Elem->ByteSize, Effective, Field.IsConst, Field.IsRef, Field.IsMutableAttr});
                            Layout.ByteSize = std::max(Layout.ByteSize, Offset + Elem->ByteSize);
                        }
                        Layout.Fields = Fields;
                    }
                    else if (Value.Kind == SemTypeKind::Function)
                    {
                        Layout.ByteSize = std::max<std::uint64_t>(PtrSize, Target.functionPointerByteWidth()) + PtrSize;
                        Layout.ByteAlign = std::max(PtrAlign, Target.functionPointerAlignment());
                    }
                    else if (Types.isTaskInstance(Input.Type) || Types.isGeneratorInstance(Input.Type, hir::GeneratorKind::Sync) || Types.isGeneratorInstance(Input.Type, hir::GeneratorKind::Async))
                    {
                        Layout.ByteSize = PtrSize * 2U;
                        Layout.ByteAlign = PtrAlign;
                    }
                    else
                    {
                        return unavailable(Session);
                    }

                    // Even an empty value has an address and a positive stride.
                    Layout.ByteSize = std::max(Layout.ByteSize, Layout.ByteAlign);
                    INK_RETURN_IF(!Align(Layout.ByteSize, Layout.ByteAlign), TooLarge());
                    Session.storeComputedLayout(Layout);
                    return true;
                }
        };
    } // namespace

    LayoutCalculator::LayoutCalculator(SemaSession& Session)
        : Session(Session)
    {
    }

    bool LayoutCalculator::validateLayout(TypeId Type, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        // Keep the query guards on a work stack, so a long chain of fields and
        // aliases consumes bounded host stack space. Pop every guard in LIFO order.
        std::deque<LayoutFrame> Stack;
        const auto Begin = [&](LayoutRequest Request)
        {
            INK_RETURN_IF(!Session.typeTable().contains(Request.Type) || Request.Type == Session.typeTable().builtinError(), false);
            auto& Frame = Stack.emplace_back(Session, Request);
            const auto Entered = Frame.Guard.enterResult();
            if (Entered != QueryEnterResult::Entered)
            {
                Stack.pop_back();
                return Entered == QueryEnterResult::CacheHitCompleted;
            }
            if (Session.layoutTable().findLayout(Request.Type))
            {
                const auto Result = Frame.Guard.finish(QueryOutcome::Success);
                Stack.pop_back();
                return Result == QueryStatus::Completed;
            }
            return Frame.prepare(Session);
        };

        bool Ok = Begin({Type, TriggerSource, TriggerSpan});
        while (!Stack.empty())
        {
            auto& Frame = Stack.back();
            if (Ok && Frame.Index < Frame.Children.size())
            {
                Ok = Begin(Frame.Children[Frame.Index++]);
                continue;
            }
            Ok = Ok && Frame.finish(Session);
            Ok = Frame.Guard.finish(Ok ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
            Stack.pop_back();
        }
        return Ok;
    }

    const hir::TypeLayout* LayoutCalculator::computeLayout(TypeId Type, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        INK_RETURN_IF(!validateLayout(Type, TriggerSource, TriggerSpan), nullptr);
        return Session.findComputedLayout(Type);
    }
} // namespace ink::sema
