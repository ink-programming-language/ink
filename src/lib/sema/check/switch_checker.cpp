#include "ink/sema/check/switch_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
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
            return Value + 1U == core::FirstSurrogate ? core::LastSurrogate + 1U : Value + 1U;
        }

        std::uint64_t prevCharScalar(std::uint64_t Value) noexcept
        {
            return Value - 1U == core::LastSurrogate ? core::FirstSurrogate - 1U : Value - 1U;
        }

        template <typename BoundT, typename MakeConstFn, typename StepBackFn>
        bool normalizeClosedRange(SemaSession& Session, core::SourceId Source, core::SourceRange RangeSpan, bool Inclusive, BoundT Lo, BoundT& Hi, hir::ConstValId& EffectiveHiId, MakeConstFn&& MakeConst, StepBackFn&& StepBack)
        {
            if (Inclusive ? (Lo > Hi) : (Lo >= Hi))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, RangeSpan);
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
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, Interval.Span);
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
        INK_RETURN_IF(!ScrutineeType.valid() || ScrutineeType == Session.typeTable().builtinError(), Result);

        const hir::SemType& Info = Session.typeTable().get(ScrutineeType);
        const bool IsSignedInt = hir::isSignedIntegerType(Info);
        const bool IsUnsignedInt = hir::isUnsignedIntegerType(Info);
        const bool IsChar = Info.Kind == hir::SemTypeKind::Char;
        const bool IsBool = Info.Kind == hir::SemTypeKind::Bool;
        const bool IsString = Info.Kind == hir::SemTypeKind::String;
        const auto* Nominal = Session.layoutTable().findNominalInfo(ScrutineeType);
        const bool IsEnum = Nominal && Nominal->EnumTagType.valid();
        if (IsEnum)
        {
            Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, ScrutineeType), Source, SwitchSpan);
        }

        if (!IsSignedInt && !IsUnsignedInt && !IsChar && !IsBool && !IsString && !IsEnum)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchConditionTypeInvalid>(Source, SwitchSpan, sema::formatTypeName(Session, ScrutineeType));
            return Result;
        }

        Result.IsStringSwitch = IsString;
        Result.ArmPatterns.resize(Arms.size());

        bool AllOk = true;
        std::vector<IntInterval> Intervals;
        std::unordered_set<std::string> SeenStrings;
        std::unordered_set<std::uint64_t> SeenVariants;
        bool SeenFalse = false;
        bool SeenTrue = false;

        const ComptimeValueKind OrderedValKind = IsSignedInt ? ComptimeValueKind::SignedInt : (IsChar ? ComptimeValueKind::Char : ComptimeValueKind::UnsignedInt);
        const std::uint32_t IntBits = (IsSignedInt || IsUnsignedInt) ? hir::integerBitWidth(Info, Session.target()) : 0U;

        const auto CheckRangeItem = [&](std::size_t ArmIdx, const frontend::ast::RangeExpr& Range)
        {
            const core::SourceRange Span = Range.getSourceRange();
            if (IsBool || IsString || IsEnum)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchConditionTypeInvalid>(Source, Span, sema::formatTypeName(Session, ScrutineeType));
                AllOk = false;
                return;
            }
            if (Range.Start == nullptr || Range.End == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, Span);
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
                const auto InternBound = [&](std::int64_t V)
                {
                    return Session.constValPool().intern(ComptimeValue::makeSignedInt(ScrutineeType, *core::IntegerBits::fromSigned(IntBits, V)));
                };
                const auto PreviousValue = [](std::int64_t V) noexcept
                {
                    return V - 1;
                };
                const bool Valid = normalizeClosedRange(Session, Source, Span, Range.Inclusive, Lo, Hi, EffectiveHiId, InternBound, PreviousValue);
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
                const auto InternBound = [&](std::uint64_t V)
                {
                    INK_RETURN_IF(IsChar, Session.constValPool().intern(ComptimeValue::makeChar(ScrutineeType, static_cast<char32_t>(V))));
                    return Session.constValPool().intern(ComptimeValue::makeUnsignedInt(ScrutineeType, *core::IntegerBits::fromUnsigned(IntBits, V)));
                };
                const auto PreviousValue = [IsChar](std::uint64_t V) noexcept
                {
                    return IsChar ? prevCharScalar(V) : V - 1U;
                };
                const bool Valid = normalizeClosedRange(Session, Source, Span, Range.Inclusive, Lo, Hi, EffectiveHiId, InternBound, PreviousValue);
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
            if (IsEnum)
            {
                // Use the declared-width bit pattern, including for negative
                // discriminants. Two case constants can denote the same variant.
                if (!SeenVariants.insert(*Val.intValue().tryGetUInt64()).second)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, ItemExpr.getSourceRange());
                    AllOk = false;
                    return;
                }
            }
            else if (IsBool)
            {
                if (Val.Kind != ComptimeValueKind::Bool)
                {
                    AllOk = false;
                    return;
                }
                bool& Flag = Val.boolValue() ? SeenTrue : SeenFalse;
                if (Flag)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, ItemExpr.getSourceRange());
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
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, ItemExpr.getSourceRange());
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
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchDuplicateDefault>(Source, Arm.Span);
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
                while (const auto* Paren = frontend::ast::dynCast<frontend::ast::ParenExpr>(ItemExpr))
                {
                    ItemExpr = Paren->Inner;
                }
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

        if (IsEnum)
        {
            const auto Missing = std::ranges::find_if(Nominal->EnumVariants, [&](const hir::EnumVariantMeta& Variant)
                                                      {
                                                          return !SeenVariants.contains(Variant.DiscriminantBits);
                                                      });
            Result.CasesCoverFullDomain = Missing == Nominal->EnumVariants.end();
            if (AllOk && !Result.CasesCoverFullDomain && !Result.DefaultArmIndex)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSwitchEnumNotExhaustive>(Source, SwitchSpan, formatTypeName(Session, ScrutineeType), core::NamePool::instance().text(Missing->Name));
                AllOk = false;
            }
        }
        else if (IsBool)
        {
            Result.CasesCoverFullDomain = SeenFalse && SeenTrue;
        }
        else if (!IsString && !Intervals.empty())
        {
            using Limits = std::numeric_limits<std::uint64_t>;
            const std::uint64_t UnsignedMax = IsChar ? core::MaxUnicodeScalar : Limits::max() >> (Limits::digits - IntBits);
            if (IsSignedInt)
            {
                const auto DomainMax = static_cast<std::int64_t>(UnsignedMax >> 1U);
                const auto DomainMin = -DomainMax - 1;
                const auto NextValue = [](std::int64_t Value) noexcept
                {
                    return Value + 1;
                };
                Result.CasesCoverFullDomain = scanIntervalCoverage(Session, Source, Intervals, &IntInterval::SignedLo, &IntInterval::SignedHi, DomainMin, DomainMax, NextValue, AllOk);
            }
            else
            {
                const auto NextValue = [IsChar](std::uint64_t Value) noexcept
                {
                    return IsChar ? nextCharScalar(Value) : Value + 1U;
                };
                Result.CasesCoverFullDomain = scanIntervalCoverage(Session, Source, Intervals, &IntInterval::UnsignedLo, &IntInterval::UnsignedHi, std::uint64_t{0}, UnsignedMax, NextValue, AllOk);
            }
        }

        if (Result.CasesCoverFullDomain && Result.DefaultArmIndex.has_value())
        {
            Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnUnreachableDefault>(Source, Arms[*Result.DefaultArmIndex].Span);
        }

        Result.Succeeded = AllOk;
        return Result;
    }
} // namespace ink::sema
