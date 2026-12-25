#include "../resolve/builtin_names.h"
#include "ink/sema/expand/attribute_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/well_known_items.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_resolver.h"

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
            return "this declaration";
        }

        std::optional<hir::AbiKind> parseAbiString(std::string_view Name) noexcept
        {
            return hir::parseAbi(Name);
        }

    } // namespace

    AttributeResolver::AttributeResolver(SemaSession& Session, AttributeEvalCallback Evaluate)
        : Session(Session),
          Evaluate(std::move(Evaluate))
    {
    }

    std::span<const AppliedAttribute> AttributeResolver::evalDeclAttributes(InstantiatedDeclKey TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, std::uint8_t ScopeIndex, bool AllowDeferDependent)
    {
        return evalAttributeList(MountTarget{TargetDecl}, LookupScope, RawAttrs, TargetKindBit, ScopeIndex, AllowDeferDependent);
    }

    std::span<const AppliedAttribute> AttributeResolver::evalSyntaxNodeAttributes(const SyntaxMountTarget& Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, std::uint8_t ScopeIndex, bool AllowDeferDependent)
    {
        return evalAttributeList(MountTarget{Target}, LookupScope, RawAttrs, TargetKindBit, ScopeIndex, AllowDeferDependent);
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
                else
                {
                    // Unknown lint warning is emitted under the outer lint mask (before pushing this #[allow]).
                    static_cast<void>(Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnUnknownLint>(Attr.Source, Attr.Span, {}, std::string(NameText)));
                }
            }
        }
        return Mask;
    }

    std::span<const AppliedAttribute> AttributeResolver::evalAttributeList(MountTarget Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, std::uint8_t ScopeIndex, bool AllowDeferDependent)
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
                if (Item.Path.Segments.empty())
                {
                    continue;
                }

                const auto LeafName = attributeLeafName(Item.Path);
                if (LeafName == core::NAME_None)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Item.Path.Span, {}, "<attribute>"));
                    continue;
                }

                const std::string AttrName(core::NamePool::instance().text(LeafName));
                hir::DefId AttrDefId;
                const AttributeDef* AttrDef = nullptr;

                // Resolve via std.builtin registered attributes first for built-in names, or NameResolver.
                if (const std::optional<ModuleId> BuiltinMod = Session.findModuleByPath(BuiltinModulePath); BuiltinMod.has_value())
                {
                    for (const SemDeclHeader& H : Session.declHeadersInModule(*BuiltinMod))
                    {
                        if (H.Kind == SemDeclKind::Attribute && H.Name == LeafName)
                        {
                            AttrDefId = H.Def;
                            AttrDef = Session.findAttributeDef(AttrDefId);
                            break;
                        }
                    }
                }

                if (AttrDef == nullptr)
                {
                    const auto Lookup = Session.nameResolver().lookupUnqualified(LookupScope, LeafName, {}, 0U);
                    if (Lookup.has_value() && Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
                    {
                        const SemDeclHeader* H = Session.findLoadedDeclHeader(Lookup->Decls.front());
                        if (H != nullptr && H->Kind == SemDeclKind::TypeAlias)
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaMetaPathNotCanonical>(Source, Item.Path.Span, {}, AttrName));
                            continue;
                        }
                        if (H != nullptr && H->Kind == SemDeclKind::Attribute)
                        {
                            AttrDefId = H->Def;
                            AttrDef = Session.findAttributeDef(AttrDefId);
                        }
                    }
                }

                if (AttrDef == nullptr)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Item.Path.Span, {}, AttrName));
                    continue;
                }

                const std::uint8_t ClampedScope = ScopeIndex < 3U ? ScopeIndex : 0U;
                if ((AttrDef->TargetMaskByScope[ClampedScope] & TargetKindBit) == 0U)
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
                    if (!Item.Args.has_value() || Item.Args->empty())
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, AttrName, "requires at least one lint identifier"));
                    }
                    else
                    {
                        for (const frontend::ast::Argument& Arg : *Item.Args)
                        {
                            if (Arg.Label.has_value() || Arg.Value == nullptr || Arg.Value->getKind() != frontend::ast::ExprKind::Identifier)
                            {
                                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Arg.Span, {}, AttrName, "arguments must be bare lint identifiers"));
                                continue;
                            }
                            LintIdents.push_back(frontend::ast::cast<frontend::ast::IdentifierExpr>(Arg.Value)->Name);
                        }
                    }
                    Applied.RawLintIdentifiers = Session.hirArena().copySlice<core::Name>(LintIdents);
                    Applied.IsEvaluated = true;
                    Results.push_back(Applied);
                    continue;
                }

                // Validate and evaluate built-in attribute arguments per attr-model table.
                const std::span<const frontend::ast::Argument> RawArgs = Item.Args.has_value() ? *Item.Args : std::span<const frontend::ast::Argument>{};
                auto ExpectSingleArg = [&](std::string_view ExpectedParamName, bool Optional) -> std::optional<const frontend::ast::Expr*>
                {
                    if (RawArgs.empty())
                    {
                        if (!Optional)
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, AttrName, "missing required argument '" + std::string(ExpectedParamName) + "'"));
                        }
                        return std::nullopt;
                    }
                    if (RawArgs.size() > 1U)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, AttrName, "too many arguments"));
                        return std::nullopt;
                    }
                    const frontend::ast::Argument& Arg = RawArgs[0];
                    if (Arg.Label.has_value())
                    {
                        if (!Arg.Label->isIdentifier() || core::NamePool::instance().text(Arg.Label->identifier()) != ExpectedParamName)
                        {
                            const std::string GotName = Arg.Label->isIdentifier() ? std::string(core::NamePool::instance().text(Arg.Label->identifier())) : std::string("<dynamic>");
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Arg.Span, {}, AttrName, "unknown named argument '" + GotName + "', expected '" + std::string(ExpectedParamName) + "'"));
                            return std::nullopt;
                        }
                    }
                    return Arg.Value;
                };

                auto ExpectNoArgs = [&]() -> bool
                {
                    if (!RawArgs.empty())
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, AttrName, "attribute does not take arguments"));
                        return false;
                    }
                    return true;
                };

                std::vector<hir::ConstValId> EvalArgs;
                bool ArgsOk = true;
                const auto* Descriptor = builtinAttribute(AttrDef->BuiltinKind);
                if (Descriptor)
                {
                    switch (Descriptor->Shape)
                    {
                    case BuiltinArgShape::String:
                    case BuiltinArgShape::OptionalString:
                        {
                            const bool Optional = Descriptor->Shape == BuiltinArgShape::OptionalString;
                            if (Optional && RawArgs.empty())
                            {
                                break;
                            }
                            const auto ArgExpr = ExpectSingleArg(Descriptor->Param, Optional);
                            if (!ArgExpr)
                            {
                                ArgsOk = false;
                                break;
                            }
                            if (!Session.wellKnownItems().isBound(WellKnownItemKind::StringType))
                            {
                                Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, (*ArgExpr)->getSourceRange(), {}, "std.builtin.string");
                                ArgsOk = false;
                                break;
                            }
                            const auto Val = Evaluate(*ArgExpr, Session.typeTable().builtinString(), LookupScope, Source);
                            if (!Val)
                            {
                                Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, AttrName, "expected a compile-time string argument");
                                ArgsOk = false;
                                break;
                            }
                            EvalArgs.push_back(*Val);
                            break;
                        }
                    case BuiltinArgShape::Priority:
                    case BuiltinArgShape::Alignment:
                        {
                            const bool Priority = Descriptor->Shape == BuiltinArgShape::Priority;
                            if (Priority && RawArgs.empty())
                            {
                                break;
                            }
                            const auto Arg = ExpectSingleArg(Descriptor->Param, Priority);
                            if (!Arg)
                            {
                                ArgsOk = false;
                                break;
                            }
                            const auto Expected = Priority ? Session.typeTable().builtinInt(64U, true) : Session.typeTable().builtinSizeInt(false);
                            const auto Before = Session.diagEmitter().hardErrorCount();
                            const auto Value = Evaluate(*Arg, Expected, LookupScope, Source);
                            if (!Value)
                            {
                                if (Before == Session.diagEmitter().hardErrorCount())
                                {
                                    const std::string Description = Priority ? "expected an 'i64' priority constant" : "expected a 'usize' alignment constant";
                                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict>(Source, Item.Span, {}, AttrName, Description));
                                }
                                ArgsOk = false;
                                break;
                            }
                            EvalArgs.push_back(*Value);
                            break;
                        }
                    case BuiltinArgShape::None:
                        ArgsOk = ExpectNoArgs();
                        break;
                    case BuiltinArgShape::LintNames:
                    case BuiltinArgShape::Tag:
                        break;
                    }
                }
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
            if (Header != nullptr && Header->DecodedAttrs != nullptr)
            {
                OutSummary = *Header->DecodedAttrs;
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
                    const std::string& Name = Session.constValPool().get(Attr.EvaluatedArgs[0]).StringVal;
                    const auto ParsedAbi = parseAbiString(Name);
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
                    const std::string& Kind = Session.constValPool().get(Attr.EvaluatedArgs[0]).StringVal;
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
                    const std::optional<std::uint64_t> Val = Session.constValPool().get(Attr.EvaluatedArgs[0]).IntVal.tryGetUInt64();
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
                    Summary.ExplicitLinkSymbol = Session.constValPool().get(Attr.EvaluatedArgs[0]).StringVal;
                }
                break;
            case BuiltinAttrKind::LinkExport:
                Summary.IsLinkExport = true;
                if (!Attr.EvaluatedArgs.empty())
                {
                    Summary.ExplicitLinkSymbol = Session.constValPool().get(Attr.EvaluatedArgs[0]).StringVal;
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
                    const std::string& Mode = Session.constValPool().get(Attr.EvaluatedArgs[0]).StringVal;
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
                    Summary.DeprecatedMessage = Session.constValPool().get(Attr.EvaluatedArgs[0]).StringVal;
                }
                break;
            case BuiltinAttrKind::Init:
                Summary.IsInitHook = true;
                if (!Attr.EvaluatedArgs.empty())
                {
                    if (const auto Prio = Session.constValPool().get(Attr.EvaluatedArgs[0]).IntVal.tryGetInt64())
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

        const DeclAttrSummary* Stored = Session.storeDeclAttrSummary(Summary);
        if (InstanceKey == nullptr)
        {
            if (SemDeclHeader* MutableHdr = Session.getMutableDeclHeader(TargetDecl))
            {
                MutableHdr->DecodedAttrs = Stored;
            }
        }
        else
        {
            Session.storeInstantiatedAttrs(TargetDecl, InstanceKey, Attrs, Stored);
        }

        OutSummary = Summary;
        if (Ok)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Success));
        }
        else
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
        }
        return Ok;
    }

    bool BuiltinAttrDecoder::validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary, FfiValidator& Ffi)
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
                else
                {
                    if (!Ffi.checkExternalFuncSignature(TargetDecl, Fn->Signature.CanonicalSig, Header->Origin.Source, Header->Origin.Span))
                    {
                        Ok = false;
                    }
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
                else if (Var->Type.valid())
                {
                    if (!Ffi.checkFfiSafety(Var->Type, hir::AbiKind::C, false, Header->Origin.Source, Header->Origin.Span))
                    {
                        Ok = false;
                    }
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
                const std::string& Name = Session.constValPool().get(Attr.EvaluatedArgs[0]).StringVal;
                const auto ParsedAbi = parseAbiString(Name);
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

    bool BuiltinAttrDecoder::decodeForLambda(std::span<const AppliedAttribute> Attrs, bool HasCaptures, bool IsComptimeLambda, DeclAttrSummary& OutSummary, core::SourceId Source, core::SourceRange Span)
    {
        static_cast<void>(HasCaptures);
        static_cast<void>(IsComptimeLambda);
        static_cast<void>(Source);
        static_cast<void>(Span);
        for (const AppliedAttribute& Attr : Attrs)
        {
            if (Attr.BuiltinKind == BuiltinAttrKind::NoReturn)
            {
                OutSummary.IsNoReturn = true;
            }
            else if (Attr.BuiltinKind == BuiltinAttrKind::Cold)
            {
                OutSummary.IsCold = true;
            }
        }
        return true;
    }
} // namespace ink::sema
