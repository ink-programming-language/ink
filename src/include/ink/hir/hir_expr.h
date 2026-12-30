#ifndef INK_HIR_HIR_EXPR_H
#define INK_HIR_HIR_EXPR_H

#include "ink/core/support/macro_utils.h"
#include "ink/core/syntax/syntax_kinds.h"
#include "ink/hir/hir_module.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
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
#define INK_HIR_UNARY_OP(Name, Spelling) Name,
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_UNARY_OP
    };

    constexpr std::string_view unaryOpName(HirUnaryOpKind Op) noexcept
    {
        switch (Op)
        {
#define INK_HIR_UNARY_OP(Name, Spelling) \
    case HirUnaryOpKind::Name:           \
        return Spelling;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_UNARY_OP
        }
        return "?";
    }

    enum class HirBinaryOpKind : std::uint8_t
    {
#define INK_HIR_BINARY_OP(Name, Spelling) Name,
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_BINARY_OP
    };

    constexpr std::string_view binaryOpName(HirBinaryOpKind Op) noexcept
    {
        switch (Op)
        {
#define INK_HIR_BINARY_OP(Name, Spelling) \
    case HirBinaryOpKind::Name:           \
        return Spelling;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_BINARY_OP
        }
        return "?";
    }

    constexpr std::optional<bool> evalHirOrdering(HirBinaryOpKind Op, std::partial_ordering Ordering) noexcept
    {
        switch (Op)
        {
        case HirBinaryOpKind::Eq:
            return Ordering == std::partial_ordering::equivalent;
        case HirBinaryOpKind::Ne:
            return Ordering != std::partial_ordering::equivalent;
        case HirBinaryOpKind::Lt:
            return Ordering == std::partial_ordering::less;
        case HirBinaryOpKind::Le:
            return Ordering == std::partial_ordering::less || Ordering == std::partial_ordering::equivalent;
        case HirBinaryOpKind::Gt:
            return Ordering == std::partial_ordering::greater;
        case HirBinaryOpKind::Ge:
            return Ordering == std::partial_ordering::greater || Ordering == std::partial_ordering::equivalent;
        default:
            return std::nullopt;
        }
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
#define INK_HIR_ATOMIC_OP(Name, Code) Name = Code,
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_ATOMIC_OP
    };

    enum class HirMutexOpKind : std::uint16_t
    {
#define INK_HIR_MUTEX_OP(Name, Code) Name = Code,
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_MUTEX_OP
    };

    enum class HirIntrinsicKind : std::uint8_t
    {
#define INK_HIR_INTRINSIC(Name, Spelling) Name,
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_INTRINSIC
    };

    constexpr std::string_view intrinsicKindName(HirIntrinsicKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_HIR_INTRINSIC(Name, Spelling) \
    case HirIntrinsicKind::Name:          \
        return Spelling;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_INTRINSIC
        }
        return "unknown_intrinsic";
    }

    enum class HirTrapKind : std::uint32_t
    {
#define INK_HIR_TRAP(Name, Code, Spelling) Name = Code,
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_TRAP
    };

    constexpr std::string_view trapKindName(HirTrapKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_HIR_TRAP(Name, Code, Spelling) \
    case HirTrapKind::Name:                \
        return Spelling;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_TRAP
        }
        return "unknown_trap";
    }

    enum class HirCastKind : std::uint8_t
    {
#define INK_HIR_CAST(Name, Spelling) Name,
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_CAST
    };

    constexpr std::string_view castKindName(HirCastKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_HIR_CAST(Name, Spelling) \
    case HirCastKind::Name:          \
        return Spelling;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_CAST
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
            const HirExpr* Receiver = nullptr;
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

    using HirIntrinsicSubOp = std::variant<std::monostate, HirRuntimeReflectOpKind, HirAtomicOpKind, HirMutexOpKind>;

    struct HirIntrinsicCallTarget
    {
            HirIntrinsicKind Kind = HirIntrinsicKind::None;
            HirIntrinsicSubOp SubOp{};
            TypeId TargetType;
            const HirExpr* ElementInit = nullptr;
            DefId DirectCallee;
            const MonomorphKey* CalleeInstance = nullptr;

            constexpr std::uint16_t rawSubOp() const noexcept
            {
                if (const auto* Reflect = std::get_if<HirRuntimeReflectOpKind>(&SubOp))
                {
                    return static_cast<std::uint16_t>(*Reflect);
                }
                if (const auto* Atomic = std::get_if<HirAtomicOpKind>(&SubOp))
                {
                    return static_cast<std::uint16_t>(*Atomic);
                }
                if (const auto* Mutex = std::get_if<HirMutexOpKind>(&SubOp))
                {
                    return static_cast<std::uint16_t>(*Mutex);
                }
                return 0U;
            }

            constexpr bool setSubOpFromRaw(HirIntrinsicKind IntrinsicKind, std::uint16_t Raw) noexcept
            {
                switch (IntrinsicKind)
                {
                case HirIntrinsicKind::RuntimeReflectOp:
                    if (Raw <= static_cast<std::uint16_t>(HirRuntimeReflectOpKind::HandleEqual))
                    {
                        SubOp = static_cast<HirRuntimeReflectOpKind>(Raw);
                        return true;
                    }
                    return false;
                case HirIntrinsicKind::AtomicOp:
                    switch (static_cast<HirAtomicOpKind>(Raw))
                    {
#define INK_HIR_ATOMIC_OP(Name, Code)  \
    case HirAtomicOpKind::Name:        \
        SubOp = HirAtomicOpKind::Name; \
        return true;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_ATOMIC_OP
                    }
                    return false;
                case HirIntrinsicKind::MutexOp:
                    switch (static_cast<HirMutexOpKind>(Raw))
                    {
#define INK_HIR_MUTEX_OP(Name, Code)  \
    case HirMutexOpKind::Name:        \
        SubOp = HirMutexOpKind::Name; \
        return true;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_MUTEX_OP
                    }
                    return false;
                default:
                    if (Raw != 0U)
                    {
                        return false;
                    }
                    SubOp = std::monostate{};
                    return true;
                }
            }

            constexpr std::optional<HirRuntimeReflectOpKind> runtimeReflectOp() const noexcept
            {
                const auto* Op = std::get_if<HirRuntimeReflectOpKind>(&SubOp);
                return Op ? std::optional(*Op) : std::nullopt;
            }

            constexpr std::optional<HirAtomicOpKind> atomicOp() const noexcept
            {
                const auto* Op = std::get_if<HirAtomicOpKind>(&SubOp);
                return Op ? std::optional(*Op) : std::nullopt;
            }

            constexpr std::optional<HirMutexOpKind> mutexOp() const noexcept
            {
                const auto* Op = std::get_if<HirMutexOpKind>(&SubOp);
                return Op ? std::optional(*Op) : std::nullopt;
            }
    };

    using HirCallTarget = std::variant<HirDirectCallTarget, HirIndirectCallTarget, HirVirtualCallTarget, HirIntrinsicCallTarget>;

    // Invert a fixed parameter/field permutation without changing the evaluation order.
    // Aggregate constructors can omit the identity map.
    bool invertArgumentMapping(std::span<const std::uint32_t> ParamToEval, std::span<std::uint32_t> EvalToParam) noexcept;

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
                INK_RETURN_IF(directTarget(), HirCallDispatchKind::DirectStatic);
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
                if (const auto* Direct = directTarget())
                {
                    return Direct->Receiver;
                }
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

    // An array spread is a single evaluated operand irrespective of count.
    // Store its target interval explicitly, including the zero-length case.
    struct HirArrayProjection
    {
            std::uint64_t FirstElement = 0;
            std::uint64_t Length = 1;
            bool IsSpread = false;
            std::optional<HirCastKind> ElementCast;
    };

    class HirConstructExpr final : public HirExpr
    {
        public:
            ConstructPlan Plan;
            HirDestination Destination;
            ConstructArrayMode ArrayMode = ConstructArrayMode::Elements;
            std::span<const HirArrayProjection> ArrayProjections;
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
            core::CodeSlotKind SlotKind = core::CodeSlotKind::Expr;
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
            core::FuncTypeSpelling FuncSpelling = core::FuncTypeSpelling::Func;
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
            core::FuncTypeSpelling FuncSpelling = core::FuncTypeSpelling::Func;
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
