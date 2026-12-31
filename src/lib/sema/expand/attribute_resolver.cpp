#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "meta_option_util.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/arg_binder.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/qualified_path_util.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"

#include <bit>
#include <unordered_set>
#include <utility>

namespace ink::sema
{
    namespace
    {
        std::string_view scopeTargetDescription(std::uint64_t TargetKindBit) noexcept
        {
            static constexpr std::pair<std::uint64_t, std::string_view> Targets[] = {
                {MetaTargetBit::TopLevelFunc, "top-level function"},
                {MetaTargetBit::TopLevelVar, "top-level variable"},
                {MetaTargetBit::FuncType, "function type"},
                {MetaTargetBit::Lambda, "lambda expression"},
                {MetaTargetBit::Struct, "struct declaration"},
                {MetaTargetBit::Class, "class declaration"},
                {MetaTargetBit::Union, "union declaration"},
                {MetaTargetBit::Enum, "enum declaration"},
                {MetaTargetBit::MemberFunc, "member function"},
                {MetaTargetBit::Field, "field"},
                {MetaTargetBit::EnumCase, "enum variant"},
                {MetaTargetBit::LocalFunc, "local function"},
                {MetaTargetBit::LocalVar, "local variable"},
                {MetaTargetBit::Import, "import declaration"},
            };
            for (const auto& [Bit, Description] : Targets)
            {
                INK_RETURN_IF((TargetKindBit & Bit) != 0U, Description);
            }
            return "this declaration";
        }

        bool decodeAbiAttribute(SemaSession& Session, const AppliedAttribute& Attr, hir::AbiKind& OutAbi, bool& OutHasExplicitAbi)
        {
            const std::string& Name = Session.constValPool().get(Attr.EvaluatedArgs.front()).stringValue();
            const auto ParsedAbi = hir::parseAbi(Name);
            if (!ParsedAbi)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, "abi", "unknown ABI name '" + Name + "'");
                return false;
            }
            OutAbi = *ParsedAbi;
            OutHasExplicitAbi = true;
            return true;
        }

        bool decodeInlineAttribute(SemaSession& Session, const AppliedAttribute& Attr, hir::InlineHintKind& OutInlineHint)
        {
            if (Attr.EvaluatedArgs.empty())
            {
                OutInlineHint = hir::InlineHintKind::Hint;
                return true;
            }
            const std::string& Mode = Session.constValPool().get(Attr.EvaluatedArgs.front()).stringValue();
            if (Mode == "hint")
            {
                OutInlineHint = hir::InlineHintKind::Hint;
                return true;
            }
            if (Mode == "always")
            {
                OutInlineHint = hir::InlineHintKind::Always;
                return true;
            }
            if (Mode == "never")
            {
                OutInlineHint = hir::InlineHintKind::Never;
                return true;
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, "inline", "expected 'hint', 'always', or 'never'");
            return false;
        }

        namespace meta_enum
        {
            enum class MetaTargetOrdinal : std::uint64_t
            {
#define INK_META_TARGET_ENUM(Name, Ordinal) Name = Ordinal,
#include "ink/sema/session/builtin_meta_enums.def"
#undef INK_META_TARGET_ENUM
            };

            enum class DeclScopeOrdinal : std::uint64_t
            {
#define INK_DECL_SCOPE_ENUM(Name, Ordinal) Name = Ordinal,
#include "ink/sema/session/builtin_meta_enums.def"
#undef INK_DECL_SCOPE_ENUM
            };

            enum class AttrRetentionOrdinal : std::uint64_t
            {
#define INK_ATTR_RETENTION_ENUM(Name, Ordinal) Name = Ordinal,
#include "ink/sema/session/builtin_meta_enums.def"
#undef INK_ATTR_RETENTION_ENUM
            };

            constexpr std::uint64_t DeclScopeCount = static_cast<std::uint64_t>(DeclScopeOrdinal::Local) + 1U;
        } // namespace meta_enum

        std::string_view attributeName(SemaSession& Session, const AttributeDef& Definition)
        {
            if (const auto* Builtin = builtinAttribute(Definition.BuiltinKind))
            {
                return Builtin->Name;
            }
            const auto* Header = Session.findLoadedDeclHeader(Definition.AttrDefId);
            return Header ? core::NamePool::instance().text(Header->Name) : std::string_view("<attribute>");
        }
    } // namespace

    std::uint64_t targetBitForDecl(const SemDeclHeader& Header, ScopeKind ContainerKind) noexcept
    {
        const std::uint64_t TypePosition = (ContainerKind == ScopeKind::NominalBody || ContainerKind == ScopeKind::ExtendBody) ? MetaTargetBit::MemberType : (ContainerKind == ScopeKind::LexicalBlock ? MetaTargetBit::LocalType : 0U);
        switch (Header.Kind)
        {
        case SemDeclKind::Function:
            return ContainerKind == ScopeKind::LexicalBlock ? MetaTargetBit::LocalFunc : MetaTargetBit::TopLevelFunc;
        case SemDeclKind::LocalVar:
            return MetaTargetBit::LocalVar;
        case SemDeclKind::GlobalVar:
            return MetaTargetBit::TopLevelVar;
        case SemDeclKind::Field:
        case SemDeclKind::StaticField:
            return MetaTargetBit::Field;
        case SemDeclKind::Method:
        case SemDeclKind::ExplicitInterfaceImplMethod:
        case SemDeclKind::Constructor:
        case SemDeclKind::InitHookMethod:
        case SemDeclKind::DeinitMethod:
            return ContainerKind == ScopeKind::InterfaceBody ? MetaTargetBit::InterfaceFunc : MetaTargetBit::MemberFunc;
        case SemDeclKind::Struct:
            return MetaTargetBit::Struct | TypePosition;
        case SemDeclKind::Class:
            return MetaTargetBit::Class | TypePosition;
        case SemDeclKind::Union:
            return MetaTargetBit::Union | TypePosition;
        case SemDeclKind::Enum:
            return MetaTargetBit::Enum | TypePosition;
        case SemDeclKind::Interface:
            return MetaTargetBit::Interface | TypePosition;
        case SemDeclKind::TypeAlias:
            return MetaTargetBit::TypeAlias | (ContainerKind == ScopeKind::LexicalBlock ? MetaTargetBit::LocalTypeAlias : (ContainerKind == ScopeKind::ModuleRoot ? 0U : MetaTargetBit::MemberTypeAlias));
        case SemDeclKind::Extend:
            return MetaTargetBit::Extend;
        case SemDeclKind::Attribute:
            return MetaTargetBit::Attribute;
        case SemDeclKind::Decorator:
            return MetaTargetBit::Decorator;
        case SemDeclKind::EnumVariant:
            return MetaTargetBit::EnumCase;
        default:
            return 0U;
        }
    }

    bool addMetaTargetMask(std::uint64_t Ordinal, AttributeTargetMasks& OutMasks, bool AllowFuncBody) noexcept
    {
        using namespace MetaTargetBit;
        using Ord = meta_enum::MetaTargetOrdinal;
        constexpr std::size_t Top = static_cast<std::size_t>(AttributeScope::TopLevel);
        constexpr std::size_t Mem = static_cast<std::size_t>(AttributeScope::Member);
        constexpr std::size_t Loc = static_cast<std::size_t>(AttributeScope::Local);
        switch (static_cast<Ord>(Ordinal))
        {
        case Ord::Struct:
            OutMasks[Top] |= Struct;
            OutMasks[Mem] |= Struct;
            OutMasks[Loc] |= Struct;
            return true;
        case Ord::Class:
            OutMasks[Top] |= Class;
            OutMasks[Mem] |= Class;
            OutMasks[Loc] |= Class;
            return true;
        case Ord::Union:
            OutMasks[Top] |= Union;
            OutMasks[Mem] |= Union;
            OutMasks[Loc] |= Union;
            return true;
        case Ord::Enum:
            OutMasks[Top] |= Enum;
            OutMasks[Mem] |= Enum;
            OutMasks[Loc] |= Enum;
            return true;
        case Ord::Interface:
            OutMasks[Top] |= Interface;
            OutMasks[Mem] |= Interface;
            OutMasks[Loc] |= Interface;
            return true;
        case Ord::TypeAlias:
            OutMasks[Top] |= TypeAlias;
            OutMasks[Mem] |= TypeAlias;
            OutMasks[Loc] |= TypeAlias;
            return true;
        case Ord::Extend:
            OutMasks[Top] |= Extend;
            return true;
        case Ord::Attribute:
            OutMasks[Top] |= Attribute;
            return true;
        case Ord::Decorator:
            return false;
        case Ord::TopLevelVar:
            OutMasks[Top] |= TopLevelVar;
            return true;
        case Ord::TopLevelFunc:
            OutMasks[Top] |= TopLevelFunc;
            return true;
        case Ord::Field:
            OutMasks[Mem] |= Field;
            return true;
        case Ord::MemberFunc:
            OutMasks[Mem] |= MemberFunc;
            return true;
        case Ord::InterfaceFunc:
            OutMasks[Mem] |= InterfaceFunc;
            return true;
        case Ord::LocalFunc:
            OutMasks[Loc] |= LocalFunc;
            return true;
        case Ord::EnumCase:
            OutMasks[Mem] |= EnumCase;
            return true;
        case Ord::MemberType:
            OutMasks[Mem] |= MemberType;
            return true;
        case Ord::MemberTypeAlias:
            OutMasks[Mem] |= MemberTypeAlias;
            return true;
        case Ord::LocalType:
            OutMasks[Loc] |= LocalType;
            return true;
        case Ord::LocalTypeAlias:
            OutMasks[Loc] |= LocalTypeAlias;
            return true;
        case Ord::Import:
            OutMasks[Top] |= Import;
            return true;
        case Ord::FuncType:
            return false;
        case Ord::Lambda:
            OutMasks[Loc] |= Lambda;
            return true;
        case Ord::FuncBody:
            INK_RETURN_IF(!AllowFuncBody, false);
            [[fallthrough]];
        case Ord::AnyFunc:
            OutMasks[Top] |= TopLevelFunc;
            OutMasks[Mem] |= MemberFunc | InterfaceFunc;
            OutMasks[Loc] |= LocalFunc;
            return true;
        case Ord::TopLevelDecl:
            OutMasks[Top] |= TopLevelDecl;
            return true;
        case Ord::TypeMember:
            OutMasks[Mem] |= TypeMember;
            return true;
        case Ord::InterfaceMember:
            OutMasks[Mem] |= InterfaceMember;
            return true;
        case Ord::LocalDecl:
            OutMasks[Loc] |= LocalFunc | LocalType | LocalTypeAlias;
            return true;
        default:
            return false;
        }
    }

    AttributeResolver::AttributeResolver(SemaSession& Session, AttributeEvalCallback Evaluate, AttributeTypeEvalCallback EvaluateType)
        : Session(Session),
          Evaluate(std::move(Evaluate)),
          EvaluateType(std::move(EvaluateType))
    {
        INK_PANIC_IF(!this->Evaluate || !this->EvaluateType, "AttributeResolver requires both constant and type evaluators");
    }

    void AttributeResolver::setCustomAttrHelpers(CustomAttrHelperCallbacks Helpers)
    {
        CustomHelpers = std::move(Helpers);
    }

    bool AttributeResolver::parseCustomAttributeDecl(hir::DefId AttrDeclDef, const frontend::ast::AttributeDecl& AstDecl, ScopeId Scope)
    {
        const SemDeclHeader* AttrHdr = Session.findLoadedDeclHeader(AttrDeclDef);
        INK_RETURN_IF(AttrHdr == nullptr, false);
        const core::SourceId Source = AttrHdr->Origin.Source;
        const core::SourceRange Span = AstDecl.getSourceRange();
        const std::string AttrName = AttrHdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(AttrHdr->Name)) : std::string("<attribute>");

        const QueryKey Key = QueryKey::makeDecl(QueryKind::AttributeDefRegister, AttrDeclDef);
        QueryGuard Guard(Session.queryEngine(), Key, Source, Span);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            return Session.findAttributeDef(AttrDeclDef) != nullptr;
        }
        INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, false);

        bool Ok = true;
        if (AstDecl.modifiers().IsComptime)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeDeclInvalidContext>(Source, Span, AttrName, "attribute declaration cannot have 'comptime' modifier");
            Ok = false;
        }

        const hir::TypeId MetaTargetTy = Session.wellKnownNominalType(WellKnownItemKind::MetaTargetEnum);
        const hir::TypeId DeclScopeTy = Session.wellKnownNominalType(WellKnownItemKind::DeclScopeEnum);
        const hir::TypeId AttrRetTy = Session.wellKnownNominalType(WellKnownItemKind::AttrRetentionEnum);

        auto EvalOptionEnumList = [&](const frontend::ast::MetaOption& Opt, hir::TypeId ExpectedEnumTy, std::string_view KeyName, std::vector<std::uint64_t>& OutOrdinals) -> bool
        {
            const auto Report = [&](core::SourceRange ErrSpan, std::string_view Message)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, ErrSpan, KeyName, AttrName, Message);
            };
            return evalMetaOptionEnumList(Session, Opt, ExpectedEnumTy, Scope, Source, Evaluate, Report, OutOrdinals);
        };

        bool SeenTarget = false;
        bool SeenScope = false;
        bool SeenRetention = false;
        bool SeenRepeatable = false;
        AttributeTargetMasks RawTargetMasks{};
        std::array<bool, 3> AllowedScopes{true, true, true};
        AttrRetentionKind Retention = AttrRetentionKind::Comptime;
        bool IsRepeatable = false;

        for (const auto& Opt : AstDecl.Options)
        {
            const std::string_view KeyText = core::NamePool::instance().text(Opt.Key);
            if (KeyText == "target")
            {
                if (SeenTarget)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.KeySpan, KeyText, AttrName, "duplicate meta option");
                    Ok = false;
                    continue;
                }
                SeenTarget = true;
                std::vector<std::uint64_t> TargetOrds;
                if (!EvalOptionEnumList(Opt, MetaTargetTy, KeyText, TargetOrds))
                {
                    Ok = false;
                    continue;
                }
                for (const std::uint64_t Ord : TargetOrds)
                {
                    if (!addMetaTargetMask(Ord, RawTargetMasks))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.Span, KeyText, AttrName, "target is not permitted on an attribute declaration");
                        Ok = false;
                    }
                }
            }
            else if (KeyText == "scope")
            {
                if (SeenScope)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.KeySpan, KeyText, AttrName, "duplicate meta option");
                    Ok = false;
                    continue;
                }
                SeenScope = true;
                std::vector<std::uint64_t> ScopeOrds;
                if (!EvalOptionEnumList(Opt, DeclScopeTy, KeyText, ScopeOrds))
                {
                    Ok = false;
                    continue;
                }
                AllowedScopes = {false, false, false};
                for (const std::uint64_t Ord : ScopeOrds)
                {
                    if (Ord < meta_enum::DeclScopeCount)
                    {
                        AllowedScopes[Ord] = true;
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.Span, KeyText, AttrName, "unknown DeclScope value");
                        Ok = false;
                    }
                }
            }
            else if (KeyText == "retention")
            {
                if (SeenRetention)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.KeySpan, KeyText, AttrName, "duplicate meta option");
                    Ok = false;
                    continue;
                }
                SeenRetention = true;
                if (Opt.Value == nullptr || !AttrRetTy.valid())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.Span, KeyText, AttrName, "expected AttrRetention.Comptime or AttrRetention.Runtime");
                    Ok = false;
                    continue;
                }
                const auto Val = Evaluate(Opt.Value, AttrRetTy, Scope, Source);
                if (!Val)
                {
                    Ok = false;
                    continue;
                }
                const auto Ord = Session.constValPool().get(*Val).intValue().tryGetUInt64();
                if (!Ord || (*Ord != static_cast<std::uint64_t>(meta_enum::AttrRetentionOrdinal::Comptime) && *Ord != static_cast<std::uint64_t>(meta_enum::AttrRetentionOrdinal::Runtime)))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.Span, KeyText, AttrName, "invalid AttrRetention value");
                    Ok = false;
                    continue;
                }
                Retention = *Ord == static_cast<std::uint64_t>(meta_enum::AttrRetentionOrdinal::Runtime) ? AttrRetentionKind::Runtime : AttrRetentionKind::Comptime;
            }
            else if (KeyText == "repeatable")
            {
                if (SeenRepeatable)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.KeySpan, KeyText, AttrName, "duplicate meta option");
                    Ok = false;
                    continue;
                }
                SeenRepeatable = true;
                if (Opt.Value == nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.Span, KeyText, AttrName, "expected compile-time bool");
                    Ok = false;
                    continue;
                }
                const auto Val = Evaluate(Opt.Value, Session.typeTable().builtinBool(), Scope, Source);
                if (!Val || Session.constValPool().get(*Val).Kind != ComptimeValueKind::Bool)
                {
                    Ok = false;
                    continue;
                }
                IsRepeatable = Session.constValPool().get(*Val).boolValue();
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Opt.KeySpan, KeyText, AttrName, "unknown attribute option");
                Ok = false;
            }
        }

        if (!SeenTarget)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaOptionInvalid>(Source, Span, "target", AttrName, "attribute declaration requires a 'target' option");
            Ok = false;
        }

        AttributeTargetMasks FinalMasks{};
        for (std::size_t S = 0U; S < 3U; ++S)
        {
            FinalMasks[S] = AllowedScopes[S] ? RawTargetMasks[S] : 0U;
        }
        if (Ok && FinalMasks[0] == 0U && FinalMasks[1] == 0U && FinalMasks[2] == 0U)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeDeclInvalidContext>(Source, Span, AttrName, "target and scope have an empty intersection");
            Ok = false;
        }

        // Validate attribute parameters: all named, no discard '_', no pack, no C variadic, no forward, no reference types.
        if (AstDecl.Params.has_value())
        {
            if (AstDecl.Params->HasCVariadic)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeParamInvalid>(Source, AstDecl.Params->VariadicSpan, "...", AttrName, "attribute cannot have C variadic parameters");
                Ok = false;
            }
            for (const auto& ParamNode : AstDecl.Params->Params)
            {
                if (ParamNode.isSplice())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeParamInvalid>(Source, ParamNode.Span, "<splice>", AttrName, "attribute parameters cannot contain splices");
                    Ok = false;
                    continue;
                }
                const auto* Normal = ParamNode.normal();
                if (Normal == nullptr)
                {
                    continue;
                }
                const std::string PName = Normal->Name.isIdentifier() ? std::string(core::NamePool::instance().text(Normal->Name.identifier())) : std::string("_");
                if (Normal->Name.isDiscard() || !Normal->Name.isIdentifier())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeParamInvalid>(Source, Normal->Name.Span, PName, AttrName, "attribute parameter must have a valid identifier name");
                    Ok = false;
                }
                if (Normal->IsPack)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeParamInvalid>(Source, ParamNode.Span, PName, AttrName, "attribute cannot have parameter packs");
                    Ok = false;
                }
                if (Normal->IsForward)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeParamInvalid>(Source, ParamNode.Span, PName, AttrName, "attribute cannot have 'forward' parameters");
                    Ok = false;
                }
                const bool DirectRef = Normal->Type != nullptr && Normal->Type->getKind() == frontend::ast::TypeKind::Reference;
                const auto Resolved = !DirectRef && !AttrHdr->IsTemplate && Normal->Type != nullptr && CustomHelpers.ResolveParameterType ? CustomHelpers.ResolveParameterType(Normal->Type, Scope) : hir::TypeId{};
                const bool ResolvedRef = Resolved.valid() && Session.typeTable().get(Resolved).Kind == hir::SemTypeKind::Reference;
                if (DirectRef || ResolvedRef)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeParamInvalid>(Source, Normal->Type->getSourceRange(), PName, AttrName, "attribute parameter cannot have a reference type");
                    Ok = false;
                }
                else if (Retention == AttrRetentionKind::Runtime && !AttrHdr->IsTemplate && Resolved.valid() && Resolved != Session.typeTable().builtinError() && CustomHelpers.CheckReadonlySharedTypeAdmissible)
                {
                    if (!CustomHelpers.CheckReadonlySharedTypeAdmissible(Resolved, Source, Normal->Type->getSourceRange()))
                    {
                        Ok = false;
                    }
                }
            }
        }

        if (!Ok)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }

        // Create companion record struct declaration (without calling declareSymbol to avoid INK-S0210).
        const ModuleId OwnerMod{AttrDeclDef.ModuleIndex};
        SemDeclHeader CompHdr;
        CompHdr.OwnerDef = AttrHdr->OwnerDef;
        CompHdr.LexicalScope = AttrHdr->LexicalScope;
        CompHdr.InheritedAllowLintMask = AttrHdr->InheritedAllowLintMask;
        CompHdr.Kind = SemDeclKind::Struct;
        CompHdr.Name = AttrHdr->Name;
        CompHdr.Visibility = AttrHdr->Visibility;
        CompHdr.IsTemplate = AttrHdr->IsTemplate;
        CompHdr.IsSynthesized = true;
        CompHdr.Hygiene = AttrHdr->Hygiene;
        CompHdr.BodyHygiene = AttrHdr->BodyHygiene;
        CompHdr.Origin = AttrHdr->Origin;
        CompHdr.AppliedAttrs = AttrHdr->AppliedAttrs;
        CompHdr.DecodedAttrs = AttrHdr->DecodedAttrs;
        CompHdr.AstDecl = &AstDecl;
        const hir::DefId CompanionDef = Session.allocateDefId(OwnerMod, std::move(CompHdr));

        ExpandedContainer CompContainer;
        CompContainer.ContainerDef = CompanionDef;
        CompContainer.Kind = DeclContainerKind::StructBody;
        CompContainer.ContainerScope = Session.nameResolver().createScope(AttrHdr->LexicalScope, OwnerMod, ScopeKind::NominalBody, CompanionDef);

        hir::TypeId MetaRecordType;
        if (!AttrHdr->IsTemplate)
        {
            const hir::TypeFlags InitFlags = Retention == AttrRetentionKind::Comptime ? hir::TypeFlags::IsComptimeOnly : hir::TypeFlags::None;
            MetaRecordType = Session.typeTable().internNominal(CompanionDef, InitFlags);
            Session.nameResolver().scope(CompContainer.ContainerScope).BoundSelfType = MetaRecordType;
        }

        if (AstDecl.Params.has_value())
        {
            std::uint32_t FieldOrd = 0U;
            for (const auto& ParamNode : AstDecl.Params->Params)
            {
                const auto* Normal = ParamNode.normal();
                if (Normal == nullptr || !Normal->Name.isIdentifier())
                {
                    continue;
                }
                const core::Name FName = Normal->Name.identifier();
                SemDeclHeader FHdr;
                FHdr.OwnerDef = CompanionDef;
                FHdr.LexicalScope = CompContainer.ContainerScope;
                FHdr.Kind = SemDeclKind::Field;
                FHdr.Name = FName;
                FHdr.Visibility = frontend::ast::VisibilityKind::Public;
                FHdr.IsSynthesized = true;
                FHdr.Hygiene = AttrHdr->Hygiene;
                FHdr.BodyHygiene = AttrHdr->Hygiene;
                FHdr.Origin.Source = Source;
                FHdr.Origin.Span = ParamNode.Span;
                FHdr.Origin.KeywordOriginModule = OwnerMod;
                FHdr.Origin.ExpansionChain = AttrHdr->Origin.ExpansionChain;
                FHdr.AstDecl = &AstDecl;
                const hir::DefId FieldDef = Session.allocateDefId(OwnerMod, std::move(FHdr));

                ScopeBindingEntry FEntry;
                FEntry.Def = FieldDef;
                FEntry.Hygiene = AttrHdr->Hygiene;
                FEntry.IsValueBinding = true;
                if (!Session.nameResolver().declareSymbol(CompContainer.ContainerScope, FName, FEntry, Source, Normal->Name.Span))
                {
                    Ok = false;
                }

                SemVarDetail FDetail;
                FDetail.Mutability = frontend::ast::MutabilityKind::Const;
                FDetail.HasInitializer = Normal->DefaultValue != nullptr;
                FDetail.DirectFieldOrdinal = FieldOrd++;
                FDetail.TypeSyntax = Normal->Type;
                FDetail.DefaultExprAst = Normal->DefaultValue;
                FDetail.DefinitionScope = AttrHdr->LexicalScope;
                Session.registerVarSyntax(FieldDef, std::move(FDetail));
                CompContainer.OrderedDecls.push_back(FieldDef);
                CompContainer.DeclarationPositions.emplace_back();
                CompContainer.DeclarationPositions.back().ExpandedOrder = FieldOrd - 1U;
            }
        }

        if (!Ok)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }

        CompContainer.ExpansionCompleted = true;
        Session.storeExpandedContainer(CompanionDef, nullptr, std::move(CompContainer));

        AttributeDef Def;
        Def.AttrDefId = AttrDeclDef;
        Def.BuiltinKind = BuiltinAttrKind::None;
        Def.TargetMaskByScope = FinalMasks;
        Def.IsRepeatable = IsRepeatable;
        Def.RawIdentifierArgs = false;
        Def.Retention = Retention;
        Def.CompanionRecordStructDef = CompanionDef;
        Def.MetaRecordType = MetaRecordType;
        static_cast<void>(Session.registerCustomAttribute(Def));
        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
    }

    bool resolveMetaPathNames(SemaSession& Session, const frontend::ast::MetaPath& Path, ScopeId Scope, core::SourceId Source, const AttributeEvalCallback& Evaluate, std::vector<core::Name>& Names, bool Probe)
    {
        Names.reserve(Path.Segments.size());
        for (const auto& Segment : Path.Segments)
        {
            if (Segment.isIdentifier())
            {
                Names.push_back(Segment.identifier());
                continue;
            }
            INK_RETURN_IF(Probe || !Segment.isDynamicIdent(), false);
            const auto* Dyn = Segment.dynamicIdent();
            QuoteSpliceEngine Engine(Session);
            std::optional<hir::ConstValId> Value;
            if (Dyn->Substitution.isBound())
            {
                Value = Session.findBoundSplicePayload(Dyn->Substitution, true);
            }
            else if (Evaluate && Dyn->NameExpr)
            {
                Value = Evaluate(Dyn->NameExpr, Session.typeTable().builtinString(), Scope, Source);
            }
            INK_RETURN_IF(!Value, false);
            auto Resolved = Engine.resolveDynamicIdentValue(Session.constValPool().get(*Value), false, {}, Source, Dyn->getSourceRange());
            if (!Resolved)
            {
                Session.diagEmitter().emitErrorDiagnostic(std::move(Resolved.error()));
                return false;
            }
            Names.push_back(Resolved->Name);
        }
        return !Names.empty();
    }

    std::optional<hir::DefId> resolveMetaDeclPath(SemaSession& Session, const frontend::ast::MetaPath& PathNode, ScopeId LookupScope, core::SourceId Source, const AttributeEvalCallback& Evaluate, SemDeclKind ExpectedKind, const BuiltinImportAliases* ProbeAliases)
    {
        INK_RETURN_IF(PathNode.Segments.empty(), std::nullopt);
        std::vector<core::Name> Path;
        INK_RETURN_IF(!resolveMetaPathNames(Session, PathNode, LookupScope, Source, Evaluate, Path, ProbeAliases != nullptr), std::nullopt);

        if (ProbeAliases != nullptr)
        {
            ProbeAliases->expandAlias(Path);
        }
        auto& Resolver = Session.nameResolver();
        const auto UseOrder = Resolver.scope(LookupScope).CurrentOrder;
        const auto Name = core::NamePool::instance().text(Path.back());
        hir::DefId Candidate;
        if (Path.size() == 1U)
        {
            const auto Lookup = Session.unwrapModuleLoad(Resolver.lookupUnqualified(LookupScope, Path.front(), {}, UseOrder));
            INK_RETURN_IF(!Lookup, std::nullopt);
            if (Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
            {
                if (ProbeAliases == nullptr)
                {
                    Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, LookupScope, Path.front(), {}, Source, PathNode.Span);
                }
                return std::nullopt;
            }
            if (Lookup->Kind == LookupOutcomeKind::Decls && Lookup->Decls.size() == 1U)
            {
                Candidate = Lookup->Decls.front();
            }
        }
        else
        {
            const auto Lookup = Session.unwrapModuleLoad(Resolver.resolveQualifiedPath(LookupScope, Path, {}, UseOrder, Source, PathNode.Span));
            INK_RETURN_IF(!Lookup, std::nullopt);
            if (Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
            {
                if (ProbeAliases == nullptr)
                {
                    const core::Name BlockedName = Lookup->FailedSegmentIndex < Path.size() ? Path[Lookup->FailedSegmentIndex] : Path.back();
                    Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, LookupScope, BlockedName, {}, Source, PathNode.Span, Lookup->TargetModule);
                }
                return std::nullopt;
            }
            if (Lookup->Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol || Lookup->WasPrivate || Lookup->WasInitHook)
            {
                if (ProbeAliases == nullptr)
                {
                    static_cast<void>(diagnoseQualifiedLookupFailure(Session, *Lookup, Path, Source, PathNode.Span));
                }
                return std::nullopt;
            }
            if (Lookup->Kind == LookupOutcomeKind::Decls && Lookup->Decls.size() == 1U && Lookup->ConsumedSegments == Path.size())
            {
                Candidate = Lookup->Decls.front();
            }
        }

        const auto* Header = Candidate.valid() ? Session.findLoadedDeclHeader(Candidate) : nullptr;
        if (Header != nullptr && Header->Kind == ExpectedKind)
        {
            return Candidate;
        }
        if (ProbeAliases == nullptr)
        {
            if (Header != nullptr && Header->Kind == SemDeclKind::TypeAlias)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaPathNotCanonical>(Source, PathNode.Span, Name);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, PathNode.Span, Name);
            }
        }
        return std::nullopt;
    }

    const AttributeDef* AttributeResolver::resolveAttribute(ScopeId LookupScope, const frontend::ast::AttrItem& Item, core::SourceId Source, const BuiltinImportAliases* ProbeAliases) const
    {
        const auto Candidate = resolveMetaDeclPath(Session, Item.Path, LookupScope, Source, Evaluate, SemDeclKind::Attribute, ProbeAliases);
        INK_RETURN_IF(!Candidate, nullptr);
        if (const auto Loaded = Session.unwrapModuleLoad(Session.getAttributeDef(*Candidate)); Loaded && *Loaded != nullptr)
        {
            return *Loaded;
        }
        // If registration already failed (e.g. invalid attribute options or cycle), avoid spurious SemaUndefinedSymbol.
        return nullptr;
    }

    bool AttributeResolver::hasBuiltinAttribute(ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, BuiltinAttrKind Kind, const BuiltinImportAliases& Aliases) const
    {
        const auto* Module = Session.getSourceModule(Session.nameResolver().scope(LookupScope).OwnerModule);
        const auto Source = Module != nullptr ? Module->sourceId() : core::SourceId{};
        for (const auto& Group : RawAttrs)
        {
            for (const auto& Item : Group.Items)
            {
                if (const auto* Def = resolveAttribute(LookupScope, Item, Source, &Aliases); Def != nullptr && Def->BuiltinKind == Kind)
                {
                    return true;
                }
            }
        }
        return false;
    }

    std::span<const AppliedAttribute> AttributeResolver::evalDeclAttributes(InstantiatedDeclKey TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, AttributeScope Scope, bool AllowDeferDependent)
    {
        return evalAttributeList(MountTarget{TargetDecl}, LookupScope, RawAttrs, TargetKindBit, Scope, AllowDeferDependent);
    }

    std::span<const AppliedAttribute> AttributeResolver::evalSyntaxNodeAttributes(const SyntaxMountTarget& Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, AttributeScope Scope, bool AllowDeferDependent)
    {
        return evalAttributeList(MountTarget{Target}, LookupScope, RawAttrs, TargetKindBit, Scope, AllowDeferDependent);
    }

    std::uint64_t AttributeResolver::collectAllowLintMask(std::span<const AppliedAttribute> Attrs) const
    {
        std::uint64_t Mask = 0U;
        const LintRegistry& Registry = Session.context().lintRegistry();
        for (const AppliedAttribute& Attr : Attrs)
        {
            if (Attr.BuiltinKind != BuiltinAttrKind::Allow)
            {
                continue;
            }
            for (const auto& LintIdent : Attr.RawLintIdentifiers)
            {
                const std::string_view NameText = core::NamePool::instance().text(LintIdent.Name);
                if (const std::optional<std::uint64_t> Bits = Registry.resolveLintMask(NameText); Bits.has_value())
                {
                    Mask |= *Bits;
                }
                else if (!Registry.isExtension(NameText))
                {
                    // Unknown lint warning is emitted under the outer lint mask (before pushing this #[allow]).
                    Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnUnknownLint>(Attr.Source, LintIdent.Span, NameText);
                }
            }
        }
        return Mask;
    }

    ExtensionAllowState AttributeResolver::collectExtensionAllows(std::span<const AppliedAttribute> Attrs) const
    {
        ExtensionAllowState State;
        const LintRegistry& Registry = Session.context().lintRegistry();
        for (const AppliedAttribute& Attr : Attrs)
        {
            if (Attr.BuiltinKind != BuiltinAttrKind::Allow)
            {
                continue;
            }
            for (const auto& LintIdent : Attr.RawLintIdentifiers)
            {
                const std::string_view NameText = core::NamePool::instance().text(LintIdent.Name);
                if (NameText == "all")
                {
                    State.AllowAll = true;
                }
                else if (Registry.isExtension(NameText) && std::ranges::find(State.Names, LintIdent.Name) == State.Names.end())
                {
                    State.Names.push_back(LintIdent.Name);
                }
            }
        }
        return State;
    }

    void AttributeResolver::recordAllowScopes(ExtensionLintSite Site, std::span<const AppliedAttribute> Attrs) const
    {
        ExtensionAllowState Merged = Session.lintScopes().currentExtensionAllowState();
        const ExtensionAllowState Local = collectExtensionAllows(Attrs);
        Merged.AllowAll = Merged.AllowAll || Local.AllowAll;
        for (const core::Name Name : Local.Names)
        {
            if (std::ranges::find(Merged.Names, Name) == Merged.Names.end())
            {
                Merged.Names.push_back(Name);
            }
        }
        if (Merged.AllowAll || !Merged.Names.empty())
        {
            Session.recordExtensionLintScope(Site, Merged.Names, Merged.AllowAll);
        }
    }

    bool AttributeResolver::evalBuiltinArgs(const AttributeDef& AttrDef, std::string_view AttrName, const frontend::ast::AttrItem& Item, ScopeId LookupScope, core::SourceId Source, std::vector<hir::ConstValId>& OutEvalArgs) const
    {
        const auto* Descriptor = builtinAttribute(AttrDef.BuiltinKind);
        INK_RETURN_IF(Descriptor == nullptr, true);
        const std::span<const frontend::ast::Argument> RawArgs = Item.Args.has_value() ? *Item.Args : std::span<const frontend::ast::Argument>{};
        const auto InvalidArg = [&](core::SourceRange Span, std::string_view Message)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Span, AttrName, Message);
        };
        const auto BindBuiltinArgs = [&](std::span<const ParamBindSpec> ParamSpecs) -> std::optional<ArgBindResult>
        {
            ArgBindResult Bound = bindArgumentsToParams(ParamSpecs, RawArgs, false);
            INK_RETURN_IF(Bound.ok(), Bound);
            const FormattedArgBindError Formatted = formatArgBindError(Bound, ParamSpecs, RawArgs, Item.Span);
            if (Bound.Error == ArgBindErrorKind::UnsupportedPackExpansion)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Formatted.Span, Formatted.Message);
            }
            else
            {
                InvalidArg(Formatted.Span, Formatted.Message);
            }
            return std::nullopt;
        };

        const auto EvalConstantArg = [&](hir::TypeId Expected, bool Optional, std::string_view Description)
        {
            const ParamBindSpec Spec{core::NamePool::instance().intern(Descriptor->Param), false, Optional};
            const auto Bound = BindBuiltinArgs(std::span<const ParamBindSpec>(&Spec, 1U));
            INK_RETURN_IF(!Bound, false);
            const auto ArgIndex = Bound->ParamToArgIndex[0];
            INK_RETURN_IF(ArgIndex == ArgBindResult::Unbound, true);
            const auto* Arg = RawArgs[ArgIndex].Value;
            if (Expected == Session.typeTable().builtinString() && !Session.wellKnownItems().isBound(WellKnownItemKind::StringType))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Arg->getSourceRange(), builtinStringPath());
                return false;
            }
            const auto ErrorsBefore = Session.diagEmitter().hardErrorCount();
            const auto Value = Evaluate(Arg, Expected, LookupScope, Source);
            if (!Value)
            {
                if (ErrorsBefore == Session.diagEmitter().hardErrorCount())
                {
                    InvalidArg(Item.Span, Description);
                }
                return false;
            }
            OutEvalArgs.push_back(*Value);
            return true;
        };

        switch (Descriptor->Shape)
        {
        case BuiltinArgShape::String:
        case BuiltinArgShape::OptionalString:
            return EvalConstantArg(Session.typeTable().builtinString(), Descriptor->Shape == BuiltinArgShape::OptionalString, "expected a compile-time string argument");
        case BuiltinArgShape::Priority:
            return EvalConstantArg(hir::TypeTable::builtin(hir::BuiltinType::I64), true, "expected an 'i64' priority constant");
        case BuiltinArgShape::Alignment:
            return EvalConstantArg(Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned), false, "expected a 'usize' alignment constant");
        case BuiltinArgShape::None:
            return BindBuiltinArgs({}).has_value();
        case BuiltinArgShape::Tag:
            {
                // #[tag(T)] accepts only a single unnamed positional type argument.
                const ParamBindSpec Spec{core::NAME_None, true, false};
                const auto Bound = BindBuiltinArgs(std::span<const ParamBindSpec>(&Spec, 1U));
                INK_RETURN_IF(!Bound, false);
                const frontend::ast::Expr* ArgExpr = RawArgs[Bound->ParamToArgIndex[0]].Value;
                if (ArgExpr == nullptr)
                {
                    InvalidArg(Item.Span, "expected a primitive integer type name");
                    return false;
                }
                const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
                const auto TagType = EvaluateType(ArgExpr, LookupScope);
                if (!TagType.valid() || TagType == Session.typeTable().builtinError())
                {
                    if (Session.diagEmitter().hardErrorCount() == ErrorsBefore)
                    {
                        InvalidArg(ArgExpr->getSourceRange(), "expected a primitive integer type name");
                    }
                    return false;
                }
                if (!hir::isIntegerType(Session.typeTable().get(TagType)))
                {
                    InvalidArg(ArgExpr->getSourceRange(), "tag type must be a built-in integer type");
                    return false;
                }
                OutEvalArgs.push_back(Session.constValPool().intern(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), TagType)));
                return true;
            }
        case BuiltinArgShape::LintNames:
            return true;
        }
        return true;
    }

    bool AttributeResolver::evalCustomAttrArgs(const AttributeDef& AttrDef, std::string_view AttrName, const frontend::ast::AttrItem& Item, ScopeId LookupScope, core::SourceId Source, bool AllowDeferDependent, AppliedAttribute& InOutApplied) const
    {
        const SemDeclHeader* AttrHdr = Session.findLoadedDeclHeader(AttrDef.AttrDefId);
        INK_RETURN_IF(AttrHdr == nullptr || !AttrDef.CompanionRecordStructDef.valid(), false);

        const std::span<const frontend::ast::Argument> RawArgs = Item.Args.has_value() ? *Item.Args : std::span<const frontend::ast::Argument>{};
        const auto IsDependent = [&](const auto& Arg)
        {
            return AllowDeferDependent && referencesTemplateParameter(Session, Arg.Value, LookupScope);
        };
        const bool HasDependentArg = std::ranges::any_of(RawArgs, IsDependent);

        // A dependent attribute specialization can still have independent
        // fields. Bind those from the companion's syntax until a layout exists.
        const bool DeferRecord = AttrHdr->IsTemplate && (Item.Path.GenericArgs ? std::ranges::any_of(*Item.Path.GenericArgs, IsDependent) : HasDependentArg);
        hir::TypeId RecordType;
        const hir::MonomorphKey* InstKey = nullptr;
        std::vector<ParamBindSpec> Specs;
        std::vector<const SemVarDetail*> FieldDetails;
        std::vector<hir::TypeId> FieldTypes;
        std::unordered_set<core::Name> Unbound;
        if (DeferRecord)
        {
            const auto Loaded = Session.unwrapModuleLoad(Session.getTemplateSkeleton(AttrDef.CompanionRecordStructDef));
            const auto* Fields = Session.findExpandedContainer(AttrDef.CompanionRecordStructDef, nullptr);
            INK_RETURN_IF(!Loaded || !*Loaded || !Fields || !CustomHelpers.ResolveParameterType, false);
            for (const auto& Param : (*Loaded)->Params)
            {
                Unbound.insert(Param.Name);
            }
            for (const auto Def : Fields->OrderedDecls)
            {
                const auto* Hdr = Session.findLoadedDeclHeader(Def);
                const auto* Det = Session.findVarDetail(Def);
                INK_RETURN_IF(!Hdr || !Det, false);
                Specs.push_back({Hdr->Name, false, Det->HasInitializer});
                FieldDetails.push_back(Det);
                FieldTypes.push_back(typeMentionsAnyName(Det->TypeSyntax, Unbound) ? hir::TypeId{} : CustomHelpers.ResolveParameterType(Det->TypeSyntax, Det->DefinitionScope));
            }
        }
        else
        {
            if (AttrHdr->IsTemplate)
            {
                INK_RETURN_IF(!CustomHelpers.ResolveGenericAttrRecord, false);
                const auto Resolved = CustomHelpers.ResolveGenericAttrRecord(AttrDef.AttrDefId, Item, LookupScope, Source, HasDependentArg);
                INK_RETURN_IF(!Resolved, false);
                RecordType = Resolved->first;
                InstKey = Resolved->second;
                InOutApplied.AttrInstanceKey = InstKey;
            }
            else
            {
                if (Item.Path.GenericArgs.has_value())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Path.Span, AttrName, "non-generic attribute does not accept template arguments");
                    return false;
                }
                RecordType = AttrDef.MetaRecordType;
            }
            INK_RETURN_IF(!RecordType.valid() || RecordType == Session.typeTable().builtinError(), false);
            INK_RETURN_IF(CustomHelpers.EnsureNominalAndLayout && !CustomHelpers.EnsureNominalAndLayout(RecordType, Source, Item.Span), false);
            const auto* Info = Session.layoutTable().findNominalInfo(RecordType);
            INK_RETURN_IF(Info == nullptr, false);
            for (const auto& Field : Info->Fields)
            {
                const auto* Det = Session.findVarDetail(Field.FieldDef, InstKey);
                if (Det == nullptr && InstKey != nullptr)
                {
                    Det = Session.findVarDetail(Field.FieldDef, nullptr);
                }
                INK_RETURN_IF(Det == nullptr, false);
                Specs.push_back({Field.Name, false, Det->HasInitializer});
                FieldDetails.push_back(Det);
                FieldTypes.push_back(Field.FieldType);
            }
        }

        const ArgBindResult Bound = bindArgumentsToParams(Specs, RawArgs, false);
        if (!Bound.ok())
        {
            const FormattedArgBindError Formatted = formatArgBindError(Bound, Specs, RawArgs, Item.Span);
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, Formatted.Span, AttrName, Formatted.Message);
            return false;
        }

        // Evaluate explicit arguments in source order first, then defaults in declaration order.
        const auto& EvaluateArgument = CustomHelpers.EvaluateArgument ? CustomHelpers.EvaluateArgument : Evaluate;
        std::vector<std::optional<ComptimeValue>> FieldVals(Specs.size());
        std::vector<hir::ConstValId> EvalArgIds(Specs.size());
        // Keep values by bound field index. Only dependent expressions leave
        // an invalid slot. Consumers see the full record once all slots exist.
        for (std::size_t I = 0; I < EvalArgIds.size() && I < InOutApplied.EvaluatedArgs.size(); ++I)
        {
            if (const auto Id = InOutApplied.EvaluatedArgs[I]; Id.valid())
            {
                EvalArgIds[I] = Id;
                FieldVals[I] = Session.constValPool().get(Id);
            }
        }
        std::vector<std::uint32_t> ArgToField(RawArgs.size(), ArgBindResult::Unbound);
        for (std::size_t F = 0U; F < Specs.size(); ++F)
        {
            if (Bound.ParamToArgIndex[F] != ArgBindResult::Unbound)
            {
                ArgToField[Bound.ParamToArgIndex[F]] = static_cast<std::uint32_t>(F);
            }
        }

        for (std::size_t A = 0U; A < RawArgs.size(); ++A)
        {
            const std::uint32_t F = ArgToField[A];
            INK_RETURN_IF(F >= Specs.size(), false);
            if (FieldVals[F] || !FieldTypes[F].valid() || IsDependent(RawArgs[A]))
            {
                continue;
            }
            const auto Val = EvaluateArgument(RawArgs[A].Value, FieldTypes[F], LookupScope, Source);
            INK_RETURN_IF(!Val, false);
            EvalArgIds[F] = *Val;
            FieldVals[F] = Session.constValPool().get(*Val);
        }

        const ScopeId DefaultBaseScope = [&]()
        {
            if (InstKey != nullptr)
            {
                if (const auto* Cont = Session.findExpandedContainer(AttrDef.CompanionRecordStructDef, InstKey))
                {
                    return Cont->ContainerScope;
                }
            }
            return AttrHdr->LexicalScope;
        }();
        for (std::size_t F = 0U; F < Specs.size(); ++F)
        {
            if (FieldVals[F] || Bound.ParamToArgIndex[F] != ArgBindResult::Unbound || !FieldTypes[F].valid() || exprMentionsAnyName(FieldDetails[F]->DefaultExprAst, Unbound))
            {
                continue;
            }
            const SemVarDetail* Det = FieldDetails[F];
            INK_RETURN_IF(!Det || !Det->DefaultExprAst, false);
            const ScopeId DefScope = InstKey != nullptr ? DefaultBaseScope : Det->DefinitionScope;
            const auto Val = EvaluateArgument(Det->DefaultExprAst, FieldTypes[F], DefScope, AttrHdr->Origin.Source);
            INK_RETURN_IF(!Val, false);
            EvalArgIds[F] = *Val;
            FieldVals[F] = Session.constValPool().get(*Val);
        }

        InOutApplied.EvaluatedArgs = Session.hirArena().copySlice<hir::ConstValId>(EvalArgIds);
        INK_RETURN_IF(DeferRecord || HasDependentArg, true);

        std::vector<ComptimeValue> FinalFields;
        FinalFields.reserve(FieldVals.size());
        for (auto& OptVal : FieldVals)
        {
            INK_RETURN_IF(!OptVal.has_value(), false);
            FinalFields.push_back(std::move(*OptVal));
        }
        const ComptimeValue RecordVal = ComptimeValue::makeAggregate(RecordType, std::move(FinalFields));

        if (AttrDef.Retention == AttrRetentionKind::Runtime)
        {
            INK_RETURN_IF(!CustomHelpers.MaterializeRuntimeTag, false);
            const auto Mat = CustomHelpers.MaterializeRuntimeTag(RecordVal, RecordType, Source, Item.Span);
            INK_RETURN_IF(!Mat, false);
            InOutApplied.MaterializedRuntimeTagVal = *Mat;
        }

        InOutApplied.ReadonlyRecordSlotId = Session.findOrAllocateAttrRecordSlot(InOutApplied.Target, InOutApplied.MountOrdinal, RecordVal);
        InOutApplied.IsEvaluated = true;
        return true;
    }

    std::span<const AppliedAttribute> AttributeResolver::evaluateDeferredAttributes(hir::DefId InstantiatedDecl, const hir::MonomorphKey* InstanceKey, std::span<const AppliedAttribute> TemplateAttrs, ScopeId LookupScope)
    {
        INK_RETURN_IF(TemplateAttrs.empty(), {});
        std::vector<AppliedAttribute> Out(TemplateAttrs.begin(), TemplateAttrs.end());
        for (AppliedAttribute& Entry : Out)
        {
            Entry.Target = MountTarget{InstantiatedDeclKey{InstantiatedDecl, InstanceKey}};
            if (Entry.IsEvaluated || Entry.RawAstItem == nullptr)
            {
                continue;
            }
            const auto Loaded = Session.unwrapModuleLoad(Session.getAttributeDef(Entry.AttrDefId));
            if (!Loaded || *Loaded == nullptr)
            {
                continue;
            }
            const AttributeDef& AttrDef = **Loaded;
            const auto AttrName = attributeName(Session, AttrDef);
            if (AttrDef.BuiltinKind != BuiltinAttrKind::None)
            {
                std::vector<hir::ConstValId> EvalArgs;
                const bool ArgsOk = evalBuiltinArgs(AttrDef, AttrName, *Entry.RawAstItem, LookupScope, Entry.Source, EvalArgs);
                Entry.EvaluatedArgs = Session.hirArena().copySlice<hir::ConstValId>(EvalArgs);
                Entry.IsEvaluated = ArgsOk;
            }
            else
            {
                static_cast<void>(evalCustomAttrArgs(AttrDef, AttrName, *Entry.RawAstItem, LookupScope, Entry.Source, false, Entry));
            }
        }
        return Session.hirArena().copySlice<AppliedAttribute>(Out);
    }

    std::span<const AppliedAttribute> AttributeResolver::evalAttributeList(MountTarget Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, AttributeScope Scope, bool AllowDeferDependent)
    {
        INK_RETURN_IF(RawAttrs.empty(), {});

        const ModuleId OwnerMod = Session.nameResolver().scope(LookupScope).OwnerModule;
        core::SourceId Source;
        if (const SourceModuleProvider* SrcMod = Session.getSourceModule(OwnerMod))
        {
            Source = SrcMod->sourceId();
        }

        std::vector<AppliedAttribute> Results;
        std::unordered_set<hir::DefId, hir::DefIdHash> SeenNonRepeatable;
        std::uint32_t MountOrdinal = 0U;

        for (const frontend::ast::Attribute& AttrGroup : RawAttrs)
        {
            for (const frontend::ast::AttrItem& Item : AttrGroup.Items)
            {
                const std::uint32_t CurOrdinal = MountOrdinal++;
                const auto* AttrDef = resolveAttribute(LookupScope, Item, Source, nullptr);
                if (AttrDef == nullptr)
                {
                    continue;
                }

                const auto AttrDefId = AttrDef->AttrDefId;
                const auto AttrName = attributeName(Session, *AttrDef);
                if (Item.Path.GenericArgs && AttrDef->BuiltinKind != BuiltinAttrKind::None)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Path.Span, AttrName, "built-in attributes do not accept template arguments");
                    continue;
                }
                const auto ScopeIndex = static_cast<std::size_t>(Scope);
                if (ScopeIndex >= AttrDef->TargetMaskByScope.size() || (AttrDef->TargetMaskByScope[ScopeIndex] & TargetKindBit) == 0U)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeTargetOrScopeMismatch>(Source, Item.Span, AttrName, scopeTargetDescription(TargetKindBit));
                    continue;
                }

                if (!AttrDef->IsRepeatable && !SeenNonRepeatable.insert(AttrDefId).second)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeNotRepeatable>(Source, Item.Span, AttrName);
                    continue;
                }

                AppliedAttribute Applied;
                Applied.Target = Target;
                Applied.MountOrdinal = CurOrdinal;
                Applied.AttrDefId = AttrDefId;
                Applied.BuiltinKind = AttrDef->BuiltinKind;
                Applied.Retention = AttrDef->Retention;
                Applied.RawAstItem = &Item;
                Applied.Source = Source;
                Applied.Span = Item.Span;

                if (AttrDef->RawIdentifierArgs)
                {
                    std::vector<LintIdentifier> LintIdents;
                    bool RawOk = true;
                    if (!Item.Args.has_value() || Item.Args->empty())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, AttrName, "requires at least one lint identifier");
                        RawOk = false;
                    }
                    else
                    {
                        for (const frontend::ast::Argument& Arg : *Item.Args)
                        {
                            if (Arg.IsPackExpansion)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Arg.Span, "argument pack expansion");
                                RawOk = false;
                                continue;
                            }
                            if (Arg.Label.has_value() || Arg.Value == nullptr || Arg.Value->getKind() != frontend::ast::ExprKind::Identifier)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Arg.Span, AttrName, "arguments must be bare lint identifiers");
                                RawOk = false;
                                continue;
                            }
                            LintIdents.push_back({frontend::ast::cast<frontend::ast::IdentifierExpr>(Arg.Value)->Name, Arg.Value->getSourceRange()});
                        }
                    }
                    Applied.RawLintIdentifiers = Session.hirArena().copySlice<LintIdentifier>(LintIdents);
                    Applied.IsEvaluated = RawOk;
                    Results.push_back(Applied);
                    continue;
                }

                if (AttrDef->BuiltinKind != BuiltinAttrKind::None)
                {
                    if (AllowDeferDependent && Item.Args.has_value())
                    {
                        bool AnyDep = false;
                        for (const auto& Arg : *Item.Args)
                        {
                            if (referencesTemplateParameter(Session, Arg.Value, LookupScope))
                            {
                                AnyDep = true;
                                break;
                            }
                        }
                        if (AnyDep)
                        {
                            Applied.IsEvaluated = false;
                            Results.push_back(Applied);
                            continue;
                        }
                    }
                    std::vector<hir::ConstValId> EvalArgs;
                    const bool ArgsOk = evalBuiltinArgs(*AttrDef, AttrName, Item, LookupScope, Source, EvalArgs);
                    Applied.EvaluatedArgs = Session.hirArena().copySlice<hir::ConstValId>(EvalArgs);
                    Applied.IsEvaluated = ArgsOk;
                    Results.push_back(Applied);
                }
                else
                {
                    static_cast<void>(evalCustomAttrArgs(*AttrDef, AttrName, Item, LookupScope, Source, AllowDeferDependent, Applied));
                    Results.push_back(Applied);
                }
            }
        }

        return Session.hirArena().copySlice<AppliedAttribute>(Results);
    }

    BuiltinAttrDecoder::BuiltinAttrDecoder(SemaSession& Session)
        : Session(Session)
    {
    }

    const DeclAttrSummary* BuiltinAttrDecoder::decodePreSignatureForDecl(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, std::span<const AppliedAttribute> Attrs, const std::function<std::span<const AppliedAttribute>()>& Evaluate)
    {
        const QueryKey Key = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, TargetDecl, InstanceKey);
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        // Ordinary summaries are published into the declaration header itself.
        INK_RETURN_IF(InstanceKey == nullptr && Header == nullptr, nullptr);
        const core::SourceId DeclSource = Header != nullptr ? Header->Origin.Source : core::SourceId{};
        const core::SourceRange DeclSpan = Header != nullptr ? Header->Origin.Span : core::SourceRange{};

        QueryGuard Guard(Session.queryEngine(), Key, DeclSource, DeclSpan);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            INK_RETURN_IF(InstanceKey == nullptr, Session.findDecodedHeaderAttrs(TargetDecl));
            const auto* Inst = Session.findInstantiatedAttrs(TargetDecl, InstanceKey);
            return Inst != nullptr ? Inst->DecodedAttrs : nullptr;
        }
        INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, nullptr);

        // Keep reads of named constants and type aliases on this query even
        // when rebuilding an otherwise unchanged declaration after invalidation.
        const auto ErrorsBefore = Session.diagEmitter().hardErrorCount();
        if (Evaluate && (Header == nullptr || !Header->AttributeEvaluationFailed))
        {
            Attrs = Evaluate();
        }
        bool Ok = (Header == nullptr || !Header->AttributeEvaluationFailed) && ErrorsBefore == Session.diagEmitter().hardErrorCount();
        DeclAttrSummary Summary;

        for (const AppliedAttribute& Attr : Attrs)
        {
            if (Attr.BuiltinKind == BuiltinAttrKind::None)
            {
                continue;
            }
            if (!Attr.IsEvaluated)
            {
                Ok = false;
                continue;
            }

            switch (Attr.BuiltinKind)
            {
            case BuiltinAttrKind::Abi:
                Ok &= decodeAbiAttribute(Session, Attr, Summary.ExplicitAbi, Summary.HasExplicitAbi);
                break;
            case BuiltinAttrKind::Repr:
                {
                    const std::string& Kind = Session.constValPool().get(Attr.EvaluatedArgs[0]).stringValue();
                    if (Kind != "C")
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, "repr", "only #[repr(\"C\")] is supported");
                        Ok = false;
                    }
                    else
                    {
                        Summary.IsReprC = true;
                    }
                    break;
                }
            case BuiltinAttrKind::Align:
                {
                    const std::optional<std::uint64_t> Val = Session.constValPool().get(Attr.EvaluatedArgs[0]).intValue().tryGetUInt64();
                    if (!Val || !std::has_single_bit(*Val))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, "align", "alignment must be a power of two");
                        Ok = false;
                    }
                    else if (*Val > Session.target().maxAlignment())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, "align", "alignment exceeds the target's supported maximum of " + std::to_string(Session.target().maxAlignment()));
                        Ok = false;
                    }
                    else
                    {
                        Summary.ExplicitAlign = *Val;
                    }
                    break;
                }
            case BuiltinAttrKind::LinkImport:
                Summary.IsLinkImport = true;
                if (!Attr.EvaluatedArgs.empty())
                {
                    Summary.ExplicitLinkSymbol = Session.constValPool().get(Attr.EvaluatedArgs[0]).stringValue();
                }
                break;
            case BuiltinAttrKind::LinkExport:
                Summary.IsLinkExport = true;
                if (!Attr.EvaluatedArgs.empty())
                {
                    Summary.ExplicitLinkSymbol = Session.constValPool().get(Attr.EvaluatedArgs[0]).stringValue();
                }
                break;
            case BuiltinAttrKind::Inline:
                Ok &= decodeInlineAttribute(Session, Attr, Summary.InlineHint);
                break;
            case BuiltinAttrKind::Deprecated:
                Summary.IsDeprecated = true;
                if (!Attr.EvaluatedArgs.empty())
                {
                    Summary.DeprecatedMessage = Session.constValPool().get(Attr.EvaluatedArgs[0]).stringValue();
                }
                break;
            case BuiltinAttrKind::Init:
                Summary.IsInitHook = true;
                if (!Attr.EvaluatedArgs.empty())
                {
                    if (const auto Prio = Session.constValPool().get(Attr.EvaluatedArgs[0]).intValue().tryGetInt64())
                    {
                        Summary.InitPriority = *Prio;
                    }
                }
                break;
            case BuiltinAttrKind::Tag:
                if (!Attr.EvaluatedArgs.empty())
                {
                    Summary.ExplicitEnumTagType = Session.constValPool().get(Attr.EvaluatedArgs[0]).metaTypeValue();
                }
                break;
            default:
                if (const auto* Descriptor = builtinAttribute(Attr.BuiltinKind); Descriptor != nullptr && Descriptor->SummaryFlag != nullptr)
                {
                    Summary.*Descriptor->SummaryFlag = true;
                }
                break;
            }
        }

        // Conflict checks.
        if (Summary.IsLinkImport && Summary.IsLinkExport)
        {
            const std::string SymName = Summary.ExplicitLinkSymbol.value_or(Header != nullptr && Header->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header->Name)) : std::string("<symbol>"));
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLinkImportExportConflict>(DeclSource, DeclSpan, SymName);
            Ok = false;
        }
        if (Summary.InlineHint == hir::InlineHintKind::Always && Summary.IsCold)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(DeclSource, DeclSpan, "inline", "#[inline(\"always\")] conflicts with #[cold]");
            Ok = false;
        }
        if (Summary.IsPacked && Summary.ExplicitAlign != 0U)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(DeclSource, DeclSpan, "align", "#[align] conflicts with #[packed]");
            Ok = false;
        }
        if (Summary.IsInitHook && (Summary.IsNoReturn || Summary.HasExplicitAbi || Summary.IsLinkImport || Summary.IsLinkExport))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(DeclSource, DeclSpan, "init", "#[init] hook cannot combine with #[noreturn], #[abi], #[linkImport], or #[linkExport]");
            Ok = false;
        }
        if (Summary.ExplicitLinkSymbol.has_value())
        {
            if (Summary.ExplicitLinkSymbol->empty() || Summary.ExplicitLinkSymbol->find('\0') != std::string::npos)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidExternalSymbolName>(DeclSource, DeclSpan, *Summary.ExplicitLinkSymbol);
                Ok = false;
            }
        }

        if (!Ok)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return nullptr;
        }

        const DeclAttrSummary* Stored = Session.storeDeclAttrSummary(std::move(Summary));
        if (InstanceKey == nullptr)
        {
            Session.storeDecodedHeaderAttrs(TargetDecl, Stored);
        }
        else
        {
            Session.storeInstantiatedAttrs(TargetDecl, InstanceKey, Attrs, Stored);
        }

        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed ? Stored : nullptr;
    }

    bool BuiltinAttrDecoder::decodeForFuncType(std::span<const AppliedAttribute> Attrs, bool IsFuncPtrSpelling, hir::AbiKind& OutAbi, bool& OutHasExplicitAbi, core::SourceId Source, core::SourceRange Span)
    {
        OutAbi = hir::AbiKind::Ink;
        OutHasExplicitAbi = false;
        bool Ok = true;
        for (const AppliedAttribute& Attr : Attrs)
        {
            if (Attr.BuiltinKind == BuiltinAttrKind::Abi)
            {
                if (!Attr.IsEvaluated || Attr.EvaluatedArgs.empty())
                {
                    Ok = false;
                    continue;
                }
                if (IsFuncPtrSpelling)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Span, "abi", "'func_ptr' only uses Ink ABI and cannot specify #[abi(...)]");
                    Ok = false;
                    continue;
                }
                Ok &= decodeAbiAttribute(Session, Attr, OutAbi, OutHasExplicitAbi);
            }
            else if (Attr.BuiltinKind != BuiltinAttrKind::Allow)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeTargetOrScopeMismatch>(Attr.Source, Attr.Span, "<attr>", "function type");
                Ok = false;
            }
        }
        return Ok;
    }

    bool BuiltinAttrDecoder::decodeForLambda(std::span<const AppliedAttribute> Attrs, DeclAttrSummary& OutSummary, core::SourceId Source, core::SourceRange Span)
    {
        OutSummary = DeclAttrSummary{};
        bool Ok = true;
        for (const AppliedAttribute& Attr : Attrs)
        {
            if (Attr.BuiltinKind == BuiltinAttrKind::None || Attr.BuiltinKind == BuiltinAttrKind::Allow)
            {
                continue;
            }
            if (!Attr.IsEvaluated)
            {
                Ok = false;
                continue;
            }
            switch (Attr.BuiltinKind)
            {
            case BuiltinAttrKind::NoReturn:
                OutSummary.IsNoReturn = true;
                break;
            case BuiltinAttrKind::Cold:
                OutSummary.IsCold = true;
                break;
            case BuiltinAttrKind::Inline:
                Ok &= decodeInlineAttribute(Session, Attr, OutSummary.InlineHint);
                break;
            case BuiltinAttrKind::Abi:
                if (Attr.EvaluatedArgs.empty())
                {
                    Ok = false;
                }
                else
                {
                    Ok &= decodeAbiAttribute(Session, Attr, OutSummary.ExplicitAbi, OutSummary.HasExplicitAbi);
                }
                break;
            default:
                break;
            }
        }
        if (OutSummary.InlineHint == hir::InlineHintKind::Always && OutSummary.IsCold)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Span, builtinAttribute(BuiltinAttrKind::Inline)->Name, "#[inline(\"always\")] conflicts with #[cold]");
            Ok = false;
        }
        return Ok;
    }

    bool BuiltinAttrDecoder::validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary, const PostSignatureFfiChecker& Ffi) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        INK_RETURN_IF(Header == nullptr, true);

        bool Ok = true;
        const std::string_view DeclName = Header->Name != core::NAME_None ? core::NamePool::instance().text(Header->Name) : "<decl>";
        const auto InvalidAttr = [&](BuiltinAttrKind Kind, std::string_view Message)
        {
            const auto* Attr = builtinAttribute(Kind);
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, Attr ? Attr->Name : std::string_view{}, Message);
            Ok = false;
        };
        const auto InvalidLinkTarget = [&](std::string_view Message)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, DeclName, Message);
            Ok = false;
        };

        if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Union)
        {
            if (Header->IsOpaqueFfi)
            {
                const auto* Ast = frontend::ast::dynCast<frontend::ast::CompositeTypeDecl>(Header->AstDecl);
                const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                if ((!Summary.IsLinkImport && !Summary.IsReprC) || Header->IsTemplate || (Owner && Owner->Kind != SemDeclKind::Module) || (Ast && !Ast->Bases.empty()))
                {
                    InvalidLinkTarget("opaque types require a non-generic top-level declaration without bases and #[linkImport] or #[repr(\"C\")]");
                }
                if (Summary.ExplicitLinkSymbol)
                {
                    InvalidLinkTarget("opaque type imports have no link symbol");
                }
                if (Summary.IsPacked || Summary.ExplicitAlign != 0U || Summary.IsReflect || Summary.IsNonCopyable || Summary.IsNonMovable)
                {
                    InvalidAttr(Summary.IsPacked ? BuiltinAttrKind::Packed : Summary.ExplicitAlign != 0U ? BuiltinAttrKind::Align
                                                                         : Summary.IsReflect             ? BuiltinAttrKind::Reflect
                                                                         : Summary.IsNonCopyable         ? BuiltinAttrKind::NonCopyable
                                                                                                         : BuiltinAttrKind::NonMovable,
                                "requires a type with a body");
                }
            }
            else if (Summary.IsLinkImport)
            {
                InvalidLinkTarget("a type marked #[linkImport] must be opaque");
            }
        }
        if (Summary.IsReflect && !Header->IsTemplate && (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface))
        {
            if (const auto NomTy = Session.typeTable().findNominal(TargetDecl, InstanceKey); NomTy.has_value() && hir::hasTypeFlag(Session.typeTable().get(*NomTy).Flags, hir::TypeFlags::IsComptimeOnly))
            {
                InvalidAttr(BuiltinAttrKind::Reflect, "cannot annotate a compile-time-only type with #[reflect]");
            }
        }
        else if (Header->Kind == SemDeclKind::Field || Header->Kind == SemDeclKind::StaticField)
        {
            const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
            const auto* Var = Session.findVarDetail(TargetDecl, InstanceKey);
            if (Summary.ExplicitAlign != 0U && (Header->IsComptime || (Header->Kind == SemDeclKind::Field && Owner && Owner->DecodedAttrs && Owner->DecodedAttrs->IsPacked)))
            {
                InvalidAttr(BuiltinAttrKind::Align, "cannot align a compile-time field or an instance field of a packed type");
            }
            if (Summary.IsMutableField && (!Owner || (Owner->Kind != SemDeclKind::Struct && Owner->Kind != SemDeclKind::Class) || Header->Kind != SemDeclKind::Field || Header->IsComptime || !Var || Var->Mutability != frontend::ast::MutabilityKind::Var || (Var->Type.valid() && Session.typeTable().get(Var->Type).Kind == hir::SemTypeKind::Reference)))
            {
                InvalidAttr(BuiltinAttrKind::Mutable, "requires a non-reference runtime 'var' instance field of a struct or class");
            }
        }
        else if (Header->Kind == SemDeclKind::Function || Header->Kind == SemDeclKind::Method || Header->Kind == SemDeclKind::Constructor || Header->Kind == SemDeclKind::InitHookMethod || Header->Kind == SemDeclKind::DeinitMethod)
        {
            const SemFunctionDetail* Fn = Session.findFunctionDetail(TargetDecl, InstanceKey);
            INK_RETURN_IF(Fn == nullptr, true);

            const auto& Sig = Fn->Signature.CanonicalSig;
            if (Sig.IsCVariadic && !Summary.HasExplicitAbi)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Header->Origin.Source, Header->Origin.Span, "Ink");
                Ok = false;
            }
            else if (Sig.IsCVariadic && (!Summary.IsLinkImport || Fn->HasBody))
            {
                InvalidLinkTarget("C variadic functions require a bodyless #[linkImport] declaration");
            }
            else if (Summary.IsLinkImport)
            {
                if (Fn->HasBody || Header->IsTemplate || Header->IsComptime)
                {
                    InvalidLinkTarget("#[linkImport] function must be bodyless, non-generic, and non-comptime");
                }
            }
            else if (Summary.IsLinkExport)
            {
                if (!Fn->HasBody || Header->IsTemplate || Header->IsComptime)
                {
                    InvalidLinkTarget("#[linkExport] function must have a body, be non-generic and non-comptime");
                }
            }
            else if (!Fn->HasBody && Header->Kind == SemDeclKind::Function)
            {
                InvalidLinkTarget("bodyless top-level function declaration requires #[linkImport]");
            }
            if ((Summary.InlineHint != hir::InlineHintKind::None || Summary.IsCold) && (!Fn->HasBody || Header->IsComptime))
            {
                InvalidAttr(Summary.IsCold ? BuiltinAttrKind::Cold : BuiltinAttrKind::Inline, "requires a non-comptime function with a body");
            }
            if (Summary.HasExplicitAbi)
            {
                if (Header->IsComptime)
                {
                    InvalidAttr(BuiltinAttrKind::Abi, "#[abi] cannot be used on comptime functions");
                }
                else if (Header->Kind != SemDeclKind::Function && !Header->IsStatic)
                {
                    InvalidAttr(BuiltinAttrKind::Abi, "only static methods can specify a calling convention");
                }
                else if (Ffi.CheckExternalFunc && !Ffi.CheckExternalFunc(TargetDecl, Sig, Header->Origin.Source, Header->Origin.Span))
                {
                    Ok = false;
                }
            }
            if (Summary.IsNoReturn && (Header->Kind == SemDeclKind::Constructor || Header->Kind == SemDeclKind::InitHookMethod || Header->Kind == SemDeclKind::DeinitMethod || DeclName == protocolName(ProtocolMethod::Copy) || DeclName == protocolName(ProtocolMethod::Assign) || DeclName == protocolName(ProtocolMethod::MoveAssign) || DeclName == protocolName(ProtocolMethod::CastFrom)))
            {
                InvalidAttr(BuiltinAttrKind::NoReturn, "not permitted on lifecycle or conversion methods");
            }
            else if (Summary.IsNoReturn && Sig.ReturnType != Session.typeTable().builtinVoid())
            {
                InvalidAttr(BuiltinAttrKind::NoReturn, "#[noreturn] function must return 'void'");
            }
            if (Summary.IsVirtual)
            {
                const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                if (!Owner || Owner->Kind != SemDeclKind::Class || Header->IsStatic || Header->Kind != SemDeclKind::Method || Header->Visibility != frontend::ast::VisibilityKind::Public || Header->IsTemplate || Header->IsComptime)
                {
                    InvalidAttr(BuiltinAttrKind::Virtual, "requires a public non-generic runtime instance method of a class");
                }
            }
            if (Summary.IsFinal)
            {
                const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                if (!Owner || Owner->Kind != SemDeclKind::Class || Header->IsStatic || Header->Kind != SemDeclKind::Method)
                {
                    InvalidAttr(BuiltinAttrKind::Final, "requires a class virtual instance method");
                }
            }
            if (Summary.IsOverride)
            {
                const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                const bool ValidOwner = Owner != nullptr && ((Owner->Kind == SemDeclKind::Class || Owner->Kind == SemDeclKind::Struct || Owner->Kind == SemDeclKind::Enum || Owner->Kind == SemDeclKind::Union) || (Owner->Kind == SemDeclKind::Interface && Fn->HasBody));
                if (!ValidOwner || Header->IsStatic || (Header->Kind != SemDeclKind::Method && Header->Kind != SemDeclKind::ExplicitInterfaceImplMethod))
                {
                    InvalidAttr(BuiltinAttrKind::Override, "requires a non-static instance method on a type or a default interface method");
                }
            }
            const auto HasValidHookSignature = [&]()
            {
                return Fn->HasBody && !Header->IsTemplate && !Header->IsComptime && Fn->Signature.Params.empty() && Sig.ReturnType == Session.typeTable().builtinVoid() && !Sig.IsCVariadic;
            };
            if (Summary.IsInitHook && !HasValidHookSignature())
            {
                InvalidAttr(BuiltinAttrKind::Init, "#[init] hook must be a non-generic, non-comptime body function with signature 'func() -> void'");
            }
            if (Summary.IsUnitTest && !HasValidHookSignature())
            {
                InvalidAttr(BuiltinAttrKind::Test, "#[test] function must be a non-generic, non-comptime body function with signature 'func() -> void'");
            }
        }
        else if (Header->Kind == SemDeclKind::Attribute)
        {
            if (Summary.IsReflect)
            {
                const auto* AttrDef = Session.findAttributeDef(TargetDecl);
                if (AttrDef == nullptr || AttrDef->Retention != AttrRetentionKind::Runtime)
                {
                    InvalidAttr(BuiltinAttrKind::Reflect, "#[reflect] on an attribute declaration requires 'retention = AttrRetention.Runtime'");
                }
            }
        }
        else if (Header->Kind == SemDeclKind::GlobalVar)
        {
            const SemVarDetail* Var = Session.findVarDetail(TargetDecl, InstanceKey);
            INK_RETURN_IF(Var == nullptr, true);
            if (Summary.ExplicitAlign != 0U && (Summary.IsLinkImport || Header->IsComptime))
            {
                InvalidAttr(BuiltinAttrKind::Align, "requires a non-imported runtime variable");
            }
            if (Summary.HasExplicitAbi)
            {
                if (!Summary.IsLinkImport && !Summary.IsLinkExport)
                {
                    InvalidAttr(BuiltinAttrKind::Abi, "#[abi] on global variable requires #[linkImport] or #[linkExport]");
                }
                else if (Summary.ExplicitAbi != hir::AbiKind::C)
                {
                    InvalidAttr(BuiltinAttrKind::Abi, "global variable #[abi] only accepts \"C\"");
                }
                else if (Var->Type.valid() && Ffi.CheckFfiType && !Ffi.CheckFfiType(Var->Type, hir::AbiKind::C, false, Header->Origin.Source, Header->Origin.Span))
                {
                    Ok = false;
                }
            }
            if (Summary.IsLinkImport && (Var->HasInitializer || Header->IsComptime))
            {
                InvalidLinkTarget("#[linkImport] requires a runtime global variable without an initializer");
            }
            if (Summary.IsLinkExport && Header->IsComptime)
            {
                InvalidLinkTarget("#[linkExport] cannot be used on 'comptime const'");
            }
            if (Summary.IsGlobalAllocator && (Var->Mutability != frontend::ast::MutabilityKind::Const || Summary.IsLinkImport || Header->IsComptime))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidGlobalAllocator>(Header->Origin.Source, Header->Origin.Span, DeclName, "#[globalAllocator] must be a non-imported runtime 'const' top-level variable");
                Ok = false;
            }
        }

        return Ok;
    }
} // namespace ink::sema
