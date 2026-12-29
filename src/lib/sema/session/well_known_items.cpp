#include "ink/sema/session/well_known_items.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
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
        struct BuiltinDeclExpectation
        {
                WellKnownItemKind Kind;
                std::string_view Name;
                SemDeclKind DeclKind;
                bool IsTemplate;
        };

        inline constexpr BuiltinDeclExpectation BuiltinSourceDecls[] = {
            {WellKnownItemKind::SliceType, "slice", SemDeclKind::Struct, true},
            {WellKnownItemKind::MutSliceType, "mut_slice", SemDeclKind::Struct, true},
            {WellKnownItemKind::StringType, "string", SemDeclKind::Struct, false},
            {WellKnownItemKind::OptionalType, "optional", SemDeclKind::Struct, true},
            {WellKnownItemKind::CodeKindEnum, "CodeKind", SemDeclKind::Enum, false},
            {WellKnownItemKind::AttrRetentionEnum, "AttrRetention", SemDeclKind::Enum, false},
            {WellKnownItemKind::MetaTargetEnum, "MetaTarget", SemDeclKind::Enum, false},
            {WellKnownItemKind::DecoratorRoleEnum, "DecoratorRole", SemDeclKind::Enum, false},
            {WellKnownItemKind::DeclScopeEnum, "DeclScope", SemDeclKind::Enum, false},
            {WellKnownItemKind::TypeKindEnum, "TypeKind", SemDeclKind::Enum, false},
            {WellKnownItemKind::DiscriminantValueStruct, "DiscriminantValue", SemDeclKind::Struct, false},
            {WellKnownItemKind::AttrInfoStruct, "AttrInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::TemplateParamInfoStruct, "TemplateParamInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::ParamInfoStruct, "ParamInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::FieldInfoStruct, "FieldInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::MethodInfoStruct, "MethodInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::VariantInfoStruct, "VariantInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::TypeInfoStruct, "TypeInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::FuncInfoStruct, "FuncInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::ParamDeclInfoStruct, "ParamDeclInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::FieldDeclInfoStruct, "FieldDeclInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::VariantDeclInfoStruct, "VariantDeclInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::FuncDeclInfoStruct, "FuncDeclInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::VarDeclInfoStruct, "VarDeclInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::TypeDeclInfoStruct, "TypeDeclInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::WrapFuncInfoStruct, "WrapFuncInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::DeclInfoStruct, "DeclInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::TypeAugmentStruct, "TypeAugment", SemDeclKind::Struct, false},
            {WellKnownItemKind::InterfaceAugmentStruct, "InterfaceAugment", SemDeclKind::Struct, false},
            {WellKnownItemKind::FuncWrapStruct, "FuncWrap", SemDeclKind::Struct, false},
            {WellKnownItemKind::RuntimeTypeInfoStruct, "RuntimeTypeInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::RuntimeFieldInfoStruct, "RuntimeFieldInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::RuntimeMethodInfoStruct, "RuntimeMethodInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::RuntimeVariantInfoStruct, "RuntimeVariantInfo", SemDeclKind::Struct, false},
            {WellKnownItemKind::RuntimeTagInfoStruct, "RuntimeTagInfo", SemDeclKind::Struct, false},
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
        case WellKnownItemKind::AtomicOpIntrinsic:
            return hir::HirIntrinsicKind::AtomicOp;
        case WellKnownItemKind::MutexNativeIntrinsic:
            return hir::HirIntrinsicKind::MutexOp;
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
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, Form.Name, "std.builtin");
                AllOk = false;
            }
        }

        // Verify all required source declarations exist with expected kind, public visibility, and template header.
        for (const auto& Expect : BuiltinSourceDecls)
        {
            const auto Def = tryGet(Expect.Kind);
            if (!Def || Def->ModuleIndex != BuiltinModule.Index)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, Expect.Name, "std.builtin");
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
                const TemplateSkeleton* Skel = Session.findTemplateSkeleton(*Def);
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

        // Verify slice / mut_slice private representation field names and order.
        const auto VerifySliceFields = [&](WellKnownItemKind SliceKind, std::string_view SliceName)
        {
            const auto Def = tryGet(SliceKind);
            INK_RETURN_IF(!Def, true);
            const auto* Hdr = Session.findLoadedDeclHeader(*Def);
            const auto* Cont = Session.findExpandedContainer(*Def, nullptr);
            std::vector<std::string_view> FieldNames;
            if (Cont != nullptr)
            {
                for (const hir::DefId MDef : Cont->OrderedDecls)
                {
                    if (const auto* MHdr = Session.findLoadedDeclHeader(MDef); MHdr && MHdr->Kind == SemDeclKind::Field)
                    {
                        FieldNames.push_back(core::NamePool::instance().text(MHdr->Name));
                    }
                }
            }
            if (FieldNames.size() != 2U || FieldNames[0] != "data" || FieldNames[1] != "count")
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Hdr ? Hdr->Origin.Source : ModSource, Hdr ? Hdr->Origin.Span : core::SourceRange{}, SliceName, "expected private fields (data, count)");
                return false;
            }
            return true;
        };
        AllOk &= VerifySliceFields(WellKnownItemKind::SliceType, "slice");
        AllOk &= VerifySliceFields(WellKnownItemKind::MutSliceType, "mut_slice");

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
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(ModSource, {}, "AttrInfo.asRecord", "std.builtin");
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
            const auto* HostCont = Session.findExpandedContainer(*HostDef, nullptr);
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
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(HostHdr ? HostHdr->Origin.Source : ModSource, HostHdr ? HostHdr->Origin.Span : core::SourceRange{}, std::string(HostName) + "." + std::string(Desc.Name), "std.builtin");
                    AllOk = false;
                    continue;
                }
                AllOk &= verifyRuntimeMethodSignature(Session, Desc, *FoundMethod, HostName, *OptDef);
            }
        }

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
        const auto MatchesName = [&](core::Name Name, std::string_view Pattern)
        {
            if (Pattern.starts_with('$'))
            {
                const auto I = static_cast<std::size_t>(Pattern[1] - '0');
                return Template && I < Template->Params.size() && Template->Params[I].normal() && Template->Params[I].normal()->Name.isIdentifier() && Template->Params[I].normal()->Name.identifier() == Name;
            }
            return core::NamePool::instance().text(Name) == Pattern;
        };
        const auto MatchesType = [&](const ast::TypeNode* Type, std::string_view Pattern)
        {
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
            INK_RETURN_IF(!Args || Args->size() != 1U || Args->front().Label || Args->front().IsPackExpansion, false);
            const auto* Arg = ast::dynCast<ast::IdentifierExpr>(Args->front().Value);
            return Arg && MatchesName(Arg->Name, Pattern.substr(Start + 1U, Pattern.size() - Start - 2U));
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
