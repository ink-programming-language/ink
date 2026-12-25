#include "ink/sema/check/switch_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <algorithm>
#include <limits>
#include <string>
#include <unordered_set>

namespace ink::sema
{
    namespace
    {
        struct IntInterval
        {
                bool IsSigned = false;
                std::int64_t SignedLo = 0;
                std::int64_t SignedHi = 0;
                std::uint64_t UnsignedLo = 0;
                std::uint64_t UnsignedHi = 0;
                core::SourceRange Span;
        };

        std::uint64_t nextCharScalar(std::uint64_t Value) noexcept
        {
            return Value == 0xD7FFU ? 0xE000U : Value + 1U;
        }

        std::uint64_t prevCharScalar(std::uint64_t Value) noexcept
        {
            return Value == 0xE000U ? 0xD7FFU : Value - 1U;
        }

        template <typename BoundT, typename MakeConstFn, typename StepBackFn>
        bool normalizeClosedRange(SemaSession& Session, core::SourceId Source, core::SourceRange RangeSpan, bool Inclusive, BoundT Lo, BoundT& Hi, hir::ConstValId& EffectiveHiId, MakeConstFn&& MakeConst, StepBackFn&& StepBack)
        {
            if (Inclusive ? (Lo > Hi) : (Lo >= Hi))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, RangeSpan, {}));
                return false;
            }
            if (!Inclusive)
            {
                Hi = StepBack(Hi);
                EffectiveHiId = MakeConst(Hi);
            }
            return true;
        }

        template <typename MemberLo, typename MemberHi, typename BoundT, typename SuccessorFn>
        bool scanIntervalCoverage(SemaSession& Session, core::SourceId Source, std::vector<IntInterval>& Intervals, MemberLo Lo, MemberHi Hi, BoundT DomainMin, BoundT DomainMax, SuccessorFn&& Successor, bool& AllOk)
        {
            std::sort(Intervals.begin(), Intervals.end(), [=](const IntInterval& A, const IntInterval& B)
                      {
                          return A.*Lo != B.*Lo ? A.*Lo < B.*Lo : A.*Hi < B.*Hi;
                      });
            const IntInterval* Furthest = &Intervals.front();
            bool Contiguous = Furthest->*Lo == DomainMin;
            for (std::size_t I = 1U; I < Intervals.size(); ++I)
            {
                const IntInterval& Interval = Intervals[I];
                const auto Covered = Furthest->*Hi;
                if (Interval.*Lo <= Covered)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, Interval.Span, {}));
                    AllOk = false;
                }
                else if (Covered < DomainMax && Interval.*Lo > Successor(Covered))
                {
                    Contiguous = false;
                }
                if (Interval.*Hi > Covered)
                {
                    Furthest = &Interval;
                }
            }
            return Contiguous && Furthest->*Hi == DomainMax;
        }
    } // namespace

    SwitchChecker::SwitchChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    CheckedSwitchResult SwitchChecker::checkSwitchArms(hir::TypeId ScrutineeType, std::span<const frontend::ast::SwitchArm> Arms, core::SourceId Source, core::SourceRange SwitchSpan, const CaseConstEvalCallback& EvalConst) const
    {
        CheckedSwitchResult Result;
        if (!ScrutineeType.valid() || ScrutineeType == Session.typeTable().builtinError())
        {
            return Result;
        }

        const hir::SemType& Info = Session.typeTable().get(ScrutineeType);
        const bool IsSignedInt = hir::isSignedIntegerType(Info);
        const bool IsUnsignedInt = hir::isUnsignedIntegerType(Info);
        const bool IsChar = Info.Kind == hir::SemTypeKind::Char;
        const bool IsBool = Info.Kind == hir::SemTypeKind::Bool;
        const bool IsString = Info.Kind == hir::SemTypeKind::String;

        if (!IsSignedInt && !IsUnsignedInt && !IsChar && !IsBool && !IsString)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchConditionTypeInvalid>(Source, SwitchSpan, {}, sema::formatTypeName(Session, ScrutineeType)));
            return Result;
        }

        Result.IsStringSwitch = IsString;
        Result.ArmPatterns.resize(Arms.size());

        bool AllOk = true;
        std::vector<IntInterval> Intervals;
        std::unordered_set<std::string> SeenStrings;
        bool SeenFalse = false;
        bool SeenTrue = false;

        const ComptimeValueKind OrderedValKind = IsSignedInt ? ComptimeValueKind::SignedInt : (IsChar ? ComptimeValueKind::Char : ComptimeValueKind::UnsignedInt);
        const std::uint32_t IntBits = (IsSignedInt || IsUnsignedInt) ? hir::integerBitWidth(Info, Session.target()) : 0U;

        const auto CheckRangeItem = [&](std::size_t ArmIdx, const frontend::ast::RangeExpr& Range)
        {
            const core::SourceRange Span = Range.getSourceRange();
            if (IsBool || IsString)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchConditionTypeInvalid>(Source, Span, {}, sema::formatTypeName(Session, ScrutineeType)));
                AllOk = false;
                return;
            }
            if (Range.Start == nullptr || Range.End == nullptr)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, Span, {}));
                AllOk = false;
                return;
            }
            const auto LoId = EvalConst(Range.Start, ScrutineeType);
            const auto HiId = EvalConst(Range.End, ScrutineeType);
            if (!LoId.has_value() || !HiId.has_value())
            {
                AllOk = false;
                return;
            }
            const ComptimeValue& LoVal = Session.constValPool().get(*LoId);
            const ComptimeValue& HiVal = Session.constValPool().get(*HiId);
            if (LoVal.Kind != OrderedValKind || HiVal.Kind != OrderedValKind)
            {
                AllOk = false;
                return;
            }

            IntInterval Interval;
            Interval.IsSigned = IsSignedInt;
            Interval.Span = Span;
            hir::ConstValId EffectiveHiId = *HiId;

            if (IsSignedInt)
            {
                const std::int64_t Lo = LoVal.intValue().tryGetInt64().value_or(0);
                std::int64_t Hi = HiVal.intValue().tryGetInt64().value_or(0);
                const bool Valid = normalizeClosedRange(
                    Session,
                    Source,
                    Span,
                    Range.Inclusive,
                    Lo,
                    Hi,
                    EffectiveHiId,
                    [&](std::int64_t V)
                    {
                        return Session.constValPool().intern(ComptimeValue::makeSignedInt(ScrutineeType, *core::IntegerBits::fromSigned(IntBits, V)));
                    },
                    [](std::int64_t V) noexcept
                    {
                        return V - 1;
                    });
                if (!Valid)
                {
                    AllOk = false;
                    return;
                }
                Interval.SignedLo = Lo;
                Interval.SignedHi = Hi;
            }
            else
            {
                const std::uint64_t Lo = IsChar ? static_cast<std::uint64_t>(LoVal.charValue()) : LoVal.intValue().tryGetUInt64().value_or(0U);
                std::uint64_t Hi = IsChar ? static_cast<std::uint64_t>(HiVal.charValue()) : HiVal.intValue().tryGetUInt64().value_or(0U);
                const bool Valid = normalizeClosedRange(
                    Session,
                    Source,
                    Span,
                    Range.Inclusive,
                    Lo,
                    Hi,
                    EffectiveHiId,
                    [&](std::uint64_t V)
                    {
                        if (IsChar)
                        {
                            return Session.constValPool().intern(ComptimeValue::makeChar(ScrutineeType, static_cast<char32_t>(V)));
                        }
                        return Session.constValPool().intern(ComptimeValue::makeUnsignedInt(ScrutineeType, *core::IntegerBits::fromUnsigned(IntBits, V)));
                    },
                    [IsChar](std::uint64_t V) noexcept
                    {
                        return IsChar ? prevCharScalar(V) : V - 1U;
                    });
                if (!Valid)
                {
                    AllOk = false;
                    return;
                }
                Interval.UnsignedLo = Lo;
                Interval.UnsignedHi = Hi;
            }

            Intervals.push_back(Interval);
            Result.ArmPatterns[ArmIdx].push_back(hir::HirSwitchPattern{hir::SwitchPatternKind::ClosedRange, *LoId, EffectiveHiId});
        };

        const auto CheckSingleItem = [&](std::size_t ArmIdx, const frontend::ast::Expr& ItemExpr)
        {
            const auto ValId = EvalConst(&ItemExpr, ScrutineeType);
            if (!ValId.has_value())
            {
                AllOk = false;
                return;
            }
            const ComptimeValue& Val = Session.constValPool().get(*ValId);
            if (IsBool)
            {
                if (Val.Kind != ComptimeValueKind::Bool)
                {
                    AllOk = false;
                    return;
                }
                bool& Flag = Val.boolValue() ? SeenTrue : SeenFalse;
                if (Flag)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, ItemExpr.getSourceRange(), {}));
                    AllOk = false;
                    return;
                }
                Flag = true;
            }
            else if (IsString)
            {
                if (Val.Kind != ComptimeValueKind::String)
                {
                    AllOk = false;
                    return;
                }
                if (!SeenStrings.insert(Val.stringValue()).second)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, ItemExpr.getSourceRange(), {}));
                    AllOk = false;
                    return;
                }
            }
            else
            {
                if (Val.Kind != OrderedValKind)
                {
                    AllOk = false;
                    return;
                }
                IntInterval Interval;
                Interval.IsSigned = IsSignedInt;
                Interval.Span = ItemExpr.getSourceRange();
                if (IsSignedInt)
                {
                    const std::int64_t V = Val.intValue().tryGetInt64().value_or(0);
                    Interval.SignedLo = V;
                    Interval.SignedHi = V;
                }
                else
                {
                    const std::uint64_t V = IsChar ? static_cast<std::uint64_t>(Val.charValue()) : Val.intValue().tryGetUInt64().value_or(0U);
                    Interval.UnsignedLo = V;
                    Interval.UnsignedHi = V;
                }
                Intervals.push_back(Interval);
            }
            Result.ArmPatterns[ArmIdx].push_back(hir::HirSwitchPattern{hir::SwitchPatternKind::SingleValue, *ValId, {}});
        };

        for (std::size_t ArmIdx = 0; ArmIdx < Arms.size(); ++ArmIdx)
        {
            const frontend::ast::SwitchArm& Arm = Arms[ArmIdx];
            if (Arm.IsDefault)
            {
                if (Result.DefaultArmIndex.has_value())
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchDuplicateDefault>(Source, Arm.Span, {}));
                    AllOk = false;
                }
                else
                {
                    Result.DefaultArmIndex = ArmIdx;
                }
                continue;
            }

            for (const frontend::ast::Expr* ItemExpr : Arm.CaseItems)
            {
                if (ItemExpr == nullptr)
                {
                    continue;
                }
                if (ItemExpr->getKind() == frontend::ast::ExprKind::Range)
                {
                    CheckRangeItem(ArmIdx, *frontend::ast::cast<frontend::ast::RangeExpr>(ItemExpr));
                }
                else
                {
                    CheckSingleItem(ArmIdx, *ItemExpr);
                }
            }
        }

        if (IsBool)
        {
            Result.CasesCoverFullDomain = SeenFalse && SeenTrue;
        }
        else if (!IsString && !Intervals.empty())
        {
            if (IsSignedInt)
            {
                const std::int64_t DomainMin = IntBits == 64U ? std::numeric_limits<std::int64_t>::min() : -(std::int64_t{1} << (IntBits - 1U));
                const std::int64_t DomainMax = IntBits == 64U ? std::numeric_limits<std::int64_t>::max() : ((std::int64_t{1} << (IntBits - 1U)) - 1);
                Result.CasesCoverFullDomain = scanIntervalCoverage(
                    Session,
                    Source,
                    Intervals,
                    &IntInterval::SignedLo,
                    &IntInterval::SignedHi,
                    DomainMin,
                    DomainMax,
                    [](std::int64_t Value) noexcept
                    {
                        return Value + 1;
                    },
                    AllOk);
            }
            else
            {
                const std::uint64_t DomainMax = IsChar ? 0x10FFFFU : (IntBits == 64U ? std::numeric_limits<std::uint64_t>::max() : ((std::uint64_t{1} << IntBits) - 1U));
                Result.CasesCoverFullDomain = scanIntervalCoverage(
                    Session,
                    Source,
                    Intervals,
                    &IntInterval::UnsignedLo,
                    &IntInterval::UnsignedHi,
                    std::uint64_t{0},
                    DomainMax,
                    [IsChar](std::uint64_t Value) noexcept
                    {
                        return IsChar ? nextCharScalar(Value) : Value + 1U;
                    },
                    AllOk);
            }
        }

        if (Result.CasesCoverFullDomain && Result.DefaultArmIndex.has_value())
        {
            static_cast<void>(Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnUnreachableDefault>(Source, Arms[*Result.DefaultArmIndex].Span, {}));
        }

        Result.Succeeded = AllOk;
        return Result;
    }
} // namespace ink::sema
