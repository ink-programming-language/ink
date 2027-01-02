#ifndef INK_SEMA_TYPES_TYPE_KEY_ENCODER_H
#define INK_SEMA_TYPES_TYPE_KEY_ENCODER_H

#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    struct ComptimeValue;

    struct EncodedTypeKey
    {
            std::vector<std::uint8_t> Bytes;
            std::uint64_t Hash64 = 0;
    };

    class TypeKeyEncoder final
    {
        public:
            explicit TypeKeyEncoder(SemaSession& Session);
            explicit TypeKeyEncoder(const SemaSession& Session);

            [[nodiscard]] bool belongsTo(const SemaSession& Owner) const noexcept
            {
                return &Session == &Owner;
            }

            // Pure read-only encoding: reads the session cache without mutating it.
            EncodedTypeKey encodeType(hir::TypeId CanonicalType) const;
            // Encodes and stores the result in SemaSession's type-key cache.
            EncodedTypeKey encodeAndCacheType(hir::TypeId CanonicalType);
            std::vector<std::uint8_t> encodeDeclPath(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey) const;
            // Assign disambiguators over the full definition order, before reachability filtering.
            [[nodiscard]] bool prepareStableDeclKeys(std::span<const ModuleId> PackageModules);
            // Assign disambiguators for declarations expanded under one concrete host instance.
            [[nodiscard]] bool prepareInstantiatedStableDeclKeys(ModuleId Module, const hir::MonomorphKey* HostInstanceKey);
            // Empty on malformed or missing declaration provenance.
            std::vector<std::uint8_t> encodeStableDeclKey(hir::DefId DeclDef) const;
            static std::optional<std::uint32_t> decodeStableDeclOrdinal(std::span<const std::uint8_t> StableDeclKeyBytes) noexcept;
            std::vector<std::uint8_t> encodeInstanceKey(const hir::MonomorphKey* Key) const;
            static std::uint64_t computeFnv1a64(std::span<const std::uint8_t> Bytes) noexcept;

        private:
            struct KeyWriter;

            EncodedTypeKey encodeUncachedType(hir::TypeId CanonicalType) const;
            void appendTypeNode(hir::TypeId Type, KeyWriter& Writer) const;
            std::vector<std::uint8_t> encodeDeclPrefix(hir::DefId DeclDef) const;
            void appendDeclChain(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey, KeyWriter& Writer, bool HostsOnly = false) const;
            void appendInstanceArguments(const hir::MonomorphKey* Instance, KeyWriter& Writer) const;
            void appendGenericArg(const hir::GenericArg& Arg, KeyWriter& Writer) const;
            void appendConstValuePayload(const ComptimeValue& Value, hir::TypeId ValType, KeyWriter& Writer) const;

            const SemaSession& Session;
            SemaSession* MutableSession = nullptr;
            std::unordered_map<std::uint64_t, std::uint32_t> LocalStableOrdinals;
    };
} // namespace ink::sema

#endif
