#ifndef INK_SEMA_SESSION_WELL_KNOWN_ITEMS_H
#define INK_SEMA_SESSION_WELL_KNOWN_ITEMS_H

#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace ink::sema
{
    class SemaSession;

    enum class WellKnownItemKind : std::uint8_t
    {
        SliceType,
        SliceDataField,
        SliceCountField,
        MutSliceType,
        MutSliceDataField,
        MutSliceCountField,
        StringType,
        StringDataField,
        StringTaggedLenField,
        OptionalType,

        CodeKindEnum,
        AttrRetentionEnum,
        MetaTargetEnum,
        DecoratorRoleEnum,
        DeclScopeEnum,

        TypeKindEnum,
        TypeInfoStruct,
        TemplateParamInfoStruct,
        FieldInfoStruct,
        MethodInfoStruct,
        ParamInfoStruct,
        VariantInfoStruct,
        DiscriminantValueStruct,
        AttrInfoStruct,
        DeclInfoStruct,
        FuncInfoStruct,
        TypeDeclInfoStruct,
        FuncDeclInfoStruct,
        FieldDeclInfoStruct,
        ParamDeclInfoStruct,
        VariantDeclInfoStruct,
        VarDeclInfoStruct,
        WrapFuncInfoStruct,
        TypeAugmentStruct,
        InterfaceAugmentStruct,
        FuncWrapStruct,

        RuntimeTypeInfoStruct,
        RuntimeFieldInfoStruct,
        RuntimeMethodInfoStruct,
        RuntimeVariantInfoStruct,
        RuntimeTagInfoStruct,

        TypeInfoSpecialForm,
        DeclShapeSpecialForm,
        IsUnmanagedSpecialForm,
        IsMovableSpecialForm,
        IsCopyConstructibleSpecialForm,
        IsCopyAssignableSpecialForm,
        IsMoveAssignableSpecialForm,
        HasEqSpecialForm,
        HasLtSpecialForm,
        HasLeSpecialForm,
        HasGtSpecialForm,
        HasGeSpecialForm,
        PackLenSpecialForm,
        TypeOfSpecialForm,
        CompileErrorSpecialForm,
        CompileWarningSpecialForm,
        MoveSpecialForm,
        AddrOfSpecialForm,
        PtrAddrSpecialForm,
        PtrDataSpecialForm,
        CastSpecialForm,
        DynCastSpecialForm,
        CheckCastSpecialForm,
        ConstCastSpecialForm,
        PtrCastSpecialForm,
        BitCastSpecialForm,
        RuntimeTypeInfoSpecialForm,
        RuntimeTypeOfSpecialForm,
        RuntimeSizeOfSpecialForm,
        RuntimeAlignOfSpecialForm,

        ReadFileFunc,
        ReadFileBytesFunc,
        AllocBufferFunc,
        FreeBufferFunc,

        RangeType,
        RangeInclusiveType,
        RangeFromType,
        RangeToType,
        RangeToInclusiveType,
        RangeFullType,
        SwapFunc,
        AllocArrayDefaultFunc,
        AllocArrayCopyFunc,
        FreeArrayFunc,

        SliceFromRawParts,
        MutSliceFromRawParts,
        AttrInfoAsRecordIntrinsic,
        IndexUncheckedIntrinsic,
        CharFromU32Intrinsic,
        SwapIntrinsic,
        DefaultInitElementIntrinsic,
        CopyInitElementIntrinsic,
        FloatToStringIntrinsic,
        RawAllocArrayIntrinsic,
        RawFreeArrayIntrinsic,
        PtrByteOffsetIntrinsic,
        PtrAlignUpIntrinsic,
        AtomicOpIntrinsic,
        MutexNativeIntrinsic,

        TaskType,
        TaskCtor,
        MutexGuardType,
        GeneratorType,
        GeneratorCtor,
        AsyncGeneratorType,
        AsyncGeneratorCtor,
        AsyncGeneratorNext,
        MemoryOrderEnum,
        TakeBufferElementIntrinsic,
        MutexType,
        MutexLock,
        MutexTryLock,
        AtomicType,
        AtomicCompareExchangeOrder,
        AtomicCompareExchangeOrders,

        Count,
    };

    struct SpecialFormDescriptor
    {
            WellKnownItemKind Kind;
            std::string_view Name;
            std::size_t TypeArity;
            std::size_t Arity;
            bool AllowLabels;
    };

    inline constexpr SpecialFormDescriptor SpecialForms[] = {
#define INK_SPECIAL_FORM(Kind, Spelling, TypeArity, Arity, AllowLabels) {WellKnownItemKind::Kind, Spelling, TypeArity, Arity, AllowLabels},
#include "ink/sema/session/well_known_items.def"
#undef INK_SPECIAL_FORM
    };

    struct WellKnownItems final
    {
            std::array<hir::DefId, static_cast<std::size_t>(WellKnownItemKind::Count)> Bindings{};

            static constexpr bool isCorePreludeExport(WellKnownItemKind Kind) noexcept
            {
                switch (Kind)
                {
                case WellKnownItemKind::RangeType:
                case WellKnownItemKind::RangeInclusiveType:
                case WellKnownItemKind::RangeFromType:
                case WellKnownItemKind::RangeToType:
                case WellKnownItemKind::RangeToInclusiveType:
                case WellKnownItemKind::RangeFullType:
                case WellKnownItemKind::SwapFunc:
                case WellKnownItemKind::AllocArrayDefaultFunc:
                case WellKnownItemKind::AllocArrayCopyFunc:
                case WellKnownItemKind::FreeArrayFunc:
                    return true;
                default:
                    return false;
                }
            }

            bool bind(WellKnownItemKind Kind, hir::DefId Def) noexcept;
            bool isBound(WellKnownItemKind Kind) const noexcept;
            hir::DefId require(WellKnownItemKind Kind) const noexcept;
            std::optional<hir::DefId> tryGet(WellKnownItemKind Kind) const noexcept;
            std::optional<WellKnownItemKind> identify(hir::DefId Def) const noexcept;

            bool verifyBuiltinModuleBindings(SemaSession& Session, ModuleId BuiltinModule) const;
            bool verifyCoreModuleBindings(SemaSession& Session, std::span<const ModuleId> CoreModules) const;
    };
} // namespace ink::sema

#endif
