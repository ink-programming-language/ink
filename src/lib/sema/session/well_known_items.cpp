#include "ink/sema/session/well_known_items.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/name/module_names.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace ink::sema
{
    namespace
    {
        bool matchesBootstrapType(const frontend::ast::TypeNode* Type, std::string_view Pattern, const auto* Template)
        {
            namespace ast = frontend::ast;
            const auto MatchesName = [&](core::Name Name, std::string_view Pattern)
            {
                if (Pattern.starts_with('$'))
                {
                    const auto I = static_cast<std::size_t>(Pattern[1] - '0');
                    return Template && I < Template->Params.size() && Template->Params[I].normal() && Template->Params[I].normal()->Name.isIdentifier() && Template->Params[I].normal()->Name.identifier() == Name;
                }
                return core::NamePool::instance().text(Name) == Pattern;
            };
            if (Pattern.starts_with('*') || Pattern.starts_with('&'))
            {
                const bool IsPtr = Pattern.front() == '*';
                Pattern.remove_prefix(1);
                const bool IsConst = Pattern.starts_with("const ");
                if (IsConst)
                {
                    Pattern.remove_prefix(6);
                }
                if (IsPtr)
                {
                    const auto* Pointer = ast::dynCast<ast::PointerType>(Type);
                    INK_RETURN_IF(!Pointer || Pointer->IsConst != IsConst, false);
                    Type = Pointer->Inner;
                }
                else
                {
                    const auto* Ref = ast::dynCast<ast::ReferenceType>(Type);
                    INK_RETURN_IF(!Ref || Ref->IsConst != IsConst, false);
                    Type = Ref->Inner;
                }
            }
            const auto* Named = ast::dynCast<ast::NamedType>(Type);
            INK_RETURN_IF(!Named || Named->Segments.size() != 1U, false);
            const auto& Leaf = Named->Segments.front();
            const auto Start = Pattern.find('[');
            INK_RETURN_IF(!Leaf.name() || !Leaf.name()->isIdentifier() || !MatchesName(Leaf.name()->identifier(), Pattern.substr(0, Start)), false);
            INK_RETURN_IF(Start == std::string_view::npos, Leaf.Suffixes.empty());
            const auto* Args = Leaf.Suffixes.size() == 1U ? Leaf.Suffixes.front().genericArgs() : nullptr;
            INK_RETURN_IF(!Args || Args->empty(), false);
            std::string_view Inner = Pattern.substr(Start + 1U, Pattern.size() - Start - 2U);
            std::size_t ArgIdx = 0U;
            for (;;)
            {
                const auto Comma = Inner.find(',');
                std::string_view Part = Comma == std::string_view::npos ? Inner : Inner.substr(0, Comma);
                while (!Part.empty() && Part.front() == ' ')
                {
                    Part.remove_prefix(1);
                }
                INK_RETURN_IF(ArgIdx >= Args->size() || (*Args)[ArgIdx].Label || (*Args)[ArgIdx].IsPackExpansion, false);
                const auto* Arg = ast::dynCast<ast::IdentifierExpr>((*Args)[ArgIdx].Value);
                INK_RETURN_IF(!Arg || !MatchesName(Arg->Name, Part), false);
                ++ArgIdx;
                if (Comma == std::string_view::npos)
                {
                    break;
                }
                Inner.remove_prefix(Comma + 1U);
            }
            return ArgIdx == Args->size();
        }

        struct RepresentationSignature
        {
                WellKnownItemKind Host;
                std::string_view Name;
                frontend::ast::RefModifierKind Receiver;
                std::string_view Result;
                RepresentationMethod Op;
        };

        constexpr RepresentationSignature RepresentationMethods[] = {
            {WellKnownItemKind::SliceType, "len", frontend::ast::RefModifierKind::ConstRef, "usize", RepresentationMethod::Length},
            {WellKnownItemKind::MutSliceType, "len", frontend::ast::RefModifierKind::ConstRef, "usize", RepresentationMethod::Length},
            {WellKnownItemKind::StringType, "len", frontend::ast::RefModifierKind::ConstRef, "usize", RepresentationMethod::Length},
            {WellKnownItemKind::SliceType, "asPtr", frontend::ast::RefModifierKind::None, "*const $0", RepresentationMethod::Pointer},
            {WellKnownItemKind::MutSliceType, "asPtr", frontend::ast::RefModifierKind::None, "*const $0", RepresentationMethod::Pointer},
            {WellKnownItemKind::MutSliceType, "asMutPtr", frontend::ast::RefModifierKind::None, "*$0", RepresentationMethod::MutablePointer},
            {WellKnownItemKind::StringType, "bytes", frontend::ast::RefModifierKind::ConstRef, "slice[u8]", RepresentationMethod::Bytes},
        };

        struct RuntimeMethodDescriptor
        {
                WellKnownItemKind Host;
                std::string_view Name;
                bool IsTemplate;
                hir::HirRuntimeReflectOpKind Op;
                std::size_t ParamCount;
        };

        inline constexpr RuntimeMethodDescriptor RuntimeReflectMethods[] = {
            {WellKnownItemKind::RuntimeTypeInfoStruct, "name", false, hir::HirRuntimeReflectOpKind::TypeInfoName, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "kind", false, hir::HirRuntimeReflectOpKind::TypeInfoKind, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "size", false, hir::HirRuntimeReflectOpKind::TypeInfoSize, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "align", false, hir::HirRuntimeReflectOpKind::TypeInfoAlign, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "baseType", false, hir::HirRuntimeReflectOpKind::TypeInfoBaseType, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "directInterfaces", false, hir::HirRuntimeReflectOpKind::TypeInfoDirectInterfaces, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "allInterfaces", false, hir::HirRuntimeReflectOpKind::TypeInfoAllInterfaces, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "fields", false, hir::HirRuntimeReflectOpKind::TypeInfoFields, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "methods", false, hir::HirRuntimeReflectOpKind::TypeInfoMethods, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "tagStorageIsSigned", false, hir::HirRuntimeReflectOpKind::TypeInfoTagStorageIsSigned, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "variants", false, hir::HirRuntimeReflectOpKind::TypeInfoVariants, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "tags", false, hir::HirRuntimeReflectOpKind::TypeInfoTags, 0U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "findField", false, hir::HirRuntimeReflectOpKind::TypeInfoFindField, 1U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "findMethod", false, hir::HirRuntimeReflectOpKind::TypeInfoFindMethod, 1U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "findMethod", true, hir::HirRuntimeReflectOpKind::TypeInfoFindMethodInInterface, 1U},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "findTag", true, hir::HirRuntimeReflectOpKind::TypeInfoFindTag, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "name", false, hir::HirRuntimeReflectOpKind::FieldName, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "offset", false, hir::HirRuntimeReflectOpKind::FieldOffset, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "size", false, hir::HirRuntimeReflectOpKind::FieldSize, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "align", false, hir::HirRuntimeReflectOpKind::FieldAlign, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "fieldType", false, hir::HirRuntimeReflectOpKind::FieldType, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "isPublic", false, hir::HirRuntimeReflectOpKind::FieldIsPublic, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "isConst", false, hir::HirRuntimeReflectOpKind::FieldIsConst, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "isMutable", false, hir::HirRuntimeReflectOpKind::FieldIsMutable, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "isPacked", false, hir::HirRuntimeReflectOpKind::FieldIsPacked, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "isRef", false, hir::HirRuntimeReflectOpKind::FieldIsRef, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "tags", false, hir::HirRuntimeReflectOpKind::FieldTags, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "findTag", true, hir::HirRuntimeReflectOpKind::FieldFindTag, 0U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "getPtr", true, hir::HirRuntimeReflectOpKind::FieldGetPtr, 1U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "getMutPtr", true, hir::HirRuntimeReflectOpKind::FieldGetMutPtr, 1U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "rawPtrConst", false, hir::HirRuntimeReflectOpKind::FieldRawPtrConst, 1U},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "rawPtrMut", false, hir::HirRuntimeReflectOpKind::FieldRawPtrMut, 1U},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "sourceInterface", false, hir::HirRuntimeReflectOpKind::MethodSourceInterface, 0U},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "name", false, hir::HirRuntimeReflectOpKind::MethodName, 0U},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "isPublic", false, hir::HirRuntimeReflectOpKind::MethodIsPublic, 0U},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "isStatic", false, hir::HirRuntimeReflectOpKind::MethodIsStatic, 0U},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "isVirtual", false, hir::HirRuntimeReflectOpKind::MethodIsVirtual, 0U},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "paramCount", false, hir::HirRuntimeReflectOpKind::MethodParamCount, 0U},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "tags", false, hir::HirRuntimeReflectOpKind::MethodTags, 0U},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "findTag", true, hir::HirRuntimeReflectOpKind::MethodFindTag, 0U},
            {WellKnownItemKind::RuntimeVariantInfoStruct, "name", false, hir::HirRuntimeReflectOpKind::VariantName, 0U},
            {WellKnownItemKind::RuntimeVariantInfoStruct, "isSigned", false, hir::HirRuntimeReflectOpKind::VariantIsSigned, 0U},
            {WellKnownItemKind::RuntimeVariantInfoStruct, "signedVal", false, hir::HirRuntimeReflectOpKind::VariantSignedVal, 0U},
            {WellKnownItemKind::RuntimeVariantInfoStruct, "unsignedVal", false, hir::HirRuntimeReflectOpKind::VariantUnsignedVal, 0U},
            {WellKnownItemKind::RuntimeVariantInfoStruct, "tags", false, hir::HirRuntimeReflectOpKind::VariantTags, 0U},
            {WellKnownItemKind::RuntimeVariantInfoStruct, "findTag", true, hir::HirRuntimeReflectOpKind::VariantFindTag, 0U},
            {WellKnownItemKind::RuntimeTagInfoStruct, "name", false, hir::HirRuntimeReflectOpKind::TagName, 0U},
            {WellKnownItemKind::RuntimeTagInfoStruct, "tagType", false, hir::HirRuntimeReflectOpKind::TagType, 0U},
            {WellKnownItemKind::RuntimeTagInfoStruct, "rawData", false, hir::HirRuntimeReflectOpKind::TagRawData, 0U},
            {WellKnownItemKind::RuntimeTagInfoStruct, "asPtr", true, hir::HirRuntimeReflectOpKind::TagAsPtr, 0U},
        };

        bool isOptionalInstanceOf(const SemaSession& Session, hir::TypeId Candidate, hir::DefId OptionalDef, hir::TypeId ExpectedElem) noexcept
        {
            const auto& Ty = Session.typeTable().get(Candidate);
            return Ty.Kind == hir::SemTypeKind::NominalInstance && Ty.NominalDef == OptionalDef && Ty.InstanceKey != nullptr && Ty.InstanceKey->CanonicalArgs.size() == 1U && Ty.InstanceKey->CanonicalArgs[0].isType() && Ty.InstanceKey->CanonicalArgs[0].typeArg() == ExpectedElem;
        }

        bool isConstSliceOf(const SemaSession& Session, hir::TypeId Candidate, hir::TypeId ExpectedElem) noexcept
        {
            const auto& Ty = Session.typeTable().get(Candidate);
            return Ty.Kind == hir::SemTypeKind::Slice && Ty.IsConstQual && Ty.ElementType == ExpectedElem;
        }

        bool verifyRuntimeMethodSignature(SemaSession& Session, const RuntimeMethodDescriptor& Desc, const SemDeclHeader& MethodHdr, std::string_view HostName, hir::DefId OptionalDef)
        {
            const auto& Types = Session.typeTable();
            const auto& Items = Session.wellKnownItems();
            const auto Fail = [&](std::string_view Reason)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapMethodSignatureMismatch>(MethodHdr.Origin.Source, MethodHdr.Origin.Span, Desc.Name, HostName, Reason);
                return false;
            };

            INK_RETURN_IF(MethodHdr.Visibility != frontend::ast::VisibilityKind::Public || MethodHdr.IsStatic || MethodHdr.IsComptime || MethodHdr.IsAsync || MethodHdr.IsGenerator, Fail("expected public runtime instance method"));
            INK_RETURN_IF(MethodHdr.AstDecl == nullptr || MethodHdr.AstDecl->getKind() != frontend::ast::DeclKind::Func, Fail("expected function declaration"));
            const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(MethodHdr.AstDecl);
            INK_RETURN_IF(!FnAst->Receiver || FnAst->Receiver->Modifier != frontend::ast::RefModifierKind::ConstRef, Fail("expected '&const self' receiver"));
            INK_RETURN_IF(FnAst->Body == nullptr || !FnAst->Body->Statements.empty(), Fail("expected empty placeholder body '{}'"));
            INK_RETURN_IF(FnAst->Params.HasCVariadic || FnAst->Params.Params.size() != Desc.ParamCount, Fail("unexpected parameter count"));

            if (Desc.IsTemplate)
            {
                using Op = hir::HirRuntimeReflectOpKind;
                const auto Signature = [&]() -> BootstrapSignature
                {
                    switch (Desc.Op)
                    {
                    case Op::TypeInfoFindMethodInInterface:
                        return {1U, "optional[RuntimeMethodInfo]", "&const string"};
                    case Op::FieldGetPtr:
                        return {1U, "*const $0", "*const u8"};
                    case Op::FieldGetMutPtr:
                        return {1U, "*$0", "*u8"};
                    default:
                        return {1U, "*const $0"};
                    }
                }();
                return WellKnownItems::matchesBootstrapSignature(MethodHdr, Signature, true) || Fail("template, parameter or return type mismatch");
            }

            const SemFunctionDetail* Detail = Session.findFunctionDetail(MethodHdr.Def);
            INK_RETURN_IF(Detail == nullptr, Fail("method signature failed to resolve"));
            const auto& Sig = Detail->Signature.CanonicalSig;
            INK_RETURN_IF(Sig.Params.size() != Desc.ParamCount, Fail("unexpected resolved parameter count"));

            const auto NominalOf = [&](WellKnownItemKind K) -> hir::TypeId
            {
                const auto D = Items.tryGet(K);
                return D ? Types.findNominal(*D).value_or(hir::TypeId{}) : hir::TypeId{};
            };
            const hir::TypeId StrTy = Types.builtinString();
            const hir::TypeId BoolTy = Types.builtinBool();
            const hir::TypeId USizeTy = Types.builtinSizeInt(hir::Signedness::Unsigned);
            const hir::TypeId I64Ty = Types.builtinInt(64U, hir::Signedness::Signed);
            const hir::TypeId U64Ty = Types.builtinInt(64U, hir::Signedness::Unsigned);
            const hir::TypeId U8Ty = Types.builtinInt(8U, hir::Signedness::Unsigned);
            const hir::TypeId TypeKindTy = NominalOf(WellKnownItemKind::TypeKindEnum);
            const hir::TypeId RTypeTy = NominalOf(WellKnownItemKind::RuntimeTypeInfoStruct);
            const hir::TypeId RFieldTy = NominalOf(WellKnownItemKind::RuntimeFieldInfoStruct);
            const hir::TypeId RMethodTy = NominalOf(WellKnownItemKind::RuntimeMethodInfoStruct);
            const hir::TypeId RVariantTy = NominalOf(WellKnownItemKind::RuntimeVariantInfoStruct);
            const hir::TypeId RTagTy = NominalOf(WellKnownItemKind::RuntimeTagInfoStruct);

            const auto CheckParamIsConstRefString = [&]()
            {
                INK_RETURN_IF(Sig.Params.size() != 1U, false);
                const auto& P = Types.get(Sig.Params[0].Type);
                return P.Kind == hir::SemTypeKind::Reference && P.IsConstQual && P.ElementType == StrTy;
            };
            const auto CheckParamIsBytePtr = [&](bool IsConst)
            {
                INK_RETURN_IF(Sig.Params.size() != 1U, false);
                const auto& P = Types.get(Sig.Params[0].Type);
                return P.Kind == hir::SemTypeKind::Pointer && P.IsConstQual == IsConst && P.ElementType == U8Ty;
            };

            const hir::TypeId Ret = Sig.ReturnType;
            bool Match = false;
            switch (Desc.Op)
            {
            case hir::HirRuntimeReflectOpKind::TypeInfoName:
            case hir::HirRuntimeReflectOpKind::FieldName:
            case hir::HirRuntimeReflectOpKind::MethodName:
            case hir::HirRuntimeReflectOpKind::VariantName:
            case hir::HirRuntimeReflectOpKind::TagName:
                Match = Ret == StrTy;
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoKind:
                Match = Ret == TypeKindTy;
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoSize:
            case hir::HirRuntimeReflectOpKind::TypeInfoAlign:
            case hir::HirRuntimeReflectOpKind::FieldOffset:
            case hir::HirRuntimeReflectOpKind::FieldSize:
            case hir::HirRuntimeReflectOpKind::FieldAlign:
            case hir::HirRuntimeReflectOpKind::MethodParamCount:
                Match = Ret == USizeTy;
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoBaseType:
            case hir::HirRuntimeReflectOpKind::FieldType:
            case hir::HirRuntimeReflectOpKind::MethodSourceInterface:
            case hir::HirRuntimeReflectOpKind::TagType:
                Match = isOptionalInstanceOf(Session, Ret, OptionalDef, RTypeTy);
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoDirectInterfaces:
            case hir::HirRuntimeReflectOpKind::TypeInfoAllInterfaces:
                Match = isConstSliceOf(Session, Ret, RTypeTy);
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoFields:
                Match = isConstSliceOf(Session, Ret, RFieldTy);
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoMethods:
                Match = isConstSliceOf(Session, Ret, RMethodTy);
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoTagStorageIsSigned:
                Match = isOptionalInstanceOf(Session, Ret, OptionalDef, BoolTy);
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoVariants:
                Match = isConstSliceOf(Session, Ret, RVariantTy);
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoTags:
            case hir::HirRuntimeReflectOpKind::FieldTags:
            case hir::HirRuntimeReflectOpKind::MethodTags:
            case hir::HirRuntimeReflectOpKind::VariantTags:
                Match = isConstSliceOf(Session, Ret, RTagTy);
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoFindField:
                Match = CheckParamIsConstRefString() && isOptionalInstanceOf(Session, Ret, OptionalDef, RFieldTy);
                break;
            case hir::HirRuntimeReflectOpKind::TypeInfoFindMethod:
                Match = CheckParamIsConstRefString() && isOptionalInstanceOf(Session, Ret, OptionalDef, RMethodTy);
                break;
            case hir::HirRuntimeReflectOpKind::FieldIsPublic:
            case hir::HirRuntimeReflectOpKind::FieldIsConst:
            case hir::HirRuntimeReflectOpKind::FieldIsMutable:
            case hir::HirRuntimeReflectOpKind::FieldIsPacked:
            case hir::HirRuntimeReflectOpKind::FieldIsRef:
            case hir::HirRuntimeReflectOpKind::MethodIsPublic:
            case hir::HirRuntimeReflectOpKind::MethodIsStatic:
            case hir::HirRuntimeReflectOpKind::MethodIsVirtual:
            case hir::HirRuntimeReflectOpKind::VariantIsSigned:
                Match = Ret == BoolTy;
                break;
            case hir::HirRuntimeReflectOpKind::VariantSignedVal:
                Match = Ret == I64Ty;
                break;
            case hir::HirRuntimeReflectOpKind::VariantUnsignedVal:
                Match = Ret == U64Ty;
                break;
            case hir::HirRuntimeReflectOpKind::FieldRawPtrConst:
                {
                    const auto& R = Types.get(Ret);
                    Match = CheckParamIsBytePtr(true) && R.Kind == hir::SemTypeKind::Pointer && R.IsConstQual && R.ElementType == U8Ty;
                    break;
                }
            case hir::HirRuntimeReflectOpKind::FieldRawPtrMut:
                {
                    const auto& R = Types.get(Ret);
                    Match = CheckParamIsBytePtr(false) && R.Kind == hir::SemTypeKind::Pointer && !R.IsConstQual && R.ElementType == U8Ty;
                    break;
                }
            case hir::HirRuntimeReflectOpKind::TagRawData:
                {
                    const auto& R = Types.get(Ret);
                    Match = R.Kind == hir::SemTypeKind::Pointer && R.IsConstQual && R.ElementType == U8Ty;
                    break;
                }
            default:
                Match = true;
                break;
            }
            INK_RETURN_IF(!Match, Fail("parameter or return type mismatch"));
            return true;
        }
    } // namespace

    std::optional<RepresentationMethod> WellKnownItems::identifyRepresentationMethod(const SemaSession& Session, hir::DefId MethodDef)
    {
        namespace ast = frontend::ast;
        const auto* Header = Session.findLoadedDeclHeader(MethodDef);
        INK_RETURN_IF(!Header || Header->Kind != SemDeclKind::Method || Header->Visibility != ast::VisibilityKind::Public || Header->IsTemplate || Header->IsStatic || Header->IsAsync || Header->IsGenerator || Header->IsComptime, std::nullopt);
        const auto Host = Session.wellKnownItems().identify(Header->OwnerDef);
        INK_RETURN_IF(!Host, std::nullopt);
        const auto Name = core::NamePool::instance().text(Header->Name);
        for (const auto& Entry : RepresentationMethods)
        {
            if (Entry.Host != *Host || Entry.Name != Name)
            {
                continue;
            }
            if (Header->AstDecl)
            {
                const auto* Fn = ast::dynCast<ast::FuncDecl>(Header->AstDecl);
                const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                const auto* Composite = Owner && Owner->AstDecl ? ast::dynCast<ast::CompositeTypeDecl>(Owner->AstDecl) : nullptr;
                INK_RETURN_IF(!Composite || !Fn || !Fn->Receiver || Fn->Receiver->Modifier != Entry.Receiver || !Fn->Params.Params.empty() || Fn->Params.HasCVariadic || !matchesBootstrapType(Fn->ReturnType, Entry.Result, Composite->modifiers().Template), std::nullopt);
            }
            else
            {
                // Precompiled std.builtin has passed the layout and result-type checks at publication.
                if (const auto* Detail = Session.findFunctionDetail(MethodDef))
                {
                    INK_RETURN_IF(!Detail->Signature.CanonicalSig.Params.empty() || !Detail->Signature.HasReceiver, std::nullopt);
                    INK_RETURN_IF(Entry.Receiver == ast::RefModifierKind::ConstRef ? !Detail->Signature.ReceiverIsConstRef : !Detail->Signature.ReceiverIsByValue, std::nullopt);
                }
                else
                {
                    INK_RETURN_IF(Session.getSourceModule(ModuleId{MethodDef.ModuleIndex}) != nullptr, std::nullopt);
                }
            }
            return Entry.Op;
        }
        return std::nullopt;
    }

    std::optional<hir::HirRuntimeReflectOpKind> WellKnownItems::identifyRuntimeReflectMethod(const SemaSession& Session, hir::DefId MethodDef) noexcept
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(MethodDef);
        INK_RETURN_IF(Header == nullptr || Header->Kind != SemDeclKind::Method || !Header->OwnerDef.valid(), std::nullopt);
        const auto HostKind = Session.wellKnownItems().identify(Header->OwnerDef);
        INK_RETURN_IF(!HostKind || !isRuntimeReflectHandleKind(*HostKind), std::nullopt);
        const std::string_view Name = core::NamePool::instance().text(Header->Name);
        for (const auto& Desc : RuntimeReflectMethods)
        {
            if (Desc.Host == *HostKind && Desc.Name == Name && Desc.IsTemplate == Header->IsTemplate)
            {
                return Desc.Op;
            }
        }
        return std::nullopt;
    }

    std::optional<hir::HirIntrinsicKind> WellKnownItems::identifyCoreEmptyBodyIntrinsic(const SemaSession& Session, hir::DefId FuncDef) noexcept
    {
        const auto WK = Session.wellKnownItems().identify(FuncDef);
        INK_RETURN_IF(!WK.has_value(), std::nullopt);
        switch (*WK)
        {
        case WellKnownItemKind::IndexUncheckedIntrinsic:
            return hir::HirIntrinsicKind::IndexUnchecked;
        case WellKnownItemKind::CharFromU32Intrinsic:
            return hir::HirIntrinsicKind::CharFromU32;
        case WellKnownItemKind::SwapIntrinsic:
            return hir::HirIntrinsicKind::Swap;
        case WellKnownItemKind::DefaultInitElementIntrinsic:
            return hir::HirIntrinsicKind::DefaultInitElement;
        case WellKnownItemKind::CopyInitElementIntrinsic:
            return hir::HirIntrinsicKind::CopyInitElement;
        case WellKnownItemKind::FloatToStringIntrinsic:
            return hir::HirIntrinsicKind::FloatToString;
        case WellKnownItemKind::RawAllocArrayIntrinsic:
            return hir::HirIntrinsicKind::RawAllocArray;
        case WellKnownItemKind::RawFreeArrayIntrinsic:
            return hir::HirIntrinsicKind::RawFreeArray;
        case WellKnownItemKind::PtrByteOffsetIntrinsic:
            return hir::HirIntrinsicKind::PtrByteOffset;
        case WellKnownItemKind::PtrAlignUpIntrinsic:
            return hir::HirIntrinsicKind::PtrAlignUp;
        case WellKnownItemKind::TakeBufferElementIntrinsic:
            return hir::HirIntrinsicKind::TakeBufferElement;
        case WellKnownItemKind::StringFromUtf8Intrinsic:
            return hir::HirIntrinsicKind::StringFromUtf8;
        case WellKnownItemKind::CountOnesIntrinsic:
            return hir::HirIntrinsicKind::CountOnes;
        case WellKnownItemKind::LeadingZerosIntrinsic:
            return hir::HirIntrinsicKind::LeadingZeros;
        case WellKnownItemKind::TrailingZerosIntrinsic:
            return hir::HirIntrinsicKind::TrailingZeros;
        case WellKnownItemKind::SwapBytesIntrinsic:
            return hir::HirIntrinsicKind::SwapBytes;
        case WellKnownItemKind::RotateLeftIntrinsic:
            return hir::HirIntrinsicKind::RotateLeft;
        case WellKnownItemKind::RotateRightIntrinsic:
            return hir::HirIntrinsicKind::RotateRight;
        case WellKnownItemKind::OverflowAddIntrinsic:
            return hir::HirIntrinsicKind::OverflowAdd;
        case WellKnownItemKind::OverflowSubIntrinsic:
            return hir::HirIntrinsicKind::OverflowSub;
        case WellKnownItemKind::OverflowMulIntrinsic:
            return hir::HirIntrinsicKind::OverflowMul;
        case WellKnownItemKind::IsComptimeIntrinsic:
            return hir::HirIntrinsicKind::IsComptime;
        case WellKnownItemKind::AtomicLoadIntrinsic:
        case WellKnownItemKind::AtomicStoreIntrinsic:
        case WellKnownItemKind::AtomicExchangeIntrinsic:
        case WellKnownItemKind::AtomicCompareExchangeIntrinsic:
        case WellKnownItemKind::AtomicCompareExchangeWeakIntrinsic:
        case WellKnownItemKind::AtomicFetchAddIntrinsic:
        case WellKnownItemKind::AtomicFetchSubIntrinsic:
        case WellKnownItemKind::AtomicFetchAndIntrinsic:
        case WellKnownItemKind::AtomicFetchOrIntrinsic:
        case WellKnownItemKind::AtomicFetchXorIntrinsic:
        case WellKnownItemKind::AtomicFetchMaxIntrinsic:
        case WellKnownItemKind::AtomicFetchMinIntrinsic:
        case WellKnownItemKind::AtomicFenceIntrinsic:
            return hir::HirIntrinsicKind::AtomicOp;
        default:
            return std::nullopt;
        }
    }

    bool WellKnownItems::isBuiltinEmptyBodyIntrinsic(const SemaSession& Session, hir::DefId MethodDef) noexcept
    {
        INK_RETURN_IF(Session.wellKnownItems().identify(MethodDef) == WellKnownItemKind::AttrInfoAsRecordIntrinsic, true);
        INK_RETURN_IF(identifyCoreEmptyBodyIntrinsic(Session, MethodDef).has_value(), true);
        return identifyRuntimeReflectMethod(Session, MethodDef).has_value();
    }

    bool WellKnownItems::bind(WellKnownItemKind Kind, hir::DefId Def)
    {
        const auto Index = static_cast<std::size_t>(Kind);
        INK_RETURN_IF(Index >= Bindings.size() || !Def.valid(), false);
        INK_RETURN_IF(Bindings[Index].valid() && Bindings[Index] != Def, false);
        if (const auto [Entry, Inserted] = ReverseBindings.try_emplace(Def, Kind); !Inserted && Entry->second != Kind)
        {
            return false;
        }
        Bindings[Index] = Def;
        return true;
    }

    bool WellKnownItems::isBound(WellKnownItemKind Kind) const noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < Bindings.size() && Bindings[Index].valid();
    }

    hir::DefId WellKnownItems::require(WellKnownItemKind Kind) const noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        INK_CHECK(Index < Bindings.size() && Bindings[Index].valid());
        return Bindings[Index];
    }

    std::optional<hir::DefId> WellKnownItems::tryGet(WellKnownItemKind Kind) const noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        INK_RETURN_IF(Index >= Bindings.size() || !Bindings[Index].valid(), std::nullopt);
        return Bindings[Index];
    }

    std::optional<WellKnownItemKind> WellKnownItems::identify(hir::DefId Def) const noexcept
    {
        INK_RETURN_IF(!Def.valid(), std::nullopt);
        const auto Found = ReverseBindings.find(Def);
        INK_RETURN_IF(Found == ReverseBindings.end(), std::nullopt);
        return Found->second;
    }

    void WellKnownItems::syncTypeTableBindings(SemaSession& Session)
    {
        const auto& Items = Session.wellKnownItems();
        if (const auto StrDef = Items.tryGet(WellKnownItemKind::StringType))
        {
            Session.typeTable().bindBuiltinStringDef(*StrDef);
        }
        const auto SliceDef = Items.tryGet(WellKnownItemKind::SliceType);
        const auto MutSliceDef = Items.tryGet(WellKnownItemKind::MutSliceType);
        if (SliceDef && MutSliceDef)
        {
            Session.typeTable().bindBuiltinSliceDefs(*SliceDef, *MutSliceDef);
        }
        if (const auto TaskDef = Items.tryGet(WellKnownItemKind::TaskType))
        {
            Session.typeTable().bindTaskTemplate(*TaskDef);
        }
        if (const auto GenDef = Items.tryGet(WellKnownItemKind::GeneratorType))
        {
            Session.typeTable().bindGeneratorTemplate(*GenDef, hir::GeneratorKind::Sync);
        }
        if (const auto AsyncGenDef = Items.tryGet(WellKnownItemKind::AsyncGeneratorType))
        {
            Session.typeTable().bindGeneratorTemplate(*AsyncGenDef, hir::GeneratorKind::Async);
        }
        for (std::size_t KindIdx = 0U; KindIdx < static_cast<std::size_t>(WellKnownItemKind::Count); ++KindIdx)
        {
            const auto Kind = static_cast<WellKnownItemKind>(KindIdx);
            const auto Def = Items.tryGet(Kind);
            if (!Def.has_value())
            {
                continue;
            }
            if (isComptimeOnlyBuiltinKind(Kind))
            {
                const hir::TypeId Nom = Session.typeTable().internNominal(*Def, hir::TypeFlags::None);
                Session.typeTable().updateNominalFlags(Nom, hir::TypeFlags::IsComptimeOnly);
            }
            else if (isRuntimeReflectHandleKind(Kind))
            {
                Session.typeTable().bindRuntimeReflectHandle(*Def);
                const hir::TypeId Nom = Session.typeTable().internNominal(*Def, hir::TypeFlags::None);
                Session.typeTable().updateNominalFlags(Nom, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
            }
        }
    }

    bool WellKnownItems::verifyBuiltinModuleBindings(SemaSession& Session, ModuleId BuiltinModule) const
    {
        const SourceModuleProvider* SrcMod = Session.getSourceModule(BuiltinModule);
        const bool FullSourceCheck = Session.options().Mode == BootstrapMode::BuildingBuiltin || (SrcMod != nullptr && SrcMod->astRoot() != nullptr);

        const auto MatchesBasic = [&](WellKnownItemKind Kind, std::string_view Name, SemDeclKind DeclKind)
        {
            const auto Def = tryGet(Kind);
            INK_RETURN_IF(!Def || Def->ModuleIndex != BuiltinModule.Index, false);
            const auto* Header = Session.findLoadedDeclHeader(*Def);
            return Header != nullptr && Header->Kind == DeclKind && Header->Visibility == frontend::ast::VisibilityKind::Public && core::NamePool::instance().text(Header->Name) == Name;
        };

        if (!FullSourceCheck)
        {
            INK_RETURN_IF(!MatchesBasic(WellKnownItemKind::StringType, hir::describeBuiltin(hir::BuiltinType::String).Name, SemDeclKind::Struct), false);
            INK_RETURN_IF(!MatchesBasic(WellKnownItemKind::SliceType, builtinConstructorName(BuiltinTypeConstructor::Slice), SemDeclKind::Struct), false);
            INK_RETURN_IF(!MatchesBasic(WellKnownItemKind::MutSliceType, builtinConstructorName(BuiltinTypeConstructor::MutSlice), SemDeclKind::Struct), false);
            for (const auto& Form : SpecialForms)
            {
                INK_RETURN_IF(!MatchesBasic(Form.Kind, Form.Name, SemDeclKind::BuiltinIntrinsic), false);
            }
            return true;
        }

        const core::SourceId ModSource = SrcMod != nullptr ? SrcMod->sourceId() : core::SourceId{};
        bool AllOk = true;

        for (const auto& Form : SpecialForms)
        {
            if (!MatchesBasic(Form.Kind, Form.Name, SemDeclKind::BuiltinIntrinsic))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, Form.Name, core::BuiltinModulePath);
                AllOk = false;
            }
        }

        // Verify all required source declarations exist with expected kind, public visibility, and template header.
        for (const auto& Expect : BuiltinSourceDecls)
        {
            const auto Def = tryGet(Expect.Kind);
            if (!Def || Def->ModuleIndex != BuiltinModule.Index)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, Expect.Name, core::BuiltinModulePath);
                AllOk = false;
                continue;
            }
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(*Def);
            if (Header == nullptr || Header->Kind != Expect.DeclKind || Header->Visibility != frontend::ast::VisibilityKind::Public || core::NamePool::instance().text(Header->Name) != Expect.Name || Header->IsTemplate != Expect.IsTemplate)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Header ? Header->Origin.Source : ModSource, Header ? Header->Origin.Span : core::SourceRange{}, Expect.Name, "declaration kind, visibility, or template header mismatch");
                AllOk = false;
                continue;
            }
            if (Expect.IsTemplate)
            {
                const auto SkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(*Def));
                const TemplateSkeleton* Skel = SkelRes ? *SkelRes : nullptr;
                if (Skel == nullptr || Skel->Params.size() != 1U || !Skel->Params[0].IsTypeParam || Skel->Params[0].IsPack || Skel->Params[0].HasDefault)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Header->Origin.Source, Header->Origin.Span, Expect.Name, "expected template[T: type]");
                    AllOk = false;
                }
            }
        }

        // Verify string private representation fields: data: *const u8, taggedLen: usize.
        if (const auto StrDef = tryGet(WellKnownItemKind::StringType))
        {
            const auto* StrHdr = Session.findLoadedDeclHeader(*StrDef);
            const auto* StrInfo = Session.layoutTable().findNominalInfo(Session.typeTable().builtinString());
            const auto U8Ptr = Session.typeTable().internPointer(Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned), hir::Qualifier::Const);
            const auto USizeTy = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
            if (!StrInfo || StrInfo->Fields.size() != 2U || core::NamePool::instance().text(StrInfo->Fields[0].Name) != "data" || StrInfo->Fields[0].FieldType != U8Ptr || core::NamePool::instance().text(StrInfo->Fields[1].Name) != "taggedLen" || StrInfo->Fields[1].FieldType != USizeTy)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(StrHdr ? StrHdr->Origin.Source : ModSource, StrHdr ? StrHdr->Origin.Span : core::SourceRange{}, "string", "expected private fields (data: *const u8, taggedLen: usize)");
                AllOk = false;
            }
        }

        const auto VerifyRepresentation = [&](WellKnownItemKind Kind, std::string_view Name, std::string_view PointerPattern, std::string_view CountName)
        {
            const auto Def = tryGet(Kind);
            INK_RETURN_IF(!Def, false);
            const auto* Header = Session.findLoadedDeclHeader(*Def);
            const auto* Host = Header && Header->AstDecl ? frontend::ast::dynCast<frontend::ast::CompositeTypeDecl>(Header->AstDecl) : nullptr;
            const auto ContainerRes = Session.unwrapModuleLoad(Session.getExpandedContainer(*Def, nullptr));
            const auto* Container = ContainerRes ? *ContainerRes : nullptr;
            INK_RETURN_IF(!Container || !Host, false);
            std::size_t FieldCount = 0U;
            bool Valid = true;
            for (const auto Member : Container->OrderedDecls)
            {
                const auto* Field = Session.findLoadedDeclHeader(Member);
                if (!Field || Field->Kind != SemDeclKind::Field)
                {
                    continue;
                }
                const auto* Var = Field->AstDecl ? frontend::ast::dynCast<frontend::ast::VarDecl>(Field->AstDecl) : nullptr;
                const bool First = FieldCount++ == 0U;
                Valid &= Field->Visibility == frontend::ast::VisibilityKind::Private && !Field->IsStatic && core::NamePool::instance().text(Field->Name) == (First ? "data" : CountName) && Var && Var->Bindings.size() == 1U && matchesBootstrapType(Var->Bindings.front().Type, First ? PointerPattern : "usize", Host->modifiers().Template);
            }
            if (!Valid || FieldCount != 2U)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Header->Origin.Source, Header->Origin.Span, Name, "invalid private representation field order, type or visibility");
                return false;
            }
            return true;
        };
        AllOk &= VerifyRepresentation(WellKnownItemKind::StringType, "string", "*const u8", "taggedLen");
        AllOk &= VerifyRepresentation(WellKnownItemKind::SliceType, "slice", "*const $0", "count");
        AllOk &= VerifyRepresentation(WellKnownItemKind::MutSliceType, "mut_slice", "*$0", "count");
        for (const auto& Entry : RepresentationMethods)
        {
            const auto Owner = tryGet(Entry.Host);
            const auto ContainerRes = Owner ? Session.unwrapModuleLoad(Session.getExpandedContainer(*Owner, nullptr)) : std::nullopt;
            const auto* Container = ContainerRes ? *ContainerRes : nullptr;
            if (Container && !std::ranges::any_of(Container->OrderedDecls, [&](hir::DefId Def)
                                                  {
                                                      return identifyRepresentationMethod(Session, Def) == Entry.Op;
                                                  }))
            {
                const auto* Host = Session.findLoadedDeclHeader(*Owner);
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapMethodSignatureMismatch>(Host->Origin.Source, Host->Origin.Span, Entry.Name, core::NamePool::instance().text(Host->Name), "missing representation method with the expected receiver and result");
                AllOk = false;
            }
        }

        // Verify decorator output structs (TypeAugment, InterfaceAugment, FuncWrap) fields, order, types, and defaults.
        const auto VerifyStructFields = [&](WellKnownItemKind StructKind, std::string_view StructName, std::span<const std::tuple<std::string_view, hir::TypeId, bool>> ExpectedFields)
        {
            const auto Def = tryGet(StructKind);
            INK_RETURN_IF(!Def, true);
            const auto* Hdr = Session.findLoadedDeclHeader(*Def);
            const auto Type = Session.typeTable().findNominal(*Def);
            const auto* Info = Type ? Session.layoutTable().findNominalInfo(*Type) : nullptr;
            if (!Info || Info->Fields.size() != ExpectedFields.size())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Hdr ? Hdr->Origin.Source : ModSource, Hdr ? Hdr->Origin.Span : core::SourceRange{}, StructName, "field count mismatch");
                return false;
            }
            for (std::size_t I = 0U; I < ExpectedFields.size(); ++I)
            {
                const auto& [ExpName, ExpType, ExpHasDefault] = ExpectedFields[I];
                const auto* VarDet = Session.findVarDetail(Info->Fields[I].FieldDef);
                if (core::NamePool::instance().text(Info->Fields[I].Name) != ExpName || Info->Fields[I].FieldType != ExpType || VarDet == nullptr || VarDet->HasInitializer != ExpHasDefault)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Hdr ? Hdr->Origin.Source : ModSource, Hdr ? Hdr->Origin.Span : core::SourceRange{}, StructName, "field '" + std::string(ExpName) + "' name, type, or default mismatch");
                    return false;
                }
            }
            return true;
        };

        const auto& Types = Session.typeTable();
        const std::array TypeAugmentFields = {
            std::tuple<std::string_view, hir::TypeId, bool>{"bases", Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Base), true},
            std::tuple<std::string_view, hir::TypeId, bool>{"members", Types.builtinCodeFragment(frontend::ast::CodeSlotKind::TypeMember), true},
            std::tuple<std::string_view, hir::TypeId, bool>{"topLevel", Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Decl), true},
        };
        const std::array IfaceAugmentFields = {
            std::tuple<std::string_view, hir::TypeId, bool>{"bases", Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Base), true},
            std::tuple<std::string_view, hir::TypeId, bool>{"members", Types.builtinCodeFragment(frontend::ast::CodeSlotKind::InterfaceMember), true},
            std::tuple<std::string_view, hir::TypeId, bool>{"topLevel", Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Decl), true},
        };
        const std::array FuncWrapFields = {
            std::tuple<std::string_view, hir::TypeId, bool>{"body", Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Stmt), false},
            std::tuple<std::string_view, hir::TypeId, bool>{"topLevel", Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Decl), true},
        };
        AllOk &= VerifyStructFields(WellKnownItemKind::TypeAugmentStruct, "TypeAugment", TypeAugmentFields);
        AllOk &= VerifyStructFields(WellKnownItemKind::InterfaceAugmentStruct, "InterfaceAugment", IfaceAugmentFields);
        AllOk &= VerifyStructFields(WellKnownItemKind::FuncWrapStruct, "FuncWrap", FuncWrapFields);

        // Verify meta enum variant names and ordinals match builtin_meta_enums.def.
        const auto VerifyMetaEnum = [&](WellKnownItemKind EnumKind, std::string_view EnumName, std::span<const std::pair<std::string_view, std::uint64_t>> ExpectedVariants)
        {
            const auto Def = tryGet(EnumKind);
            INK_RETURN_IF(!Def, true);
            const auto* Hdr = Session.findLoadedDeclHeader(*Def);
            const auto Type = Session.typeTable().findNominal(*Def);
            const auto* Info = Type ? Session.layoutTable().findNominalInfo(*Type) : nullptr;
            if (!Info || Info->EnumVariants.size() != ExpectedVariants.size())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Hdr ? Hdr->Origin.Source : ModSource, Hdr ? Hdr->Origin.Span : core::SourceRange{}, EnumName, "meta enum variant count mismatch");
                return false;
            }
            for (std::size_t I = 0U; I < ExpectedVariants.size(); ++I)
            {
                const auto& [ExpName, ExpOrdinal] = ExpectedVariants[I];
                const auto& Actual = Info->EnumVariants[I];
                const bool NegativeSigned = Actual.IsSigned && static_cast<std::int64_t>(Actual.DiscriminantBits) < 0;
                if (core::NamePool::instance().text(Actual.Name) != ExpName || NegativeSigned || Actual.DiscriminantBits != ExpOrdinal)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Hdr ? Hdr->Origin.Source : ModSource, Hdr ? Hdr->Origin.Span : core::SourceRange{}, EnumName, "variant '" + std::string(ExpName) + "' name or ordinal mismatch");
                    return false;
                }
            }
            return true;
        };
        static constexpr std::pair<std::string_view, std::uint64_t> ExpectedMetaTargets[] = {
#define INK_META_TARGET_ENUM(Name, Ordinal) {#Name, Ordinal},
#include "ink/sema/session/builtin_meta_enums.def"
#undef INK_META_TARGET_ENUM
        };
        static constexpr std::pair<std::string_view, std::uint64_t> ExpectedDeclScopes[] = {
#define INK_DECL_SCOPE_ENUM(Name, Ordinal) {#Name, Ordinal},
#include "ink/sema/session/builtin_meta_enums.def"
#undef INK_DECL_SCOPE_ENUM
        };
        static constexpr std::pair<std::string_view, std::uint64_t> ExpectedAttrRetentions[] = {
#define INK_ATTR_RETENTION_ENUM(Name, Ordinal) {#Name, Ordinal},
#include "ink/sema/session/builtin_meta_enums.def"
#undef INK_ATTR_RETENTION_ENUM
        };
        static constexpr std::pair<std::string_view, std::uint64_t> ExpectedDecoratorRoles[] = {
#define INK_DECORATOR_ROLE_ENUM(Name, Ordinal) {#Name, Ordinal},
#include "ink/sema/session/builtin_meta_enums.def"
#undef INK_DECORATOR_ROLE_ENUM
        };
        AllOk &= VerifyMetaEnum(WellKnownItemKind::MetaTargetEnum, "MetaTarget", ExpectedMetaTargets);
        AllOk &= VerifyMetaEnum(WellKnownItemKind::DeclScopeEnum, "DeclScope", ExpectedDeclScopes);
        AllOk &= VerifyMetaEnum(WellKnownItemKind::AttrRetentionEnum, "AttrRetention", ExpectedAttrRetentions);
        AllOk &= VerifyMetaEnum(WellKnownItemKind::DecoratorRoleEnum, "DecoratorRole", ExpectedDecoratorRoles);

        // Verify AttrInfo.asRecord[T: type](&const self) -> *const T.
        if (const auto AsRecDef = tryGet(WellKnownItemKind::AttrInfoAsRecordIntrinsic))
        {
            const auto* Hdr = Session.findLoadedDeclHeader(*AsRecDef);
            const auto* FnAst = Hdr && Hdr->AstDecl && Hdr->AstDecl->getKind() == frontend::ast::DeclKind::Func ? frontend::ast::cast<frontend::ast::FuncDecl>(Hdr->AstDecl) : nullptr;
            const auto* Tpl = FnAst ? FnAst->modifiers().Template : nullptr;
            if (!Hdr || !FnAst || !Hdr->IsComptime || !Hdr->IsTemplate || Hdr->Visibility != frontend::ast::VisibilityKind::Public || !FnAst->Receiver || FnAst->Receiver->Modifier != frontend::ast::RefModifierKind::ConstRef || !FnAst->Params.Params.empty() || !Tpl || Tpl->Params.size() != 1U || !FnAst->Body || !FnAst->Body->Statements.empty())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapMethodSignatureMismatch>(Hdr ? Hdr->Origin.Source : ModSource, Hdr ? Hdr->Origin.Span : core::SourceRange{}, "asRecord", "AttrInfo", "expected public comptime template[T: type] func asRecord(&const self) -> *const T {}");
                AllOk = false;
            }
        }
        else
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, "AttrInfo.asRecord", core::BuiltinModulePath);
            AllOk = false;
        }

        // Verify all 5 Runtime*Info handle structs have zero fields and all expected intrinsic method signatures.
        const auto OptDef = tryGet(WellKnownItemKind::OptionalType);
        const std::array RuntimeHosts = {
            std::pair{WellKnownItemKind::RuntimeTypeInfoStruct, std::string_view{"RuntimeTypeInfo"}},
            std::pair{WellKnownItemKind::RuntimeFieldInfoStruct, std::string_view{"RuntimeFieldInfo"}},
            std::pair{WellKnownItemKind::RuntimeMethodInfoStruct, std::string_view{"RuntimeMethodInfo"}},
            std::pair{WellKnownItemKind::RuntimeVariantInfoStruct, std::string_view{"RuntimeVariantInfo"}},
            std::pair{WellKnownItemKind::RuntimeTagInfoStruct, std::string_view{"RuntimeTagInfo"}},
        };
        for (const auto& [HostKind, HostName] : RuntimeHosts)
        {
            const auto HostDef = tryGet(HostKind);
            if (!HostDef)
            {
                continue;
            }
            const auto* HostHdr = Session.findLoadedDeclHeader(*HostDef);
            const auto HostTy = Types.findNominal(*HostDef);
            const auto* HostInfo = HostTy ? Session.layoutTable().findNominalInfo(*HostTy) : nullptr;
            if (!HostInfo || !HostInfo->Fields.empty())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(HostHdr ? HostHdr->Origin.Source : ModSource, HostHdr ? HostHdr->Origin.Span : core::SourceRange{}, HostName, "runtime reflection handle must not declare user fields");
                AllOk = false;
            }
            const auto HostContRes = Session.unwrapModuleLoad(Session.getExpandedContainer(*HostDef, nullptr));
            const auto* HostCont = HostContRes ? *HostContRes : nullptr;
            if (!HostCont || !OptDef)
            {
                continue;
            }
            for (const auto& Desc : RuntimeReflectMethods)
            {
                if (Desc.Host != HostKind)
                {
                    continue;
                }
                const SemDeclHeader* FoundMethod = nullptr;
                for (const hir::DefId MDef : HostCont->OrderedDecls)
                {
                    const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                    if (MHdr && MHdr->Kind == SemDeclKind::Method && core::NamePool::instance().text(MHdr->Name) == Desc.Name && MHdr->IsTemplate == Desc.IsTemplate)
                    {
                        FoundMethod = MHdr;
                        break;
                    }
                }
                if (FoundMethod == nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(HostHdr ? HostHdr->Origin.Source : ModSource, HostHdr ? HostHdr->Origin.Span : core::SourceRange{}, std::string(HostName) + "." + std::string(Desc.Name), core::BuiltinModulePath);
                    AllOk = false;
                    continue;
                }
                AllOk &= verifyRuntimeMethodSignature(Session, Desc, *FoundMethod, HostName, *OptDef);
            }
        }

        // Verify optional[T] template matches OptionalRepresentation (storage at 0, engaged at 1).
        if (OptDef)
        {
            const auto* OptHdr = Session.findLoadedDeclHeader(*OptDef);
            const auto OptContRes = Session.unwrapModuleLoad(Session.getExpandedContainer(*OptDef, nullptr));
            const auto* OptCont = OptContRes ? *OptContRes : nullptr;
            std::vector<std::string_view> OptFields;
            if (OptCont != nullptr)
            {
                for (const hir::DefId MDef : OptCont->OrderedDecls)
                {
                    const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                    if (MHdr != nullptr && MHdr->Kind == SemDeclKind::Field)
                    {
                        OptFields.push_back(core::NamePool::instance().text(MHdr->Name));
                    }
                }
            }
            if (OptFields.size() != 2U || OptFields[0U] != "storage" || OptFields[1U] != "engaged")
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(OptHdr ? OptHdr->Origin.Source : ModSource, OptHdr ? OptHdr->Origin.Span : core::SourceRange{}, "optional", "optional[T] must declare fields (storage, engaged) matching OptionalRepresentation");
                AllOk = false;
            }
        }

        // Verify CodeKind and TypeKind enum variant names and ordinal order match compiler contracts.
        const auto VerifyEnumVariants = [&](WellKnownItemKind EnumKind, std::string_view EnumName, std::span<const std::string_view> ExpectedVariants)
        {
            const auto EnumDef = tryGet(EnumKind);
            if (!EnumDef)
            {
                return;
            }
            const auto* EnumHdr = Session.findLoadedDeclHeader(*EnumDef);
            const auto EnumContRes = Session.unwrapModuleLoad(Session.getExpandedContainer(*EnumDef, nullptr));
            const auto* EnumCont = EnumContRes ? *EnumContRes : nullptr;
            std::vector<std::string_view> ActualVariants;
            if (EnumCont != nullptr)
            {
                for (const hir::DefId MDef : EnumCont->OrderedDecls)
                {
                    const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                    if (MHdr != nullptr && MHdr->Kind == SemDeclKind::EnumVariant)
                    {
                        ActualVariants.push_back(core::NamePool::instance().text(MHdr->Name));
                    }
                }
            }
            bool Matches = ActualVariants.size() == ExpectedVariants.size();
            for (std::size_t I = 0U; Matches && I < ExpectedVariants.size(); ++I)
            {
                Matches = ActualVariants[I] == ExpectedVariants[I];
            }
            if (!Matches)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(EnumHdr ? EnumHdr->Origin.Source : ModSource, EnumHdr ? EnumHdr->Origin.Span : core::SourceRange{}, EnumName, "builtin enum variants do not match compiler ordinal contract");
                AllOk = false;
            }
        };
        static constexpr std::string_view ExpectedCodeKindVariants[] = {
#define INK_CODE_SLOT(Name) #Name,
#include "ink/core/syntax/code_slot.def"
#undef INK_CODE_SLOT
        };
        static constexpr std::string_view ExpectedTypeKindVariants[] = {
#define INK_REFLECT_TYPE_KIND(Name, Ordinal) #Name,
#include "ink/sema/session/reflect_type_kind.def"
#undef INK_REFLECT_TYPE_KIND
        };
        VerifyEnumVariants(WellKnownItemKind::CodeKindEnum, "CodeKind", ExpectedCodeKindVariants);
        VerifyEnumVariants(WellKnownItemKind::TypeKindEnum, "TypeKind", ExpectedTypeKindVariants);

        return AllOk;
    }

    bool WellKnownItems::matchesBootstrapSignature(const SemDeclHeader& Header, BootstrapSignature Signature, bool Placeholder)
    {
        namespace ast = frontend::ast;
        INK_RETURN_IF(!Header.AstDecl || Header.IsComptime || Header.IsGenerator || Header.IsAsync || Header.IsStatic, false);
        const auto* Function = ast::dynCast<ast::FuncDecl>(Header.AstDecl);
        const auto* Composite = ast::dynCast<ast::CompositeTypeDecl>(Header.AstDecl);
        const auto* Template = Function ? Function->modifiers().Template : Composite ? Composite->modifiers().Template
                                                                                     : nullptr;
        INK_RETURN_IF((Template ? Template->Params.size() : 0U) != Signature.TemplateArity || (Template && Template->Where), false);
        const auto MatchesType = [&](const ast::TypeNode* Type, std::string_view Pattern)
        {
            return matchesBootstrapType(Type, Pattern, Template);
        };
        if (Template)
        {
            for (const auto& Item : Template->Params)
            {
                const auto* Param = Item.normal();
                INK_RETURN_IF(!Param || !Param->Name.isIdentifier() || Param->IsPack || Param->DefaultValue || !MatchesType(Param->Type, "type"), false);
            }
        }
        INK_RETURN_IF(Signature.Result.empty(), Header.Kind == SemDeclKind::Struct);
        const auto* Fn = ast::dynCast<ast::FuncDecl>(Header.AstDecl);
        INK_RETURN_IF(!Fn || Fn->Receiver.has_value() != (Header.Kind == SemDeclKind::Method) || Fn->Params.HasCVariadic || Fn->Params.Params.size() != Signature.arity() || !MatchesType(Fn->ReturnType, Signature.Result), false);
        INK_RETURN_IF(Placeholder && (!Fn->Body || !Fn->Body->Statements.empty()), false);
        for (std::size_t I = 0U; I < Signature.arity(); ++I)
        {
            const auto* P = Fn->Params.Params[I].normal();
            INK_RETURN_IF(!P || P->IsForward || P->IsPack || P->DefaultValue || !MatchesType(P->Type, I == 0U ? Signature.First : Signature.Second), false);
        }
        return true;
    }

    bool WellKnownItems::verifyCoreModuleBindings(SemaSession& Session, std::span<const ModuleId> CoreModules) const
    {
        for (const auto& Export : CorePreludeExports)
        {
            const auto Def = tryGet(Export.Kind);
            INK_RETURN_IF(!Def || !std::ranges::contains(CoreModules, ModuleId{Def->ModuleIndex}) || identify(*Def) != Export.Kind, false);
            const auto* Header = Session.findLoadedDeclHeader(*Def);
            INK_RETURN_IF(Header == nullptr || Header->Kind != Export.DeclKind || Header->Visibility != frontend::ast::VisibilityKind::Public, false);
        }
        return true;
    }
} // namespace ink::sema
