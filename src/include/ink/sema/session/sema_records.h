#ifndef INK_SEMA_SESSION_SEMA_RECORDS_H
#define INK_SEMA_SESSION_SEMA_RECORDS_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/tokenizer/token.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"

#include <array>
#include <string_view>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace ink::sema
{
    enum class BuiltinAttrKind : std::uint8_t
    {
        None = 0,
        Abi,
        Repr,
        Packed,
        Align,
        Tag,
        LinkImport,
        LinkExport,
        Virtual,
        Override,
        Final,
        Reflect,
        Inline,
        Cold,
        NoReturn,
        Deprecated,
        Allow,
        Init,
        GlobalAllocator,
        NonCopyable,
        NonMovable,
        Mutable,
        Test,
    };

    namespace MetaTargetBit
    {
        inline constexpr std::uint64_t Struct = std::uint64_t{1U} << 0U;
        inline constexpr std::uint64_t Class = std::uint64_t{1U} << 1U;
        inline constexpr std::uint64_t Union = std::uint64_t{1U} << 2U;
        inline constexpr std::uint64_t Enum = std::uint64_t{1U} << 3U;
        inline constexpr std::uint64_t Interface = std::uint64_t{1U} << 4U;
        inline constexpr std::uint64_t TypeAlias = std::uint64_t{1U} << 5U;
        inline constexpr std::uint64_t Extend = std::uint64_t{1U} << 6U;
        inline constexpr std::uint64_t Attribute = std::uint64_t{1U} << 7U;
        inline constexpr std::uint64_t Decorator = std::uint64_t{1U} << 8U;
        inline constexpr std::uint64_t TopLevelVar = std::uint64_t{1U} << 9U;
        inline constexpr std::uint64_t TopLevelFunc = std::uint64_t{1U} << 10U;
        inline constexpr std::uint64_t Field = std::uint64_t{1U} << 11U;
        inline constexpr std::uint64_t MemberFunc = std::uint64_t{1U} << 12U;
        inline constexpr std::uint64_t InterfaceFunc = std::uint64_t{1U} << 13U;
        inline constexpr std::uint64_t LocalFunc = std::uint64_t{1U} << 14U;
        inline constexpr std::uint64_t EnumCase = std::uint64_t{1U} << 15U;
        inline constexpr std::uint64_t MemberType = std::uint64_t{1U} << 16U;
        inline constexpr std::uint64_t MemberTypeAlias = std::uint64_t{1U} << 17U;
        inline constexpr std::uint64_t LocalType = std::uint64_t{1U} << 18U;
        inline constexpr std::uint64_t LocalTypeAlias = std::uint64_t{1U} << 19U;
        inline constexpr std::uint64_t Import = std::uint64_t{1U} << 20U;
        inline constexpr std::uint64_t FuncType = std::uint64_t{1U} << 21U;
        inline constexpr std::uint64_t Lambda = std::uint64_t{1U} << 22U;
        inline constexpr std::uint64_t FuncBody = std::uint64_t{1U} << 23U;
        inline constexpr std::uint64_t ControlSyntax = std::uint64_t{1U} << 32U;

        inline constexpr std::uint64_t TopLevelDecl = Struct | Class | Union | Enum | Interface | TypeAlias | Extend | Attribute | TopLevelVar | TopLevelFunc;
        inline constexpr std::uint64_t TypeMember = Field | MemberFunc | EnumCase | MemberType | MemberTypeAlias;
        inline constexpr std::uint64_t InterfaceMember = InterfaceFunc;
        inline constexpr std::uint64_t AnyFunc = TopLevelFunc | MemberFunc | InterfaceFunc | LocalFunc;
        inline constexpr std::uint64_t LocalDecl = LocalFunc | LocalType | LocalTypeAlias;
    } // namespace MetaTargetBit

    enum class BuiltinArgShape : std::uint8_t
    {
        None,
        String,
        OptionalString,
        Priority,
        Alignment,
        LintNames,
        Tag,
    };

    struct BuiltinAttrDescriptor
    {
            std::string_view Name;
            BuiltinAttrKind Kind;
            std::array<std::uint64_t, 3> Masks;
            bool Reserved;
            bool Repeatable;
            BuiltinArgShape Shape;
            std::string_view Param;
    };

    inline std::span<const BuiltinAttrDescriptor> builtinAttributes() noexcept
    {
        using namespace MetaTargetBit;
        static constexpr BuiltinAttrDescriptor Entries[] = {
            {"abi", BuiltinAttrKind::Abi, {TopLevelFunc | TopLevelVar | FuncType, MemberFunc | FuncType, LocalFunc | Lambda | FuncType}, true, false, BuiltinArgShape::String, "name"},
            {"repr", BuiltinAttrKind::Repr, {Struct | Union | Enum, Struct | Union | Enum, Struct | Union | Enum}, true, false, BuiltinArgShape::String, "kind"},
            {"packed", BuiltinAttrKind::Packed, {Struct | Union, Struct | Union, Struct | Union}, true, false, BuiltinArgShape::None, ""},
            {"align", BuiltinAttrKind::Align, {Class | Struct | Union | TopLevelVar, Class | Struct | Union | Field, Class | Struct | Union}, true, false, BuiltinArgShape::Alignment, "alignment"},
            {"tag", BuiltinAttrKind::Tag, {Enum, Enum, Enum}, true, false, BuiltinArgShape::Tag, ""},
            {"linkImport", BuiltinAttrKind::LinkImport, {TopLevelFunc | TopLevelVar | Struct | Union, 0U, 0U}, true, false, BuiltinArgShape::OptionalString, "symbol"},
            {"linkExport", BuiltinAttrKind::LinkExport, {TopLevelFunc | TopLevelVar, 0U, 0U}, true, false, BuiltinArgShape::OptionalString, "symbol"},
            {"virtual", BuiltinAttrKind::Virtual, {0U, MemberFunc, 0U}, true, false, BuiltinArgShape::None, ""},
            {"override", BuiltinAttrKind::Override, {0U, MemberFunc | InterfaceFunc, 0U}, true, false, BuiltinArgShape::None, ""},
            {"final", BuiltinAttrKind::Final, {Class, Class | MemberFunc, Class}, true, false, BuiltinArgShape::None, ""},
            {"reflect", BuiltinAttrKind::Reflect, {Struct | Class | Union | Enum | Interface | Attribute, Struct | Class | Union | Enum | Interface, Struct | Class | Union | Enum | Interface}, true, false, BuiltinArgShape::None, ""},
            {"inline", BuiltinAttrKind::Inline, {TopLevelFunc, MemberFunc | InterfaceFunc, LocalFunc | Lambda}, true, false, BuiltinArgShape::OptionalString, "mode"},
            {"cold", BuiltinAttrKind::Cold, {TopLevelFunc, MemberFunc | InterfaceFunc, LocalFunc | Lambda}, true, false, BuiltinArgShape::None, ""},
            {"noreturn", BuiltinAttrKind::NoReturn, {TopLevelFunc, MemberFunc | InterfaceFunc, LocalFunc | Lambda}, true, false, BuiltinArgShape::None, ""},
            {"deprecated", BuiltinAttrKind::Deprecated, {TopLevelDecl, TypeMember | InterfaceMember, 0U}, true, false, BuiltinArgShape::OptionalString, "message"},
            {"allow", BuiltinAttrKind::Allow, {TopLevelDecl | Import | ControlSyntax, TypeMember | InterfaceMember | ControlSyntax, LocalDecl | Lambda | ControlSyntax}, true, true, BuiltinArgShape::LintNames, ""},
            {"test", BuiltinAttrKind::Test, {TopLevelFunc, 0U, 0U}, true, false, BuiltinArgShape::None, ""},
            {"init", BuiltinAttrKind::Init, {TopLevelFunc, 0U, 0U}, true, false, BuiltinArgShape::Priority, "priority"},
            {"globalAllocator", BuiltinAttrKind::GlobalAllocator, {TopLevelVar, 0U, 0U}, true, false, BuiltinArgShape::None, ""},
            {"noncopyable", BuiltinAttrKind::NonCopyable, {Struct | Class, Struct | Class, Struct | Class}, true, false, BuiltinArgShape::None, ""},
            {"nonmovable", BuiltinAttrKind::NonMovable, {Struct | Class, Struct | Class, Struct | Class}, true, false, BuiltinArgShape::None, ""},
            {"mutable", BuiltinAttrKind::Mutable, {0U, Field, 0U}, true, false, BuiltinArgShape::None, ""},
        };
        return Entries;
    }

    inline const BuiltinAttrDescriptor* builtinAttribute(BuiltinAttrKind Kind) noexcept
    {
        for (const auto& Desc : builtinAttributes())
        {
            if (Desc.Kind == Kind)
            {
                return &Desc;
            }
        }
        return nullptr;
    }

    enum class AttrRetentionKind : std::uint8_t
    {
        Comptime = 0,
        Runtime = 1,
    };

    enum class ExpansionPointKind : std::uint8_t
    {
        Splice,
        DecoratorGen,
        PackExpansion,
        ComptimeForIter,
    };

    struct ExpansionPoint
    {
            ExpansionPointKind Kind = ExpansionPointKind::Splice;
            ModuleId OriginModule;
            std::uint32_t PrePruneTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t OutputOrdinal = 0;
    };

    struct SyntaxMountTarget
    {
            SyntaxRootId Root;
            std::uint32_t AstNodeOrdinal = 0;
            const hir::MonomorphKey* HostInstance = nullptr;
            std::span<const ExpansionPoint> ExpansionChain;
    };

    using MountTarget = std::variant<InstantiatedDeclKey, SyntaxMountTarget>;

    struct AppliedAttribute
    {
            MountTarget Target;
            std::uint32_t MountOrdinal = 0;
            hir::DefId AttrDefId;
            const hir::MonomorphKey* AttrInstanceKey = nullptr;
            BuiltinAttrKind BuiltinKind = BuiltinAttrKind::None;
            AttrRetentionKind Retention = AttrRetentionKind::Comptime;
            bool IsEvaluated = false;
            std::span<const hir::ConstValId> EvaluatedArgs;
            std::span<const core::Name> RawLintIdentifiers;
            std::uint32_t ReadonlyRecordSlotId = 0xFFFF'FFFFU;
            hir::ConstValId MaterializedRuntimeTagVal;
            const frontend::ast::AttrItem* RawAstItem = nullptr;
            core::SourceId Source;
            core::SourceRange Span;
    };
    struct PendingExpansionWait
    {
            std::vector<std::uint32_t> PendingProducers;
    };

    template <typename Value>
    using ExpansionResult = std::expected<Value, std::variant<core::Diagnostic, PendingExpansionWait>>;

    struct SyntaxRootRecord
    {
            SyntaxRootId Id;
            core::SourceId Source;
            core::SourceRange Span;
            std::uint64_t InheritedAllowLintMask = 0;
    };

    struct Phase1Binding
    {
            std::uint32_t NodeOrdinal = 0;
            hir::DefId ResolvedDef;
            bool DeferredToInstantiation = false;
    };

    struct Phase1BindingTable
    {
            std::span<const SyntaxRootRecord> Roots;
            std::span<const Phase1Binding> Entries;
    };

    struct ClosureEntryKey
    {
            hir::TypeId ClosureType;
            hir::TypeId TargetFuncType;

            constexpr bool operator==(const ClosureEntryKey& Other) const noexcept = default;
    };

    struct DeclAttrSummary
    {
            bool IsReprC = false;
            bool IsPacked = false;
            bool IsVirtual = false;
            bool IsOverride = false;
            bool IsFinal = false;
            bool IsMutableField = false;
            bool IsNonCopyable = false;
            bool IsNonMovable = false;
            bool IsNoReturn = false;
            bool IsReflect = false;
            bool IsCold = false;
            bool IsDeprecated = false;
            bool IsGlobalAllocator = false;
            bool IsLinkImport = false;
            bool IsLinkExport = false;
            bool IsInitHook = false;
            bool IsUnitTest = false;
            bool HasExplicitAbi = false;
            hir::InlineHintKind InlineHint = hir::InlineHintKind::None;
            std::int64_t InitPriority = 0;
            std::uint64_t ExplicitAlign = 0;
            hir::TypeId ExplicitEnumTagType;
            hir::AbiKind ExplicitAbi = hir::AbiKind::Ink;
            std::optional<std::string> ExplicitLinkSymbol;
            std::string DeprecatedMessage;
    };

    struct CodeFragmentRecord
    {
            CodeFragmentId Id;
            frontend::ast::CodeSlotKind SlotKind = frontend::ast::CodeSlotKind::Expr;
            std::uint32_t PrimarySubstitutionOwner = frontend::ast::QuoteSubstitution::InvalidOwner;
            ModuleId OriginModule;
            core::SourceId Source;
            core::SourceRange Span;
            HygieneId DefinitionHygiene;
            std::vector<frontend::ast::QuoteToken> Tokens;
    };

    struct StageViewRecord
    {
            StageViewId Id;
            hir::DefId TargetDecl;
            const hir::MonomorphKey* InstanceKey = nullptr;
    };
} // namespace ink::sema

#endif
