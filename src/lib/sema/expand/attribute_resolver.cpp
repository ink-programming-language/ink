#include "ink/sema/expand/attribute_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/core_define.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/arg_binder.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/qualified_path_util.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"

#include <unordered_set>

namespace ink::sema
{
    namespace
    {
        std::string_view scopeTargetDescription(std::uint64_t TargetKindBit) noexcept
        {
            if ((TargetKindBit & MetaTargetBit::TopLevelFunc) != 0U)
            {
                return "top-level function";
            }
            if ((TargetKindBit & MetaTargetBit::TopLevelVar) != 0U)
            {
                return "top-level variable";
            }
            if ((TargetKindBit & MetaTargetBit::FuncType) != 0U)
            {
                return "function type";
            }
            if ((TargetKindBit & MetaTargetBit::Lambda) != 0U)
            {
                return "lambda expression";
            }
            if ((TargetKindBit & MetaTargetBit::Struct) != 0U)
            {
                return "struct declaration";
            }
            if ((TargetKindBit & MetaTargetBit::Class) != 0U)
            {
                return "class declaration";
            }
            if ((TargetKindBit & MetaTargetBit::Union) != 0U)
            {
                return "union declaration";
            }
            if ((TargetKindBit & MetaTargetBit::Enum) != 0U)
            {
                return "enum declaration";
            }
            if ((TargetKindBit & MetaTargetBit::LocalFunc) != 0U)
            {
                return "local function";
            }
            if ((TargetKindBit & MetaTargetBit::LocalVar) != 0U)
            {
                return "local variable";
            }
            if ((TargetKindBit & MetaTargetBit::Import) != 0U)
            {
                return "import declaration";
            }
            return "this declaration";
        }
    } // namespace

    AttributeResolver::AttributeResolver(SemaSession& Session, AttributeEvalCallback Evaluate, AttributeTypeEvalCallback EvaluateType)
        : Session(Session),
          Evaluate(std::move(Evaluate)),
          EvaluateType(std::move(EvaluateType))
    {
        INK_CHECK(static_cast<bool>(this->Evaluate));
    }

    const AttributeDef* AttributeResolver::resolveAttribute(ScopeId LookupScope, const frontend::ast::AttrItem& Item, core::SourceId Source, const BuiltinImportAliases* ProbeAliases) const
    {
        if (Item.Path.Segments.empty())
        {
            return nullptr;
        }
        std::vector<core::Name> Path;
        Path.reserve(Item.Path.Segments.size());
        for (const auto& Segment : Item.Path.Segments)
        {
            if (!Segment.isIdentifier())
            {
                if (ProbeAliases == nullptr)
                {
                    Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Item.Path.Span, {}, "<attribute>");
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
            if (!Lookup)
            {
                return nullptr;
            }
            if (Lookup->Kind == LookupOutcomeKind::Decls && Lookup->Decls.size() == 1U)
            {
                Candidate = Lookup->Decls.front();
            }
        }
        else
        {
            const auto Lookup = Session.unwrapModuleLoad(Resolver.resolveQualifiedPath(LookupScope, Path, {}, UseOrder, Source, Item.Path.Span));
            if (!Lookup)
            {
                return nullptr;
            }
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
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaMetaPathNotCanonical>(Source, Item.Path.Span, {}, std::string(Name));
            }
            else
            {
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Item.Path.Span, {}, std::string(Name));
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
            for (const core::Name LintIdent : Attr.RawLintIdentifiers)
            {
                const std::string_view NameText = core::NamePool::instance().text(LintIdent);
                if (const std::optional<std::uint64_t> Bits = Registry.resolveLintMask(NameText); Bits.has_value())
                {
                    Mask |= *Bits;
                }
                else if (!Registry.isExtension(NameText))
                {
                    // Unknown lint warning is emitted under the outer lint mask (before pushing this #[allow]).
                    static_cast<void>(Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnUnknownLint>(Attr.Source, Attr.Span, {}, std::string(NameText)));
                }
            }
        }
        return Mask;
    }

    bool AttributeResolver::evalBuiltinArgs(const AttributeDef& AttrDef, std::string_view AttrName, const frontend::ast::AttrItem& Item, ScopeId LookupScope, core::SourceId Source, std::vector<hir::ConstValId>& OutEvalArgs) const
    {
        const auto* Descriptor = builtinAttribute(AttrDef.BuiltinKind);
        if (Descriptor == nullptr)
        {
            return true;
        }
        const std::span<const frontend::ast::Argument> RawArgs = Item.Args.has_value() ? *Item.Args : std::span<const frontend::ast::Argument>{};
        const auto BindBuiltinArgs = [&](std::span<const ParamBindSpec> ParamSpecs) -> std::optional<ArgBindResult>
        {
            ArgBindResult Bound = bindArgumentsToParams(ParamSpecs, RawArgs, false);
            if (Bound.ok())
            {
                return Bound;
            }
            const FormattedArgBindError Formatted = formatArgBindError(Bound, ParamSpecs, RawArgs, Item.Span);
            if (Bound.Error == ArgBindErrorKind::UnsupportedPackExpansion)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Formatted.Span, {}, Formatted.Message));
            }
            else
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Formatted.Span, {}, std::string(AttrName), Formatted.Message));
            }
            return std::nullopt;
        };

        switch (Descriptor->Shape)
        {
        case BuiltinArgShape::String:
        case BuiltinArgShape::OptionalString:
            {
                const bool Optional = Descriptor->Shape == BuiltinArgShape::OptionalString;
                const ParamBindSpec Spec{core::NamePool::instance().intern(Descriptor->Param), false, Optional};
                const auto Bound = BindBuiltinArgs(std::span<const ParamBindSpec>(&Spec, 1U));
                if (!Bound)
                {
                    return false;
                }
                if (Bound->ParamToArgIndex[0] == ArgBindResult::Unbound)
                {
                    return true;
                }
                const frontend::ast::Expr* ArgExpr = RawArgs[Bound->ParamToArgIndex[0]].Value;
                if (!Session.wellKnownItems().isBound(WellKnownItemKind::StringType))
                {
                    Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, ArgExpr->getSourceRange(), {}, "std.builtin.string");
                    return false;
                }
                const auto Before = Session.diagEmitter().hardErrorCount();
                const auto Val = Evaluate(ArgExpr, Session.typeTable().builtinString(), LookupScope, Source);
                if (!Val)
                {
                    if (Before == Session.diagEmitter().hardErrorCount())
                    {
                        Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, std::string(AttrName), "expected a compile-time string argument");
                    }
                    return false;
                }
                OutEvalArgs.push_back(*Val);
                return true;
            }
        case BuiltinArgShape::Priority:
        case BuiltinArgShape::Alignment:
            {
                const bool Priority = Descriptor->Shape == BuiltinArgShape::Priority;
                const ParamBindSpec Spec{core::NamePool::instance().intern(Descriptor->Param), false, Priority};
                const auto Bound = BindBuiltinArgs(std::span<const ParamBindSpec>(&Spec, 1U));
                if (!Bound)
                {
                    return false;
                }
                if (Bound->ParamToArgIndex[0] == ArgBindResult::Unbound)
                {
                    return true;
                }
                const frontend::ast::Expr* Arg = RawArgs[Bound->ParamToArgIndex[0]].Value;
                const auto Expected = Priority ? Session.typeTable().builtinInt(64U, hir::Signedness::Signed) : Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
                const auto Before = Session.diagEmitter().hardErrorCount();
                const auto Value = Evaluate(Arg, Expected, LookupScope, Source);
                if (!Value)
                {
                    if (Before == Session.diagEmitter().hardErrorCount())
                    {
                        const std::string Description = Priority ? "expected an 'i64' priority constant" : "expected a 'usize' alignment constant";
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, std::string(AttrName), Description));
                    }
                    return false;
                }
                OutEvalArgs.push_back(*Value);
                return true;
            }
        case BuiltinArgShape::None:
            return BindBuiltinArgs({}).has_value();
        case BuiltinArgShape::Tag:
            {
                // #[tag(T)] accepts only a single unnamed positional type argument.
                const ParamBindSpec Spec{core::NAME_None, true, false};
                const auto Bound = BindBuiltinArgs(std::span<const ParamBindSpec>(&Spec, 1U));
                if (!Bound)
                {
                    return false;
                }
                const frontend::ast::Expr* ArgExpr = RawArgs[Bound->ParamToArgIndex[0]].Value;
                if (ArgExpr == nullptr)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, std::string(AttrName), "expected a primitive integer type name"));
                    return false;
                }
                hir::TypeId TagType;
                if (EvaluateType)
                {
                    const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
                    TagType = EvaluateType(ArgExpr, LookupScope);
                    if (!TagType.valid() || TagType == Session.typeTable().builtinError())
                    {
                        if (Session.diagEmitter().hardErrorCount() == ErrorsBefore)
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, ArgExpr->getSourceRange(), {}, std::string(AttrName), "expected a primitive integer type name"));
                        }
                        return false;
                    }
                }
                else
                {
                    if (ArgExpr->getKind() != frontend::ast::ExprKind::Identifier)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, std::string(AttrName), "expected a primitive integer type name"));
                        return false;
                    }
                    const auto TypeText = core::NamePool::instance().text(frontend::ast::cast<frontend::ast::IdentifierExpr>(ArgExpr)->Name);
                    TagType = Session.typeTable().lookupBuiltin(TypeText);
                }
                if (!TagType.valid() || !hir::isIntegerType(Session.typeTable().get(TagType)))
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, ArgExpr->getSourceRange(), {}, std::string(AttrName), "tag type must be a built-in integer type"));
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
        if (RawAttrs.empty())
        {
            return {};
        }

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
                const std::string AttrName(core::NamePool::instance().text(Item.Path.Segments.back().identifier()));
                const auto ScopeIndex = static_cast<std::size_t>(Scope);
                if (ScopeIndex >= AttrDef->TargetMaskByScope.size() || (AttrDef->TargetMaskByScope[ScopeIndex] & TargetKindBit) == 0U)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaAttributeTargetOrScopeMismatch>(Source, Item.Span, {}, AttrName, std::string(scopeTargetDescription(TargetKindBit))));
                    continue;
                }

                if (!AttrDef->IsRepeatable && !SeenNonRepeatable.insert(AttrDefId).second)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaAttributeNotRepeatable>(Source, Item.Span, {}, AttrName));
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
                    std::vector<core::Name> LintIdents;
                    bool RawOk = true;
                    if (!Item.Args.has_value() || Item.Args->empty())
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, AttrName, "requires at least one lint identifier"));
                        RawOk = false;
                    }
                    else
                    {
                        for (const frontend::ast::Argument& Arg : *Item.Args)
                        {
                            if (Arg.IsPackExpansion)
                            {
                                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Arg.Span, {}, "argument pack expansion"));
                                RawOk = false;
                                continue;
                            }
                            if (Arg.Label.has_value() || Arg.Value == nullptr || Arg.Value->getKind() != frontend::ast::ExprKind::Identifier)
                            {
                                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Arg.Span, {}, AttrName, "arguments must be bare lint identifiers"));
                                RawOk = false;
                                continue;
                            }
                            LintIdents.push_back(frontend::ast::cast<frontend::ast::IdentifierExpr>(Arg.Value)->Name);
                        }
                    }
                    Applied.RawLintIdentifiers = Session.hirArena().copySlice<core::Name>(LintIdents);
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

    bool BuiltinAttrDecoder::decodePreSignatureForDecl(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, std::span<const AppliedAttribute> Attrs, DeclAttrSummary& OutSummary)
    {
        const QueryKey Key = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, TargetDecl, InstanceKey);
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        const core::SourceId DeclSource = Header != nullptr ? Header->Origin.Source : core::SourceId{};
        const core::SourceRange DeclSpan = Header != nullptr ? Header->Origin.Span : core::SourceRange{};

        QueryGuard Guard(Session.queryEngine(), Key, DeclSource, DeclSpan);
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
            {
                if (InstanceKey != nullptr)
                {
                    if (const InstantiatedDeclAttrs* Inst = Session.findInstantiatedAttrs(TargetDecl, InstanceKey); Inst != nullptr && Inst->DecodedAttrs != nullptr)
                    {
                        OutSummary = *Inst->DecodedAttrs;
                    }
                }
                else if (const DeclAttrSummary* Decoded = Session.findDecodedHeaderAttrs(TargetDecl))
                {
                    OutSummary = *Decoded;
                }
            }
            return Guard.enterResult() == QueryEnterResult::CacheHitCompleted;
        }

        bool Ok = true;
        DeclAttrSummary Summary;

        for (const AppliedAttribute& Attr : Attrs)
        {
            if (Attr.BuiltinKind == BuiltinAttrKind::None || !Attr.IsEvaluated)
            {
                if (Attr.BuiltinKind != BuiltinAttrKind::None && !Attr.IsEvaluated)
                {
                    Ok = false;
                }
                continue;
            }

            switch (Attr.BuiltinKind)
            {
            case BuiltinAttrKind::Abi:
                {
                    const std::string& Name = Session.constValPool().get(Attr.EvaluatedArgs[0]).stringValue();
                    const auto ParsedAbi = hir::parseAbi(Name);
                    if (!ParsedAbi.has_value())
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, {}, "abi", "unknown ABI name '" + Name + "'"));
                        Ok = false;
                    }
                    else
                    {
                        Summary.HasExplicitAbi = true;
                        Summary.ExplicitAbi = *ParsedAbi;
                    }
                    break;
                }
            case BuiltinAttrKind::Repr:
                {
                    const std::string& Kind = Session.constValPool().get(Attr.EvaluatedArgs[0]).stringValue();
                    if (Kind != "C")
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, {}, "repr", "only #[repr(\"C\")] is supported"));
                        Ok = false;
                    }
                    else
                    {
                        Summary.IsReprC = true;
                    }
                    break;
                }
            case BuiltinAttrKind::Packed:
                Summary.IsPacked = true;
                break;
            case BuiltinAttrKind::Align:
                {
                    const std::optional<std::uint64_t> Val = Session.constValPool().get(Attr.EvaluatedArgs[0]).intValue().tryGetUInt64();
                    if (!Val.has_value() || *Val == 0U || ((*Val & (*Val - 1U)) != 0U))
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, {}, "align", "alignment must be a power of two"));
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
            case BuiltinAttrKind::Virtual:
                Summary.IsVirtual = true;
                break;
            case BuiltinAttrKind::Override:
                Summary.IsOverride = true;
                break;
            case BuiltinAttrKind::Final:
                Summary.IsFinal = true;
                break;
            case BuiltinAttrKind::Reflect:
                Summary.IsReflect = true;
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
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, {}, "inline", "expected 'hint', 'always', or 'never'"));
                        Ok = false;
                    }
                }
                break;
            case BuiltinAttrKind::Cold:
                Summary.IsCold = true;
                break;
            case BuiltinAttrKind::NoReturn:
                Summary.IsNoReturn = true;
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
            case BuiltinAttrKind::GlobalAllocator:
                Summary.IsGlobalAllocator = true;
                break;
            case BuiltinAttrKind::NonCopyable:
                Summary.IsNonCopyable = true;
                break;
            case BuiltinAttrKind::NonMovable:
                Summary.IsNonMovable = true;
                break;
            case BuiltinAttrKind::Mutable:
                Summary.IsMutableField = true;
                break;
            case BuiltinAttrKind::Tag:
                if (!Attr.EvaluatedArgs.empty())
                {
                    Summary.ExplicitEnumTagType = Session.constValPool().get(Attr.EvaluatedArgs[0]).metaTypeValue();
                }
                break;
            case BuiltinAttrKind::Test:
                Summary.IsUnitTest = true;
                break;
            default:
                break;
            }
        }

        // Conflict checks.
        if (Summary.IsLinkImport && Summary.IsLinkExport)
        {
            const std::string SymName = Summary.ExplicitLinkSymbol.value_or(Header != nullptr && Header->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header->Name)) : std::string("<symbol>"));
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaLinkImportExportConflict>(DeclSource, DeclSpan, {}, SymName));
            Ok = false;
        }
        if (Summary.InlineHint == hir::InlineHintKind::Always && Summary.IsCold)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(DeclSource, DeclSpan, {}, "inline", "#[inline(\"always\")] conflicts with #[cold]"));
            Ok = false;
        }
        if (Summary.IsPacked && Summary.ExplicitAlign != 0U)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(DeclSource, DeclSpan, {}, "align", "#[align] conflicts with #[packed]"));
            Ok = false;
        }
        if (Summary.IsInitHook && (Summary.IsNoReturn || Summary.HasExplicitAbi || Summary.IsLinkImport || Summary.IsLinkExport))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(DeclSource, DeclSpan, {}, "init", "#[init] hook cannot combine with #[noreturn], #[abi], #[linkImport], or #[linkExport]"));
            Ok = false;
        }
        if (Summary.ExplicitLinkSymbol.has_value())
        {
            if (Summary.ExplicitLinkSymbol->empty() || Summary.ExplicitLinkSymbol->find('\0') != std::string::npos)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidExternalSymbolName>(DeclSource, DeclSpan, {}, *Summary.ExplicitLinkSymbol));
                Ok = false;
            }
        }

        if (!Ok)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }

        const DeclAttrSummary* Stored = Session.storeDeclAttrSummary(Summary);
        if (InstanceKey == nullptr)
        {
            Session.storeDecodedHeaderAttrs(TargetDecl, Stored);
        }
        else
        {
            Session.storeInstantiatedAttrs(TargetDecl, InstanceKey, Attrs, Stored);
        }

        if (Guard.finish(QueryOutcome::Success) != QueryStatus::Completed)
        {
            return false;
        }

        OutSummary = Summary;
        return true;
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
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Span, {}, "abi", "'func_ptr' only uses Ink ABI and cannot specify #[abi(...)]"));
                    Ok = false;
                    continue;
                }
                const std::string& Name = Session.constValPool().get(Attr.EvaluatedArgs[0]).stringValue();
                const auto ParsedAbi = hir::parseAbi(Name);
                if (!ParsedAbi.has_value())
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Attr.Source, Attr.Span, {}, "abi", "unknown ABI name '" + Name + "'"));
                    Ok = false;
                }
                else
                {
                    OutAbi = *ParsedAbi;
                    OutHasExplicitAbi = true;
                }
            }
            else if (Attr.BuiltinKind != BuiltinAttrKind::Allow)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaAttributeTargetOrScopeMismatch>(Attr.Source, Attr.Span, {}, "<attr>", "function type"));
                Ok = false;
            }
        }
        return Ok;
    }

    bool BuiltinAttrDecoder::validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary, const PostSignatureFfiChecker& Ffi) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        if (Header == nullptr)
        {
            return true;
        }

        bool Ok = true;
        const std::string DeclNameStr = Header->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header->Name)) : std::string("<decl>");

        if (Header->Kind == SemDeclKind::Function)
        {
            const SemFunctionDetail* Fn = Session.findFunctionDetail(TargetDecl, InstanceKey);
            if (Fn == nullptr)
            {
                return true;
            }

            if (Summary.IsLinkImport)
            {
                if (Fn->HasBody || Header->IsTemplate || Header->IsComptime)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[linkImport] function must be bodyless, non-generic, and non-comptime"));
                    Ok = false;
                }
            }
            if (Summary.IsLinkExport)
            {
                if (!Fn->HasBody || Header->IsTemplate || Header->IsComptime || Fn->Signature.CanonicalSig.IsCVariadic)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[linkExport] function must have a body, be non-generic, non-comptime, and non-variadic"));
                    Ok = false;
                }
            }
            if (!Fn->HasBody && !Summary.IsLinkImport)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "bodyless top-level function declaration requires #[linkImport]"));
                Ok = false;
            }
            if ((Summary.InlineHint != hir::InlineHintKind::None || Summary.IsCold) && (!Fn->HasBody || Header->IsComptime))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, Summary.IsCold ? "cold" : "inline", "requires a non-comptime function with a body"));
                Ok = false;
            }
            if (Summary.HasExplicitAbi)
            {
                if (Header->IsComptime)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "abi", "#[abi] cannot be used on comptime functions"));
                    Ok = false;
                }
                else if (Ffi.CheckExternalFunc && !Ffi.CheckExternalFunc(TargetDecl, Fn->Signature.CanonicalSig, Header->Origin.Source, Header->Origin.Span))
                {
                    Ok = false;
                }
            }
            else if (Fn->Signature.CanonicalSig.IsCVariadic)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Header->Origin.Source, Header->Origin.Span, {}, "Ink"));
                Ok = false;
            }
            if (Summary.IsNoReturn && Fn->Signature.CanonicalSig.ReturnType != Session.typeTable().builtinVoid())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "noreturn", "#[noreturn] function must return 'void'"));
                Ok = false;
            }
            if (Summary.IsInitHook)
            {
                if (!Fn->HasBody || Header->IsTemplate || Header->IsComptime || !Fn->Signature.Params.empty() || Fn->Signature.CanonicalSig.ReturnType != Session.typeTable().builtinVoid() || Fn->Signature.CanonicalSig.IsCVariadic)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "init", "#[init] hook must be a non-generic, non-comptime body function with signature 'func() -> void'"));
                    Ok = false;
                }
            }
            if (Summary.IsUnitTest)
            {
                if (!Fn->HasBody || Header->IsTemplate || Header->IsComptime || !Fn->Signature.Params.empty() || Fn->Signature.CanonicalSig.ReturnType != Session.typeTable().builtinVoid() || Fn->Signature.CanonicalSig.IsCVariadic)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "test", "#[test] function must be a non-generic, non-comptime body function with signature 'func() -> void'"));
                    Ok = false;
                }
            }
        }
        else if (Header->Kind == SemDeclKind::GlobalVar)
        {
            const SemVarDetail* Var = Session.findVarDetail(TargetDecl, InstanceKey);
            if (Var == nullptr)
            {
                return true;
            }
            if (Summary.HasExplicitAbi)
            {
                if (!Summary.IsLinkImport && !Summary.IsLinkExport)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "abi", "#[abi] on global variable requires #[linkImport] or #[linkExport]"));
                    Ok = false;
                }
                else if (Summary.ExplicitAbi != hir::AbiKind::C)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Header->Origin.Source, Header->Origin.Span, {}, "abi", "global variable #[abi] only accepts \"C\""));
                    Ok = false;
                }
                else if (Var->Type.valid() && Ffi.CheckFfiType && !Ffi.CheckFfiType(Var->Type, hir::AbiKind::C, false, Header->Origin.Source, Header->Origin.Span))
                {
                    Ok = false;
                }
            }
            if (Summary.IsLinkImport && Var->HasInitializer)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[linkImport] global variable must not have an initializer"));
                Ok = false;
            }
            if (Summary.IsLinkExport && Header->IsComptime)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidFfiLinkTarget>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[linkExport] cannot be used on 'comptime const'"));
                Ok = false;
            }
            if (Summary.IsGlobalAllocator && (!Var->IsConst || Summary.IsLinkImport || Header->IsComptime))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidGlobalAllocator>(Header->Origin.Source, Header->Origin.Span, {}, DeclNameStr, "#[globalAllocator] must be a non-imported runtime 'const' top-level variable"));
                Ok = false;
            }
        }

        return Ok;
    }
} // namespace ink::sema
