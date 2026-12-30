#ifndef INK_SEMA_SESSION_QUERY_KEY_H
#define INK_SEMA_SESSION_QUERY_KEY_H

#include "ink/core/name/name.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/hash.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <string_view>

namespace ink::sema
{
    enum class QueryKind : std::uint8_t
    {
#define INK_SEMA_QUERY(Name, KeyShape, Label) Name,
#include "ink/sema/session/query_kind.def"
#undef INK_SEMA_QUERY
    };

    namespace detail
    {
        enum class QueryKeyShape : std::uint8_t
        {
            Invalid,
            InstantiatedDecl,
            Decl,
            Type,
            Extend,
            Body,
            Protocol,
            NameProbe,
        };

        struct QueryDescriptor
        {
                QueryKeyShape Shape;
                std::string_view Label;
        };

        inline constexpr QueryDescriptor QueryDescriptors[] = {
#define INK_SEMA_QUERY(Name, KeyShape, Label) {QueryKeyShape::KeyShape, Label},
#include "ink/sema/session/query_kind.def"
#undef INK_SEMA_QUERY
        };
        inline constexpr QueryDescriptor InvalidQuery{QueryKeyShape::Invalid, "query"};

        constexpr const QueryDescriptor& queryDescriptor(QueryKind Kind) noexcept
        {
            const auto Index = static_cast<std::size_t>(Kind);
            return Index < std::size(QueryDescriptors) ? QueryDescriptors[Index] : InvalidQuery;
        }
    } // namespace detail

    enum class ProtocolOpKind : std::uint8_t
    {
        CopyConstructible = 0,
        CopyAssignable = 1,
        HasEq = 2,
        HasLt = 3,
        HasLe = 4,
        HasGt = 5,
        HasGe = 6,
        MoveAssignable = 7,
        Count,
    };

    struct QueryKey
    {
            QueryKind Kind = QueryKind::DeclSignature;
            hir::DefId TargetDef;
            hir::TypeId TargetType;
            const hir::MonomorphKey* InstanceKey = nullptr;
            ModuleId QueryingModule;
            ModuleId TemplateDefModule;
            core::Name ProbedName = core::NAME_None;
            std::uint8_t SubOpCode = 0;
            BodyLookupKey Body;

            static constexpr QueryKey makeDecl(QueryKind K, hir::DefId Def, const hir::MonomorphKey* Inst = nullptr) noexcept
            {
                using enum detail::QueryKeyShape;
                const auto Shape = detail::queryDescriptor(K).Shape;
                // ExtendValidate also has a declaration-only form, with no concrete host.
                INK_PANIC_IF(Shape != InstantiatedDecl && !((Shape == Decl || Shape == Extend) && Inst == nullptr), "invalid declaration query payload");
                QueryKey Key;
                Key.Kind = K;
                Key.TargetDef = Def;
                Key.InstanceKey = Inst;
                return Key;
            }

            static constexpr QueryKey makeType(QueryKind K, hir::TypeId Type) noexcept
            {
                INK_PANIC_IF(detail::queryDescriptor(K).Shape != detail::QueryKeyShape::Type, "invalid type query payload");
                QueryKey Key;
                Key.Kind = K;
                Key.TargetType = Type;
                return Key;
            }

            static constexpr QueryKey makeBody(BodyLookupKey Lookup) noexcept
            {
                static_assert(detail::queryDescriptor(QueryKind::LowerFuncBody).Shape == detail::QueryKeyShape::Body);
                QueryKey Key;
                Key.Kind = QueryKind::LowerFuncBody;
                Key.Body = Lookup;
                return Key;
            }

            static constexpr QueryKey makeProtocol(ProtocolOpKind Op, hir::TypeId Type, ModuleId From, ModuleId TemplateDefinition = {}) noexcept
            {
                static_assert(detail::queryDescriptor(QueryKind::ProtocolCapability).Shape == detail::QueryKeyShape::Protocol);
                QueryKey Key;
                Key.Kind = QueryKind::ProtocolCapability;
                Key.TargetType = Type;
                Key.SubOpCode = static_cast<std::uint8_t>(Op);
                Key.QueryingModule = From;
                Key.TemplateDefModule = TemplateDefinition;
                return Key;
            }

        private:
            template <typename Visitor>
            static auto visitFields(QueryKind Kind, Visitor Visit) noexcept
            {
                using detail::QueryKeyShape;
                switch (detail::queryDescriptor(Kind).Shape)
                {
                case QueryKeyShape::InstantiatedDecl:
                    return Visit(&QueryKey::TargetDef, &QueryKey::InstanceKey);
                case QueryKeyShape::Decl:
                    return Visit(&QueryKey::TargetDef);
                case QueryKeyShape::Type:
                    return Visit(&QueryKey::TargetType);
                case QueryKeyShape::Extend:
                    return Visit(&QueryKey::TargetDef, &QueryKey::TargetType, &QueryKey::InstanceKey, &QueryKey::QueryingModule);
                case QueryKeyShape::Body:
                    return Visit(&QueryKey::Body);
                case QueryKeyShape::Protocol:
                    return Visit(&QueryKey::TargetType, &QueryKey::QueryingModule, &QueryKey::TemplateDefModule, &QueryKey::SubOpCode);
                case QueryKeyShape::NameProbe:
                    return Visit(&QueryKey::QueryingModule, &QueryKey::ProbedName);
                case QueryKeyShape::Invalid:
                    break;
                }
                INK_PANIC("unhandled query kind");
            }

            template <typename Field>
            static std::size_t hashField(const Field& Value) noexcept
            {
                return std::hash<Field>{}(Value);
            }

            static std::size_t hashField(const hir::DefId& Def) noexcept
            {
                return hir::DefIdHash{}(Def);
            }

            static std::size_t hashField(const BodyLookupKey& BodyVal) noexcept
            {
                return BodyLookupKeyHash{}(BodyVal);
            }

        public:
            bool operator==(const QueryKey& Other) const noexcept
            {
                const auto Equal = [&](auto... Members)
                {
                    return ((this->*Members == Other.*Members) && ...);
                };
                return Kind == Other.Kind && visitFields(Kind, Equal);
            }

            std::size_t hash() const noexcept
            {
                const auto Hash = [this](auto... Members)
                {
                    std::size_t Seed = static_cast<std::size_t>(Kind);
                    ((Seed = core::hashCombine(Seed, hashField(this->*Members))), ...);
                    return Seed;
                };
                return visitFields(Kind, Hash);
            }
    };

    struct QueryKeyHash
    {
            std::size_t operator()(const QueryKey& Key) const noexcept
            {
                return Key.hash();
            }
    };
} // namespace ink::sema

#endif
