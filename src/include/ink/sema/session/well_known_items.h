#ifndef INK_SEMA_SESSION_WELL_KNOWN_ITEMS_H
#define INK_SEMA_SESSION_WELL_KNOWN_ITEMS_H

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sem_decl.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>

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

    enum class BuiltinTypeConstructor : std::uint8_t
    {
        Array,
        Slice,
        MutSlice,
        Tuple,
        Code,
    };

    struct BuiltinConstructorDescriptor
    {
            std::string_view Name;
            BuiltinTypeConstructor Kind;
    };

    inline constexpr BuiltinConstructorDescriptor BuiltinConstructors[] = {
        {"array", BuiltinTypeConstructor::Array},
        {"slice", BuiltinTypeConstructor::Slice},
        {"mut_slice", BuiltinTypeConstructor::MutSlice},
        {"tuple", BuiltinTypeConstructor::Tuple},
        {"Code", BuiltinTypeConstructor::Code},
    };

    constexpr std::string_view builtinConstructorName(BuiltinTypeConstructor Kind) noexcept
    {
        for (const auto& Entry : BuiltinConstructors)
        {
            INK_RETURN_IF(Entry.Kind == Kind, Entry.Name);
        }
        return {};
    }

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

    struct CorePreludeDescriptor
    {
            WellKnownItemKind Kind;
            SemDeclKind DeclKind;
    };

    inline constexpr CorePreludeDescriptor CorePreludeExports[] = {
        {WellKnownItemKind::RangeType, SemDeclKind::Struct},
        {WellKnownItemKind::RangeInclusiveType, SemDeclKind::Struct},
        {WellKnownItemKind::RangeFromType, SemDeclKind::Struct},
        {WellKnownItemKind::RangeToType, SemDeclKind::Struct},
        {WellKnownItemKind::RangeToInclusiveType, SemDeclKind::Struct},
        {WellKnownItemKind::RangeFullType, SemDeclKind::Struct},
        {WellKnownItemKind::SwapFunc, SemDeclKind::Function},
        {WellKnownItemKind::AllocArrayDefaultFunc, SemDeclKind::Function},
        {WellKnownItemKind::AllocArrayCopyFunc, SemDeclKind::Function},
        {WellKnownItemKind::FreeArrayFunc, SemDeclKind::Function},
    };

    struct WellKnownItems final
    {
        private:
            std::array<hir::DefId, static_cast<std::size_t>(WellKnownItemKind::Count)> Bindings{};
            std::unordered_map<hir::DefId, WellKnownItemKind, hir::DefIdHash> ReverseBindings;

        public:
            static constexpr bool isCorePreludeExport(WellKnownItemKind Kind) noexcept
            {
                for (const auto& Export : CorePreludeExports)
                {
                    INK_RETURN_IF(Export.Kind == Kind, true);
                }
                return false;
            }

            static constexpr bool isComptimeOnlyBuiltinKind(WellKnownItemKind Kind) noexcept
            {
                switch (Kind)
                {
                case WellKnownItemKind::CodeKindEnum:
                case WellKnownItemKind::AttrRetentionEnum:
                case WellKnownItemKind::MetaTargetEnum:
                case WellKnownItemKind::DecoratorRoleEnum:
                case WellKnownItemKind::DeclScopeEnum:
                case WellKnownItemKind::TypeInfoStruct:
                case WellKnownItemKind::TemplateParamInfoStruct:
                case WellKnownItemKind::FieldInfoStruct:
                case WellKnownItemKind::MethodInfoStruct:
                case WellKnownItemKind::ParamInfoStruct:
                case WellKnownItemKind::VariantInfoStruct:
                case WellKnownItemKind::DiscriminantValueStruct:
                case WellKnownItemKind::AttrInfoStruct:
                case WellKnownItemKind::DeclInfoStruct:
                case WellKnownItemKind::FuncInfoStruct:
                case WellKnownItemKind::TypeDeclInfoStruct:
                case WellKnownItemKind::FuncDeclInfoStruct:
                case WellKnownItemKind::FieldDeclInfoStruct:
                case WellKnownItemKind::ParamDeclInfoStruct:
                case WellKnownItemKind::VariantDeclInfoStruct:
                case WellKnownItemKind::VarDeclInfoStruct:
                case WellKnownItemKind::WrapFuncInfoStruct:
                case WellKnownItemKind::TypeAugmentStruct:
                case WellKnownItemKind::InterfaceAugmentStruct:
                case WellKnownItemKind::FuncWrapStruct:
                    return true;
                default:
                    return false;
                }
            }

            static constexpr bool isRuntimeReflectHandleKind(WellKnownItemKind Kind) noexcept
            {
                switch (Kind)
                {
                case WellKnownItemKind::RuntimeTypeInfoStruct:
                case WellKnownItemKind::RuntimeFieldInfoStruct:
                case WellKnownItemKind::RuntimeMethodInfoStruct:
                case WellKnownItemKind::RuntimeVariantInfoStruct:
                case WellKnownItemKind::RuntimeTagInfoStruct:
                    return true;
                default:
                    return false;
                }
            }

            static constexpr bool isDeclIdentityReflectKind(WellKnownItemKind Kind) noexcept
            {
                switch (Kind)
                {
                case WellKnownItemKind::FieldInfoStruct:
                case WellKnownItemKind::FieldDeclInfoStruct:
                case WellKnownItemKind::MethodInfoStruct:
                case WellKnownItemKind::FuncDeclInfoStruct:
                case WellKnownItemKind::VariantInfoStruct:
                case WellKnownItemKind::VariantDeclInfoStruct:
                    return true;
                default:
                    return false;
                }
            }

            static std::optional<hir::HirRuntimeReflectOpKind> identifyRuntimeReflectMethod(const SemaSession& Session, hir::DefId MethodDef) noexcept;
            static std::optional<hir::HirIntrinsicKind> identifyCoreEmptyBodyIntrinsic(const SemaSession& Session, hir::DefId FuncDef) noexcept;
            static bool isBuiltinEmptyBodyIntrinsic(const SemaSession& Session, hir::DefId MethodDef) noexcept;

            bool bind(WellKnownItemKind Kind, hir::DefId Def);
            bool isBound(WellKnownItemKind Kind) const noexcept;
            hir::DefId require(WellKnownItemKind Kind) const noexcept;
            std::optional<hir::DefId> tryGet(WellKnownItemKind Kind) const noexcept;
            std::optional<WellKnownItemKind> identify(hir::DefId Def) const noexcept;

            bool verifyBuiltinModuleBindings(SemaSession& Session, ModuleId BuiltinModule) const;
            bool verifyCoreModuleBindings(SemaSession& Session, std::span<const ModuleId> CoreModules) const;
    };
} // namespace ink::sema

#endif
