#include "scalar_constant_folder.h"

#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/constant_reader.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <bit>
#include <cmath>
#include <compare>
#include <limits>
#include <utility>

namespace ink::sema
{
    namespace
    {
        // The result still wraps. Use exact arithmetic only for the lint.
        bool wrapsInteger(frontend::ast::BinaryOpKind Op, const core::IntegerBits& L, const core::IntegerBits& R, bool Signed)
        {
            using enum frontend::ast::BinaryOpKind;
            if (Signed)
            {
                switch (Op)
                {
                case Add:
                    return !L.checkedAddSigned(R);
                case Sub:
                    return !L.checkedSubSigned(R);
                case Mul:
                    return !L.checkedMulSigned(R);
                case Div:
                case Mod:
                    return !R.isZero() && !L.checkedDivSigned(R);
                default:
                    return false;
                }
            }
            INK_RETURN_IF(Op != Add && Op != Sub && Op != Mul, false);
            const auto Width = L.bitWidth() * 2U;
            const auto A = L.zeroExtend(Width);
            const auto B = R.zeroExtend(Width);
            INK_RETURN_IF(!A || !B, false);
            const auto Exact = Op == Add ? A->wrappingAdd(*B) : Op == Sub ? A->wrappingSub(*B)
                                                                          : A->wrappingMul(*B);
            return Exact && !Exact->fitsUnsigned(L.bitWidth());
        }

        // Distinct Ink declarations can denote the same external address. Only
        // compare declaration identities when the linker cannot alias the pair.
        bool canCompareSymbols(SemaSession& Session, hir::DefId Left, hir::DefId Right, core::SourceId Source, core::SourceRange Span)
        {
            // A readonly copy has no stable compile-time pointer identity,
            // including when both spellings refer to the same declaration.
            const auto* LeftHeader = Session.findLoadedDeclHeader(Left);
            const auto* RightHeader = Session.findLoadedDeclHeader(Right);
            INK_RETURN_IF((LeftHeader && LeftHeader->IsComptime) || (RightHeader && RightHeader->IsComptime), false);
            INK_RETURN_IF(Left == Right, true);
            const auto* L = Session.readDecodedHeaderAttrs(Left, Source, Span);
            const auto* R = Session.readDecodedHeaderAttrs(Right, Source, Span);
            if (!L || !R)
            {
                // A missing summary is conclusive only for an attribute-free declaration.
                const auto HasNoAttrs = [&](hir::DefId Def)
                {
                    const auto* Header = Session.findLoadedDeclHeader(Def);
                    return Header && !Header->requiresAttributeDecode();
                };
                return (L || HasNoAttrs(Left)) && (R || HasNoAttrs(Right));
            }
            const bool BothImported = L->IsLinkImport && R->IsLinkImport;
            const bool ImportAndExport = (L->IsLinkImport && R->IsLinkExport) || (R->IsLinkImport && L->IsLinkExport);
            return !BothImported && !ImportAndExport;
        }

        std::optional<core::IntegerBits> saturatingInteger(double Value, std::uint32_t Width, bool Signed)
        {
            constexpr std::uint32_t MaxWidth = std::numeric_limits<std::uint64_t>::digits;
            INK_RETURN_IF(!Width || Width > MaxWidth, std::nullopt);
            if (std::isnan(Value))
            {
                Value = 0;
            }

            // Powers of two are exact even when the largest integer rounds up in binary64.
            const auto MagnitudeBits = Signed ? Width - 1U : Width;
            const double Limit = std::ldexp(1.0, static_cast<int>(MagnitudeBits));
            const auto Max = MagnitudeBits == 0U ? 0U : std::numeric_limits<std::uint64_t>::max() >> (MaxWidth - MagnitudeBits);
            INK_RETURN_IF(Value >= Limit, core::IntegerBits::fromUnsigned(Width, Max));
            if (Signed)
            {
                const auto Min = -static_cast<std::int64_t>(Max) - 1;
                return core::IntegerBits::fromSigned(Width, Value <= -Limit ? Min : static_cast<std::int64_t>(Value));
            }
            return core::IntegerBits::fromUnsigned(Width, Value <= 0.0 ? 0U : static_cast<std::uint64_t>(Value));
        }
    } // namespace

    std::optional<hir::ConstValId> tryFoldStaticAddress(SemaSession& Session, hir::TypeId PointerType, const hir::HirExpr* Place, core::SourceId Source)
    {
        // Only storage projections have a symbol-relative address. Following a
        // pointer, a reference field or a slice would read the initializer.
        std::uint64_t Offset = 0U;
        const auto ReadLayout = [&](hir::TypeId Type)
        {
            const auto* Layout = Session.findComputedLayout(Type);
            Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::TypeLayoutCompute, Type), Source, Place->span(), Layout != nullptr || !Session.typeTable().requiresTargetLayout(Type));
            return Layout;
        };
        while (Place)
        {
            if (const auto* Global = hir::dynCast<hir::HirGlobalRefExpr>(Place))
            {
                return Session.constValPool().intern(ComptimeValue::makeGlobalAddr(PointerType, Global->GlobalDef, Global->HostInstance, Offset));
            }
            if (const auto* Subscript = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Place))
            {
                const auto& Array = Session.typeTable().get(Subscript->Base->type());
                const auto* Index = hir::dynCast<hir::HirConstValExpr>(Subscript->IndexExpr);
                INK_RETURN_IF(Array.Kind != hir::SemTypeKind::Array || !Index, std::nullopt);
                const auto Pos = readConstantIndex(Session, Index->Value);
                INK_RETURN_IF(!Pos || *Pos >= Array.ArrayCount, std::nullopt);
                const auto* Element = ReadLayout(Array.ElementType);
                INK_RETURN_IF(!Element || (*Pos && Element->ByteSize > (UINT64_MAX - Offset) / *Pos), std::nullopt);
                Offset += Element->ByteSize * *Pos;
                Place = Subscript->Base;
                continue;
            }
            const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Place);
            const auto* Tuple = hir::dynCast<hir::HirTupleElementExpr>(Place);
            INK_RETURN_IF(!Field && !Tuple, std::nullopt);
            const auto Index = Field ? Field->FieldIndex : Tuple->ElementIndex;
            Place = Field ? Field->Base : Tuple->Base;
            const auto* Layout = ReadLayout(Place->type());
            INK_RETURN_IF(!Layout || Index >= Layout->Fields.size(), std::nullopt);
            const auto& Member = Layout->Fields[Index];
            INK_RETURN_IF(Member.IsRef || Member.ByteOffset > UINT64_MAX - Offset, std::nullopt);
            Offset += Member.ByteOffset;
        }
        return std::nullopt;
    }

    std::optional<hir::ConstValId> tryFoldUnaryConst(SemaSession& Session, hir::HirUnaryOpKind Op, hir::TypeId Type, hir::ConstValId OperandVal)
    {
        auto& Pool = Session.constValPool();
        const ComptimeValue& Val = Pool.get(OperandVal);
        const hir::SemType& Info = Session.typeTable().get(Type);

        INK_RETURN_IF(Op == hir::HirUnaryOpKind::Plus, OperandVal);
        INK_RETURN_IF(Op == hir::HirUnaryOpKind::LogicalNot && Val.Kind == ComptimeValueKind::Bool, Pool.intern(ComptimeValue::makeBool(Type, !Val.boolValue())));
        if (Op == hir::HirUnaryOpKind::Negate)
        {
            INK_RETURN_IF(hir::isSignedIntegerType(Info) && Val.Kind == ComptimeValueKind::SignedInt, Pool.intern(ComptimeValue::makeSignedInt(Type, Val.intValue().negated())));
            INK_RETURN_IF(Info.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32, Pool.intern(ComptimeValue::makeFloat32(Type, -Val.float32Value())));
            INK_RETURN_IF(Info.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64, Pool.intern(ComptimeValue::makeFloat64(Type, -Val.float64Value())));
        }
        if (Op == hir::HirUnaryOpKind::BitNot)
        {
            INK_RETURN_IF(hir::isSignedIntegerType(Info) && Val.Kind == ComptimeValueKind::SignedInt, Pool.intern(ComptimeValue::makeSignedInt(Type, Val.intValue().bitwiseNot())));
            INK_RETURN_IF(hir::isUnsignedIntegerType(Info) && Val.Kind == ComptimeValueKind::UnsignedInt, Pool.intern(ComptimeValue::makeUnsignedInt(Type, Val.intValue().bitwiseNot())));
        }
        return std::nullopt;
    }

    bool isEnumEquality(const SemaSession& Session, frontend::ast::BinaryOpKind Op, const hir::SemType& Type)
    {
        // A discriminant can compare two other variants while NominalInfoBuild is still active.
        INK_RETURN_IF(!Type.NominalDef.valid() || (Op != frontend::ast::BinaryOpKind::Equal && Op != frontend::ast::BinaryOpKind::NotEqual), false);
        const auto* Header = Session.findLoadedDeclHeader(Type.NominalDef);
        return Header && Header->Kind == SemDeclKind::Enum;
    }

    std::optional<hir::ConstValId> foldBinaryValues(SemaSession& Session, frontend::ast::BinaryOpKind Op, hir::ConstValId LhsVal, hir::ConstValId RhsVal, hir::TypeId ResultType, core::SourceId Source, core::SourceRange OpSpan, std::optional<ConstantTrap>& Trap)
    {
        auto& Pool = Session.constValPool();
        const ComptimeValue& L = Pool.get(LhsVal);
        const ComptimeValue& R = Pool.get(RhsVal);
        const hir::SemType& Info = Session.typeTable().get(L.Type);
        Trap.reset();

        const auto CompareOrd = [&](std::partial_ordering Ord) -> std::optional<hir::ConstValId>
        {
            INK_TRY_OPTIONAL_ASSIGN(const auto Res, evalOrdering(Op, Ord));
            return Pool.intern(ComptimeValue::makeBool(ResultType, Res));
        };

        if (L.Kind == ComptimeValueKind::String && R.Kind == ComptimeValueKind::String)
        {
            INK_RETURN_IF(Op != frontend::ast::BinaryOpKind::Add, CompareOrd(L.stringValue() <=> R.stringValue()));
            const auto Limit = (std::uint64_t{1U} << (static_cast<unsigned>(Session.target().pointerWidth()) - 1U)) - 1U;
            if (L.stringValue().size() > Limit || R.stringValue().size() > Limit - L.stringValue().size())
            {
                Trap = ConstantTrap{hir::HirTrapKind::OutOfMemory, OpSpan};
                return std::nullopt;
            }
            return Pool.intern(ComptimeValue::makeString(ResultType, L.stringValue() + R.stringValue()));
        }
        const bool EnumEquality = L.Type == R.Type && isEnumEquality(Session, Op, Info);
        if (hir::isIntegerType(Info) || EnumEquality)
        {
            // Enum constants carry the logical tag width and sign, independent of storage narrowing.
            const bool Signed = EnumEquality ? L.Kind == ComptimeValueKind::SignedInt : hir::isSignedIntegerType(Info);
            const ComptimeValueKind ExpectedLhsKind = Signed ? ComptimeValueKind::SignedInt : ComptimeValueKind::UnsignedInt;
            INK_RETURN_IF(L.Kind != ExpectedLhsKind, std::nullopt);
            auto MakeInt = [&](core::IntegerBits Bits) -> hir::ConstValId
            {
                return Pool.intern(Signed ? ComptimeValue::makeSignedInt(ResultType, std::move(Bits)) : ComptimeValue::makeUnsignedInt(ResultType, std::move(Bits)));
            };

            if (Op == frontend::ast::BinaryOpKind::ShiftLeft || Op == frontend::ast::BinaryOpKind::ShiftRight)
            {
                INK_RETURN_IF(R.Kind != ComptimeValueKind::SignedInt && R.Kind != ComptimeValueKind::UnsignedInt, std::nullopt);
                INK_RETURN_IF(R.Kind == ComptimeValueKind::SignedInt && R.intValue().isNegative(), std::nullopt);
                INK_TRY_OPTIONAL_ASSIGN(const auto Amount, R.intValue().tryGetUInt64());
                INK_RETURN_IF(Op == frontend::ast::BinaryOpKind::ShiftLeft, MakeInt(L.intValue().shiftLeftWrapping(Amount)));
                return MakeInt(Signed ? L.intValue().shiftRightArithmetic(Amount) : L.intValue().shiftRightLogical(Amount));
            }

            INK_RETURN_IF(R.Kind != ExpectedLhsKind, std::nullopt);
            if ((Op == frontend::ast::BinaryOpKind::Div || Op == frontend::ast::BinaryOpKind::Mod) && R.intValue().isZero())
            {
                Trap = ConstantTrap{hir::HirTrapKind::DivideByZero, OpSpan};
                return std::nullopt;
            }
            if (binaryOpDomain(Op) == BinaryOpDomain::Comparison)
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto Ord, Signed ? L.intValue().compareSigned(R.intValue()) : L.intValue().compareUnsigned(R.intValue()));
                return CompareOrd(Ord);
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
            INK_RETURN_IF(!Res, std::nullopt);
            return MakeInt(std::move(*Res));
        }

        const auto FoldFloat = [&](auto LV, auto RV, auto MakeFloat) -> std::optional<hir::ConstValId>
        {
            INK_RETURN_IF(binaryOpDomain(Op) == BinaryOpDomain::Comparison, CompareOrd(LV <=> RV));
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
        INK_RETURN_IF(Info.Kind == hir::SemTypeKind::Float32 && L.Kind == ComptimeValueKind::Float32 && R.Kind == ComptimeValueKind::Float32, FoldFloat(L.float32Value(), R.float32Value(), ComptimeValue::makeFloat32));
        INK_RETURN_IF(Info.Kind == hir::SemTypeKind::Float64 && L.Kind == ComptimeValueKind::Float64 && R.Kind == ComptimeValueKind::Float64, FoldFloat(L.float64Value(), R.float64Value(), ComptimeValue::makeFloat64));

        if (Info.Kind == hir::SemTypeKind::Bool && L.Kind == ComptimeValueKind::Bool && R.Kind == ComptimeValueKind::Bool)
        {
            INK_RETURN_IF(Op == frontend::ast::BinaryOpKind::Equal, Pool.intern(ComptimeValue::makeBool(ResultType, L.boolValue() == R.boolValue())));
            INK_RETURN_IF(Op == frontend::ast::BinaryOpKind::NotEqual, Pool.intern(ComptimeValue::makeBool(ResultType, L.boolValue() != R.boolValue())));
        }

        if (Info.Kind == hir::SemTypeKind::MetaType && L.Kind == ComptimeValueKind::MetaType && R.Kind == ComptimeValueKind::MetaType)
        {
            INK_RETURN_IF(Op == frontend::ast::BinaryOpKind::Equal, Pool.intern(ComptimeValue::makeBool(ResultType, L.metaTypeValue() == R.metaTypeValue())));
            INK_RETURN_IF(Op == frontend::ast::BinaryOpKind::NotEqual, Pool.intern(ComptimeValue::makeBool(ResultType, L.metaTypeValue() != R.metaTypeValue())));
        }

        INK_RETURN_IF(Info.Kind == hir::SemTypeKind::Char && L.Kind == ComptimeValueKind::Char && R.Kind == ComptimeValueKind::Char, CompareOrd(L.charValue() <=> R.charValue()));

        if ((Op == frontend::ast::BinaryOpKind::Equal || Op == frontend::ast::BinaryOpKind::NotEqual) && (Info.Kind == hir::SemTypeKind::Pointer || Info.Kind == hir::SemTypeKind::Function))
        {
            const auto Invert = [Op](bool Equal) noexcept
            {
                return Op == frontend::ast::BinaryOpKind::Equal ? Equal : !Equal;
            };
            INK_RETURN_IF(L.Kind == ComptimeValueKind::NullPtr && R.Kind == ComptimeValueKind::NullPtr, Pool.intern(ComptimeValue::makeBool(ResultType, Invert(true))));
            INK_RETURN_IF((L.Kind == ComptimeValueKind::NullPtr && (R.Kind == ComptimeValueKind::StaticGlobalAddr || R.Kind == ComptimeValueKind::FuncSym || R.Kind == ComptimeValueKind::ClosureEntry)) || (R.Kind == ComptimeValueKind::NullPtr && (L.Kind == ComptimeValueKind::StaticGlobalAddr || L.Kind == ComptimeValueKind::FuncSym || L.Kind == ComptimeValueKind::ClosureEntry)), Pool.intern(ComptimeValue::makeBool(ResultType, Invert(false))));
            if (L.Kind == ComptimeValueKind::ClosureEntry && R.Kind == ComptimeValueKind::ClosureEntry)
            {
                return Pool.intern(ComptimeValue::makeBool(ResultType, Invert(L.closureEntryValue() == R.closureEntryValue())));
            }
            if (L.Kind == ComptimeValueKind::StaticGlobalAddr && R.Kind == ComptimeValueKind::StaticGlobalAddr)
            {
                const auto LA = L.globalAddrValue();
                const auto RA = R.globalAddrValue();
                INK_RETURN_IF(!canCompareSymbols(Session, LA.GlobalDef, RA.GlobalDef, Source, OpSpan), std::nullopt);
                return Pool.intern(ComptimeValue::makeBool(ResultType, Invert(LA == RA)));
            }
            if (L.Kind == ComptimeValueKind::FuncSym && R.Kind == ComptimeValueKind::FuncSym)
            {
                const auto LF = L.funcSymValue();
                const auto RF = R.funcSymValue();
                INK_RETURN_IF(!canCompareSymbols(Session, LF.FuncDef, RF.FuncDef, Source, OpSpan), std::nullopt);
                return Pool.intern(ComptimeValue::makeBool(ResultType, Invert(LF.FuncDef == RF.FuncDef && LF.InstanceKey == RF.InstanceKey)));
            }
        }

        return std::nullopt;
    }

    void foldBinaryConst(SemaSession& Session, frontend::ast::BinaryOpKind Op, const CheckedExprResult& Lhs, const CheckedExprResult& Rhs, core::SourceRange OpSpan, CheckedExprResult& Out, bool Runtime)
    {
        // A runtime dependency on either side makes the initializer dynamic.
        // A trap from a foldable subexpression must then stay in the runtime HIR.
        INK_RETURN_IF((!Lhs.ConstValue && !Lhs.Trap) || (!Rhs.ConstValue && !Rhs.Trap));
        if (Lhs.Trap || Rhs.Trap)
        {
            Out.Trap = Lhs.Trap ? Lhs.Trap : Rhs.Trap;
            return;
        }
        Out.ConstValue = foldBinaryValues(Session, Op, *Lhs.ConstValue, *Rhs.ConstValue, Out.Type, Out.expression()->source(), OpSpan, Out.Trap);
        INK_RETURN_IF(!Runtime || !Out.ConstValue);
        const auto& L = Session.constValPool().get(*Lhs.ConstValue);
        const auto& R = Session.constValPool().get(*Rhs.ConstValue);
        const auto& Info = Session.typeTable().get(L.Type);
        if (hir::isIntegerType(Info) && L.Type == R.Type && wrapsInteger(Op, L.intValue(), R.intValue(), hir::isSignedIntegerType(Info)))
        {
            Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnConstantOverflow>(Out.expression()->source(), OpSpan, formatTypeName(Session, L.Type));
        }
        if (Op == frontend::ast::BinaryOpKind::Div && ((R.Kind == ComptimeValueKind::Float32 && R.float32Value() == 0.0F) || (R.Kind == ComptimeValueKind::Float64 && R.float64Value() == 0.0)))
        {
            Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnFloatDivByZero>(Out.expression()->source(), OpSpan);
        }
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

        const auto ConvertInt = [&](const core::IntegerBits& Bits) -> std::optional<hir::ConstValId>
        {
            const auto Width = hir::integerBitWidth(Dst, Target);
            INK_RETURN_IF(Width == Bits.bitWidth(), MakeInt(Bits));
            INK_TRY_OPTIONAL_ASSIGN(auto Converted, Width < Bits.bitWidth() ? Bits.truncate(Width) : (hir::isSignedIntegerType(Src) ? Bits.signExtend(Width) : Bits.zeroExtend(Width)));
            return MakeInt(std::move(Converted));
        };

        switch (Cast)
        {
        case hir::HirCastKind::IntExtendOrTrunc:
            return Val.Kind == ComptimeValueKind::SignedInt || Val.Kind == ComptimeValueKind::UnsignedInt ? ConvertInt(Val.intValue()) : std::nullopt;
        case hir::HirCastKind::FloatExtendOrTrunc:
            INK_RETURN_IF(Src.Kind == hir::SemTypeKind::Float32 && Val.Kind == ComptimeValueKind::Float32 && Dst.Kind == hir::SemTypeKind::Float64, Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(Val.float32Value()))));
            INK_RETURN_IF(Src.Kind == hir::SemTypeKind::Float64 && Val.Kind == ComptimeValueKind::Float64 && Dst.Kind == hir::SemTypeKind::Float32, Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(Val.float64Value()))));
            return std::nullopt;
        case hir::HirCastKind::IntToFloat:
            if (Val.Kind == ComptimeValueKind::SignedInt)
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto V, Val.intValue().tryGetInt64());
                return Dst.Kind == hir::SemTypeKind::Float32 ? Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(V))) : Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(V)));
            }
            if (Val.Kind == ComptimeValueKind::UnsignedInt)
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto V, Val.intValue().tryGetUInt64());
                return Dst.Kind == hir::SemTypeKind::Float32 ? Pool.intern(ComptimeValue::makeFloat32(DstType, static_cast<float>(V))) : Pool.intern(ComptimeValue::makeFloat64(DstType, static_cast<double>(V)));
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
                INK_TRY_OPTIONAL_ASSIGN(auto Bits, saturatingInteger(V, DstBits, hir::isSignedIntegerType(Dst)));
                return MakeInt(std::move(Bits));
            }
        case hir::HirCastKind::BoolToInt:
            if (Val.Kind == ComptimeValueKind::Bool)
            {
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                INK_TRY_OPTIONAL_ASSIGN(auto Bits, core::IntegerBits::fromUnsigned(DstBits, Val.boolValue() ? 1U : 0U));
                return MakeInt(std::move(Bits));
            }
            return std::nullopt;
        case hir::HirCastKind::CharToInt:
            if (Val.Kind == ComptimeValueKind::Char)
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto CodePoint, core::IntegerBits::fromUnsigned(hir::CharStorageBits, Val.charValue()));
                return ConvertInt(CodePoint);
            }
            return std::nullopt;
        case hir::HirCastKind::U8ToChar:
            INK_RETURN_IF(Val.Kind != ComptimeValueKind::UnsignedInt, std::nullopt);
            return Pool.intern(ComptimeValue::makeChar(DstType, static_cast<char32_t>(Val.intValue().tryGetUInt64().value_or(0U))));
        case hir::HirCastKind::BitCast:
            INK_RETURN_IF(SrcType == DstType, ValId);
            if (hir::isFloatType(Src) && hir::isIntegerType(Dst) && hir::integerBitWidth(Dst, Target) == Src.BitWidth)
            {
                const bool IsF32 = Src.Kind == hir::SemTypeKind::Float32;
                INK_RETURN_IF(Val.Kind != (IsF32 ? ComptimeValueKind::Float32 : ComptimeValueKind::Float64), std::nullopt);
                const auto Raw = IsF32 ? std::bit_cast<std::uint32_t>(Val.float32Value()) : std::bit_cast<std::uint64_t>(Val.float64Value());
                INK_TRY_OPTIONAL_ASSIGN(auto Bits, core::IntegerBits::fromUnsigned(Src.BitWidth, Raw));
                return MakeInt(std::move(Bits));
            }
            INK_RETURN_IF(!hir::isIntegerType(Src) || (Val.Kind != ComptimeValueKind::SignedInt && Val.Kind != ComptimeValueKind::UnsignedInt), std::nullopt);
            if (hir::isFloatType(Dst) && Val.intValue().bitWidth() == Dst.BitWidth)
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto Raw, Val.intValue().tryGetUInt64());
                INK_RETURN_IF(Dst.Kind == hir::SemTypeKind::Float32, Pool.intern(ComptimeValue::makeFloat32(DstType, std::bit_cast<float>(static_cast<std::uint32_t>(Raw)))));
                return Pool.intern(ComptimeValue::makeFloat64(DstType, std::bit_cast<double>(Raw)));
            }
            INK_RETURN_IF(hir::isIntegerType(Dst) && Val.intValue().bitWidth() == hir::integerBitWidth(Dst, Target), MakeInt(Val.intValue()));
            return std::nullopt;
        case hir::HirCastKind::ImplicitAddConst:
        case hir::HirCastKind::ExplicitConstCast:
        case hir::HirCastKind::PtrBitCast:
            if (Val.Kind == ComptimeValueKind::StaticGlobalAddr && Dst.Kind == hir::SemTypeKind::Pointer)
            {
                const auto Addr = Val.globalAddrValue();
                return Pool.intern(ComptimeValue::makeGlobalAddr(DstType, Addr.GlobalDef, Addr.HostInstance, Addr.ByteOffset));
            }
            INK_RETURN_IF(Val.Kind == ComptimeValueKind::NullPtr && (Dst.Kind == hir::SemTypeKind::Pointer || Dst.Kind == hir::SemTypeKind::Function), Pool.intern(ComptimeValue::makeNullPtr(DstType)));
            if (Cast == hir::HirCastKind::PtrBitCast && Val.Kind == ComptimeValueKind::FuncSym && Dst.Kind == hir::SemTypeKind::Function)
            {
                const auto Sym = Val.funcSymValue();
                return Pool.intern(ComptimeValue::makeFuncSym(DstType, Sym.FuncDef, Sym.InstanceKey));
            }
            return std::nullopt;
        case hir::HirCastKind::ClosureToFuncPtr:
            if (Src.Kind == hir::SemTypeKind::Closure && Src.ClosureCaptures.empty() && Dst.Kind == hir::SemTypeKind::Function && Dst.FuncSig != nullptr && hir::isSingleSlotFunction(*Dst.FuncSig))
            {
                return Pool.intern(ComptimeValue::makeClosureEntry(DstType, SrcType, DstType));
            }
            return std::nullopt;
        case hir::HirCastKind::FuncNameToFuncValue:
        case hir::HirCastKind::FuncPtrToFuncValue:
            if (Val.Kind == ComptimeValueKind::FuncSym)
            {
                const auto Sym = Val.funcSymValue();
                return Pool.intern(ComptimeValue::makeFuncSym(DstType, Sym.FuncDef, Sym.InstanceKey));
            }
            INK_RETURN_IF(Val.Kind == ComptimeValueKind::NullPtr, Pool.intern(ComptimeValue::makeNullPtr(DstType)));
            return std::nullopt;
        default:
            return std::nullopt;
        }
    }
} // namespace ink::sema
