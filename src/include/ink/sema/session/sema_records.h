#ifndef INK_SEMA_SESSION_SEMA_RECORDS_H
#define INK_SEMA_SESSION_SEMA_RECORDS_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/tokenizer/token.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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
        Count,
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
        inline constexpr std::uint64_t LocalVar = std::uint64_t{1U} << 24U;
        inline constexpr std::uint64_t ControlSyntax = std::uint64_t{1U} << 32U;

        inline constexpr std::uint64_t TopLevelDecl = Struct | Class | Union | Enum | Interface | TypeAlias | Extend | Attribute | TopLevelVar | TopLevelFunc;
        inline constexpr std::uint64_t TypeMember = Field | MemberFunc | EnumCase | MemberType | MemberTypeAlias;
        inline constexpr std::uint64_t InterfaceMember = InterfaceFunc;
        inline constexpr std::uint64_t AnyFunc = TopLevelFunc | MemberFunc | InterfaceFunc | LocalFunc;
        inline constexpr std::uint64_t LocalDecl = LocalFunc | LocalType | LocalTypeAlias | LocalVar;
    } // namespace MetaTargetBit

    enum class AttributeScope : std::uint8_t
    {
        TopLevel,
        Member,
        Local,
        Count,
    };

    using AttributeTargetMasks = std::array<std::uint64_t, static_cast<std::size_t>(AttributeScope::Count)>;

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

    struct BuiltinAttrDescriptor
    {
            std::string_view Name;
            BuiltinAttrKind Kind;
            AttributeTargetMasks Masks;
            bool Reserved;
            bool Repeatable;
            BuiltinArgShape Shape;
            std::string_view Param;
            bool DeclAttrSummary::* SummaryFlag = nullptr;
    };

    namespace detail
    {
        enum class AttrMultiplicity
        {
            Single,
            Repeatable,
        };

        constexpr AttributeTargetMasks allScopes(std::uint64_t Mask) noexcept
        {
            return {Mask, Mask, Mask};
        }

        constexpr BuiltinAttrDescriptor reservedAttr(std::string_view Name, BuiltinAttrKind Kind, AttributeTargetMasks Masks, BuiltinArgShape Shape = BuiltinArgShape::None, std::string_view Param = "", AttrMultiplicity Multiplicity = AttrMultiplicity::Single) noexcept
        {
            return {Name, Kind, Masks, true, Multiplicity == AttrMultiplicity::Repeatable, Shape, Param};
        }

        constexpr BuiltinAttrDescriptor flagAttr(std::string_view Name, BuiltinAttrKind Kind, AttributeTargetMasks Masks, bool DeclAttrSummary::* Flag) noexcept
        {
            return {Name, Kind, Masks, true, false, BuiltinArgShape::None, "", Flag};
        }

        // Registration order assigns declaration IDs. It differs from the enum order for Test.
        inline constexpr auto BuiltinAttributes = []()
        {
            using namespace MetaTargetBit;
            constexpr AttributeTargetMasks FunctionScopes{TopLevelFunc, MemberFunc | InterfaceFunc, LocalFunc | Lambda};
            return std::array{
                reservedAttr("abi", BuiltinAttrKind::Abi, {TopLevelFunc | TopLevelVar | FuncType, MemberFunc | FuncType, LocalFunc | Lambda | FuncType}, BuiltinArgShape::String, "name"),
                reservedAttr("repr", BuiltinAttrKind::Repr, allScopes(Struct | Union | Enum), BuiltinArgShape::String, "kind"),
                flagAttr("packed", BuiltinAttrKind::Packed, allScopes(Struct | Union), &DeclAttrSummary::IsPacked),
                reservedAttr("align", BuiltinAttrKind::Align, {Class | Struct | Union | TopLevelVar, Class | Struct | Union | Field, Class | Struct | Union}, BuiltinArgShape::Alignment, "alignment"),
                reservedAttr("tag", BuiltinAttrKind::Tag, allScopes(Enum), BuiltinArgShape::Tag),
                reservedAttr("linkImport", BuiltinAttrKind::LinkImport, {TopLevelFunc | TopLevelVar | Struct | Union, 0U, 0U}, BuiltinArgShape::OptionalString, "symbol"),
                reservedAttr("linkExport", BuiltinAttrKind::LinkExport, {TopLevelFunc | TopLevelVar, 0U, 0U}, BuiltinArgShape::OptionalString, "symbol"),
                flagAttr("virtual", BuiltinAttrKind::Virtual, {0U, MemberFunc, 0U}, &DeclAttrSummary::IsVirtual),
                flagAttr("override", BuiltinAttrKind::Override, {0U, MemberFunc | InterfaceFunc, 0U}, &DeclAttrSummary::IsOverride),
                flagAttr("final", BuiltinAttrKind::Final, {Class, Class | MemberFunc, Class}, &DeclAttrSummary::IsFinal),
                flagAttr("reflect", BuiltinAttrKind::Reflect, {Struct | Class | Union | Enum | Interface | Attribute, Struct | Class | Union | Enum | Interface, Struct | Class | Union | Enum | Interface}, &DeclAttrSummary::IsReflect),
                reservedAttr("inline", BuiltinAttrKind::Inline, FunctionScopes, BuiltinArgShape::OptionalString, "mode"),
                flagAttr("cold", BuiltinAttrKind::Cold, FunctionScopes, &DeclAttrSummary::IsCold),
                flagAttr("noreturn", BuiltinAttrKind::NoReturn, FunctionScopes, &DeclAttrSummary::IsNoReturn),
                reservedAttr("deprecated", BuiltinAttrKind::Deprecated, {TopLevelDecl, TypeMember | InterfaceMember, 0U}, BuiltinArgShape::OptionalString, "message"),
                reservedAttr("allow", BuiltinAttrKind::Allow, {TopLevelDecl | Import | FuncType | ControlSyntax, TypeMember | InterfaceMember | FuncType | ControlSyntax, LocalDecl | Lambda | FuncType | ControlSyntax}, BuiltinArgShape::LintNames, "", AttrMultiplicity::Repeatable),
                flagAttr("test", BuiltinAttrKind::Test, {TopLevelFunc, 0U, 0U}, &DeclAttrSummary::IsUnitTest),
                reservedAttr("init", BuiltinAttrKind::Init, {TopLevelFunc, 0U, 0U}, BuiltinArgShape::Priority, "priority"),
                flagAttr("globalAllocator", BuiltinAttrKind::GlobalAllocator, {TopLevelVar, 0U, 0U}, &DeclAttrSummary::IsGlobalAllocator),
                flagAttr("noncopyable", BuiltinAttrKind::NonCopyable, allScopes(Struct | Class), &DeclAttrSummary::IsNonCopyable),
                flagAttr("nonmovable", BuiltinAttrKind::NonMovable, allScopes(Struct | Class), &DeclAttrSummary::IsNonMovable),
                flagAttr("mutable", BuiltinAttrKind::Mutable, {0U, Field, 0U}, &DeclAttrSummary::IsMutableField),
            };
        }();

        inline constexpr auto BuiltinAttributesByKind = []()
        {
            std::array<const BuiltinAttrDescriptor*, static_cast<std::size_t>(BuiltinAttrKind::Count)> Index{};
            for (const auto& Entry : BuiltinAttributes)
            {
                Index[static_cast<std::size_t>(Entry.Kind)] = &Entry;
            }
            return Index;
        }();

        static_assert(BuiltinAttributes.size() + 1U == BuiltinAttributesByKind.size());
        static_assert(BuiltinAttributesByKind.front() == nullptr && std::ranges::count(BuiltinAttributesByKind, nullptr) == 1);
    } // namespace detail

    inline std::span<const BuiltinAttrDescriptor> builtinAttributes() noexcept
    {
        return detail::BuiltinAttributes;
    }

    inline const BuiltinAttrDescriptor* builtinAttribute(BuiltinAttrKind Kind) noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < detail::BuiltinAttributesByKind.size() ? detail::BuiltinAttributesByKind[Index] : nullptr;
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

    struct LintIdentifier
    {
            core::Name Name;
            core::SourceRange Span;
    };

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
            std::span<const LintIdentifier> RawLintIdentifiers;
            std::uint32_t ReadonlyRecordSlotId = std::numeric_limits<std::uint32_t>::max();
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

    enum class Phase1BindingKind : std::uint8_t
    {
        ResolvedEntity,
        CandidateSet,
        DeferredLookup,
    };

    struct SyntaxRootRecord
    {
            SyntaxRootId Id;
            core::SourceId Source;
            core::SourceRange Span;
            std::uint64_t InheritedAllowLintMask = 0;
            std::vector<std::uint32_t> RootOrdinals;
            std::uint32_t NodeCount = 0;
    };

    struct Phase1Binding
    {
            SyntaxRootId SyntaxRoot;
            std::uint32_t AstNodeOrdinal = 0;
            core::SourceRange Span;
            Phase1BindingKind Kind = Phase1BindingKind::ResolvedEntity;
            hir::DefId ResolvedDef;
            std::vector<hir::DefId> Candidates;
            core::Name DeferredName = core::NAME_None;
            HygieneId RefHygiene;
            ScopeId LexicalScope;
            std::uint32_t UseOrder = 0;
    };

    struct Phase1BindingTable
    {
            bool HasInvalidPublicSignature = false;
            std::vector<SyntaxRootRecord> Roots;
            std::vector<Phase1Binding> Entries;
            // Syntactic uses in delayed branches are retention hints only. NAME_None denotes a computed name.
            std::vector<core::Name> UnboundReferences;
            std::unordered_map<const void*, std::pair<SyntaxRootId, std::uint32_t>> AstNodeIndex;

            const Phase1Binding* find(SyntaxRootId Root, std::uint32_t Ordinal) const noexcept
            {
                for (const auto& Entry : Entries)
                {
                    if (Entry.SyntaxRoot == Root && Entry.AstNodeOrdinal == Ordinal)
                    {
                        return &Entry;
                    }
                }
                return nullptr;
            }

            const Phase1Binding* findByNodeOrSpan(SyntaxRootId Root, const void* Node, core::SourceRange Span) const noexcept
            {
                if (Node != nullptr)
                {
                    if (const auto It = AstNodeIndex.find(Node); It != AstNodeIndex.end() && It->second.first == Root)
                    {
                        return find(Root, It->second.second);
                    }
                }
                if (Span.isValid())
                {
                    for (const auto& Entry : Entries)
                    {
                        if (Entry.SyntaxRoot == Root && Entry.Span == Span)
                        {
                            return &Entry;
                        }
                    }
                }
                return nullptr;
            }
    };

    struct ClosureEntryKey
    {
            hir::TypeId ClosureType;
            hir::TypeId TargetFuncType;

            constexpr bool operator==(const ClosureEntryKey& Other) const noexcept = default;
    };

    enum class SpecialFragmentKind : std::uint8_t
    {
        Normal = 0,
        WrapOriginal,
        WrapOriginalCall,
        WrapArgExpr,
    };

    struct CodeSubstitutionSlot
    {
            std::uint32_t SlotIndex = 0;
            bool IsDynamicIdent = false;
            bool IsPackSequence = false;
            hir::TypeId PayloadType;
            hir::ConstValId CapturedPayload;
    };

    struct CodeFragmentRecord
    {
            CodeFragmentId Id;
            frontend::ast::CodeSlotKind SlotKind = frontend::ast::CodeSlotKind::Expr;
            SpecialFragmentKind SpecialKind = SpecialFragmentKind::Normal;
            bool IsWherePackExpansion = false;
            std::uint32_t WherePackTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceId WherePackSource;
            core::SourceRange WherePackSpan;
            hir::DefId BoundWrapTargetDef;
            std::uint32_t WrapParamIndex = 0;
            core::Name WrapParamName = core::NAME_None;
            bool WrapParamIsForward = false;
            std::uint32_t PrimarySubstitutionOwner = frontend::ast::QuoteSubstitution::InvalidOwner;
            ModuleId OriginModule;
            core::SourceId Source;
            core::SourceRange Span;
            HygieneId DefinitionHygiene;
            std::vector<frontend::ast::QuoteToken> Tokens;
            std::vector<CodeSubstitutionSlot> Substitutions;
    };

    struct SplicedCodeSlot
    {
            frontend::parser::ParsedCodeSlot Slot;
            HygieneId AppliedHygiene;
            HygieneId CallSiteHygiene;
            CodeFragmentId OriginFragment;
    };

    struct ResolvedDynamicIdent
    {
            bool IsIdentityMemberRef = false;
            core::Name Name = core::NAME_None;
            hir::DefId BoundMemberDef;
            hir::TypeId BoundOwnerType;
            const hir::MonomorphKey* BoundOwnerInstance = nullptr;
            HygieneId ResultHygiene;
    };

    struct ExpandedBaseItem
    {
            const frontend::ast::BaseType* BaseAst = nullptr;
            HygieneId Hygiene;
            std::span<const ExpansionPoint> ExpansionChain;
    };

    struct StageViewRecord
    {
            StageViewId Id;
            hir::DefId TargetDecl;
            const hir::MonomorphKey* InstanceKey = nullptr;
            bool IsFrozen = false;
            std::vector<hir::DefId> SnapshotFields;
            std::vector<hir::DefId> SnapshotMethods;
            std::vector<hir::DefId> SnapshotVariants;
            std::vector<ExpandedBaseItem> SnapshotBases;
            std::vector<AppliedAttribute> SnapshotAttrs;
    };

    struct AttributeDef
    {
            hir::DefId AttrDefId;
            BuiltinAttrKind BuiltinKind = BuiltinAttrKind::None;
            AttributeTargetMasks TargetMaskByScope = {};
            bool IsRepeatable = false;
            bool RawIdentifierArgs = false;
            AttrRetentionKind Retention = AttrRetentionKind::Comptime;
            hir::DefId CompanionRecordStructDef;
            hir::TypeId MetaRecordType;
    };

    enum class DecoratorRoleKind : std::uint8_t
    {
        StaticValidate = 0,
        Member,
        Augment,
        TopLevel,
        Wrap,
    };

    struct DecoratorDef
    {
            hir::DefId DecoratorDefId;
            DecoratorRoleKind Role = DecoratorRoleKind::StaticValidate;
            bool IsTemplate = false;
            bool IsInterfaceSideMember = false;
            AttributeTargetMasks TargetMaskByScope = {};
            hir::TypeId FirstParamType;
            hir::TypeId ReturnType;
            const frontend::ast::DecoratorDecl* AstDecl = nullptr;
    };

    struct DecoratorGeneratedBatch
    {
            HygieneId BatchHygiene;
            ExpansionPoint OriginPoint;
            std::span<const ExpansionPoint> ParentExpansionChain;
            std::vector<ExpandedBaseItem> AddedBases;
            std::vector<const frontend::ast::Decl*> AddedMembers;
            std::vector<const frontend::ast::Decl*> AddedTopLevelDecls;
    };

    struct DecoratorExpansionOutput
    {
            std::vector<DecoratorGeneratedBatch> Batches;
            HygieneId WrapBodyHygiene;
            const frontend::ast::BlockStmt* ReplacedWrapBody = nullptr;
            std::vector<hir::DefId> LoweredOriginalImplChain;
    };

    struct ValuePackElement
    {
            hir::LocalSlotId RootSlot;
            hir::TypeId SlotType;
            std::optional<std::uint32_t> CaptureField;
            std::optional<hir::ForwardMode> Mode;
    };

    struct ValuePackBinding
    {
            ScopeId DeclaringScope;
            std::uint32_t BindingOrdinal = 0;
            core::Name PackName = core::NAME_None;
            std::vector<ValuePackElement> Elements;
    };

    struct TemplateParamDesc
    {
            core::Name Name = core::NAME_None;
            bool IsTypeParam = true;
            bool IsPack = false;
            bool HasDefault = false;
            bool TypeIsDependent = false;
            hir::TypeId ResolvedValueParamType;
            const frontend::ast::TypeNode* ValueParamTypeAst = nullptr;
            const frontend::ast::Expr* DefaultArgAst = nullptr;
            SyntaxRootId DefaultArgSyntaxRoot;
            core::SourceRange Span;
    };

    struct ExpandedBaseItem;
    struct ExpandedSignatureSyntax;

    struct TemplateSkeleton
    {
            hir::DefId TemplateDef;
            ModuleId OriginModule;
            ScopeId DefinitionScope;
            ScopeId TemplateParamScope;
            std::vector<TemplateParamDesc> Params;
            const frontend::ast::WhereClause* WhereAst = nullptr;
            const frontend::ast::Decl* AstDecl = nullptr;
            const ExpandedSignatureSyntax* SignatureSyntax = nullptr;
            Phase1BindingTable Phase1Bindings;
            std::vector<hir::DefId> VisibleExtensionsAtDef;
            std::vector<hir::DefId> KnownDeductibleMembers;
    };

    enum class DeclContainerKind : std::uint8_t
    {
        ModuleTopLevel,
        StructBody,
        ClassBody,
        UnionBody,
        EnumBody,
        InterfaceBody,
        ExtendBody,
        LocalBlock,
    };

    struct ExpandedDeclPosition
    {
            const ExpandedDeclPosition* Parent = nullptr;
            std::optional<std::uint32_t> ExpandedOrder;
    };

    struct StaticValidationItem
    {
            const frontend::ast::ComptimeBlockDecl* BlockAst = nullptr;
            core::SourceId Source;
            const frontend::ast::Decorator* DecoratorAst = nullptr;
            hir::DefId TargetDeclDef;
            std::uint32_t DecoratorOrdinal = 0;
            const ExpandedDeclPosition* Position = nullptr;
            ScopeId LexicalScope;
            HygieneId Hygiene;
            std::uint64_t InheritedAllowLintMask = 0;
            std::span<const ExpansionPoint> ExpansionChain;
    };

    template <typename Item>
    struct SignatureItem
    {
            const Item* Syntax = nullptr;
            HygieneId Hygiene;
            std::span<const ExpansionPoint> ExpansionChain;
    };

    template <typename Item>
    struct SignatureSegment
    {
            SignatureItem<Item> Source;
            bool Deferred = false;
            std::span<const SignatureItem<Item>> Items;
    };

    struct ExpandedSignatureSyntax
    {
            InstantiatedDeclKey Owner;
            std::span<const SignatureSegment<frontend::ast::TemplateParam>> TemplateParams;
            std::span<const SignatureSegment<frontend::ast::Param>> Params;
            std::span<const SignatureSegment<frontend::ast::WhereItem>> ExpandedWhereConstraints;
            std::span<const frontend::ast::Param> FlattenedParams;
            bool HasCVariadic = false;
    };

    struct DeferredDecl
    {
            const frontend::ast::Decl* Syntax = nullptr;
            std::size_t BeforeStaticIndex = 0;
    };

    struct ExpandedContainer
    {
            hir::DefId ContainerDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            DeclContainerKind Kind = DeclContainerKind::ModuleTopLevel;
            ScopeId ContainerScope;
            std::vector<hir::DefId> OrderedDecls;
            std::deque<ExpandedDeclPosition> DeclarationPositions;
            std::vector<ExpandedBaseItem> ExpandedBases;
            std::unordered_map<InstantiatedDeclKey, const ExpandedSignatureSyntax*, InstantiatedDeclKeyHash> Signatures;
            std::vector<DeferredDecl> DeferredPendingDecls;
            std::vector<const StaticValidationItem*> ValidationItems;
            bool ExpansionCompleted = false;
    };

    struct InstanceOutputPlan
    {
            ModuleId HostDefModule;
            hir::DefId HostDeclDef;
            const hir::MonomorphKey* HostKey = nullptr;
            std::size_t Generation = 0;
            ScopeId AuxiliaryScope;
            std::vector<DecoratorGeneratedBatch> OrderedBatches;
            ExpandedContainer Declarations;
            std::size_t ExpandedBatches = 0;
            bool Committed = false;
            bool Invalidated = false;
    };

    class InstanceOutputRegistry final
    {
        public:
            InstanceOutputPlan& internPlan(const hir::MonomorphKey* HostKey, ModuleId HostDefModule, hir::DefId HostDeclDef);
            InstanceOutputPlan* findMutablePlan(const hir::MonomorphKey* HostKey) noexcept;
            const InstanceOutputPlan* findPlan(const hir::MonomorphKey* HostKey) const noexcept;
            void commitPlan(const hir::MonomorphKey* HostKey, std::size_t Generation);
            void invalidatePlan(const hir::MonomorphKey* HostKey, std::size_t Generation);
            void invalidatePlansForHostDecl(hir::DefId HostDeclDef, const std::function<void(const hir::MonomorphKey*, std::size_t)>& Invalidate);
            std::span<const InstanceOutputPlan* const> committedPlans() const noexcept;

        private:
            std::deque<InstanceOutputPlan> History;
            std::unordered_map<const hir::MonomorphKey*, InstanceOutputPlan*> Plans;
            std::unordered_map<const hir::MonomorphKey*, std::size_t> NextGenerationByHost;
            std::vector<const InstanceOutputPlan*> Committed;
    };

    struct InterfaceMethodIdentity
    {
            hir::TypeId DeclaringInterface;
            hir::DefId MethodDef;

            hir::ResolvedMethodRef method(const hir::TypeTable& Types) const noexcept
            {
                return {MethodDef, Types.get(DeclaringInterface).InstanceKey};
            }

            bool operator==(const InterfaceMethodIdentity& Other) const noexcept = default;
    };

    struct InterfaceSlotBinding
    {
            InterfaceMethodIdentity Requirement;
            hir::ResolvedMethodRef BoundImpl;
            bool IsExplicitImpl = false;
            bool IsAdoptedDefault = false;
            hir::TypeId DefaultOriginInterface;
            bool IsClassVirtualSlot = false;
            std::uint32_t ClassVTableSlot = std::numeric_limits<std::uint32_t>::max();
    };

    struct NominalHierarchyInfo
    {
            hir::TypeId OwnerType;
            hir::TypeId DirectBaseClass;
            std::vector<hir::TypeId> DirectInterfaces;
            std::vector<hir::TypeId> AllInterfaces;
            std::vector<hir::ResolvedMethodRef> VirtualIntroDecls;
            std::vector<hir::ResolvedMethodRef> MethodSlots;
            std::unordered_map<hir::TypeId, std::vector<InterfaceSlotBinding>> InterfaceBindings;
    };

    struct ValidatedExtend
    {
            hir::DefId ExtendDef;
            hir::TypeId ConcreteTargetType;
            bool IsGenericExtend = false;
            const TemplateSkeleton* Template = nullptr;
            const frontend::ast::TypeNode* TargetPattern = nullptr;
            std::vector<std::uint8_t> StructuralTargetKey;
    };

    enum class FfiUnsafeReason : std::uint8_t
    {
        None = 0,
        NotCAbiCompatible,
        PointerToReference,
        InkFunctionOrFuncPtr,
        UnsupportedFunctionAbi,
        UnsupportedFunctionVariadic,
        StringOwnedRaii,
        ReferenceNotPermitted,
        BareArrayByValue,
        NonMovableByValue,
        OverAlignedByValue,
    };

    enum class MaterializeFailure : std::uint8_t
    {
        None,
        CompileTimeOnly,
        UnsupportedRepresentation,
        InteriorMutability,
        UserLifecycle,
    };

    struct MaterializeTypeResult
    {
            MaterializeFailure Failure = MaterializeFailure::None;
            hir::TypeId OffendingType;
    };

    struct FfiSafetyResult
    {
            bool Safe = false;
            FfiUnsafeReason Reason = FfiUnsafeReason::NotCAbiCompatible;
            hir::TypeId OffendingType;
            hir::AbiKind OffendingAbi = hir::AbiKind::Ink;

            constexpr bool operator==(const FfiSafetyResult& Other) const noexcept = default;
    };
} // namespace ink::sema

#endif
