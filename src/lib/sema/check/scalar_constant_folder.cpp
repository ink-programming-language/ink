#include "scalar_constant_folder.h"

#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/comptime/scalar_ops.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/constant_reader.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <compare>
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
        INK_RETURN_IF(Op == hir::HirUnaryOpKind::Plus, OperandVal);
        auto& Pool = Session.constValPool();
        INK_TRY_OPTIONAL_ASSIGN(auto Folded, applyUnaryScalarOp(Session.typeTable(), Op, Type, Pool.get(OperandVal)));
        return Pool.intern(std::move(Folded));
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
            const auto Limit = Session.target().maximumSignedPointerSizeValue();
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

        if ((Info.Kind == hir::SemTypeKind::Float32 && L.Kind == ComptimeValueKind::Float32 && R.Kind == ComptimeValueKind::Float32) || (Info.Kind == hir::SemTypeKind::Float64 && L.Kind == ComptimeValueKind::Float64 && R.Kind == ComptimeValueKind::Float64))
        {
            INK_RETURN_IF(binaryOpDomain(Op) != BinaryOpDomain::Comparison && binaryOpDomain(Op) != BinaryOpDomain::Arithmetic, std::nullopt);
            INK_TRY_OPTIONAL_ASSIGN(auto Folded, applyFloatBinaryOp(mapBinaryOp(Op), ResultType, ResultType, L, R));
            return Pool.intern(std::move(Folded));
        }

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
                INK_RETURN_IF(!canCompareExternalSymbols(Session, LA.GlobalDef, RA.GlobalDef, Source, OpSpan), std::nullopt);
                return Pool.intern(ComptimeValue::makeBool(ResultType, Invert(LA == RA)));
            }
            if (L.Kind == ComptimeValueKind::FuncSym && R.Kind == ComptimeValueKind::FuncSym)
            {
                const auto LF = L.funcSymValue();
                const auto RF = R.funcSymValue();
                INK_RETURN_IF(!canCompareExternalSymbols(Session, LF.FuncDef, RF.FuncDef, Source, OpSpan), std::nullopt);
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

        if (Cast == hir::HirCastKind::BitCast && SrcType == DstType)
        {
            return ValId;
        }
        if (auto Folded = applyScalarCast(Session.typeTable(), Cast, SrcType, DstType, Val))
        {
            return Pool.intern(std::move(*Folded));
        }

        switch (Cast)
        {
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
