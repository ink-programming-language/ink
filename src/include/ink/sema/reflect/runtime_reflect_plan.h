#ifndef INK_SEMA_REFLECT_RUNTIME_REFLECT_PLAN_H
#define INK_SEMA_REFLECT_RUNTIME_REFLECT_PLAN_H

#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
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

    enum class RuntimeTagTargetKind : std::uint8_t
    {
        Type = 0,
        Field = 1,
        Method = 2,
        Variant = 3,
    };

    struct RuntimeTagRecord
    {
            std::string AttrName;
            RuntimeTagTargetKind TargetKind = RuntimeTagTargetKind::Type;
            std::uint64_t TargetIdentityKeyHash64 = 0;
            std::vector<std::uint8_t> TargetIdentityKeyBytes;
            hir::TypeId RecordType;
            std::uint64_t RecordTypeKeyHash64 = 0;
            std::vector<std::uint8_t> RecordTypeKeyBytes;
            bool TagTypeHasRtti = false;
            hir::ConstValId MaterializedRecordConst;
            std::uint32_t TypeOccurrence = 0;
    };

    struct RuntimeFieldRecord
    {
            std::string Name;
            hir::TypeId QueryHostType;
            std::uint64_t QueryHostTypeKeyHash64 = 0;
            std::vector<std::uint8_t> QueryHostTypeKeyBytes;
            hir::TypeId FieldType;
            hir::TypeId OwnerType;
            std::uint64_t FieldTypeKeyHash64 = 0;
            std::vector<std::uint8_t> FieldTypeKeyBytes;
            std::uint64_t OwnerTypeKeyHash64 = 0;
            std::vector<std::uint8_t> OwnerTypeKeyBytes;
            std::uint64_t Offset = 0;
            std::uint64_t Size = 0;
            std::uint64_t EffectiveAlign = 1;
            bool FieldTypeHasRtti = false;
            bool IsPublic = false;
            bool IsConst = false;
            bool IsMutable = false;
            bool IsPacked = false;
            bool IsRef = false;
            std::vector<RuntimeTagRecord> Tags;
    };

    struct RuntimeMethodRecord
    {
            std::string Name;
            hir::TypeId QueryHostType;
            std::uint64_t QueryHostTypeKeyHash64 = 0;
            std::vector<std::uint8_t> QueryHostTypeKeyBytes;
            hir::ResolvedMethodRef SelectedMethod;
            hir::TypeId DeclaringOwnerType;
            std::uint64_t DeclIdentityKeyHash64 = 0;
            std::vector<std::uint8_t> DeclIdentityKey;
            hir::TypeId SourceInterface;
            std::uint64_t SourceIfaceKeyHash64 = 0;
            std::vector<std::uint8_t> SourceIfaceKeyBytes;
            bool SourceIfaceHasRtti = false;
            bool IsPublic = false;
            bool IsStatic = false;
            bool IsVirtual = false;
            std::uint32_t ParamCount = 0;
            std::vector<RuntimeTagRecord> Tags;
    };

    struct RuntimeVariantRecord
    {
            std::string Name;
            hir::TypeId EnumType;
            std::uint64_t EnumTypeKeyHash64 = 0;
            std::vector<std::uint8_t> EnumTypeKeyBytes;
            bool IsSigned = true;
            std::int64_t SignedVal = 0;
            std::uint64_t UnsignedVal = 0;
            std::vector<RuntimeTagRecord> Tags;
    };

    struct RuntimeTypeMetadataRecord
    {
            hir::TypeId TargetType;
            ReflectMetadataLinkage Linkage = ReflectMetadataLinkage::LocalInternal;
            std::string CanonicalName;
            std::uint32_t TypeKindOrdinal = 0;
            std::uint64_t Size = 0;
            std::uint64_t Align = 0;
            std::uint64_t TypeKeyHash64 = 0;
            std::vector<std::uint8_t> TypeKeyBytes;
            hir::TypeId DirectBaseReflectType;
            std::vector<hir::TypeId> DirectReflectInterfaces;
            std::vector<hir::TypeId> AllReflectInterfaces;
            std::optional<bool> TagStorageIsSigned;
            std::vector<RuntimeFieldRecord> Fields;
            std::vector<RuntimeMethodRecord> Methods;
            std::vector<RuntimeVariantRecord> Variants;
            std::vector<RuntimeTagRecord> Tags;
            bool IsStaticCompilerEmitted = true;
    };

    class RuntimeReflectPlan final
    {
        public:
            RuntimeReflectPlan() = default;

            bool empty() const noexcept
            {
                return EmittedTypes.empty() && TypeDescs.empty() && TypeMetadatas.empty();
            }

            const std::vector<hir::TypeId>& emittedTypes() const noexcept
            {
                return EmittedTypes;
            }

            std::span<const TypeDescRecord> typeDescs() const noexcept
            {
                return TypeDescs;
            }

            std::span<const RuntimeTypeMetadataRecord> typeMetadatas() const noexcept
            {
                return TypeMetadatas;
            }

            const TypeDescRecord* findTypeDesc(hir::TypeId Type) const noexcept
            {
                const auto It = TypeDescIndex.find(Type);
                return It != TypeDescIndex.end() ? &TypeDescs[It->second] : nullptr;
            }

            const RuntimeTypeMetadataRecord* findTypeMetadata(hir::TypeId Type) const noexcept
            {
                const auto It = TypeMetaIndex.find(Type);
                return It != TypeMetaIndex.end() ? &TypeMetadatas[It->second] : nullptr;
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

            void addTypeMetadata(RuntimeTypeMetadataRecord Record)
            {
                const auto Target = Record.TargetType;
                if (const auto It = TypeMetaIndex.find(Target); It != TypeMetaIndex.end())
                {
                    TypeMetadatas[It->second] = std::move(Record);
                    return;
                }
                TypeMetaIndex.emplace(Target, TypeMetadatas.size());
                TypeMetadatas.push_back(std::move(Record));
            }

        private:
            std::vector<hir::TypeId> EmittedTypes;
            std::vector<TypeDescRecord> TypeDescs;
            std::vector<RuntimeTypeMetadataRecord> TypeMetadatas;
            std::unordered_map<hir::TypeId, std::size_t> TypeDescIndex;
            std::unordered_map<hir::TypeId, std::size_t> TypeMetaIndex;
    };
} // namespace ink::sema

#endif
