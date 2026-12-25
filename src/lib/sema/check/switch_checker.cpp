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
            if (Value == 0xD7FFU)
            {
                return 0xE000U;
            }
            return Value + 1U;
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
            const std::string TypeName = sema::formatTypeName(Session, ScrutineeType);
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchConditionTypeInvalid>(Source, SwitchSpan, {}, TypeName));
            return Result;
        }

        Result.IsStringSwitch = IsString;
        Result.ArmPatterns.resize(Arms.size());

        bool AllOk = true;
        std::vector<IntInterval> Intervals;
        std::unordered_set<std::string> SeenStrings;
        bool SeenFalse = false;
        bool SeenTrue = false;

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
                    if (IsBool || IsString)
                    {
                        const std::string TypeName = sema::formatTypeName(Session, ScrutineeType);
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchConditionTypeInvalid>(Source, ItemExpr->getSourceRange(), {}, TypeName));
                        AllOk = false;
                        continue;
                    }
                    const auto* Range = frontend::ast::cast<frontend::ast::RangeExpr>(ItemExpr);
                    if (Range->Start == nullptr || Range->End == nullptr)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, ItemExpr->getSourceRange(), {}));
                        AllOk = false;
                        continue;
                    }
                    const auto LoId = EvalConst(Range->Start, ScrutineeType);
                    const auto HiId = EvalConst(Range->End, ScrutineeType);
                    if (!LoId.has_value() || !HiId.has_value())
                    {
                        AllOk = false;
                        continue;
                    }
                    const ComptimeValue& LoVal = Session.constValPool().get(*LoId);
                    const ComptimeValue& HiVal = Session.constValPool().get(*HiId);
                    const ComptimeValueKind ExpectedValKind = IsSignedInt ? ComptimeValueKind::SignedInt : (IsChar ? ComptimeValueKind::Char : ComptimeValueKind::UnsignedInt);
                    if (LoVal.Kind != ExpectedValKind || HiVal.Kind != ExpectedValKind)
                    {
                        AllOk = false;
                        continue;
                    }

                    IntInterval Interval;
                    Interval.IsSigned = IsSignedInt;
                    Interval.Span = ItemExpr->getSourceRange();
                    hir::ConstValId EffectiveHiId = *HiId;

                    if (IsSignedInt)
                    {
                        const std::int64_t Lo = LoVal.intValue().tryGetInt64().value_or(0);
                        std::int64_t Hi = HiVal.intValue().tryGetInt64().value_or(0);
                        if (!Range->Inclusive)
                        {
                            if (Lo >= Hi)
                            {
                                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, ItemExpr->getSourceRange(), {}));
                                AllOk = false;
                                continue;
                            }
                            Hi -= 1;
                            const std::uint32_t Bits = hir::integerBitWidth(Info, Session.target());
                            EffectiveHiId = Session.constValPool().intern(ComptimeValue::makeSignedInt(ScrutineeType, *core::IntegerBits::fromSigned(Bits, Hi)));
                        }
                        else if (Lo > Hi)
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, ItemExpr->getSourceRange(), {}));
                            AllOk = false;
                            continue;
                        }
                        Interval.SignedLo = Lo;
                        Interval.SignedHi = Hi;
                    }
                    else
                    {
                        const std::uint64_t Lo = IsChar ? static_cast<std::uint64_t>(LoVal.charValue()) : LoVal.intValue().tryGetUInt64().value_or(0U);
                        std::uint64_t Hi = IsChar ? static_cast<std::uint64_t>(HiVal.charValue()) : HiVal.intValue().tryGetUInt64().value_or(0U);
                        if (!Range->Inclusive)
                        {
                            if (Lo >= Hi)
                            {
                                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, ItemExpr->getSourceRange(), {}));
                                AllOk = false;
                                continue;
                            }
                            if (IsChar && Hi == 0xE000U)
                            {
                                Hi = 0xD7FFU;
                            }
                            else
                            {
                                Hi -= 1U;
                            }
                            if (IsChar)
                            {
                                EffectiveHiId = Session.constValPool().intern(ComptimeValue::makeChar(ScrutineeType, static_cast<char32_t>(Hi)));
                            }
                            else
                            {
                                const std::uint32_t Bits = hir::integerBitWidth(Info, Session.target());
                                EffectiveHiId = Session.constValPool().intern(ComptimeValue::makeUnsignedInt(ScrutineeType, *core::IntegerBits::fromUnsigned(Bits, Hi)));
                            }
                        }
                        else if (Lo > Hi)
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchEmptyRangePattern>(Source, ItemExpr->getSourceRange(), {}));
                            AllOk = false;
                            continue;
                        }
                        Interval.UnsignedLo = Lo;
                        Interval.UnsignedHi = Hi;
                    }

                    Intervals.push_back(Interval);
                    Result.ArmPatterns[ArmIdx].push_back(hir::HirSwitchPattern{hir::SwitchPatternKind::ClosedRange, *LoId, EffectiveHiId});
                }
                else
                {
                    const auto ValId = EvalConst(ItemExpr, ScrutineeType);
                    if (!ValId.has_value())
                    {
                        AllOk = false;
                        continue;
                    }
                    const ComptimeValue& Val = Session.constValPool().get(*ValId);
                    if (IsBool)
                    {
                        if (Val.Kind != ComptimeValueKind::Bool)
                        {
                            AllOk = false;
                            continue;
                        }
                        bool& Flag = Val.boolValue() ? SeenTrue : SeenFalse;
                        if (Flag)
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, ItemExpr->getSourceRange(), {}));
                            AllOk = false;
                            continue;
                        }
                        Flag = true;
                    }
                    else if (IsString)
                    {
                        if (Val.Kind != ComptimeValueKind::String)
                        {
                            AllOk = false;
                            continue;
                        }
                        if (!SeenStrings.insert(Val.stringValue()).second)
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern>(Source, ItemExpr->getSourceRange(), {}));
                            AllOk = false;
                            continue;
                        }
                    }
                    else
                    {
                        const ComptimeValueKind ExpectedValKind = IsSignedInt ? ComptimeValueKind::SignedInt : (IsChar ? ComptimeValueKind::Char : ComptimeValueKind::UnsignedInt);
                        if (Val.Kind != ExpectedValKind)
                        {
                            AllOk = false;
                            continue;
                        }
                        IntInterval Interval;
                        Interval.IsSigned = IsSignedInt;
                        Interval.Span = ItemExpr->getSourceRange();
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
                }
            }
        }

        // Check duplicate/overlapping intervals and full domain coverage.
        if (IsBool)
        {
            Result.CasesCoverFullDomain = SeenFalse && SeenTrue;
        }
        else if (!IsString && !Intervals.empty())
        {
            const auto Scan = [&](auto Lo, auto Hi, auto DomainMin, auto DomainMax, auto Successor)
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
            };
            if (IsSignedInt)
            {
                const std::uint32_t Bits = hir::integerBitWidth(Info, Session.target());
                const std::int64_t DomainMin = Bits == 64U ? std::numeric_limits<std::int64_t>::min() : -(std::int64_t{1} << (Bits - 1U));
                const std::int64_t DomainMax = Bits == 64U ? std::numeric_limits<std::int64_t>::max() : ((std::int64_t{1} << (Bits - 1U)) - 1);
                Result.CasesCoverFullDomain = Scan(&IntInterval::SignedLo, &IntInterval::SignedHi, DomainMin, DomainMax, [](std::int64_t Value)
                                                   {
                                                       return Value + 1;
                                                   });
            }
            else
            {
                const std::uint32_t Bits = hir::integerBitWidth(Info, Session.target());
                const std::uint64_t DomainMax = IsChar ? 0x10FFFFU : (Bits == 64U ? std::numeric_limits<std::uint64_t>::max() : ((std::uint64_t{1} << Bits) - 1U));
                Result.CasesCoverFullDomain = Scan(&IntInterval::UnsignedLo, &IntInterval::UnsignedHi, std::uint64_t{0}, DomainMax, [IsChar](std::uint64_t Value)
                                                   {
                                                       return IsChar ? nextCharScalar(Value) : Value + 1U;
                                                   });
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
