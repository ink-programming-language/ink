#include "ink/sema/types/nominal_checker.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    namespace
    {
        using hir::SemTypeKind;
        using hir::TypeFlags;
        using hir::TypeId;

        bool permitsImplicitCopy(const hir::NominalTypeInfo& Info, const DeclAttrSummary* Attrs)
        {
            return !(Attrs && Attrs->IsNonCopyable) && !Info.HasUserDeinit && !Info.HasUserCopyCtor && !Info.HasUserCopyAssign && !Info.HasUserMoveAssign;
        }

        // mem-union-plain is stricter than unmanaged. In particular it does
        // not admit enums, tuples or a single-slot Ink function pointer.
        bool plainField(const SemaSession& Session, TypeId Type)
        {
            const auto& Table = Session.typeTable();
            std::vector<TypeId> Work{Type};
            std::unordered_set<TypeId> Seen;
            while (!Work.empty())
            {
                const auto Id = Work.back();
                Work.pop_back();
                if (!Seen.insert(Id).second)
                {
                    continue;
                }
                const auto& Value = Table.get(Id);
                INK_RETURN_IF(!hir::hasTypeFlag(Value.Flags, TypeFlags::IsUnmanaged), false);
                if (hir::isNumericScalarType(Value) || Value.Kind == SemTypeKind::Bool || Value.Kind == SemTypeKind::Char)
                {
                    continue;
                }
                switch (Value.Kind)
                {
                case SemTypeKind::Array:
                    Work.push_back(Value.ElementType);
                    break;
                case SemTypeKind::Pointer:
                    INK_RETURN_IF(hir::hasTypeFlag(Table.get(Value.ElementType).Flags, TypeFlags::IsInterface), false);
                    break;
                case SemTypeKind::Function:
                    INK_RETURN_IF(!Value.FuncSig || Value.FuncSig->Abi == hir::AbiKind::Ink, false);
                    break;
                case SemTypeKind::Nominal:
                case SemTypeKind::NominalInstance:
                    {
                        const auto* Info = Session.layoutTable().findNominalInfo(Id);
                        INK_RETURN_IF(!Info || Info->EnumTagType.valid(), false);
                        for (const auto& Field : Info->Fields)
                        {
                            INK_RETURN_IF(Field.IsConst, false);
                            Work.push_back(Field.FieldType);
                        }
                        break;
                    }
                default:
                    return false;
                }
            }
            return true;
        }
    } // namespace

    void NominalChecker::propagateFlags(std::span<const TypeId> Nominals)
    {
        auto& Table = Session.typeTable();
        std::unordered_map<TypeId, std::vector<TypeId>> Owners;
        for (const auto Type : Nominals)
        {
            const auto* Info = Session.layoutTable().findNominalInfo(Type);
            if (!Info)
            {
                continue;
            }
            if (Info->DirectBaseType.valid())
            {
                Owners[Info->DirectBaseType].push_back(Type);
            }
            for (const auto& Field : Info->Fields)
            {
                Owners[Field.FieldType].push_back(Type);
            }
            if (Table.get(Type).Kind == SemTypeKind::String)
            {
                continue;
            }
            Table.updateNominalFlags(Type, TypeFlags::None);
        }

        // Pointer cycles can propagate compile-time-only status in either
        // direction. Finish that layer before deriving positive layout traits.
        const auto Propagate = [&](bool Qualify)
        {
            std::deque<TypeId> Work(Nominals.begin(), Nominals.end());
            std::unordered_set<TypeId> Queued(Work.begin(), Work.end());
            while (!Work.empty() && !Session.options().Cancel.isCancelled())
            {
                const auto Type = Work.front();
                Work.pop_front();
                Queued.erase(Type);
                const auto& Value = Table.get(Type);
                if (Value.Kind == SemTypeKind::String)
                {
                    continue;
                }
                const auto* InfoPtr = Session.layoutTable().findNominalInfo(Type);
                if (!InfoPtr)
                {
                    continue;
                }
                const auto& Info = *InfoPtr;
                const auto* Header = Session.findLoadedDeclHeader(Value.NominalDef);
                const auto* Attrs = Session.effectiveDecodedAttrs(Value.NominalDef, Value.InstanceKey);
                auto Flags = Attrs && Attrs->IsNonMovable ? TypeFlags::IsNonMovable : TypeFlags::None;
                if (const auto WK = Session.wellKnownItems().identify(Value.NominalDef); WK.has_value() && WellKnownItems::isComptimeOnlyBuiltinKind(*WK))
                {
                    Flags |= TypeFlags::IsComptimeOnly;
                }
                const bool IsClass = Header->Kind == SemDeclKind::Class;
                const bool IsInterface = Header->Kind == SemDeclKind::Interface;
                bool Trivial = !IsClass && !IsInterface && !Info.HasUserDeinit;
                bool Unmanaged = !IsClass && !IsInterface && permitsImplicitCopy(Info, Attrs);
                if (Info.DirectBaseType.valid())
                {
                    const auto BaseFlags = Table.get(Info.DirectBaseType).Flags;
                    Flags |= BaseFlags & (TypeFlags::IsComptimeOnly | TypeFlags::IsNonMovable | TypeFlags::HasInteriorMutability);
                }
                for (const auto& Field : Info.Fields)
                {
                    const auto Child = Table.get(Field.FieldType).Flags;
                    Flags |= Child & (TypeFlags::IsComptimeOnly | TypeFlags::IsNonMovable | TypeFlags::HasInteriorMutability);
                    if (Field.IsMutableAttr)
                    {
                        Flags |= TypeFlags::HasInteriorMutability;
                    }
                    Trivial &= hir::hasTypeFlag(Child, TypeFlags::HasTrivialDrop);
                    Unmanaged &= hir::hasTypeFlag(Child, TypeFlags::IsUnmanaged);
                }
                if (Qualify && Trivial)
                {
                    Flags |= TypeFlags::HasTrivialDrop;
                    if (Unmanaged && !hir::hasTypeFlag(Flags, TypeFlags::IsComptimeOnly | TypeFlags::IsNonMovable | TypeFlags::HasInteriorMutability))
                    {
                        if (Header->Kind != SemDeclKind::Union)
                        {
                            Flags |= TypeFlags::IsUnmanaged;
                        }
                        else if (std::ranges::all_of(Info.Fields, [&](const hir::FieldMeta& Field)
                                                     {
                                                         return !Field.IsConst && plainField(Session, Field.FieldType);
                                                     }))
                        {
                            Flags |= TypeFlags::IsPlainUnion | TypeFlags::IsUnmanaged;
                        }
                    }
                }
                const auto Previous = Value.Flags;
                Table.updateNominalFlags(Type, Flags);
                if (Previous == Value.Flags)
                {
                    continue;
                }
                const auto EnqueueOwners = [&](TypeId Changed)
                {
                    if (const auto It = Owners.find(Changed); It != Owners.end())
                    {
                        for (const auto Owner : It->second)
                        {
                            if (Queued.insert(Owner).second)
                            {
                                Work.push_back(Owner);
                            }
                        }
                    }
                };
                EnqueueOwners(Type);
                for (const auto Dependent : Table.collectDependentTypes(Type))
                {
                    EnqueueOwners(Dependent);
                }
            }
        };
        Propagate(false);
        Propagate(true);
    }
} // namespace ink::sema
