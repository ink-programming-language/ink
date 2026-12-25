#include "ink/sema/session/type_display.h"

#include "ink/core/name/name_pool.h"
#include "ink/sema/session/sema_session.h"

namespace ink::sema
{
    std::string formatTypeName(const SemaSession& Session, hir::TypeId Type)
    {
        if (!Type.valid())
        {
            return "<invalid>";
        }
        const hir::SemType& Info = Session.typeTable().get(Type);
        if (const auto Name = hir::TypeTable::builtinName(Info); !Name.empty())
        {
            return std::string(Name);
        }
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Pointer:
            return std::string(Info.IsConstQual ? "*const " : "*") + formatTypeName(Session, Info.ElementType);
        case hir::SemTypeKind::Reference:
            return std::string(Info.IsConstQual ? "&const " : "&") + formatTypeName(Session, Info.ElementType);
        case hir::SemTypeKind::Slice:
            return std::string(Info.IsConstQual ? "slice[" : "mut_slice[") + formatTypeName(Session, Info.ElementType) + "]";
        case hir::SemTypeKind::Array:
            return "array[" + formatTypeName(Session, Info.ElementType) + ", " + std::to_string(Info.ArrayCount) + "]";
        case hir::SemTypeKind::Tuple:
            {
                std::string Out = "tuple[";
                for (std::size_t I = 0; I < Info.TupleElements.size(); ++I)
                {
                    if (I > 0U)
                    {
                        Out.append(", ");
                    }
                    Out.append(formatTypeName(Session, Info.TupleElements[I]));
                }
                Out.push_back(']');
                return Out;
            }
        case hir::SemTypeKind::Function:
            {
                if (Info.FuncSig == nullptr)
                {
                    return "func()";
                }
                std::string Out;
                if (Info.FuncSig->Abi != hir::AbiKind::Ink)
                {
                    Out.append("#[abi(\"");
                    Out.append(hir::describeAbi(Info.FuncSig->Abi).DisplayName);
                    Out.append("\")] ");
                }
                Out.append(Info.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::FuncPtr ? "func_ptr(" : "func(");
                for (std::size_t I = 0; I < Info.FuncSig->Params.size(); ++I)
                {
                    if (I > 0U)
                    {
                        Out.append(", ");
                    }
                    Out.append(formatTypeName(Session, Info.FuncSig->Params[I].Type));
                }
                if (Info.FuncSig->IsCVariadic)
                {
                    if (!Info.FuncSig->Params.empty())
                    {
                        Out.append(", ");
                    }
                    Out.append("...");
                }
                Out.append(") -> ");
                Out.append(formatTypeName(Session, Info.FuncSig->ReturnType));
                return Out;
            }
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
        case hir::SemTypeKind::Closure:
            {
                if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Info.NominalDef); Header != nullptr && Header->Name != core::NAME_None)
                {
                    return std::string(core::NamePool::instance().text(Header->Name));
                }
                return "<nominal>";
            }
        default:
            return "<type>";
        }
    }
} // namespace ink::sema
