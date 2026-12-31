#include "ink/sema/expand/quote_splice_engine.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/token.h"
#include "ink/frontend/tokenizer/unicode.h"
#include "ink/sema/session/sema_services.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <string>

namespace ink::sema
{
    namespace
    {
        void collectQuoteSlotsFromSpan(std::span<const frontend::ast::QuoteToken> Slice, std::uint32_t& NextSlotIndex, std::vector<CodeSubstitutionSlot>& Out)
        {
            for (std::size_t I = 0U; I < Slice.size(); ++I)
            {
                const frontend::ast::QuoteToken& Item = Slice[I];
                switch (Item.kind())
                {
                case frontend::ast::QuoteTokenKind::Splice:
                case frontend::ast::QuoteTokenKind::DynamicIdent:
                    {
                        CodeSubstitutionSlot Slot;
                        Slot.SlotIndex = NextSlotIndex++;
                        Slot.IsDynamicIdent = Item.kind() == frontend::ast::QuoteTokenKind::DynamicIdent;
                        if (!Slot.IsDynamicIdent && I + 1U < Slice.size() && Slice[I + 1U].kind() == frontend::ast::QuoteTokenKind::RawToken)
                        {
                            const auto* RawNext = Slice[I + 1U].raw();
                            Slot.IsPackSequence = RawNext != nullptr && RawNext->Kind == frontend::tokenizer::TokenKind::Ellipsis;
                        }
                        Out.push_back(Slot);
                        break;
                    }
                case frontend::ast::QuoteTokenKind::SpliceBraceGroup:
                case frontend::ast::QuoteTokenKind::EscapedSpliceGroup:
                case frontend::ast::QuoteTokenKind::DelimitedGroup:
                    if (const auto* Group = Item.group())
                    {
                        collectQuoteSlotsFromSpan(Group->Children, NextSlotIndex, Out);
                    }
                    break;
                case frontend::ast::QuoteTokenKind::RawToken:
                case frontend::ast::QuoteTokenKind::Substitution:
                    break;
                }
            }
        }
    } // namespace

    QuoteSpliceEngine::QuoteSpliceEngine(SemaSession& Session, ExpansionBudget* Evaluator) noexcept
        : Session(Session),
          Evaluator(Evaluator)
    {
    }

    std::vector<CodeSubstitutionSlot> QuoteSpliceEngine::prepareQuoteSlots(std::span<const frontend::ast::QuoteToken> Tokens) const
    {
        std::vector<CodeSubstitutionSlot> Slots;
        std::uint32_t NextIndex = 0U;
        collectQuoteSlotsFromSpan(Tokens, NextIndex, Slots);
        return Slots;
    }

    std::vector<CodeSubstitutionSlot> QuoteSpliceEngine::prepareQuoteSlots(std::uint32_t SessionQuoteTemplateId) const
    {
        const QuoteTemplateRecord* Rec = Session.findQuoteTemplate(SessionQuoteTemplateId);
        INK_RETURN_IF(Rec == nullptr, {});
        return prepareQuoteSlots(Rec->Tokens);
    }

    ExpansionResult<void> QuoteSpliceEngine::captureQuoteArg(CodeSubstitutionSlot& Slot, const ComptimeValue& Value, const QuoteSliceReader& ReadSlice, core::SourceId Source, core::SourceRange Span) const
    {
        Slot.PayloadType = Value.Type;
        if (!Slot.IsPackSequence)
        {
            Slot.CapturedPayload = Session.constValPool().intern(Value);
            return {};
        }

        const auto& SeqType = Session.typeTable().get(Value.Type);
        std::vector<ComptimeValue> CapturedElems;
        if (SeqType.Kind == hir::SemTypeKind::Array)
        {
            if (Value.Kind == ComptimeValueKind::Aggregate)
            {
                if (Value.IsArrayRepeat)
                {
                    if (SeqType.ArrayCount > 0U && !Value.Elements.empty())
                    {
                        CapturedElems.assign(static_cast<std::size_t>(SeqType.ArrayCount), Value.Elements.front());
                    }
                }
                else
                {
                    CapturedElems = Value.Elements;
                }
            }
        }
        else if (SeqType.Kind == hir::SemTypeKind::Tuple)
        {
            if (Value.Kind == ComptimeValueKind::Aggregate)
            {
                CapturedElems = Value.Elements;
            }
        }
        else if (SeqType.Kind == hir::SemTypeKind::Slice)
        {
            if (Value.Kind == ComptimeValueKind::SliceView)
            {
                if (Value.SliceLen > 0U)
                {
                    if (!ReadSlice)
                    {
                        return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceInvalidFragment>(Span, "sequence", "cannot read compile-time slice without allocation ledger").source(Source).build()});
                    }
                    auto ReadElems = ReadSlice(Value, SeqType.ElementType, Source, Span);
                    if (!ReadElems)
                    {
                        return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{std::move(ReadElems.error())});
                    }
                    CapturedElems = std::move(*ReadElems);
                }
            }
            else if (Value.Kind == ComptimeValueKind::Aggregate)
            {
                CapturedElems = Value.Elements;
            }
        }
        else
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceKindMismatch>(Span, "sequence of Code[...] or type", formatTypeName(Session, Value.Type)).source(Source).build()});
        }

        const hir::TypeId ElemTy = SeqType.Kind == hir::SemTypeKind::Tuple ? hir::TypeId{} : SeqType.ElementType;
        if (ElemTy.valid())
        {
            const auto& EInfo = Session.typeTable().get(ElemTy);
            if (EInfo.Kind != hir::SemTypeKind::CodeFragment && EInfo.Kind != hir::SemTypeKind::MetaType)
            {
                return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceKindMismatch>(Span, "Code[...] or type sequence", formatTypeName(Session, Value.Type)).source(Source).build()});
            }
        }
        else
        {
            for (const ComptimeValue& Elem : CapturedElems)
            {
                const auto& EInfo = Session.typeTable().get(Elem.Type);
                if (EInfo.Kind != hir::SemTypeKind::CodeFragment && EInfo.Kind != hir::SemTypeKind::MetaType)
                {
                    return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceKindMismatch>(Span, "Code[...] or type sequence", formatTypeName(Session, Elem.Type)).source(Source).build()});
                }
            }
        }

        const ComptimeValue Snapshot = ComptimeValue::makeAggregate(Value.Type, std::move(CapturedElems));
        Slot.CapturedPayload = Session.constValPool().intern(Snapshot);
        return {};
    }

    ExpansionResult<CodeFragmentId> QuoteSpliceEngine::evaluateQuoteTemplate(std::uint32_t SessionQuoteTemplateId, std::span<const CodeSubstitutionSlot> CapturedArgs, core::SourceId EvalSource, core::SourceRange EvalSpan)
    {
        const QuoteTemplateRecord* Rec = Session.findQuoteTemplate(SessionQuoteTemplateId);
        if (Rec == nullptr)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceInvalidFragment>(EvalSpan, "quote", "quote template record not found").source(EvalSource).build()});
        }

        const CodeFragmentId FragId = Session.reserveCodeFragment(std::nullopt);
        CodeFragmentRecord Record;
        Record.Id = FragId;
        Record.SlotKind = Rec->SlotKind;
        Record.PrimarySubstitutionOwner = Session.substitutionOwner(FragId);
        Record.OriginModule = Rec->OriginModule;
        Record.Source = Rec->Source.valid() ? Rec->Source : EvalSource;
        Record.Span = Rec->Span.isValid() ? Rec->Span : EvalSpan;
        Record.DefinitionHygiene = Rec->DefinitionHygiene;
        Record.Tokens = Rec->Tokens;
        Record.Substitutions.assign(CapturedArgs.begin(), CapturedArgs.end());

        if (auto SyntaxErr = validateQuoteSyntax(Record))
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{std::move(*SyntaxErr)});
        }

        if (!Session.finishCodeFragment(FragId, std::move(Record)))
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceInvalidFragment>(EvalSpan, std::string(frontend::ast::codeSlotKindName(Rec->SlotKind)), "failed to finalize code fragment").source(EvalSource).build()});
        }
        return FragId;
    }

    static std::expected<frontend::parser::ParsedCodeSlot, core::Diagnostic> parseFragment(SemaSession& Session, const CodeFragmentRecord& Fragment, core::SourceId Source, core::SourceRange Span)
    {
        core::DiagnosticEngine LocalDiag(Session.context().sourceManager());
        core::CollectingDiagnosticConsumer Collector;
        core::ScopedDiagnosticConsumer Scope(LocalDiag, Collector);
        frontend::FrontendContext LocalFrontend(Session.context().sourceManager(), LocalDiag, Session.context().frontend().limits());

        auto Parsed = frontend::parser::parseCodeSlot(LocalFrontend, Session.syntheticAstContext(), Fragment.SlotKind, Fragment.Tokens, Fragment.Source.valid() ? Fragment.Source : Source, Fragment.Span);
        bool HasParserErrors = false;
        for (const core::Diagnostic& D : Collector.diagnostics())
        {
            if (D.effectiveSeverity() == core::DiagnosticSeverity::Error)
            {
                HasParserErrors = true;
                break;
            }
        }
        const bool EmptyRequiredSingle = Fragment.Tokens.empty() && (Fragment.SlotKind == frontend::ast::CodeSlotKind::Expr || Fragment.SlotKind == frontend::ast::CodeSlotKind::Type);
        if (!Parsed.Succeeded || HasParserErrors || EmptyRequiredSingle)
        {
            std::string Detail = EmptyRequiredSingle ? "empty fragment is not valid for this code slot kind" : "syntax error in code fragment";
            if (!Collector.diagnostics().empty())
            {
                Detail = core::formatDiagnosticMessage(Collector.diagnostics().front()).Message;
            }
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceInvalidFragment>(Span, std::string(frontend::ast::codeSlotKindName(Fragment.SlotKind)), std::move(Detail)).source(Source).build());
        }
        return Parsed;
    }

    std::optional<core::Diagnostic> QuoteSpliceEngine::validateQuoteSyntax(const CodeFragmentRecord& Fragment)
    {
        auto Parsed = parseFragment(Session, Fragment, Fragment.Source, Fragment.Span);
        INK_RETURN_IF(!Parsed, std::move(Parsed.error()));
        return std::nullopt;
    }

    std::expected<SplicedCodeSlot, core::Diagnostic> QuoteSpliceEngine::spliceFragment(CodeFragmentId FragmentId, frontend::ast::CodeSlotKind ExpectedKind, HygieneId CallSiteHygiene, ModuleId SpliceModule, std::uint32_t SpliceTokenOrdinal, core::SourceId SpliceSource, core::SourceRange SpliceSpan)
    {
        if (Evaluator)
        {
            if (auto Error = Evaluator->consumeExpansionStep(SpliceSource, SpliceSpan))
            {
                return std::unexpected(std::move(*Error));
            }
        }
        const CodeFragmentRecord* Frag = Session.findCodeFragment(FragmentId);
        if (Frag == nullptr)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceInvalidFragment>(SpliceSpan, std::string(frontend::ast::codeSlotKindName(ExpectedKind)), "code fragment not found").source(SpliceSource).build());
        }
        if (Frag->SlotKind != ExpectedKind)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceKindMismatch>(SpliceSpan, std::string(frontend::ast::codeSlotKindName(ExpectedKind)), std::string(frontend::ast::codeSlotKindName(Frag->SlotKind))).source(SpliceSource).build());
        }

        auto Result = parseFragment(Session, *Frag, SpliceSource, SpliceSpan);
        INK_RETURN_IF(!Result, std::unexpected(std::move(Result.error())));
        auto& Parsed = *Result;
        if (Parsed.SubstitutionOwner != frontend::ast::QuoteSubstitution::InvalidOwner && !Session.registerReplayOwner(FragmentId, Parsed.SubstitutionOwner))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceInvalidFragment>(SpliceSpan, std::string(frontend::ast::codeSlotKindName(ExpectedKind)), "cannot bind replay owner").source(SpliceSource).build());
        }

        const std::uint32_t ExpMark = SpliceTokenOrdinal != 0U ? (Session.hygieneTable().allocateExpansionMark() ^ (SpliceTokenOrdinal * 0U)) : Session.hygieneTable().allocateExpansionMark();
        const HygieneId DefBase = Frag->DefinitionHygiene.valid() ? Frag->DefinitionHygiene : Session.hygieneTable().rootHygieneForModule(Frag->OriginModule.valid() ? Frag->OriginModule : SpliceModule);
        const HygieneId SiteBase = CallSiteHygiene.valid() ? CallSiteHygiene : Session.hygieneTable().rootHygieneForModule(SpliceModule);

        SplicedCodeSlot Out;
        Out.Slot = std::move(Parsed);
        Out.OriginFragment = FragmentId;
        Out.AppliedHygiene = Session.hygieneTable().appendExpansionMark(DefBase, SiteBase, ExpMark, false);
        Out.CallSiteHygiene = Session.hygieneTable().appendExpansionMark(DefBase, SiteBase, ExpMark, true);
        return Out;
    }

    std::expected<std::vector<SplicedCodeSlot>, core::Diagnostic> QuoteSpliceEngine::spliceSequence(const ComptimeValue& SequenceVal, frontend::ast::CodeSlotKind ExpectedKind, HygieneId CallSiteHygiene, ModuleId SpliceModule, std::uint32_t SpliceTokenOrdinal, core::SourceId SpliceSource, core::SourceRange SpliceSpan)
    {
        const auto& SeqType = Session.typeTable().get(SequenceVal.Type);
        if (SeqType.Kind != hir::SemTypeKind::Array && SeqType.Kind != hir::SemTypeKind::Slice && SeqType.Kind != hir::SemTypeKind::Tuple)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceKindMismatch>(SpliceSpan, std::string("sequence of Code[") + std::string(frontend::ast::codeSlotKindName(ExpectedKind)) + "]", formatTypeName(Session, SequenceVal.Type)).source(SpliceSource).build());
        }
        if (SequenceVal.Kind != ComptimeValueKind::Aggregate)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceInvalidFragment>(SpliceSpan, std::string(frontend::ast::codeSlotKindName(ExpectedKind)), "expected compile-time sequence snapshot").source(SpliceSource).build());
        }
        std::vector<SplicedCodeSlot> Out;
        Out.reserve(SequenceVal.Elements.size());
        for (const ComptimeValue& Elem : SequenceVal.Elements)
        {
            if (Elem.Kind != ComptimeValueKind::CodeFragment)
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSpliceKindMismatch>(SpliceSpan, std::string(frontend::ast::codeSlotKindName(ExpectedKind)), formatTypeName(Session, Elem.Type)).source(SpliceSource).build());
            }
            auto One = spliceFragment(CodeFragmentId{Elem.BlobOrFragmentId}, ExpectedKind, CallSiteHygiene, SpliceModule, SpliceTokenOrdinal, SpliceSource, SpliceSpan);
            if (!One)
            {
                return std::unexpected(std::move(One.error()));
            }
            Out.push_back(std::move(*One));
        }
        return Out;
    }

    const CodeFragmentRecord* QuoteSpliceEngine::getFragment(CodeFragmentId Id) const noexcept
    {
        return Session.findCodeFragment(Id);
    }

    std::expected<core::Name, core::Diagnostic> QuoteSpliceEngine::validateDynamicIdentString(std::string_view Text, core::SourceId Source, core::SourceRange Span) const
    {
        if (Text.empty() || frontend::tokenizer::identifierPrefixLength(Text) != Text.size())
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaDynamicIdentInvalid>(Span, std::string(Text)).source(Source).build());
        }
        std::string Normalized;
        if (!frontend::tokenizer::unicode::normalizeNfc(Text, Normalized))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaDynamicIdentInvalid>(Span, std::string(Text)).source(Source).build());
        }
        if (frontend::tokenizer::classifyIdentifier(Normalized) != frontend::tokenizer::TokenKind::Identifier)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaDynamicIdentInvalid>(Span, Normalized).source(Source).build());
        }
        return core::NamePool::instance().intern(Normalized);
    }

    std::expected<ResolvedDynamicIdent, core::Diagnostic> QuoteSpliceEngine::resolveDynamicIdentValue(const ComptimeValue& Value, bool AllowReflectionInfo, HygieneId CallSiteHygiene, core::SourceId Source, core::SourceRange Span) const
    {
        if (Value.Kind == ComptimeValueKind::String)
        {
            auto ValidName = validateDynamicIdentString(Value.stringValue(), Source, Span);
            if (!ValidName)
            {
                return std::unexpected(std::move(ValidName.error()));
            }
            ResolvedDynamicIdent Out;
            Out.IsIdentityMemberRef = false;
            Out.Name = *ValidName;
            Out.ResultHygiene = CallSiteHygiene;
            return Out;
        }
        if (AllowReflectionInfo && Value.HiddenBoundMemberDef.valid())
        {
            ResolvedDynamicIdent Out;
            Out.IsIdentityMemberRef = true;
            Out.BoundMemberDef = Value.HiddenBoundMemberDef;
            Out.BoundOwnerType = Value.HiddenBoundOwnerType;
            Out.BoundOwnerInstance = Value.HiddenBoundMemberInstance;
            if (const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Value.HiddenBoundMemberDef))
            {
                Out.Name = Hdr->Name;
            }
            Out.ResultHygiene = CallSiteHygiene;
            return Out;
        }
        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaDynamicIdentInvalid>(Span, formatTypeName(Session, Value.Type)).source(Source).build());
    }
} // namespace ink::sema
