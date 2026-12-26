#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace ink::sema
{
    LayoutCalculator::LayoutCalculator(SemaSession& Session)
        : Session(Session)
    {
    }

    const hir::TypeLayout* LayoutCalculator::computeLayout(hir::TypeId Type, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        if (!Type.valid() || !Session.typeTable().requiresTargetLayout(Type))
        {
            return nullptr;
        }
        return runQuery(
            Session.queryEngine(), QueryKey::makeType(QueryKind::TypeLayoutCompute, Type), TriggerSource, TriggerSpan,
            [&]()
            {
                return Session.findComputedLayout(Type);
            },
            [&]() -> QueryOutcome
            {
                // A target or a metadata reader may have supplied a fixed layout directly.
                if (Session.layoutTable().findLayout(Type) != nullptr)
                {
                    return QueryOutcome::Success;
                }

                const hir::SemType& Info = Session.typeTable().get(Type);
                const target::TargetContext& Target = Session.target();
                const std::uint64_t PtrSize = Target.pointerByteWidth();
                const std::uint64_t PtrAlign = Target.pointerAlignment();
                const std::uint64_t SizeLimit = (std::uint64_t{1} << (static_cast<unsigned>(Target.pointerWidth()) - 1U)) - 1U;
                const auto TooLarge = [&]() -> QueryOutcome
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaObjectSizeExceedsIsizeMax>(TriggerSource, TriggerSpan, {}, ">" + std::to_string(SizeLimit), sema::formatTypeName(Session, Type)));
                    return QueryOutcome::Failure;
                };
                const auto Align = [SizeLimit](std::uint64_t& Offset, std::uint64_t Alignment)
                {
                    if (Alignment == 0U || Alignment > SizeLimit)
                    {
                        return false;
                    }
                    const auto Padding = (Alignment - Offset % Alignment) % Alignment;
                    if (Padding > SizeLimit - Offset)
                    {
                        return false;
                    }
                    Offset += Padding;
                    return true;
                };

                hir::TypeLayout Layout;
                Layout.Type = Type;

                if (const std::optional<std::uint64_t> PrimSize = hir::primitiveByteSize(Info, Target); PrimSize.has_value())
                {
                    Layout.ByteSize = *PrimSize;
                    switch (Info.Kind)
                    {
                    case hir::SemTypeKind::Bool:
                        Layout.ByteAlign = 1U;
                        break;
                    case hir::SemTypeKind::Char:
                        Layout.ByteAlign = Target.integerAlignment(32U);
                        break;
                    case hir::SemTypeKind::Int:
                    case hir::SemTypeKind::UInt:
                        Layout.ByteAlign = Target.integerAlignment(Info.BitWidth);
                        break;
                    case hir::SemTypeKind::Float32:
                        Layout.ByteAlign = Target.floatAlignment(32U);
                        break;
                    case hir::SemTypeKind::Float64:
                        Layout.ByteAlign = Target.floatAlignment(64U);
                        break;
                    default:
                        Layout.ByteAlign = PtrAlign;
                        break;
                    }
                }
                else
                {
                    switch (Info.Kind)
                    {
                    case hir::SemTypeKind::String:
                    case hir::SemTypeKind::Slice:
                    case hir::SemTypeKind::Function:
                        Layout.ByteSize = PtrSize * 2U;
                        Layout.ByteAlign = PtrAlign;
                        break;
                    case hir::SemTypeKind::Array:
                        {
                            const hir::TypeLayout* Elem = computeLayout(Info.ElementType, TriggerSource, TriggerSpan);
                            if (Elem == nullptr)
                            {
                                return QueryOutcome::Failure;
                            }
                            Layout.ByteAlign = Elem->ByteAlign;
                            Layout.RequiredAlign = Elem->RequiredAlign;
                            if (Info.ArrayCount != 0U && Elem->ByteSize > SizeLimit / Info.ArrayCount)
                            {
                                return TooLarge();
                            }
                            Layout.ByteSize = Elem->ByteSize * Info.ArrayCount;
                            break;
                        }
                    case hir::SemTypeKind::Tuple:
                        {
                            std::uint64_t Offset = 0U;
                            std::uint64_t MaxAlign = 1U;
                            std::uint64_t MaxRequiredAlign = 1U;
                            for (const hir::TypeId ElemType : Info.TupleElements)
                            {
                                const hir::TypeLayout* Elem = computeLayout(ElemType, TriggerSource, TriggerSpan);
                                if (Elem == nullptr)
                                {
                                    return QueryOutcome::Failure;
                                }
                                MaxAlign = std::max(MaxAlign, Elem->ByteAlign);
                                MaxRequiredAlign = std::max(MaxRequiredAlign, Elem->RequiredAlign);
                                if (!Align(Offset, Elem->ByteAlign) || Elem->ByteSize > SizeLimit - Offset)
                                {
                                    return TooLarge();
                                }
                                Offset += Elem->ByteSize;
                            }
                            Layout.ByteAlign = MaxAlign;
                            Layout.RequiredAlign = MaxRequiredAlign;
                            if (!Align(Offset, MaxAlign))
                            {
                                return TooLarge();
                            }
                            Layout.ByteSize = Offset;
                            break;
                        }
                    default:
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnavailableTypeLayout>(TriggerSource, TriggerSpan, {}, sema::formatTypeName(Session, Type)));
                        return QueryOutcome::Failure;
                    }
                }

                Session.storeComputedLayout(Layout);
                return QueryOutcome::Success;
            },
            []() -> const hir::TypeLayout*
            {
                return nullptr;
            });
    }
} // namespace ink::sema
