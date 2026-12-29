#include "ink/sema/comptime/scalar_ops.h"

#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include <llvm/ADT/APFloat.h>
#include <llvm/ADT/APInt.h>
#include <llvm/ADT/APSInt.h>
#include <llvm/ADT/ArrayRef.h>

#include <bit>
#include <utility>

namespace ink::sema
{
    namespace
    {
        llvm::APFloat toApFloat(const ComptimeValue& Val)
        {
            if (Val.Kind == ComptimeValueKind::Float32)
            {
                return llvm::APFloat(llvm::APFloat::IEEEsingle(), llvm::APInt(32U, Val.Float32Bits));
            }
            return llvm::APFloat(llvm::APFloat::IEEEdouble(), llvm::APInt(64U, Val.Float64Bits));
        }

        ComptimeValue fromApFloat(hir::TypeId Type, const llvm::APFloat& Val, bool IsF32)
        {
            const auto Bits = Val.bitcastToAPInt().getZExtValue();
            return IsF32 ? ComptimeValue::makeFloat32Bits(Type, static_cast<std::uint32_t>(Bits)) : ComptimeValue::makeFloat64Bits(Type, Bits);
        }

        llvm::APInt toApInt(const core::IntegerBits& Bits)
        {
            const auto Words = Bits.words();
            return llvm::APInt(Bits.bitWidth(), llvm::ArrayRef<std::uint64_t>(Words.data(), Words.size()));
        }

        std::optional<core::IntegerBits> fromApInt(const llvm::APInt& Value)
        {
            return core::IntegerBits::fromWords(Value.getBitWidth(), std::span<const std::uint64_t>(Value.getRawData(), Value.getNumWords()));
        }
    } // namespace

    bool canCompareExternalSymbols(SemaSession& Session, hir::DefId Left, hir::DefId Right, core::SourceId Source, core::SourceRange Span)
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

    std::optional<bool> evalHirOrdering(hir::HirBinaryOpKind Op, std::partial_ordering Ordering) noexcept
    {
        switch (Op)
        {
        case hir::HirBinaryOpKind::Eq:
            return Ordering == std::partial_ordering::equivalent;
        case hir::HirBinaryOpKind::Ne:
            return Ordering != std::partial_ordering::equivalent;
        case hir::HirBinaryOpKind::Lt:
            return Ordering == std::partial_ordering::less;
        case hir::HirBinaryOpKind::Le:
            return Ordering == std::partial_ordering::less || Ordering == std::partial_ordering::equivalent;
        case hir::HirBinaryOpKind::Gt:
            return Ordering == std::partial_ordering::greater;
        case hir::HirBinaryOpKind::Ge:
            return Ordering == std::partial_ordering::greater || Ordering == std::partial_ordering::equivalent;
        default:
            return std::nullopt;
        }
    }

    std::optional<ComptimeValue> applyUnaryScalarOp(const hir::TypeTable& Types, hir::HirUnaryOpKind Op, hir::TypeId ResultType, const ComptimeValue& Operand)
    {
        const hir::SemType& Info = Types.get(ResultType);
        switch (Op)
        {
        case hir::HirUnaryOpKind::Plus:
            return Operand;
        case hir::HirUnaryOpKind::LogicalNot:
            INK_RETURN_IF(Operand.Kind != ComptimeValueKind::Bool, std::nullopt);
            return ComptimeValue::makeBool(ResultType, !Operand.boolValue());
        case hir::HirUnaryOpKind::Negate:
            if (hir::isSignedIntegerType(Info) && Operand.Kind == ComptimeValueKind::SignedInt)
            {
                return ComptimeValue::makeSignedInt(ResultType, Operand.intValue().negated());
            }
            if ((Info.Kind == hir::SemTypeKind::Float32 && Operand.Kind == ComptimeValueKind::Float32) || (Info.Kind == hir::SemTypeKind::Float64 && Operand.Kind == ComptimeValueKind::Float64))
            {
                llvm::APFloat F = toApFloat(Operand);
                F.changeSign();
                return fromApFloat(ResultType, F, Info.Kind == hir::SemTypeKind::Float32);
            }
            return std::nullopt;
        case hir::HirUnaryOpKind::BitNot:
            if (hir::isSignedIntegerType(Info) && Operand.Kind == ComptimeValueKind::SignedInt)
            {
                return ComptimeValue::makeSignedInt(ResultType, Operand.intValue().bitwiseNot());
            }
            if (hir::isUnsignedIntegerType(Info) && Operand.Kind == ComptimeValueKind::UnsignedInt)
            {
                return ComptimeValue::makeUnsignedInt(ResultType, Operand.intValue().bitwiseNot());
            }
            return std::nullopt;
        }
        return std::nullopt;
    }

    IntegerBinaryOpResult applyIntegerBinaryOp(hir::HirBinaryOpKind Op, hir::TypeId ResultType, hir::TypeId BoolType, bool Signed, const ComptimeValue& Lhs, const ComptimeValue& Rhs, bool RhsSigned)
    {
        const ComptimeValueKind ExpectedLhsKind = Signed ? ComptimeValueKind::SignedInt : ComptimeValueKind::UnsignedInt;
        if (Lhs.Kind != ExpectedLhsKind)
        {
            return {std::nullopt, IntegerBinaryOpError::Invalid};
        }
        auto MakeInt = [&](core::IntegerBits Bits) -> IntegerBinaryOpResult
        {
            return {Signed ? ComptimeValue::makeSignedInt(ResultType, std::move(Bits)) : ComptimeValue::makeUnsignedInt(ResultType, std::move(Bits)), IntegerBinaryOpError::None};
        };
        const auto& LBits = Lhs.intValue();
        if (Op == hir::HirBinaryOpKind::Shl || Op == hir::HirBinaryOpKind::Shr)
        {
            if (Rhs.Kind != ComptimeValueKind::SignedInt && Rhs.Kind != ComptimeValueKind::UnsignedInt)
            {
                return {std::nullopt, IntegerBinaryOpError::Invalid};
            }
            const auto& RBits = Rhs.intValue();
            if ((RhsSigned || Rhs.Kind == ComptimeValueKind::SignedInt) && RBits.isNegative())
            {
                return {std::nullopt, IntegerBinaryOpError::NegativeShift};
            }
            const std::uint64_t Amt = RBits.tryGetUInt64().value_or(UINT64_MAX);
            if (Op == hir::HirBinaryOpKind::Shl)
            {
                if (Amt >= LBits.bitWidth())
                {
                    auto Zero = core::IntegerBits::fromUnsigned(LBits.bitWidth(), 0U);
                    return Zero ? MakeInt(std::move(*Zero)) : IntegerBinaryOpResult{std::nullopt, IntegerBinaryOpError::Invalid};
                }
                return MakeInt(LBits.shiftLeftWrapping(Amt));
            }
            return MakeInt(Signed ? LBits.shiftRightArithmetic(Amt) : LBits.shiftRightLogical(Amt));
        }

        if (Rhs.Kind != ExpectedLhsKind)
        {
            return {std::nullopt, IntegerBinaryOpError::Invalid};
        }
        const auto& RBits = Rhs.intValue();
        if (Op == hir::HirBinaryOpKind::Eq || Op == hir::HirBinaryOpKind::Ne || Op == hir::HirBinaryOpKind::Lt || Op == hir::HirBinaryOpKind::Le || Op == hir::HirBinaryOpKind::Gt || Op == hir::HirBinaryOpKind::Ge)
        {
            const auto Ord = Signed ? LBits.compareSigned(RBits) : LBits.compareUnsigned(RBits);
            if (!Ord)
            {
                return {std::nullopt, IntegerBinaryOpError::Invalid};
            }
            const auto Res = evalHirOrdering(Op, *Ord);
            return Res ? IntegerBinaryOpResult{ComptimeValue::makeBool(BoolType, *Res), IntegerBinaryOpError::None} : IntegerBinaryOpResult{std::nullopt, IntegerBinaryOpError::Invalid};
        }
        if ((Op == hir::HirBinaryOpKind::Div || Op == hir::HirBinaryOpKind::Mod) && RBits.isZero())
        {
            return {std::nullopt, IntegerBinaryOpError::DivideByZero};
        }
        std::optional<core::IntegerBits> Res;
        switch (Op)
        {
        case hir::HirBinaryOpKind::Add:
            Res = LBits.wrappingAdd(RBits);
            break;
        case hir::HirBinaryOpKind::Sub:
            Res = LBits.wrappingSub(RBits);
            break;
        case hir::HirBinaryOpKind::Mul:
            Res = LBits.wrappingMul(RBits);
            break;
        case hir::HirBinaryOpKind::Div:
            Res = Signed ? LBits.wrappingDivSigned(RBits) : LBits.wrappingDivUnsigned(RBits);
            break;
        case hir::HirBinaryOpKind::Mod:
            Res = Signed ? LBits.wrappingRemSigned(RBits) : LBits.wrappingRemUnsigned(RBits);
            break;
        case hir::HirBinaryOpKind::BitAnd:
            Res = LBits.bitwiseAnd(RBits);
            break;
        case hir::HirBinaryOpKind::BitOr:
            Res = LBits.bitwiseOr(RBits);
            break;
        case hir::HirBinaryOpKind::BitXor:
            Res = LBits.bitwiseXor(RBits);
            break;
        default:
            return {std::nullopt, IntegerBinaryOpError::Invalid};
        }
        return Res ? MakeInt(std::move(*Res)) : IntegerBinaryOpResult{std::nullopt, IntegerBinaryOpError::Invalid};
    }

    std::optional<ComptimeValue> applyFloatBinaryOp(hir::HirBinaryOpKind Op, hir::TypeId ResultType, hir::TypeId BoolType, const ComptimeValue& Lhs, const ComptimeValue& Rhs)
    {
        const bool IsF32 = Lhs.Kind == ComptimeValueKind::Float32 && Rhs.Kind == ComptimeValueKind::Float32;
        const bool IsF64 = Lhs.Kind == ComptimeValueKind::Float64 && Rhs.Kind == ComptimeValueKind::Float64;
        INK_RETURN_IF(!IsF32 && !IsF64, std::nullopt);

        llvm::APFloat LF = toApFloat(Lhs);
        const llvm::APFloat RF = toApFloat(Rhs);
        switch (Op)
        {
        case hir::HirBinaryOpKind::Add:
            LF.add(RF, llvm::APFloat::rmNearestTiesToEven);
            return fromApFloat(ResultType, LF, IsF32);
        case hir::HirBinaryOpKind::Sub:
            LF.subtract(RF, llvm::APFloat::rmNearestTiesToEven);
            return fromApFloat(ResultType, LF, IsF32);
        case hir::HirBinaryOpKind::Mul:
            LF.multiply(RF, llvm::APFloat::rmNearestTiesToEven);
            return fromApFloat(ResultType, LF, IsF32);
        case hir::HirBinaryOpKind::Div:
            LF.divide(RF, llvm::APFloat::rmNearestTiesToEven);
            return fromApFloat(ResultType, LF, IsF32);
        case hir::HirBinaryOpKind::Eq:
            return ComptimeValue::makeBool(BoolType, LF.compare(RF) == llvm::APFloat::cmpEqual);
        case hir::HirBinaryOpKind::Ne:
            return ComptimeValue::makeBool(BoolType, LF.compare(RF) != llvm::APFloat::cmpEqual);
        case hir::HirBinaryOpKind::Lt:
            return ComptimeValue::makeBool(BoolType, LF.compare(RF) == llvm::APFloat::cmpLessThan);
        case hir::HirBinaryOpKind::Le:
            {
                const auto C = LF.compare(RF);
                return ComptimeValue::makeBool(BoolType, C == llvm::APFloat::cmpLessThan || C == llvm::APFloat::cmpEqual);
            }
        case hir::HirBinaryOpKind::Gt:
            return ComptimeValue::makeBool(BoolType, LF.compare(RF) == llvm::APFloat::cmpGreaterThan);
        case hir::HirBinaryOpKind::Ge:
            {
                const auto C = LF.compare(RF);
                return ComptimeValue::makeBool(BoolType, C == llvm::APFloat::cmpGreaterThan || C == llvm::APFloat::cmpEqual);
            }
        default:
            return std::nullopt;
        }
    }

    std::optional<ComptimeValue> applyScalarCast(const hir::TypeTable& Types, hir::HirCastKind Cast, hir::TypeId SrcType, hir::TypeId DstType, const ComptimeValue& Value)
    {
        const hir::SemType& Src = Types.get(SrcType);
        const hir::SemType& Dst = Types.get(DstType);
        const auto& Target = Types.target();

        const auto MakeInt = [&](core::IntegerBits Bits)
        {
            return hir::isSignedIntegerType(Dst) ? ComptimeValue::makeSignedInt(DstType, std::move(Bits)) : ComptimeValue::makeUnsignedInt(DstType, std::move(Bits));
        };
        const auto ConvertInt = [&](const core::IntegerBits& Bits, bool SrcSigned) -> std::optional<ComptimeValue>
        {
            const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
            INK_RETURN_IF(DstBits == 0U, std::nullopt);
            INK_RETURN_IF(DstBits == Bits.bitWidth(), MakeInt(Bits));
            INK_TRY_OPTIONAL_ASSIGN(auto Converted, DstBits < Bits.bitWidth() ? Bits.truncate(DstBits) : (SrcSigned ? Bits.signExtend(DstBits) : Bits.zeroExtend(DstBits)));
            return MakeInt(std::move(Converted));
        };

        switch (Cast)
        {
        case hir::HirCastKind::IntExtendOrTrunc:
        case hir::HirCastKind::EnumToInt:
            INK_RETURN_IF(Value.Kind != ComptimeValueKind::SignedInt && Value.Kind != ComptimeValueKind::UnsignedInt, std::nullopt);
            return ConvertInt(Value.intValue(), Value.Kind == ComptimeValueKind::SignedInt);

        case hir::HirCastKind::FloatExtendOrTrunc:
            {
                INK_RETURN_IF((Src.Kind == hir::SemTypeKind::Float32 && Value.Kind != ComptimeValueKind::Float32) || (Src.Kind == hir::SemTypeKind::Float64 && Value.Kind != ComptimeValueKind::Float64), std::nullopt);
                INK_RETURN_IF(Dst.Kind != hir::SemTypeKind::Float32 && Dst.Kind != hir::SemTypeKind::Float64, std::nullopt);
                llvm::APFloat F = toApFloat(Value);
                bool LosesInfo = false;
                const bool ToF32 = Dst.Kind == hir::SemTypeKind::Float32;
                F.convert(ToF32 ? llvm::APFloat::IEEEsingle() : llvm::APFloat::IEEEdouble(), llvm::APFloat::rmNearestTiesToEven, &LosesInfo);
                return fromApFloat(DstType, F, ToF32);
            }

        case hir::HirCastKind::IntToFloat:
            {
                INK_RETURN_IF(Value.Kind != ComptimeValueKind::SignedInt && Value.Kind != ComptimeValueKind::UnsignedInt, std::nullopt);
                INK_RETURN_IF(Dst.Kind != hir::SemTypeKind::Float32 && Dst.Kind != hir::SemTypeKind::Float64, std::nullopt);
                const bool ToF32 = Dst.Kind == hir::SemTypeKind::Float32;
                const bool SrcSigned = Value.Kind == ComptimeValueKind::SignedInt;
                llvm::APFloat F(ToF32 ? llvm::APFloat::IEEEsingle() : llvm::APFloat::IEEEdouble());
                F.convertFromAPInt(toApInt(Value.intValue()), SrcSigned, llvm::APFloat::rmNearestTiesToEven);
                return fromApFloat(DstType, F, ToF32);
            }

        case hir::HirCastKind::FloatToIntSaturating:
            {
                INK_RETURN_IF((Src.Kind == hir::SemTypeKind::Float32 && Value.Kind != ComptimeValueKind::Float32) || (Src.Kind == hir::SemTypeKind::Float64 && Value.Kind != ComptimeValueKind::Float64), std::nullopt);
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                INK_RETURN_IF(DstBits == 0U, std::nullopt);
                const bool DstSigned = hir::isSignedIntegerType(Dst);
                const llvm::APFloat F = toApFloat(Value);
                if (F.isNaN())
                {
                    INK_TRY_OPTIONAL_ASSIGN(auto Zero, core::IntegerBits::fromUnsigned(DstBits, 0U));
                    return MakeInt(std::move(Zero));
                }
                llvm::APSInt Res(DstBits, !DstSigned);
                bool IsExact = false;
                F.convertToInteger(Res, llvm::APFloat::rmTowardZero, &IsExact);
                INK_TRY_OPTIONAL_ASSIGN(auto Bits, fromApInt(Res));
                return MakeInt(std::move(Bits));
            }

        case hir::HirCastKind::BoolToInt:
            {
                INK_RETURN_IF(Value.Kind != ComptimeValueKind::Bool, std::nullopt);
                const std::uint32_t DstBits = hir::integerBitWidth(Dst, Target);
                INK_TRY_OPTIONAL_ASSIGN(auto Bits, core::IntegerBits::fromUnsigned(DstBits, Value.boolValue() ? 1U : 0U));
                return MakeInt(std::move(Bits));
            }

        case hir::HirCastKind::CharToInt:
            {
                INK_RETURN_IF(Value.Kind != ComptimeValueKind::Char, std::nullopt);
                INK_TRY_OPTIONAL_ASSIGN(const auto CodePoint, core::IntegerBits::fromUnsigned(hir::CharStorageBits, Value.charValue()));
                return ConvertInt(CodePoint, false);
            }

        case hir::HirCastKind::U8ToChar:
            INK_RETURN_IF(Value.Kind != ComptimeValueKind::UnsignedInt, std::nullopt);
            return ComptimeValue::makeChar(DstType, static_cast<char32_t>(Value.intValue().tryGetUInt64().value_or(0U)));

        case hir::HirCastKind::BitCast:
            INK_RETURN_IF(SrcType == DstType, Value);
            if (hir::isFloatType(Src) && hir::isIntegerType(Dst) && hir::integerBitWidth(Dst, Target) == Src.BitWidth)
            {
                const bool IsF32 = Src.Kind == hir::SemTypeKind::Float32;
                INK_RETURN_IF(Value.Kind != (IsF32 ? ComptimeValueKind::Float32 : ComptimeValueKind::Float64), std::nullopt);
                const std::uint64_t Raw = IsF32 ? static_cast<std::uint64_t>(Value.Float32Bits) : Value.Float64Bits;
                INK_TRY_OPTIONAL_ASSIGN(auto Bits, core::IntegerBits::fromUnsigned(Src.BitWidth, Raw));
                return MakeInt(std::move(Bits));
            }
            INK_RETURN_IF(!hir::isIntegerType(Src) || (Value.Kind != ComptimeValueKind::SignedInt && Value.Kind != ComptimeValueKind::UnsignedInt), std::nullopt);
            if (hir::isFloatType(Dst) && Value.intValue().bitWidth() == Dst.BitWidth)
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto Raw, Value.intValue().tryGetUInt64());
                INK_RETURN_IF(Dst.Kind == hir::SemTypeKind::Float32, ComptimeValue::makeFloat32Bits(DstType, static_cast<std::uint32_t>(Raw)));
                return ComptimeValue::makeFloat64Bits(DstType, Raw);
            }
            INK_RETURN_IF(hir::isIntegerType(Dst) && Value.intValue().bitWidth() == hir::integerBitWidth(Dst, Target), MakeInt(Value.intValue()));
            return std::nullopt;

        default:
            return std::nullopt;
        }
    }
} // namespace ink::sema
