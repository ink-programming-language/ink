#include "ink/sema/types/type_resolver.h"

#include "ink/core/name/name_pool.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_services.h"
#include "ink/sema/session/sema_session.h"

#include <deque>

namespace ink::sema
{
    hir::TypeId TypeResolver::enumTagType(const SemDeclHeader& Owner)
    {
        const auto* Attrs = readDeclarationAttributes(Owner);
        INK_RETURN_IF(!Attrs && Owner.requiresAttributeDecode(), Session.typeTable().builtinError());
        INK_RETURN_IF(Attrs && Attrs->ExplicitEnumTagType.valid(), Attrs->ExplicitEnumTagType);
        const auto Width = Attrs && Attrs->IsReprC ? Session.target().cIntBitWidth() : 64U;
        return Session.typeTable().builtinInt(static_cast<std::uint16_t>(Width), hir::Signedness::Signed);
    }

    bool TypeResolver::resolveEnumVariant(const SemDeclHeader& Requested)
    {
        const auto Compute = [&](const SemDeclHeader& Variant)
        {
            const auto* Owner = Session.findLoadedDeclHeader(Variant.OwnerDef);
            const auto* Syntax = Session.findEnumVariantDetail(Variant.Def);
            INK_RETURN_IF(!Owner || !Syntax, false);
            const auto Tag = enumTagType(*Owner);
            const auto& Storage = Session.typeTable().get(Tag);
            INK_RETURN_IF(!hir::isIntegerType(Storage), false);
            const auto Width = hir::integerBitWidth(Storage, Session.target());
            auto Detail = *Syntax;
            const auto Overflow = [&]()
            {
                if (Owner->DecodedAttrs && Owner->DecodedAttrs->IsReprC && !Owner->DecodedAttrs->ExplicitEnumTagType.valid())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaReprCEnumOutOfCIntRange>(Variant.Origin.Source, Variant.Origin.Span, core::NamePool::instance().text(Owner->Name));
                }
                else
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaEnumDiscriminantOverflow>(Variant.Origin.Source, Variant.Origin.Span, core::NamePool::instance().text(Variant.Name), formatTypeName(Tag));
                }
                return false;
            };
            if (Detail.HasExplicitValue)
            {
                bool OutOfRange = false;
                const auto Value = Services.evaluateConstant(Detail.DiscriminantExprAst, Tag, Variant.LexicalScope, Variant.Origin.Source, &OutOfRange);
                INK_RETURN_IF(OutOfRange, Overflow());
                INK_RETURN_IF(!Value, false);
                const auto& Constant = Session.constValPool().get(*Value);
                INK_RETURN_IF(Constant.Type != Tag, false);
                Detail.Discriminant = Constant.intValue();
            }
            else if (Detail.PreviousVariant.valid())
            {
                const auto* Input = Session.findEnumVariantDetail(Detail.PreviousVariant);
                INK_RETURN_IF(!Input, false);
                const auto One = core::IntegerBits::fromUnsigned(Width, 1U);
                const auto Next = Input->Discriminant.wrappingAdd(*One);
                INK_RETURN_IF(!Next, false);
                if (hir::isSignedIntegerType(Storage) ? !Input->Discriminant.isNegative() && Next->isNegative() : Next->isZero())
                {
                    return Overflow();
                }
                Detail.Discriminant = *Next;
            }
            else
            {
                Detail.Discriminant = *core::IntegerBits::fromUnsigned(Width, 0U);
            }
            Session.storeEnumVariantDetail(Variant.Def, std::move(Detail));
            return true;
        };
        // A forward reference can begin at the end of a long implicit run.
        // Keep the guards live in dependency order, including the closing
        // edge of a cycle, without recursing for each increment.
        struct PendingVariant
        {
                const SemDeclHeader& Header;
                QueryGuard Guard;

                PendingVariant(QueryEngine& Queries, const SemDeclHeader& Header)
                    : Header(Header),
                      Guard(Queries, QueryKey::makeDecl(QueryKind::EnumDiscriminant, Header.Def), Header.Origin.Source, Header.Origin.Span)
                {
                }
        };

        std::deque<PendingVariant> Pending;
        const auto* Cursor = &Requested;
        bool Ok = true;
        for (;;)
        {
            auto& Frame = Pending.emplace_back(Session.queryEngine(), *Cursor);
            if (Frame.Guard.enterResult() != QueryEnterResult::Entered)
            {
                Ok = Frame.Guard.enterResult() == QueryEnterResult::CacheHitCompleted;
                Pending.pop_back();
                break;
            }
            const auto* Detail = Session.findEnumVariantDetail(Cursor->Def);
            if (!Detail && Session.getSourceModule(ModuleId{Cursor->Def.ModuleIndex}) == nullptr)
            {
                const auto Loaded = Session.getEnumVariantDetail(Cursor->Def);
                Detail = Loaded.has_value() ? *Loaded : nullptr;
            }
            if (Session.getSourceModule(ModuleId{Cursor->Def.ModuleIndex}) == nullptr && Detail != nullptr && !Detail->PreviousVariant.valid() && Detail->DiscriminantExprAst == nullptr)
            {
                const auto* Owner = Session.findLoadedDeclHeader(Cursor->OwnerDef);
                const auto Tag = Owner ? enumTagType(*Owner) : hir::TypeId{};
                const auto& Storage = Tag.valid() ? Session.typeTable().get(Tag) : Session.typeTable().get(Session.typeTable().builtinError());
                if (!Tag.valid() || !hir::isIntegerType(Storage) || Detail->Discriminant.bitWidth() == hir::integerBitWidth(Storage, Session.target()))
                {
                    Ok = Frame.Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
                    Pending.pop_back();
                    break;
                }
            }
            if (!Detail || Detail->HasExplicitValue || !Detail->PreviousVariant.valid())
            {
                break;
            }
            Cursor = Session.findLoadedDeclHeader(Detail->PreviousVariant);
            if (!Cursor)
            {
                Ok = false;
                break;
            }
        }
        while (!Pending.empty())
        {
            auto& Frame = Pending.back();
            const LintSnapshotGuard LintGuard(Session.lintScopes(), Frame.Header.InheritedAllowLintMask);
            Ok = Ok && Compute(Frame.Header);
            Ok = Frame.Guard.finish(Ok ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
            Pending.pop_back();
        }
        return Ok;
    }
} // namespace ink::sema
