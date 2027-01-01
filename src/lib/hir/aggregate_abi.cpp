#include "aggregate_abi.h"

#include "ink/core/support/hash.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/aggregate_mapping.h"

#include <algorithm>
#include <bit>
#include <bitset>
#include <optional>
#include <unordered_map>
#include <utility>

namespace ink::hir
{
    namespace
    {
        using Form = PhysicalType::Kind;

        // A direct value is at most two pointer words, except for HFAs of four doubles.
        constexpr std::uint64_t MaxDirectBytes = 32U;

        struct Slot
        {
                Form Kind;
                std::uint64_t Offset;
                std::uint64_t Size;
                std::uint64_t Align;

                PhysicalType physical() const
                {
                    return {.Form = Kind, .BitWidth = Kind == Form::Pointer ? 0U : static_cast<std::uint32_t>(Size * target::BitsPerByte)};
                }
        };

        // A union represents one alternative at a time. Its HFA has the largest
        // arm's element count even though SysV needs the slots of every arm.
        struct FloatShape
        {
                std::uint64_t Width = 0U;
                std::uint32_t Count = 0U;

                bool include(const FloatShape& Part, std::uint64_t Offset, bool Overlap)
                {
                    INK_RETURN_IF(!Part.Count || (Width && Width != Part.Width), false);
                    INK_RETURN_IF(Offset != (Overlap ? 0U : Width * Count), false);
                    Width = Part.Width;
                    Count = Overlap ? std::max(Count, Part.Count) : Count + Part.Count;
                    return Count <= 4U;
                }
        };

        struct Subobject
        {
                TypeId Type;
                std::uint64_t Start;
                std::uint64_t Size;

                bool operator==(const Subobject&) const noexcept = default;
        };

        struct SubobjectHash
        {
                std::size_t operator()(const Subobject& Key) const noexcept
                {
                    return core::hashCombine(core::hashCombine(Key.Type.Index, static_cast<std::size_t>(Key.Start)), static_cast<std::size_t>(Key.Size));
                }
        };

        // Track readable bytes separately from scalar slots. In particular, a union has
        // overlapping alternatives for C classification but just one raw representation.
        struct AggregateShape
        {
                const TypeTable& Types;
                const LayoutTable& Layouts;
                std::vector<Slot> Slots;
                std::bitset<MaxDirectBytes> Bytes;
                bool HasUnion = false;
                bool HasUnalignedField = false;
                std::optional<std::unordered_map<Subobject, FloatShape, SubobjectHash>> Overlapping;

                bool collect(TypeId Type, std::uint64_t Start, std::uint64_t Size, bool Ink, FloatShape* Floats = nullptr)
                {
                    INK_RETURN_IF(!Overlapping, collectUnique(Type, Start, Size, Ink, Floats));
                    // Multiple arms may reach the exact same storage through different
                    // records. Slots and alignment are global, HFA membership is per arm.
                    const Subobject Key{Type, Start, Size};
                    auto It = Overlapping->find(Key);
                    if (It == Overlapping->end())
                    {
                        // A non-HFA parent may reach this node before an HFA parent.
                        FloatShape Part;
                        INK_RETURN_IF(!collectUnique(Type, Start, Size, Ink, &Part), false);
                        It = Overlapping->emplace(Key, Part).first;
                    }
                    if (Floats)
                    {
                        *Floats = It->second;
                    }
                    return true;
                }

                bool collectUnique(TypeId Type, std::uint64_t Start, std::uint64_t Size, bool Ink, FloatShape* Floats)
                {
                    INK_RETURN_IF(!Types.contains(Type) || Start > MaxDirectBytes || Size > MaxDirectBytes - Start || Size == 0U, false);
                    const auto& Target = Types.target();
                    const auto& Entry = Types.get(Type);
                    const TypeLayout* Layout = Layouts.findLayout(Type);
                    if (Layout && Layout->EnumStorageType.valid())
                    {
                        return Layout->EnumStorageType != Type && collect(Layout->EnumStorageType, Start, Size, Ink, Floats);
                    }
                    if (isInterfaceHandle(Types, Entry))
                    {
                        const auto Width = Target.pointerByteWidth();
                        INK_RETURN_IF(Size != Width * 2U, false);
                        add({Form::Pointer, Start, Width, Target.pointerAlignment()});
                        add({Form::Pointer, Start + Width, Width, Target.pointerAlignment()});
                        return true;
                    }
                    if (const auto Primitive = primitiveByteSize(Entry, Target))
                    {
                        INK_RETURN_IF(Size != *Primitive, false);
                        const auto Bits = static_cast<std::uint32_t>(Size * target::BitsPerByte);
                        switch (Entry.Kind)
                        {
                        case SemTypeKind::Float32:
                        case SemTypeKind::Float64:
                            add({Form::Float, Start, Size, Target.floatAlignment(Bits)});
                            if (Floats)
                            {
                                *Floats = {Size, 1U};
                            }
                            break;
                        case SemTypeKind::Pointer:
                        case SemTypeKind::Reference:
                            add({Form::Pointer, Start, Size, Target.pointerAlignment()});
                            break;
                        case SemTypeKind::Function:
                            add({Form::Pointer, Start, Size, Target.functionPointerAlignment()});
                            break;
                        default:
                            add({Form::Integer, Start, Size, Target.integerAlignment(Bits)});
                            break;
                        }
                        return true;
                    }
                    INK_RETURN_IF(!Layout || Layout->ByteSize != Size || !Layout->ByteAlign, false);
                    // A packed parent can misalign a nested record even when all
                    // of the record's scalar leaves are individually aligned.
                    HasUnalignedField |= !Ink && Start % Layout->ByteAlign != 0U;
                    // A two-slot function may leave some of the inline storage uninitialized.
                    INK_RETURN_IF(Entry.Kind == SemTypeKind::Function, false);
                    const bool View = Entry.Kind == SemTypeKind::String || Entry.Kind == SemTypeKind::Slice;
                    if (Types.isRuntimeReflectHandle(Type))
                    {
                        const auto Width = Target.pointerByteWidth();
                        INK_RETURN_IF(Size != Width, false);
                        add({Form::Pointer, Start, Width, Target.pointerAlignment()});
                        return true;
                    }
                    if (View || Types.isTaskInstance(Type) || Types.isGeneratorInstance(Type, GeneratorKind::Sync) || Types.isGeneratorInstance(Type, GeneratorKind::Async))
                    {
                        const auto Width = Target.pointerByteWidth();
                        INK_RETURN_IF(Size != Width * 2U, false);
                        add({Form::Pointer, Start, Width, Target.pointerAlignment()});
                        add({View ? Form::Integer : Form::Pointer, Start + Width, Width, Target.pointerAlignment()});
                        return true;
                    }
                    FloatShape Combined;
                    const auto CollectPart = [&](TypeId Child, std::uint64_t Offset, std::uint64_t Width)
                    {
                        FloatShape Part;
                        INK_RETURN_IF(!collect(Child, Start + Offset, Width, Ink, Floats ? &Part : nullptr), false);
                        if (Floats && !Combined.include(Part, Offset, Layout->IsUnion))
                        {
                            // Keep collecting scalar slots even when this record is not an HFA.
                            Floats = nullptr;
                        }
                        return true;
                    };
                    if (Entry.Kind == SemTypeKind::Array)
                    {
                        INK_RETURN_IF(Entry.ArrayCount == 0U, true);
                        INK_RETURN_IF(Size % Entry.ArrayCount != 0U, false);
                        const std::uint64_t Stride = Size / Entry.ArrayCount;
                        for (std::uint64_t Offset = 0U; Offset < Size; Offset += Stride)
                        {
                            INK_RETURN_IF(!CollectPart(Entry.ElementType, Offset, Stride), false);
                        }
                    }
                    else
                    {
                        if (Layout->IsUnion)
                        {
                            HasUnion = true;
                            mark(Start, Size);
                            INK_RETURN_IF(Ink, true);
                            if (!Overlapping)
                            {
                                Overlapping.emplace();
                            }
                        }
                        std::uint64_t End = 0U;
                        for (const auto& Field : Layout->Fields)
                        {
                            INK_RETURN_IF(Field.ByteOffset < End || Field.ByteOffset > Size || Field.ByteSize > Size - Field.ByteOffset, false);
                            INK_RETURN_IF(!CollectPart(Field.FieldType, Field.ByteOffset, Field.ByteSize), false);
                            if (!Layout->IsUnion)
                            {
                                End = Field.ByteOffset + Field.ByteSize;
                            }
                        }
                    }
                    if (Floats && Combined.Width * Combined.Count == Size)
                    {
                        *Floats = Combined;
                    }
                    return true;
                }

                void mark(std::uint64_t Offset, std::uint64_t Size)
                {
                    for (std::uint64_t N = 0U; N < Size; ++N)
                    {
                        Bytes[Offset + N] = true;
                    }
                }

                void add(Slot Value)
                {
                    HasUnalignedField |= Value.Offset % Value.Align != 0U;
                    Slots.push_back(Value);
                    mark(Value.Offset, Value.Size);
                }

                // An offset in the object corresponds to the same offset relative to
                // the component's beginning, even for an incomplete final word.
                PhysicalType map(PhysicalType Type, std::uint64_t Start, std::uint64_t Size) const
                {
                    const auto End = Start + Size;
                    for (auto Pos = Start; Pos < End;)
                    {
                        if (!Bytes[Pos])
                        {
                            ++Pos;
                            continue;
                        }
                        const auto Begin = Pos;
                        do
                        {
                            ++Pos;
                        } while (Pos < End && Bytes[Pos]);
                        Type.ObjectBytes.push_back({Begin, Begin - Start, Pos - Begin});
                    }
                    return Type;
                }

                PhysicalType scalar(const Slot& Value) const
                {
                    return map(Value.physical(), Value.Offset, Value.Size);
                }
        };

        // i386 expands direct scalar members only. A one-element array or a
        // nested record still needs byval, even when it contributes just one slot.
        bool canExpandX86StackRecord(const TypeTable& Types, const LayoutTable& Layouts, const TypeLayout& Layout)
        {
            INK_RETURN_IF(Layout.ByteSize > 16U, false);
            std::uint64_t End = 0U;
            for (const auto& Field : Layout.Fields)
            {
                INK_RETURN_IF(Field.ByteOffset != End || (Field.ByteSize != 4U && Field.ByteSize != 8U), false);
                const auto& Storage = abiStorageType(Types, Field.FieldType, Layouts.findLayout(Field.FieldType));
                INK_RETURN_IF(primitiveByteSize(Storage, Types.target()) != Field.ByteSize, false);
                End += Field.ByteSize;
            }
            return End == Layout.ByteSize;
        }

        // The fastcall register budget ignores a single wrapped float, but not
        // a multi-arm union with a one-lane homogeneous floating representation.
        bool isSingleX86Float(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type)
        {
            while (!isFloatType(Types.get(Type)))
            {
                const auto& Entry = Types.get(Type);
                if (Entry.Kind == SemTypeKind::Array && Entry.ArrayCount == 1U)
                {
                    Type = Entry.ElementType;
                    continue;
                }
                const auto* Layout = Layouts.findLayout(Type);
                INK_RETURN_IF(!Layout || Layout->Fields.size() != 1U || Layout->Fields.front().ByteSize != Layout->ByteSize, false);
                Type = Layout->Fields.front().FieldType;
            }
            return true;
        }

        std::uint64_t componentBytes(const PhysicalType& Component, std::uint64_t Word)
        {
            switch (Component.Form)
            {
            case Form::Integer:
            case Form::Float:
                return target::bytesForBits(Component.BitWidth);
            case Form::Pointer:
                return Word;
            case Form::Vector:
            case Form::Array:
            case Form::Aggregate:
                {
                    // A single unflattened aggregate component is a homogeneous
                    // float aggregate. Other return pairs are validated separately.
                    INK_RETURN_IF(Component.Elements.empty(), 0U);
                    const auto& First = Component.Elements.front();
                    INK_RETURN_IF(First.Form != Form::Float && First.Form != Form::Integer && First.Form != Form::Pointer, 0U);
                    const auto Width = componentBytes(First, Word);
                    const auto Count = Component.Form == Form::Aggregate ? Component.Elements.size() : Component.ElementCount;
                    INK_RETURN_IF(Width == 0U || Count > MaxDirectBytes / Width, 0U);
                    for (const auto& Element : Component.Elements)
                    {
                        INK_RETURN_IF(Element.Form != First.Form || Element.BitWidth != First.BitWidth || !Element.ObjectBytes.empty(), 0U);
                    }
                    return Width * Count;
                }
            default:
                return 0U;
            }
        }

        PhysicalType integer(std::uint64_t Bytes)
        {
            return {.Form = Form::Integer, .BitWidth = static_cast<std::uint32_t>(Bytes * target::BitsPerByte)};
        }

        PhysicalType repeated(Form Kind, PhysicalType Element, std::uint64_t Count)
        {
            return {.Form = Kind, .ElementCount = Count, .Elements = {std::move(Element)}};
        }

        // Each eightbyte chooses INTEGER over SSE, and NO_CLASS (padding) is omitted.
        // Keep the original scalar type when that is the entire eightbyte's payload.
        PhysicalType classifyEightbyte(const AggregateShape& Shape, std::uint64_t Start, std::uint64_t Size)
        {
            const Slot* First = nullptr;
            bool HasInteger = false;
            bool HasDouble = false;
            std::size_t Count = 0;
            for (const Slot& Value : Shape.Slots)
            {
                if (Value.Offset < Start || Value.Offset >= Start + Size)
                {
                    continue;
                }
                HasInteger |= Value.Kind != Form::Float;
                HasDouble |= Value.Kind == Form::Float && Value.Size == 8U;
                ++Count;
                if (!First)
                {
                    First = &Value;
                }
            }
            INK_RETURN_IF(!First, PhysicalType{});
            if (Count == 1U && First->Offset == Start && !Shape.HasUnion)
            {
                return Shape.scalar(*First);
            }
            if (HasInteger)
            {
                return Shape.map(integer(Size), Start, Size);
            }
            if (HasDouble || Size == 4U)
            {
                return Shape.map({.Form = Form::Float, .BitWidth = HasDouble ? 64U : 32U}, Start, Size);
            }
            return Shape.map(repeated(Form::Vector, {.Form = Form::Float, .BitWidth = 32U}, 2U), Start, Size);
        }
    } // namespace

    struct TargetAbiClassifier::ExternalAggregateHelper
    {
            const TypeTable& Types;
            const LayoutTable& Layouts;
            const SemFuncSig& Sig;
            const TypeLayout& Layout;
            const AggregateShape& Shape;
            const FloatShape& Floats;
            ArgumentState* State = nullptr;
            bool HasShape = false;
            bool IsVariadicTail = false;
            std::uint64_t AbiAlign = 0U;

            bool isReturn() const noexcept
            {
                return State == nullptr;
            }

            AggregateClassification makeDirect(PhysicalType Type, std::uint64_t StackAlign = 0U) const
            {
                AggregateClassification Result;
                Result.ParamRole = LoweredParamRole::DirectAggregate;
                Result.StackAlign = StackAlign;
                Result.Components.push_back(Shape.map(std::move(Type), 0U, Layout.ByteSize));
                return Result;
            }

            std::optional<AggregateClassification> classifyHfa() const
            {
                const auto& Target = Types.target();
                const bool Windows = Target.os() == target::TargetOS::Windows;
                INK_RETURN_IF(!HasShape || !Floats.Count || (Sig.Abi != AbiKind::VectorCall && Target.arch() != target::TargetArch::AArch64), std::nullopt);

                const auto Element = Shape.Slots.front().physical();
                if (isReturn() || (Sig.Abi == AbiKind::VectorCall && Floats.Count <= State->RemainingVectorCallRegs))
                {
                    // A vectorcall HVA must remain one struct argument. Splitting it
                    // defeats LLVM's second pass over the remaining XMM registers.
                    PhysicalType Hfa{.Form = Form::Aggregate};
                    Hfa.Elements.assign(Floats.Count, Element);
                    if (isReturn())
                    {
                        return makeDirect(std::move(Hfa));
                    }
                    State->RemainingVectorCallRegs -= Floats.Count;
                    AggregateClassification Result;
                    Result.ParamRole = LoweredParamRole::DirectInRegHvaAggregate;
                    Result.InReg = true;
                    Result.Components.push_back(Shape.map(std::move(Hfa), 0U, Layout.ByteSize));
                    return Result;
                }
                if (Sig.Abi == AbiKind::VectorCall)
                {
                    AggregateClassification Result;
                    if (State->RemainingFastCallRegs != 0U)
                    {
                        Result.InReg = true;
                        --State->RemainingFastCallRegs;
                    }
                    return Result;
                }
                if (!Windows || !Sig.IsCVariadic)
                {
                    // AAPCS64 rounds the natural stack alignment of a homogeneous
                    // floating argument up to one doubleword on ELF. This belongs
                    // to the direct array parameter, not to the pointed-to data.
                    const std::uint64_t StackAlign = Target.os() == target::TargetOS::Linux ? std::clamp<std::uint64_t>(AbiAlign, 8U, 16U) : 0U;
                    return makeDirect(repeated(Form::Array, Element, Floats.Count), StackAlign);
                }
                return std::nullopt;
            }

            AggregateClassification classifyRiscV() const
            {
                const auto& Target = Types.target();
                const std::uint64_t XLenBytes = Target.pointerByteWidth();
                const auto Size = Layout.ByteSize;
                // Step 1: Hard-float double ABI (ILP32D / LP64D) attempts FP struct flattening for return values and fixed parameters.
                // Packed records with unaligned fields remain eligible per Clang RISCVABIInfo::detectFPCCEligibleStructHelper.
                if (Target.isRiscVHardFloatDoubleAbi() && (isReturn() || !IsVariadicTail) && HasShape && !Layout.IsUnion && !Shape.HasUnion && !Shape.Slots.empty() && Shape.Slots.size() <= 2U)
                {
                    std::uint32_t NeedFP = 0U;
                    std::uint32_t NeedGP = 0U;
                    bool Eligible = true;
                    for (const Slot& S : Shape.Slots)
                    {
                        if (S.Kind == Form::Float)
                        {
                            if (S.Size > 8U)
                            {
                                Eligible = false;
                                break;
                            }
                            ++NeedFP;
                        }
                        else if (S.Kind == Form::Integer)
                        {
                            if (S.Size > XLenBytes)
                            {
                                Eligible = false;
                                break;
                            }
                            ++NeedGP;
                        }
                        else
                        {
                            Eligible = false;
                            break;
                        }
                    }
                    const bool FitsQuota = Eligible && NeedFP > 0U && (isReturn() ? (NeedFP <= 2U && NeedGP <= 2U) : (NeedFP <= State->RemainingRiscVFP && NeedGP <= State->RemainingGP));
                    if (FitsQuota)
                    {
                        if (!isReturn())
                        {
                            State->RemainingRiscVFP -= NeedFP;
                            State->RemainingGP -= NeedGP;
                        }
                        AggregateClassification Result;
                        Result.ParamRole = LoweredParamRole::DirectAggregate;
                        if (Shape.Slots.size() == 2U && Shape.Slots[1].Align > 1U && (Shape.Slots[1].Offset % Shape.Slots[1].Align != 0U))
                        {
                            Result.ReturnIsPacked = true;
                        }
                        for (const Slot& S : Shape.Slots)
                        {
                            Result.Components.push_back(Shape.scalar(S));
                        }
                        return Result;
                    }
                }

                // Step 2: Integer classification fallback (soft-float, non-eligible structs, unions, exhausted FP quota, or variadic tail).
                if (HasShape && Size <= XLenBytes)
                {
                    if (!isReturn() && State->RemainingGP != 0U)
                    {
                        --State->RemainingGP;
                    }
                    return makeDirect(integer(XLenBytes));
                }
                if (HasShape && Size <= 2U * XLenBytes)
                {
                    const bool DoubleAligned = Layout.ByteAlign >= 2U * XLenBytes;
                    if (!isReturn())
                    {
                        if (IsVariadicTail && DoubleAligned && (State->RemainingGP % 2U) == 1U)
                        {
                            --State->RemainingGP;
                        }
                        State->RemainingGP -= std::min<std::uint32_t>(State->RemainingGP, 2U);
                    }
                    if (DoubleAligned)
                    {
                        return makeDirect(integer(2U * XLenBytes));
                    }
                    return makeDirect(repeated(Form::Array, integer(XLenBytes), 2U));
                }
                // Larger than 2 * XLEN: indirect caller copy pointer for params (consuming 1 GP reg if available), sret for return.
                if (!isReturn() && State->RemainingGP != 0U)
                {
                    --State->RemainingGP;
                }
                AggregateClassification Result;
                Result.ParamRole = LoweredParamRole::IndirectCallerCopyPtr;
                return Result;
            }

            AggregateClassification classifyAArch64() const
            {
                const auto& Target = Types.target();
                const auto Size = Layout.ByteSize;
                INK_RETURN_IF(!HasShape || Size > 16U, {});
                if (isReturn() && Size <= 8U && Target.byteOrder() == target::ByteOrder::LittleEndian)
                {
                    return makeDirect(integer(Size));
                }
                if (AbiAlign >= 16U)
                {
                    return makeDirect(integer(16U));
                }
                const bool Pointers = !isReturn() && !Shape.Slots.empty() && std::ranges::all_of(Shape.Slots, [](Slot S)
                                                                                                 {
                                                                                                     return S.Kind == Form::Pointer;
                                                                                                 });
                const auto Word = Pointers ? PhysicalType{.Form = Form::Pointer} : integer(8U);
                return makeDirect(Size <= 8U ? Word : repeated(Form::Array, Word, 2U));
            }

            AggregateClassification classifySysVX86_64() const
            {
                AggregateClassification Result;
                Result.ParamRole = LoweredParamRole::IndirectByValPtr;
                Result.StackAlign = std::max<std::uint64_t>(Layout.ByteAlign, 8U);
                const auto Size = Layout.ByteSize;
                INK_RETURN_IF(!HasShape || Size > 16U || Shape.HasUnalignedField, Result);

                std::uint32_t GP = 0U;
                std::uint32_t SSE = 0U;
                std::vector<PhysicalType> Components;
                bool UnmappedTail = false;
                for (std::uint64_t Start = 0U; Start < Size; Start += 8U)
                {
                    auto Component = classifyEightbyte(Shape, Start, std::min<std::uint64_t>(8U, Size - Start));
                    if (Component.Form == Form::Void)
                    {
                        // NO_CLASS omits a padding-only eightbyte. Ink preserves those
                        // bytes in a union, but only a stack copy can transport them.
                        UnmappedTail |= Shape.HasUnion && Start != 0U && (Shape.Bytes >> Start).any();
                        continue;
                    }
                    if (Component.Form == Form::Float || Component.Form == Form::Vector)
                    {
                        ++SSE;
                    }
                    else
                    {
                        ++GP;
                    }
                    Components.push_back(std::move(Component));
                }
                INK_RETURN_IF(Components.empty(), Result);
                if (!isReturn())
                {
                    // Commit both register classes together, including for promoted tail arguments.
                    INK_RETURN_IF(GP > State->RemainingGP || SSE > State->RemainingSSE, Result);
                    State->RemainingGP -= GP;
                    State->RemainingSSE -= SSE;
                }
                // Match Clang X86_64ABIInfo::GetX86_64ByValArgumentPair: when both halves have
                // <=32-bit types, widen the low half to 64 bits (float -> double, integer -> i64)
                // so the pair places the high half at byte offset 8. ObjectBytes still copies
                // only the original low bytes verbatim without numeric float conversion.
                if (Components.size() == 2U && Components.front().BitWidth > 0U && Components.front().BitWidth <= 32U && Components.back().BitWidth > 0U && Components.back().BitWidth <= 32U)
                {
                    Components.front().BitWidth = 64U;
                }
                Result.ParamRole = LoweredParamRole::DirectAggregate;
                Result.HasUnmappedUnionTail = UnmappedTail;
                Result.StackAlign = 0U;
                Result.Components = std::move(Components);
                return Result;
            }

            AggregateClassification classifyX86() const
            {
                AggregateClassification Result;
                const bool Windows = Types.target().os() == target::TargetOS::Windows;
                if (Windows && !IsVariadicTail && Layout.RequiredAlign > 4U)
                {
                    if (State->RemainingFastCallRegs != 0U)
                    {
                        Result.InReg = true;
                        --State->RemainingFastCallRegs;
                    }
                    return Result;
                }

                bool NeedsPadding = false;
                if (!Windows && State->RemainingFastCallRegs != 0U && !(HasShape && isSingleX86Float(Types, Layouts, Layout.Type)))
                {
                    const auto Words = Layout.ByteSize / 4U + (Layout.ByteSize % 4U != 0U);
                    State->RemainingFastCallRegs -= static_cast<std::uint32_t>(std::min<std::uint64_t>(Words, State->RemainingFastCallRegs));
                    NeedsPadding = Words == 1U && State->RemainingFastCallRegs != 0U;
                }
                if (HasShape && canExpandX86StackRecord(Types, Layouts, Layout))
                {
                    Result.ParamRole = LoweredParamRole::ExpandedStackAggregate;
                    Result.AddPadding = NeedsPadding;
                    for (const Slot& Value : Shape.Slots)
                    {
                        Result.Components.push_back(Shape.scalar(Value));
                    }
                    return Result;
                }
                Result.ParamRole = LoweredParamRole::IndirectByValPtr;
                Result.StackAlign = 4U;
                return Result;
            }
    };

    bool verifyAggregateMapping(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type, AbiKind Abi, std::span<const PhysicalType> Components)
    {
        const auto* Layout = Layouts.findLayout(Type);
        INK_RETURN_IF(!Layout || Components.empty(), false);
        AggregateShape Shape{Types, Layouts};
        INK_RETURN_IF(!Shape.collect(Type, 0U, Layout->ByteSize, Abi == AbiKind::Ink), false);
        std::bitset<MaxDirectBytes> Mapped;
        std::uint64_t LastObjectEnd = 0U;
        for (const auto& Component : Components)
        {
            const auto Width = componentBytes(Component, Types.target().pointerByteWidth());
            INK_RETURN_IF(Width == 0U || Width > MaxDirectBytes, false);
            std::optional<std::uint64_t> Base;
            for (const auto& Range : Component.ObjectBytes)
            {
                const auto [Object, Offset, Count] = Range;
                INK_RETURN_IF(Count == 0U || Object > Layout->ByteSize || Count > Layout->ByteSize - Object || Offset > Width || Count > Width - Offset, false);
                // A component preserves relative byte positions. Equal adjacent
                // endpoints inside a component should have formed one run.
                INK_RETURN_IF(Object < Offset || Object < LastObjectEnd || (Base && (*Base != Object - Offset || Object == LastObjectEnd)), false);
                Base = Object - Offset;
                LastObjectEnd = Object + Count;
                for (auto Byte = Object; Byte < LastObjectEnd; ++Byte)
                {
                    Mapped.set(Byte);
                }
            }
        }
        return Mapped == Shape.Bytes;
    }

    TargetAbiClassifier::AggregateClassification TargetAbiClassifier::classifyInkAggregate(const TypeLayout& Layout) const
    {
        AggregateClassification Result;
        const auto& Entry = Types.get(Layout.Type);
        const auto* NomInfo = Layouts.findNominalInfo(Layout.Type);
        const bool HasInitHooks = NomInfo != nullptr && !NomInfo->CompleteInitHookChain.empty();
        const bool IsTrivialValue = !HasInitHooks && hasTypeFlag(Entry.Flags, TypeFlags::IsUnmanaged) && hasTypeFlag(Entry.Flags, TypeFlags::HasTrivialDrop);
        if (!IsTrivialValue && requiresInPlaceStorage(Types, Layouts, Layout.Type))
        {
            Result.ParamRole = LoweredParamRole::IndirectOwnedParamPtr;
            return Result;
        }
        const std::uint64_t Word = Types.target().pointerByteWidth();
        INK_RETURN_IF(Layout.ByteSize > 2U * Word || Layout.ByteAlign > Word, Result);
        AggregateShape Shape{Types, Layouts};
        INK_RETURN_IF(!Shape.collect(Layout.Type, 0U, Layout.ByteSize, true), Result);

        Result.ParamRole = LoweredParamRole::DirectAggregate;
        const auto IsAligned = [&Layout](Slot S)
        {
            return Layout.ByteAlign % S.Align == 0U;
        };
        if (!Shape.HasUnion && !Shape.HasUnalignedField && !Shape.Slots.empty() && Shape.Slots.size() <= 2U && std::ranges::all_of(Shape.Slots, IsAligned))
        {
            for (const auto& Value : Shape.Slots)
            {
                Result.Components.push_back(Shape.scalar(Value));
            }
            return Result;
        }

        for (std::uint64_t Start = 0; Start < Layout.ByteSize; Start += Word)
        {
            Result.Components.push_back(Shape.map(integer(Word), Start, std::min(Word, Layout.ByteSize - Start)));
        }
        return Result;
    }

    TargetAbiClassifier::AggregateClassification TargetAbiClassifier::classifyExternalAggregate(const SemFuncSig& Sig, const TypeLayout& Layout, ArgumentState* State, bool IsVariadicTail) const
    {
        const auto& Target = Types.target();
        const bool Windows = Target.os() == target::TargetOS::Windows;
        const bool IsReturn = State == nullptr;
        const auto Size = Layout.ByteSize;
        // Opaque and non-C layouts have no agreed direct physical representation.
        INK_RETURN_IF(!Layout.IsReprC || Size == 0U, {});

        AggregateShape Shape{Types, Layouts};
        FloatShape Floats;
        const bool HasShape = Size <= MaxDirectBytes && Shape.collect(Layout.Type, 0U, Size, false, &Floats);
        // On AAPCS64 ELF an argument copy uses the alignment imposed by
        // its fields, excluding any extra alignment on the record itself.
        // The result and Win64/Darwin records retain the full alignment.
        auto AbiAlign = Layout.ByteAlign;
        if (!IsReturn && Target.arch() == target::TargetArch::AArch64 && Target.os() == target::TargetOS::Linux && !Layout.Fields.empty())
        {
            AbiAlign = std::ranges::max_element(Layout.Fields, {}, &FieldLayout::EffectiveAlign)->EffectiveAlign;
        }

        const ExternalAggregateHelper Helper{Types, Layouts, Sig, Layout, Shape, Floats, State, HasShape, IsVariadicTail, AbiAlign};
        if (auto Hfa = Helper.classifyHfa())
        {
            return std::move(*Hfa);
        }
        if (Target.isRiscV())
        {
            return Helper.classifyRiscV();
        }
        if (Target.arch() == target::TargetArch::AArch64)
        {
            return Helper.classifyAArch64();
        }
        if (Windows && (Target.arch() == target::TargetArch::X86_64 || IsReturn))
        {
            INK_RETURN_IF(!HasShape || Size > 8U || !std::has_single_bit(Size), {});
            return Helper.makeDirect(integer(Size));
        }
        if (Target.arch() == target::TargetArch::X86_64)
        {
            return Helper.classifySysVX86_64();
        }
        INK_RETURN_IF(Target.arch() != target::TargetArch::X86 || IsReturn, {});
        return Helper.classifyX86();
    }
} // namespace ink::hir
