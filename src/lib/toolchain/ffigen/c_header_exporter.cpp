#include "ink/toolchain/ffigen/c_header_exporter.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/symbol_format.h"
#include "ink/hir/layout.h"
#include "ink/hir/target_abi.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <cctype>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::toolchain::ffigen
{
    namespace
    {
        bool isCOrCppKeyword(std::string_view Ident, ExportLanguage Lang) noexcept
        {
            static constexpr std::string_view CKeywords[] = {
                "auto",
                "break",
                "case",
                "char",
                "const",
                "continue",
                "default",
                "do",
                "double",
                "else",
                "enum",
                "extern",
                "float",
                "for",
                "goto",
                "if",
                "inline",
                "int",
                "long",
                "register",
                "restrict",
                "return",
                "short",
                "signed",
                "sizeof",
                "static",
                "struct",
                "switch",
                "typedef",
                "union",
                "unsigned",
                "void",
                "volatile",
                "while",
                "_Alignas",
                "_Alignof",
                "_Atomic",
                "_Bool",
                "_Complex",
                "_Generic",
                "_Imaginary",
                "_Noreturn",
                "_Static_assert",
                "_Thread_local",
            };
            static constexpr std::string_view CppExtraKeywords[] = {
                "alignas",
                "alignof",
                "and",
                "and_eq",
                "asm",
                "bitand",
                "bitor",
                "bool",
                "catch",
                "char16_t",
                "char32_t",
                "class",
                "compl",
                "constexpr",
                "const_cast",
                "decltype",
                "delete",
                "dynamic_cast",
                "explicit",
                "export",
                "false",
                "friend",
                "mutable",
                "namespace",
                "new",
                "noexcept",
                "not",
                "not_eq",
                "nullptr",
                "operator",
                "or",
                "or_eq",
                "private",
                "protected",
                "public",
                "reinterpret_cast",
                "static_assert",
                "static_cast",
                "template",
                "this",
                "thread_local",
                "throw",
                "true",
                "try",
                "typeid",
                "typename",
                "using",
                "virtual",
                "wchar_t",
                "xor",
                "xor_eq",
            };
            for (const std::string_view Kw : CKeywords)
            {
                if (Ident == Kw)
                {
                    return true;
                }
            }
            if (Lang == ExportLanguage::Cpp17)
            {
                for (const std::string_view Kw : CppExtraKeywords)
                {
                    if (Ident == Kw)
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        bool isValidCIdentifier(std::string_view Ident, ExportLanguage Lang) noexcept
        {
            if (Ident.empty() || isCOrCppKeyword(Ident, Lang))
            {
                return false;
            }
            const unsigned char First = static_cast<unsigned char>(Ident[0]);
            if (!((First >= 'a' && First <= 'z') || (First >= 'A' && First <= 'Z') || First == '_'))
            {
                return false;
            }
            for (std::size_t I = 1U; I < Ident.size(); ++I)
            {
                const unsigned char Ch = static_cast<unsigned char>(Ident[I]);
                if (!((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_'))
                {
                    return false;
                }
            }
            return true;
        }

        std::string sanitizeTagIdentifier(std::string_view Raw)
        {
            std::string Out;
            Out.reserve(Raw.size() + 4U);
            for (const char Ch : Raw)
            {
                const unsigned char U = static_cast<unsigned char>(Ch);
                if ((U >= 'a' && U <= 'z') || (U >= 'A' && U <= 'Z') || (U >= '0' && U <= '9') || U == '_')
                {
                    Out.push_back(Ch);
                }
                else
                {
                    Out.push_back('_');
                }
            }
            if (Out.empty() || (Out[0] >= '0' && Out[0] <= '9'))
            {
                Out.insert(Out.begin(), '_');
            }
            return Out;
        }

        std::string stripLeadingMachOUnderscoreIfNeeded(std::string_view Symbol, const target::TargetContext& Target)
        {
            if (Target.os() == target::TargetOS::MacOS && !Symbol.empty() && Symbol.front() == '_')
            {
                return std::string(Symbol.substr(1U));
            }
            return std::string(Symbol);
        }

        std::string callingConventionSuffixMacro(hir::AbiKind Abi, const target::TargetContext& Target)
        {
            if (Abi == hir::AbiKind::C)
            {
                return {};
            }
            const bool IsWin = Target.os() == target::TargetOS::Windows;
            switch (Abi)
            {
            case hir::AbiKind::CDecl:
                return IsWin ? "__cdecl" : "__attribute__((cdecl))";
            case hir::AbiKind::StdCall:
                return IsWin ? "__stdcall" : "__attribute__((stdcall))";
            case hir::AbiKind::FastCall:
                return IsWin ? "__fastcall" : "__attribute__((fastcall))";
            case hir::AbiKind::VectorCall:
                return IsWin ? "__vectorcall" : "__attribute__((vectorcall))";
            default:
                return {};
            }
        }

        std::string makeDefaultGuard(std::string_view PkgName)
        {
            std::string Out = "INK_FFI_";
            for (const char Ch : PkgName)
            {
                const unsigned char U = static_cast<unsigned char>(Ch);
                if ((U >= 'a' && U <= 'z') || (U >= 'A' && U <= 'Z') || (U >= '0' && U <= '9'))
                {
                    Out.push_back(static_cast<char>(std::toupper(U)));
                }
                else
                {
                    Out.push_back('_');
                }
            }
            Out.append("_H");
            return Out;
        }

        struct ExportContext
        {
                sema::SemaSession& Session;
                inkmeta::PackageMetadataStore& TargetStore;
                const target::TargetContext& Target;
                const HeaderExportOptions& Options;

                std::unordered_map<std::uint32_t, std::string> NominalTags;
                std::unordered_set<std::string> UsedTagNames;
                std::set<std::uint32_t> ForwardDeclaredRecords;
                std::set<std::uint32_t> CompleteRequiredTypes;
                std::unordered_map<std::uint32_t, std::set<std::uint32_t>> CompleteDeps;
                std::unordered_set<std::uint32_t> VisitedComplete;
                std::unordered_set<std::uint32_t> OpaqueRecords;

                std::string getOrAssignNominalTag(hir::TypeId Ty)
                {
                    if (const auto It = NominalTags.find(Ty.Index); It != NominalTags.end())
                    {
                        return It->second;
                    }
                    const auto& Info = Session.typeTable().get(Ty);
                    std::string Base = "InkType_" + std::to_string(Ty.Index);
                    if (Info.NominalDef.valid())
                    {
                        if (const auto* Hdr = Session.findLoadedDeclHeader(Info.NominalDef); Hdr != nullptr && Hdr->Name != core::NAME_None)
                        {
                            Base = sanitizeTagIdentifier(core::NamePool::instance().text(Hdr->Name));
                        }
                    }
                    if (isCOrCppKeyword(Base, Options.Language))
                    {
                        Base = "Ink_" + Base;
                    }
                    std::string Candidate = Base;
                    std::uint32_t Suffix = 1U;
                    while (!UsedTagNames.insert(Candidate).second)
                    {
                        Candidate = Base + "_" + std::to_string(Suffix++);
                    }
                    NominalTags.emplace(Ty.Index, Candidate);
                    return Candidate;
                }

                bool ensureHydratedLayout(hir::TypeId Ty)
                {
                    if (Session.findComputedLayout(Ty) != nullptr)
                    {
                        return true;
                    }
                    if (auto Res = TargetStore.decodeOrGetLayoutForType(Session, Ty); Res.has_value() && *Res != nullptr)
                    {
                        return true;
                    }
                    for (const auto& Store : TargetStore.registry().stores())
                    {
                        if (Store.get() == &TargetStore)
                        {
                            continue;
                        }
                        if (auto Res = Store->decodeOrGetLayoutForType(Session, Ty); Res.has_value() && *Res != nullptr)
                        {
                            return true;
                        }
                    }
                    return Session.findComputedLayout(Ty) != nullptr;
                }

                std::expected<void, core::Diagnostic> collectType(hir::TypeId Ty, bool RequireComplete, std::string_view ContextSymbol, std::optional<std::uint32_t> OwnerRecordType = std::nullopt)
                {
                    if (!Ty.valid())
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "invalid type in exported C-ABI signature"));
                    }
                    const auto& Info = Session.typeTable().get(Ty);
                    switch (Info.Kind)
                    {
                    case hir::SemTypeKind::Void:
                    case hir::SemTypeKind::Bool:
                    case hir::SemTypeKind::Char:
                    case hir::SemTypeKind::Int:
                    case hir::SemTypeKind::UInt:
                    case hir::SemTypeKind::ISize:
                    case hir::SemTypeKind::USize:
                    case hir::SemTypeKind::Float32:
                    case hir::SemTypeKind::Float64:
                        return {};
                    case hir::SemTypeKind::Pointer:
                        if (!Info.ElementType.valid())
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "pointer has invalid pointee type"));
                        }
                        // Pointer to record only needs a forward declaration, never complete definition!
                        return collectType(Info.ElementType, false, ContextSymbol, std::nullopt);
                    case hir::SemTypeKind::Array:
                        return collectType(Info.ElementType, true, ContextSymbol, OwnerRecordType);
                    case hir::SemTypeKind::Function:
                        {
                            if (Info.FuncSig == nullptr)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "function pointer missing signature"));
                            }
                            if (Info.FuncSig->Abi == hir::AbiKind::Ink)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "callback with default Ink calling convention cannot be exported to C"));
                            }
                            if (!Target.supportsCallingConvention(hir::toCallingConvention(Info.FuncSig->Abi)))
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "unsupported calling convention on target for C header export"));
                            }
                            if (auto R = collectType(Info.FuncSig->ReturnType, true, ContextSymbol, std::nullopt); !R)
                            {
                                return R;
                            }
                            for (const auto& P : Info.FuncSig->Params)
                            {
                                if (auto R = collectType(P.Type, true, ContextSymbol, std::nullopt); !R)
                                {
                                    return R;
                                }
                            }
                            const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                            if (!Classifier.classifyFunctionSignature(*Info.FuncSig, false).has_value())
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "target ABI classifier rejected callback function pointer signature"));
                            }
                            return {};
                        }
                    case hir::SemTypeKind::Nominal:
                    case hir::SemTypeKind::NominalInstance:
                        {
                            const auto* Hdr = Session.findLoadedDeclHeader(Info.NominalDef);
                            if (Hdr == nullptr)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "unable to resolve nominal type header in .inkmeta"));
                            }
                            const bool IsOpaque = hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsOpaqueFfi);
                            const bool IsEnum = (Hdr->Kind == sema::SemDeclKind::Enum);
                            const bool IsStructOrUnion = (Hdr->Kind == sema::SemDeclKind::Struct || Hdr->Kind == sema::SemDeclKind::Union);
                            if (!IsEnum && !IsStructOrUnion)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "non-FFI nominal kind (class/interface) cannot be exported to C header"));
                            }

                            static_cast<void>(getOrAssignNominalTag(Ty));

                            if (IsOpaque)
                            {
                                OpaqueRecords.insert(Ty.Index);
                                ForwardDeclaredRecords.insert(Ty.Index);
                                if (RequireComplete)
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "opaque FFI type '" + getOrAssignNominalTag(Ty) + "' cannot be used by value in C header"));
                                }
                                return {};
                            }

                            if (!ensureHydratedLayout(Ty))
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "missing concrete layout for exported nominal type '" + getOrAssignNominalTag(Ty) + "'"));
                            }
                            const auto* Layout = Session.findComputedLayout(Ty);
                            if (Layout == nullptr)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "missing concrete layout for nominal type '" + getOrAssignNominalTag(Ty) + "'"));
                            }
                            if (IsStructOrUnion && !Layout->IsReprC && !hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsFfiSafe))
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "record '" + getOrAssignNominalTag(Ty) + "' is not #[repr(\"C\")] FFI-safe"));
                            }
                            if (IsStructOrUnion)
                            {
                                ForwardDeclaredRecords.insert(Ty.Index);
                            }
                            if (OwnerRecordType.has_value() && RequireComplete)
                            {
                                CompleteDeps[*OwnerRecordType].insert(Ty.Index);
                            }
                            if (!RequireComplete && !IsEnum)
                            {
                                // Record is referenced behind a pointer; forward declaration suffices, though we still collect its complete definition if not opaque and already has C layout so consumers can dereference it!
                                if (!VisitedComplete.insert(Ty.Index).second)
                                {
                                    return {};
                                }
                                CompleteRequiredTypes.insert(Ty.Index);
                                for (const auto& F : Layout->Fields)
                                {
                                    if (auto R = collectType(F.FieldType, true, ContextSymbol, Ty.Index); !R)
                                    {
                                        return R;
                                    }
                                }
                                return {};
                            }

                            CompleteRequiredTypes.insert(Ty.Index);
                            if (!VisitedComplete.insert(Ty.Index).second)
                            {
                                return {};
                            }
                            if (IsEnum)
                            {
                                if (Layout->EnumStorageType.valid())
                                {
                                    return collectType(Layout->EnumStorageType, true, ContextSymbol, Ty.Index);
                                }
                                return {};
                            }
                            for (const auto& F : Layout->Fields)
                            {
                                if (auto R = collectType(F.FieldType, true, ContextSymbol, Ty.Index); !R)
                                {
                                    return R;
                                }
                            }
                            return {};
                        }
                    default:
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(ContextSymbol), "Ink-only type (slice/string/tuple/reference/closure) is not FFI-safe for C header export"));
                    }
                }

                std::string formatTypeWithDeclarator(hir::TypeId Ty, std::string_view Declarator)
                {
                    const auto& Info = Session.typeTable().get(Ty);
                    const bool IsCpp = (Options.Language == ExportLanguage::Cpp17);
                    auto JoinDecl = [](std::string Base, std::string_view Decl) -> std::string
                    {
                        if (Decl.empty())
                        {
                            return Base;
                        }
                        if (!Base.empty() && Base.back() != '*' && Base.back() != ' ')
                        {
                            Base.push_back(' ');
                        }
                        Base.append(Decl);
                        return Base;
                    };

                    switch (Info.Kind)
                    {
                    case hir::SemTypeKind::Void:
                        return JoinDecl("void", Declarator);
                    case hir::SemTypeKind::Bool:
                        return JoinDecl("bool", Declarator);
                    case hir::SemTypeKind::Char:
                        return JoinDecl(IsCpp ? "std::uint32_t" : "uint32_t", Declarator);
                    case hir::SemTypeKind::Int:
                        return JoinDecl((IsCpp ? "std::int" : "int") + std::to_string(Info.BitWidth) + "_t", Declarator);
                    case hir::SemTypeKind::UInt:
                        return JoinDecl((IsCpp ? "std::uint" : "uint") + std::to_string(Info.BitWidth) + "_t", Declarator);
                    case hir::SemTypeKind::ISize:
                        return JoinDecl(IsCpp ? "std::ptrdiff_t" : "ptrdiff_t", Declarator);
                    case hir::SemTypeKind::USize:
                        return JoinDecl(IsCpp ? "std::size_t" : "size_t", Declarator);
                    case hir::SemTypeKind::Float32:
                        return JoinDecl("float", Declarator);
                    case hir::SemTypeKind::Float64:
                        return JoinDecl("double", Declarator);
                    case hir::SemTypeKind::Pointer:
                        {
                            const auto& Elem = Session.typeTable().get(Info.ElementType);
                            std::string PtrDecl;
                            if (Elem.Kind == hir::SemTypeKind::Array || Elem.Kind == hir::SemTypeKind::Function)
                            {
                                PtrDecl = "(*" + std::string(Declarator) + ")";
                            }
                            else if (Info.IsConstQual && Elem.Kind == hir::SemTypeKind::Pointer)
                            {
                                PtrDecl = "const *" + std::string(Declarator);
                            }
                            else
                            {
                                PtrDecl = "*" + std::string(Declarator);
                            }
                            std::string Inner = formatTypeWithDeclarator(Info.ElementType, PtrDecl);
                            if (Info.IsConstQual && Elem.Kind != hir::SemTypeKind::Pointer && Elem.Kind != hir::SemTypeKind::Function)
                            {
                                // Place `const` before the pointee type when pointer points to const.
                                Inner = "const " + Inner;
                            }
                            return Inner;
                        }
                    case hir::SemTypeKind::Array:
                        {
                            const std::string ArrDecl = std::string(Declarator) + "[" + std::to_string(Info.ArrayCount) + "]";
                            return formatTypeWithDeclarator(Info.ElementType, ArrDecl);
                        }
                    case hir::SemTypeKind::Function:
                        {
                            const auto* Sig = Info.FuncSig;
                            std::string ParamsStr;
                            if (Sig->Params.empty())
                            {
                                ParamsStr = Sig->IsCVariadic ? "..." : (IsCpp ? "" : "void");
                            }
                            else
                            {
                                for (std::size_t I = 0U; I < Sig->Params.size(); ++I)
                                {
                                    if (I > 0U)
                                    {
                                        ParamsStr.append(", ");
                                    }
                                    ParamsStr.append(formatTypeWithDeclarator(Sig->Params[I].Type, ""));
                                }
                                if (Sig->IsCVariadic)
                                {
                                    ParamsStr.append(", ...");
                                }
                            }
                            const std::string Cc = callingConventionSuffixMacro(Sig->Abi, Target);
                            const std::string CcPrefix = Cc.empty() ? std::string{} : (Cc + " ");
                            const std::string FnPtrDecl = "(" + CcPrefix + "*" + std::string(Declarator) + ")(" + ParamsStr + ")";
                            return formatTypeWithDeclarator(Sig->ReturnType, FnPtrDecl);
                        }
                    case hir::SemTypeKind::Nominal:
                    case hir::SemTypeKind::NominalInstance:
                        {
                            const std::string Tag = getOrAssignNominalTag(Ty);
                            const auto* Hdr = Session.findLoadedDeclHeader(Info.NominalDef);
                            if (IsCpp)
                            {
                                return JoinDecl(Tag, Declarator);
                            }
                            if (Hdr != nullptr && Hdr->Kind == sema::SemDeclKind::Union)
                            {
                                return JoinDecl("union " + Tag, Declarator);
                            }
                            if (Hdr != nullptr && Hdr->Kind == sema::SemDeclKind::Enum)
                            {
                                return JoinDecl(Tag, Declarator);
                            }
                            return JoinDecl("struct " + Tag, Declarator);
                        }
                    default:
                        return JoinDecl("void", Declarator);
                    }
                }
        };
        std::expected<std::pair<std::uint64_t, std::uint64_t>, core::Diagnostic> cTypeSizeAndAlign(const sema::SemaSession& Session, const target::TargetContext& Target, hir::TypeId Ty, std::string_view Context)
        {
            if (const auto* Lay = Session.findComputedLayout(Ty); Lay != nullptr)
            {
                return std::make_pair(Lay->ByteSize, Lay->ByteAlign);
            }
            const auto& Info = Session.typeTable().get(Ty);
            if (const auto Prim = hir::primitiveLayout(Session.typeTable(), Info, Target); Prim.has_value())
            {
                return *Prim;
            }
            if (Info.Kind == hir::SemTypeKind::Array)
            {
                auto Elem = cTypeSizeAndAlign(Session, Target, Info.ElementType, Context);
                if (!Elem)
                {
                    return Elem;
                }
                return std::make_pair(Elem->first * Info.ArrayCount, Elem->second);
            }
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(Context), "unable to determine C/C++ layout for exported type"));
        }

        std::expected<void, core::Diagnostic> verifyEmittedRecordLayout(const sema::SemaSession& Session, const target::TargetContext& Target, const hir::TypeLayout& Layout, bool IsUnion, std::string_view Tag)
        {
            if (Layout.Fields.empty())
            {
                const std::uint64_t PlaceholderLen = std::max<std::uint64_t>(1U, Layout.ByteSize);
                const std::uint64_t EmittedAlign = Layout.IsPacked ? 1U : std::max<std::uint64_t>(1U, Layout.ByteAlign);
                const std::uint64_t EmittedSize = (PlaceholderLen + EmittedAlign - 1U) & ~(EmittedAlign - 1U);
                if (EmittedSize != Layout.ByteSize || EmittedAlign != Layout.ByteAlign)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(Tag), "empty exported record layout cannot be represented identically in C/C++ (size=" + std::to_string(Layout.ByteSize) + ", align=" + std::to_string(Layout.ByteAlign) + ")"));
                }
                return {};
            }
            std::uint64_t Offset = 0U;
            std::uint64_t MaxAlign = Layout.IsPacked ? 1U : Layout.ByteAlign;
            std::uint64_t MaxUnionSize = 0U;
            for (std::size_t I = 0U; I < Layout.Fields.size(); ++I)
            {
                const auto& FL = Layout.Fields[I];
                auto FieldSA = cTypeSizeAndAlign(Session, Target, FL.FieldType, Tag);
                if (!FieldSA)
                {
                    return std::unexpected(std::move(FieldSA.error()));
                }
                std::uint64_t CFieldAlign = Layout.IsPacked ? 1U : FieldSA->second;
                if (!Layout.IsPacked && FL.EffectiveAlign > CFieldAlign)
                {
                    CFieldAlign = FL.EffectiveAlign;
                }
                if (!Layout.IsPacked && I == 0U && Layout.ByteAlign > CFieldAlign)
                {
                    CFieldAlign = Layout.ByteAlign;
                }
                MaxAlign = std::max(MaxAlign, CFieldAlign);
                std::uint64_t ComputedOff = 0U;
                if (IsUnion)
                {
                    ComputedOff = 0U;
                    MaxUnionSize = std::max(MaxUnionSize, FieldSA->first);
                }
                else
                {
                    Offset = (Offset + CFieldAlign - 1U) & ~(CFieldAlign - 1U);
                    ComputedOff = Offset;
                    Offset += FieldSA->first;
                }
                if (ComputedOff != FL.ByteOffset || FieldSA->first != FL.ByteSize)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(Tag), "computed C/C++ layout for record '" + std::string(Tag) + "' diverges from Ink ConcreteTypeLayout at field " + std::to_string(I)));
                }
            }
            const std::uint64_t RawSize = IsUnion ? MaxUnionSize : Offset;
            const std::uint64_t ComputedSize = RawSize == 0U ? 0U : ((RawSize + MaxAlign - 1U) & ~(MaxAlign - 1U));
            if (ComputedSize != Layout.ByteSize || MaxAlign != Layout.ByteAlign)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(Tag), "computed C/C++ size/alignment for record '" + std::string(Tag) + "' diverges from Ink ConcreteTypeLayout"));
            }
            return {};
        }
    } // namespace

    std::expected<std::string, core::Diagnostic> CHeaderExporter::exportHeader(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore, const target::TargetContext& Target, const HeaderExportOptions& Options)
    {
        const auto& Manifest = TargetStore.manifest();
        if (Target.arch() != Manifest.Arch || Target.os() != Manifest.OS || static_cast<std::uint32_t>(Target.pointerWidth()) != Manifest.PointerBits || Target.byteOrder() != Manifest.Order || (!Manifest.AbiEnvironment.empty() && !Target.abiEnvironment().empty() && Target.abiEnvironment() != Manifest.AbiEnvironment))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(TargetStore.packageName()), "requested export target '" + Target.formatTriple() + "' does not match .inkmeta package target"));
        }

        auto SymRes = TargetStore.readAllRuntimeSymbols();
        if (!SymRes)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(TargetStore.packageName()), "failed to read runtime symbols from .inkmeta: " + SymRes.error().Message));
        }

        // Hydrate target and dependency stores into an isolated temporary SemaSession.
        auto InspRes = inkmeta::MetadataInspectionSession::open(Registry, TargetStore, Target);
        if (!InspRes)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(TargetStore.packageName()), "failed to attach metadata store: " + InspRes.error().Message));
        }
        sema::SemaSession& Session = InspRes->session();

        ExportContext Ctx{Session, TargetStore, Target, Options};

        struct ExportedFunc
        {
                std::string CIdent;
                hir::TypeId FuncType;
                const hir::SemFuncSig* Sig = nullptr;
        };
        struct ExportedGlobal
        {
                std::string CIdent;
                hir::TypeId VarType;
                bool IsConst = false;
                std::uint64_t ExplicitAlign = 0U;
        };

        std::vector<ExportedFunc> ExportedFuncs;
        std::vector<ExportedGlobal> ExportedGlobals;
        std::unordered_set<std::string> ExportedSymbolNames;

        for (const auto& Sym : *SymRes)
        {
            // Only export explicit `#[linkExport]` or public external C-ABI definitions (never normal Ink-only public defs!).
            const bool IsExplicitExport = (Sym.FfiDirection == inkmeta::RuntimeFfiDirection::Export);
            const bool IsPublicExternal = (Sym.Linkage == sema::MachineLinkageKind::ExternalStrong);
            if (!IsExplicitExport && !IsPublicExternal)
            {
                continue;
            }
            if (Sym.SymbolKind != inkmeta::RuntimeSymbolKind::Function && Sym.SymbolKind != inkmeta::RuntimeSymbolKind::GlobalVar)
            {
                continue;
            }

            auto TyRes = TargetStore.decodeOrGetType(Session, Sym.SymbolTypeRef);
            if (!TyRes)
            {
                if (!IsExplicitExport)
                {
                    continue;
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, Sym.MangledSymbolName, "unable to decode exported symbol type: " + TyRes.error().Message));
            }
            const hir::TypeId SymType = *TyRes;
            const auto& TyInfo = Session.typeTable().get(SymType);

            if (Sym.SymbolKind == inkmeta::RuntimeSymbolKind::Function)
            {
                if (TyInfo.Kind != hir::SemTypeKind::Function || TyInfo.FuncSig == nullptr)
                {
                    if (!IsExplicitExport)
                    {
                        continue;
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, Sym.MangledSymbolName, "exported function symbol does not have a function type"));
                }
                if (TyInfo.FuncSig->Abi == hir::AbiKind::Ink)
                {
                    if (IsExplicitExport)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, Sym.MangledSymbolName, "function with default Ink calling convention cannot be exported to C header"));
                    }
                    // Ordinary public Ink functions are skipped (not C entries).
                    continue;
                }
                if (!Target.supportsCallingConvention(hir::toCallingConvention(TyInfo.FuncSig->Abi)))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, Sym.MangledSymbolName, "calling convention is unsupported on target"));
                }
                const std::string RawName = Sym.RawSymbolName.has_value() ? *Sym.RawSymbolName : stripLeadingMachOUnderscoreIfNeeded(Sym.MangledSymbolName, Target);
                if (!isValidCIdentifier(RawName, Options.Language))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, RawName, "exported symbol name is not a valid identifier in target C/C++ dialect"));
                }
                if (!ExportedSymbolNames.insert(RawName).second)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, RawName, "duplicate exported C symbol name in header"));
                }
                if (auto R = Ctx.collectType(TyInfo.FuncSig->ReturnType, true, RawName); !R)
                {
                    return std::unexpected(std::move(R.error()));
                }
                for (const auto& P : TyInfo.FuncSig->Params)
                {
                    if (auto R = Ctx.collectType(P.Type, true, RawName); !R)
                    {
                        return std::unexpected(std::move(R.error()));
                    }
                }
                // Verify TargetAbiClassifier accepts the function signature on this target and recompute platform decorated link name.
                const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                auto AbiClass = Classifier.classifyFunctionSignature(*TyInfo.FuncSig, false);
                if (!AbiClass)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, RawName, "target ABI classifier rejected exported function signature"));
                }
                const std::string ExpectedMangled = Target.decorateExternalSymbol(RawName, hir::toCallingConvention(TyInfo.FuncSig->Abi), true, AbiClass->Win32ParamStackBytes);
                if (ExpectedMangled != Sym.MangledSymbolName && RawName != Sym.MangledSymbolName)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, RawName, "recomputed platform link symbol '" + ExpectedMangled + "' does not match .inkmeta symbol '" + Sym.MangledSymbolName + "'"));
                }
                ExportedFuncs.push_back(ExportedFunc{RawName, SymType, TyInfo.FuncSig});
            }
            else if (Sym.SymbolKind == inkmeta::RuntimeSymbolKind::GlobalVar)
            {
                const bool IsExternalCGlobal = IsPublicExternal && !Sym.MangledSymbolName.starts_with(core::symbol::Prefix);
                if (!IsExplicitExport && !IsExternalCGlobal)
                {
                    continue;
                }
                const std::string RawName = Sym.RawSymbolName.has_value() ? *Sym.RawSymbolName : stripLeadingMachOUnderscoreIfNeeded(Sym.MangledSymbolName, Target);
                if (!isValidCIdentifier(RawName, Options.Language))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, RawName, "exported global variable name is not a valid identifier in target C/C++ dialect"));
                }
                if (!ExportedSymbolNames.insert(RawName).second)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, RawName, "duplicate exported C global variable name in header"));
                }
                if (auto R = Ctx.collectType(SymType, true, RawName); !R)
                {
                    return std::unexpected(std::move(R.error()));
                }
                const std::string ExpectedMangled = Target.decorateExternalSymbol(RawName, target::CallingConvention::DefaultC, false, 0U);
                if (ExpectedMangled != Sym.MangledSymbolName && RawName != Sym.MangledSymbolName)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, RawName, "recomputed platform global symbol '" + ExpectedMangled + "' does not match .inkmeta symbol '" + Sym.MangledSymbolName + "'"));
                }
                std::uint64_t GlobalExplicitAlign = 0U;
                if (auto VarDef = TargetStore.resolveWireEntityRef(Session, Sym.Entity); VarDef.has_value() && VarDef->valid())
                {
                    if (const auto* Hdr = Session.findLoadedDeclHeader(*VarDef); Hdr != nullptr && Hdr->DecodedAttrs != nullptr && Hdr->DecodedAttrs->ExplicitAlign > 0U)
                    {
                        const auto TypeSA = cTypeSizeAndAlign(Session, Target, SymType, RawName);
                        const std::uint64_t NaturalAlign = TypeSA ? TypeSA->second : 1U;
                        if (Hdr->DecodedAttrs->ExplicitAlign > NaturalAlign)
                        {
                            GlobalExplicitAlign = Hdr->DecodedAttrs->ExplicitAlign;
                        }
                    }
                }
                ExportedGlobals.push_back(ExportedGlobal{RawName, SymType, Sym.IsReadonly.value_or(false), GlobalExplicitAlign});
            }
        }

        // Topological sort of CompleteRequiredTypes by CompleteDeps (Kahn's algorithm) so value dependencies precede owners.
        std::vector<std::uint32_t> OrderedComplete;
        {
            std::map<std::uint32_t, std::size_t> InDegree;
            std::map<std::uint32_t, std::vector<std::uint32_t>> Dependents;
            for (const std::uint32_t TIdx : Ctx.CompleteRequiredTypes)
            {
                InDegree[TIdx] = 0U;
            }
            for (const std::uint32_t TIdx : Ctx.CompleteRequiredTypes)
            {
                if (const auto It = Ctx.CompleteDeps.find(TIdx); It != Ctx.CompleteDeps.end())
                {
                    for (const std::uint32_t DepIdx : It->second)
                    {
                        if (Ctx.CompleteRequiredTypes.contains(DepIdx))
                        {
                            Dependents[DepIdx].push_back(TIdx);
                            ++InDegree[TIdx];
                        }
                    }
                }
            }
            std::set<std::uint32_t> Ready;
            for (const auto& [TIdx, Deg] : InDegree)
            {
                if (Deg == 0U)
                {
                    Ready.insert(TIdx);
                }
            }
            while (!Ready.empty())
            {
                const std::uint32_t Cur = *Ready.begin();
                Ready.erase(Ready.begin());
                OrderedComplete.push_back(Cur);
                for (const std::uint32_t Next : Dependents[Cur])
                {
                    if (--InDegree[Next] == 0U)
                    {
                        Ready.insert(Next);
                    }
                }
            }
            if (OrderedComplete.size() != Ctx.CompleteRequiredTypes.size())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiExportUnsupported>({}, std::string(TargetStore.packageName()), "cyclic by-value type dependency cannot be represented in C/C++ header"));
            }
            // Partition enums ahead of structs/unions so pointer-to-enum fields inside records never reference an undeclared enum typedef/type.
            std::stable_partition(OrderedComplete.begin(), OrderedComplete.end(), [&](std::uint32_t TIdx)
                                  {
                                      const auto& Info = Session.typeTable().get(hir::TypeId{TIdx});
                                      const auto* Hdr = Session.findLoadedDeclHeader(Info.NominalDef);
                                      return Hdr != nullptr && Hdr->Kind == sema::SemDeclKind::Enum;
                                  });
        }

        const bool IsCpp = (Options.Language == ExportLanguage::Cpp17);
        const std::string Guard = Options.IncludeGuardMacro.has_value() && !Options.IncludeGuardMacro->empty() ? *Options.IncludeGuardMacro : makeDefaultGuard(TargetStore.packageName());
        const std::string DllMacro = Options.DllImportMacro.has_value() ? *Options.DllImportMacro : std::string{};

        std::ostringstream Out;
        Out.imbue(std::locale::classic());
        Out << "/* Generated by ink-ffi from package " << TargetStore.packageName() << " */\n";
        Out << "#ifndef " << Guard << "\n";
        Out << "#define " << Guard << "\n\n";
        if (IsCpp)
        {
            Out << "#include <cstddef>\n";
            Out << "#include <cstdint>\n\n";
        }
        else
        {
            Out << "#include <stdbool.h>\n";
            Out << "#include <stddef.h>\n";
            Out << "#include <stdint.h>\n\n";
        }
        if (!DllMacro.empty())
        {
            Out << "#ifndef " << DllMacro << "\n";
            Out << "#define " << DllMacro << "\n";
            Out << "#endif\n\n";
        }

        if (IsCpp && Options.CppNamespace.has_value() && !Options.CppNamespace->empty())
        {
            Out << "namespace " << *Options.CppNamespace << "\n{\n";
        }
        if (IsCpp)
        {
            Out << "extern \"C\"\n{\n";
        }

        // 1. Forward declarations for structs, unions, and opaque records.
        std::vector<std::uint32_t> SortedFwds(Ctx.ForwardDeclaredRecords.begin(), Ctx.ForwardDeclaredRecords.end());
        std::sort(SortedFwds.begin(), SortedFwds.end(), [&](std::uint32_t A, std::uint32_t B)
                  {
                      return Ctx.getOrAssignNominalTag(hir::TypeId{A}) < Ctx.getOrAssignNominalTag(hir::TypeId{B});
                  });
        for (const std::uint32_t TIdx : SortedFwds)
        {
            const hir::TypeId Ty{TIdx};
            const auto& Info = Session.typeTable().get(Ty);
            const auto* Hdr = Session.findLoadedDeclHeader(Info.NominalDef);
            const std::string Tag = Ctx.getOrAssignNominalTag(Ty);
            const std::string Kw = (Hdr != nullptr && Hdr->Kind == sema::SemDeclKind::Union) ? "union" : "struct";
            Out << Kw << " " << Tag << ";\n";
        }
        if (!SortedFwds.empty())
        {
            Out << "\n";
        }

        // 2. Complete definitions in topological order + static layout assertions.
        for (const std::uint32_t TIdx : OrderedComplete)
        {
            const hir::TypeId Ty{TIdx};
            const auto& Info = Session.typeTable().get(Ty);
            const auto* Hdr = Session.findLoadedDeclHeader(Info.NominalDef);
            const auto* Layout = Session.findComputedLayout(Ty);
            const std::string Tag = Ctx.getOrAssignNominalTag(Ty);
            if (Hdr == nullptr || Layout == nullptr)
            {
                continue;
            }
            if (Hdr->Kind == sema::SemDeclKind::Enum)
            {
                const std::string UnderTy = Layout->EnumStorageType.valid() ? Ctx.formatTypeWithDeclarator(Layout->EnumStorageType, "") : (IsCpp ? "std::int32_t" : "int32_t");
                if (IsCpp)
                {
                    Out << "enum " << Tag << " : " << UnderTy << "\n{\n";
                }
                else
                {
                    Out << "typedef " << UnderTy << " " << Tag << ";\n";
                }
                if (const auto* NomInfo = Session.layoutTable().findNominalInfo(Ty); NomInfo != nullptr)
                {
                    for (const auto& Var : NomInfo->EnumVariants)
                    {
                        const std::string VName = sanitizeTagIdentifier(core::NamePool::instance().text(Var.Name));
                        if (IsCpp)
                        {
                            Out << "    " << Tag << "_" << VName << " = ";
                            if (Var.IsSigned)
                            {
                                Out << static_cast<std::int64_t>(Var.DiscriminantBits);
                            }
                            else
                            {
                                Out << Var.DiscriminantBits << "ULL";
                            }
                            Out << ",\n";
                        }
                        else
                        {
                            Out << "#define " << Tag << "_" << VName << " ((" << Tag << ")";
                            if (Var.IsSigned)
                            {
                                Out << static_cast<std::int64_t>(Var.DiscriminantBits);
                            }
                            else
                            {
                                Out << Var.DiscriminantBits << "ULL";
                            }
                            Out << ")\n";
                        }
                    }
                }
                if (IsCpp)
                {
                    Out << "};\n";
                }
                if (Options.EmitStaticLayoutAsserts)
                {
                    const std::string AssertKw = IsCpp ? "static_assert" : "_Static_assert";
                    const std::string AlignKw = IsCpp ? "alignof" : "_Alignof";
                    Out << AssertKw << "(sizeof(" << Tag << ") == " << Layout->ByteSize << ", \"size\");\n";
                    Out << AssertKw << "(" << AlignKw << "(" << Tag << ") == " << Layout->ByteAlign << ", \"alignment\");\n";
                }
                Out << "\n";
                continue;
            }

            const std::string Kw = (Hdr->Kind == sema::SemDeclKind::Union) ? "union" : "struct";
            if (auto LayoutOk = verifyEmittedRecordLayout(Session, Target, *Layout, Hdr->Kind == sema::SemDeclKind::Union, Tag); !LayoutOk)
            {
                return std::unexpected(std::move(LayoutOk.error()));
            }
            if (Layout->IsPacked)
            {
                Out << "#pragma pack(push, 1)\n";
            }
            if (IsCpp)
            {
                Out << Kw << " alignas(" << Layout->ByteAlign << ") " << Tag << "\n{\n";
            }
            else
            {
                Out << Kw << " " << Tag << "\n{\n";
            }

            std::vector<std::pair<std::string, std::uint64_t>> EmittedFieldOffsets;
            if (Layout->Fields.empty())
            {
                // Empty C/C++ struct placeholder matching layout byte size and alignment.
                const std::uint64_t PlaceholderLen = std::max<std::uint64_t>(1U, Layout->ByteSize);
                Out << "    ";
                if (!IsCpp && Layout->ByteAlign > 1U && !Layout->IsPacked)
                {
                    Out << "_Alignas(" << Layout->ByteAlign << ") ";
                }
                Out << (IsCpp ? "std::uint8_t" : "uint8_t") << " _ink_empty[" << PlaceholderLen << "];\n";
            }
            else
            {
                for (std::size_t FI = 0U; FI < Layout->Fields.size(); ++FI)
                {
                    const auto& FL = Layout->Fields[FI];
                    std::string FName = (FL.Name != core::NAME_None) ? sanitizeTagIdentifier(core::NamePool::instance().text(FL.Name)) : ("_field_" + std::to_string(FI));
                    if (isCOrCppKeyword(FName, Options.Language))
                    {
                        FName = "ink_" + FName;
                    }
                    Out << "    ";
                    if (!IsCpp && FI == 0U && Layout->ByteAlign > 1U && !Layout->IsPacked)
                    {
                        Out << "_Alignas(" << Layout->ByteAlign << ") ";
                    }
                    else if (!IsCpp && FL.EffectiveAlign > 1U && !Layout->IsPacked)
                    {
                        if (const auto* FLay = Session.findComputedLayout(FL.FieldType); FLay != nullptr && FL.EffectiveAlign > FLay->ByteAlign)
                        {
                            Out << "_Alignas(" << FL.EffectiveAlign << ") ";
                        }
                    }
                    else if (IsCpp && FL.EffectiveAlign > 1U && !Layout->IsPacked)
                    {
                        if (const auto* FLay = Session.findComputedLayout(FL.FieldType); FLay != nullptr && FL.EffectiveAlign > FLay->ByteAlign)
                        {
                            Out << "alignas(" << FL.EffectiveAlign << ") ";
                        }
                    }
                    Out << Ctx.formatTypeWithDeclarator(FL.FieldType, FName) << ";\n";
                    EmittedFieldOffsets.emplace_back(FName, FL.ByteOffset);
                }
            }
            Out << "};\n";
            if (Layout->IsPacked)
            {
                Out << "#pragma pack(pop)\n";
            }

            if (Options.EmitStaticLayoutAsserts)
            {
                const std::string AssertKw = IsCpp ? "static_assert" : "_Static_assert";
                const std::string AlignKw = IsCpp ? "alignof" : "_Alignof";
                const std::string QualTag = IsCpp ? Tag : (Kw + " " + Tag);
                Out << AssertKw << "(sizeof(" << QualTag << ") == " << Layout->ByteSize << ", \"size\");\n";
                Out << AssertKw << "(" << AlignKw << "(" << QualTag << ") == " << Layout->ByteAlign << ", \"alignment\");\n";
                for (const auto& [FName, FOff] : EmittedFieldOffsets)
                {
                    Out << AssertKw << "(offsetof(" << QualTag << ", " << FName << ") == " << FOff << ", \"offset\");\n";
                }
            }
            Out << "\n";
        }

        // 3. External globals.
        std::sort(ExportedGlobals.begin(), ExportedGlobals.end(), [](const ExportedGlobal& A, const ExportedGlobal& B)
                  {
                      return A.CIdent < B.CIdent;
                  });
        for (const auto& G : ExportedGlobals)
        {
            Out << "extern ";
            if (!DllMacro.empty())
            {
                Out << DllMacro << " ";
            }
            if (G.ExplicitAlign > 0U)
            {
                Out << (IsCpp ? "alignas(" : "_Alignas(") << G.ExplicitAlign << ") ";
            }
            if (G.IsConst)
            {
                Out << "const ";
            }
            Out << Ctx.formatTypeWithDeclarator(G.VarType, G.CIdent) << ";\n";
        }
        if (!ExportedGlobals.empty())
        {
            Out << "\n";
        }

        // 4. External functions.
        std::sort(ExportedFuncs.begin(), ExportedFuncs.end(), [](const ExportedFunc& A, const ExportedFunc& B)
                  {
                      return A.CIdent < B.CIdent;
                  });
        for (const auto& Fn : ExportedFuncs)
        {
            std::string ParamsStr;
            if (Fn.Sig->Params.empty())
            {
                ParamsStr = Fn.Sig->IsCVariadic ? "..." : (IsCpp ? "" : "void");
            }
            else
            {
                for (std::size_t I = 0U; I < Fn.Sig->Params.size(); ++I)
                {
                    if (I > 0U)
                    {
                        ParamsStr.append(", ");
                    }
                    ParamsStr.append(Ctx.formatTypeWithDeclarator(Fn.Sig->Params[I].Type, "arg" + std::to_string(I)));
                }
                if (Fn.Sig->IsCVariadic)
                {
                    ParamsStr.append(", ...");
                }
            }
            const std::string Cc = callingConventionSuffixMacro(Fn.Sig->Abi, Target);
            std::string Decl = Cc.empty() ? Fn.CIdent : (Cc + " " + Fn.CIdent);
            Decl.append("(" + ParamsStr + ")");
            if (!DllMacro.empty())
            {
                Out << DllMacro << " ";
            }
            Out << Ctx.formatTypeWithDeclarator(Fn.Sig->ReturnType, Decl) << ";\n";
        }

        if (IsCpp)
        {
            Out << "} /* extern \"C\" */\n";
        }
        if (IsCpp && Options.CppNamespace.has_value() && !Options.CppNamespace->empty())
        {
            Out << "} /* namespace " << *Options.CppNamespace << " */\n";
        }
        Out << "\n#endif /* " << Guard << " */\n";
        return Out.str();
    }
} // namespace ink::toolchain::ffigen
