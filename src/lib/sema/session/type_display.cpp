#include "ink/sema/session/type_display.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/quoted_string.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"

#include <charconv>
#include <functional>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace ink::sema
{
    namespace
    {
        template <typename Float>
        std::string formatFloatValue(Float Value)
        {
            // Scientific notation bounds the shortest spelling. Reserve both signs, the point and 'e'.
            constexpr auto MaxExponentDigits = std::numeric_limits<int>::digits10 + 1;
            char Text[std::numeric_limits<Float>::max_digits10 + MaxExponentDigits + 4];
            const auto Result = std::to_chars(std::begin(Text), std::end(Text), Value);
            return Result.ec == std::errc{} ? std::string(Text, Result.ptr) : "<invalid float>";
        }

        std::string declDisplayName(const SemaSession& Session, hir::DefId Def)
        {
            if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def))
            {
                INK_RETURN_IF(Header->Name != core::NAME_None, std::string(core::NamePool::instance().text(Header->Name)));
            }
            return "def#" + std::to_string(Def.ModuleIndex) + ":" + std::to_string(Def.LocalDefIndex);
        }

        // A display number is local to one type spelling. The first pass counts
        // incoming edges without expanding a shared subtree again. The second
        // assigns numbers in display order, never in hash or TypeId order.
        class TypeNameWriter
        {
            public:
                explicit TypeNameWriter(const SemaSession& Session)
                    : Session(Session)
                {
                }

                std::string write(hir::TypeId Root)
                {
                    walk(Root);
                    Counting = false;
                    walk(Root);
                    return std::move(Out);
                }

            private:
                struct Reference
                {
                        bool Shared = false;
                        std::size_t Number = 0U;
                };

                using Item = std::variant<hir::TypeId, const hir::GenericArg*, std::string_view, std::uint64_t>;

                void walk(hir::TypeId Root)
                {
                    Pending.emplace_back(Root);
                    while (!Pending.empty())
                    {
                        const Item Next = Pending.back();
                        Pending.pop_back();
                        if (const auto* Type = std::get_if<hir::TypeId>(&Next))
                        {
                            visitType(*Type);
                        }
                        else if (const auto* Arg = std::get_if<const hir::GenericArg*>(&Next))
                        {
                            visitArgument(**Arg);
                        }
                        else if (!Counting)
                        {
                            if (const auto* Text = std::get_if<std::string_view>(&Next))
                            {
                                Out.append(*Text);
                            }
                            else
                            {
                                Out.append(std::to_string(std::get<std::uint64_t>(Next)));
                            }
                        }
                    }
                }

                void append(std::string_view Text)
                {
                    if (!Counting)
                    {
                        Out.append(Text);
                    }
                }

                void beginConstructor(BuiltinTypeConstructor Kind)
                {
                    append(builtinConstructorName(Kind));
                    append("[");
                    Pending.emplace_back("]");
                }

                // Push deferred fragments in reverse so the first child is visited next.
                void pushList(auto Values, auto Project)
                {
                    for (auto I = Values.size(); I > 0U; --I)
                    {
                        Pending.emplace_back(std::invoke(Project, Values[I - 1U]));
                        if (I > 1U)
                        {
                            Pending.emplace_back(", ");
                        }
                    }
                }

                static const hir::GenericArg* argumentAddress(const hir::GenericArg& Arg)
                {
                    return &Arg;
                }

                void visitArgument(const hir::GenericArg& Arg)
                {
                    if (Arg.isType())
                    {
                        Pending.emplace_back(Arg.typeArg());
                        return;
                    }
                    if (Arg.isPack())
                    {
                        append("(");
                        Pending.emplace_back(")");
                        pushList(Arg.packElements(), argumentAddress);
                        return;
                    }
                    const auto Id = Arg.valueArg();
                    const bool Valid = Id.valid() && Id.Index < Session.constValPool().size();
                    if (Valid)
                    {
                        const auto& Val = Session.constValPool().get(Id);
                        switch (Val.Kind)
                        {
                        case ComptimeValueKind::MetaType:
                            Pending.emplace_back(Val.metaTypeValue());
                            return;
                        case ComptimeValueKind::Bool:
                        case ComptimeValueKind::Char:
                        case ComptimeValueKind::SignedInt:
                        case ComptimeValueKind::UnsignedInt:
                        case ComptimeValueKind::String:
                        case ComptimeValueKind::Aggregate:
                            if (!Counting)
                            {
                                Out.append(formatComptimeValue(Session, Id));
                            }
                            return;
                        default:
                            break;
                        }
                    }
                    append("const(");
                    Pending.emplace_back(Valid ? ")" : " <invalid>)");
                    Pending.emplace_back(Arg.valueType());
                }

                void visitSignature(const hir::SemFuncSig& Sig, bool IsClosure)
                {
                    if (!IsClosure && Sig.Abi != hir::AbiKind::Ink)
                    {
                        append("#[abi(\"");
                        append(hir::describeAbi(Sig.Abi).DisplayName);
                        append("\")] ");
                    }
                    const auto* FunctionPrefix = Sig.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr ? "func_ptr(" : "func(";
                    append(IsClosure ? "closure(" : FunctionPrefix);
                    Pending.emplace_back(Sig.ReturnType);
                    Pending.emplace_back(") -> ");
                    if (Sig.IsCVariadic)
                    {
                        Pending.emplace_back(Sig.Params.empty() ? "..." : ", ...");
                    }
                    pushList(Sig.Params, &hir::SemFuncParam::Type);
                    if (Sig.ReceiverType.valid())
                    {
                        append("self: ");
                        if (!Sig.Params.empty() || Sig.IsCVariadic)
                        {
                            Pending.emplace_back(", ");
                        }
                        Pending.emplace_back(Sig.ReceiverType);
                    }
                }

                bool beginCompound(hir::TypeId Type)
                {
                    auto [It, First] = References.try_emplace(Type);
                    auto& Ref = It->second;
                    if (Counting)
                    {
                        Ref.Shared = !First;
                        return First;
                    }
                    INK_RETURN_IF(!Ref.Shared, true);
                    Out.push_back('#');
                    if (Ref.Number != 0U)
                    {
                        Out.append(std::to_string(Ref.Number));
                        return false;
                    }
                    Ref.Number = ++NextNumber;
                    Out.append(std::to_string(Ref.Number));
                    Out.append("={");
                    Pending.emplace_back("}");
                    return true;
                }

                void visitType(hir::TypeId Type)
                {
                    if (!Session.typeTable().contains(Type))
                    {
                        append("<invalid>");
                        return;
                    }
                    const auto& Info = Session.typeTable().get(Type);
                    if (const auto Name = hir::TypeTable::builtinName(Info); !Name.empty())
                    {
                        append(Name);
                        return;
                    }
                    const bool Compound = Info.ElementType.valid() || !Info.TupleElements.empty() || Info.FuncSig || (Info.InstanceKey && !Info.InstanceKey->CanonicalArgs.empty());
                    INK_RETURN_IF(Compound && !beginCompound(Type));
                    switch (Info.Kind)
                    {
                    case hir::SemTypeKind::Pointer:
                        append(Info.IsConstQual ? "*const " : "*");
                        Pending.emplace_back(Info.ElementType);
                        break;
                    case hir::SemTypeKind::Reference:
                        append(Info.IsConstQual ? "&const " : "&");
                        Pending.emplace_back(Info.ElementType);
                        break;
                    case hir::SemTypeKind::Slice:
                        beginConstructor(Info.IsConstQual ? BuiltinTypeConstructor::Slice : BuiltinTypeConstructor::MutSlice);
                        Pending.emplace_back(Info.ElementType);
                        break;
                    case hir::SemTypeKind::Array:
                        beginConstructor(BuiltinTypeConstructor::Array);
                        Pending.emplace_back(Info.ArrayCount);
                        Pending.emplace_back(", ");
                        Pending.emplace_back(Info.ElementType);
                        break;
                    case hir::SemTypeKind::Tuple:
                        beginConstructor(BuiltinTypeConstructor::Tuple);
                        pushList(Info.TupleElements, std::identity{});
                        break;
                    case hir::SemTypeKind::CodeFragment:
                        beginConstructor(BuiltinTypeConstructor::Code);
                        append(frontend::ast::codeSlotKindName(Info.CodeKind));
                        break;
                    case hir::SemTypeKind::Function:
                        if (Info.FuncSig)
                        {
                            visitSignature(*Info.FuncSig, false);
                        }
                        else
                        {
                            append("func()");
                        }
                        break;
                    case hir::SemTypeKind::Closure:
                    case hir::SemTypeKind::Nominal:
                    case hir::SemTypeKind::NominalInstance:
                        {
                            const auto* Header = Session.findLoadedDeclHeader(Info.NominalDef);
                            if (Header && Header->Name != core::NAME_None)
                            {
                                append(core::NamePool::instance().text(Header->Name));
                            }
                            else if (Info.Kind == hir::SemTypeKind::Closure)
                            {
                                if (Info.FuncSig)
                                {
                                    visitSignature(*Info.FuncSig, true);
                                }
                                else if (!Counting)
                                {
                                    Out.append("closure#" + std::to_string(Info.NominalDef.ModuleIndex) + ":" + std::to_string(Info.NominalDef.LocalDefIndex));
                                }
                            }
                            else
                            {
                                append("<nominal>");
                            }
                            if (Info.Kind == hir::SemTypeKind::NominalInstance && Info.InstanceKey && !Info.InstanceKey->CanonicalArgs.empty())
                            {
                                append("[");
                                Pending.emplace_back("]");
                                pushList(Info.InstanceKey->CanonicalArgs, argumentAddress);
                            }
                            break;
                        }
                    default:
                        append("<type>");
                        break;
                    }
                }

                const SemaSession& Session;
                std::vector<Item> Pending;
                std::unordered_map<hir::TypeId, Reference> References;
                std::string Out;
                std::size_t NextNumber = 0U;
                bool Counting = true;
        };
    } // namespace

    std::string formatTypeName(const SemaSession& Session, hir::TypeId Type)
    {
        INK_RETURN_IF(!Session.typeTable().contains(Type), "<invalid>");
        if (const auto Name = hir::TypeTable::builtinName(Session.typeTable().get(Type)); !Name.empty())
        {
            return std::string(Name);
        }
        return TypeNameWriter(Session).write(Type);
    }

    static std::string formatConstant(const SemaSession& Session, const ComptimeValue& Val)
    {
        switch (Val.Kind)
        {
        case ComptimeValueKind::Uninitialized:
            return "<uninitialized>";
        case ComptimeValueKind::Aggregate:
        case ComptimeValueKind::Union:
            {
                INK_RETURN_IF(!Session.typeTable().contains(Val.Type), "<invalid_const>");
                const auto Kind = Session.typeTable().get(Val.Type).Kind;
                const bool Array = Kind == hir::SemTypeKind::Array;
                const bool Tuple = Kind == hir::SemTypeKind::Tuple;
                std::string Text = Array ? "[" : Tuple ? "("
                                                       : formatTypeName(Session, Val.Type) + "{";
                if (Val.Kind == ComptimeValueKind::Union)
                {
                    Text.append("#" + std::to_string(Val.ActiveUnionFieldIndex) + " = ");
                }
                for (std::size_t Index = 0; Index < Val.Elements.size(); ++Index)
                {
                    if (Index != 0U)
                    {
                        Text.append(", ");
                    }
                    Text.append(formatConstant(Session, Val.Elements[Index]));
                }
                if (Val.IsArrayRepeat)
                {
                    Text.append("; " + std::to_string(Session.typeTable().get(Val.Type).ArrayCount));
                }
                if (Tuple && Val.Elements.size() == 1U)
                {
                    Text.push_back(',');
                }
                Text.push_back(Array ? ']' : Tuple ? ')'
                                                   : '}');
                return Text;
            }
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
        case ComptimeValueKind::ClosureEntry:
            return "<closure_entry:" + formatTypeName(Session, Val.closureEntryValue().ClosureType) + ">";
        case ComptimeValueKind::StaticGlobalAddr:
            {
                const auto Addr = Val.globalAddrValue();
                auto Name = "&@" + declDisplayName(Session, Addr.GlobalDef);
                return Addr.ByteOffset ? Name + " + " + std::to_string(Addr.ByteOffset) : Name;
            }
        case ComptimeValueKind::StaticGlobalSlice:
            {
                const auto Slice = Val.globalSliceValue();
                INK_RETURN_IF(Slice.Length == 0U, "{null, 0}");
                return "{&@" + declDisplayName(Session, Slice.GlobalDef) + "[" + std::to_string(Slice.Offset) + "], " + std::to_string(Slice.Length) + "}";
            }
        case ComptimeValueKind::Pointer:
            return Val.PtrPayload.isNull() ? "null" : "<ptr>";
        case ComptimeValueKind::SliceView:
            return Val.SliceLen == 0U ? "{null, 0}" : "<slice:" + std::to_string(Val.SliceLen) + ">";
        case ComptimeValueKind::FuncValue:
            return Val.PtrPayload.TargetSymbolDef.valid() ? declDisplayName(Session, Val.PtrPayload.TargetSymbolDef) : "<func>";
        case ComptimeValueKind::CodeFragment:
            return "<code:" + std::to_string(Val.BlobOrFragmentId) + ">";
        case ComptimeValueKind::RuntimeTypeInfoVal:
            return "runtimeTypeInfo(" + formatTypeName(Session, Val.metaTypeValue()) + ")";
        case ComptimeValueKind::AttrInfoHandle:
            return "<attr_info>";
        case ComptimeValueKind::UntypedFloatLiteral:
            return Val.stringValue();
        default:
            return "<const>";
        }
    }

    std::string formatComptimeValue(const SemaSession& Session, hir::ConstValId ConstId)
    {
        INK_RETURN_IF(!ConstId.valid() || ConstId.Index >= Session.constValPool().size(), "<invalid_const>");
        return formatConstant(Session, Session.constValPool().get(ConstId));
    }
} // namespace ink::sema
