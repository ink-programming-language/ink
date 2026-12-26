#ifndef INK_HIR_HIR_EXPR_H
#define INK_HIR_HIR_EXPR_H

#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/hir_module.h"

#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>
#include <variant>

namespace ink::hir
{
    class HirArena;
    class HirBlockStmt;

    enum class HirExprKind : std::uint8_t
    {
#define INK_HIR_EXPR(Kind, Type, ...) Kind,
#include "ink/hir/hir_expr.def"
#undef INK_HIR_EXPR
    };

    enum class HirUnaryOpKind : std::uint8_t
    {
        Plus,
        Negate,
        BitNot,
        LogicalNot,
    };

    constexpr std::string_view unaryOpName(HirUnaryOpKind Op) noexcept
    {
        switch (Op)
        {
        case HirUnaryOpKind::Plus:
            return "+";
        case HirUnaryOpKind::Negate:
            return "-";
        case HirUnaryOpKind::BitNot:
            return "~";
        case HirUnaryOpKind::LogicalNot:
            return "!";
        }
        return "?";
    }

    enum class HirBinaryOpKind : std::uint8_t
    {
        Add,
        Sub,
        Mul,
        Div,
        Mod,
        BitAnd,
        BitOr,
        BitXor,
        Shl,
        Shr,
        Eq,
        Ne,
        Lt,
        Le,
        Gt,
        Ge,
    };

    constexpr std::string_view binaryOpName(HirBinaryOpKind Op) noexcept
    {
        switch (Op)
        {
        case HirBinaryOpKind::Add:
            return "+";
        case HirBinaryOpKind::Sub:
            return "-";
        case HirBinaryOpKind::Mul:
            return "*";
        case HirBinaryOpKind::Div:
            return "/";
        case HirBinaryOpKind::Mod:
            return "%";
        case HirBinaryOpKind::BitAnd:
            return "&";
        case HirBinaryOpKind::BitOr:
            return "|";
        case HirBinaryOpKind::BitXor:
            return "^";
        case HirBinaryOpKind::Shl:
            return "<<";
        case HirBinaryOpKind::Shr:
            return ">>";
        case HirBinaryOpKind::Eq:
            return "==";
        case HirBinaryOpKind::Ne:
            return "!=";
        case HirBinaryOpKind::Lt:
            return "<";
        case HirBinaryOpKind::Le:
            return "<=";
        case HirBinaryOpKind::Gt:
            return ">";
        case HirBinaryOpKind::Ge:
            return ">=";
        }
        return "?";
    }

    enum class DynamicReflectQueryKind : std::uint8_t
    {
        TypeOf,
        SizeOf,
        AlignOf,
    };

    enum class ComptimeTypeQueryKind : std::uint8_t
    {
        TypeInfo,
        DeclShape,
        RuntimeTypeInfo,
        IsUnmanaged,
        IsMovable,
        IsCopyConstructible,
        IsCopyAssignable,
        IsMoveAssignable,
        HasEq,
        HasLt,
        HasLe,
        HasGt,
        HasGe,
    };

    enum class MetaTypeConstructKind : std::uint8_t
    {
        Pointer,
        Reference,
        Slice,
        Array,
        Tuple,
        Function,
        CodeFragment,
        NominalOrAliasInstance,
    };

    enum class HirRuntimeReflectOpKind : std::uint16_t
    {
        TypeInfoName,
        TypeInfoKind,
        TypeInfoSize,
        TypeInfoAlign,
        TypeInfoBaseType,
        TypeInfoDirectInterfaces,
        TypeInfoAllInterfaces,
        TypeInfoFields,
        TypeInfoMethods,
        TypeInfoTagStorageIsSigned,
        TypeInfoVariants,
        TypeInfoTags,
        TypeInfoFindField,
        TypeInfoFindMethod,
        TypeInfoFindMethodInInterface,
        TypeInfoFindTag,
        FieldName,
        FieldOffset,
        FieldSize,
        FieldAlign,
        FieldType,
        FieldIsPublic,
        FieldIsConst,
        FieldIsMutable,
        FieldIsPacked,
        FieldIsRef,
        FieldTags,
        FieldFindTag,
        FieldGetPtr,
        FieldGetMutPtr,
        FieldRawPtrConst,
        FieldRawPtrMut,
        MethodSourceInterface,
        MethodName,
        MethodIsPublic,
        MethodIsStatic,
        MethodIsVirtual,
        MethodParamCount,
        MethodTags,
        MethodFindTag,
        VariantName,
        VariantIsSigned,
        VariantSignedVal,
        VariantUnsignedVal,
        VariantTags,
        VariantFindTag,
        TagName,
        TagType,
        TagRawData,
        TagAsPtr,
        HandleEqual,
    };

    enum class HirAtomicOpKind : std::uint16_t
    {
        Load,
        Store,
        Swap,
        CompareExchange,
        FetchAdd,
        FetchSub,
        FetchAnd,
        FetchOr,
        FetchXor,
        Fence,
    };

    enum class HirMutexOpKind : std::uint16_t
    {
        Init,
        Destroy,
        Lock,
        TryLock,
        Unlock,
    };

    enum class HirIntrinsicKind : std::uint8_t
    {
        None,
        PtrAdd,
        PtrByteOffset,
        PtrAlignUp,
        SliceFromRawParts,
        MutSliceFromRawParts,
        IndexUnchecked,
        CharFromU32,
        Swap,
        DefaultInitElement,
        CopyInitElement,
        FloatToString,
        RawAlloc,
        RawFree,
        RawAllocArray,
        RawFreeArray,
        ReadFile,
        ReadFileBytes,
        AttrInfoAsRecord,
        RuntimeReflectOp,
        AtomicOp,
        MutexOp,
        TakeBufferElement,
    };

    constexpr std::string_view intrinsicKindName(HirIntrinsicKind Kind) noexcept
    {
        switch (Kind)
        {
        case HirIntrinsicKind::None:
            return "none";
        case HirIntrinsicKind::PtrAdd:
            return "ptr_add";
        case HirIntrinsicKind::PtrByteOffset:
            return "ptr_byte_offset";
        case HirIntrinsicKind::PtrAlignUp:
            return "ptr_align_up";
        case HirIntrinsicKind::SliceFromRawParts:
            return "slice_from_raw_parts";
        case HirIntrinsicKind::MutSliceFromRawParts:
            return "mut_slice_from_raw_parts";
        case HirIntrinsicKind::IndexUnchecked:
            return "index_unchecked";
        case HirIntrinsicKind::CharFromU32:
            return "char_from_u32";
        case HirIntrinsicKind::Swap:
            return "swap";
        case HirIntrinsicKind::DefaultInitElement:
            return "default_init_element";
        case HirIntrinsicKind::CopyInitElement:
            return "copy_init_element";
        case HirIntrinsicKind::FloatToString:
            return "float_to_string";
        case HirIntrinsicKind::RawAlloc:
            return "raw_alloc";
        case HirIntrinsicKind::RawFree:
            return "raw_free";
        case HirIntrinsicKind::RawAllocArray:
            return "raw_alloc_array";
        case HirIntrinsicKind::RawFreeArray:
            return "raw_free_array";
        case HirIntrinsicKind::ReadFile:
            return "read_file";
        case HirIntrinsicKind::ReadFileBytes:
            return "read_file_bytes";
        case HirIntrinsicKind::AttrInfoAsRecord:
            return "attr_info_as_record";
        case HirIntrinsicKind::RuntimeReflectOp:
            return "runtime_reflect_op";
        case HirIntrinsicKind::AtomicOp:
            return "atomic_op";
        case HirIntrinsicKind::MutexOp:
            return "mutex_op";
        case HirIntrinsicKind::TakeBufferElement:
            return "take_buffer_element";
        }
        return "unknown_intrinsic";
    }

    enum class HirTrapKind : std::uint32_t
    {
        Unreachable = 0,
        DivideByZero = 1,
        BoundsCheck = 2,
        NullDeref = 3,
        NullFuncCall = 4,
        NullFuncPtrToFunc = 5,
        FromRawPartsNull = 6,
        CheckCastFailed = 7,
        CapacityOverflow = 8,
        OutOfMemory = 9,
        AlignmentViolation = 10,
        ContractAssertion = 11,
        NegativeShift = 12,
    };

    constexpr std::string_view trapKindName(HirTrapKind Kind) noexcept
    {
        switch (Kind)
        {
        case HirTrapKind::Unreachable:
            return "unreachable";
        case HirTrapKind::DivideByZero:
            return "divide_by_zero";
        case HirTrapKind::BoundsCheck:
            return "bounds_check";
        case HirTrapKind::NullDeref:
            return "null_deref";
        case HirTrapKind::NullFuncCall:
            return "null_func_call";
        case HirTrapKind::NullFuncPtrToFunc:
            return "null_func_ptr_to_func";
        case HirTrapKind::FromRawPartsNull:
            return "from_raw_parts_null";
        case HirTrapKind::CheckCastFailed:
            return "check_cast_failed";
        case HirTrapKind::CapacityOverflow:
            return "capacity_overflow";
        case HirTrapKind::OutOfMemory:
            return "out_of_memory";
        case HirTrapKind::AlignmentViolation:
            return "alignment_violation";
        case HirTrapKind::ContractAssertion:
            return "contract_assertion";
        case HirTrapKind::NegativeShift:
            return "negative_shift";
        }
        return "unknown_trap";
    }

    enum class HirCastKind : std::uint8_t
    {
        IntExtendOrTrunc,
        FloatExtendOrTrunc,
        IntToFloat,
        FloatToIntSaturating,
        BoolToInt,
        CharToInt,
        U8ToChar,
        EnumToInt,
        BitCast,
        PtrToAddr,
        AddrToPtr,
        ExtractPtrData,
        PtrBitCast,
        ImplicitAddConst,
        ExplicitConstCast,
        ClassPtrOrRefUpcast,
        ClassValueSliceCopy,
        MakeInterfaceFatPtr,
        ParentInterfaceUpcast,
        DynamicTypeTestIs,
        DynamicCastPtr,
        FuncNameToFuncValue,
        FuncPtrToFuncValue,
        ClosureToFuncPtr,
        EraseClosureToFuncValue,
        ArrayToSliceView,
    };

    constexpr std::string_view castKindName(HirCastKind Kind) noexcept
    {
        switch (Kind)
        {
        case HirCastKind::IntExtendOrTrunc:
            return "int_cast";
        case HirCastKind::FloatExtendOrTrunc:
            return "float_cast";
        case HirCastKind::IntToFloat:
            return "int_to_float";
        case HirCastKind::FloatToIntSaturating:
            return "float_to_int_sat";
        case HirCastKind::BoolToInt:
            return "bool_to_int";
        case HirCastKind::CharToInt:
            return "char_to_int";
        case HirCastKind::U8ToChar:
            return "u8_to_char";
        case HirCastKind::EnumToInt:
            return "enum_to_int";
        case HirCastKind::BitCast:
            return "bitcast";
        case HirCastKind::PtrToAddr:
            return "ptr_to_addr";
        case HirCastKind::AddrToPtr:
            return "addr_to_ptr";
        case HirCastKind::ExtractPtrData:
            return "extract_ptr_data";
        case HirCastKind::PtrBitCast:
            return "ptr_bitcast";
        case HirCastKind::ImplicitAddConst:
            return "add_const";
        case HirCastKind::ExplicitConstCast:
            return "const_cast";
        case HirCastKind::ClassPtrOrRefUpcast:
            return "class_upcast";
        case HirCastKind::ClassValueSliceCopy:
            return "class_slice_copy";
        case HirCastKind::MakeInterfaceFatPtr:
            return "make_iface_ptr";
        case HirCastKind::ParentInterfaceUpcast:
            return "iface_upcast";
        case HirCastKind::DynamicTypeTestIs:
            return "dyn_is";
        case HirCastKind::DynamicCastPtr:
            return "dyn_cast";
        case HirCastKind::FuncNameToFuncValue:
            return "func_name_to_val";
        case HirCastKind::FuncPtrToFuncValue:
            return "func_ptr_to_val";
        case HirCastKind::ClosureToFuncPtr:
            return "closure_to_ptr";
        case HirCastKind::EraseClosureToFuncValue:
            return "erase_closure";
        case HirCastKind::ArrayToSliceView:
            return "array_to_slice";
        }
        return "cast";
    }

    enum class HirCallDispatchKind : std::uint8_t
    {
        DirectStatic,
        ClassVirtualSlot,
        InterfaceVirtualSlot,
        IndirectTwoSlotFunc,
        IndirectSingleSlotFuncPtr,
        CompilerIntrinsic,
    };

    enum class IndirectCallKind : std::uint8_t
    {
        TwoSlotFunc,
        TwoSlotFuncExplicitMove,
        SingleSlotFuncPtr,
    };

    enum class ConstructTargetKind : std::uint8_t
    {
        CompleteObject,
        BaseSubobject,
        DelegatedSelf,
    };

    enum class ConstructInitKind : std::uint8_t
    {
        UserConstructorCall,
        AggregateFieldList,
        ActiveUnionField,
        SynthesizedMemberwiseCopy,
        UserCopyCtorCall,
        ArrayElementsOrRepeat,
        DirectValueInit,
    };

    enum class ConstructArrayMode : std::uint8_t
    {
        Elements,
        Repeat,
        ElementDefault,
    };

    struct ConstructPlan
    {
            ConstructTargetKind TargetKind = ConstructTargetKind::CompleteObject;
            ConstructInitKind InitKind = ConstructInitKind::AggregateFieldList;
            TypeId ConstructedType;
            ResolvedMethodRef SelectedCtorOrCopy;
            std::uint32_t ActiveUnionFieldIndex = 0;
            bool InstallTargetVptr = false;
            std::span<const ResolvedMethodRef> InitHooksToRun;
    };

    class HirExpr
    {
        public:
            constexpr HirExprKind kind() const noexcept
            {
                return Kind;
            }

            constexpr TypeId type() const noexcept
            {
                return ExprType;
            }

            constexpr PlaceCategory category() const noexcept
            {
                return Category;
            }

            constexpr bool isUnalignedPacked() const noexcept
            {
                return IsUnalignedPacked;
            }

            constexpr HirOriginId origin() const noexcept
            {
                return Origin;
            }

            constexpr core::SourceId source() const noexcept
            {
                return Source;
            }

            constexpr core::SourceRange span() const noexcept
            {
                return Span;
            }

        protected:
            friend class HirArena;

            constexpr HirExpr(HirExprKind Kind, TypeId ExprType, PlaceCategory Category, bool IsUnalignedPacked, core::SourceId Source, core::SourceRange Span, HirOriginId Origin) noexcept
                : Kind(Kind),
                  Category(Category),
                  IsUnalignedPacked(IsUnalignedPacked),
                  ExprType(ExprType),
                  Source(Source),
                  Span(Span),
                  Origin(Origin)
            {
            }

        private:
            HirExprKind Kind;
            PlaceCategory Category;
            bool IsUnalignedPacked;
            TypeId ExprType;
            core::SourceId Source;
            core::SourceRange Span;
            HirOriginId Origin;
    };

    struct HirDestination
    {
            std::variant<std::monostate, LocalSlotId, const HirExpr*> Storage;

            static constexpr HirDestination none() noexcept
            {
                return {};
            }

            static constexpr HirDestination slot(LocalSlotId Slot) noexcept
            {
                return Slot.valid() ? HirDestination{Slot} : HirDestination{};
            }

            static constexpr HirDestination place(const HirExpr* PlaceExpr) noexcept
            {
                return PlaceExpr != nullptr ? HirDestination{PlaceExpr} : HirDestination{};
            }

            constexpr bool isNone() const noexcept
            {
                return std::holds_alternative<std::monostate>(Storage);
            }

            constexpr bool isSlot() const noexcept
            {
                return std::holds_alternative<LocalSlotId>(Storage);
            }

            constexpr bool isPlace() const noexcept
            {
                return std::holds_alternative<const HirExpr*>(Storage);
            }

            constexpr LocalSlotId slotId() const noexcept
            {
                return isSlot() ? std::get<LocalSlotId>(Storage) : LocalSlotId{};
            }

            constexpr const HirExpr* placeExpr() const noexcept
            {
                return isPlace() ? std::get<const HirExpr*>(Storage) : nullptr;
            }
    };

    static_assert(std::is_trivially_destructible_v<HirDestination>);

    struct HirQuoteArg
    {
            bool IsDynamicIdent = false;
            const HirExpr* Expr = nullptr;
    };

    class HirConstValExpr final : public HirExpr
    {
        public:
            ConstValId Value;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirSlotRefExpr final : public HirExpr
    {
        public:
            LocalSlotId Slot;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirGlobalRefExpr final : public HirExpr
    {
        public:
            DefId GlobalDef;
            const MonomorphKey* HostInstance = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirFuncRefExpr final : public HirExpr
    {
        public:
            DefId FuncDef;
            const MonomorphKey* InstanceKey = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirFieldAccessExpr final : public HirExpr
    {
        public:
            const HirExpr* Base = nullptr;
            std::uint32_t FieldIndex = 0;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirTupleElementExpr final : public HirExpr
    {
        public:
            const HirExpr* Base = nullptr;
            std::uint32_t ElementIndex = 0;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirArrayOrSliceIndexExpr final : public HirExpr
    {
        public:
            const HirExpr* Base = nullptr;
            const HirExpr* IndexExpr = nullptr;
            bool Unchecked = false;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirSliceRangeExpr final : public HirExpr
    {
        public:
            const HirExpr* Base = nullptr;
            const HirExpr* StartExpr = nullptr;
            const HirExpr* EndExpr = nullptr;
            bool Inclusive = false;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirDerefExpr final : public HirExpr
    {
        public:
            const HirExpr* PtrExpr = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirBindRefExpr final : public HirExpr
    {
        public:
            const HirExpr* TargetPlace = nullptr;
            bool IsConstRef = false;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirMoveSlotExpr final : public HirExpr
    {
        public:
            LocalSlotId Slot;
            std::span<const PartialMoveStep> PartialMovePath;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirAddressOfExpr final : public HirExpr
    {
        public:
            const HirExpr* PlaceExpr = nullptr;
            bool IsDirectUnionFieldAddr = false;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirUnaryArithExpr final : public HirExpr
    {
        public:
            HirUnaryOpKind Op = HirUnaryOpKind::Plus;
            const HirExpr* Operand = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirBinaryArithExpr final : public HirExpr
    {
        public:
            HirBinaryOpKind Op = HirBinaryOpKind::Add;
            const HirExpr* Lhs = nullptr;
            const HirExpr* Rhs = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    enum class HirLogicalOpKind : std::uint8_t
    {
        And,
        Or,
    };

    class HirShortCircuitLogicalExpr final : public HirExpr
    {
        public:
            HirLogicalOpKind Op = HirLogicalOpKind::And;
            const HirExpr* Lhs = nullptr;
            const HirExpr* Rhs = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirCastExpr final : public HirExpr
    {
        public:
            HirCastKind CastKind = HirCastKind::IntExtendOrTrunc;
            const HirExpr* Operand = nullptr;
            TypeId TestedTargetType;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirCheckCastExpr final : public HirExpr
    {
        public:
            const HirExpr* Operand = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    struct HirDirectCallTarget
    {
            DefId Callee;
            const MonomorphKey* Instance = nullptr;
    };

    struct HirIndirectCallTarget
    {
            const HirExpr* Callee = nullptr;
            IndirectCallKind Kind = IndirectCallKind::TwoSlotFunc;

            constexpr bool isSingleSlot() const noexcept
            {
                return Kind == IndirectCallKind::SingleSlotFuncPtr;
            }

            constexpr bool isExplicitCalleeMove() const noexcept
            {
                return Kind == IndirectCallKind::TwoSlotFuncExplicitMove;
            }
    };

    struct HirVirtualCallTarget
    {
            const HirExpr* Receiver = nullptr;
            std::uint32_t SlotIndex = 0;
            std::optional<TypeId> InterfaceType;
    };

    struct HirIntrinsicCallTarget
    {
            HirIntrinsicKind Kind = HirIntrinsicKind::None;
            std::uint16_t SubOp = 0;
            TypeId TargetType;
            const HirExpr* ElementInit = nullptr;
            DefId DirectCallee;
            const MonomorphKey* CalleeInstance = nullptr;
    };

    using HirCallTarget = std::variant<HirDirectCallTarget, HirIndirectCallTarget, HirVirtualCallTarget, HirIntrinsicCallTarget>;

    struct HirCallPayload
    {
            HirCallTarget Target;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;
            std::span<const std::uint32_t> VariadicEvalIndices;
            HirDestination SretDestination;
            ConstructTargetKind SretTargetKind = ConstructTargetKind::CompleteObject;
            bool IsNoReturn = false;

            const HirDirectCallTarget* directTarget() const noexcept
            {
                return std::get_if<HirDirectCallTarget>(&Target);
            }

            const HirIndirectCallTarget* indirectTarget() const noexcept
            {
                return std::get_if<HirIndirectCallTarget>(&Target);
            }

            const HirVirtualCallTarget* virtualTarget() const noexcept
            {
                return std::get_if<HirVirtualCallTarget>(&Target);
            }

            const HirIntrinsicCallTarget* intrinsicTarget() const noexcept
            {
                return std::get_if<HirIntrinsicCallTarget>(&Target);
            }

            HirCallDispatchKind dispatch() const noexcept
            {
                if (directTarget())
                {
                    return HirCallDispatchKind::DirectStatic;
                }
                if (const auto* Indirect = indirectTarget())
                {
                    return Indirect->isSingleSlot() ? HirCallDispatchKind::IndirectSingleSlotFuncPtr : HirCallDispatchKind::IndirectTwoSlotFunc;
                }
                if (const auto* Virtual = virtualTarget())
                {
                    return Virtual->InterfaceType ? HirCallDispatchKind::InterfaceVirtualSlot : HirCallDispatchKind::ClassVirtualSlot;
                }
                return HirCallDispatchKind::CompilerIntrinsic;
            }

            const HirExpr* calleeOrReceiver() const noexcept
            {
                if (const auto* Indirect = indirectTarget())
                {
                    return Indirect->Callee;
                }
                const auto* Virtual = virtualTarget();
                return Virtual ? Virtual->Receiver : nullptr;
            }

            const HirExpr* elementInit() const noexcept
            {
                const auto* Intrinsic = intrinsicTarget();
                return Intrinsic ? Intrinsic->ElementInit : nullptr;
            }
    };

    // Descriptors borrow their argument lists until HirBuilder::buildCall copies them into the arena.
    struct HirCallDesc : HirCallPayload
    {
            TypeId ResultType;
            PlaceCategory Category = PlaceCategory::Rvalue;
            bool IsUnalignedPacked = false;
            core::SourceRange Span;
    };

    class HirCallExpr final : public HirExpr, public HirCallPayload
    {
        private:
            friend class HirArena;

            HirCallExpr(const HirCallDesc& Descriptor, core::SourceId Source, HirOriginId Origin)
                : HirExpr(HirExprKind::Call, Descriptor.ResultType, Descriptor.Category, Descriptor.IsUnalignedPacked, Source, Descriptor.Span, Origin),
                  HirCallPayload(Descriptor)
            {
            }
    };

    class HirAwaitExpr final : public HirExpr
    {
        public:
            const HirExpr* Operand = nullptr;
            LocalSlotId TaskSlot;
            std::uint32_t SuspendId = 0;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirGeneratorNextExpr final : public HirExpr
    {
        public:
            LocalSlotId SelfSlot;
            ResolvedMethodRef TaskCtor;
            ResolvedMethodRef EmptyCtor;
            ResolvedMethodRef ValueCtor;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirConstructExpr final : public HirExpr
    {
        public:
            ConstructPlan Plan;
            HirDestination Destination;
            ConstructArrayMode ArrayMode = ConstructArrayMode::Elements;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirHeapNewExpr final : public HirExpr
    {
        public:
            ConstructPlan Plan;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirPlacementNewExpr final : public HirExpr
    {
        public:
            ConstructPlan Plan;
            const HirExpr* PlacementAddress = nullptr;
            bool IsDirectUnionFieldAddr = false;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirHeapDeleteExpr final : public HirExpr
    {
        public:
            const HirExpr* PtrExpr = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirMovePlaceExpr final : public HirExpr
    {
        public:
            const HirExpr* PlaceExpr = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirExplicitDeinitExpr final : public HirExpr
    {
        public:
            const HirExpr* PlaceExpr = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirMakeClosureExpr final : public HirExpr
    {
        public:
            HirDestination Destination;
            std::span<const HirExpr* const> CaptureInits;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirDynamicReflectQueryExpr final : public HirExpr
    {
        public:
            DynamicReflectQueryKind QueryKind = DynamicReflectQueryKind::TypeOf;
            const HirExpr* Operand = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirEvalQuoteExpr final : public HirExpr
    {
        public:
            frontend::ast::CodeSlotKind SlotKind = frontend::ast::CodeSlotKind::Expr;
            std::uint32_t QuoteTemplateId = 0;
            std::span<const HirQuoteArg> OrderedArgs;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    struct HirConstructMetaTypeDesc
    {
            MetaTypeConstructKind ConstructKind = MetaTypeConstructKind::Pointer;
            Qualifier Qual = Qualifier::Mut;
            bool IsCVariadic = false;
            DefId TemplateDef;
            const HirExpr* ParentMetaTypeExpr = nullptr;
            AbiKind FuncAbi = AbiKind::Ink;
            frontend::ast::FuncTypeSpelling FuncSpelling = frontend::ast::FuncTypeSpelling::Func;
            std::span<const HirExpr* const> Operands;
            std::span<const std::uint32_t> ParamIndexMap;
            core::SourceRange Span;
    };

    class HirConstructMetaTypeExpr final : public HirExpr
    {
        public:
            MetaTypeConstructKind ConstructKind = MetaTypeConstructKind::Pointer;
            Qualifier Qual = Qualifier::Mut;
            bool IsCVariadic = false;
            DefId TemplateDef;
            const HirExpr* ParentMetaTypeExpr = nullptr;
            AbiKind FuncAbi = AbiKind::Ink;
            frontend::ast::FuncTypeSpelling FuncSpelling = frontend::ast::FuncTypeSpelling::Func;
            std::span<const HirExpr* const> TypeOrValueOperands;
            std::span<const std::uint32_t> ParamIndexMap;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirMetaTypeIsExpr final : public HirExpr
    {
        public:
            const HirExpr* LhsTypeExpr = nullptr;
            const HirExpr* RhsTypeExpr = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirComptimeTypeQueryExpr final : public HirExpr
    {
        public:
            ComptimeTypeQueryKind QueryKind = ComptimeTypeQueryKind::TypeInfo;
            const HirExpr* TypeExpr = nullptr;
            std::uint32_t QueryingModuleIndex = 0;
            std::optional<std::uint32_t> TemplateDefModuleIndex;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirCompileDiagExpr final : public HirExpr
    {
        public:
            bool IsWarning = false;
            const HirExpr* MessageExpr = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirConditionalExpr final : public HirExpr
    {
        public:
            const HirExpr* Cond = nullptr;
            const HirExpr* ThenExpr = nullptr;
            const HirExpr* ElseExpr = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirStmtExpr final : public HirExpr
    {
        public:
            const HirBlockStmt* Block = nullptr;
            const HirExpr* ResultExpr = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirTrapExpr final : public HirExpr
    {
        public:
            HirTrapKind TrapKind = HirTrapKind::Unreachable;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

#define INK_HIR_EXPR(Kind, Type, ...) static_assert(std::is_trivially_destructible_v<Type>);
#include "ink/hir/hir_expr.def"
#undef INK_HIR_EXPR
} // namespace ink::hir

#endif
