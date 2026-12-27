#ifndef INK_SEMA_REFLECT_RUNTIME_REFLECT_PLAN_H
#define INK_SEMA_REFLECT_RUNTIME_REFLECT_PLAN_H

#include "ink/hir/types.h"

#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    // Matches std.builtin.TypeKind ordinals (docs/semantic/10-reflection.md#reflect-type-kind).
    enum class ReflectTypeKind : std::uint32_t
    {
        Int = 0,
        UInt = 1,
        Float = 2,
        Bool = 3,
        Char = 4,
        String = 5,
        Struct = 6,
        Class = 7,
        Union = 8,
        Enum = 9,
        Interface = 10,
        Array = 11,
        Slice = 12,
        MutSlice = 13,
        Tuple = 14,
        Ptr = 15,
        ConstPtr = 16,
        Ref = 17,
        ConstRef = 18,
        Func = 19,
        Closure = 20,
        Opaque = 21,
        Void = 22,
        MetaType = 23,
        Code = 24,
    };

    enum class ReflectMetadataLinkage : std::uint8_t
    {
        LocalInternal,
        ExternalStrong,
        ExternalWeak,
        ExternalDecl,
    };

    struct InterfaceIndexEntryRecord
    {
            hir::TypeId InterfaceType;
            std::uint64_t InterfaceTypeKeyHash64 = 0;
            std::vector<std::uint8_t> InterfaceTypeKeyBytes;
    };

    struct TypeDescRecord
    {
            hir::TypeId TargetType;
            std::uint32_t TypeKindOrdinal = 0;
            hir::TypeId DirectBaseType;
            std::uint64_t TypeKeyHash64 = 0;
            std::vector<std::uint8_t> TypeKeyBytes;
            std::uint64_t Size = 0;
            std::uint64_t Align = 1;
            bool HasRttiMetadata = false;
            ReflectMetadataLinkage Linkage = ReflectMetadataLinkage::LocalInternal;
            std::vector<InterfaceIndexEntryRecord> InterfaceIndex;
    };

    // Stage 3 populates basic TypeDesc and sorted InterfaceIndex records for reachable runtime types.
    // Full #[reflect] RTTI member/tag tables are added in Stage 6.
    class RuntimeReflectPlan final
    {
        public:
            RuntimeReflectPlan() = default;

            bool empty() const noexcept
            {
                return EmittedTypes.empty() && TypeDescs.empty();
            }

            const std::vector<hir::TypeId>& emittedTypes() const noexcept
            {
                return EmittedTypes;
            }

            std::span<const TypeDescRecord> typeDescs() const noexcept
            {
                return TypeDescs;
            }

            const TypeDescRecord* findTypeDesc(hir::TypeId Type) const noexcept
            {
                const auto It = TypeDescIndex.find(Type);
                return It != TypeDescIndex.end() ? &TypeDescs[It->second] : nullptr;
            }

            void addEmittedType(hir::TypeId Type)
            {
                EmittedTypes.push_back(Type);
            }

            void addTypeDesc(TypeDescRecord Record)
            {
                const auto Target = Record.TargetType;
                if (const auto It = TypeDescIndex.find(Target); It != TypeDescIndex.end())
                {
                    TypeDescs[It->second] = std::move(Record);
                    return;
                }
                TypeDescIndex.emplace(Target, TypeDescs.size());
                EmittedTypes.push_back(Target);
                TypeDescs.push_back(std::move(Record));
            }

        private:
            std::vector<hir::TypeId> EmittedTypes;
            std::vector<TypeDescRecord> TypeDescs;
            std::unordered_map<hir::TypeId, std::size_t> TypeDescIndex;
    };
} // namespace ink::sema

#endif
