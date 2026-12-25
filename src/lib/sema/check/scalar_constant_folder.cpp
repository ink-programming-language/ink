#include "scalar_constant_folder.h"

#include "ink/core/numeric/integer_bits.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/session/sema_session.h"

#include <bit>
#include <cmath>
#include <compare>
#include <limits>
#include <utility>

namespace ink::sema
{
    namespace
    {
        std::optional<core::IntegerBits> saturatingInteger(double Value, std::uint32_t Width, bool Signed)
        {
            constexpr std::uint32_t MaxWidth = std::numeric_limits<std::uint64_t>::digits;
            if (!Width || Width > MaxWidth)
            {
                return std::nullopt;
            }
            if (std::isnan(Value))
            {
                Value = 0;
            }

            // Powers of two are exact even when the largest integer rounds up in binary64.
            const auto MagnitudeBits = Signed ? Width - 1U : Width;
            const double Limit = std::ldexp(1.0, static_cast<int>(MagnitudeBits));
            const auto Max = MagnitudeBits == 0U ? 0U : std::numeric_limits<std::uint64_t>::max() >> (MaxWidth - MagnitudeBits);
            if (Value >= Limit)
            {
                return core::IntegerBits::fromUnsigned(Width, Max);
            }
            if (Signed)
            {
                const auto Min = -static_cast<std::int64_t>(Max) - 1;
                return core::IntegerBits::fromSigned(Width, Value <= -Limit ? Min : static_cast<std::int64_t>(Value));
            }
            return core::IntegerBits::fromUnsigned(Width, Value <= 0.0 ? 0U : static_cast<std::uint64_t>(Value));
        }
    } // namespace

    hir::ConstValId canonicalizeFloatForRuntime(SemaSession& Session, hir::ConstValId ValId)
    {
        if (!ValId.valid() || ValId.Index >= Session.constValPool().size())
        {
            return ValId;
        }
        auto& Pool = Session.constValPool();
        const ComptimeValue& Val = Pool.get(ValId);
        if (Val.Kind == ComptimeValueKind::Float32 && std::isnan(Val.float32Value()))
        {
            constexpr std::uint32_t CanonicalQNaN32 = 0x7FC00000U;
            return Pool.intern(ComptimeValue::makeFloat32(Val.Type, std::bit_cast<float>(CanonicalQNaN32)));
        }
        if (Val.Kind == ComptimeValueKind::Float64 && std::isnan(Val.float64Value()))
        {
            constexpr std::uint64_t CanonicalQNaN64 = 0x7FF8000000000000ULL;
            return Pool.intern(ComptimeValue::makeFloat64(Val.Type, std::bit_cast<double>(CanonicalQNaN64)));
        }
        return ValId;
    }

    std::optional<hir::ConstValId> tryFoldUnaryConst(SemaSession& Session, hir::HirUnaryOpKind Op, hir::TypeId Type, hir::ConstValId OperandVal)
    {
        auto& Pool = Session.constValPool();
        const ComptimeValue& Val = Pool.get(OperandVal);
        const hir::SemType& Info = Session.typeTable().get(Type);

        if (Op == hir::HirUnaryOpKind::Plus)
        {
            return OperandVal;
        }
        if (Op == hir::HirUnaryOpKind::Negate)
        {
            if (hir::isSignedIntegerType(Info) && Val.Kind == ComptimeValueKind::SignedInt)
            {
                return Pool.intern(ComptimeValue::makeSignedInt(Type, Val.intValue().negated()));
            }
            if (Info.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32)
            {
                return Pool.intern(ComptimeValue::makeFloat32(Type, -Val.float32Value()));
            }
            if (Info.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64)
            {
                return Pool.intern(ComptimeValue::makeFloat64(Type, -Val.float64Value()));
            }
        }
        if (Op == hir::HirUnaryOpKind::BitNot)
        {
            if (hir::isSignedIntegerType(Info) && Val.Kind == ComptimeValueKind::SignedInt)
            {
                return Pool.intern(ComptimeValue::makeSignedInt(Type, Val.intValue().bitwiseNot()));
            }
            if (hir::isUnsignedIntegerType(Info) && Val.Kind == ComptimeValueKind::UnsignedInt)
            {
                return Pool.intern(ComptimeValue::makeUnsignedInt(Type, Val.intValue().bitwiseNot()));
            }
        }
        return std::nullopt;
    }

    std::optional<hir::ConstValId> foldBinaryValues(SemaSession& Session, frontend::ast::BinaryOpKind Op, hir::ConstValId LhsVal, hir::ConstValId RhsVal, hir::TypeId ResultType, core::SourceRange OpSpan, std::optional<ConstantTrap>& Trap)
    {
        auto& Pool = Session.constValPool();
        const ComptimeValue& L = Pool.get(LhsVal);
        const ComptimeValue& R = Pool.get(RhsVal);
        const hir::SemType& Info = Session.typeTable().get(L.Type);
        Trap.reset();

        const auto CompareOrd = [&](std::partial_ordering Ord) -> std::optional<hir::ConstValId>
        {
            const std::optional<bool> Res = evalOrdering(Op, Ord);
            return Res.has_value() ? std::optional{Pool.intern(ComptimeValue::makeBool(ResultType, *Res))} : std::nullopt;
        };

        if (hir::isIntegerType(Info))
        {
            const bool Signed = hir::isSignedIntegerType(Info);
            const ComptimeValueKind ExpectedLhsKind = Signed ? ComptimeValueKind::SignedInt : ComptimeValueKind::UnsignedInt;
            if (L.Kind != ExpectedLhsKind)
            {
                return std::nullopt;
            }
            auto MakeInt = [&](core::IntegerBits Bits) -> hir::ConstValId
            {
                return Pool.intern(Signed ? ComptimeValue::makeSignedInt(ResultType, std::move(Bits)) : ComptimeValue::makeUnsignedInt(ResultType, std::move(Bits)));
            };

            if (Op == frontend::ast::BinaryOpKind::ShiftLeft || Op == frontend::ast::BinaryOpKind::ShiftRight)
            {
                if (R.Kind != ComptimeValueKind::SignedInt && R.Kind != ComptimeValueKind::UnsignedInt)
                {
                    return std::nullopt;
                }
                if (R.Kind == ComptimeValueKind::SignedInt && R.intValue().isNegative())
                {
                    return std::nullopt;
                }
                const auto Amount = R.intValue().tryGetUInt64();
                if (!Amount.has_value())
                {
                    return std::nullopt;
                }
                if (Op == frontend::ast::BinaryOpKind::ShiftLeft)
                {
                    return MakeInt(L.intValue().shiftLeftWrapping(*Amount));
                }
                return MakeInt(Signed ? L.intValue().shiftRightArithmetic(*Amount) : L.intValue().shiftRightLogical(*Amount));
            }

            if (R.Kind != ExpectedLhsKind)
            {
                return std::nullopt;
            }
            if ((Op == frontend::ast::BinaryOpKind::Div || Op == frontend::ast::BinaryOpKind::Mod) && R.intValue().isZero())
            {
                Trap = ConstantTrap{hir::HirTrapKind::DivideByZero, OpSpan};
                return std::nullopt;
            }
            if (binaryOpDomain(Op) == BinaryOpDomain::Comparison)
            {
                const auto Ord = Signed ? L.intValue().compareSigned(R.intValue()) : L.intValue().compareUnsigned(R.intValue());
                return Ord.has_value() ? CompareOrd(*Ord) : std::nullopt;
            }

            std::optional<core::IntegerBits> Res;
            switch (Op)
            {
            case frontend::ast::BinaryOpKind::Add:
                Res = L.intValue().wrappingAdd(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::Sub:
                Res = L.intValue().wrappingSub(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::Mul:
                Res = L.intValue().wrappingMul(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::Div:
                Res = Signed ? L.intValue().wrappingDivSigned(R.intValue()) : L.intValue().wrappingDivUnsigned(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::Mod:
                Res = Signed ? L.intValue().wrappingRemSigned(R.intValue()) : L.intValue().wrappingRemUnsigned(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::BitAnd:
                Res = L.intValue().bitwiseAnd(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::BitOr:
                Res = L.intValue().bitwiseOr(R.intValue());
                break;
            case frontend::ast::BinaryOpKind::BitXor:
                Res = L.intValue().bitwiseXor(R.intValue());
                break;
            default:
                return std::nullopt;
            }
            return Res.has_value() ? std::optional{MakeInt(std::move(*Res))} : std::nullopt;
        }

        const auto FoldFloat = [&](auto LV, auto RV, auto MakeFloat) -> std::optional<hir::ConstValId>
        {
            if (binaryOpDomain(Op) == BinaryOpDomain::Comparison)
            {
                return CompareOrd(LV <=> RV);
            }
            switch (Op)
            {
            case frontend::ast::BinaryOpKind::Add:
                return Pool.intern(MakeFloat(ResultType, LV + RV));
            case frontend::ast::BinaryOpKind::Sub:
                return Pool.intern(MakeFloat(ResultType, LV - RV));
            case frontend::ast::BinaryOpKind::Mul:
                return Pool.intern(MakeFloat(ResultType, LV * RV));
            case frontend::ast::BinaryOpKind::Div:
                return Pool.intern(MakeFloat(ResultType, LV / RV));
            default:
                return std::nullopt;
            }
        };
        if (Info.Kind == hir::SemTypeKind::Float32 && L.Kind == ComptimeValueKind::Float32 && R.Kind == ComptimeValueKind::Float32)
        {
            return FoldFloat(L.float32Value(), R.float32Value(), ComptimeValue::makeFloat32);
        }
        if (Info.Kind == hir::SemTypeKind::Float64 && L.Kind == ComptimeValueKind::Float64 && R.Kind == ComptimeValueKind::Float64)
        {
            return FoldFloat(L.float64Value(), R.float64Value(), ComptimeValue::makeFloat64);
        }

        if (Info.Kind == hir::SemTypeKind::Bool && L.Kind == ComptimeValueKind::Bool && R.Kind == ComptimeValueKind::Bool)
        {
            if (Op == frontend::ast::BinaryOpKind::Equal)
            {
                return Pool.intern(ComptimeValue::makeBool(ResultType, L.boolValue() == R.boolValue()));
            }
            if (Op == frontend::ast::BinaryOpKind::NotEqual)
            {
                return Pool.intern(ComptimeValue::makeBool(ResultType, L.boolValue() != R.boolValue()));
            }
        }

        if (Info.Kind == hir::SemTypeKind::Char && L.Kind == ComptimeValueKind::Char && R.Kind == ComptimeValueKind::Char)
        {
            return CompareOrd(L.charValue() <=> R.charValue());
        }

        if ((Op == frontend::ast::BinaryOpKind::Equal || Op == frontend::ast::BinaryOpKind::NotEqual) && (Info.Kind == hir::SemTypeKind::Pointer || Info.Kind == hir::SemTypeKind::Function))
        {
            const auto Invert = [Op](bool Equal) noexcept
            {
                return Op == frontend::ast::BinaryOpKind::Equal ? Equal : !Equal;
            };
            if (L.Kind == ComptimeValueKind::NullPtr && R.Kind == ComptimeValueKind::NullPtr)
            {
                return Pool.intern(ComptimeValue::makeBool(ResultType, Invert(true)));
            }
            if ((L.Kind == ComptimeValueKind::NullPtr && (R.Kind == ComptimeValueKind::StaticGlobalAddr || R.Kind == ComptimeValueKind::FuncSym)) || (R.Kind == ComptimeValueKind::NullPtr && (L.Kind == ComptimeValueKind::StaticGlobalAddr || L.Kind == ComptimeValueKind::FuncSym)))
            {
                return Pool.intern(ComptimeValue::makeBool(ResultType, Invert(false)));
            }
            if (L.Kind == ComptimeValueKind::StaticGlobalAddr && R.Kind == ComptimeValueKind::StaticGlobalAddr)
            {
                const auto LA = L.globalAddrValue();
                const auto RA = R.globalAddrValue();
                return Pool.intern(ComptimeValue::makeBool(ResultType, Invert(LA.GlobalDef == RA.GlobalDef && LA.HostInstance == RA.HostInstance)));
            }
            if (L.Kind == ComptimeValueKind::FuncSym && R.Kind == ComptimeValueKind::FuncSym)
            {
                const auto LF = L.funcSymValue();
                const auto RF = R.funcSymValue();
                return Pool.intern(ComptimeValue::makeBool(ResultType, Invert(LF.FuncDef == RF.FuncDef && LF.InstanceKey == RF.InstanceKey)));
            }
        }

        return std::nullopt;
    }

    void foldBinaryConst(SemaSession& Session, frontend::ast::BinaryOpKind Op, const CheckedExprResult& Lhs, const CheckedExprResult& Rhs, core::SourceRange OpSpan, CheckedExprResult& Out)
    {
        // A runtime dependency on either side makes the initializer dynamic.
        // A trap from a foldable subexpression must then stay in the runtime HIR.
        if ((!Lhs.ConstValue && !Lhs.Trap) || (!Rhs.ConstValue && !Rhs.Trap))
        {
            return;
        }
        if (Lhs.Trap || Rhs.Trap)
        {
            Out.Trap = Lhs.Trap ? Lhs.Trap : Rhs.Trap;
            return;
        }
        Out.ConstValue = foldBinaryValues(Session, Op, *Lhs.ConstValue, *Rhs.ConstValue, Out.Type, OpSpan, Out.Trap);
    }

    std::optional<hir::ConstValId> tryFoldScalarCast(SemaSession& Session, hir::HirCastKind Cast, hir::TypeId SrcType, hir::TypeId DstType, hir::ConstValId ValId)
    {
        auto& Pool = Session.constValPool();
        const ComptimeValue& Val = Pool.get(ValId);
        const hir::SemType& Src = Session.typeTable().get(SrcType);
        const hir::SemType& Dst = Session.typeTable().get(DstType);
        const auto& Target = Session.target();

        auto MakeInt = [&](core::IntegerBits Bits) -> hir::ConstValId
        {
            return Pool.intern(hir::isSignedIntegerType(Dst) ? ComptimeValue::makeSignedInt(DstType, std::move(Bits)) : ComptimeValue::makeUnsignedInt(DstType, std::move(Bits)));
        };

        switch (Cast)
        {
        case hir::HirCastKind::IntExtendOrTrunc:
            {
                if (Val.Kind != ComptimeValueKind::SignedInt && Val.Kind != ComptimeValueKind::UnsignedInt)
                {
                    return std::nullopt;
                }
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                const std::uint32_t SrcBits = Val.intValue().bitWidth();
                std::optional<core::IntegerBits> Res;
                if (DstBits < SrcBits)
                {
                    Res = Val.intValue().truncate(DstBits);
                }
                else if (DstBits > SrcBits)
                {
                    Res = hir::isSignedIntegerType(Src) ? Val.intValue().signExtend(DstBits) : Val.intValue().zeroExtend(DstBits);
                }
                else
                {
                    Res = Val.intValue();
                }
                return Res.has_value() ? std::optional{MakeInt(std::move(*Res))} : std::nullopt;
            }
        case hir::HirCastKind::FloatExtendOrTrunc:
            if (Src.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32 && Dst.Kind == hir::SemTypeKind::Float64)
            {
                return Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(Val.float32Value())));
            }
            if (Src.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64 && Dst.Kind == hir::SemTypeKind::Float32)
            {
                return Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(Val.float64Value())));
            }
            return std::nullopt;
        case hir::HirCastKind::IntToFloat:
            if (Val.Kind == ComptimeValueKind::SignedInt)
            {
                const auto V = Val.intValue().tryGetInt64();
                if (!V.has_value())
                {
                    return std::nullopt;
                }
                return Dst.Kind == hir::SemTypeKind::Float32 ? Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(*V))) : Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(*V)));
            }
            if (Val.Kind == ComptimeValueKind::UnsignedInt)
            {
                const auto V = Val.intValue().tryGetUInt64();
                if (!V.has_value())
                {
                    return std::nullopt;
                }
                return Dst.Kind == hir::SemTypeKind::Float32 ? Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(*V))) : Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(*V)));
            }
            return std::nullopt;
        case hir::HirCastKind::FloatToIntSaturating:
            {
                double V = 0.0;
                if (Src.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32)
                {
                    V = static_cast<double>(Val.float32Value());
                }
                else if (Src.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64)
                {
                    V = Val.float64Value();
                }
                else
                {
                    return std::nullopt;
                }
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                const auto Bits = saturatingInteger(V, DstBits, hir::isSignedIntegerType(Dst));
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
        case hir::HirCastKind::BoolToInt:
            if (Val.Kind == ComptimeValueKind::Bool)
            {
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                const auto Bits = core::IntegerBits::fromUnsigned(DstBits, Val.boolValue() ? 1U : 0U);
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
            return std::nullopt;
        case hir::HirCastKind::CharToInt:
            if (Val.Kind == ComptimeValueKind::Char)
            {
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                const auto Bits = core::IntegerBits::fromUnsigned(DstBits, static_cast<std::uint64_t>(Val.charValue()));
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
            return std::nullopt;
        case hir::HirCastKind::U8ToChar:
            if (Val.Kind == ComptimeValueKind::UnsignedInt)
            {
                return Pool.intern(ComptimeValue::makeChar(DstType, static_cast<char32_t>(Val.intValue().tryGetUInt64().value_or(0U))));
            }
            return std::nullopt;
        case hir::HirCastKind::BitCast:
            if (SrcType == DstType)
            {
                return ValId;
            }
            if (Src.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32 && hir::isIntegerType(Dst) && hir::integerBitWidth(Dst, Target) == 32U)
            {
                const auto Raw = std::bit_cast<std::uint32_t>(Val.float32Value());
                const auto Bits = core::IntegerBits::fromUnsigned(32U, Raw);
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
            if (hir::isIntegerType(Src) && (Val.Kind == ComptimeValueKind::SignedInt || Val.Kind == ComptimeValueKind::UnsignedInt) && Val.intValue().bitWidth() == 32U && Dst.Kind == hir::SemTypeKind::Float32)
            {
                const auto Raw = static_cast<std::uint32_t>(Val.intValue().tryGetUInt64().value_or(0U));
                return Pool.intern(ComptimeValue::makeFloat32(DstType, std::bit_cast<float>(Raw)));
            }
            if (Src.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64 && hir::isIntegerType(Dst) && hir::integerBitWidth(Dst, Target) == 64U)
            {
                const auto Raw = std::bit_cast<std::uint64_t>(Val.float64Value());
                const auto Bits = core::IntegerBits::fromUnsigned(64U, Raw);
                return Bits.has_value() ? std::optional{MakeInt(*Bits)} : std::nullopt;
            }
            if (hir::isIntegerType(Src) && (Val.Kind == ComptimeValueKind::SignedInt || Val.Kind == ComptimeValueKind::UnsignedInt) && Val.intValue().bitWidth() == 64U && Dst.Kind == hir::SemTypeKind::Float64)
            {
                const auto Raw = Val.intValue().tryGetUInt64().value_or(0U);
                return Pool.intern(ComptimeValue::makeFloat64(DstType, std::bit_cast<double>(Raw)));
            }
            if (hir::isIntegerType(Src) && hir::isIntegerType(Dst) && (Val.Kind == ComptimeValueKind::SignedInt || Val.Kind == ComptimeValueKind::UnsignedInt) && Val.intValue().bitWidth() == hir::integerBitWidth(Dst, Target))
            {
                return MakeInt(Val.intValue());
            }
            return std::nullopt;
        case hir::HirCastKind::ImplicitAddConst:
        case hir::HirCastKind::ExplicitConstCast:
        case hir::HirCastKind::PtrBitCast:
            if (Val.Kind == ComptimeValueKind::StaticGlobalAddr && Dst.Kind == hir::SemTypeKind::Pointer)
            {
                const auto Addr = Val.globalAddrValue();
                return Pool.intern(ComptimeValue::makeGlobalAddr(DstType, Addr.GlobalDef, Addr.HostInstance));
            }
            if (Val.Kind == ComptimeValueKind::NullPtr && (Dst.Kind == hir::SemTypeKind::Pointer || Dst.Kind == hir::SemTypeKind::Function))
            {
                return Pool.intern(ComptimeValue::makeNullPtr(DstType));
            }
            if (Cast == hir::HirCastKind::PtrBitCast && Val.Kind == ComptimeValueKind::FuncSym && Dst.Kind == hir::SemTypeKind::Function)
            {
                const auto Sym = Val.funcSymValue();
                return Pool.intern(ComptimeValue::makeFuncSym(DstType, Sym.FuncDef, Sym.InstanceKey));
            }
            return std::nullopt;
        case hir::HirCastKind::FuncNameToFuncValue:
        case hir::HirCastKind::FuncPtrToFuncValue:
            if (Val.Kind == ComptimeValueKind::FuncSym)
            {
                const auto Sym = Val.funcSymValue();
                return Pool.intern(ComptimeValue::makeFuncSym(DstType, Sym.FuncDef, Sym.InstanceKey));
            }
            if (Val.Kind == ComptimeValueKind::NullPtr)
            {
                return Pool.intern(ComptimeValue::makeNullPtr(DstType));
            }
            return std::nullopt;
        default:
            return std::nullopt;
        }
    }
} // namespace ink::sema
