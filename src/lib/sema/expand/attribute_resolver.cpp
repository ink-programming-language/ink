#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"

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
    } // namespace

    AttributeResolver::AttributeResolver(SemaSession& Session, AttributeEvalCallback Evaluate, AttributeTypeEvalCallback EvaluateType)
        : Session(Session),
          Evaluate(std::move(Evaluate)),
          EvaluateType(std::move(EvaluateType))
    {
        INK_PANIC_IF(!this->Evaluate || !this->EvaluateType, "AttributeResolver requires both constant and type evaluators");
    }

    const AttributeDef* AttributeResolver::resolveAttribute(ScopeId LookupScope, const frontend::ast::AttrItem& Item, core::SourceId Source, const BuiltinImportAliases* ProbeAliases) const
    {
        INK_RETURN_IF(Item.Path.Segments.empty(), nullptr);
        std::vector<core::Name> Path;
        Path.reserve(Item.Path.Segments.size());
        for (const auto& Segment : Item.Path.Segments)
        {
            if (!Segment.isIdentifier())
            {
                if (ProbeAliases == nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Item.Path.Span, "<attribute>");
                }
                return nullptr;
            }
            Path.push_back(Segment.identifier());
        }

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
            INK_RETURN_IF(!Lookup, nullptr);
            if (Lookup->Kind == LookupOutcomeKind::Decls && Lookup->Decls.size() == 1U)
            {
                Candidate = Lookup->Decls.front();
            }
        }
        else
        {
            const auto Lookup = Session.unwrapModuleLoad(Resolver.resolveQualifiedPath(LookupScope, Path, {}, UseOrder, Source, Item.Path.Span));
            INK_RETURN_IF(!Lookup, nullptr);
            if (Lookup->Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol || Lookup->WasPrivate || Lookup->WasInitHook)
            {
                if (ProbeAliases == nullptr)
                {
                    static_cast<void>(diagnoseQualifiedLookupFailure(Session, *Lookup, Path, Source, Item.Path.Span));
                }
                return nullptr;
            }
            if (Lookup->Kind == LookupOutcomeKind::Decls && Lookup->Decls.size() == 1U)
            {
                Candidate = Lookup->Decls.front();
            }
        }

        const auto* Header = Candidate.valid() ? Session.findLoadedDeclHeader(Candidate) : nullptr;
        if (Header != nullptr && Header->Kind == SemDeclKind::Attribute)
        {
            if (const auto* Attr = Session.findAttributeDef(Candidate))
            {
                return Attr;
            }
        }
        if (ProbeAliases == nullptr)
        {
            if (Header != nullptr && Header->Kind == SemDeclKind::TypeAlias)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaPathNotCanonical>(Source, Item.Path.Span, Name);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Item.Path.Span, Name);
            }
        }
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

    std::span<const AppliedAttribute> AttributeResolver::evalAttributeList(MountTarget Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, AttributeScope Scope, bool AllowDeferDependent)
    {
        static_cast<void>(AllowDeferDependent);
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
                const std::string_view AttrName = core::NamePool::instance().text(Item.Path.Segments.back().identifier());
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

                std::vector<hir::ConstValId> EvalArgs;
                const bool ArgsOk = evalBuiltinArgs(*AttrDef, AttrName, Item, LookupScope, Source, EvalArgs);
                Applied.EvaluatedArgs = Session.hirArena().copySlice<hir::ConstValId>(EvalArgs);
                Applied.IsEvaluated = ArgsOk;
                Results.push_back(Applied);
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
                if (Attr.EvaluatedArgs.empty())
                {
                    Summary.InlineHint = hir::InlineHintKind::Hint;
                }
                else
                {
                    const std::string& Mode = Session.constValPool().get(Attr.EvaluatedArgs[0]).stringValue();
                    if (Mode == "hint")
                    {
                        Summary.InlineHint = hir::InlineHintKind::Hint;
                    }
                    else if (Mode == "always")
                    {
                        Summary.InlineHint = hir::InlineHintKind::Always;
                    }
                    else if (Mode == "never")
                    {
                        Summary.InlineHint = hir::InlineHintKind::Never;
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, "inline", "expected 'hint', 'always', or 'never'");
                        Ok = false;
                    }
                }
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

    bool BuiltinAttrDecoder::validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary, const PostSignatureFfiChecker& Ffi) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        INK_RETURN_IF(Header == nullptr, true);

        bool Ok = true;
        const std::string_view DeclName = Header->Name != core::NAME_None ? core::NamePool::instance().text(Header->Name) : "<decl>";
        const auto InvalidAttr = [&](std::string_view Name, std::string_view Message)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, Name, Message);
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
                    InvalidAttr(Summary.IsPacked ? "packed" : Summary.ExplicitAlign != 0U ? "align"
                                                          : Summary.IsReflect             ? "reflect"
                                                          : Summary.IsNonCopyable         ? "noncopyable"
                                                                                          : "nonmovable",
                                "requires a type with a body");
                }
            }
            else if (Summary.IsLinkImport)
            {
                InvalidLinkTarget("a type marked #[linkImport] must be opaque");
            }
        }
        else if (Header->Kind == SemDeclKind::Field || Header->Kind == SemDeclKind::StaticField)
        {
            const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
            const auto* Var = Session.findVarDetail(TargetDecl, InstanceKey);
            if (Summary.ExplicitAlign != 0U && (Header->IsComptime || (Header->Kind == SemDeclKind::Field && Owner && Owner->DecodedAttrs && Owner->DecodedAttrs->IsPacked)))
            {
                InvalidAttr("align", "cannot align a compile-time field or an instance field of a packed type");
            }
            if (Summary.IsMutableField && (!Owner || (Owner->Kind != SemDeclKind::Struct && Owner->Kind != SemDeclKind::Class) || Header->Kind != SemDeclKind::Field || Header->IsComptime || !Var || Var->Mutability != frontend::ast::MutabilityKind::Var || (Var->Type.valid() && Session.typeTable().get(Var->Type).Kind == hir::SemTypeKind::Reference)))
            {
                InvalidAttr("mutable", "requires a non-reference runtime 'var' instance field of a struct or class");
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
                InvalidAttr(Summary.IsCold ? "cold" : "inline", "requires a non-comptime function with a body");
            }
            if (Summary.HasExplicitAbi)
            {
                if (Header->IsComptime)
                {
                    InvalidAttr("abi", "#[abi] cannot be used on comptime functions");
                }
                else if (Header->Kind != SemDeclKind::Function && !Header->IsStatic)
                {
                    InvalidAttr("abi", "only static methods can specify a calling convention");
                }
                else if (Ffi.CheckExternalFunc && !Ffi.CheckExternalFunc(TargetDecl, Sig, Header->Origin.Source, Header->Origin.Span))
                {
                    Ok = false;
                }
            }
            if (Summary.IsNoReturn && (Header->Kind == SemDeclKind::Constructor || Header->Kind == SemDeclKind::InitHookMethod || Header->Kind == SemDeclKind::DeinitMethod || DeclName == protocolName(ProtocolMethod::Copy) || DeclName == protocolName(ProtocolMethod::Assign) || DeclName == protocolName(ProtocolMethod::MoveAssign) || DeclName == protocolName(ProtocolMethod::CastFrom)))
            {
                InvalidAttr("noreturn", "not permitted on lifecycle or conversion methods");
            }
            else if (Summary.IsNoReturn && Sig.ReturnType != Session.typeTable().builtinVoid())
            {
                InvalidAttr("noreturn", "#[noreturn] function must return 'void'");
            }
            if (Summary.IsVirtual)
            {
                const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                if (!Owner || Owner->Kind != SemDeclKind::Class || Header->IsStatic || Header->Kind != SemDeclKind::Method || Header->Visibility != frontend::ast::VisibilityKind::Public || Header->IsTemplate || Header->IsComptime)
                {
                    InvalidAttr("virtual", "requires a public non-generic runtime instance method of a class");
                }
            }
            if (Summary.IsFinal)
            {
                const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                if (!Owner || Owner->Kind != SemDeclKind::Class || Header->IsStatic || Header->Kind != SemDeclKind::Method)
                {
                    InvalidAttr("final", "requires a class virtual instance method");
                }
            }
            if (Summary.IsOverride)
            {
                const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                const bool ValidOwner = Owner != nullptr && ((Owner->Kind == SemDeclKind::Class || Owner->Kind == SemDeclKind::Struct || Owner->Kind == SemDeclKind::Enum || Owner->Kind == SemDeclKind::Union) || (Owner->Kind == SemDeclKind::Interface && Fn->HasBody));
                if (!ValidOwner || Header->IsStatic || (Header->Kind != SemDeclKind::Method && Header->Kind != SemDeclKind::ExplicitInterfaceImplMethod))
                {
                    InvalidAttr("override", "requires a non-static instance method on a type or a default interface method");
                }
            }
            const auto HasValidHookSignature = [&]()
            {
                return Fn->HasBody && !Header->IsTemplate && !Header->IsComptime && Fn->Signature.Params.empty() && Sig.ReturnType == Session.typeTable().builtinVoid() && !Sig.IsCVariadic;
            };
            if (Summary.IsInitHook && !HasValidHookSignature())
            {
                InvalidAttr("init", "#[init] hook must be a non-generic, non-comptime body function with signature 'func() -> void'");
            }
            if (Summary.IsUnitTest && !HasValidHookSignature())
            {
                InvalidAttr("test", "#[test] function must be a non-generic, non-comptime body function with signature 'func() -> void'");
            }
        }
        else if (Header->Kind == SemDeclKind::GlobalVar)
        {
            const SemVarDetail* Var = Session.findVarDetail(TargetDecl, InstanceKey);
            INK_RETURN_IF(Var == nullptr, true);
            if (Summary.ExplicitAlign != 0U && (Summary.IsLinkImport || Header->IsComptime))
            {
                InvalidAttr("align", "requires a non-imported runtime variable");
            }
            if (Summary.HasExplicitAbi)
            {
                if (!Summary.IsLinkImport && !Summary.IsLinkExport)
                {
                    InvalidAttr("abi", "#[abi] on global variable requires #[linkImport] or #[linkExport]");
                }
                else if (Summary.ExplicitAbi != hir::AbiKind::C)
                {
                    InvalidAttr("abi", "global variable #[abi] only accepts \"C\"");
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
