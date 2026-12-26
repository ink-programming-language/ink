#include "ink/sema/session/type_display.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/quoted_string.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sema_session.h"

#include <charconv>
#include <iterator>

namespace ink::sema
{
    namespace
    {
        template <typename Float>
        std::string formatFloatValue(Float Value)
        {
            char Text[64];
            const auto Result = std::to_chars(std::begin(Text), std::end(Text), Value);
            return Result.ec == std::errc{} ? std::string(Text, Result.ptr) : "<invalid float>";
        }

        std::string declDisplayName(const SemaSession& Session, hir::DefId Def)
        {
            if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def))
            {
                if (Header->Name != core::NAME_None)
                {
                    return std::string(core::NamePool::instance().text(Header->Name));
                }
            }
            return "def#" + std::to_string(Def.ModuleIndex) + ":" + std::to_string(Def.LocalDefIndex);
        }

        std::string formatGenericArg(const SemaSession& Session, const hir::GenericArg& Arg)
        {
            if (Arg.isType())
            {
                return formatTypeName(Session, Arg.typeArg());
            }
            if (Arg.isValue())
            {
                const hir::ConstValId Id = Arg.valueArg();
                if (!Id.valid() || Id.Index >= Session.constValPool().size())
                {
                    return "const(" + formatTypeName(Session, Arg.valueType()) + " <invalid>)";
                }
                const ComptimeValue& Val = Session.constValPool().get(Id);
                switch (Val.Kind)
                {
                case ComptimeValueKind::Bool:
                case ComptimeValueKind::Char:
                case ComptimeValueKind::SignedInt:
                case ComptimeValueKind::UnsignedInt:
                case ComptimeValueKind::String:
                case ComptimeValueKind::MetaType:
                    return formatComptimeValue(Session, Id);
                default:
                    return "const(" + formatTypeName(Session, Arg.valueType()) + ")";
                }
            }
            std::string Out = "(";
            const auto Elements = Arg.packElements();
            for (std::size_t I = 0U; I < Elements.size(); ++I)
            {
                if (I > 0U)
                {
                    Out.append(", ");
                }
                Out.append(formatGenericArg(Session, Elements[I]));
            }
            Out.push_back(')');
            return Out;
        }

        std::string formatFuncSig(const SemaSession& Session, const hir::SemFuncSig& Sig, bool IsClosure)
        {
            std::string Out;
            if (!IsClosure && Sig.Abi != hir::AbiKind::Ink)
            {
                Out.append("#[abi(\"");
                Out.append(hir::describeAbi(Sig.Abi).DisplayName);
                Out.append("\")] ");
            }
            if (IsClosure)
            {
                Out.append("closure(");
            }
            else
            {
                Out.append(Sig.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr ? "func_ptr(" : "func(");
            }
            bool HasItems = false;
            if (Sig.ReceiverType.valid())
            {
                Out.append("self: ");
                Out.append(formatTypeName(Session, Sig.ReceiverType));
                HasItems = true;
            }
            for (std::size_t I = 0U; I < Sig.Params.size(); ++I)
            {
                if (HasItems)
                {
                    Out.append(", ");
                }
                Out.append(formatTypeName(Session, Sig.Params[I].Type));
                HasItems = true;
            }
            if (Sig.IsCVariadic)
            {
                if (HasItems)
                {
                    Out.append(", ");
                }
                Out.append("...");
            }
            Out.append(") -> ");
            Out.append(formatTypeName(Session, Sig.ReturnType));
            return Out;
        }
    } // namespace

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
        case hir::SemTypeKind::CodeFragment:
            return "Code[" + std::string(frontend::ast::codeSlotKindName(Info.CodeKind)) + "]";
        case hir::SemTypeKind::Function:
            return Info.FuncSig != nullptr ? formatFuncSig(Session, *Info.FuncSig, false) : "func()";
        case hir::SemTypeKind::Closure:
            {
                if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Info.NominalDef); Header != nullptr && Header->Name != core::NAME_None)
                {
                    return std::string(core::NamePool::instance().text(Header->Name));
                }
                if (Info.FuncSig != nullptr)
                {
                    return formatFuncSig(Session, *Info.FuncSig, true);
                }
                return "closure#" + std::to_string(Info.NominalDef.ModuleIndex) + ":" + std::to_string(Info.NominalDef.LocalDefIndex);
            }
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
            {
                std::string Out = "<nominal>";
                if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Info.NominalDef); Header != nullptr && Header->Name != core::NAME_None)
                {
                    Out = std::string(core::NamePool::instance().text(Header->Name));
                }
                if (Info.Kind == hir::SemTypeKind::NominalInstance && Info.InstanceKey != nullptr && !Info.InstanceKey->CanonicalArgs.empty())
                {
                    Out.push_back('[');
                    for (std::size_t I = 0U; I < Info.InstanceKey->CanonicalArgs.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Out.append(", ");
                        }
                        Out.append(formatGenericArg(Session, Info.InstanceKey->CanonicalArgs[I]));
                    }
                    Out.push_back(']');
                }
                return Out;
            }
        default:
            return "<type>";
        }
    }

    std::string formatComptimeValue(const SemaSession& Session, hir::ConstValId ConstId)
    {
        if (!ConstId.valid() || ConstId.Index >= Session.constValPool().size())
        {
            return "<invalid_const>";
        }
        const ComptimeValue& Val = Session.constValPool().get(ConstId);
        switch (Val.Kind)
        {
        case ComptimeValueKind::Void:
            return "void";
        case ComptimeValueKind::Bool:
            return Val.boolValue() ? "true" : "false";
        case ComptimeValueKind::Char:
            return "'" + std::to_string(static_cast<std::uint32_t>(Val.charValue())) + "'";
        case ComptimeValueKind::SignedInt:
            return Val.intValue().toDecimalString(true);
        case ComptimeValueKind::UnsignedInt:
            return Val.intValue().toDecimalString(false);
        case ComptimeValueKind::Float32:
            return formatFloatValue(Val.float32Value());
        case ComptimeValueKind::Float64:
            return formatFloatValue(Val.float64Value());
        case ComptimeValueKind::String:
            return core::quotedString(Val.stringValue());
        case ComptimeValueKind::NullPtr:
            return "null";
        case ComptimeValueKind::MetaType:
            return formatTypeName(Session, Val.metaTypeValue());
        case ComptimeValueKind::FuncSym:
            return declDisplayName(Session, Val.funcSymValue().FuncDef);
        case ComptimeValueKind::StaticGlobalAddr:
            return "&@" + declDisplayName(Session, Val.globalAddrValue().GlobalDef);
        default:
            return "<const>";
        }
    }
} // namespace ink::sema
