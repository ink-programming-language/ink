#ifndef INK_SEMA_RESOLVE_OPERATOR_PROTOCOL_H
#define INK_SEMA_RESOLVE_OPERATOR_PROTOCOL_H

#include "ink/frontend/ast/ast_common.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>

namespace ink::sema
{
    enum class ProtocolFamily : std::uint8_t
    {
        Reserved,
        Unary,
        Deref,
        Binary,
        Predicate,
        InPlace,
        Factory,
        ListPush,
        MapInsert,
        Finish,
    };

    enum class ProtocolMethod : std::uint8_t
    {
#define INK_PROTOCOL_METHOD(Id, ...) Id,
#include "ink/sema/resolve/protocol_method.def"
#undef INK_PROTOCOL_METHOD
        Count,
    };

    struct ProtocolDescriptor
    {
            std::string_view Name;
            ProtocolFamily Family;
    };

    inline constexpr ProtocolDescriptor ProtocolMethods[] = {
#define INK_PROTOCOL_METHOD(Id, Name, Family) {Name, ProtocolFamily::Family},
#include "ink/sema/resolve/protocol_method.def"
#undef INK_PROTOCOL_METHOD
    };

    constexpr std::string_view protocolName(ProtocolMethod Method) noexcept
    {
        const auto Index = static_cast<std::size_t>(Method);
        return Index < std::size(ProtocolMethods) ? ProtocolMethods[Index].Name : std::string_view{};
    }

    constexpr ProtocolFamily protocolFamily(ProtocolMethod Method) noexcept
    {
        const auto Index = static_cast<std::size_t>(Method);
        return Index < std::size(ProtocolMethods) ? ProtocolMethods[Index].Family : ProtocolFamily::Reserved;
    }

    constexpr ProtocolMethod findProtocolMethod(std::string_view Name) noexcept
    {
        const auto It = std::ranges::find(ProtocolMethods, Name, &ProtocolDescriptor::Name);
        return static_cast<ProtocolMethod>(It - std::begin(ProtocolMethods));
    }

    constexpr std::optional<std::size_t> collectionMethodArity(ProtocolFamily Family) noexcept
    {
        switch (Family)
        {
        case ProtocolFamily::Factory:
        case ProtocolFamily::ListPush:
            return 1U;
        case ProtocolFamily::MapInsert:
            return 2U;
        case ProtocolFamily::Finish:
            return 0U;
        default:
            return std::nullopt;
        }
    }

    struct BinaryProtocol
    {
            frontend::ast::BinaryOpKind Op;
            ProtocolMethod Method;
            ProtocolMethod InPlace = ProtocolMethod::Count;
    };

    inline constexpr BinaryProtocol BinaryProtocols[] = {
        {frontend::ast::BinaryOpKind::Add, ProtocolMethod::Add, ProtocolMethod::InPlaceAdd},
        {frontend::ast::BinaryOpKind::Sub, ProtocolMethod::Sub, ProtocolMethod::InPlaceSub},
        {frontend::ast::BinaryOpKind::Mul, ProtocolMethod::Mul, ProtocolMethod::InPlaceMul},
        {frontend::ast::BinaryOpKind::Div, ProtocolMethod::Div, ProtocolMethod::InPlaceDiv},
        {frontend::ast::BinaryOpKind::Mod, ProtocolMethod::Mod, ProtocolMethod::InPlaceMod},
        {frontend::ast::BinaryOpKind::BitAnd, ProtocolMethod::BitAnd, ProtocolMethod::InPlaceBitAnd},
        {frontend::ast::BinaryOpKind::BitOr, ProtocolMethod::BitOr, ProtocolMethod::InPlaceBitOr},
        {frontend::ast::BinaryOpKind::BitXor, ProtocolMethod::BitXor, ProtocolMethod::InPlaceBitXor},
        {frontend::ast::BinaryOpKind::ShiftLeft, ProtocolMethod::ShiftLeft, ProtocolMethod::InPlaceShiftLeft},
        {frontend::ast::BinaryOpKind::ShiftRight, ProtocolMethod::ShiftRight, ProtocolMethod::InPlaceShiftRight},
        {frontend::ast::BinaryOpKind::Equal, ProtocolMethod::Equal},
        {frontend::ast::BinaryOpKind::NotEqual, ProtocolMethod::Equal},
        {frontend::ast::BinaryOpKind::Less, ProtocolMethod::Less},
        {frontend::ast::BinaryOpKind::LessEqual, ProtocolMethod::LessEqual},
        {frontend::ast::BinaryOpKind::Greater, ProtocolMethod::Greater},
        {frontend::ast::BinaryOpKind::GreaterEqual, ProtocolMethod::GreaterEqual},
        {frontend::ast::BinaryOpKind::In, ProtocolMethod::Contains},
        {frontend::ast::BinaryOpKind::NotIn, ProtocolMethod::Contains},
    };

    struct UnaryProtocol
    {
            frontend::ast::UnaryOpKind Op;
            ProtocolMethod Method;
    };

    inline constexpr UnaryProtocol UnaryProtocols[] = {
        {frontend::ast::UnaryOpKind::Deref, ProtocolMethod::Deref},
        {frontend::ast::UnaryOpKind::Plus, ProtocolMethod::Pos},
        {frontend::ast::UnaryOpKind::Minus, ProtocolMethod::Neg},
        {frontend::ast::UnaryOpKind::BitNot, ProtocolMethod::BitNot},
    };

    constexpr const BinaryProtocol* binaryProtocol(frontend::ast::BinaryOpKind Op) noexcept
    {
        const auto It = std::ranges::find(BinaryProtocols, Op, &BinaryProtocol::Op);
        return It == std::end(BinaryProtocols) ? nullptr : It;
    }

    constexpr std::string_view unaryProtocol(frontend::ast::UnaryOpKind Op) noexcept
    {
        const auto It = std::ranges::find(UnaryProtocols, Op, &UnaryProtocol::Op);
        return It == std::end(UnaryProtocols) ? std::string_view{} : protocolName(It->Method);
    }

    static_assert([]()
                  {
                      for (std::size_t I = 0; I < std::size(ProtocolMethods); ++I)
                      {
                          const auto Id = static_cast<ProtocolMethod>(I);
                          if (protocolName(Id).empty() || findProtocolMethod(protocolName(Id)) != Id)
                          {
                              return false;
                          }
                          const auto Kind = protocolFamily(Id);
                          if ((Kind == ProtocolFamily::Unary || Kind == ProtocolFamily::Deref) && !std::ranges::contains(UnaryProtocols, Id, &UnaryProtocol::Method))
                          {
                              return false;
                          }
                          if ((Kind == ProtocolFamily::Binary || Kind == ProtocolFamily::Predicate) && !std::ranges::contains(BinaryProtocols, Id, &BinaryProtocol::Method))
                          {
                              return false;
                          }
                          if (Kind == ProtocolFamily::InPlace && !std::ranges::contains(BinaryProtocols, Id, &BinaryProtocol::InPlace))
                          {
                              return false;
                          }
                      }
                      for (const auto& Entry : UnaryProtocols)
                      {
                          const auto Kind = protocolFamily(Entry.Method);
                          if (unaryProtocol(Entry.Op) != protocolName(Entry.Method) || (Kind != ProtocolFamily::Unary && Kind != ProtocolFamily::Deref) || std::ranges::count(UnaryProtocols, Entry.Op, &UnaryProtocol::Op) != 1)
                          {
                              return false;
                          }
                      }
                      for (const auto& Entry : BinaryProtocols)
                      {
                          const auto Kind = protocolFamily(Entry.Method);
                          if (binaryProtocol(Entry.Op) != &Entry || (Kind != ProtocolFamily::Binary && Kind != ProtocolFamily::Predicate) || (Entry.InPlace != ProtocolMethod::Count && protocolFamily(Entry.InPlace) != ProtocolFamily::InPlace))
                          {
                              return false;
                          }
                      }
                      return true;
                  }());
} // namespace ink::sema

#endif
