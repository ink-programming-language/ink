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
#define INK_WELL_KNOWN_ITEM(Name) Name,
#include "ink/sema/session/well_known_item_kinds.def"
#undef INK_WELL_KNOWN_ITEM
        Count,
    };

    struct BuiltinDeclExpectation
    {
            WellKnownItemKind Kind;
            std::string_view Name;
            SemDeclKind DeclKind;
            bool IsTemplate;
    };

    inline constexpr BuiltinDeclExpectation BuiltinSourceDecls[] = {
        {WellKnownItemKind::SliceType, "slice", SemDeclKind::Struct, true},
        {WellKnownItemKind::MutSliceType, "mut_slice", SemDeclKind::Struct, true},
        {WellKnownItemKind::StringType, "string", SemDeclKind::Struct, false},
        {WellKnownItemKind::OptionalType, "optional", SemDeclKind::Struct, true},
        {WellKnownItemKind::CodeKindEnum, "CodeKind", SemDeclKind::Enum, false},
        {WellKnownItemKind::AttrRetentionEnum, "AttrRetention", SemDeclKind::Enum, false},
        {WellKnownItemKind::MetaTargetEnum, "MetaTarget", SemDeclKind::Enum, false},
        {WellKnownItemKind::DecoratorRoleEnum, "DecoratorRole", SemDeclKind::Enum, false},
        {WellKnownItemKind::DeclScopeEnum, "DeclScope", SemDeclKind::Enum, false},
        {WellKnownItemKind::TypeKindEnum, "TypeKind", SemDeclKind::Enum, false},
        {WellKnownItemKind::DiscriminantValueStruct, "DiscriminantValue", SemDeclKind::Struct, false},
        {WellKnownItemKind::AttrInfoStruct, "AttrInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::TemplateParamInfoStruct, "TemplateParamInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::ParamInfoStruct, "ParamInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::FieldInfoStruct, "FieldInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::MethodInfoStruct, "MethodInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::VariantInfoStruct, "VariantInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::TypeInfoStruct, "TypeInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::FuncInfoStruct, "FuncInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::ParamDeclInfoStruct, "ParamDeclInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::FieldDeclInfoStruct, "FieldDeclInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::VariantDeclInfoStruct, "VariantDeclInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::FuncDeclInfoStruct, "FuncDeclInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::VarDeclInfoStruct, "VarDeclInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::TypeDeclInfoStruct, "TypeDeclInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::WrapFuncInfoStruct, "WrapFuncInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::DeclInfoStruct, "DeclInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::TypeAugmentStruct, "TypeAugment", SemDeclKind::Struct, false},
        {WellKnownItemKind::InterfaceAugmentStruct, "InterfaceAugment", SemDeclKind::Struct, false},
        {WellKnownItemKind::FuncWrapStruct, "FuncWrap", SemDeclKind::Struct, false},
        {WellKnownItemKind::RuntimeTypeInfoStruct, "RuntimeTypeInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::RuntimeFieldInfoStruct, "RuntimeFieldInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::RuntimeMethodInfoStruct, "RuntimeMethodInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::RuntimeVariantInfoStruct, "RuntimeVariantInfo", SemDeclKind::Struct, false},
        {WellKnownItemKind::RuntimeTagInfoStruct, "RuntimeTagInfo", SemDeclKind::Struct, false},
    };

    enum class RepresentationMethod : std::uint8_t
    {
        Length,
        Pointer,
        MutablePointer,
        Bytes,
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

    constexpr std::string_view specialFormName(WellKnownItemKind Kind) noexcept
    {
        for (const auto& Form : SpecialForms)
        {
            INK_RETURN_IF(Form.Kind == Kind, Form.Name);
        }
        return {};
    }

    constexpr const SpecialFormDescriptor* findSpecialForm(std::string_view Name) noexcept
    {
        for (const auto& Form : SpecialForms)
        {
            INK_RETURN_IF(Form.Name == Name, &Form);
        }
        return nullptr;
    }

    struct BootstrapSignature
    {
            std::size_t TemplateArity;
            std::string_view Result;
            std::string_view First = {};
            std::string_view Second = {};

            constexpr std::size_t arity() const noexcept
            {
                return !Second.empty() ? 2U : !First.empty() ? 1U
                                                             : 0U;
            }
    };

    struct CorePreludeDescriptor
    {
            WellKnownItemKind Kind;
            SemDeclKind DeclKind;
            std::string_view Name;
            BootstrapSignature Signature;
    };

    // $0 and $1 refer to the corresponding template type parameters, independent of spelling.
    inline constexpr CorePreludeDescriptor CorePreludeExports[] = {
        {WellKnownItemKind::RangeType, SemDeclKind::Struct, "Range", {1U, {}}},
        {WellKnownItemKind::RangeInclusiveType, SemDeclKind::Struct, "RangeInclusive", {1U, {}}},
        {WellKnownItemKind::RangeFromType, SemDeclKind::Struct, "RangeFrom", {1U, {}}},
        {WellKnownItemKind::RangeToType, SemDeclKind::Struct, "RangeTo", {1U, {}}},
        {WellKnownItemKind::RangeToInclusiveType, SemDeclKind::Struct, "RangeToInclusive", {1U, {}}},
        {WellKnownItemKind::RangeFullType, SemDeclKind::Struct, "RangeFull", {0U, {}}},
        {WellKnownItemKind::SwapFunc, SemDeclKind::Function, "swap", {1U, "void", "&$0", "&$0"}},
        {WellKnownItemKind::AllocArrayDefaultFunc, SemDeclKind::Function, "allocArray", {1U, "mut_slice[$0]", "usize"}},
        {WellKnownItemKind::AllocArrayCopyFunc, SemDeclKind::Function, "allocArray", {1U, "mut_slice[$0]", "usize", "$0"}},
        {WellKnownItemKind::FreeArrayFunc, SemDeclKind::Function, "freeArray", {1U, "void", "mut_slice[$0]"}},
    };

    inline constexpr CorePreludeDescriptor CoreIntrinsics[] = {
        {WellKnownItemKind::IndexUncheckedIntrinsic, SemDeclKind::Function, "__ink_index_unchecked", {2U, "$1", "$0", "usize"}},
        {WellKnownItemKind::CharFromU32Intrinsic, SemDeclKind::Function, "__ink_char_from_u32", {0U, "optional[char]", "u32"}},
        {WellKnownItemKind::SwapIntrinsic, SemDeclKind::Function, "__ink_swap", {1U, "void", "&$0", "&$0"}},
        {WellKnownItemKind::DefaultInitElementIntrinsic, SemDeclKind::Function, "__ink_default_init_element", {1U, "void", "*$0"}},
        {WellKnownItemKind::CopyInitElementIntrinsic, SemDeclKind::Function, "__ink_copy_init_element", {1U, "void", "*$0", "&const $0"}},
        {WellKnownItemKind::FloatToStringIntrinsic, SemDeclKind::Function, "__ink_float_to_string", {1U, "string", "$0"}},
        {WellKnownItemKind::RawAllocArrayIntrinsic, SemDeclKind::Function, "__ink_raw_alloc_array", {1U, "mut_slice[$0]", "usize"}},
        {WellKnownItemKind::RawFreeArrayIntrinsic, SemDeclKind::Function, "__ink_raw_free_array", {1U, "void", "mut_slice[$0]"}},
        {WellKnownItemKind::PtrByteOffsetIntrinsic, SemDeclKind::Function, "__ink_ptr_byte_offset", {1U, "$0", "$0", "isize"}},
        {WellKnownItemKind::PtrAlignUpIntrinsic, SemDeclKind::Function, "__ink_ptr_align_up", {1U, "$0", "$0", "usize"}},
        {WellKnownItemKind::StringFromUtf8Intrinsic, SemDeclKind::Function, "__ink_string_from_utf8", {0U, "string", "slice[u8]"}},
    };

    inline constexpr CorePreludeDescriptor OptionalCoreIntrinsics[] = {
        {WellKnownItemKind::CountOnesIntrinsic, SemDeclKind::Function, "__ink_count_ones", {1U, "u32", "$0"}},
        {WellKnownItemKind::LeadingZerosIntrinsic, SemDeclKind::Function, "__ink_leading_zeros", {1U, "u32", "$0"}},
        {WellKnownItemKind::TrailingZerosIntrinsic, SemDeclKind::Function, "__ink_trailing_zeros", {1U, "u32", "$0"}},
        {WellKnownItemKind::SwapBytesIntrinsic, SemDeclKind::Function, "__ink_swap_bytes", {1U, "$0", "$0"}},
        {WellKnownItemKind::RotateLeftIntrinsic, SemDeclKind::Function, "__ink_rotate_left", {1U, "$0", "$0", "u32"}},
        {WellKnownItemKind::RotateRightIntrinsic, SemDeclKind::Function, "__ink_rotate_right", {1U, "$0", "$0", "u32"}},
        {WellKnownItemKind::OverflowAddIntrinsic, SemDeclKind::Function, "__ink_overflow_add", {1U, "tuple[$0, bool]", "$0", "$0"}},
        {WellKnownItemKind::OverflowSubIntrinsic, SemDeclKind::Function, "__ink_overflow_sub", {1U, "tuple[$0, bool]", "$0", "$0"}},
        {WellKnownItemKind::OverflowMulIntrinsic, SemDeclKind::Function, "__ink_overflow_mul", {1U, "tuple[$0, bool]", "$0", "$0"}},
        {WellKnownItemKind::IsComptimeIntrinsic, SemDeclKind::Function, "__ink_is_comptime", {0U, "bool"}},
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
            static std::optional<RepresentationMethod> identifyRepresentationMethod(const SemaSession& Session, hir::DefId MethodDef);
            static bool isBuiltinEmptyBodyIntrinsic(const SemaSession& Session, hir::DefId MethodDef) noexcept;

            bool bind(WellKnownItemKind Kind, hir::DefId Def);
            bool isBound(WellKnownItemKind Kind) const noexcept;
            hir::DefId require(WellKnownItemKind Kind) const noexcept;
            std::optional<hir::DefId> tryGet(WellKnownItemKind Kind) const noexcept;
            std::optional<WellKnownItemKind> identify(hir::DefId Def) const noexcept;

            bool verifyBuiltinModuleBindings(SemaSession& Session, ModuleId BuiltinModule) const;
            static bool matchesBootstrapSignature(const SemDeclHeader& Header, BootstrapSignature Signature, bool Placeholder);
            bool verifyCoreModuleBindings(SemaSession& Session, std::span<const ModuleId> CoreModules) const;
            static void syncTypeTableBindings(SemaSession& Session);
    };
} // namespace ink::sema

#endif
