#include "ink/codegen/global_data_emitter.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"

#include <llvm/Analysis/ConstantFolding.h>
#include <llvm/IR/Constants.h>

#include <algorithm>
#include <vector>

namespace ink::codegen
{
    namespace
    {
        bool containsRelocation(const sema::ComptimeValue& Value)
        {
            switch (Value.Kind)
            {
            case sema::ComptimeValueKind::String:
            case sema::ComptimeValueKind::FuncSym:
            case sema::ComptimeValueKind::StaticGlobalAddr:
                return true;
            case sema::ComptimeValueKind::StaticGlobalSlice:
                return Value.globalSliceValue().Length != 0U;
            default:
                return std::ranges::any_of(Value.Elements, containsRelocation);
            }
        }

        bool hasSize(const llvm::DataLayout& Layout, llvm::Type* Type, std::uint64_t Size)
        {
            return Type && Type->isSized() && Layout.getTypeAllocSize(Type).getFixedValue() == Size;
        }
    } // namespace

    llvm::Type* GlobalDataEmitter::planInitializerType(hir::ConstValId ValId, hir::TypeId ExpectedType)
    {
        INK_RETURN_IF(!ValId.valid() || ValId.Index >= Session.constValPool().size(), nullptr);
        return planInitializerType(Session.constValPool().get(ValId), ExpectedType);
    }

    llvm::Type* GlobalDataEmitter::planInitializerType(const sema::ComptimeValue& Value, hir::TypeId ExpectedType)
    {
        auto* Storage = Abi.lowerStorageType(ExpectedType);
        INK_RETURN_IF(!Storage || !Storage->isSized(), nullptr);
        INK_RETURN_IF(Value.Kind != sema::ComptimeValueKind::Aggregate && Value.Kind != sema::ComptimeValueKind::Union, Storage);
        const auto* Layout = Session.layoutTable().findLayout(ExpectedType);
        const auto& DL = LlvmMod.getDataLayout();
        INK_RETURN_IF(!Layout || !hasSize(DL, Storage, Layout->ByteSize), nullptr);
        const auto& Type = Session.typeTable().get(ExpectedType);
        auto& Context = LlvmMod.getContext();
        auto* Byte = llvm::Type::getInt8Ty(Context);
        std::vector<llvm::Type*> Members;
        if (Layout->IsUnion)
        {
            const auto Active = Value.ActiveUnionFieldIndex;
            INK_RETURN_IF(Value.Kind != sema::ComptimeValueKind::Union || Active >= Layout->Fields.size() || Value.Elements.size() != 1U, nullptr);
            const auto& Field = Layout->Fields[Active];
            auto* Payload = planInitializerType(Value.Elements.front(), Field.FieldType);
            INK_RETURN_IF(Field.ByteOffset != 0U || Field.ByteSize > Layout->ByteSize || !hasSize(DL, Payload, Field.ByteSize), nullptr);
            INK_RETURN_IF(!containsRelocation(Value), Storage);
            // Keep symbolic addresses in typed slots. The ordinary runtime view of
            // this same global is still the type's fixed-width byte array.
            Members.push_back(Payload);
            if (Field.ByteSize < Layout->ByteSize)
            {
                Members.push_back(llvm::ArrayType::get(Byte, Layout->ByteSize - Field.ByteSize));
            }
            return llvm::StructType::get(Context, Members, true);
        }

        INK_RETURN_IF(Value.Kind != sema::ComptimeValueKind::Aggregate, nullptr);
        if (Type.Kind == hir::SemTypeKind::Array)
        {
            INK_RETURN_IF(Value.Elements.size() != (Value.IsArrayRepeat ? 1U : Type.ArrayCount), nullptr);
            INK_RETURN_IF(Type.ArrayCount == 0U, Value.IsArrayRepeat ? nullptr : Storage);
            INK_RETURN_IF(Layout->ByteSize % Type.ArrayCount != 0U, nullptr);
            for (const auto& Element : Value.Elements)
            {
                auto* ElementType = planInitializerType(Element, Type.ElementType);
                INK_RETURN_IF(!hasSize(DL, ElementType, Layout->ByteSize / Type.ArrayCount), nullptr);
                Members.push_back(ElementType);
            }
            // A heterogeneous union array cannot use one LLVM element type.
            // Equal allocation sizes preserve the original stride either way.
            if (std::ranges::all_of(Members, [&](auto* T)
                                    {
                                        return T == Members.front();
                                    }))
            {
                return llvm::ArrayType::get(Members.front(), Type.ArrayCount);
            }
            return llvm::StructType::get(Context, Members, true);
        }

        INK_RETURN_IF(Value.Elements.size() != Layout->Fields.size(), nullptr);
        INK_RETURN_IF(Layout->Fields.empty(), Storage);
        std::uint64_t End = 0U;
        for (std::size_t I = 0; I < Layout->Fields.size(); ++I)
        {
            const auto& Field = Layout->Fields[I];
            auto* Member = planInitializerType(Value.Elements[I], Field.FieldType);
            INK_RETURN_IF(!hasSize(DL, Member, Field.ByteSize), nullptr);
            if (Field.ByteOffset > End)
            {
                Members.push_back(llvm::ArrayType::get(Byte, Field.ByteOffset - End));
            }
            Members.push_back(Member);
            End = Field.ByteOffset + Field.ByteSize;
        }
        if (Layout->ByteSize > End)
        {
            Members.push_back(llvm::ArrayType::get(Byte, Layout->ByteSize - End));
        }
        return llvm::StructType::get(Context, Members, true);
    }

    llvm::Constant* GlobalDataEmitter::lowerAggregate(const sema::ComptimeValue& Value, hir::TypeId ExpectedType, llvm::Type* PlannedType)
    {
        const auto& Type = Session.typeTable().get(ExpectedType);
        const auto* Layout = Session.layoutTable().findLayout(ExpectedType);
        INK_RETURN_IF(!Layout, nullptr);
        INK_RETURN_IF(Value.Elements.empty(), llvm::Constant::getNullValue(PlannedType));
        auto* Record = llvm::dyn_cast<llvm::StructType>(PlannedType);
        std::vector<llvm::Constant*> Members;
        if (Layout->IsUnion)
        {
            const auto& Field = Layout->Fields[Value.ActiveUnionFieldIndex];
            auto* PayloadTy = Record ? Record->getElementType(0U) : Abi.lowerStorageType(Field.FieldType);
            auto* Payload = lowerMaterializedConst(Value.Elements.front(), Field.FieldType, PayloadTy);
            INK_RETURN_IF(!Payload, nullptr);
            if (!Record)
            {
                // Only non-symbolic payloads use a byte view. Fold according to
                // the module data layout rather than the compiler host's endian.
                const auto& DL = LlvmMod.getDataLayout();
                auto* Byte = llvm::Type::getInt8Ty(LlvmMod.getContext());
                for (std::uint64_t I = 0; I < Field.ByteSize; ++I)
                {
                    auto* Part = llvm::ConstantFoldLoadFromConst(Payload, Byte, llvm::APInt(DL.getIndexSizeInBits(0), I), DL);
                    INK_RETURN_IF(!Part, nullptr);
                    Members.push_back(Part);
                }
                Members.resize(Layout->ByteSize, llvm::Constant::getNullValue(Byte));
                return llvm::ConstantArray::get(llvm::cast<llvm::ArrayType>(PlannedType), Members);
            }
            Members.push_back(Payload);
            if (Record->getNumElements() == 2U)
            {
                Members.push_back(llvm::Constant::getNullValue(Record->getElementType(1U)));
            }
        }
        else if (Type.Kind == hir::SemTypeKind::Array)
        {
            auto* Array = llvm::dyn_cast<llvm::ArrayType>(PlannedType);
            for (std::size_t I = 0U; I < Value.Elements.size(); ++I)
            {
                auto* ElementTy = Array ? Array->getElementType() : Record->getElementType(static_cast<unsigned>(I));
                auto* Element = lowerMaterializedConst(Value.Elements[I], Type.ElementType, ElementTy);
                INK_RETURN_IF(!Element, nullptr);
                Members.push_back(Element);
            }
            if (Array)
            {
                if (Value.IsArrayRepeat)
                {
                    INK_RETURN_IF(Members.front()->isNullValue(), llvm::Constant::getNullValue(Array));
                    Members.resize(Type.ArrayCount, Members.front());
                }
                return llvm::ConstantArray::get(Array, Members);
            }
        }
        else
        {
            INK_RETURN_IF(!Record, nullptr);
            std::uint64_t End = 0U;
            for (std::size_t I = 0U; I < Value.Elements.size(); ++I)
            {
                const auto& Field = Layout->Fields[I];
                if (Field.ByteOffset > End)
                {
                    Members.push_back(llvm::Constant::getNullValue(Record->getElementType(static_cast<unsigned>(Members.size()))));
                }
                auto* Member = lowerMaterializedConst(Value.Elements[I], Field.FieldType, Record->getElementType(static_cast<unsigned>(Members.size())));
                INK_RETURN_IF(!Member, nullptr);
                Members.push_back(Member);
                End = Field.ByteOffset + Field.ByteSize;
            }
            if (End < Layout->ByteSize)
            {
                Members.push_back(llvm::Constant::getNullValue(Record->getElementType(static_cast<unsigned>(Members.size()))));
            }
        }
        return llvm::ConstantStruct::get(Record, Members);
    }
} // namespace ink::codegen
